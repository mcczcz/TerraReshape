#include "WorldGen/TerrainDecoration.h"

#include "Config/ConfigManager.h"
#include "Core/WorldContext.h"

#include "WorldGen/Decoration/ChunkDecorator.h"
#include "WorldGen/Decoration/SurfacePainter.h"

#include "WorldGen/Overworld/CaveOverhaul.h"
#include "WorldGen/Overworld/Hydrology.h"
#include "WorldGen/Overworld/MacroTerrain.h"
#include "WorldGen/Overworld/TerrainVolume.h"
#include "WorldGen/Overworld/Strongholds.h"
#include "WorldGen/Overworld/Villages.h"
#include "ll/api/memory/Hook.h"
#include "mc/world/level/BlockVolumeTarget.h"
#include "mc/world/level/BlockSource.h"
#include "mc/world/level/ChunkBlockPos.h"
#include "mc/world/level/dimension/Dimension.h"
#include "mc/world/level/IBlockWorldGenAPI.h"
#include "mc/world/level/biome/Biome.h"
#include "mc/world/level/chunk/LevelChunk.h"
#include "mc/world/level/chunk/ChunkViewSource.h"
#include "mc/world/level/levelgen/feature/helpers/tree_helper/TreeHelper.h"
#include "mc/world/level/levelgen/v1/OverworldGeneratorMultinoise.h"

#include <memory>
#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

namespace terra_reshape::worldgen {

namespace {

using decoration::ChunkDecorator;
using decoration::palette;
DecorationHooks gHooks;

// 原版 loadChunk 只把 Y=-64..255 的临时体积写入下方 20 个子区块，随后重算高度图。
// 仅在高山接近网格顶时扩展工作副本，让地表绘制直接读到完整山体。
bool paintHighMountains(
    LevelChunk& chunk, BlockVolume& box, core::GeneratorBinding const& binding,
    std::shared_ptr<Config const> const& cfg, bool paintRiverBars
) {
    TerrainVolume const base(box);
    int const end = chunk.mDimension.mHeightRange->mMax;
    if (base.end != 256 || end <= base.end || !binding.noises || !cfg->overworld.enabled
        || !cfg->landforms.enabled || cfg->overworld.peakHeight < 256 || !isOverworldMacroHookActive()) return false;

    auto const& heights = chunk.mPreWorldGenHeightmap.get();
    if (heights && std::ranges::none_of(*heights, [](short h) { return h > 240; })) return false;

    auto const& cp = chunk.mPosition.get();
    std::array<BiomeTerrain, 25> grid{};
    bool high = false;
    for (int i = 0; i <= 4; ++i) {
        for (int j = 0; j <= 4; ++j) {
            auto& t = grid[i * 5 + j];
            t = probeBiomeTerrain(cfg, cp.x * 4 + i, cp.z * 4 + j, binding.seed, *binding.noises);
            high |= t.offset >= 1.0f;
        }
    }
    if (!high) return false;

    auto const& pal = palette();
    if (!pal.stone || !pal.air) return false;
    int const height = end - base.bottom;
    int const lower = base.end - base.bottom;
    std::vector<Block const*> blocks(256 * height, pal.air);
    BlockVolume full{};
    full.mBlocks->mBegin = blocks.data();
    full.mBlocks->mEnd = blocks.data() + blocks.size();
    full.mWidth = full.mDepth = 16;
    full.mHeight = height;
    full.mDimensionBottom = base.bottom;
    full.mInitBlock = pal.air;
    TerrainVolume const terrain(full);
    bool extended = false;
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) {
            std::copy_n(&base.at(x, base.bottom, z), lower, &terrain.at(x, base.bottom, z));
            int const i = (x / 4) * 5 + z / 4;
            float const fx = (x % 4) * 0.25f, fz = (z % 4) * 0.25f;
            auto sample = [&](float BiomeTerrain::*field) {
                return std::lerp(std::lerp(grid[i].*field, grid[i+5].*field, fx),
                                 std::lerp(grid[i+1].*field, grid[i+6].*field, fx), fz);
            };
            int const target = mountainTopY(*cfg, sample(&BiomeTerrain::offset), sample(&BiomeTerrain::mountain), end);
            if (target < base.end) continue;
            int y = base.end - 1;
            while (y >= 240 && base.at(x, y, z) == pal.air) --y;
            if (y < 240 || !pal.ground.contains(*base.at(x, y, z))) continue;
            for (++y; y <= target; ++y) terrain.at(x, y, z) = pal.stone;
            if (heights && heights->size() >= 256) (*heights)[z * 16 + x] = static_cast<short>(target + 1);
            extended = true;
        }
    }
    if (!extended) return false;
    if (cfg->decoration.enabled) decoration::paintSurface(chunk, terrain, binding, cfg, paintRiverBars);

    // 下方仍交给原版提交。上方用区块局部高度写入，随后由原版统一计算光照高度图。
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) {
            std::copy_n(&terrain.at(x, base.bottom, z), lower, &base.at(x, base.bottom, z));
            for (int y = base.end; y < end; ++y) {
                auto* block = terrain.at(x, y, z);
                if (block != pal.air)
                    chunk.setBlockSimple({static_cast<uchar>(x), ChunkLocalHeight{static_cast<short>(y - base.bottom)},
                                          static_cast<uchar>(z)}, *block);
            }
        }
    }
    return true;
}

// 同一轮原版装饰可以在邻块种树。按树根所属区块缓存地表采样，
// 生命周期限于本线程的装饰调用，不影响玩家种树或催熟树苗。
struct TreePlacementArea {
    ::ChunkViewSource& view;
    core::GeneratorBinding binding;
    std::shared_ptr<Config const> const& config;
    ::OverworldGeneratorMultinoise* generator;
    std::unordered_map<::ChunkPos, VillageChunk> villages;
    std::optional<::BlockSource> region;
    ::LevelChunk* sampledChunk{};
    std::unique_ptr<ChunkDecorator> sampled;

    VillageChunk const& villageAt(::BlockSource& source, ::ChunkPos const& cp) {
        auto [it, added] = villages.try_emplace(cp);
        if (added) it->second = planVillages(*generator, source, cp, binding.seed);
        return it->second;
    }

    bool allows(::IBlockWorldGenAPI const& target, ::BlockPos const& foot) {
        if (foot.y <= target.getMinHeight()) return false;
        if (!region) region.emplace(*view.mLevel, *view.mDimension, view, false, true, false, false);
        if (generator && villageAt(*region, ChunkPos{foot}).excludesTree(foot.x, foot.z)) return false;
        if (!config->decoration.enabled) return true;
        auto const& base = target.getBlock({foot.x, foot.y - 1, foot.z});
        if (palette().barrenTreeBase.contains(base)) return false;
        auto* chunk = region->getChunkAt(foot);
        if (!chunk) return true;
        if (sampledChunk != chunk) {
            sampledChunk = chunk;
            sampled = std::make_unique<ChunkDecorator>(*chunk, *region, binding.seed, binding.noises, config);
            sampled->prepareTreeSites();
        }
        return sampled->allowsTreeAt(foot);
    }
};

thread_local TreePlacementArea* treePlacementArea = nullptr;

LL_TYPE_INSTANCE_HOOK(
    TreeDecorationScopeHook, ::ll::memory::HookPriority::Normal, ::OverworldGenerator,
    &OverworldGenerator::$decorationPostProcessChunk, bool, ::ChunkViewSource& view
) {
    auto const config = ConfigManager::getInstance().snapshot();
    bool const villages = config->overworld.enabled && config->overworld.villages;
    if (!config->enabled || (!config->decoration.enabled && !villages)) return origin(view);
    auto const& ctx = core::WorldContext::getInstance();
    auto binding = ctx.find(this);
    if (!binding) binding = core::GeneratorBinding{ctx.latestSeed(core::DimensionKind::Overworld)};
    // 只有多噪声主世界生成器绑定了地形噪声。
    auto* generator = villages && binding->noises ? static_cast<OverworldGeneratorMultinoise*>(
        static_cast<OverworldGenerator*>(this)) : nullptr;
    if (!generator && !config->decoration.enabled) return origin(view);
    TreePlacementArea area{view, *binding, config, generator};
    struct RestoreScope {
        TreePlacementArea* previous;
        ~RestoreScope() { treePlacementArea = previous; }
    } restore{std::exchange(treePlacementArea, &area)};
    return origin(view);
}

using TreePositionCheck = bool (*)(::IBlockWorldGenAPI const&, ::BlockPos const&, ::TreeHelper::TreeParams const&);
LL_STATIC_HOOK(
    NaturalTreePositionHook, ::ll::memory::HookPriority::Normal,
    static_cast<TreePositionCheck>(&::TreeHelper::isValidTreePosition), bool,
    ::IBlockWorldGenAPI const& target, ::BlockPos const& pos, ::TreeHelper::TreeParams const& params
) {
    return origin(target, pos, params) && (!treePlacementArea || treePlacementArea->allows(target, pos));
}

LL_STATIC_HOOK(
    NaturalTreeSpawnHook, ::ll::memory::HookPriority::Normal, &::TreeHelper::prepareSpawn, bool,
    ::IBlockWorldGenAPI const& target, ::BlockPos const& pos, int height,
    ::std::vector<::BlockDescriptor> const& growOn, ::std::vector<::BlockDescriptor> const& growThrough
) {
    return origin(target, pos, height, growOn, growThrough)
        && (!treePlacementArea || treePlacementArea->allows(target, pos));
}

// 此入口紧随整个 BiomeSurfaceSystem，所有专用 SurfaceBuilder 都已完成，加载期特征尚未落块。
LL_TYPE_INSTANCE_HOOK(TerrainSurfaceHook, ll::memory::HookPriority::Normal, OverworldGenerator,
    &OverworldGenerator::$decorateWorldGenLoadChunk, void, Biome const& biome, LevelChunk& chunk,
    BlockVolumeTarget& target, Random& random, ChunkPos const& cp) {
    auto cfg = ConfigManager::getInstance().snapshot();
    if (cfg->enabled && (cfg->decoration.enabled || cfg->overworld.enabled)) {
        auto binding = core::WorldContext::getInstance().find(this);
        BlockVolume& box = target.mBlockVolume;
        TerrainVolume volume(box);
        if (binding && volume.isChunk() && !chunkPosNeedsBlending(cp)) {
            bool const paintRiverBars = cfg->overworld.enabled && cfg->rivers.enabled;
            if (!paintHighMountains(chunk, box, *binding, cfg, paintRiverBars) && cfg->decoration.enabled)
                decoration::paintSurface(chunk, volume, *binding, cfg, paintRiverBars);
        }
    }
    origin(biome, chunk, target, random, cp);
}

LL_TYPE_INSTANCE_HOOK(
    TerrainDecorationHook,
    ::ll::memory::HookPriority::Normal,
    ::OverworldGeneratorMultinoise,
    &OverworldGeneratorMultinoise::$decorateWorldGenPostProcess,
    void,
    ::Biome const& biome,
    ::LevelChunk& chunk,
    ::BlockSource& region,
    ::Random& random
) {
    origin(biome, chunk, region, random);
    auto const config = ConfigManager::getInstance().snapshot();
    if (!config->enabled) return;
    auto const& ctx     = core::WorldContext::getInstance();
    auto const  binding = ctx.find(this);
    auto const& cp      = chunk.mPosition.get();
    VillageChunk local;
    auto const* village = &local;
    if (binding && config->overworld.enabled && config->overworld.villages) {
        if (treePlacementArea && treePlacementArea->generator == static_cast<OverworldGeneratorMultinoise*>(this))
            village = &treePlacementArea->villageAt(region, cp);
        else local = planVillages(*this, region, cp, binding->seed);
    }
    if (config->decoration.enabled) {
        uint64_t const seed = binding ? binding->seed : ctx.latestSeed(core::DimensionKind::Overworld);
        auto const* noises = binding ? binding->noises : nullptr;
        if (!chunkPosNeedsBlending(cp)) {
            auto const breach = noises
                ? BreachSite::sample(config, cp.x * 16, cp.z * 16, seed, *noises) : std::nullopt;
            ChunkDecorator decorator{chunk, region, seed, noises, config, village};
            decorator.run(breach);
            if (config->overworld.enabled && config->decoration.waysideSites && !breach && binding)
                decorator.placeWaysideSite(*this);
        }
    }
    village->place(region, cp);
}

} // namespace

DecorationHooks decorationHooks() { return gHooks; }

void registerTerrainDecorationHook() {
    gHooks.strongholds = registerStrongholdHook();
    gHooks.residents = registerVillageResidentHooks();
    gHooks.water = registerHighWaterHook();
    gHooks.surface = TerrainSurfaceHook::hook() == 0;
    bool const position = NaturalTreePositionHook::hook() == 0;
    bool const spawn = NaturalTreeSpawnHook::hook() == 0;
    bool const scope = TreeDecorationScopeHook::hook() == 0;
    gHooks.trees = position && spawn && scope;
    gHooks.decoration = TerrainDecorationHook::hook() == 0;
    auto const cfg = ConfigManager::getInstance().snapshot();
    if (cfg->enabled && cfg->overworld.enabled && cfg->overworld.villages) inspectVillageTemplates(true);
}

void unregisterTerrainDecorationHook() {
    TerrainDecorationHook::unhook();
    unregisterStrongholdHook();
    unregisterVillageResidentHooks();
    TreeDecorationScopeHook::unhook();
    NaturalTreeSpawnHook::unhook();
    NaturalTreePositionHook::unhook();
    TerrainSurfaceHook::unhook();
    unregisterHighWaterHook();
    gHooks = {};
}

} // namespace terra_reshape::worldgen
