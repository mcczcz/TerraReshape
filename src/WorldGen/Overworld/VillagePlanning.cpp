#include "WorldGen/Overworld/VillagePlan.h"

#include "Core/Noise/Noise.h"
#include "mc/world/actor/ActorDefinitionIdentifier.h"
#include "mc/world/level/BlockSource.h"
#include "mc/world/level/biome/Biome.h"
#include "mc/world/level/biome/GetBiomeOptions.h"
#include "mc/world/level/biome/source/BiomeSource.h"
#include "mc/world/level/block/Block.h"
#include "mc/world/level/block/BlockVolume.h"
#include "mc/world/level/block/VanillaStates.h"
#include "mc/world/level/block/states/BlockStateVariant.h"
#include "mc/world/level/levelgen/structure/LegacyStructureBlockInfo.h"
#include "mc/world/level/levelgen/structure/LegacyStructureTemplate.h"
#include "mc/world/level/levelgen/structure/PoolElementStructurePiece.h"
#include "mc/world/level/levelgen/structure/StructureTemplate.h"
#include "mc/world/level/levelgen/structure/VillageStart.h"
#include "mc/world/level/levelgen/structure/structurepools/StructurePoolElement.h"
#include "mc/world/level/levelgen/v1/OverworldGeneratorMultinoise.h"

#include <algorithm>
#include <cmath>
#include <queue>
#include <span>
#include <unordered_map>

namespace terra_reshape::worldgen::village {

namespace {

constexpr VillageStyle extensions[] = {
    {"plains",  "grass_path",       "cobblestone",  {"bakery", "market", "kitchen_garden", "windmill"}},
    {"desert",  "smooth_sandstone", "sandstone",    {"courtyard", "caravan_stop", "pottery_kiln", "rug_stall"}},
    {"savanna", "grass_path",       "stone",        {"stockyard", "drying_barn", "dye_yard", "tannery"}},
    {"taiga",   "grass_path",       "cobblestone",  {"woodworks", "hunters_lodge", "sawmill", "smokehouse"}},
    {"snowy",   "spruce_planks",    "stone_bricks", {"warmhouse", "winter_store", "repair_shop", "greenhouse"}},
};

// 固定洗牌算法，避免不同标准库的随机分布影响同一种子的布局。
template <class Range>
void shuffleBySeed(Range& items, uint64_t seed) {
    for (size_t i = items.size(); i > 1; --i) {
        seed = noise::splitMix64(seed);
        std::swap(items[i - 1], items[seed % i]);
    }
}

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

Point normal(Point d) { return {-d.second, d.first}; }

constexpr Point dirs[] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};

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
        // 交叉路口已有的路面不会被支路替换，下坡的第一排台阶留在支路内。
        bool atJunction = i == 1 || plan.lanes.contains(shift(p, dir, -1));
        if (!plan.lots.empty() && plan.lots.front().name == "square") {
            auto const& square = plan.lots.front();
            int radius = std::max(std::abs(p.first - square.center.first), std::abs(p.second - square.center.second));
            if (radius <= 4) target = square.floor;
            // 广场模板会覆盖边缘的路面，出广场的第一级也要放在模板外。
            if (radius == 5) atJunction = true;
        }
        auto existing = plan.lanes.find(p);
        if (existing != plan.lanes.end()) target = existing->second.y;
        else if (atJunction) target = std::max(target, profile.back());
        if (i == distance && endY) target = *endY;
        int y = std::clamp(target, profile.back() - 1, profile.back() + 1);
        if (endY && std::abs(*endY - y) > distance - i) {
            y = profile.back() + (*endY > profile.back() ? 1 : -1);
        }
        if (atJunction && existing == plan.lanes.end() && y < profile.back()) return false;
        if (std::abs(y - target) > 2 || (i == distance && endY && y != *endY)) return false;
        profile.push_back(y);
    }
    // 单格凸起两侧都要下坡，削平这一格，避免其中一侧留下整格落差。
    for (int i = 1; i < distance; ++i)
        if (profile[i - 1] < profile[i] && profile[i + 1] < profile[i]
            && !plan.lanes.contains(shift(start, dir, i))) --profile[i];
    std::map<Point, Lane> proposed;
    for (int i = 0; i <= distance; ++i) {
        int   y = profile[i];
        for (int side = -1; side <= 1; ++side) {
            Point p = shift(shift(start, dir, i), normal(dir), side);
            auto  s = survey.at(p);
            if (!s.valid || s.top - s.ground > 4 || s.ground < y - 6 || s.top > y + 2) return false;
            auto existing = plan.lanes.find(p);
            if (existing != plan.lanes.end() && existing->second.y != y) return false;
            proposed.emplace(p, Lane{y, {}, s.top > s.ground});
        }
    }
    plan.lanes.merge(proposed);
    return true;
}

// 各段合并后再看四邻，避免转角和支路沿用先铺那段路的方向。
// 楼梯的高半阶背向低一格的邻居，多向下坡的交点留作平台。
void orientRoadStairs(Plan& plan) {
    for (auto& [p, lane] : plan.lanes) {
        if (lane.originalGround) continue; // 原版街道由完整的街面高程表定向。
        for (auto d : dirs) {
            auto neighbor = plan.lanes.find(shift(p, d, 1));
            if (neighbor == plan.lanes.end() || neighbor->second.y != lane.y - 1) continue;
            if (lane.uphill != Point{}) {
                lane.uphill = {};
                break;
            }
            lane.uphill = {-d.first, -d.second};
        }
    }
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

bool streetSurface(std::string_view block) {
    return block == "minecraft:grass_path" || block == "minecraft:smooth_sandstone"
        || block == "minecraft:hardened_clay" || block == "minecraft:dirt";
}

// 沿较短的横截面取中位数，让斜坡上的同一排路面尽量平齐。宽路口不跨街取样。
int streetLevel(std::map<Point, int> const& heights, Point p) {
    auto section = [&](Point d) {
        std::array<int, 6> samples{heights.at(p)};
        size_t             count = 1;
        for (int sign : {-1, 1}) {
            for (int n = sign; count < samples.size(); n += sign) {
                auto it = heights.find(shift(p, d, n));
                if (it == heights.end()) break;
                samples[count++] = it->second;
            }
        }
        return std::pair{count, samples};
    };
    auto x = section({1, 0}), z = section({0, 1});
    if (x.first == z.first) return heights.at(p);
    auto& [count, samples] = x.first < z.first ? x : z;
    std::sort(samples.begin(), samples.begin() + count);
    return (samples[(count - 1) / 2] + samples[count / 2]) / 2;
}

// 在实际街面（含转角、岔路和跨区块接头）上传播每格一级的坡度限制。
// 两侧高程包络取中点，山坡两端分摊挖方和填方；宅门和广场入口优先固定。
std::map<Point, int> streetGrades(NativeVillage const& village, Survey& survey, Plan& plan) {
    std::map<Point, int> heights, anchors, water;
    for (Point p : village.pavement) {
        auto s = survey.at(p);
        if (!s.valid) continue;
        heights[p] = s.top;
        if (s.top > s.ground) water.emplace(p, s.top);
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
    std::map<Point, int> targets;
    for (auto const& [p, y] : heights) targets.emplace(p, streetLevel(heights, p));
    auto upper = envelope(1, targets), lower = envelope(-1, targets);
    auto doorUpper = envelope(1, anchors), doorLower = envelope(-1, anchors);
    auto waterLower = envelope(-1, water);
    std::map<Point, int> grades;
    for (auto [p, original] : heights) {
        int y = (upper.at(p) - lower.at(p)) / 2;
        if (doorUpper.contains(p)) {
            int lo = -doorLower.at(p), hi = doorUpper.at(p);
            y = lo <= hi ? std::clamp(y, lo, hi) : (lo + hi) / 2;
        }
        // 桥面不低于水面，桥头也按同一坡度接回岸上。
        if (auto it = waterLower.find(p); it != waterLower.end()) y = std::max(y, -it->second);
        grades[p] = y;
    }
    for (auto [p, y] : grades) {
        bool  repair = y != heights.at(p);
        Point uphill{};
        int   descents = 0;
        for (auto dir : dirs) {
            auto q = shift(p, dir, 1);
            if (!grades.contains(q)) continue;
            repair |= grades.at(q) != heights.at(q);
            if (grades.at(q) == y - 1) {
                uphill = {-dir.first, -dir.second};
                ++descents;
            }
        }
        // 在高一格的路面放楼梯。多个下坡方向交会时保留完整落脚面。
        if (descents != 1 || water.contains(p)) uphill = {};
        if (repair || uphill != Point{} || water.contains(p)) {
            auto s = survey.at(p);
            plan.lanes.emplace(p, Lane{y, uphill, s.top > s.ground, s.ground});
        }
    }
    return grades;
}

} // namespace

uint64_t positionSeed(uint64_t seed, int x, int z) {
    return noise::deriveSeed(seed, (uint64_t(uint32_t(x)) << 32) | uint32_t(z));
}

int cell(int chunk) { return chunk >= 0 ? chunk / 36 : (chunk + 1) / 36 - 1; }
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
    auto layout = noise::splitMix64(roll);
    if (layout & 1) axis = {-axis.first, -axis.second};
    Point side = shift({}, normal(axis), layout & 2 ? 1 : -1);
    plan.lots.push_back({center, *floor, side, "square"});
    // 主轴正反向、横轴正反向各延伸几段。每段一个区块，房屋中心仍落在区块中心。
    constexpr int streets[][4] = {
        {2, 2, 0, 0}, // 长街
        {2, 1, 1, 0}, // 丁字街
        {2, 0, 2, 0}, // 折角街
        {1, 1, 1, 1}, // 十字街
    };
    auto const& lengths = streets[(layout >> 2) % 4];
    std::array<Point, 4> directions{axis, Point{-axis.first, -axis.second}, side, Point{-side.first, -side.second}};
    auto addLot = [&](Plan& branch, Point junction) {
        auto choices = directions;
        shuffleBySeed(choices, positionSeed(roll, junction.first, junction.second));
        int junctionY = junction == center ? *floor : branch.lanes.at(junction).y;
        for (Point dir : choices) {
            Point p = shift(junction, dir, 16);
            if (std::abs(p.first - center.first) > 32 || std::abs(p.second - center.second) > 32) continue;
            if (branch.lanes.contains(p) || std::ranges::find(branch.lots, p, &Lot::center) != branch.lots.end())
                continue;
            auto y = lotFloor(survey, p, *branch.style);
            if (!y || !connectLot(branch, survey, junction, dir, junctionY, *y)) continue;
            branch.lots.push_back({p, *y, {-dir.first, -dir.second}, {}});
            return true;
        }
        return false;
    };

    // 先给每条街的末端留一栋房。末端无地可建时缩短街道，不留下断头路。
    std::vector<Point> junctions{center};
    for (size_t i = 0; i < directions.size(); ++i) {
        Point d = directions[i];
        for (int steps = lengths[i]; steps > 0; --steps) {
            Plan branch = plan;
            if (!road(branch, survey, center, d, steps * 16, *floor)) continue;
            if (!addLot(branch, shift(center, d, steps * 16))) continue;
            plan = std::move(branch);
            for (int n = 1; n <= steps; ++n) junctions.push_back(shift(center, d, n * 16));
            break;
        }
    }
    size_t targetLots = plan.style == &alpine ? 6 + roll % 3 : 7 + roll % 4;
    shuffleBySeed(junctions, layout);
    size_t previous;
    do {
        previous = plan.lots.size();
        for (Point junction : junctions) {
            if (plan.lots.size() >= targetLots) break;
            addLot(plan, junction);
        }
    } while (plan.lots.size() < targetLots && plan.lots.size() > previous);
    if (plan.lots.size() < 4) return {};
    if (plan.style == &marsh) {
        bool shore = false, water = false;
        for (auto const& [point, lane] : plan.lanes) {
            shore |= !lane.overWater && survey.at(point).ground >= lane.y - 1;
            water |= lane.overWater;
        }
        if (!shore || !water) return {};
    }
    // 按实际落地的宅地配房。至少两栋住宅、一处有工作站的建筑，特色建筑每村至多一栋。
    auto houses = homes;
    auto buildings = plan.style->buildings;
    shuffleBySeed(houses, noise::deriveSeed(roll, 1));
    shuffleBySeed(buildings, noise::deriveSeed(roll, 2));
    auto workstation = std::ranges::find_if(buildings, [&](auto name) {
        constexpr std::string_view workplaces[] = {
            "stoneworks", "weaver", "wayhouse", "smithy", "fishery", "smokehouse", "fletcher", "map_room",
            "bakery", "woodworks", "hunters_lodge", "warmhouse", "repair_shop"
        };
        return std::ranges::find(workplaces, name) != std::end(workplaces);
    });
    std::iter_swap(buildings.begin(), workstation);
    size_t count = plan.lots.size() - 1;
    size_t jobs = count / 2;
    for (size_t i = 0; i < count; ++i)
        plan.lots[i + 1].name = i < jobs ? buildings[i] : houses[(i - jobs) % houses.size()];
    auto lots = std::span{plan.lots}.subspan(1);
    shuffleBySeed(lots, noise::deriveSeed(roll, 3));
    orientRoadStairs(plan);
    return plan;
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
    std::map<std::pair<Point, Point>, int> houseDoors;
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
        bool        roadway = street || path.find("/terminators/") != path.npos;
        bool        house = path.find("/houses/") != path.npos;
        if (element.mTemplate->has_value()) {
            auto const& loaded = **element.mTemplate;
            auto        rotate = [&](Point offset) {
                for (int turn = 0; turn < int(placed.mRotation); ++turn) offset = normal(offset);
                return offset;
            };
            auto worldPoint = [&](BlockPos const& local) {
                return shift({placed.mPosition->x, placed.mPosition->z}, rotate({local.x, local.z}), 1);
            };
            if (roadway) {
                auto* legacy =
                    std::get_if<std::reference_wrapper<LegacyStructureTemplate>>(&loaded.mStructureVariant.get());
                if (legacy) {
                    for (auto const& tile : legacy->get().mBlockInfo.get())
                        if (streetSurface(tile.mBlock.getTypeName())) village.pavement.insert(worldPoint(tile.mPos));
                }
            }
            for (auto const& marker : (*element.mTemplate)->getJigsawMarkers()) {
                auto p = worldPoint(marker.mPos);
                if (roadway && marker.mFinalBlock && streetSurface(marker.mFinalBlock->getTypeName()))
                    village.pavement.insert(p);
                auto const& pool = marker.mEditorData->mTargetPool.get();
                if (!marker.mBlock) continue;
                // 房屋的回接点可以使用空目标池；只认与街道插口相向的那一个。
                bool houseSocket = street && pool.ends_with("/houses");
                if (!houseSocket && !house && !pool.ends_with("/streets")) continue;
                int             facing = marker.mBlock->getState<int>(VanillaStates::FacingDirection()).value_or(-1);
                constexpr Point directions[] = {
                    {0,  -1},
                    {0,  1 },
                    {-1, 0 },
                    {1,  0 }
                };
                if (facing < 2 || facing > 5) continue;
                Point d = rotate(directions[facing - 2]);
                if (roadway) {
                    village.pavement.insert(p);
                    if (houseSocket) nativePiece.sockets.emplace_back(p, d);
                } else if (house || path.find("/town_centers/") != path.npos) {
                    int floor = placed.mPosition->y + marker.mPos->y;
                    if (marker.mFinalBlock && marker.mFinalBlock->isAir()) --floor;
                    if (house) {
                        houseDoors.emplace(std::pair{shift(p, d, 1), Point{-d.first, -d.second}}, floor);
                    } else {
                        village.entrances.emplace(shift(p, d, 1), floor);
                    }
                }
            }
        }
        village.pieces.push_back(std::move(nativePiece));
    }
    for (auto const& piece : village.pieces) {
        for (auto const& socket : piece.sockets) {
            if (auto door = houseDoors.find(socket); door != houseDoors.end())
                village.entrances.emplace(socket.first, door->second);
        }
    }
    return village;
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
    auto   buildings = plan.style->buildings;
    shuffleBySeed(buildings, roll);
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
            plan.lots.push_back({
                p,
                *floor,
                {-d.first, -d.second},
                buildings[plan.lots.size()]
            });
            break;
        }
    }
    orientRoadStairs(plan);
    return plan;
}

} // namespace terra_reshape::worldgen::village
