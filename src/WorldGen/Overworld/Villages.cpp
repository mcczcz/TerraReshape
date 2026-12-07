#include "WorldGen/Overworld/Villages.h"

#include "Config/ConfigManager.h"
#include "Core/Noise/Noise.h"
#include "Core/WorldContext.h"
#include "ll/api/memory/Hook.h"
#include "mc/world/actor/ActorDefinitionIdentifier.h"
#include "mc/world/level/BlockPalette.h"
#include "mc/world/level/BlockSource.h"
#include "mc/world/level/Level.h"
#include "mc/world/level/Spawner.h"
#include "mc/world/level/biome/Biome.h"
#include "mc/world/level/biome/GetBiomeOptions.h"
#include "mc/world/level/biome/source/BiomeSource.h"
#include "mc/world/level/block/BlockVolume.h"
#include "mc/world/level/block/VanillaStates.h"
#include "mc/world/level/block/states/BlockStateVariant.h"
#include "mc/world/level/chunk/LevelChunk.h"
#include "mc/world/level/dimension/Dimension.h"
#include "mc/world/level/levelgen/structure/LegacyStructureBlockInfo.h"
#include "mc/world/level/levelgen/structure/LegacyStructureTemplate.h"
#include "mc/world/level/levelgen/structure/PoolElementStructurePiece.h"
#include "mc/world/level/levelgen/structure/StructureFeature.h"
#include "mc/world/level/levelgen/structure/StructureManager.h"
#include "mc/world/level/levelgen/structure/StructureSettings.h"
#include "mc/world/level/levelgen/structure/StructureTemplate.h"
#include "mc/world/level/levelgen/structure/VanillaStructureFeatureType.h"
#include "mc/world/level/levelgen/structure/VillageStart.h"
#include "mc/world/level/levelgen/structure/structurepools/StructurePoolElement.h"
#include "mc/world/level/levelgen/v1/OverworldGeneratorMultinoise.h"
#include "mc/world/level/storage/LevelStorage.h"
#include "mod/Global.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <map>
#include <mutex>
#include <optional>
#include <queue>
#include <set>
#include <string_view>
#include <unordered_map>

namespace terra_reshape::worldgen {
namespace {

struct VillageStyle {
    std::string_view                name, paving, foundation;
    std::array<std::string_view, 3> buildings;
};
constexpr VillageStyle plateau{
    "plateau",
    "gravel",
    "sandstone",
    {"stoneworks", "granary", "cistern"}
};
constexpr VillageStyle alpine{
    "alpine",
    "cobblestone",
    "cobblestone",
    {"wayhouse", "sheepfold", "woodshed"}
};
constexpr VillageStyle marsh{
    "marsh",
    "mangrove_planks",
    "mangrove_log",
    {"fishery", "boat_shed", "net_loft"}
};
constexpr VillageStyle jungle{
    "jungle",
    "jungle_planks",
    "jungle_log",
    {"fletcher", "map_room", "cocoa_garden"}
};
constexpr VillageStyle extensions[] = {
    {"plains",  "grass_path",       "cobblestone",  {"bakery", "market", "kitchen_garden"}       },
    {"desert",  "smooth_sandstone", "sandstone",    {"courtyard", "caravan_stop", "pottery_kiln"}},
    {"savanna", "grass_path",       "stone",        {"stockyard", "drying_barn", "dye_yard"}     },
    {"taiga",   "grass_path",       "cobblestone",  {"woodworks", "hunters_lodge", "sawmill"}    },
    {"snowy",   "spruce_planks",    "stone_bricks", {"warmhouse", "winter_store", "repair_shop"} },
};

VillageStyle const* styleFor(std::string_view biome) {
    if (biome == "terrareshape:plateau") return &plateau;
    if (biome == "terrareshape:alpine_meadow" || biome == "terrareshape:treeline") return &alpine;
    if (biome == "terrareshape:oxbow_wetland" || biome == "minecraft:swampland" || biome == "swampland"
        || biome == "minecraft:mangrove_swamp" || biome == "mangrove_swamp")
        return &marsh;
    if (biome.starts_with("minecraft:")) biome.remove_prefix(10);
    if (biome == "jungle" || biome == "bamboo_jungle" || biome == "jungle_edge" || biome == "terrareshape:karst"
        || biome == "terrareshape:doline_meadow")
        return &jungle;
    return nullptr;
}

using Point = std::pair<int, int>;
Point    shift(Point p, Point d, int n) { return {p.first + d.first * n, p.second + d.second * n}; }
Point    normal(Point d) { return {-d.second, d.first}; }
ChunkPos chunkOf(Point p) { return {p.first >> 4, p.second >> 4}; }
uint64_t positionSeed(uint64_t seed, int x, int z) {
    return noise::deriveSeed(seed, (uint64_t(uint32_t(x)) << 32) | uint32_t(z));
}

struct Surface {
    int  ground, top;
    bool valid;
};

// 读取未加建筑地基的实际密度体积，水面和河床分别记录。只为候选村址计算，规划期间每块只取一次。
class Survey {
public:
    Survey(OverworldGeneratorMultinoise& g, BlockSource& r) : generator(g), region(r) {}
    Surface at(Point p) {
        auto cp             = chunkOf(p);
        auto [it, inserted] = maps.try_emplace(cp);
        if (inserted && !generator.chunkPosNeedsBlending(cp)) {
            auto*                     air    = Block::tryGetFromRegistry("minecraft:air").as_ptr();
            int                       bottom = region.getMinHeight(), height = region.getMaxHeight() - bottom;
            std::vector<Block const*> blocks(256 * height, air);
            BlockVolume               volume{};
            volume.mBlocks->mBegin = blocks.data();
            volume.mBlocks->mEnd   = blocks.data() + blocks.size();
            volume.mWidth = volume.mDepth = 16;
            volume.mHeight                = height;
            volume.mDimensionBottom       = bottom;
            volume.mInitBlock             = air;
            generator.prepareHeights(volume, cp, nullptr, false);
            for (int col = 0; col < 256; ++col) {
                auto** column = blocks.data() + col * height;
                int    y      = height - 1;
                while (y >= 0 && (!column[y] || column[y] == air)) --y;
                int top = y;
                while (y >= 0 && column[y]
                       && (column[y]->getTypeName() == "minecraft:water"
                           || column[y]->getTypeName() == "minecraft:flowing_water"))
                    --y;
                if (y < 3 || y + 10 >= height) continue;
                bool solid = true;
                for (int dy = 0; dy <= 2; ++dy) {
                    auto* block  = column[y - dy];
                    solid       &= block && block != air && block->getTypeName().find("lava") == std::string::npos;
                }
                it->second[col] = {bottom + y, bottom + top, solid};
            }
        }
        return it->second[(p.first & 15) * 16 + (p.second & 15)];
    }

private:
    OverworldGeneratorMultinoise&                          generator;
    BlockSource&                                           region;
    std::unordered_map<ChunkPos, std::array<Surface, 256>> maps;
};

struct Lot {
    Point            center;
    int              floor;
    Point            outward; // 门口指向街道
    std::string_view name;
};
struct Lane {
    int                y;
    Point              uphill{};
    bool               overWater{};
    std::optional<int> originalGround;
};
int   cell(int chunk) { return chunk >= 0 ? chunk / 36 : (chunk + 1) / 36 - 1; }
Point candidateCenter(int gx, int gz, uint64_t seed) {
    auto roll = positionSeed(seed ^ 0x56494c4cULL, gx, gz);
    return {(gx * 36 + 5 + int(roll % 26)) * 16 + 8, (gz * 36 + 5 + int((roll >> 16) % 26)) * 16 + 8};
}

VillageStyle const* candidateStyle(WorldGenerator& gen, Point center) {
    auto y = gen.getPreliminarySurfaceLevel({center.first >> 2, center.second >> 2});
    if (!y) return nullptr;
    auto* biome = gen.getBiomeSource()._getBiome({
        BlockPos{center.first, *y + 8, center.second},
        true
    });
    return biome ? styleFor(biome->mHash->getString()) : nullptr;
}
struct Plan {
    VillageStyle const*   style{};
    std::vector<Lot>      lots;
    std::map<Point, Lane> lanes;
};

std::optional<int> lotFloor(Survey& survey, Point p, VillageStyle const& style) {
    int lo = 10000, hi = -10000;
    for (int x = -4; x <= 4; x += 2) {
        for (int z = -4; z <= 4; z += 2) {
            auto s = survey.at({p.first + x, p.second + z});
            if (!s.valid || s.top - s.ground > (&style == &marsh ? 4 : 0)) return {};
            lo = std::min(lo, s.ground);
            hi = std::max(hi, s.top);
        }
    }
    if (hi - lo > (&style == &alpine || &style == &marsh ? 4 : 2)) return {};
    return hi + (&style == &marsh || &style == &jungle);
}

// 从已连通的路口出发。任何一处无法接上，整段撤回，避免留下断桥或悬门。
bool road(Plan& plan, Survey& survey, Point start, Point dir, int distance, int startY, std::optional<int> endY = {}) {
    std::vector<int> profile{startY};
    int              overWater = 0;
    for (int i = 1; i <= distance; ++i) {
        auto p = shift(start, dir, i);
        auto s = survey.at(p);
        if (!s.valid || s.top - s.ground > 4) return false;
        overWater = s.top > s.ground ? overWater + 1 : 0;
        if (overWater > 7 && plan.style != &marsh) return false;
        int target = s.top + (plan.style == &marsh || plan.style == &jungle || s.top != s.ground);
        if (!plan.lots.empty() && plan.lots.front().name == "square") {
            auto const& square = plan.lots.front();
            if (std::abs(p.first - square.center.first) <= 4 && std::abs(p.second - square.center.second) <= 4)
                target = square.floor;
        }
        if (auto existing = plan.lanes.find(p); existing != plan.lanes.end()) target = existing->second.y;
        if (i == distance && endY) target = *endY;
        int y = std::clamp(target, profile.back() - 1, profile.back() + 1);
        if (endY && std::abs(*endY - y) > distance - i) {
            y = profile.back() + (*endY > profile.back() ? 1 : -1);
        }
        if (std::abs(y - target) > 2 || (i == distance && endY && y != *endY)) return false;
        profile.push_back(y);
    }
    std::map<Point, Lane> proposed;
    for (int i = 0; i <= distance; ++i) {
        int   y = profile[i];
        Point uphill{};
        if (i < distance && profile[i + 1] > y) uphill = dir;
        else if (i > 0 && profile[i - 1] > y) uphill = {-dir.first, -dir.second};
        for (int side = -1; side <= 1; ++side) {
            Point p = shift(shift(start, dir, i), normal(dir), side);
            auto  s = survey.at(p);
            if (!s.valid || s.top - s.ground > 4 || s.ground < y - 6 || s.top > y + 2) return false;
            auto existing = plan.lanes.find(p);
            if (existing != plan.lanes.end() && existing->second.y != y) return false;
            proposed.emplace(p, Lane{y, uphill, s.top > s.ground});
        }
    }
    plan.lanes.merge(proposed);
    return true;
}

bool connectLot(Plan& plan, Survey& survey, Point junction, Point dir, int roadY, int doorY) {
    if (road(plan, survey, junction, dir, 11, roadY, doorY)) return true;
    if (plan.style != &alpine) return false;
    // 利用两排宅地之间的六格空带折返，转角放在同一高程的平台上。
    for (int sign : {-1, 1}) {
        Point side    = shift({0, 0}, normal(dir), sign);
        Point corner  = shift(junction, side, 6);
        Point upper   = shift(corner, dir, 10);
        Point landing = shift(junction, dir, 10);
        Plan  trial   = plan;
        if (!road(trial, survey, junction, side, 6, roadY)) continue;
        if (!road(trial, survey, corner, dir, 10, trial.lanes.at(corner).y)) continue;
        if (!road(trial, survey, upper, {-side.first, -side.second}, 6, trial.lanes.at(upper).y, doorY)) continue;
        if (!road(trial, survey, landing, dir, 1, doorY, doorY)) continue;
        plan.lanes.swap(trial.lanes);
        return true;
    }
    return false;
}

Plan newVillage(OverworldGeneratorMultinoise& gen, BlockSource& region, Point center, uint64_t roll) {
    Plan plan;
    plan.style = candidateStyle(gen, center);
    if (!plan.style) return {};
    Survey survey(gen, region);
    auto   floor = lotFloor(survey, center, *plan.style);
    if (!floor) return {};
    if (plan.style == &plateau) {
        for (Point d : {
                 Point{1,  0 },
                 {-1, 0 },
                 {0,  1 },
                 {0,  -1}
        }) {
            auto rim = survey.at(shift(center, d, 12));
            if (!rim.valid || rim.ground < *floor - 5) return {};
        }
    }
    auto relief = [&](Point dir) {
        return std::abs(survey.at(shift(center, dir, 16)).top - *floor)
             + std::abs(survey.at(shift(center, dir, -16)).top - *floor);
    };
    int   dx = relief({1, 0}), dz = relief({0, 1});
    Point axis = (dx < dz || (dx == dz && (roll & 1))) ? Point{1, 0} : Point{0, 1};
    plan.lots.push_back({center, *floor, normal(axis), "square"});
    int homes = 0, jobs = 0, landmarks = 0;
    int targetLots = plan.style == &alpine ? 6 + roll % 3 : 7 + roll % 4;
    // 住宅与职业建筑混排；每个分支独立试放，从中心向外延伸。
    auto addLots = [&](Point junction, int junctionY) {
        for (int side : {-1, 1}) {
            if (int(plan.lots.size()) >= targetLots) break;
            Point dir = shift({0, 0}, normal(axis), side);
            auto  p   = shift(junction, dir, 16);
            auto  y   = lotFloor(survey, p, *plan.style);
            if (!y || !connectLot(plan, survey, junction, dir, junctionY, *y)) continue;
            std::string_view name;
            if (homes < 2 || (jobs > 0 && homes < jobs + 1)) {
                name = (homes++ + (roll >> 4)) % 2 ? "house" : "longhouse";
            } else if (jobs < 2 || landmarks) {
                name = plan.style->buildings[jobs++ % 2];
            } else {
                name = plan.style->buildings[2];
                ++landmarks;
            }
            plan.lots.push_back({
                p,
                *y,
                {-dir.first, -dir.second},
                name
            });
        }
    };
    addLots(center, *floor);
    for (int sign : {-1, 1}) {
        Point d     = shift({0, 0}, axis, sign);
        auto  start = center;
        int   y     = *floor;
        for (int step = 0; step < 2 && int(plan.lots.size()) < targetLots; ++step) {
            Point junction = shift(start, d, 16);
            if (!road(plan, survey, start, d, 16, y)) break;
            y = plan.lanes.at(junction).y;
            addLots(junction, y);
            start = junction;
        }
    }
    if (homes < 2 || jobs < 1) return {};
    if (plan.style == &marsh) {
        bool shore = false, water = false;
        for (auto const& [point, lane] : plan.lanes) {
            shore |= !lane.overWater && survey.at(point).ground >= lane.y - 1;
            water |= lane.overWater;
        }
        if (!shore || !water) return {};
    }
    return plan;
}

struct NativePiece {
    BoundingBox                          bounds;
    std::vector<std::pair<Point, Point>> sockets;
};
struct NativeVillage {
    VillageStyle const*      style{};
    ChunkPos                 start;
    std::vector<NativePiece> pieces;
    std::set<Point>          pavement;
    std::map<Point, int>     entrances;
};

bool streetSurface(std::string_view block) {
    return block == "minecraft:grass_path" || block == "minecraft:smooth_sandstone"
        || block == "minecraft:hardened_clay" || block == "minecraft:dirt";
}

bool overlaps(Point p, int radius, BoundingBox const& box) {
    return p.first + radius >= box.min.x && p.first - radius <= box.max.x && p.second + radius >= box.min.z
        && p.second - radius <= box.max.z;
}

NativeVillage readStreets(VillageStart const& start) {
    NativeVillage village{
        nullptr,
        {start.chunkX, start.chunkZ},
        {}
    };
    if (!start.isValid() || start.mIsAbandoned) return village;
    // VillageStart 的组装工厂为每个旧拼图生成 VillagePiece，包含街道、宅地和装饰。
    for (auto const& piece : start.pieces.get()) {
        auto const&      placed  = static_cast<PoolElementStructurePiece const&>(*piece);
        auto const&      element = placed.mElement;
        std::string_view path    = element.mLocation.get();
        if (path.find("/zombie/") != path.npos) return {};
        if (!village.style) {
            auto prefix = path.find("village/");
            if (prefix != path.npos) {
                auto tail = path.substr(prefix + 8);
                for (auto const& style : extensions)
                    if (tail.substr(0, tail.find('/')) == style.name) village.style = &style;
            }
        }
        NativePiece nativePiece{piece->mBoundingBox.get(), {}};
        bool        street = path.find("/streets/") != path.npos;
        if (element.mTemplate->has_value()) {
            auto const& loaded = **element.mTemplate;
            auto        rotate = [&](Point offset) {
                for (int turn = 0; turn < int(placed.mRotation); ++turn) offset = normal(offset);
                return offset;
            };
            auto worldPoint = [&](BlockPos const& local) {
                return shift({placed.mPosition->x, placed.mPosition->z}, rotate({local.x, local.z}), 1);
            };
            if (street) {
                auto* legacy =
                    std::get_if<std::reference_wrapper<LegacyStructureTemplate>>(&loaded.mStructureVariant.get());
                if (legacy) {
                    for (auto const& tile : legacy->get().mBlockInfo.get())
                        if (streetSurface(tile.mBlock.getTypeName())) village.pavement.insert(worldPoint(tile.mPos));
                }
            }
            for (auto const& marker : (*element.mTemplate)->getJigsawMarkers()) {
                auto p = worldPoint(marker.mPos);
                if (street && marker.mFinalBlock && streetSurface(marker.mFinalBlock->getTypeName()))
                    village.pavement.insert(p);
                auto const& pool = marker.mEditorData->mTargetPool.get();
                if (!marker.mBlock || !(pool.ends_with("/houses") || pool.ends_with("/streets"))) continue;
                int             facing = marker.mBlock->getState<int>(VanillaStates::FacingDirection()).value_or(-1);
                constexpr Point directions[] = {
                    {0,  -1},
                    {0,  1 },
                    {-1, 0 },
                    {1,  0 }
                };
                if (facing < 2 || facing > 5) continue;
                Point d = rotate(directions[facing - 2]);
                if (street) {
                    village.pavement.insert(p);
                    if (pool.ends_with("/houses")) nativePiece.sockets.emplace_back(p, d);
                } else if (pool.ends_with("/streets")) {
                    int floor = placed.mPosition->y + marker.mPos->y;
                    if (marker.mFinalBlock && marker.mFinalBlock->isAir()) --floor;
                    village.entrances.emplace(shift(p, d, 1), floor);
                }
            }
        }
        village.pieces.push_back(std::move(nativePiece));
    }
    return village;
}

// 在实际街面（含转角、岔路和跨区块接头）上传播每格一级的坡度限制。
// 两侧高程包络取中点，山坡两端分摊挖方和填方；宅门和广场入口优先固定。
std::map<Point, int> streetGrades(NativeVillage const& village, Survey& survey, Plan& plan) {
    constexpr Point dirs[] = {
        {1,  0 },
        {-1, 0 },
        {0,  1 },
        {0,  -1}
    };
    std::map<Point, int> heights, anchors;
    for (Point p : village.pavement) {
        auto s = survey.at(p);
        if (!s.valid) continue;
        heights[p] = s.top;
        if (auto door = village.entrances.find(p); door != village.entrances.end()) anchors.emplace(p, door->second);
    }
    // 最低上界 min(h(q)+距离)；取负可用同一过程得到最高下界。
    auto envelope = [&](int sign, std::map<Point, int> const& seeds) {
        std::map<Point, int> result;
        using Entry = std::pair<int, Point>;
        std::priority_queue<Entry, std::vector<Entry>, std::greater<Entry>> queue;
        for (auto [p, y] : seeds) {
            result[p] = sign * y;
            queue.emplace(sign * y, p);
        }
        while (!queue.empty()) {
            auto [y, p] = queue.top();
            queue.pop();
            if (result.at(p) != y) continue;
            for (auto dir : dirs) {
                auto q = shift(p, dir, 1);
                if (!heights.contains(q)) continue;
                auto [it, added] = result.try_emplace(q, y + 1);
                if (!added && it->second <= y + 1) continue;
                it->second = y + 1;
                queue.emplace(y + 1, q);
            }
        }
        return result;
    };
    auto                 upper = envelope(1, heights), lower = envelope(-1, heights);
    auto                 doorUpper = envelope(1, anchors), doorLower = envelope(-1, anchors);
    std::map<Point, int> grades;
    for (auto [p, original] : heights) {
        int y = (upper.at(p) - lower.at(p)) / 2;
        if (doorUpper.contains(p)) {
            int lo = -doorLower.at(p), hi = doorUpper.at(p);
            y = lo <= hi ? std::clamp(y, lo, hi) : (lo + hi) / 2;
        }
        grades[p] = y;
    }
    for (auto [p, y] : grades) {
        bool  repair = y != heights.at(p);
        Point uphill{};
        for (auto dir : dirs) {
            auto q = shift(p, dir, 1);
            if (!grades.contains(q)) continue;
            repair |= grades.at(q) != heights.at(q);
            if (grades.at(q) < y) uphill = {-dir.first, -dir.second};
        }
        if (repair) {
            auto s = survey.at(p);
            plan.lanes.emplace(p, Lane{y, uphill, s.top > s.ground, s.ground});
        }
    }
    return grades;
}

Plan extendVillage(
    OverworldGeneratorMultinoise& gen,
    BlockSource&                  region,
    NativeVillage const&          village,
    uint64_t                      roll
) {
    Plan   plan{village.style};
    Survey survey(gen, region);
    auto   grades = streetGrades(village, survey, plan);
    int    limit  = std::min(3, 1 + int(village.pieces.size()) / 16);
    for (size_t i = 0; i < village.pieces.size() && int(plan.lots.size()) < limit; ++i) {
        auto const& piece = village.pieces[(i + roll % village.pieces.size()) % village.pieces.size()];
        for (auto const& [edge, d] : piece.sockets) {
            // 建筑保持在同一区块内。短入户路可以跨界，分别由两边生成。
            int   reach = 0;
            Point p{};
            for (int n = 7; n <= 24; ++n) {
                p = shift(edge, d, n);
                if (!overlaps(p, 4, piece.bounds)
                    && chunkOf({p.first - 4, p.second - 4}) == chunkOf({p.first + 4, p.second + 4})) {
                    reach = n;
                    break;
                }
            }
            if (!reach) continue;
            bool blocked = false;
            for (auto const& neighbor : village.pieces) {
                if (&piece == &neighbor) continue;
                blocked |= overlaps(p, 5, neighbor.bounds);
                for (int n = 1; !blocked && n < reach - 4; ++n)
                    blocked |= overlaps(shift(edge, d, n), 1, neighbor.bounds);
            }
            for (auto const& lot : plan.lots)
                blocked |= std::abs(p.first - lot.center.first) <= 9 && std::abs(p.second - lot.center.second) <= 9;
            for (auto const& [point, lane] : plan.lanes)
                blocked |= std::abs(p.first - point.first) <= 4 && std::abs(p.second - point.second) <= 4;
            if (blocked) continue;
            auto floor = lotFloor(survey, p, *plan.style);
            auto grade = grades.find(edge);
            if (!floor || grade == grades.end()) continue;
            if (!road(plan, survey, edge, d, reach - 5, grade->second, *floor)) continue;
            size_t choice = (plan.lots.size() + (roll >> 8)) % plan.style->buildings.size();
            plan.lots.push_back({
                p,
                *floor,
                {-d.first, -d.second},
                plan.style->buildings[choice]
            });
            break;
        }
    }
    return plan;
}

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

template <class Make>
std::shared_ptr<Plan const> cached(PlanKey key, std::shared_ptr<Config const> const& cfg, Make make) {
    {
        std::lock_guard lock(cacheMutex);
        if (planConfig != cfg) {
            plans.clear();
            planConfig = cfg;
        }
        if (auto it = plans.find(key); it != plans.end()) return it->second;
    }
    auto            built = std::make_shared<Plan const>(make());
    std::lock_guard lock(cacheMutex);
    if (planConfig == cfg) {
        if (plans.size() >= 512) plans.clear();
        return plans.emplace(key, built).first->second;
    }
    return built;
}

Block const* material(std::string_view id) {
    return Block::tryGetFromRegistry(HashedString{"minecraft:" + std::string(id)}).as_ptr();
}

StructureTemplate& villageTemplate(BlockSource& region, VillageStyle const& style, std::string_view name) {
    auto              manager = region.getLevel().getStructureManager();
    std::string       id      = "terrareshape:village/" + std::string(style.name) + "/" + std::string(name);
    static std::mutex templateMutex;
    std::lock_guard   lock(templateMutex);
    auto&             building = manager->getOrCreate(id);
    if (building.rawSize().x == 0) {
        auto& level = region.getLevel();
        manager->load(building, level.getServerResourcePackManager(), nullptr);
    }
    return building;
}

std::string villageKey(std::string_view style, Point p) {
    return fmt::format("terrareshape:village/{}/{}/{}", style, p.first, p.second);
}

void render(Plan const& plan, BlockSource& region, ChunkPos cp) {
    if (plan.lots.empty() && plan.lanes.empty()) return;
    auto load = [&](std::string_view name) -> StructureTemplate& { return villageTemplate(region, *plan.style, name); };
    // 确认启用模板包之后才改写街面。
    if (!plan.lots.empty() && load(plan.lots.front().name).rawSize().x != 9) return;
    auto* paving = material(plan.style->paving);
    auto* base   = material(plan.style->foundation);
    auto* air    = material("air");
    if (!paving || !base || !air) return;
    auto put = [&](Point p, int y, Block const& b) {
        region.setBlockAndRetainCompatibleBlockActor({p.first, y, p.second}, b, 2);
    };
    auto support = [&](Point p, int y, int depth = 8) {
        for (int n = 1; n <= depth; ++n) {
            BlockPos pos{p.first, y - n, p.second};
            if (region.isSolidBlockingBlock(pos)) break;
            put(p, y - n, *base);
        }
    };
    bool stilts = plan.style == &marsh || plan.style == &jungle;
    for (auto const& [p, lane] : plan.lanes) {
        if (chunkOf(p) != cp) continue;
        auto* surface = paving;
        if (lane.uphill != Point{}) {
            int          dir = lane.uphill.first > 0 ? 0 : lane.uphill.first < 0 ? 1 : lane.uphill.second > 0 ? 2 : 3;
            HashedString stairs{stilts ? "minecraft:jungle_stairs" : "minecraft:stone_stairs"};
            Block::BlockStatesType states{
                {"weirdo_direction", dir                },
                {"upside_down_bit",  false              },
                {"minecraft:corner", std::string("none")}
            };
            if (auto* step = Block::tryGetFromRegistry(stairs, states).as_ptr()) surface = step;
        }
        if (lane.overWater && lane.uphill == Point{} && !stilts) surface = material("oak_planks");
        if ((!stilts && !lane.overWater) || ((p.first & 3) == 0 && (p.second & 3) == 0))
            support(p, lane.y, lane.originalGround ? std::max(1, lane.y - *lane.originalGround) : 8);
        put(p, lane.y, *surface);
        for (int dy = 1; dy <= 3; ++dy) put(p, lane.y + dy, *air);
    }
    for (auto const& lot : plan.lots) {
        if (chunkOf(lot.center) != cp) continue;
        auto& building = load(lot.name);
        if (building.rawSize() != BlockPos{9, 9, 9}) continue;
        for (int dx = -4; dx <= 4; ++dx)
            for (int dz = -4; dz <= 4; ++dz)
                if (!stilts || ((dx % 4) == 0 && (dz % 4) == 0)) support(shift(lot.center, {dx, dz}, 1), lot.floor);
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
        BlockPos min{lot.center.first - 4, lot.floor, lot.center.second - 4};
        auto     bounds = building.getTransformedBounds({0, 0, 0}, settings);
        building.placeInWorld(region, region.getLevel().getBlockPalette(), min - bounds.min, settings, nullptr, false);
        if (lot.name == "square") {
            for (int dx : {-2, 2})
                for (int dz : {-2, 2}) {
                    if (region.getBlock({lot.center.first + dx, lot.floor + 2, lot.center.second + dz}).getTypeName()
                        != "minecraft:bell")
                        continue;
                    auto& storage = region.getLevel().getLevelStorage();
                    auto  key     = villageKey(plan.style->name, lot.center);
                    if (!storage.hasKey(key, DBHelpers::Category::WorldFeature)) {
                        if (auto* marker = material("structure_void")) put(lot.center, lot.floor - 1, *marker);
                    }
                    storage.saveData(key, std::to_string(lot.floor + 1), DBHelpers::Category::WorldFeature);
                    logger.info(
                        tr("villages.generated", plan.style->name, lot.center.first, lot.floor + 1, lot.center.second)
                    );
                }
        }
        if (lot.name == "house" || lot.name == "longhouse") {
            // 随区块保存入住标记。村民在原版生成实体阶段创建，避免在异步装饰阶段写入实体系统。
            if (auto* marker = material("structure_void")) put(lot.center, lot.floor - 1, *marker);
        }
    }
}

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
    for (int x = ((area.min.x + 7) >> 4) * 16 + 8; x <= area.max.x; x += 16) {
        for (int z = ((area.min.z + 7) >> 4) * 16 + 8; z <= area.max.z; z += 16) {
            auto center = candidateCenter(cell(x >> 4), cell(z >> 4), binding->seed);
            if (std::abs(x - center.first) > 32 || std::abs(z - center.second) > 32) continue;
            // 粗树冠有时盖过房顶，扫描本列以识别已保存的住宅标记。
            for (int y = std::min<int>(area.max.y, region.getMaxHeight() - 2);
                 y >= std::max<int>(area.min.y, region.getMinHeight() + 2);
                 --y) {
                BlockPos pending{x, y - 2, z};
                if (&region.getBlock(pending) != marker || !region.getBlock({x, y, z}).isAir()) continue;
                if (center == Point{x, z}) {
                    if (spawnVillageGuard(region, x, y, z))
                        region.setBlockAndRetainCompatibleBlockActor(pending, *base, 2);
                    break;
                }
                // 两版住宅都在入住点旁留一张床。按四种朝向识别，勿消费其它结构的空位方块。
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
                ActorDefinitionIdentifier villager("minecraft:villager_v2");
                auto*                     resident =
                    region.getLevel()
                        .getSpawner()
                        .spawnMob(region, villager, nullptr, {x + 0.5f, float(y), z + 0.5f}, false, true, false);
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

std::shared_ptr<Plan const> settlement(
    OverworldGeneratorMultinoise&        gen,
    BlockSource&                         region,
    Point                                center,
    uint64_t                             seed,
    StructureFeature&                    villages,
    std::shared_ptr<Config const> const& cfg
) {
    auto        cp = chunkOf(center);
    BoundingBox area{
        {center.first - 48, region.getMinHeight(),     center.second - 48},
        {center.first + 48, region.getMaxHeight() - 1, center.second + 48}
    };
    bool occupied = false;
    villages.foreachIntersectingStructureStart(area, [&](StructureStart& start) { occupied |= start.isValid(); });
    if (occupied || gen.chunkPosNeedsBlending(cp)) return {};
    return cached({&gen, seed, cp.x, cp.z, false}, cfg, [&] {
        return newVillage(gen, region, center, positionSeed(seed ^ 0x56494c4cULL, cell(cp.x), cell(cp.z)));
    });
}
} // namespace

void decorateVillages(OverworldGeneratorMultinoise& gen, BlockSource& region, ChunkPos const& cp, uint64_t seed) {
    auto cfg = ConfigManager::getInstance().snapshot();
    if (!cfg->enabled || !cfg->overworld.enabled || !cfg->overworld.villages || gen.chunkPosNeedsBlending(cp)) return;
    auto* features = gen.getStructureFeatureOfType(VanillaStructureFeatureType::Village());
    if (!features) return;
    int                        ox = cp.x * 16, oz = cp.z * 16;
    int                        gx = cell(cp.x), gz = cell(cp.z);
    Point                      center    = candidateCenter(gx, gz, seed);
    ChunkPos                   candidate = chunkOf(center);
    bool                       nearby    = std::abs(candidate.x - cp.x) <= 2 && std::abs(candidate.z - cp.z) <= 2;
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
        auto plan = cached({&gen, seed, village.start.x, village.start.z, true}, cfg, [&] {
            return extendVillage(gen, region, village, positionSeed(seed, village.start.x, village.start.z));
        });
        streetPlans.push_back(std::move(plan));
    }
    for (auto const& plan : streetPlans) render(*plan, region, cp);
    if (nearby) {
        if (auto plan = settlement(gen, region, center, seed, *features, cfg)) render(*plan, region, cp);
    }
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
            return !source.isChunkSaved(lotChunk) && !source.getExistingChunk(lotChunk)
                && villageTemplate(region, *candidate, lot.name).rawSize() == BlockPos{9, 9, 9};
        });
        if (complete) return VillageLocation{p.first, plan->lots.front().floor + 1, p.second, false};
    }
    return {};
}

void registerVillageResidentHooks() {
    VillageResidentsHook::hook();
    VillageAreaResidentsHook::hook();
}

void unregisterVillageResidentHooks() {
    VillageAreaResidentsHook::unhook();
    VillageResidentsHook::unhook();
    std::lock_guard lock(cacheMutex);
    plans.clear();
    planConfig.reset();
}
} // namespace terra_reshape::worldgen
