#include "WorldGen/End/EndOverhaul.h"

#include "Config/Config.h"
#include "Core/DynamicHook.h"
#include "Core/Noise/Noise.h"
#include "Core/WorldContext.h"
#include "ll/api/memory/Hook.h"
#include "mc/world/level/ChunkPos.h"
#include "mc/world/level/block/Block.h"
#include "mc/world/level/block/BlockVolume.h"
#include "mc/world/level/levelgen/v1/TheEndGenerator.h"
#include "mod/Global.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <vector>

namespace terra_reshape::worldgen {

namespace {

using EndPrepareHeightsFn = void (*)(
    TheEndGenerator*    self,
    BlockVolume&        box,
    ChunkPos const&     chunkPos,
    std::vector<short>* zxHeights,
    bool                factorInBeardsAndShavers
);

core::DynamicHook     gEndPrepareHook;
bool                  gIslandHookActive = false;
EndPrepareHeightsFn   gOrigEndPrepare = nullptr;
std::atomic<uint64_t> gIslandSamples{0};
std::atomic<uint64_t> gEndChunks{0};
std::atomic<uint64_t> gEndBlocks{0};

[[nodiscard]] inline uint64_t resolveEndSeed(void const* self) noexcept {
    auto const& ctx = core::WorldContext::getInstance();
    if (auto b = ctx.find(self)) {
        return b->seed;
    }
    return ctx.latestSeed(core::DimensionKind::TheEnd);
}

// 1. Exported MCAPI hook: TheEndGenerator::getIslandHeightValue
//    Reshapes outer End archipelago density & elevation while keeping the inner void ring & dragon arena intact.
LL_TYPE_INSTANCE_HOOK(
    EndIslandHeightHook,
    ::ll::memory::HookPriority::Normal,
    ::TheEndGenerator,
    &TheEndGenerator::getIslandHeightValue,
    float,
    int const chunkX,
    int const chunkZ,
    int const cellOffsetX,
    int const cellOffsetZ
) {
    float const vanilla = origin(chunkX, chunkZ, cellOffsetX, cellOffsetZ);

    auto const config = ConfigManager::getInstance().snapshot();
    auto const& cfg = config->end;
    if (!config->enabled || !cfg.enabled || cfg.outerIslandBoost <= 0.0f) {
        return vanilla;
    }

    int const    wx        = chunkX * 16 + cellOffsetX * 8;
    int const    wz        = chunkZ * 16 + cellOffsetZ * 8;
    double const dist      = std::hypot(static_cast<double>(wx), static_cast<double>(wz));
    double const safeR     = static_cast<double>(std::max(cfg.mainIslandSafeRadius, 900));
    float const  outerMask = noise::smootherstep(static_cast<float>(safeR), static_cast<float>(safeR + 240.0), static_cast<float>(dist));
    if (outerMask <= 1e-3f) {
        return vanilla;
    }

    uint64_t const seed = resolveEndSeed(this);
    auto const [dx, dz] = noise::domainWarp2D(wx, wz, noise::deriveSeed(seed, 0xE11D01ull), 1.0 / 500.0, 90.0);

    // Sweeping outer End ridges & grand floating continents.
    float const archi  = noise::fbm2D(dx / 380.0, dz / 380.0, noise::deriveSeed(seed, 0xE11D02ull), 3, 2.0f, 0.5f);
    float const spires = noise::ridged2D(dx / 180.0, dz / 180.0, noise::deriveSeed(seed, 0xE11D03ull), 3, 2.1f, 0.5f);
    float const boost  = (archi * 38.0f + std::pow(spires, 2.0f) * 52.0f) * cfg.outerIslandBoost * outerMask;

    gIslandSamples.fetch_add(1, std::memory_order_relaxed);
    return std::clamp(vanilla + boost, -100.0f, 80.0f);
}

// 2. Signature hook: TheEndGenerator::$prepareHeights (0x14A55BD30)
//    Adds secondary high-altitude floating sky-isles & obsidian-like vertical terraces in the outer End.
void endPrepareDetour(
    TheEndGenerator*    self,
    BlockVolume&        box,
    ChunkPos const&     chunkPos,
    std::vector<short>* zxHeights,
    bool                factorInBeardsAndShavers
) {
    gOrigEndPrepare(self, box, chunkPos, zxHeights, factorInBeardsAndShavers);

    auto const config = ConfigManager::getInstance().snapshot();
    auto const& cfg = config->end;
    if (!config->enabled || !cfg.enabled || cfg.verticalLayering <= 0.0f) {
        return;
    }

    int const    baseX     = chunkPos.x * 16;
    int const    baseZ     = chunkPos.z * 16;
    double const safeR     = static_cast<double>(std::max(cfg.mainIslandSafeRadius, 900));

    auto&        span   = *box.mBlocks;
    uint const   width  = box.mWidth;
    uint const   height = box.mHeight;
    uint const   depth  = box.mDepth;
    size_t const total  = static_cast<size_t>(width) * height * depth;
    if (width == 0 || height < 120 || depth == 0 || !span.mBegin || static_cast<size_t>(span.mEnd - span.mBegin) < total) {
        return;
    }

    static Block const* const airBlock      = Block::tryGetFromRegistry("minecraft:air").as_ptr();
    static Block const* const endStoneBlock = Block::tryGetFromRegistry("minecraft:end_stone").as_ptr();
    if (!airBlock || !endStoneBlock) {
        return;
    }

    uint64_t const seed      = resolveEndSeed(self);
    uint64_t const seedIsle  = noise::deriveSeed(seed, 0xE11D10ull);
    uint64_t const seedElev  = noise::deriveSeed(seed, 0xE11D11ull);
    uint64_t const seedUnder = noise::deriveSeed(seed, 0xE11D12ull);

    Block const** blocks = span.mBegin;
    uint64_t modified = 0;

    for (uint lx = 0; lx < width; ++lx) {
        int const wx = baseX + static_cast<int>(lx);
        for (uint lz = 0; lz < depth; ++lz) {
            int const wz = baseZ + static_cast<int>(lz);
            float const outerMask = noise::smootherstep(static_cast<float>(safeR), static_cast<float>(safeR + 256.0),
                                                       static_cast<float>(std::hypot(wx, wz)));
            if (outerMask <= 1e-3f) continue;

            // Upper floating sky-isles at Y = 86..118 (above vanilla outer islands at Y ~ 56..68).
            float const isleField = noise::fbm2D(wx / 145.0, wz / 145.0, seedIsle, 3, 2.0f, 0.5f);
            float const threshold = 0.44f - std::clamp(cfg.verticalLayering, 0.0f, 1.0f) * 0.20f;
            if (isleField <= threshold) {
                continue;
            }

            float const strength = noise::smoothstep(threshold, threshold + 0.24f, isleField) * outerMask;
            if (strength <= 0.02f) {
                continue;
            }

            float const elevVar   = noise::perlin2D(wx / 90.0, wz / 90.0, seedElev);
            float const underVar  = noise::perlin2D(wx / 32.0, wz / 32.0, seedUnder);
            int const   topY      = std::clamp(static_cast<int>(std::lround(96.0f + elevVar * 12.0f + strength * 8.0f)), 84, static_cast<int>(height) - 8);
            int const   thickness = std::max(3, static_cast<int>(std::lround(strength * (16.0f + underVar * 6.0f))));
            int const   botY      = std::max(74, topY - thickness);

            size_t const colBase = static_cast<size_t>(height) * (lz + static_cast<size_t>(lx) * depth);
            for (int y = botY; y <= topY; ++y) {
                if (blocks[colBase + static_cast<size_t>(y)] == airBlock) {
                    blocks[colBase + static_cast<size_t>(y)] = endStoneBlock;
                    ++modified;
                }
            }

            if (zxHeights && zxHeights->size() >= static_cast<size_t>(width) * depth) {
                size_t const hIdx = static_cast<size_t>(lz) * width + lx;
                if (static_cast<short>(topY + 1) > (*zxHeights)[hIdx]) {
                    (*zxHeights)[hIdx] = static_cast<short>(topY + 1);
                }
            }
        }
    }

    gEndChunks.fetch_add(1, std::memory_order_relaxed);
    if (modified > 0) {
        gEndBlocks.fetch_add(modified, std::memory_order_relaxed);
    }
}

} // namespace

void registerEndHooks() {
    gIslandHookActive = EndIslandHeightHook::hook() == 0;
    gEndPrepareHook.install(
        "TheEndGenerator::$prepareHeights",
        ll::memory::toFuncPtr(&TheEndGenerator::$prepareHeights),
        ll::memory::toFuncPtr(&endPrepareDetour),
        reinterpret_cast<ll::memory::FuncPtr*>(&gOrigEndPrepare)
    );
}

void unregisterEndHooks() {
    gEndPrepareHook.uninstall();
    gOrigEndPrepare = nullptr;
    if (gIslandHookActive && EndIslandHeightHook::unhook()) gIslandHookActive = false;
}

bool isEndIslandHookActive() noexcept { return gIslandHookActive; }
bool isEndLayerHookActive() noexcept { return gEndPrepareHook.isInstalled(); }

EndTelemetry getEndTelemetry() noexcept {
    return EndTelemetry{
        gIslandSamples.load(std::memory_order_relaxed),
        gEndChunks.load(std::memory_order_relaxed),
        gEndBlocks.load(std::memory_order_relaxed),
    };
}

} // namespace terra_reshape::worldgen
