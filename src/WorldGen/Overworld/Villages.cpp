#include "WorldGen/Overworld/Villages.h"

#include "WorldGen/Overworld/VillagePlan.h"

#include "Config/ConfigManager.h"
#include "ll/api/service/Bedrock.h"
#include "WorldGen/Decoration/Palette.h"
#include "mc/world/actor/ActorDefinitionIdentifier.h"
#include "mc/world/level/BlockPalette.h"
#include "mc/world/level/BlockSource.h"
#include "mc/world/level/Level.h"
#include "mc/world/level/block/Block.h"
#include "mc/world/level/block/VanillaStates.h"
#include "mc/world/level/block/WeirdoDirection.h"
#include "mc/world/level/block/states/BlockStateVariant.h"
#include "mc/world/level/chunk/LevelChunk.h"
#include "mc/world/level/dimension/Dimension.h"
#include "mc/world/level/levelgen/structure/StructureFeature.h"
#include "mc/world/level/levelgen/structure/StructureManager.h"
#include "mc/world/level/levelgen/structure/StructureSettings.h"
#include "mc/world/level/levelgen/structure/StructureTemplate.h"
#include "mc/world/level/levelgen/structure/VanillaStructureFeatureType.h"
#include "mc/world/level/levelgen/structure/VillageStart.h"
#include "mc/world/level/levelgen/v1/OverworldGeneratorMultinoise.h"
#include "mc/world/level/storage/LevelStorage.h"
#include "mod/Global.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <mutex>

namespace terra_reshape::worldgen {

using namespace village;

namespace {

struct PlanKey {
    OverworldGeneratorMultinoise* generator;
    uint64_t                      seed;
    int                           x, z;
    bool                          native;
    auto                          operator<=>(PlanKey const&) const = default;
};
std::mutex                                     cacheMutex;
std::map<PlanKey, std::shared_ptr<Plan const>> plans;
std::shared_ptr<Config const>                  planConfig;

bool templatesReady(Level& level, Plan const& plan);

template <class Make>
std::shared_ptr<Plan const> cached(PlanKey key, std::shared_ptr<Config const> const& cfg, BlockSource& region, Make make) {
    {
        std::lock_guard lock(cacheMutex);
        if (planConfig != cfg) {
            plans.clear();
            planConfig = cfg;
        }
        if (auto it = plans.find(key); it != plans.end()) return it->second;
    }
    // 自然生成和定位共用已检查的规划，任何一栋缺失都不能先清林、修路。
    auto plan = make();
    if (!templatesReady(region.getLevel(), plan)) plan = {};
    auto built = std::make_shared<Plan const>(std::move(plan));
    std::lock_guard lock(cacheMutex);
    if (planConfig == cfg) {
        if (plans.size() >= 512) plans.clear();
        return plans.emplace(key, built).first->second;
    }
    return built;
}

} // namespace

void village::clearPlanCache() {
    std::lock_guard lock(cacheMutex);
    plans.clear();
    planConfig.reset();
}

Block const* village::material(std::string_view id) {
    return Block::tryGetFromRegistry(HashedString{"minecraft:" + std::string(id)}).as_ptr();
}

namespace {

StructureTemplate& villageTemplate(Level& level, VillageStyle const& style, std::string_view name) {
    auto              manager = level.getStructureManager();
    std::string       id      = "terrareshape:village/" + std::string(style.name) + "/" + std::string(name);
    static std::mutex templateMutex;
    std::lock_guard   lock(templateMutex);
    auto&             building = manager->getOrCreate(id);
    if (building.rawSize().x == 0) {
        manager->load(building, level.getServerResourcePackManager(), nullptr);
    }
    return building;
}

bool validTemplate(BlockPos size) {
    // 北侧中央为入口，整栋模板由一个区块放置。高度另按村址的世界上界判断。
    return size.x >= 3 && size.z >= 3 && size.x <= 15 && size.z <= 15 && size.y >= 3 && size.y <= 384
        && size.x % 2 && size.z % 2;
}

} // namespace

BlockPos village::templateSize(Level& level, VillageStyle const& style, std::string_view name) {
    auto size = villageTemplate(level, style, name).rawSize();
    return validTemplate(size) ? size : BlockPos{0, 0, 0};
}

namespace {

bool templatesReady(Level& level, Plan const& plan) {
    return std::ranges::all_of(plan.lots, [&](Lot const& lot) {
        return templateSize(level, *plan.style, lot.name) == lot.size;
    });
}

std::string villageKey(std::string_view style, Point p) {
    return fmt::format("terrareshape:village/{}/{}/{}", style, p.first, p.second);
}

void render(Plan const& plan, BlockSource& region, ChunkPos cp) {
    if (plan.lots.empty() && plan.lanes.empty()) return;
    if (!templatesReady(region.getLevel(), plan)) return;
    auto* paving = material(plan.style->paving);
    auto* base   = material(plan.style->foundation);
    auto* air    = material("air");
    if (!paving || !base || !air) return;
    auto put = [&](Point p, int y, Block const& b) {
        region.setBlockAndRetainCompatibleBlockActor({p.first, y, p.second}, b, 2);
    };
    // 修剪从外侧伸进来的低枝和藤蔓，保留高处树冠与相邻建筑的木柱。
    auto trim = [&](Point p, int bottom, int top) {
        for (int y = bottom; y <= top; ++y) {
            auto const& name = region.getBlock({p.first, y, p.second}).getTypeName();
            if (name.ends_with("_leaves") || name == "minecraft:leaves" || name == "minecraft:leaves2"
                || name == "minecraft:vine") put(p, y, *air);
        }
    };
    for (auto const& lot : plan.lots) {
        int rx = lot.radiusX() + 1, rz = lot.radiusZ() + 1;
        for (int dx = -rx; dx <= rx; ++dx) {
            for (int dz = -rz; dz <= rz; ++dz) {
                if (std::abs(dx) != rx && std::abs(dz) != rz) continue;
                auto p = shift(lot.center, {dx, dz}, 1);
                if (chunkOf(p) == cp) trim(p, lot.floor, lot.floor + lot.size.y - 1);
            }
        }
    }
    auto support = [&](Point p, int y, int depth = 8) {
        for (int n = 1; n <= depth; ++n) {
            BlockPos pos{p.first, y - n, p.second};
            if (region.isSolidBlockingBlock(pos)) break;
            put(p, y - n, *base);
        }
    };
    bool stilts = plan.style == &marsh || plan.style == &jungle;
    auto* stairs = material(stilts ? "jungle_stairs" : plan.style->name == "desert" ? "sandstone_stairs"
                                          : plan.style->name == "snowy" ? "spruce_stairs" : "stone_stairs");
    auto* decking = material(plan.style->name == "snowy" || plan.style->name == "taiga" ? "spruce_planks" : "oak_planks");
    auto* mud = plan.history == History::Flooded ? material("mud") : nullptr;
    auto* roots = plan.history == History::Flooded ? material("muddy_mangrove_roots") : nullptr;
    for (auto const& [p, lane] : plan.lanes) {
        if (chunkOf(p) != cp) continue;
        auto* surface = paving;
        if (stairs && lane.uphill != Point{}) {
            auto dir = lane.uphill.first > 0  ? WeirdoDirection::East
                     : lane.uphill.first < 0  ? WeirdoDirection::West
                     : lane.uphill.second > 0 ? WeirdoDirection::South
                                              : WeirdoDirection::North;
            // 沿用默认正放直梯，只设置高半阶的朝向。
            if (auto step = stairs->setState(VanillaStates::WeirdoDirection(), static_cast<int>(dir)))
                surface = step.as_ptr();
        }
        if (lane.overWater && lane.uphill == Point{} && !stilts && decking) surface = decking;
        // 原版桥常只有三格宽，四格间隔可能整段错过桥墩。
        int spacing = lane.originalGround ? 3 : 4;
        if ((!stilts && !lane.overWater) || (p.first % spacing == 0 && p.second % spacing == 0))
            support(p, lane.y, lane.originalGround ? std::max(1, lane.y - *lane.originalGround) : 8);
        // 退水后岸边留下泥带，水上的栈桥只在边缘露出树根，不截断走道。
        if (mud && lane.uphill == Point{}) {
            if (!lane.overWater && positionSeed(0x4d5544, p.first >> 1, p.second >> 1) % 3 == 0) surface = mud;
            if (lane.overWater && roots && (p.first + p.second) % 5 == 0
                && (!plan.lanes.contains({p.first + 1, p.second}) || !plan.lanes.contains({p.first, p.second + 1})))
                put(p, lane.y - 1, *roots);
        }
        put(p, lane.y, *surface);
        for (int dy = 1; dy <= 3; ++dy) put(p, lane.y + dy, *air);
        trim(p, lane.y + 4, lane.y + 5);
        // 深挖时清到原街面，遇到非地形方块就停，保留上方结构。
        if (lane.originalGround) {
            for (int y = lane.y + 4; y <= *lane.originalGround; ++y) {
                auto const& block = region.getBlock({p.first, y, p.second});
                if (block.isAir()) continue;
                if (!decoration::palette().ground.contains(block) && block.getTypeName() != "minecraft:grass_path")
                    break;
                put(p, y, *air);
            }
        }
    }
    for (auto const& lot : plan.lots) {
        if (chunkOf(lot.center) != cp) continue;
        auto& building = villageTemplate(region.getLevel(), *plan.style, lot.name);
        int rx = lot.radiusX(), rz = lot.radiusZ();
        for (int dx = -rx; dx <= rx; ++dx)
            for (int dz = -rz; dz <= rz; ++dz)
                if (!stilts || ((std::abs(dx) == rx || dx % 4 == 0) && (std::abs(dz) == rz || dz % 4 == 0)))
                    support(shift(lot.center, {dx, dz}, 1), lot.floor);
        Rotation          rotation = lot.outward.first > 0  ? Rotation::Clockwise90
                                   : lot.outward.first < 0  ? Rotation::CounterClockwise90
                                   : lot.outward.second > 0 ? Rotation::Clockwise180
                                                            : Rotation::None;
        StructureSettings settings{};
        settings.setPaletteName("default");
        settings.mIgnoreEntities = true;
        settings.mIntegrityValue = 100.0f;
        settings.mRotation       = rotation;
        settings.mStructureSize  = building.rawSize();
        settings.setPivot({0, 0, 0});
        BlockPos min{lot.center.first - rx, lot.floor, lot.center.second - rz};
        auto     bounds = building.getTransformedBounds({0, 0, 0}, settings);
        building.placeInWorld(region, region.getLevel().getBlockPalette(), min - bounds.min, settings, nullptr, false);
        bool abandoned = plan.history == History::Abandoned;
        bool infected = plan.history == History::Infected;
        if (abandoned || infected) {
            // 保留屋顶和床位让僵尸在室内避光。废屋的窗洞与破损屋檐按宅地独立分布。
            auto* web = material("web");
            for (int dx = -rx; dx <= rx; ++dx) {
                for (int dz = -rz; dz <= rz; ++dz) {
                    auto p = shift(lot.center, {dx, dz}, 1);
                    auto wear = positionSeed(0x5255494e, p.first, p.second);
                    for (int dy = 1; dy < lot.size.y; ++dy) {
                        auto y = lot.floor + dy;
                        auto const& id = region.getBlock({p.first, y, p.second}).getTypeName();
                        if (id == "minecraft:lantern") put(p, y, *air);
                        else if (id == "minecraft:glass_pane" && wear % 3 != 0)
                            put(p, y, web && (wear & 1) ? *web : *air);
                        else if (abandoned && dy >= 4 && (std::abs(dx) == rx || std::abs(dz) == rz)
                                 && id.ends_with("_planks") && wear % 3 == 0)
                            put(p, y, *air);
                    }
                }
            }
            auto corner = shift(lot.center, {rx, rz}, 1);
            if (web && region.getBlock({corner.first, lot.floor + 1, corner.second}).isAir())
                put(corner, lot.floor + 1, *web);
        } else if (plan.history != History::Normal) {
            if (plan.history == History::Snowbound) {
                auto const& snow = decoration::palette().snowLayers;
                for (int dx = -rx; dx <= rx; ++dx) {
                    for (int dz = -rz; dz <= rz; ++dz) {
                        auto p = shift(lot.center, {dx, dz}, 1);
                        int y = lot.floor + lot.size.y - 1;
                        while (y >= lot.floor + 3 && region.getBlock({p.first, y, p.second}).isAir()) --y;
                        if (y < lot.floor + 3 || y + 1 >= region.getMaxHeight()) continue;
                        if (!region.isSolidBlockingBlock({p.first, y, p.second})
                            || !region.getBlock({p.first, y + 1, p.second}).isAir()) continue;
                        auto depth = (dx < 0 ? 3 : 1) + positionSeed(0x534e4f57, p.first, p.second) % 3;
                        if (snow[depth]) put(p, y + 1, *snow[depth]);
                    }
                }
            }
            // 只装饰路口以外的外角，空出正门和入住列。
            for (int sign : {-1, 1}) {
                auto [dx, dz] = lot.outward;
                Point p = shift(lot.center, {rx * (dx ? -dx : sign), rz * (dz ? -dz : sign)}, 1);
                if (!region.getBlock({p.first, lot.floor + 1, p.second}).isAir()) continue;
                auto id = plan.history == History::Snowbound ? "snow"
                        : plan.history == History::Flooded ? "mud"
                        : plan.history == History::Remote ? "hay_block" : "decorated_pot";
                if (plan.history == History::Prosperous && sign > 0
                    && region.getBlock({p.first, lot.floor + 2, p.second}).isAir()) {
                    if (auto* post = material("oak_fence")) put(p, lot.floor + 1, *post);
                    if (auto* lamp = material("lantern")) put(p, lot.floor + 2, *lamp);
                } else if (auto* detail = material(id)) put(p, lot.floor + 1, *detail);
            }
        }
        if (lot.name == "square") {
            for (int dx : {-2, 2})
                for (int dz : {-2, 2}) {
                    if (region.getBlock({lot.center.first + dx, lot.floor + 2, lot.center.second + dz}).getTypeName()
                        != "minecraft:bell")
                        continue;
                    auto& storage = region.getLevel().getLevelStorage();
                    auto  key     = villageKey(plan.style->name, lot.center);
                    if (!infected && !abandoned && !storage.hasKey(key, DBHelpers::Category::WorldFeature)) {
                        if (auto* marker = material("structure_void")) put(lot.center, lot.floor - 1, *marker);
                    }
                    storage.saveData(key, std::to_string(lot.floor + 1), DBHelpers::Category::WorldFeature);
                    logger.info(
                        tr("villages.generated", plan.style->name, lot.center.first, lot.floor + 1, lot.center.second)
                    );
                }
        }
        if (!abandoned && std::ranges::find(homes, lot.name) != homes.end()) {
            // 随区块保存入住标记。村民在原版生成实体阶段创建，避免在异步装饰阶段写入实体系统。
            if (auto* marker = material("structure_void")) put(lot.center, lot.floor - 1, *marker);
        }
    }
}

std::shared_ptr<Plan const> settlement(
    OverworldGeneratorMultinoise&        gen,
    BlockSource&                         region,
    Point                                center,
    uint64_t                             seed,
    StructureFeature&                    villages,
    std::shared_ptr<Config const> const& cfg
) {
    auto        cp = chunkOf(center);
    constexpr int reach = villageRadius * 16 + 40;
    BoundingBox area{
        {center.first - reach, region.getMinHeight(),     center.second - reach},
        {center.first + reach, region.getMaxHeight() - 1, center.second + reach}
    };
    bool occupied = false;
    villages.foreachIntersectingStructureStart(area, [&](StructureStart& start) { occupied |= start.isValid(); });
    if (occupied || gen.chunkPosNeedsBlending(cp)) return {};
    return cached({&gen, seed, cp.x, cp.z, false}, cfg, region, [&] {
        return newVillage(gen, region, center, villageRoll(seed, cell(cp.x), cell(cp.z)));
    });
}

} // namespace

VillageTemplates inspectVillageTemplates(bool report) {
    VillageTemplates result;
    auto level = ll::service::getLevel();
    if (!level || !level->getServerResourcePackManager()) return result;
    auto check = [&](VillageStyle const& style, std::string_view name) {
        ++result.total;
        auto const& building = villageTemplate(*level, style, name);
        if (validTemplate(building.rawSize())) ++result.loaded;
        else if (report) {
            auto const size = building.rawSize();
            logger.warn(tr("villages.invalid_template", style.name, name, size.x, size.y, size.z));
        }
    };
    for (auto style : {&plateau, &alpine, &marsh, &jungle}) {
        check(*style, "square");
        for (auto name : homes) check(*style, name);
        for (auto name : facilities) check(*style, name);
        for (auto name : style->buildings) check(*style, name);
    }
    for (auto const& style : extensions) {
        for (auto name : style.buildings) check(style, name);
        check(style, "barn");
    }
    return result;
}

VillageChunk planVillages(OverworldGeneratorMultinoise& gen, BlockSource& region, ChunkPos const& cp, uint64_t seed) {
    auto cfg = ConfigManager::getInstance().snapshot();
    if (!cfg->enabled || !cfg->overworld.enabled || !cfg->overworld.villages || gen.chunkPosNeedsBlending(cp)) return {};
    auto* features = gen.getStructureFeatureOfType(VanillaStructureFeatureType::Village());
    if (!features) return {};
    int                        ox = cp.x * 16, oz = cp.z * 16;
    int                        gx = cell(cp.x), gz = cell(cp.z);
    Point                      center    = candidateCenter(gx, gz, seed);
    ChunkPos                   candidate = chunkOf(center);
    bool                       nearby    = std::max(std::abs(candidate.x - cp.x), std::abs(candidate.z - cp.z)) <= villageRadius + 1;
    std::vector<NativeVillage> native;
    std::vector<std::shared_ptr<Plan const>> streetPlans;
    BoundingBox                              search{
        {ox - 32, region.getMinHeight(),     oz - 32},
        {ox + 47, region.getMaxHeight() - 1, oz + 47}
    };
    features->foreachIntersectingStructureStart(search, [&](StructureStart& base) {
        if (!base.isValid()) return;
        if (!overlaps({ox + 8, oz + 8}, 40, base.boundingBox.get())) return;
        // 同一村庄覆盖多个区块，只在首次规划时展开旧拼图的道路方块。
        {
            std::lock_guard lock(cacheMutex);
            if (planConfig == cfg) {
                auto it = plans.find({&gen, seed, base.chunkX, base.chunkZ, true});
                if (it != plans.end()) {
                    streetPlans.push_back(it->second);
                    return;
                }
            }
        }
        auto village = readStreets(static_cast<VillageStart const&>(base));
        if (village.style) native.push_back(std::move(village));
    });
    for (auto const& village : native) {
        auto plan = cached({&gen, seed, village.start.x, village.start.z, true}, cfg, region, [&] {
            return extendVillage(gen, region, village, positionSeed(seed, village.start.x, village.start.z));
        });
        streetPlans.push_back(std::move(plan));
    }
    if (nearby) {
        if (auto plan = settlement(gen, region, center, seed, *features, cfg)) streetPlans.push_back(std::move(plan));
    }
    VillageChunk result;
    // 按树根所在区块裁剪，邻块的树冠也要给门廊和路面留出空间。
    auto reserve = [&](Point p, int rx, int rz) {
        int x = p.first - ox, z = p.second - oz;
        for (int i = std::max(0, x - rx); i <= std::min(15, x + rx); ++i)
            for (int j = std::max(0, z - rz); j <= std::min(15, z + rz); ++j)
                result.treeClearance.set(i * 16 + j);
    };
    for (auto const& plan : streetPlans) {
        if (plan->lots.empty() && plan->lanes.empty()) continue;
        bool intersects = false;
        for (auto const& lot : plan->lots) {
            int rx = lot.radiusX(), rz = lot.radiusZ();
            reserve(lot.center, rx + 4, rz + 4);
            intersects |= lot.center.first + rx + 1 >= ox && lot.center.first - rx - 1 <= ox + 15
                       && lot.center.second + rz + 1 >= oz && lot.center.second - rz - 1 <= oz + 15;
        }
        for (auto const& [p, lane] : plan->lanes) {
            reserve(p, 3, 3);
            intersects |= chunkOf(p) == cp;
        }
        if (intersects) result.plans.push_back(plan);
    }
    return result;
}

void VillageChunk::place(BlockSource& region, ChunkPos const& cp) const {
    for (auto const& plan : plans) render(*plan, region, cp);
}

std::optional<VillageLocation>
locateVillage(Dimension& dimension, uint64_t seed, int x, int z, std::string_view style) {
    // 命令入口已经核实该生成器有主世界多噪声绑定。
    auto& gen      = *static_cast<OverworldGeneratorMultinoise*>(dimension.mWorldGenerator);
    auto& region   = dimension.getBlockSourceFromMainChunkSource();
    auto& source   = region.getChunkSource();
    auto* features = gen.getStructureFeatureOfType(VanillaStructureFeatureType::Village());
    if (!features) return {};
    auto               cfg = ConfigManager::getInstance().snapshot();
    int                gx = cell(x >> 4), gz = cell(z >> 4);
    std::vector<Point> points;
    for (int dx = -3; dx <= 3; ++dx)
        for (int dz = -3; dz <= 3; ++dz) points.push_back(candidateCenter(gx + dx, gz + dz, seed));
    auto distance = [&](Point p) { return (p.first - x) * (p.first - x) + (p.second - z) * (p.second - z); };
    std::ranges::sort(points, {}, distance);
    for (auto p : points) {
        std::string stored;
        if (region.getLevel()
                .getLevelStorage()
                .loadData(villageKey(style, p), stored, DBHelpers::Category::WorldFeature)) {
            int y{};
            auto [end, error] = std::from_chars(stored.data(), stored.data() + stored.size(), y);
            if (error == std::errc{} && end == stored.data() + stored.size())
                return VillageLocation{p.first, y, p.second, true};
        }
        auto* candidate = candidateStyle(gen, p);
        if (!candidate || candidate->name != style) continue;
        auto cp    = chunkOf(p);
        auto chunk = source.getAvailableChunk(cp);
        if (!chunk && source.isChunkSaved(cp)) chunk = source.getOrLoadChunk(cp, ChunkSource::LoadMode::None, true);
        if (chunk) {
            // 广场的钟位于四种旋转之一；钟下是该村型的台座，脚下是广场地面。
            for (int y = region.getMinHeight() + 2; y < region.getMaxHeight(); ++y) {
                for (int dx : {-2, 2})
                    for (int dz : {-2, 2}) {
                        BlockPos pos{p.first + dx, y, p.second + dz};
                        auto     block = [&](int dy) -> Block const& {
                            return chunk->getBlock(ChunkBlockPos(pos + BlockPos{0, dy, 0}, region.getMinHeight()));
                        };
                        std::string_view base = candidate == &marsh   ? "minecraft:mangrove_planks"
                                              : candidate == &plateau ? "minecraft:smooth_sandstone"
                                              : candidate == &jungle  ? "minecraft:mossy_cobblestone"
                                                                      : "minecraft:cobblestone";
                        if (block(0).getTypeName() == "minecraft:bell" && block(-1).getTypeName() == base)
                            return VillageLocation{p.first, y - 1, p.second, true};
                    }
            }
            continue;
        }
        if (source.isChunkSaved(cp) || source.getExistingChunk(cp)) continue;
        auto plan = settlement(gen, region, p, seed, *features, cfg);
        if (!plan || plan->lots.empty()) continue;
        // 已经探索过的相邻宅地也不会再触发生成。
        bool complete = std::ranges::all_of(plan->lots, [&](Lot const& lot) {
            auto lotChunk = chunkOf(lot.center);
            return !source.isChunkSaved(lotChunk) && !source.getExistingChunk(lotChunk);
        });
        if (complete) {
            std::set<Point> streets;
            for (auto const& [point, lane] : plan->lanes) streets.emplace(point.first >> 4, point.second >> 4);
            complete = std::ranges::none_of(streets, [&](Point c) {
                ChunkPos street{c.first, c.second};
                return source.isChunkSaved(street) || source.getExistingChunk(street);
            });
        }
        if (complete) return VillageLocation{p.first, plan->lots.front().floor + 1, p.second, false};
    }
    return {};
}

} // namespace terra_reshape::worldgen
