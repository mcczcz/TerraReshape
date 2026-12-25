#include "WorldGen/Overworld/VillagePlan.h"

#include "Core/Noise/Noise.h"
#include "Config/ConfigManager.h"
#include "WorldGen/Decoration/Palette.h"
#include "WorldGen/Overworld/MountainGrid.h"
#include "WorldGen/Overworld/StructureTerrain.h"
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
#include <unordered_map>

namespace terra_reshape::worldgen::village {

namespace {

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
    Survey(OverworldGeneratorMultinoise& g, BlockSource& r, Point center, ChunkPos const* owner = nullptr)
    : generator(g), region(r) {
        // 每份规划只读一次蓝图。原版村扩建排除本村，仍按原有拼图部件逐个避让。
        constexpr int reach = villageRadius * 16 + 16;
        BoundingBox search{{center.first - reach, r.getMinHeight(), center.second - reach},
                           {center.first + reach, r.getMaxHeight() - 1, center.second + reach}};
        occupied = structureBounds(g, search, owner);
    }

    bool blocked(Point p, int lower, int upper) const {
        return std::ranges::any_of(occupied, [&](BoundingBox const& b) {
            return lower <= b.max.y && upper >= b.min.y && overlaps(p, 1, b);
        });
    }
    BlockPos size(VillageStyle const& style, std::string_view name) {
        auto [it, added] = sizes.try_emplace(name);
        if (added) it->second = templateSize(region.getLevel(), style, name);
        return it->second;
    }
    int ceiling() const { return region.getMaxHeight(); }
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
            auto binding = core::WorldContext::getInstance().find(&generator);
            auto cfg = ConfigManager::getInstance().snapshot();
            MountainGrid peaks;
            bool const high = binding && peaks.sample(cfg, cp, *binding, ceiling());
            for (int col = 0; col < 256; ++col) {
                auto** column = blocks.data() + col * height;
                int    y      = height - 1;
                while (y >= 0 && (!column[y] || column[y] == air)) --y;
                int top = y;
                while (y >= 0 && column[y]
                       && (column[y]->getTypeName() == "minecraft:water"
                           || column[y]->getTypeName() == "minecraft:flowing_water"))
                    --y;
                if (y < 3 || y + 5 >= height) continue;
                bool solid = true;
                for (int dy = 0; dy <= 2; ++dy) {
                    auto* block  = column[y - dy];
                    solid       &= block && block != air && block->getTypeName().find("lava") == std::string::npos;
                }
                int groundY = bottom + y, topY = bottom + top;
                if (high && solid && y == top && groundY >= 240 && groundY < 256
                    && decoration::palette().ground.contains(*column[y])) {
                    int target = peaks.top(*cfg, col / 16, col % 16, ceiling());
                    if (target >= 256) groundY = topY = target;
                }
                it->second[col] = {groundY, topY, solid};
            }
        }
        return it->second[(p.first & 15) * 16 + (p.second & 15)];
    }

private:
    std::vector<BoundingBox> occupied;
    std::map<std::string_view, BlockPos>                   sizes;
    OverworldGeneratorMultinoise&                          generator;
    BlockSource&                                           region;
    std::unordered_map<ChunkPos, std::array<Surface, 256>> maps;
};

std::optional<int> lotFloor(Survey& survey, Lot const& lot, VillageStyle const& style) {
    if (!lot.fitsChunk()) return {};
    int lo = survey.ceiling(), hi = -10000;
    for (int x = -lot.radiusX(); x <= lot.radiusX(); ++x) {
        for (int z = -lot.radiusZ(); z <= lot.radiusZ(); ++z) {
            auto s = survey.at(shift(lot.center, {x, z}, 1));
            if (!s.valid || s.top - s.ground > (&style == &marsh ? 4 : 0)) return {};
            lo = std::min(lo, s.ground);
            hi = std::max(hi, s.top);
        }
    }
    if (hi - lo > (&style == &alpine || &style == &marsh ? 4 : 2)) return {};
    int floor = hi + (&style == &marsh || &style == &jungle);
    if (floor + lot.size.y > survey.ceiling()) return {};
    for (int x = -lot.radiusX(); x <= lot.radiusX(); ++x)
        for (int z = -lot.radiusZ(); z <= lot.radiusZ(); ++z)
            if (survey.blocked(shift(lot.center, {x,z}, 1), floor - 8, floor + lot.size.y - 1)) return {};
    return floor;
}

bool vacant(Plan const& plan, Lot const& lot) {
    for (auto const& other : plan.lots)
        if (std::abs(other.center.first - lot.center.first) <= lot.radiusX() + other.radiusX() + 1
            && std::abs(other.center.second - lot.center.second) <= lot.radiusZ() + other.radiusZ() + 1)
            return false;
    for (auto const& [p, lane] : plan.lanes)
        if (lot.contains(p)) return false;
    return true;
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
            if (square.contains(p)) target = square.floor;
            // 广场模板会覆盖边缘的路面，出广场的第一级也要放在模板外。
            if (square.contains(p, 1)) atJunction = true;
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
            for (auto const& lot : plan.lots)
                if (lot.name != "square" && lot.contains(p)) return false;
            auto  s = survey.at(p);
            if (!s.valid || s.top - s.ground > 4 || s.ground < y - 6 || s.top > y + 2) return false;
            auto existing = plan.lanes.find(p);
            if (existing != plan.lanes.end() && existing->second.y != y) return false;
            if (survey.blocked(p, y - 8, y + 5)) return false;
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

bool connectLot(Plan& plan, Survey& survey, Point junction, Point dir, int roadY, int doorY, int length) {
    if (road(plan, survey, junction, dir, length, roadY, doorY)) return true;
    if (plan.style != &alpine || length < 5) return false;
    // 利用两排宅地之间的六格空带折返，转角放在同一高程的平台上。
    for (int sign : {-1, 1}) {
        Point side    = shift({0, 0}, normal(dir), sign);
        Point corner  = shift(junction, side, 6);
        Point upper   = shift(corner, dir, length - 1);
        Point landing = shift(junction, dir, length - 1);
        Plan  trial   = plan;
        if (!road(trial, survey, junction, side, 6, roadY)) continue;
        if (!road(trial, survey, corner, dir, length - 1, trial.lanes.at(corner).y)) continue;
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
            if (!survey.blocked(p, std::min(y - 1, s.ground), std::max(y + 5, s.top)))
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
uint64_t villageRoll(uint64_t seed, int gx, int gz) { return positionSeed(seed ^ 0x56494c4cULL, gx, gz); }

Point homeAnchor(ChunkPos cp, uint64_t roll) {
    // 后处理可以直接还原入住列，不需要保存整座村的路网或逐格扫描住宅。
    auto offset = positionSeed(roll, cp.x, cp.z);
    return {cp.x * 16 + 6 + int(offset % 4), cp.z * 16 + 6 + int((offset >> 8) % 4)};
}

History historyFor(uint64_t roll, VillageStyle const* style) {
    int n = int(noise::deriveSeed(roll, 0x48495354) % 100);
    if (n < 4) return History::Infected;
    if (n < 9) return History::Abandoned;
    if (n < 18) return History::Remote;
    if (n < 30) return History::Prosperous;
    if (n < 40 && style == &marsh) return History::Flooded;
    if (n < 40 && style == &alpine) return History::Snowbound;
    return History::Normal;
}

Point candidateCenter(int gx, int gz, uint64_t seed) {
    auto roll = villageRoll(seed, gx, gz);
    return {(gx * 36 + 5 + int(roll % 26)) * 16 + 8, (gz * 36 + 5 + int((roll >> 16) % 26)) * 16 + 8};
}

VillageStyle const* candidateStyle(WorldGenerator& gen, Point center) {
    auto y = gen.getPreliminarySurfaceLevel({center.first >> 2, center.second >> 2});
    if (!y) return nullptr;
    auto* biome = gen.getBiomeSource()._getBiome({
        BlockPos{center.first, std::min(319, structureSurfaceY(gen, center.first, center.second, *y) + 8), center.second},
        true
    });
    return biome ? styleFor(biome->mHash->getString()) : nullptr;
}

Plan newVillage(OverworldGeneratorMultinoise& gen, BlockSource& region, Point center, uint64_t roll) {
    Plan plan;
    plan.style = candidateStyle(gen, center);
    if (!plan.style) return {};
    Survey survey(gen, region, center);
    auto squareSize = survey.size(*plan.style, "square");
    if (!squareSize.x) return {};
    Lot square{center, 0, {0, -1}, "square", squareSize};
    auto floor = lotFloor(survey, square, *plan.style);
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
    square.floor = *floor;
    square.outward = side;
    plan.lots.push_back(square);
    plan.history = historyFor(roll, plan.style);

    // 规模与历史分别抽取。宅地数量不含钟亭，地形不足时可以自然收缩。
    auto scale = noise::deriveSeed(roll, 4) % 100;
    bool town = scale == 0;
    bool farm = scale >= 88;
    size_t target = town ? 18 + layout % 6 : scale < 10 ? 11 + layout % 4
                  : scale < 61 ? 7 + layout % 4 : farm ? 3 : 4 + layout % 3;
    if (plan.history == History::Remote) target = std::min<size_t>(target, 5);
    if (plan.history == History::Prosperous && !town && !farm) target += 2;
    auto houses = homes;
    auto jobs = plan.style->buildings;
    shuffleBySeed(houses, noise::deriveSeed(roll, 1));
    shuffleBySeed(jobs, noise::deriveSeed(roll, 2));
    auto workstation = std::ranges::find_if(jobs, [](auto name) {
        constexpr std::string_view workplaces[] = {
            "stoneworks", "weaver", "wayhouse", "smithy", "fishery", "smokehouse", "fletcher", "map_room"
        };
        return std::ranges::find(workplaces, name) != std::end(workplaces);
    });
    std::iter_swap(jobs.begin(), workstation);
    std::array<std::string_view, 3> fields{"allotment", "orchard", "pasture"};
    shuffleBySeed(fields, layout);
    std::vector<std::string_view> sequence{houses[0], farm ? "allotment" : jobs[0], houses[1]};
    if (!farm) {
        if (target >= 11 || plan.history == History::Prosperous) sequence.push_back("hall");
        sequence.insert(sequence.end(), {jobs[1], houses[2], fields[0], jobs[2], houses[3], "barn"});
        if (target >= 11) sequence.push_back("chapel");
        sequence.insert(sequence.end(), {houses[4], fields[1], jobs[3], houses[5], fields[2]});
    }
    while (sequence.size() < target) sequence.push_back(houses[sequence.size() % houses.size()]);

    Point back{-axis.first, -axis.second}, otherSide{-side.first, -side.second};
    std::array<Point, 4> directions{axis, back, side, otherSide};
    auto near = [&](Point p) {
        auto c = chunkOf(center), q = chunkOf(p);
        return std::max(std::abs(c.x - q.x), std::abs(c.z - q.z)) <= villageRadius;
    };
    auto addLot = [&](Plan& branch, Point junction) {
        auto choices = directions;
        size_t index = branch.lots.size() - 1;
        auto salt = positionSeed(layout + index, junction.first, junction.second);
        shuffleBySeed(choices, salt);
        int junctionY = junction == center ? *floor : branch.lanes.at(junction).y;
        // 优先用选中的建筑。大建筑放不下时换小屋，第二处宅地保留工作站。
        auto fallback = index == 1 ? jobs[0] : std::string_view("cabin");
        for (auto name : {sequence[index], fallback}) {
            auto size = survey.size(*plan.style, name);
            if (!size.x) return false;
            for (Point dir : choices) {
                auto q = chunkOf(shift(junction, dir, 16));
                Point p = homeAnchor(q, roll);
                if (std::ranges::find(homes, name) == homes.end()) {
                    int rx = (dir.first ? size.z : size.x) / 2, rz = (dir.first ? size.x : size.z) / 2;
                    p = {q.x * 16 + rx + int(salt % (16 - 2 * rx)),
                         q.z * 16 + rz + int((salt >> 8) % (16 - 2 * rz))};
                }
                Lot lot{p, 0, {-dir.first, -dir.second}, name, size};
                if (!near(p) || !vacant(branch, lot)) continue;
                auto y = lotFloor(survey, lot, *plan.style);
                if (!y) continue;
                // 将门前支路投影回主街，错开的部分在路口转弯。
                int reach = std::abs(dir.first ? p.first - junction.first : p.second - junction.second);
                Point turn = shift(p, dir, -reach);
                int jog = std::abs(turn.first - junction.first) + std::abs(turn.second - junction.second);
                int length = reach - size.z / 2 - 1;
                if (length < 2) continue;
                Plan trial = branch;
                int roadY = junctionY;
                if (jog) {
                    Point lateral{(turn.first - junction.first) / jog, (turn.second - junction.second) / jog};
                    if (!road(trial, survey, junction, lateral, jog, junctionY)) continue;
                    roadY = trial.lanes.at(turn).y;
                }
                lot.floor = *y;
                trial.lots.push_back(lot);
                if (!connectLot(trial, survey, turn, dir, roadY, *y, length)) continue;
                branch = std::move(trial);
                return true;
            }
            if (name == fallback) break;
        }
        return false;
    };

    // 每个路口可继续顺坡延伸或转弯。只有末端能接上房屋时才保留新街段。
    struct Street { Point from, dir; };
    std::vector<Street> frontier{{center, axis}, {center, (layout & 4) ? back : side}};
    // 有的村落只沿山谷或河岸展开。余下方向仍可作为短入户路。
    if ((layout & 8) || town) frontier.push_back({center, (layout & 4) ? side : back});
    if ((layout & 16) && target >= 11) frontier.push_back({center, otherSide});
    std::vector<Point> junctions{center};
    size_t spread = farm ? 0 : target / 2 + layout % 3;
    for (size_t i = 0; i < frontier.size() && junctions.size() <= spread && plan.lots.size() <= target; ++i) {
        auto [from, d] = frontier[i];
        auto salt = positionSeed(layout + i, from.first, from.second);
        auto q = chunkOf(shift(from, d, 16));
        int along = (d.first ? q.x : q.z) * 16 + 5 + int(salt % 6);
        int length = std::abs(along - (d.first ? from.first : from.second));
        Point end = shift(from, d, length);
        if (!near(end) || plan.lanes.contains(end)) continue;
        int startY = from == center ? *floor : plan.lanes.at(from).y;
        Plan trial = plan;
        if (!road(trial, survey, from, d, length, startY) || !addLot(trial, end)) continue;
        plan = std::move(trial);
        junctions.push_back(end);
        Point cross = normal(d);
        std::array<Point, 3> next{d, cross, Point{-cross.first, -cross.second}};
        shuffleBySeed(next, salt);
        std::stable_sort(next.begin(), next.end(), [&](Point a, Point b) {
            auto slope = [&](Point dir) {
                auto s = survey.at(shift(end, dir, 16));
                return s.valid ? std::abs(s.top - plan.lanes.at(end).y) : 10000;
            };
            return slope(a) < slope(b);
        });
        for (auto dir : next) frontier.push_back({end, dir});
        if ((salt & 3) == 0 && plan.lots.size() <= target) addLot(plan, end);
    }
    shuffleBySeed(junctions, layout);
    size_t previous;
    do {
        previous = plan.lots.size();
        for (Point junction : junctions) {
            if (plan.lots.size() > target) break;
            addLot(plan, junction);
        }
    } while (plan.lots.size() <= target && plan.lots.size() > previous);
    if (plan.lots.size() < 4) return {};
    if (plan.style == &marsh) {
        bool shore = false, water = false;
        for (auto const& [point, lane] : plan.lanes) {
            shore |= !lane.overWater && survey.at(point).ground >= lane.y - 1;
            water |= lane.overWater;
        }
        if (!shore || !water) return {};
    }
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
    Survey survey(gen, region, {village.start.x * 16 + 8, village.start.z * 16 + 8}, &village.start);
    auto   grades = streetGrades(village, survey, plan);
    int    limit  = std::min(3, 1 + int(village.pieces.size()) / 16);
    std::vector<std::string_view> buildings(plan.style->buildings.begin(), plan.style->buildings.end());
    buildings.push_back("barn");
    shuffleBySeed(buildings, roll);
    for (size_t i = 0; i < village.pieces.size() && int(plan.lots.size()) < limit; ++i) {
        auto const& piece = village.pieces[(i + roll % village.pieces.size()) % village.pieces.size()];
        if (piece.sockets.empty()) continue;
        // 大谷仓不适合这条街时，后面的街段仍有机会使用小模板。
        auto first = buildings.begin() + plan.lots.size();
        std::rotate(first, first + 1, buildings.end());
        for (auto const& [edge, d] : piece.sockets) {
            auto grade = grades.find(edge);
            if (grade == grades.end()) continue;
            auto name = buildings[plan.lots.size()];
            auto size = survey.size(*plan.style, name);
            if (!size.x) continue;
            Lot lot{{}, 0, {-d.first, -d.second}, name, size};
            auto touches = [&](BoundingBox const& box, int margin) {
                auto [x, z] = lot.center;
                return x + lot.radiusX() + margin >= box.min.x && x - lot.radiusX() - margin <= box.max.x
                    && z + lot.radiusZ() + margin >= box.min.z && z - lot.radiusZ() - margin <= box.max.z;
            };
            int reach = size.z / 2 + 3;
            for (; reach <= 24; ++reach) {
                lot.center = shift(edge, d, reach);
                if (lot.fitsChunk() && !touches(piece.bounds, 0)) break;
            }
            if (reach > 24 || !vacant(plan, lot)) continue;
            int length = reach - size.z / 2 - 1;
            bool blocked = false;
            for (auto const& neighbor : village.pieces) {
                if (&piece == &neighbor) continue;
                blocked |= touches(neighbor.bounds, 1);
                for (int n = 1; !blocked && n <= length; ++n)
                    blocked |= overlaps(shift(edge, d, n), 1, neighbor.bounds);
            }
            if (blocked) continue;
            auto floor = lotFloor(survey, lot, *plan.style);
            if (!floor || !road(plan, survey, edge, d, length, grade->second, *floor)) continue;
            lot.floor = *floor;
            plan.lots.push_back(lot);
            break;
        }
    }
    orientRoadStairs(plan);
    return plan;
}

} // namespace terra_reshape::worldgen::village
