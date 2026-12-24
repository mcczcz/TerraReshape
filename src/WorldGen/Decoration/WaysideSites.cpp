#include "WorldGen/Decoration/ChunkDecorator.h"

#include "WorldGen/Overworld/VillagePlan.h"
#include "mc/world/level/BlockPalette.h"
#include "mc/world/level/Level.h"
#include "mc/world/level/levelgen/structure/StructureFeature.h"
#include "mc/world/level/levelgen/structure/StructureFeatureRegistry.h"
#include "mc/world/level/levelgen/structure/StructureManager.h"
#include "mc/world/level/levelgen/structure/StructureSettings.h"
#include "mc/world/level/levelgen/structure/StructureStart.h"
#include "mc/world/level/levelgen/structure/StructureTemplate.h"
#include "mc/world/level/levelgen/v1/OverworldGeneratorMultinoise.h"

#include <mutex>
#include <string>

namespace terra_reshape::worldgen::decoration {
namespace {

using village::Point;
using village::shift;

bool nearStructure(OverworldGeneratorMultinoise& gen, int cx, int cz, int y, uint64_t seed, bool villages) {
    // 自建村在外围宅地之外再留一个区块，原版村额外预留街边扩建空间。
    if (villages) {
        auto [x, z] = village::candidateCenter(village::cell(cx), village::cell(cz), seed);
        if (std::max(std::abs((x >> 4) - cx), std::abs((z >> 4) - cz)) <= village::villageRadius + 1) return true;
    }
    int x = cx * 16, z = cz * 16;
    BoundingBox area{{x - 26, y - 10, z - 26}, {x + 41, y + 20, z + 41}};
    auto const& registry = gen.mStructureFeatureRegistry.get();
    for (auto const& feature : registry->mStructureFeatures.get()) {
        bool hit = false;
        feature->foreachIntersectingStructureStart(area, [&](StructureStart& start) {
            auto const& bounds = start.boundingBox.get();
            if (start.isValid() && bounds.max.y >= area.min.y && bounds.min.y <= area.max.y) hit = true;
        });
        if (hit) return true;
    }
    return false;
}

StructureTemplate& siteTemplate(BlockSource& region, std::string_view name) {
    auto& level = region.getLevel();
    auto manager = level.getStructureManager();
    static std::mutex mutex;
    std::lock_guard lock(mutex);
    auto& structure = manager->getOrCreate("terrareshape:wayside/" + std::string(name));
    if (structure.rawSize().x == 0) manager->load(structure, level.getServerResourcePackManager(), nullptr);
    return structure;
}

bool coastal(ColumnInfo const& c) {
    return c.kind == Kind::Fjord || c.kind == Kind::SeaCliffs || c.kind == Kind::RockyShore
        || c.kind == Kind::DuneCoast || c.kind == Kind::SaltMarsh || c.kind == Kind::Atoll
        || c.kind == Kind::VolcanicIsle || containsAny(c.biome, {"beach", "ocean"})
        || c.probe.duneCoast > 0.3f || c.probe.shorePlatform > 0.3f || c.probe.cove > 0.3f;
}

std::string_view landSite(ColumnInfo const& c, bool coast, bool shore, uint32_t roll) {
    auto pick = [roll](auto const& names) -> std::string_view { return names[roll % std::size(names)]; };
    if (coast) {
        constexpr char const* shoreSites[] = {"lighthouse", "salt_pans", "beached_boat", "ruined_beacon"};
        if (shore && c.y <= kSeaLevel + 4) return pick(shoreSites);
        return (roll & 1) ? "lighthouse" : "ruined_beacon";
    }
    if (c.probe.pass > 0.45f) return (roll & 1) ? "pass_shelter" : "mountain_inn";
    if (c.kind == Kind::AlpineMeadow || c.kind == Kind::Treeline || c.probe.dominant == Landform::Alpine
        || c.y >= 125 || containsAny(c.biome, {"mountain", "peaks", "snowy_slopes", "extreme_hills"})) {
        constexpr char const* mountains[] = {"mountain_inn", "pass_shelter", "watchtower", "signal_pyre",
                                             "broken_gate", "shepherd_hut"};
        return pick(mountains);
    }
    if (isDryBiome(c.biome) || c.kind == Kind::SaltFlat || c.probe.badlands > 0.4f) {
        constexpr char const* dry[] = {"caravan_rest", "desert_cistern", "potters_yard", "sun_obelisk",
                                      "quarry_hoist", "lost_arcade"};
        return pick(dry);
    }
    if (containsAny(c.biome, {"swamp", "jungle", "mangrove"}) || c.kind == Kind::Floodplain) {
        if (shore) return (roll & 1) ? "fisher_hut" : "net_yard";
        constexpr char const* wet[] = {"reed_workshop", "overgrown_temple", "moss_aqueduct"};
        return pick(wet);
    }
    if (containsAny(c.biome, {"forest", "birch", "taiga", "grove", "cherry"})) {
        if (c.patch.glade > 0.6f) {
            constexpr char const* camps[] = {"ruined_sawmill", "logging_camp", "hunter_cabin", "ranger_hide"};
            return pick(camps);
        }
        constexpr char const* forest[] = {"logging_camp", "charcoal_kiln", "hunter_cabin", "ruined_sawmill",
                                         "ranger_hide", "forest_shrine"};
        return pick(forest);
    }
    constexpr char const* fields[] = {"abandoned_farm", "shepherd_hut", "old_well", "hay_barn",
                                      "wayside_market", "broken_windmill"};
    return pick(fields);
}

struct Crossing {
    Point start, dir;
    int length, level;
    bool dock;
};

} // namespace

void ChunkDecorator::placeWaysideSite(OverworldGeneratorMultinoise& generator) {
    if (!mPal.air || !mPal.cobble || !mPal.sandstone) return;
    // 每 256 格方区四个错开的候选位。一个兼顾陆地，另外三个只在岸边或水道上试放。
    int gx = mChunkX >> 3, gz = mChunkZ >> 3;
    auto roll = noise::cellHash2D(gx, gz, noise::deriveSeed(mSeed, 0x57415953));
    if ((mChunkX & 7) != 2 + int(roll & 3) || (mChunkZ & 7) != 2 + int((roll >> 2) & 3)) return;
    auto group = noise::cellHash2D(gx >> 1, gz >> 1, noise::deriveSeed(mSeed, 0x53495445));
    bool inland = ((gx & 1) + 2 * (gz & 1)) == int(group & 3);
    int wet = 0;
    bool coast = false;
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) {
            auto const& c = col(x, z);
            wet += c.water;
            coast |= coastal(c);
        }
    }
    bool shore = wet >= 12;
    if ((!inland && !shore) || wet == 256) return;
    if (nearStructure(generator, mChunkX, mChunkZ, col(8, 8).y, mSeed, mConfig.overworld.villages)) return;

    auto at = [&](Point p) -> ColumnInfo const& { return col(p.first, p.second); };
    auto inside = [](Point p) { return p.first >= 0 && p.first < 16 && p.second >= 0 && p.second < 16; };
    auto clear = [&](Point p, int bottom, int top) {
        for (int y = bottom; y <= top; ++y) {
            auto const& block = blockAt(p.first, y, p.second);
            if (block.isAir() || block.hasProperty(BlockProperty::Leaves) || block.hasProperty(BlockProperty::TopSnow))
                continue;
            if (mRegion.isSolidBlockingBlock(pos(p.first, y, p.second)) || mRegion.getBlockEntity(pos(p.first, y, p.second))
                || block.hasProperty(BlockProperty::Liquid) || block.hasProperty(BlockProperty::Door)) return false;
        }
        return true;
    };
    auto put = [&](Point p, int y, Block const* b) {
        mRegion.setBlockAndRetainCompatibleBlockActor(pos(p.first, y, p.second), *b, 2);
    };
    auto support = [&](Point p, int y, Block const* block) {
        for (int depth = 1; depth <= 12 && y-depth >= mMinY; ++depth) {
            if (mRegion.isSolidBlockingBlock(pos(p.first, y-depth, p.second))) break;
            put(p, y-depth, block);
        }
    };
    // 岸边逐行寻找连续水面。必须连到对岸才搭桥，码头末端仍须向外留出水面。
    auto crossing = [&](Point start, Point dir, bool dock) -> std::optional<Crossing> {
        Point across{-dir.second, dir.first};
        auto const& bank = at(start);
        if (!bank.valid || !at(shift(start, dir, 1)).water) return {};
        int water = at(shift(start, dir, 1)).y;
        int level = water + 1;
        if (std::abs(bank.y - level) > 1 || level + 3 >= mRegion.getMaxHeight()) return {};
        int length = 1;
        while (length <= 12) {
            Point p = shift(start, dir, length);
            if (!inside(p)) return {};
            if (!at(p).water) break;
            if (dock && length == 7) break;
            ++length;
        }
        if (dock) {
            if (length != 7 || !at(shift(start, dir, length)).water) return {};
            length = 5;
        } else if (length < 4 || length > 12) return {};
        for (int i = 0; i <= length; ++i) {
            bool land = i == 0 || (!dock && i == length);
            for (int j = -1; j <= 1; ++j) {
                Point p = shift(shift(start, dir, i), across, j);
                auto const& c = at(p);
                if (land) {
                    if (!c.valid || std::abs(c.y-level) > 1) return {};
                } else if (!c.water || c.y != water) return {};
                if (!clear(p, c.y+1, level+3)) return {};
                if (!land && j != 0 && (i == 1 || i == length-1 || i % 4 == 0)) {
                    int bed = water - 1;
                    while (bed >= level-12 && bed >= mMinY && !mRegion.isSolidBlockingBlock(pos(p.first, bed, p.second)))
                        --bed;
                    if (bed < level-12 || bed < mMinY) return {};
                }
            }
        }
        return Crossing{start, dir, length, level, dock};
    };
    auto buildCrossing = [&](Crossing const& span) {
        auto [start, dir, length, y, dock] = span;
        Point across{-dir.second, dir.first};
        bool stone = !dock && (roll & 0x100);
        auto* deck = findBlock(stone ? "minecraft:stone_bricks" : "minecraft:spruce_planks");
        auto* post = findBlock(stone ? "minecraft:cobblestone" : "minecraft:spruce_log");
        auto* rail = findBlock(stone ? "minecraft:cobblestone_wall" : "minecraft:spruce_fence");
        auto* lamp = findBlock("minecraft:lantern");
        auto* barrel = findBlock("minecraft:barrel");
        if (!deck || !post || !rail || !lamp || !barrel) return;
        for (int i = 0; i <= length; ++i) {
            for (int j = -1; j <= 1; ++j) {
                Point p = shift(shift(start, dir, i), across, j);
                bool pier = j != 0 && (i == 1 || i == length - 1 || (!stone && i % 4 == 0));
                if (at(p).valid || pier) support(p, y, post);
                if (stone && (i == 2 || i == length-2) && length >= 7) put(p, y-1, deck);
                put(p, y, pier ? post : deck);
                for (int dy = 1; dy <= 3; ++dy) put(p, y+dy, mPal.air);
                if (!dock && j != 0 && i > 0 && i < length) put(p, y+1, rail);
                if (dock && pier) put(p, y+1, post);
                if (j == 1 && i == 1) put(p, y+2, lamp);
            }
        }
        if (dock) put(shift(shift(start, dir, length), across, -1), y+1, barrel);
    };
    if (shore) {
        for (bool dock : {false, true}) {
            if (dock && (roll & 0x40)) break;
            for (int n = 0; n < 144; ++n) {
                int k = (n + int(roll % 144)) % 144;
                Point p{2 + k/12, 2 + k%12};
                for (auto [dx, dz] : directions) {
                    if (auto span = crossing(p, {dx, dz}, dock)) {
                        buildCrossing(*span);
                        return;
                    }
                }
            }
        }
        if (!inland && !coast && !containsAny(col(8, 8).biome, {"swamp", "jungle", "mangrove"})) return;
    }

    // 模板始终落在单个区块内。选择较平的地基，入口朝低处，矿口背面则需要山体。
    struct Plot {
        Point center;
        int floor, turn, score;
        std::string_view name;
    };
    std::optional<Plot> best;
    constexpr Point facing[] = {{0,-1}, {1,0}, {0,1}, {-1,0}};
    auto draw = noise::rehash(roll, 0xC0A57);
    // 多个备选地基可能共用同一列，只扫描一次树干和上方障碍。
    std::array<bool, 256> open{};
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) {
            auto const& c = col(x, z);
            if ((!c.valid && !c.water) || c.y + 6 >= mRegion.getMaxHeight()) continue;
            open[x*16+z] = clear({x,z}, c.y+1, std::min(c.y+20, std::max(c.canopy, c.y+6)));
        }
    }
    for (int x = 4; x <= 11; ++x) {
        for (int z = 4; z <= 11; ++z) {
            Point center{x, z};
            auto const& c = at(center);
            if (!c.valid || barrenBiome(c.kind) || c.probe.crater > 0.3f || c.probe.glacier > 0.4f
                || c.y < kSeaLevel - 6 || c.y + 20 >= mRegion.getMaxHeight()) continue;
            bool highland = c.y >= 95 || isRockyBiome(c.biome) || c.probe.fracturedRock > 0.2f;
            for (int n = 0; n < 4; ++n) {
                int turn = (n + int((roll >> 6) & 3)) % 4;
                auto front = facing[turn];
                Point side{-front.second, front.first};
                auto const& door = at(shift(center, front, 4));
                if (!door.valid) continue;
                bool mine = highland && at(shift(center, front, -4)).y >= door.y + 4 && draw % 3 == 0;
                auto name = mine ? std::string_view{"collapsed_mine"} : landSite(c, coast, shore, draw);
                int low = door.y, high = door.y;
                bool fits = true;
                for (int u = -3; u <= 3 && fits; ++u) {
                    for (int v = -3; v <= 3; ++v) {
                        auto const& ground = at(shift(shift(center, side, u), front, v));
                        if (!ground.valid || ground.y < door.y - 2 || ground.y > door.y + (mine && v <= 0 ? 6 : 2)) {
                            fits = false;
                            break;
                        }
                        if (mine && v <= 0) continue;
                        low = std::min(low, ground.y);
                        high = std::max(high, ground.y);
                    }
                }
                if (!fits || high-low > 3) continue;
                int floor = std::clamp((low+high+1)/2, door.y-1, door.y+1);
                if (high-floor > 2 || floor-low > 2) continue;
                int score = 8*(high-low) + std::abs(door.y-floor) + n - (mine ? 32 : 0);
                if (woodland(c)) score -= int(5 * c.patch.glade);
                if (best && best->score <= score) continue;
                for (int u = -4; u <= 4 && fits; ++u) {
                    for (int v = -4; v <= 4; ++v) {
                        Point p = shift(shift(center, side, u), front, v);
                        auto const& ground = at(p);
                        bool core = std::abs(u) <= 3 && std::abs(v) <= 3;
                        if (!open[p.first*16+p.second] || (!core && ground.y > floor+2 && !(mine && v < 0))) {
                            fits = false;
                            break;
                        }
                        if (core && !mRegion.isSolidBlockingBlock(pos(p.first, std::min(floor, ground.y)-1, p.second))) {
                            fits = false;
                            break;
                        }
                    }
                }
                if (fits) best = Plot{center, floor, turn, score, name};
            }
        }
    }
    if (!best) return;
    auto [center, floor, turn, score, name] = *best;
    auto& building = siteTemplate(mRegion, name);
    auto size = building.rawSize();
    if (size.x != 9 || size.z != 9 || floor + size.y > mRegion.getMaxHeight()) return;
    bool dry = name == "caravan_rest" || name == "desert_cistern" || name == "sun_obelisk"
            || name == "lost_arcade" || name == "salt_pans";
    auto* base = dry ? mPal.sandstone : mPal.cobble;
    for (int x = -3; x <= 3; ++x) {
        for (int z = -3; z <= 3; ++z) {
            Point p = shift(center, {x, z}, 1);
            support(p, floor, base);
        }
    }
    StructureSettings settings{};
    settings.setPaletteName("default");
    settings.mIgnoreEntities = true;
    settings.mIntegrityValue = 100.0f;
    settings.mRotation = static_cast<Rotation>(turn);
    settings.mStructureSize = size;
    settings.setPivot({0, 0, 0});
    auto bounds = building.getTransformedBounds({0, 0, 0}, settings);
    auto corner = pos(center.first-4, floor, center.second-4);
    building.placeInWorld(mRegion, mRegion.getLevel().getBlockPalette(), corner - bounds.min, settings, nullptr, false);
}

} // namespace terra_reshape::worldgen::decoration
