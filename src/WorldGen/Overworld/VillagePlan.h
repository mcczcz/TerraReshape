#pragma once

#include "WorldGen/Overworld/Villages.h"

#include "mc/world/level/ChunkPos.h"
#include "mc/world/level/levelgen/structure/BoundingBox.h"

#include <array>
#include <cmath>
#include <map>
#include <set>
#include <vector>

class Block;
class Level;
class VillageStart;
class WorldGenerator;

namespace terra_reshape::worldgen::village {

struct VillageStyle {
    std::string_view                name, paving, foundation;
    std::array<std::string_view, 4> buildings;
};

inline constexpr std::array<std::string_view, 6> homes{
    "house", "longhouse", "veranda", "tower_house", "cabin", "family_house"
};
inline constexpr std::array<std::string_view, 6> facilities{
    "barn", "hall", "chapel", "allotment", "orchard", "pasture"
};

enum class History { Normal, Prosperous, Remote, Abandoned, Flooded, Snowbound, Infected };
inline constexpr int villageRadius = 4; // 区块。候选点离网格边界至少五个区块。

BlockPos templateSize(Level& level, VillageStyle const& style, std::string_view name);

inline constexpr VillageStyle plateau{
    "plateau",
    "gravel",
    "sandstone",
    {"stoneworks", "granary", "weaver", "cistern"}
};
inline constexpr VillageStyle alpine{
    "alpine",
    "cobblestone",
    "cobblestone",
    {"wayhouse", "sheepfold", "smithy", "woodshed"}
};
inline constexpr VillageStyle marsh{
    "marsh",
    "mangrove_planks",
    "mangrove_log",
    {"fishery", "boat_shed", "smokehouse", "net_loft"}
};
inline constexpr VillageStyle jungle{
    "jungle",
    "jungle_planks",
    "jungle_log",
    {"fletcher", "map_room", "seed_nursery", "cocoa_garden"}
};

inline constexpr VillageStyle extensions[] = {
    {"plains",  "grass_path",       "cobblestone",  {"bakery", "market", "kitchen_garden", "windmill"}},
    {"desert",  "smooth_sandstone", "sandstone",    {"courtyard", "caravan_stop", "pottery_kiln", "rug_stall"}},
    {"savanna", "grass_path",       "stone",        {"stockyard", "drying_barn", "dye_yard", "tannery"}},
    {"taiga",   "grass_path",       "cobblestone",  {"woodworks", "hunters_lodge", "sawmill", "smokehouse"}},
    {"snowy",   "spruce_planks",    "stone_bricks", {"warmhouse", "winter_store", "repair_shop", "greenhouse"}},
};

using Point = std::pair<int, int>;

inline Point    shift(Point p, Point d, int n) { return {p.first + d.first * n, p.second + d.second * n}; }
inline ChunkPos chunkOf(Point p) { return {p.first >> 4, p.second >> 4}; }

struct Lot {
    Point            center;
    int              floor;
    Point            outward; // 门口指向街道
    std::string_view name;
    BlockPos         size;

    int radiusX() const { return (outward.first ? size.z : size.x) / 2; }
    int radiusZ() const { return (outward.first ? size.x : size.z) / 2; }
    bool contains(Point p, int margin = 0) const {
        return std::abs(p.first - center.first) <= radiusX() + margin
            && std::abs(p.second - center.second) <= radiusZ() + margin;
    }
    bool fitsChunk() const {
        return chunkOf({center.first - radiusX(), center.second - radiusZ()})
            == chunkOf({center.first + radiusX(), center.second + radiusZ()});
    }
};
struct Lane {
    int                y;
    Point              uphill{};
    bool               overWater{};
    std::optional<int> originalGround;
};

struct Plan {
    VillageStyle const*   style{};
    std::vector<Lot>      lots;
    std::map<Point, Lane> lanes;
    History               history{};
};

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

int cell(int chunk);
Point homeAnchor(ChunkPos cp, uint64_t roll);
uint64_t villageRoll(uint64_t seed, int gx, int gz);
History historyFor(uint64_t roll, VillageStyle const* style = nullptr);
Point candidateCenter(int gx, int gz, uint64_t seed);
uint64_t positionSeed(uint64_t seed, int x, int z);
VillageStyle const* candidateStyle(WorldGenerator& gen, Point center);
Plan newVillage(OverworldGeneratorMultinoise& gen, BlockSource& region, Point center, uint64_t roll);

bool overlaps(Point p, int radius, BoundingBox const& box);
NativeVillage readStreets(VillageStart const& start);
Plan extendVillage(
    OverworldGeneratorMultinoise& gen,
    BlockSource&                  region,
    NativeVillage const&          village,
    uint64_t                      roll
);

Block const* material(std::string_view id);
void clearPlanCache();

} // namespace terra_reshape::worldgen::village
