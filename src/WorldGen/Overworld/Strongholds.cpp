#include "WorldGen/Overworld/Strongholds.h"

#include "Core/Noise/Noise.h"
#include "Core/WorldContext.h"
#include "ll/api/memory/Hook.h"
#include "mc/world/actor/ActorDefinitionIdentifier.h"
#include "mc/world/level/BaseMobSpawner.h"
#include "mc/world/level/BlockSource.h"
#include "mc/world/level/block/Block.h"
#include "mc/world/level/block/actor/ChestBlockActor.h"
#include "mc/world/level/block/actor/MobSpawnerBlockActor.h"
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

enum class Theme { Crypt, Archive, Armory, Nest, Shrine, Vault };
struct Room {
    Exit        entry;
    BoundingBox hall, box;
    Theme       theme;
};

// 使用整个要塞的固定拼块和种子规划。所有区块得到相同房间和通道，各自只写本次生成边界内的方块。
std::vector<Room> plan(StructureStart const& start, uint64_t seed, int minY, int maxY) {
    std::vector<Exit> exits;
    std::vector<Room> rooms;
    auto const& bounds = start.boundingBox.get();
    auto const& pieces = start.pieces.get();
    for (auto const& piece : pieces) {
        if (piece->getType() != Type::StrongholdStraight) continue;
        auto const& b = piece->mBoundingBox.get();
        auto p = middle(b);
        if (b.max.x - b.min.x == 4) {
            exits.push_back({{b.min.x, p.y, p.z}, -1, 0});
            exits.push_back({{b.max.x, p.y, p.z}, 1, 0});
        } else {
            exits.push_back({{p.x, p.y, b.min.z}, 0, -1});
            exits.push_back({{p.x, p.y, b.max.z}, 0, 1});
        }
    }
    auto pick = [&](size_t n) {
        seed = noise::splitMix64(seed);
        return seed % n;
    };
    auto fits = [&](BoundingBox const& b) {
        if (b.min.x < bounds.min.x || b.max.x > bounds.max.x || b.min.z < bounds.min.z || b.max.z > bounds.max.z
            || b.min.y < minY + 5 || b.max.y >= maxY) return false;
        for (auto const& piece : pieces)
            if (overlaps(b, piece->mBoundingBox.get())) return false;
        for (auto const& room : rooms)
            if (overlaps(b, room.box) || overlaps(b, room.hall)) return false;
        return true;
    };

    std::array themes{Theme::Crypt, Theme::Archive, Theme::Armory, Theme::Nest, Theme::Shrine};
    for (size_t n = themes.size(); n > 1; --n) std::swap(themes[n - 1], themes[pick(n)]);
    auto const target = 4 + pick(3);
    // 先沿新房间继续向前或转弯，走不通再从别的原版走廊开辟支路。
    for (size_t n = exits.size(); n > 1; --n) std::swap(exits[n - 1], exits[pick(n)]);
    while (!exits.empty() && rooms.size() < target) {
        auto e = exits.back();
        exits.pop_back();
        auto hall = e.bounds(1, 4, 2, 3);
        if (!fits(hall)) continue;
        auto box = e.bounds(5, 13, 4, 5);
        if (!fits(box)) continue;
        rooms.push_back({e, hall, box, themes[rooms.size() % themes.size()]});
        std::array next{Exit{e.at(13), e.dx, e.dz}, Exit{e.at(9, 4), -e.dz, e.dx}, Exit{e.at(9, -4), e.dz, -e.dx}};
        std::swap(next[2], next[pick(3)]);
        exits.insert(exits.end(), next.begin(), next.end());
    }
    if (!rooms.empty()) rooms.back().theme = Theme::Vault;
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
        if (&old == block || old.getTypeName() == "minecraft:bedrock" || region.getBlockEntity(pos)) return;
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
        if (!overlaps(e.bounds(0, 13, 4, 5), clip)) return;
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
                    else if (y == -1) put(p, s == 0 ? pal.trim : pal.tile);
                    else if (y == 3) put(p, arch && s == 0 ? accent : pal.trim);
                    else put(p, arch && y == 2 && s != 0 ? pal.trim : pal.air);
                }
            }
        }
        if (!overlaps(room.box, clip)) return;
        for (int f = -4; f <= 4; ++f) {
            for (int s = -4; s <= 4; ++s) {
                int edge = std::max(std::abs(f), std::abs(s));
                bool pillar = std::abs(f) == 3 && std::abs(s) == 3;
                for (int y = 5; y >= -1; --y) {
                    if (f == -4 && std::abs(s) <= 2 && y <= 3) continue;
                    auto p = at(f, s, y);
                    auto const* block = pal.air;
                    if (y == 5) block = edge == 2 ? accent : pal.tile;
                    else if (y == -1) block = edge == 2 ? accent : (f == 0 || s == 0) ? pal.trim : pal.tile;
                    else if (pillar) block = y == 0 || y == 4 ? pal.carved : accent;
                    else if (edge == 4) block = y == 3 ? pal.trim : roll(p) % 6 == 0 ? pal.cracked : pal.brick;
                    else if (edge == 3 && y == 4) block = pal.trim;
                    put(p, block);
                }
            }
        }
        if (!dark) put(at(0, 0, 5), pal.light);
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
        auto const pos = at(0, 0, 0);
        if (clip.contains(pos)) logger.debug(tr("strongholds.room", int(theme), pos.x, pos.y, pos.z, e.dx, e.dz));
    }
};

LL_TYPE_INSTANCE_HOOK(
    StrongholdHook, ll::memory::HookPriority::Normal, StructureStart, &StructureStart::$postProcess,
    bool, BlockSource& region, Random& random, BoundingBox const& chunkBB
) {
    bool const result = origin(region, random, chunkBB);
    auto const& parts = pieces.get();
    if (parts.empty()) return result;
    auto const first = parts.front()->getType();
    if (first != Type::StrongholdStartPiece && first != Type::StrongholdStairsDown) return result;
    auto const config = ConfigManager::getInstance().snapshot();
    if (!config->enabled || !config->overworld.enabled || !config->overworld.dungeons) return result;
    auto const world = core::WorldContext::getInstance().latestSeed(core::DimensionKind::Overworld);
    auto const seed = noise::deriveSeed(world, (uint64_t(uint32_t(chunkX)) << 32) | uint32_t(chunkZ));
    auto const rooms = plan(*this, seed, region.getMinHeight(), region.getMaxHeight());
    static Palette const palette;
    Builder const builder{region, chunkBB, palette, seed};
    for (auto const& part : parts) builder.renovate(*part);
    for (auto const& room : rooms) builder.expand(room);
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
