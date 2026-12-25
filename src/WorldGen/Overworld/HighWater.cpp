#include "WorldGen/Overworld/Hydrology.h"
#include "WorldGen/Overworld/TerrainVolume.h"
#include "WorldGen/Overworld/VolumeLandforms.h"
#include "WorldGen/Overworld/CaveOverhaul.h"
#include "Core/WorldContext.h"
#include "mod/Global.h"
#include "ll/api/memory/Hook.h"
#include "mc/world/level/levelgen/v1/OverworldGeneratorMultinoise.h"
#include "mc/world/level/block/BlockProperty.h"
#include <array>
#include <cmath>

namespace terra_reshape::worldgen {
namespace {

using TickUpdate = std::function<void(BlockPos const&, Block const&, int)>;
struct WaterColumn {
    LakeColumn lake;
    RiverStage river;
    WaterProfile profile{};
};

WaterColumn sampleWater(std::shared_ptr<Config const> const& cfg, OverworldNoises3d const& noises,
                        int x, int z, uint64_t seed) noexcept {
    WaterColumn c;
    if (cfg->decoration.tarnChance > 0) c.lake = lakeAt(cfg, noises, x, z, seed);
    if (c.lake.wet()) {
        int level = c.lake.waterLevel(c.lake.channelLevel);
        c.profile = {level, static_cast<int>(std::floor(c.lake.bottomAt(level)))};
    } else if (!c.lake.level && cfg->rivers.enabled) {
        c.river = riverStageAt(cfg, noises, x, z, seed);
        if (c.river.level) c.profile = {c.river.level, c.river.level - c.river.depth};
    }
    return c;
}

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
            col(x, z) = sampleWater(cfg, *binding.noises, wx, wz, binding.seed);
        }
    }

    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) {
            auto const& [lake, river, profile] = col(x, z);
            int const plannedLevel = profile.level;
            bool const pool = lake.wet() || river.level > 63;
            bool const lakeRim = !pool && lake.level && lake.bank >= 0.99f;
            if (!pool && !lakeRim) continue;
            int const oldTop = volume.top(x, z, air);
            // 入湖一侧与湖面齐平，外侧逐渐接回受实际地面限制的河水位。
            int const level = lake.level ? lake.waterLevel(oldTop - 1) : std::min(river.level, oldTop - 1);
            if (!lake.level && level <= 63) continue;
            // 只修补邻列水体能够接触的空隙。保留已有固体、矿脉及封层以下的含水层。
            auto sealBed = [&](int bedY) {
                int base = bedY - 2;
                for (auto [dx, dz] : {std::pair{-1, 0}, {1, 0}, {0, -1}, {0, 1}}) {
                    auto const& next = col(x + dx, z + dz).profile;
                    if (next.level > 63) base = std::min(base, next.bed - 1);
                }
                for (int y = std::max(volume.bottom, base); y <= bedY; ++y) {
                    auto& block = volume.at(x, y, z);
                    if (block == air || block == water || block == flowing
                        || (block && block->hasProperty(BlockProperty::Liquid))) block = stone;
                }
            };
            int top = oldTop;
            if (pool && level < volume.end && level > volume.bottom + 1) {
                int const bed = std::max(volume.bottom, lake.level ? static_cast<int>(std::floor(lake.bottomAt(level)))
                                                                   : level - river.depth);
                sealBed(bed);
                for (int y = bed + 1; y <= level; ++y) volume.at(x, y, z) = water;
                for (int y = level + 1; y <= oldTop; ++y) volume.at(x, y, z) = air;
                if ((!lake.level || lake.channelLevel) && flowing && tick) {
                    bool lip = false;
                    for (auto [dx, dz] : {std::pair{-1, 0}, {1, 0}, {0, -1}, {0, 1}}) {
                        int const downstream = col(x + dx, z + dz).profile.level;
                        lip |= downstream > 0 && downstream < level;
                    }
                    bool const rapid = river.rapids > 0.35f;
                    if (lip || rapid) volume.at(x, level, z) = flowing;
                    if (lip || rapid || level < plannedLevel)
                        tick({cp.x * 16 + x, level, cp.z * 16 + z}, *volume.at(x, level, z), 1);
                }
                top = level;
            } else if (lakeRim) {
                int const rim = std::min(volume.end - 1, level + 1);
                sealBed(rim);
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
    bool const water = cfg->rivers.enabled || cfg->decoration.tarnChance > 0;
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

WaterProfile plannedWater(std::shared_ptr<Config const> const& cfg, OverworldNoises3d const& noises,
                          int x, int z, uint64_t seed) noexcept {
    auto p = sampleWater(cfg, noises, x, z, seed).profile;
    return p.level > 63 ? p : WaterProfile{};
}

bool registerHighWaterHook() { return HighWaterHook::hook() == 0; }
void unregisterHighWaterHook() { HighWaterHook::unhook(); }

} // namespace terra_reshape::worldgen
