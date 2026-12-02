#include "Core/WorldContext.h"

#include "Core/HookResolver.h"
#include "Core/Signatures.h"
#include "ll/api/memory/Hook.h"
#include "ll/api/service/Bedrock.h"
#include "mc/world/level/Level.h"
#include "mc/world/level/LevelSeed64.h"
#include "mc/world/level/dimension/Dimension.h"
#include "mc/world/level/dimension/VanillaDimensions.h"
#include "mc/world/level/levelgen/v1/NetherGenerator.h"
#include "mc/world/level/levelgen/v1/OverworldGeneratorMultinoise.h"
#include "mc/world/level/levelgen/v1/TheEndGenerator.h"
#include "mod/Global.h"
#include <atomic>
#include <mutex>

namespace terra_reshape::core {

namespace {

std::atomic_bool gOverworldVtableLogged{false};
std::atomic_bool gNetherVtableLogged{false};
std::atomic_bool gEndVtableLogged{false};

void logVtableCheck(char const* dimName, void const* instance, signatures::TargetSpec const& spec) {
    auto const resolved = resolveVtableOrSignature(instance, spec);
    if (resolved) {
        logger.debug("[VtableCheck] {} {} -> {:p}", dimName, spec.name, resolved.address);
    } else {
        logger.warn("[VtableCheck] {} {} unresolved", dimName, spec.name);
    }
}

void bindOverworld(OverworldGeneratorMultinoise& generator, uint64_t seed) {
    auto& ctx = WorldContext::getInstance();
    auto const* noises = generator.mNoises->has_value() ? &(*generator.mNoises)->mCommonNoise.get() : nullptr;
    GeneratorBinding const binding{seed, DimensionKind::Overworld, noises};
    ctx.registerGenerator(&generator, seed, DimensionKind::Overworld, noises);
    ctx.registerAuxPointer(noises, binding);
    ctx.registerAuxPointer(generator.mChunkBlenderFactory.get(), binding);
    ctx.registerAuxPointer(generator.mFixedChunkBlender.get(), binding);
}

LL_TYPE_INSTANCE_HOOK(
    OverworldCtorHook,
    ::ll::memory::HookPriority::Normal,
    ::OverworldGeneratorMultinoise,
    &OverworldGeneratorMultinoise::$ctor,
    void*,
    ::Dimension&   dimension,
    ::LevelSeed64  seed,
    ::Biome const* biomeOverride
) {
    void* result = origin(dimension, seed, biomeOverride);

    uint64_t const s64 = seed.mValue;
    bindOverworld(*this, s64);

    if (!gOverworldVtableLogged.exchange(true)) {
        logVtableCheck("Overworld", this, signatures::kOverworldGenerateDensityCellsVirtual);
        logVtableCheck("Overworld", this, signatures::kOverworldPrepareHeights);
        logVtableCheck("Overworld", this, signatures::kOverworldGetPreliminarySurfaceLevel);
    }
    logger.info("Bound OverworldGeneratorMultinoise ({:p}) with seed {}.", static_cast<void const*>(this), s64);
    return result;
}

LL_TYPE_INSTANCE_HOOK(
    NetherCtorHook,
    ::ll::memory::HookPriority::Normal,
    ::NetherGenerator,
    &NetherGenerator::$ctor,
    void*,
    ::Dimension&   dimension,
    uint           seed,
    ::Biome const* biomeOverride
) {
    void* result = origin(dimension, seed, biomeOverride);
    WorldContext::getInstance().registerGenerator(this, static_cast<uint64_t>(seed), DimensionKind::Nether);

    if (!gNetherVtableLogged.exchange(true)) {
        logVtableCheck("Nether", this, signatures::kNetherPrepareHeights);
    }
    logger.info("Bound NetherGenerator ({:p}) with seed {}.", static_cast<void const*>(this), seed);
    return result;
}

LL_TYPE_INSTANCE_HOOK(
    TheEndCtorHook,
    ::ll::memory::HookPriority::Normal,
    ::TheEndGenerator,
    &TheEndGenerator::$ctor,
    void*,
    ::Dimension&   dimension,
    uint           seed,
    ::Biome const* biomeOverride
) {
    void* result = origin(dimension, seed, biomeOverride);
    WorldContext::getInstance().registerGenerator(this, static_cast<uint64_t>(seed), DimensionKind::TheEnd);

    if (!gEndVtableLogged.exchange(true)) {
        logVtableCheck("TheEnd", this, signatures::kEndPrepareHeights);
    }
    logger.info("Bound TheEndGenerator ({:p}) with seed {}.", static_cast<void const*>(this), seed);
    return result;
}

} // namespace

WorldContext& WorldContext::getInstance() {
    static WorldContext instance;
    return instance;
}

void WorldContext::registerGenerator(void const* generator, uint64_t seed, DimensionKind dim, OverworldNoises3d const* noises) {
    if (!generator) {
        return;
    }
    std::unique_lock lock(mMutex);
    mBindings[generator] = GeneratorBinding{seed, dim, noises};
    switch (dim) {
    case DimensionKind::Overworld:
        mLatestOverworldSeed = seed;
        break;
    case DimensionKind::Nether:
        mLatestNetherSeed = seed;
        break;
    case DimensionKind::TheEnd:
        mLatestEndSeed = seed;
        break;
    }
}

void WorldContext::registerAuxPointer(void const* auxPtr, GeneratorBinding binding) {
    if (!auxPtr) {
        return;
    }
    std::unique_lock lock(mMutex);
    mBindings[auxPtr] = binding;
}

void WorldContext::unregisterPointer(void const* ptr) {
    if (!ptr) {
        return;
    }
    std::unique_lock lock(mMutex);
    mBindings.erase(ptr);
}

void WorldContext::clear() {
    std::unique_lock lock(mMutex);
    mBindings.clear();
}

std::optional<GeneratorBinding> WorldContext::find(void const* ptr) const {
    if (!ptr) {
        return std::nullopt;
    }
    std::shared_lock lock(mMutex);
    if (auto it = mBindings.find(ptr); it != mBindings.end()) {
        return it->second;
    }
    return std::nullopt;
}

uint64_t WorldContext::latestSeed(DimensionKind dim) const noexcept {
    std::shared_lock lock(mMutex);
    switch (dim) {
    case DimensionKind::Overworld:
        return mLatestOverworldSeed;
    case DimensionKind::Nether:
        return mLatestNetherSeed;
    case DimensionKind::TheEnd:
        return mLatestEndSeed;
    }
    return 0;
}

void registerWorldContextHooks() {
    OverworldCtorHook::hook();
    NetherCtorHook::hook();
    TheEndCtorHook::hook();
}

void bindLoadedGenerators() {
    auto level = ll::service::getLevel();
    if (!level) return;

    auto& ctx = WorldContext::getInstance();
    auto overworld = level->getDimension(VanillaDimensions::Overworld()).lock();
    if (overworld) {
        auto* generator = overworld->mWorldGenerator;
        if (generator && !ctx.find(generator)) {
            // 超平坦等生成器也在主世界。通过基类共有的装饰虚函数识别多噪声生成器。
            auto const slot = ll::memory::getVtableIndex(
                ll::memory::toFuncPtr(&WorldGenerator::decorateWorldGenPostProcess)
            );
            auto const seed = level->getLevelSeed64();
            if (slot && (*reinterpret_cast<void***>(generator))[*slot]
                        == ll::memory::toFuncPtr(&OverworldGeneratorMultinoise::$decorateWorldGenPostProcess)) {
                bindOverworld(*static_cast<OverworldGeneratorMultinoise*>(generator), seed.mValue);
            } else {
                ctx.registerGenerator(generator, seed.mValue, DimensionKind::Overworld);
            }
        }
    }

    auto bindDimension = [&](DimensionType id, DimensionKind kind) {
        auto dimension = level->getDimension(id).lock();
        if (!dimension) return;
        auto* generator = dimension->mWorldGenerator;
        if (generator && !ctx.find(generator)) {
            ctx.registerGenerator(generator, level->getSeed(), kind);
        }
    };
    bindDimension(VanillaDimensions::Nether(), DimensionKind::Nether);
    bindDimension(VanillaDimensions::TheEnd(), DimensionKind::TheEnd);
}

void unregisterWorldContextHooks() {
    TheEndCtorHook::unhook();
    NetherCtorHook::unhook();
    OverworldCtorHook::unhook();
    WorldContext::getInstance().clear();
    gOverworldVtableLogged.store(false);
    gNetherVtableLogged.store(false);
    gEndVtableLogged.store(false);
}

} // namespace terra_reshape::core
