#include "WorldGen/Overworld/StructureTerrain.h"
#include "WorldGen/Overworld/MountainGrid.h"
#include "Config/ConfigManager.h"
#include "ll/api/memory/Hook.h"
#include "mc/world/level/dimension/Dimension.h"
#include "mc/world/level/biome/source/BiomeSource.h"
#include "mc/world/level/levelgen/v2/Structure.h"
#include "mc/world/level/levelgen/v2/ChunkStructureAccess.h"
#include "mc/world/level/levelgen/structure/StructureFeature.h"
#include "mc/world/level/levelgen/structure/StructureFeatureRegistry.h"
#include "mc/world/level/levelgen/structure/StructureStart.h"
#include "mc/world/level/levelgen/structure/VanillaStructureFeatureType.h"
#include "mc/world/level/levelgen/v1/OverworldGeneratorMultinoise.h"
#include "mc/world/level/levelgen/v2/StructureInstance.h"
#include "mod/Global.h"
#include <shared_mutex>
#include <algorithm>

namespace terra_reshape::worldgen {
namespace {
thread_local unsigned queryDepth{};
bool usesTerrain(WorldGenerator& gen) {
    auto binding = core::WorldContext::getInstance().find(&gen);
    if (!binding || !binding->noises) return false;
    auto cfg = ConfigManager::getInstance().snapshot();
    return cfg->enabled && cfg->overworld.enabled;
}

struct StructureQuery {
    StructureQuery() { ++queryDepth; }
    ~StructureQuery() { --queryDepth; }
};

// 在结构查询内转发高度请求，不改变含水层使用的原生 320 格采样范围。
struct StructureHeights final : IPreliminarySurfaceProvider {
    IPreliminarySurfaceProvider const& native;
    WorldGenerator& generator;
    StructureHeights(IPreliminarySurfaceProvider const& provider, WorldGenerator& gen)
    : native(provider), generator(gen) {}

    std::optional<short> getPreliminarySurfaceLevel(DividedPos2d<4> quart) const override {
        auto y = native.getPreliminarySurfaceLevel(quart);
        if (y) *y = static_cast<short>(structureSurfaceY(generator, quart.x * 4, quart.z * 4, *y));
        return y;
    }
};

LL_TYPE_INSTANCE_HOOK(BlueprintHook, ll::memory::HookPriority::Normal, StructureFeature,
    &StructureFeature::createBlueprints, void, Dimension& dimension, ChunkPos const& cp,
    BiomeSource const& source, IPreliminarySurfaceProvider const& heights) {
    auto* gen = dimension.mWorldGenerator;
    if (!gen || queryDepth || !usesTerrain(*gen)) return origin(dimension, cp, source, heights);
    StructureQuery scope;
    StructureHeights surface{heights, *gen};
    origin(dimension, cp, source, surface);
}

LL_STATIC_HOOK(LocateHook, ll::memory::HookPriority::Normal, &StructureFeature::findNearestFeaturePositionBySpacing,
    bool, Dimension& dim, IPreliminarySurfaceProvider const& heights, StructureFeature& feature,
    std::optional<HashedString> const& tag, BiomeSource const& source, BlockPos const& start, BlockPos& result,
    int spacing, int separation, int salt, bool tilted, int radius, bool onlyNew) {
    auto* gen = dim.mWorldGenerator;
    if (!gen || queryDepth || tag || !usesTerrain(*gen)) return origin(dim, heights, feature, tag, source, start, result,
                                                spacing, separation, salt, tilted, radius, onlyNew);
    StructureQuery scope;
    StructureHeights surface{heights, *gen};
    return origin(dim, surface, feature, tag, source, start, result, spacing, separation, salt, tilted, radius, onlyNew);
}

LL_TYPE_INSTANCE_HOOK(StructureGenerationHook, ll::memory::HookPriority::Normal, WorldGenerator,
    &WorldGenerator::_tryGenerateStructure, bool, br::worldgen::Structure const& structure, ChunkPos const& cp,
    br::worldgen::ChunkStructureAccess& access) {
    if (!usesTerrain(*this)) return origin(structure, cp, access);
    StructureQuery scope;
    return origin(structure, cp, access);
}

LL_TYPE_INSTANCE_HOOK(StructureMapHook, ll::memory::HookPriority::Normal, WorldGenerator,
    &WorldGenerator::computeChunkHeightMap, std::vector<short>, ChunkPos const& cp) {
    auto heights = origin(cp);
    if (heights.size() != 256 || std::ranges::none_of(heights, [](short h) { return h > 240; })) return heights;
    auto binding = core::WorldContext::getInstance().find(this);
    if (!binding || !binding->noises || chunkPosNeedsBlending(cp)) return heights;
    auto cfg = ConfigManager::getInstance().snapshot();
    MountainGrid grid;
    if (!grid.sample(cfg, cp, *binding, 320)) return heights;
    for (int z = 0; z < 16; ++z) {
        for (int x = 0; x < 16; ++x) {
            auto& h = heights[z * 16 + x];
            if (h > 240) h = static_cast<short>(std::max<int>(h, grid.top(*cfg, x, z, 320) + 1));
        }
    }
    return heights;
}

bool blueprints{}, locate{}, generation{}, heightmap{};
} // namespace

bool structureQueryActive() { return queryDepth != 0; }

int structureSurfaceY(WorldGenerator& gen, int x, int z, int baseY) {
    if (baseY < 232 || baseY > 255) return baseY;
    auto binding = core::WorldContext::getInstance().find(&gen);
    if (!binding || !binding->noises || gen.chunkPosNeedsBlending({x >> 4, z >> 4})) return baseY;
    auto cfg = ConfigManager::getInstance().snapshot();
    if (!cfg->enabled || !cfg->overworld.enabled || !cfg->landforms.enabled
        || cfg->overworld.peakHeight < 256 || !isOverworldMacroHookActive()) return baseY;
    auto t = probeBiomeTerrain(cfg, x >> 2, z >> 2, binding->seed, *binding->noises);
    return std::max(baseY, mountainTopY(*cfg, t.offset, t.mountain));
}

std::vector<BoundingBox> structureBounds(WorldGenerator& gen, BoundingBox const& box, ChunkPos const* owner) {
    auto const& registry = gen.mStructureFeatureRegistry;
    std::vector<BoundingBox> bounds;
    if (!registry) return bounds;
    auto intersects = [&](BoundingBox const& b) {
        return b.max.x >= box.min.x && b.min.x <= box.max.x && b.max.z >= box.min.z && b.min.z <= box.max.z
            && b.max.y >= box.min.y && b.min.y <= box.max.y;
    };
    auto* villages = owner ? gen.getStructureFeatureOfType(VanillaStructureFeatureType::Village()) : nullptr;
    for (auto const& feature : registry->mStructureFeatures.get()) {
        feature->foreachIntersectingStructureStart(box, [&](StructureStart& start) {
            if (!start.isValid() || !intersects(start.boundingBox.get())) return;
            if (owner && feature.get() == villages && start.chunkX == owner->x && start.chunkZ == owner->z) return;
            bounds.push_back(start.boundingBox.get());
        });
    }
    auto& cache = registry->mStructureCache.get();
    std::shared_lock lock(cache.mCacheMutex.get());
    for (auto const& [cp, entries] : cache.mCache.get()) {
        for (auto const& entry : entries) {
            auto instance = entry.mInstance.lock();
            if (instance && intersects(instance->mBox.get())) bounds.push_back(instance->mBox.get());
        }
    }
    return bounds;
}

void registerStructureTerrain() {
    blueprints = BlueprintHook::hook() == 0;
    locate = LocateHook::hook() == 0;
    generation = StructureGenerationHook::hook() == 0;
    heightmap = StructureMapHook::hook() == 0;
    if (!blueprints || !locate || !generation || !heightmap) logger.warn(tr("structures.compat_failed", blueprints, locate, generation, heightmap));
}

void unregisterStructureTerrain() {
    if (heightmap) StructureMapHook::unhook();
    if (generation) StructureGenerationHook::unhook();
    if (locate) LocateHook::unhook();
    if (blueprints) BlueprintHook::unhook();
    heightmap = generation = locate = blueprints = false;
}
} // namespace terra_reshape::worldgen
