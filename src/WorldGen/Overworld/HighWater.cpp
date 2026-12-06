#include "WorldGen/Overworld/Hydrology.h"
#include "WorldGen/Overworld/TerrainVolume.h"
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

    // 多取一圈真实世界坐标，区块交界处的堤岸和跌水由同一组河段决定。
    std::array<WaterColumn, 18 * 18> columns{};
    auto col = [&](int x, int z) -> WaterColumn& { return columns[(x + 1) * 18 + z + 1]; };
    for (int x = -1; x <= 16; ++x) {
        for (int z = -1; z <= 16; ++z) {
            int const wx = cp.x * 16 + x, wz = cp.z * 16 + z;
            auto& c = col(x, z);
            c.lake = lakeAt(wx, wz, binding.seed, cfg->decoration.tarnChance, binding.noises);
            if (!c.lake.level && cfg->overworld.canyonDepth > 0)
                c.river = riverStageAt(cfg, *binding.noises, wx, wz, binding.seed);
        }
    }

    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) {
            auto const& [lake, river] = col(x, z);
            int bank = 0;
            bool lip = false;
            for (auto [dx, dz] : {std::pair{-1, 0}, {1, 0}, {0, -1}, {0, 1}}) {
                int const other = col(x + dx, z + dz).river.level;
                bank = std::max(bank, other);
                lip |= other > 0 && other < river.level;
            }
            int const level = lake.level ? lake.level : river.level;
            bool const pool = lake.level ? lake.interior && std::floor(lake.bedY) < level : level > 63;
            bool const lakeRim = lake.level && lake.bank >= 0.99f;
            if (!pool && !lakeRim && bank <= 63) continue;
            int const oldTop = volume.top(x, z, air);
            int top = oldTop;
            if (pool && level < volume.end && level > volume.bottom + 1) {
                int const bed = std::max(volume.bottom, lake.level ? static_cast<int>(std::floor(lake.bedY))
                                                                   : level - river.depth);
                // 湖底一直封到本湖最深点以下。相邻列深度不同，也不会横向打开洞穴。
                int const seal = std::max(volume.bottom, level - (lake.level ? 24 : 9));
                for (int y = seal; y <= bed; ++y) volume.at(x, y, z) = stone;
                for (int y = bed + 1; y <= level; ++y) volume.at(x, y, z) = water;
                for (int y = level + 1; y <= oldTop; ++y) volume.at(x, y, z) = air;
                if (!lake.level && lip && flowing && tick) {
                    volume.at(x, level, z) = flowing;
                    tick({cp.x * 16 + x, level, cp.z * 16 + z}, *flowing, 1);
                }
                top = level;
            } else if (lakeRim || (!level && bank > 63)) {
                int const rim = std::min(volume.end - 1, lakeRim ? level + 1 : bank);
                int const base = std::max(volume.bottom, rim - (lakeRim ? 25 : 10));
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
    if (!cfg->enabled || !cfg->overworld.enabled || !cfg->decoration.enabled || !volume.isChunk()
        || (cfg->overworld.canyonDepth <= 0 && cfg->decoration.tarnChance <= 0) || chunkPosNeedsBlending(cp))
        return origin(box, cp, cache, aquifer, std::move(tick), beards, heights);
    // 原版拥有传入回调的移动权。转交其引用包装，出口仍可登记跌水更新。
    origin(box, cp, cache, aquifer, tick ? TickUpdate(std::ref(tick)) : TickUpdate{}, beards, heights);
    auto binding = core::WorldContext::getInstance().find(this);
    if (binding && binding->noises) fillHighWater(volume, cp, heights, tick, cfg, *binding);
}

} // namespace

void registerHighWaterHook() { HighWaterHook::hook(); }
void unregisterHighWaterHook() { HighWaterHook::unhook(); }

} // namespace terra_reshape::worldgen
