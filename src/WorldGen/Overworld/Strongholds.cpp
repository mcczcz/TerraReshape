#include "WorldGen/Overworld/Strongholds.h"

#include "Core/Noise/Noise.h"
#include "Core/WorldContext.h"
#include "WorldGen/Decoration/Palette.h"
#include "ll/api/memory/Hook.h"
#include "mc/world/actor/ActorDefinitionIdentifier.h"
#include "mc/world/level/BaseMobSpawner.h"
#include "mc/world/level/BlockSource.h"
#include "mc/world/level/block/Block.h"
#include "mc/world/level/block/actor/ChestBlockActor.h"
#include "mc/world/level/block/actor/MobSpawnerBlockActor.h"
#include "mc/world/level/levelgen/structure/MineshaftCorridor.h"
#include "mc/world/level/levelgen/structure/StructurePiece.h"
#include "mc/world/level/levelgen/structure/StructureStart.h"
#include "mod/Global.h"

#include <algorithm>
#include <array>
#include <vector>

namespace terra_reshape::worldgen {
namespace {

using Type = StructurePieceType;

bool overlaps(BoundingBox const& a, BoundingBox const& b) {
    return a.min.x <= b.max.x && a.max.x >= b.min.x && a.min.y <= b.max.y && a.max.y >= b.min.y
        && a.min.z <= b.max.z && a.max.z >= b.min.z;
}

BlockPos middle(BoundingBox const& b) {
    return {b.min.x + (b.max.x - b.min.x) / 2, b.min.y + 1, b.min.z + (b.max.z - b.min.z) / 2};
}

struct Exit {
    BlockPos door;
    int dx, dz;

    BlockPos at(int forward, int side = 0, int up = 0) const {
        return {door.x + dx * forward - dz * side, door.y + up, door.z + dz * forward + dx * side};
    }

    BoundingBox bounds(int first, int last, int width, int top) const {
        auto a = at(first, -width, -1);
        auto b = at(last, width, top);
        return {{std::min(a.x, b.x), a.y, std::min(a.z, b.z)}, {std::max(a.x, b.x), b.y, std::max(a.z, b.z)}};
    }
};

enum class Theme { Crypt, Archive, Armory, Nest, Shrine, Gallery, Pit, Vault };
struct Room {
    Exit        entry;
    BoundingBox hall, box;
    Theme       theme;
    int         parent, depth;
    bool        trail{};
};

bool fitsStructure(StructureStart const& start, BoundingBox const& b, int minY, int maxY) {
    auto const& bounds = start.boundingBox.get();
    if (b.min.x < bounds.min.x || b.max.x > bounds.max.x || b.min.z < bounds.min.z || b.max.z > bounds.max.z
        || b.min.y < minY + 5 || b.max.y >= maxY) return false;
    for (auto const& piece : start.pieces.get())
        if (overlaps(b, piece->mBoundingBox.get())) return false;
    return true;
}

// 使用整个要塞的固定拼块和种子规划。所有区块得到相同房间和通道，各自只写本次生成边界内的方块。
std::vector<Room> plan(StructureStart const& start, uint64_t seed, int minY, int maxY) {
    struct Branch { Exit exit; int parent = -1; };
    std::vector<Branch> exits;
    std::vector<Room> rooms;
    auto const& pieces = start.pieces.get();
    for (auto const& piece : pieces) {
        if (piece->getType() != Type::StrongholdStraight) continue;
        auto const& b = piece->mBoundingBox.get();
        auto p = middle(b);
        if (b.max.x - b.min.x == 4) {
            exits.push_back({Exit{{b.min.x, p.y, p.z}, -1, 0}});
            exits.push_back({Exit{{b.max.x, p.y, p.z}, 1, 0}});
        } else {
            exits.push_back({Exit{{p.x, p.y, b.min.z}, 0, -1}});
            exits.push_back({Exit{{p.x, p.y, b.max.z}, 0, 1}});
        }
    }
    auto pick = [&](size_t n) {
        seed = noise::splitMix64(seed);
        return seed % n;
    };
    auto fits = [&](BoundingBox const& b) {
        if (!fitsStructure(start, b, minY, maxY)) return false;
        for (auto const& room : rooms)
            if (overlaps(b, room.box) || overlaps(b, room.hall)) return false;
        return true;
    };

    std::array themes{Theme::Crypt, Theme::Archive, Theme::Armory, Theme::Nest, Theme::Shrine,
                      Theme::Gallery, Theme::Pit};
    for (size_t n = themes.size(); n > 1; --n) std::swap(themes[n - 1], themes[pick(n)]);
    auto const target = 7 + pick(3);
    // 先沿新房间继续向前或转弯，走不通再从别的原版走廊开辟支路。
    for (size_t n = exits.size(); n > 1; --n) std::swap(exits[n - 1], exits[pick(n)]);
    while (!exits.empty() && rooms.size() < target) {
        auto [e, parent] = exits.back();
        exits.pop_back();
        auto hall = e.bounds(1, 4, 2, 3);
        if (!fits(hall)) continue;
        auto theme = themes[rooms.size() % themes.size()];
        auto box = e.bounds(5, 13, 4, theme == Theme::Gallery ? 8 : 5);
        if (theme == Theme::Pit) box.min.y -= 4;
        if (!fits(box)) continue;
        int const index = int(rooms.size());
        rooms.push_back({e, hall, box, theme, parent, parent < 0 ? 1 : rooms[parent].depth + 1});
        std::array next{Exit{e.at(13), e.dx, e.dz}, Exit{e.at(9, 4), -e.dz, e.dx}, Exit{e.at(9, -4), e.dz, -e.dx}};
        std::swap(next[2], next[pick(3)]);
        for (auto const& branch : next) exits.push_back({branch, index});
    }
    if (!rooms.empty()) {
        auto const deepest = std::ranges::max_element(rooms, {}, &Room::depth);
        deepest->theme = Theme::Vault;
        for (int i = int(deepest - rooms.begin()); i >= 0; i = rooms[i].parent) rooms[i].trail = true;
    }
    return rooms;
}

Block const* material(char const* name) {
    return Block::tryGetFromRegistry(HashedString{name}).as_ptr();
}

struct Palette {
    Block const* air      = material("minecraft:air");
    Block const* brick    = material("minecraft:deepslate_bricks");
    Block const* cracked  = material("minecraft:cracked_deepslate_bricks");
    Block const* tile     = material("minecraft:deepslate_tiles");
    Block const* trim     = material("minecraft:polished_deepslate");
    Block const* carved   = material("minecraft:chiseled_deepslate");
    Block const* moss     = material("minecraft:mossy_stone_bricks");
    Block const* glyph    = material("minecraft:chiseled_stone_bricks");
    Block const* tuff     = material("minecraft:tuff_bricks");
    Block const* copper   = material("minecraft:waxed_chiseled_copper");
    Block const* bronze   = material("minecraft:waxed_oxidized_cut_copper");
    Block const* green    = material("minecraft:dark_prismarine");
    Block const* crying   = material("minecraft:crying_obsidian");
    Block const* light    = material("minecraft:sea_lantern");
    Block const* wood     = material("minecraft:dark_oak_planks");
    Block const* bars     = material("minecraft:iron_bars");
    Block const* web      = material("minecraft:web");
    Block const* books    = material("minecraft:bookshelf");
    Block const* bone     = material("minecraft:bone_block");
    Block const* spawner  = material("minecraft:mob_spawner");
    Block const* chest    = material("minecraft:chest");
    Block const* magma    = material("minecraft:magma");
    Block const* ladder[6] = {nullptr, nullptr,
        Block::tryGetFromRegistry(HashedString{"minecraft:ladder"}, {{"facing_direction", 2}}).as_ptr(),
        Block::tryGetFromRegistry(HashedString{"minecraft:ladder"}, {{"facing_direction", 3}}).as_ptr(),
        Block::tryGetFromRegistry(HashedString{"minecraft:ladder"}, {{"facing_direction", 4}}).as_ptr(),
        Block::tryGetFromRegistry(HashedString{"minecraft:ladder"}, {{"facing_direction", 5}}).as_ptr()};
    Block const* railNS   = material("minecraft:rail");
    Block const* railEW   = Block::tryGetFromRegistry(HashedString{"minecraft:rail"}, {{"rail_direction", 1}}).as_ptr();
    Block const* coal     = material("minecraft:coal_ore");
    Block const* iron     = material("minecraft:iron_ore");
    Block const* lantern  = material("minecraft:lantern");
    Block const* workbench = material("minecraft:crafting_table");
    Block const* furnace  = material("minecraft:furnace");
};

bool masonry(Block const& block) {
    auto const& name = block.getTypeName();
    return name == "minecraft:stone_bricks" || name == "minecraft:mossy_stone_bricks"
        || name == "minecraft:cracked_stone_bricks" || name == "minecraft:chiseled_stone_bricks";
}

struct Builder {
    BlockSource&       region;
    BoundingBox const& clip;
    Palette const&     pal;
    uint64_t           seed;

    void put(BlockPos pos, Block const* block) const {
        if (!block || !clip.contains(pos)) return;
        auto const& old = region.getBlock(pos);
        auto const& name = old.getTypeName();
        if (&old == block || name == "minecraft:bedrock" || name == "minecraft:end_portal_frame"
            || name == "minecraft:end_portal" || name == "minecraft:rail" || region.getBlockEntity(pos)) return;
        region.setBlockAndRetainCompatibleBlockActor(pos, *block, 2);
    }

    uint64_t roll(BlockPos p) const {
        return noise::deriveSeed(seed ^ uint32_t(p.y), (uint64_t(uint32_t(p.x)) << 32) | uint32_t(p.z));
    }

    void guard(BlockPos pos, char const* mob) const {
        if (!clip.contains(pos) || !region.getBlock(pos).isAir()) return;
        put(pos, pal.spawner);
        auto* actor = region.getBlockEntity(pos);
        if (actor && actor->getType() == BlockActorType::MobSpawner) {
            auto* spawner = static_cast<MobSpawnerBlockActor*>(actor)->mSpawner.get();
            if (spawner) spawner->setEntityId(ActorDefinitionIdentifier{mob});
        }
    }

    void loot(BlockPos pos, char const* table) const {
        if (!clip.contains(pos) || !region.getBlock(pos).isAir()) return;
        put(pos, pal.chest);
        auto* actor = region.getBlockEntity(pos);
        if (actor && actor->getType() == BlockActorType::Chest) {
            static_cast<ChestBlockActor*>(actor)->setLootTable(table, 1 + static_cast<int>(roll(pos) % 0x7ffffffe));
        }
    }

    // 原版拼块仅重砌石砖。门、书架、楼梯、传送门框、岩浆和原版箱子保持原样。
    void renovate(StructurePiece const& piece) const {
        auto const& b = piece.mBoundingBox.get();
        if (!overlaps(b, clip)) return;
        auto const type = piece.getType();
        auto const c = middle(b);
        auto const* accent = pal.copper;
        auto const* wall = pal.tuff;
        switch (type) {
        case Type::StrongholdPortalRoom: wall = pal.green; accent = pal.crying; break;
        case Type::StrongholdLibrary: wall = pal.wood; accent = pal.glyph; break;
        case Type::StrongholdPrisonHall: wall = pal.brick; accent = pal.carved; break;
        case Type::StrongholdFiveCrossing:
        case Type::StrongholdRoomCrossing: wall = pal.brick; accent = pal.bronze; break;
        case Type::StrongholdStairsDown:
        case Type::StrongholdStraightStairsDown:
        case Type::StrongholdStartPiece: wall = pal.trim; accent = pal.glyph; break;
        default: break;
        }
        bool const alongZ = b.max.z - b.min.z >= b.max.x - b.min.x;
        for (int x = std::max(clip.min.x, b.min.x); x <= std::min(clip.max.x, b.max.x); ++x) {
            for (int z = std::max(clip.min.z, b.min.z); z <= std::min(clip.max.z, b.max.z); ++z) {
                int const side = std::abs(alongZ ? x - c.x : z - c.z);
                int const along = alongZ ? z - b.min.z : x - b.min.x;
                bool const rib = along % 4 == 1;
                for (int y = b.min.y; y <= b.max.y; ++y) {
                    BlockPos p{x, y, z};
                    if (!clip.contains(p) || !masonry(region.getBlock(p))) continue;
                    auto const* block = wall;
                    if (y == b.min.y) block = side == 0 ? (rib ? accent : pal.trim) : pal.tile;
                    else if (y == b.max.y) block = rib ? (side == 0 ? pal.light : pal.trim) : pal.brick;
                    else if (rib) block = y == c.y || y == b.max.y - 1 ? accent : pal.trim;
                    else if (roll(p) % 7 == 0) block = type == Type::StrongholdLibrary ? pal.glyph : pal.cracked;
                    put(p, block);
                }
            }
        }
    }

    void expand(Room const& room) const {
        auto const& e = room.entry;
        if (!overlaps(e.bounds(0, 4, 2, 3), clip) && !overlaps(room.box, clip)) return;
        auto const theme = room.theme;
        bool const dark = theme == Theme::Nest || theme == Theme::Crypt || theme == Theme::Vault;
        auto const* accent = theme == Theme::Shrine ? pal.green : theme == Theme::Archive ? pal.wood
                           : theme == Theme::Vault ? pal.bronze : theme == Theme::Crypt ? pal.bone
                           : theme == Theme::Nest ? pal.moss : pal.copper;
        auto at = [&](int f, int s, int y) { return e.at(9 + f, s, y); };

        // 拱廊与两侧门洞。向前、左、右三条中轴留给后续分支。
        for (int f = 0; f <= 5; ++f) {
            bool const arch = f == 0 || f == 5;
            for (int s = -2; s <= 2; ++s) {
                for (int y = -1; y <= 3; ++y) {
                    auto const p = e.at(f, s, y);
                    if (std::abs(s) == 2) put(p, arch ? pal.carved : pal.brick);
                    else if (y == -1) put(p, s == 0 ? (room.trail ? pal.copper : pal.trim) : pal.tile);
                    else if (y == 3) put(p, arch && s == 0 ? accent : pal.trim);
                    else if (theme == Theme::Vault && f == 5)
                        put(p, s == 0 && y < 2 ? pal.cracked : y == 2 ? pal.bronze : pal.brick);
                    else put(p, arch && y == 2 && s != 0 ? pal.trim : pal.air);
                }
            }
        }
        if (!overlaps(room.box, clip)) return;
        for (int f = -4; f <= 4; ++f) {
            for (int s = -4; s <= 4; ++s) {
                int edge = std::max(std::abs(f), std::abs(s));
                bool pillar = std::abs(f) == 3 && std::abs(s) == 3;
                int const top = theme == Theme::Gallery ? 8 : 5;
                for (int y = top; y >= -1; --y) {
                    if (f == -4 && std::abs(s) <= 2 && y <= 3) continue;
                    auto p = at(f, s, y);
                    auto const* block = pal.air;
                    if (y == top) block = edge == 2 ? accent : pal.tile;
                    else if (y == -1) block = edge == 2 ? accent : (f == 0 || s == 0) ? pal.trim : pal.tile;
                    else if (pillar) block = y == 0 || y == 4 ? pal.carved : accent;
                    else if (edge == 4) block = y == 3 ? pal.trim : roll(p) % 6 == 0 ? pal.cracked : pal.brick;
                    else if (edge == 3 && y == top - 1) block = pal.trim;
                    put(p, block);
                }
            }
        }
        if (!dark) put(at(0, 0, theme == Theme::Gallery ? 8 : 5), pal.light);
        if (theme == Theme::Gallery) {
            // 环廊留出梯口。梯子靠房间后墙，避开中轴分支的门洞。
            for (int f = -3; f <= 3; ++f)
                for (int s = -3; s <= 3; ++s)
                    if (std::max(std::abs(f), std::abs(s)) >= 2) put(at(f, s, 3), pal.wood);
            int const facing = e.dx > 0 ? 4 : e.dx < 0 ? 5 : e.dz > 0 ? 2 : 3;
            for (int y = 0; y <= 4; ++y) put(at(3, 2, y), pal.ladder[facing]);
            loot(at(-2, -2, 4), "loot_tables/chests/stronghold_library.json");
            guard(at(-2, 2, 4), "minecraft:skeleton");
        } else if (theme == Theme::Pit) {
            // 十字桥连通所有潜在出口，坑底的阶梯给失足玩家留出回路。
            for (int f = -4; f <= 4; ++f) {
                for (int s = -4; s <= 4; ++s) {
                    int const edge = std::max(std::abs(f), std::abs(s));
                    for (int y = -5; y <= -1; ++y) {
                        if (y == -1 && (!f || !s)) continue;
                        auto const* block = edge == 4 || (std::abs(f) == 3 && std::abs(s) == 3) ? pal.brick
                            : y == -5 ? (edge == 2 ? pal.magma : pal.tile) : pal.air;
                        if (s == -3 && f >= -2 && f <= -1 && y <= f - 1) block = pal.trim;
                        if (s == -2 && f == -2 && y == -4) block = pal.trim;
                        put(at(f, s, y), block);
                    }
                }
            }
            loot(at(-1, 1, -4), "loot_tables/chests/stronghold_corridor.json");
        }
        for (int s : {-1, 1}) {
            for (int f : {-1, 1}) {
                switch (theme) {
                case Theme::Crypt: // 骨柱石棺
                    put(at(f, 2*s, 0), pal.glyph);
                    put(at(2*f, 2*s, 0), pal.trim);
                    put(at(2*f, 2*s, 1), pal.bone);
                    break;
                case Theme::Archive: // 高书柜和二层木梁
                    for (int y = 0; y < 4; ++y) {
                        put(at(f, 3*s, y), pal.books);
                        put(at(2*f, 3*s, y), y == 2 ? pal.wood : pal.books);
                    }
                    put(at(2*f, s, 3), pal.wood);
                    put(at(2*f, 2*s, 3), pal.wood);
                    break;
                case Theme::Armory: // 铜柱与栅栏武器库
                    for (int y = 0; y < 4; ++y) {
                        put(at(2*f, 2*s, y), y == 1 || y == 2 ? pal.bars : pal.copper);
                        put(at(f, 3*s, y), pal.bars);
                    }
                    break;
                case Theme::Nest: // 蛛网巢穴
                    for (int y = 0; y <= 3; ++y) put(at(2*f, 3*s, y), pal.web);
                    put(at(f, 2*s, 3), pal.web);
                    put(at(2*f, 2*s, 0), pal.moss);
                    break;
                case Theme::Shrine: // 四座发光祭坛
                    put(at(2*f, 2*s, 0), pal.green);
                    put(at(2*f, 2*s, 1), pal.crying);
                    put(at(2*f, 2*s, 2), pal.light);
                    break;
                case Theme::Gallery:
                    for (int y = 4; y < 7; ++y) put(at(f, 3*s, y), pal.books);
                    break;
                case Theme::Pit: break;
                case Theme::Vault: // 铁栏拱顶
                    for (int y = 0; y < 4; ++y) put(at(2*f, 2*s, y), y == 0 ? pal.bronze : pal.bars);
                    put(at(f, 2*s, 3), pal.bronze);
                    break;
                }
            }
        }
        if (dark) {
            put(at(0, 0, 0), pal.carved);
            guard(at(0, 0, 1), theme == Theme::Nest ? "minecraft:spider"
                                  : theme == Theme::Crypt ? "minecraft:zombie" : "minecraft:skeleton");
        }
        if (theme == Theme::Shrine) {
            put(at(0, 0, 0), pal.carved);
            put(at(0, 0, 1), pal.crying);
        }
        if (theme == Theme::Archive || theme == Theme::Armory || theme == Theme::Vault) {
            put(at(3, 1, 0), pal.carved);
            loot(at(3, 1, 1), theme == Theme::Archive ? "loot_tables/chests/stronghold_library.json"
                             : theme == Theme::Armory ? "loot_tables/chests/stronghold_corridor.json"
                                                     : "loot_tables/chests/stronghold_crossing.json");
        }
        if (theme == Theme::Vault) {
            put(at(3, -1, 0), pal.carved);
            loot(at(3, -1, 1), "loot_tables/chests/stronghold_library.json");
        }
        auto const pos = at(0, 0, 0);
        if (clip.contains(pos)) logger.debug(tr("strongholds.room", int(theme), pos.x, pos.y, pos.z, e.dx, e.dz));
    }

    void markTrail(Room const& room) const {
        if (!room.trail) return;
        auto const& e = room.entry;
        // 等所有门洞开完再铺路线，转角和交叉口也能连续跟踪。
        if (room.parent >= 0) {
            for (int f = -4; f < 0; ++f) put(e.at(f, 0, -1), pal.copper);
        }
        for (int f = 6; f <= 9; ++f) put(e.at(f, 0, -1), pal.copper);
    }
};

enum class MineWing { Camp, Quarry, SpiderDen, LoadingBay };

// 一个支线及其入口全部落在同一生成窗口，才能在写入前检查实际掘进面和积水。
bool canExcavate(Builder const& b, Exit const& e, BoundingBox const& area) {
    if (!b.clip.contains(area) || !b.clip.contains(e.door)) return false;
    if (!b.region.getBlock(e.door).isAir() || !b.region.getBlock(e.at(0, 0, 1)).isAir()) return false;
    auto const& p = decoration::palette();
    for (int x = area.min.x; x <= area.max.x; ++x) {
        for (int z = area.min.z; z <= area.max.z; ++z) {
            if (b.region.getHeightmapPos({x, area.min.y, z}).y < area.max.y + 4) return false;
            for (int y = area.min.y; y <= area.max.y; ++y) {
                BlockPos const pos{x, y, z};
                auto const& old = b.region.getBlock(pos);
                if (old.isAir()) continue;
                auto const& name = old.getTypeName();
                if (b.region.getBlockEntity(pos) || (!p.ground.contains(old) && !name.ends_with("_ore"))
                    || &old == p.magma || p.frozen.contains(old)) return false;
            }
        }
    }
    return true;
}

void digWing(Builder const& b, Exit const& e, MineshaftData const& wood, MineWing wing) {
    auto const& p = b.pal;
    auto const* log = &wood.mLogBlock;
    auto const* plank = &wood.mPlankBlock;
    auto const* fence = &wood.mFenceBlock;
    auto const* rail = e.dx ? p.railEW : p.railNS;
    auto put = [&](int f, int s, int y, Block const* block) { b.put(e.at(f, s, y), block); };
    bool const quarry = wing == MineWing::Quarry;
    int const roof = quarry ? 6 : 4;
    for (int f = 1; f <= 11; ++f) {
        int const width = f <= 4 ? 2 : 3;
        int const top = f <= 4 ? 3 : roof;
        bool const rib = f == 1 || f == 4 || f == 6 || f == 10;
        for (int s = -width; s <= width; ++s) {
            int const side = std::abs(s);
            for (int y = -1; y <= top; ++y) {
                auto const pos = e.at(f, s, y);
                bool const wall = side == width || f == 11 || (f == 5 && side > 1);
                auto const* block = p.air;
                if (y == -1) block = plank;
                else if (rib && side == width - 1 && y < top) block = f <= 4 ? fence : log;
                else if (y == top || wall) {
                    auto const& old = b.region.getBlock(pos);
                    if (rib && y == top) block = plank;
                    else if (quarry && f > 5 && y < top && b.roll(pos) % 12 == 0)
                        block = y < 2 ? p.iron : p.coal;
                    else if (old.isAir() && y != top && f >= 6 && f < 11)
                        block = y == 0 ? fence : p.air; // 天然洞壁缺口改成可眺望的栈道
                    else if (old.isAir() || y == top) block = plank;
                    else continue;
                }
                put(f, s, y, block);
            }
        }
    }
    for (int f = 1; f <= (quarry ? 5 : 9); ++f) put(f, 0, 0, rail);
    constexpr auto table = "loot_tables/chests/abandoned_mineshaft.json";
    switch (wing) {
    case MineWing::Camp:
        put(7, 2, 0, p.workbench);
        put(8, 2, 0, p.furnace);
        put(9, 2, 0, plank);
        put(9, 2, 1, p.lantern);
        put(7, -2, 0, plank);
        put(8, -2, 0, plank);
        b.loot(e.at(9, -2), table);
        break;
    case MineWing::LoadingBay:
        for (int f = 7; f <= 9; ++f) {
            put(f, -2, 0, log);
            put(f, 2, 0, plank);
            put(f, 2, 1, f == 8 ? p.lantern : fence);
        }
        put(10, 0, 0, log);
        b.loot(e.at(8, -2, 1), table);
        break;
    case MineWing::SpiderDen:
        for (int f = 6; f <= 10; ++f)
            for (int s : {-1, 1}) {
                put(f, s, 3, p.web);
                if (b.roll(e.at(f, s)) % 3 == 0) put(f, s, 1, p.web);
            }
        b.guard(e.at(8, 1), "minecraft:cave_spider");
        b.loot(e.at(10, -1), table);
        break;
    case MineWing::Quarry:
        // 中间是下沉采场，两边留木栈道。四级台阶一直通到底层。
        for (int f = 5; f <= 11; ++f) {
            for (int s = -2; s <= 2; ++s) {
                for (int y = -5; y < 0; ++y) {
                    if (f == 5 && y == -1) continue;
                    bool const wall = std::abs(s) == 2 || f == 5 || f == 11;
                    if (wall && y == -1) continue;
                    bool const step = s == 0 && y <= 4 - f;
                    put(f, s, y, wall || step || y == -5 ? p.tuff : p.air);
                }
            }
        }
        put(10, 1, -5, p.iron);
        put(9, -1, -5, p.coal);
        put(8, 2, 0, p.lantern);
        b.loot(e.at(10, -1, -4), table);
        break;
    }
}

bool expandMine(Builder const& b, StructureStart const& start) {
    for (auto const& part : start.pieces.get()) {
        if (part->getType() != Type::MineshaftCorridor) continue;
        auto const& box = part->mBoundingBox.get();
        if (!overlaps(box, b.clip)) continue;
        auto const& corridor = static_cast<MineshaftCorridor const&>(*part);
        if (corridor.spiderCorridor || corridor.numSections < 2) continue;
        bool const alongZ = box.max.x - box.min.x == 2;
        // 原版第 5n+2 格是木架，矿车候选在第 5n+1、5n+3 格。只从侧壁外第一格开始挖。
        for (int i = 1; i < corridor.numSections; ++i) {
            int const offset = 5 * i;
            for (int side : {-1, 1}) {
                Exit const e = alongZ
                    ? Exit{{box.min.x + 1 + side, box.min.y, box.min.z + offset}, side, 0}
                    : Exit{{box.min.x + offset, box.min.y, box.min.z + 1 + side}, 0, side};
                auto const roll = b.roll(e.door);
                if (roll % 100 >= 30) continue;
                auto const wing = MineWing((roll >> 12) % 4);
                auto area = e.bounds(1, 11, 3, wing == MineWing::Quarry ? 6 : 4);
                if (wing == MineWing::Quarry) area.min.y -= 4;
                if (!b.clip.contains(area) || !fitsStructure(start, area, b.region.getMinHeight(), b.region.getMaxHeight())
                    || !canExcavate(b, e, area)) continue;
                digWing(b, e, corridor.mMetadata.get(), wing);
                return true;
            }
        }
    }
    return false;
}

LL_TYPE_INSTANCE_HOOK(
    StrongholdHook, ll::memory::HookPriority::Normal, StructureStart, &StructureStart::$postProcess,
    bool, BlockSource& region, Random& random, BoundingBox const& chunkBB
) {
    bool const result = origin(region, random, chunkBB);
    auto const& parts = pieces.get();
    if (parts.empty()) return result;
    auto const first = parts.front()->getType();
    bool const mine = first == Type::MineshaftRoom;
    if (!mine && first != Type::StrongholdStartPiece && first != Type::StrongholdStairsDown) return result;
    auto const config = ConfigManager::getInstance().snapshot();
    if (!config->enabled || !config->overworld.enabled
        || !(mine ? config->overworld.mineshafts : config->overworld.dungeons)) return result;
    auto const world = core::WorldContext::getInstance().latestSeed(core::DimensionKind::Overworld);
    auto const seed = noise::deriveSeed(world, (uint64_t(uint32_t(chunkX)) << 32) | uint32_t(chunkZ));
    static Palette const palette;
    Builder const builder{region, chunkBB, palette, seed};
    if (mine) {
        if (result) expandMine(builder, *this);
        return result;
    }
    auto const rooms = plan(*this, seed, region.getMinHeight(), region.getMaxHeight());
    for (auto const& part : parts) builder.renovate(*part);
    for (auto const& room : rooms) builder.expand(room);
    for (auto const& room : rooms) builder.markTrail(room);
    auto const stairs = middle(parts.front()->mBoundingBox.get());
    if (chunkBB.contains(stairs)) logger.info(tr("strongholds.generated", stairs.x, stairs.y, stairs.z, rooms.size()));
    return result;
}

} // namespace

bool registerStrongholdHook() {
    int const status = StrongholdHook::hook();
    if (status != 0) logger.error(tr("strongholds.hook_failed", status));
    return status == 0;
}

void unregisterStrongholdHook() { StrongholdHook::unhook(); }

} // namespace terra_reshape::worldgen
