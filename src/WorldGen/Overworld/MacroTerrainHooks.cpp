#include "WorldGen/Overworld/MacroTerrain.h"
#include "mc/world/level/levelgen/synth/OverworldNoises3d.h"

#include "Config/Config.h"
#include "Core/HookResolver.h"
#include "mc/world/level/levelgen/v1/OverworldGeneratorMultinoise.h"
#include "mc/world/level/storage/TerrainInfo.h"
#include "Core/WorldContext.h"
#include "mod/Global.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <utility>

namespace terra_reshape::worldgen {

namespace {

// Exact 12-byte POD matching mc/world/level/storage/TerrainInfo layout:
// offset (+0), factor (+4), jag (+8).
struct RawTerrainInfo {
    float offset;
    float factor;
    float jag;
};
static_assert(sizeof(RawTerrainInfo) == sizeof(TerrainInfo) && alignof(RawTerrainInfo) == alignof(TerrainInfo));

// Verified MSVC x64 ABI for OverworldGeneratorMultinoise::_attenuateOffsetAndFactor (0x1485E31F0):
//   rcx = outResult* (hidden RVO return pointer, also returned in rax)
//   rdx = DividedPos2d<4> packed as uint64_t (low32 = quartX, high32 = quartZ)
//   r8  = defaultTerrainInfo* (12-byte struct passed by hidden pointer)
//   r9  = ChunkBlender const* testFixedChunkBlender
//   arg4 ([rsp+28h]) = ChunkBlenderFactory* chunkBlenderFactory
using AttenuateFn = RawTerrainInfo* (*)(
    RawTerrainInfo*       outResult,
    uint64_t              packedQuartPos,
    RawTerrainInfo const* defaultTerrainInfo,
    void const*           testFixedChunkBlender,
    void*                 chunkBlenderFactory
);

core::DynamicHook     gAttenuateHook;
AttenuateFn           gOrigAttenuate = nullptr;
std::atomic<uint64_t> gSampleCounter{0};
std::atomic<uint64_t> gReshapedCounter{0};
std::atomic<float>    gLastVanillaOffset{0.0f};
std::atomic<float>    gLastReshapedOffset{0.0f};
std::atomic<float>    gMaxAbsDelta{0.0f};

// 密度生成通常紧跟同线程的地形缓存填充。跨线程或被覆盖的列用同一组原版参数重算。
struct SculptCacheEntry {
    int x = 0, z = 0;
    bool valid = false;
    DensitySculptProbe probe{};
    BiomeTerrain biome{};
};

SculptCacheEntry columnEntry(int x, int z, MacroTerrainEval const& eval) {
    auto biome = eval.biome;
    biome.offset = eval.reshapedOffset;
    biome.factor = eval.reshapedFactor;
    biome.fjordCut = 128.0f * eval.fjordCut;
    biome.uplift = 128.0f * (eval.reshapedOffset - eval.vanillaOffset);
    return {x, z, true, eval.sculpt, biome};
}

SculptCacheEntry& sculptCacheSlot(
    std::shared_ptr<Config const> const& config, int x, int z, uint64_t seed, OverworldNoises3d const* noises
) {
    struct Cache {
        std::shared_ptr<Config const> config;
        uint64_t seed = 0;
        OverworldNoises3d const* noises = nullptr;
        std::array<SculptCacheEntry, 16 * 16> columns{};
    };
    thread_local Cache cache;
    if (cache.config != config || cache.seed != seed || cache.noises != noises) {
        cache.config = config;
        cache.seed = seed;
        cache.noises = noises;
        cache.columns = {};
    }
    return cache.columns[(static_cast<unsigned>(x) & 15u) * 16 + (static_cast<unsigned>(z) & 15u)];
}

[[nodiscard]] core::GeneratorBinding resolveOverworld(void const* fixedBlender, void const* blenderFactory) noexcept {
    auto const& ctx = core::WorldContext::getInstance();
    if (blenderFactory) {
        if (auto binding = ctx.find(blenderFactory)) {
            return *binding;
        }
    }
    if (fixedBlender) {
        if (auto binding = ctx.find(fixedBlender)) {
            return *binding;
        }
    }
    return {ctx.latestSeed(core::DimensionKind::Overworld), core::DimensionKind::Overworld};
}

RawTerrainInfo* attenuateDetour(
    RawTerrainInfo*       outResult,
    uint64_t              packedQuartPos,
    RawTerrainInfo const* defaultTerrainInfo,
    void const*           testFixedChunkBlender,
    void*                 chunkBlenderFactory
) {
    auto const config = ConfigManager::getInstance().snapshot();
    if (!config->enabled || !config->overworld.enabled || !defaultTerrainInfo) {
        return gOrigAttenuate(outResult, packedQuartPos, defaultTerrainInfo, testFixedChunkBlender, chunkBlenderFactory);
    }

    int32_t const  quartX = static_cast<int32_t>(packedQuartPos & 0xFFFFFFFFull);
    int32_t const  quartZ = static_cast<int32_t>((packedQuartPos >> 32) & 0xFFFFFFFFull);
    auto const binding = resolveOverworld(testFixedChunkBlender, chunkBlenderFactory);

    MacroTerrainEval const eval = evaluateOverworldMacro(
        config,
        quartX * 4,
        quartZ * 4,
        binding.seed,
        defaultTerrainInfo->offset,
        defaultTerrainInfo->factor,
        defaultTerrainInfo->jag,
        binding.noises
    );

    RawTerrainInfo modified{eval.reshapedOffset, eval.reshapedFactor, eval.reshapedJag};
    sculptCacheSlot(config, quartX, quartZ, binding.seed, binding.noises) = columnEntry(quartX, quartZ, eval);

    gSampleCounter.fetch_add(1, std::memory_order_relaxed);
    float const delta = std::abs(eval.reshapedOffset - eval.vanillaOffset);
    if (delta > 0.005f) {
        gReshapedCounter.fetch_add(1, std::memory_order_relaxed);
    }
    gLastVanillaOffset.store(eval.vanillaOffset, std::memory_order_relaxed);
    gLastReshapedOffset.store(eval.reshapedOffset, std::memory_order_relaxed);
    float prevMax = gMaxAbsDelta.load(std::memory_order_relaxed);
    while (delta > prevMax && !gMaxAbsDelta.compare_exchange_weak(prevMax, delta, std::memory_order_relaxed)) {}

    return gOrigAttenuate(outResult, packedQuartPos, &modified, testFixedChunkBlender, chunkBlenderFactory);
}

SculptCacheEntry const& probeColumn(
    std::shared_ptr<Config const> const& config, int quartX, int quartZ, uint64_t seed, OverworldNoises3d const& noises
) noexcept {
    auto& slot = sculptCacheSlot(config, quartX, quartZ, seed, &noises);
    if (!slot.valid || slot.x != quartX || slot.z != quartZ) {
        auto const raw = noises.computeNoiseValues({quartX, quartZ});
        auto const eval = evaluateOverworldMacro(config, quartX * 4, quartZ * 4, seed, raw.offset, raw.factor, raw.jag, &noises);
        slot = columnEntry(quartX, quartZ, eval);
    }
    return slot;
}

} // namespace

DensitySculptProbe probeDensitySculpt(
    std::shared_ptr<Config const> const& config, int quartX, int quartZ, uint64_t seed, OverworldNoises3d const& noises
) noexcept {
    return probeColumn(config, quartX, quartZ, seed, noises).probe;
}

BiomeTerrain probeBiomeTerrain(
    std::shared_ptr<Config const> const& config, int quartX, int quartZ, uint64_t seed, OverworldNoises3d const& noises
) noexcept {
    return probeColumn(config, quartX, quartZ, seed, noises).biome;
}

void registerOverworldMacroHooks() {
    core::ResolvedTarget const target{
        ll::memory::toFuncPtr(&OverworldGeneratorMultinoise::_attenuateOffsetAndFactor),
        core::ResolveSource::Direct,
        "OverworldGeneratorMultinoise::_attenuateOffsetAndFactor"
    };
    gAttenuateHook.install(
        target,
        reinterpret_cast<ll::memory::FuncPtr>(&attenuateDetour),
        reinterpret_cast<ll::memory::FuncPtr*>(&gOrigAttenuate),
        ll::memory::HookPriority::Normal
    );
}

void unregisterOverworldMacroHooks() {
    gAttenuateHook.uninstall();
    gOrigAttenuate = nullptr;
}

bool isOverworldMacroHookActive() noexcept { return gAttenuateHook.isInstalled(); }

uint64_t getOverworldMacroSampleCount() noexcept { return gSampleCounter.load(std::memory_order_relaxed); }

MacroTerrainTelemetry getOverworldMacroTelemetry() noexcept {
    return MacroTerrainTelemetry{
        gSampleCounter.load(std::memory_order_relaxed),
        gReshapedCounter.load(std::memory_order_relaxed),
        gLastVanillaOffset.load(std::memory_order_relaxed),
        gLastReshapedOffset.load(std::memory_order_relaxed),
        gMaxAbsDelta.load(std::memory_order_relaxed),
    };
}

} // namespace terra_reshape::worldgen
