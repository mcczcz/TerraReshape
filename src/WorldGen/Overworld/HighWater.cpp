#include "WorldGen/Overworld/Hydrology.h"
#include "WorldGen/Overworld/TerrainVolume.h"
#include "WorldGen/Overworld/VolumeLandforms.h"
#include "WorldGen/Overworld/CaveOverhaul.h"
#include "Core/WorldContext.h"
#include "mod/Global.h"
#include "ll/api/memory/Hook.h"
#include "mc/world/level/levelgen/v1/OverworldGeneratorMultinoise.h"
#include <array>
#include <cmath>

namespace terra_reshape::worldgen {
namespace {

using TickUpdate = std::function<void(BlockPos const&, Block const&, int)>;
struct WaterColumn {
    LakeColumn lake;
    RiverStage river;
};

void fillHighWater(TerrainVolume const& volume, ChunkPos const& cp, std::vector<short>* heights,
                   TickUpdate const& tick, std::shared_ptr<Config const> const& cfg, core::GeneratorBinding binding) {
    static auto* const stone = Block::tryGetFromRegistry("minecraft:stone").as_ptr();
    static auto* const air = Block::tryGetFromRegistry("minecraft:air").as_ptr();
    static auto* const water = Block::tryGetFromRegistry("minecraft:water").as_ptr();
    static auto* const flowing = Block::tryGetFromRegistry("minecraft:flowing_water").as_ptr();
    if (!water || !stone || !air) return;

    // 多取一圈世界坐标，识别跨区块的河段跌水。
    std::array<WaterColumn, 18 * 18> columns{};
    auto col = [&](int x, int z) -> WaterColumn& { return columns[(x + 1) * 18 + z + 1]; };
    for (int x = -1; x <= 16; ++x) {
        for (int z = -1; z <= 16; ++z) {
            int const wx = cp.x * 16 + x, wz = cp.z * 16 + z;
            auto& c = col(x, z);
            c.lake = lakeAt(cfg, *binding.noises, wx, wz, binding.seed);
            if (!c.lake.level && cfg->overworld.canyonDepth > 0)
                c.river = riverStageAt(cfg, *binding.noises, wx, wz, binding.seed);
        }
    }

    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) {
            auto const& [lake, river] = col(x, z);
            bool const pool = lake.level ? lake.interior && std::floor(lake.bedY) < lake.level : river.level > 63;
            bool const lakeRim = lake.level && lake.bank >= 0.99f;
            if (!pool && !lakeRim) continue;
            int const oldTop = volume.top(x, z, air);
            // 宏观纵坡只给出河水上限。实际地面更低时，就地挖浅槽，岸外保留天然坡面。
            int const level = lake.level ? lake.level : std::min(river.level, oldTop - 1);
            if (!lake.level && level <= 63) continue;
            int top = oldTop;
            bool lakeOutlet = false;
            if (lake.level && lake.interior && lake.distance > 0.72f) {
                for (auto [dx, dz] : {std::pair{-1, 0}, std::pair{1, 0}, std::pair{0, -1}, std::pair{0, 1}}) {
                    auto const outside = lakeAt(cfg, *binding.noises, cp.x * 16 + x + dx, cp.z * 16 + z + dz, binding.seed);
                    if (!outside.level && drainageSurfaceY(*cfg, *binding.noises, cp.x * 16 + x + dx,
                                                           cp.z * 16 + z + dz, binding.seed) < lake.level - 1) {
                        lakeOutlet = true;
                        break;
                    }
                }
            }
            if (pool && level < volume.end && level > volume.bottom + 1) {
                int const bed = std::max(volume.bottom, lake.level ? static_cast<int>(std::floor(lake.bedY))
                                                                   : level - river.depth);
                // 湖底一直封到本湖最深点以下。相邻列深度不同，也不会横向打开洞穴。
                int const seal = lake.level ? std::max(volume.bottom, level - 24) : bed;
                for (int y = seal; y <= bed; ++y) volume.at(x, y, z) = stone;
                for (int y = bed + 1; y <= level; ++y) volume.at(x, y, z) = water;
                for (int y = level + 1; y <= oldTop; ++y) volume.at(x, y, z) = air;
                if (lakeOutlet && flowing) {
                    volume.at(x, level, z) = flowing;
                    if (tick) tick({cp.x * 16 + x, level, cp.z * 16 + z}, *volume.at(x, level, z), 1);
                }
                if (!lake.level && flowing && tick) {
                    bool lip = false;
                    for (auto [dx, dz] : {std::pair{-1, 0}, {1, 0}, {0, -1}, {0, 1}}) {
                        int const downstream = col(x + dx, z + dz).river.level;
                        lip |= downstream > 0 && downstream < level;
                    }
                    bool const rapid = river.rapids > 0.35f;
                    if (lip || rapid) volume.at(x, level, z) = flowing;
                    if (lip || rapid || level < river.level)
                        tick({cp.x * 16 + x, level, cp.z * 16 + z}, *volume.at(x, level, z), 1);
                }
                top = level;
            } else if (lakeRim) {
                int const rim = std::min(volume.end - 1, level + 1);
                int const base = std::max(volume.bottom, rim - 25);
                for (int y = base; y <= rim; ++y) volume.at(x, y, z) = stone;
                top = std::max(oldTop, rim);
            }
            if (heights && heights->size() >= 256) (*heights)[z * 16 + x] = static_cast<short>(top + 1);
        }
    }
}

LL_TYPE_INSTANCE_HOOK(HighWaterHook, ll::memory::HookPriority::Normal, OverworldGeneratorMultinoise,
    &OverworldGeneratorMultinoise::$_prepareHeights, void, BlockVolume& box, ChunkPos const& cp,
    ChunkLocalNoiseCache const& cache, Aquifer* aquifer, TickUpdate&& tick, bool beards, std::vector<short>* heights) {
    auto cfg = ConfigManager::getInstance().snapshot();
    TerrainVolume volume(box);
    bool const water = cfg->decoration.enabled && (cfg->overworld.canyonDepth > 0 || cfg->decoration.tarnChance > 0);
    bool const cleanup = cfg->overworld.volumetricTerrain && (cfg->landforms.enabled || cfg->coast.enabled)
                      && isOverworldCaveHookActive();
    if (!cfg->enabled || !cfg->overworld.enabled || (!water && !cleanup) || !volume.isChunk() || chunkPosNeedsBlending(cp))
        return origin(box, cp, cache, aquifer, std::move(tick), beards, heights);
    // 原版拥有传入回调的移动权。转交其引用包装，出口仍可登记跌水更新。
    origin(box, cp, cache, aquifer, tick ? TickUpdate(std::ref(tick)) : TickUpdate{}, beards, heights);
    auto binding = core::WorldContext::getInstance().find(this);
    if (binding && binding->noises) {
        if (cleanup) removeDetachedStone(volume, cp.x * 16, cp.z * 16, heights, cfg, binding->seed, *binding->noises);
        if (water) fillHighWater(volume, cp, heights, tick, cfg, *binding);
    }
}

} // namespace

void registerHighWaterHook() { HighWaterHook::hook(); }
void unregisterHighWaterHook() { HighWaterHook::unhook(); }

} // namespace terra_reshape::worldgen
