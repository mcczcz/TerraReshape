#include "WorldGen/Overworld/Villages.h"

#include "WorldGen/Overworld/VillagePlan.h"

#include "Config/ConfigManager.h"
#include "Core/WorldContext.h"
#include "ll/api/memory/Hook.h"
#include "mc/world/actor/ActorDefinitionIdentifier.h"
#include "mc/world/actor/Mob.h"
#include "mc/world/level/BlockSource.h"
#include "mc/world/level/Level.h"
#include "mc/world/level/Spawner.h"
#include "mc/world/level/block/Block.h"

#include "mc/world/level/levelgen/WorldGenerator.h"
#include <algorithm>
#include <cmath>

namespace terra_reshape::worldgen {

namespace {

using namespace village;

bool spawnVillageGuard(BlockSource& region, int x, int y, int z) {
    // 四种广场共用模板门向。以钟为参照，选钟亭和长凳之间的开阔铺面。
    for (int dx : {-2, 2}) {
        for (int dz : {-2, 2}) {
            if (region.getBlock({x + dx, y + 1, z + dz}).getTypeName() != "minecraft:bell") continue;
            ActorDefinitionIdentifier golem("minecraft:iron_golem");
            Vec3                      spawn{float(x - dz / 2) + 0.5f, float(y), float(z + dx / 2) + 0.5f};
            return region.getLevel().getSpawner().spawnMob(region, golem, nullptr, spawn, false, true, false)
                != nullptr;
        }
    }
    return false;
}

void populateHomes(WorldGenerator const& gen, BlockSource& region, BoundingBox const& area) {
    auto cfg = ConfigManager::getInstance().snapshot();
    if (!cfg->enabled || !cfg->overworld.enabled || !cfg->overworld.villages) return;
    auto binding = core::WorldContext::getInstance().find(&gen);
    if (!binding || !binding->noises || binding->dimension != core::DimensionKind::Overworld) return;
    auto* marker = material("structure_void");
    auto* base   = material("cobblestone");
    if (!marker || !base) return;
    for (int cx = area.min.x >> 4; cx <= area.max.x >> 4; ++cx) {
        for (int cz = area.min.z >> 4; cz <= area.max.z >> 4; ++cz) {
            auto center = candidateCenter(cell(cx), cell(cz), binding->seed);
            auto cp = chunkOf(center);
            if (std::max(std::abs(cx - cp.x), std::abs(cz - cp.z)) > villageRadius) continue;
            auto roll = villageRoll(binding->seed, cell(cx), cell(cz));
            auto history = historyFor(roll);
            bool infected = history == History::Infected;
            bool square = cp == ChunkPos{cx, cz};
            if (history == History::Abandoned || (square && infected)) continue;
            auto [x, z] = square ? center : homeAnchor({cx, cz}, roll);
            if (x < area.min.x || x > area.max.x || z < area.min.z || z > area.max.z) continue;
            // 粗树冠有时盖过房顶，扫描本列以识别已保存的住宅标记。
            for (int y = std::min<int>(area.max.y, region.getMaxHeight() - 2);
                 y >= std::max<int>(area.min.y, region.getMinHeight() + 2);
                 --y) {
                BlockPos pending{x, y - 2, z};
                if (&region.getBlock(pending) != marker || !region.getBlock({x, y, z}).isAir()) continue;
                if (square) {
                    if (spawnVillageGuard(region, x, y, z))
                        region.setBlockAndRetainCompatibleBlockActor(pending, *base, 2);
                    break;
                }
                // 住宅都在入住点旁留一张床。按四种朝向识别，勿消费其它结构的空位方块。
                constexpr Point adjacent[] = {
                    {1,  0 },
                    {-1, 0 },
                    {0,  1 },
                    {0,  -1}
                };
                if (std::ranges::none_of(adjacent, [&](Point d) {
                        return region.getBlock({x + d.first, y, z + d.second}).getTypeName() == "minecraft:bed";
                    }))
                    continue;
                ActorDefinitionIdentifier villager(infected ? "minecraft:zombie_villager_v2:from_village" : "minecraft:villager_v2");
                auto*                     resident =
                    region.getLevel()
                        .getSpawner()
                        .spawnMob(region, villager, nullptr, {x + 0.5f, float(y), z + 0.5f}, false, true, false);
                if (resident && infected) resident->setPersistent();
                if (resident) region.setBlockAndRetainCompatibleBlockActor(pending, *base, 2);
                break;
            }
        }
    }
}

using PopulateChunk = void (WorldGenerator::*)(BlockSource&, int, int, Random&);
LL_TYPE_INSTANCE_HOOK(
    VillageResidentsHook,
    ll::memory::HookPriority::Normal,
    WorldGenerator,
    static_cast<PopulateChunk>(&WorldGenerator::$postProcessMobsAt),
    void,
    BlockSource& region,
    int          west,
    int          north,
    Random&      random
) {
    origin(region, west, north, random);
    populateHomes(
        *this,
        region,
        {
            {west,      region.getMinHeight(),     north     },
            {west + 15, region.getMaxHeight() - 1, north + 15}
    }
    );
}
using PopulateArea = void (WorldGenerator::*)(BlockSource&, BoundingBox const&) const;
LL_TYPE_INSTANCE_HOOK(
    VillageAreaResidentsHook,
    ll::memory::HookPriority::Normal,
    WorldGenerator,
    static_cast<PopulateArea>(&WorldGenerator::$postProcessMobsAt),
    void,
    BlockSource&       region,
    BoundingBox const& area
) {
    origin(region, area);
    populateHomes(*this, region, area);
}

} // namespace

bool registerVillageResidentHooks() {
    bool const chunk = VillageResidentsHook::hook() == 0;
    bool const area = VillageAreaResidentsHook::hook() == 0;
    return chunk && area;
}

void unregisterVillageResidentHooks() {
    VillageAreaResidentsHook::unhook();
    VillageResidentsHook::unhook();
    village::clearPlanCache();
}

} // namespace terra_reshape::worldgen
