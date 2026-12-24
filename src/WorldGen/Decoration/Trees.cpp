#include "WorldGen/Decoration/ChunkDecorator.h"

#include <algorithm>
#include <cmath>
#include <ranges>
#include <string>

namespace terra_reshape::worldgen::decoration {

namespace {

// 原版本身就是高地的群系，地表已有雪/裸岩处理；地表材质表只修正被抬高的低地群系。
bool isHighlandBiome(std::string_view biomeName) {
    return containsAny(
        biomeName,
        {"peaks", "slopes", "grove", "meadow", "cherry", "mountain", "extreme_hills", "windswept", "stony"}
    );
}

bool isLakeVegetation(std::string_view name) {
    if (!name.starts_with("minecraft:")) return false;
    name.remove_prefix(sizeof("minecraft:") - 1);
    static constexpr std::string_view plants[] = {
        "short_grass", "tallgrass", "tall_grass", "fern", "large_fern", "double_plant", "deadbush",
        "dandelion", "poppy", "blue_orchid", "allium", "azure_bluet", "oxeye_daisy", "cornflower",
        "lily_of_the_valley", "sunflower", "lilac", "rose_bush", "peony", "red_flower", "yellow_flower",
        "pink_petals", "wildflowers", "leaf_litter", "short_dry_grass", "bush", "firefly_bush", "moss_carpet"
    };
    return std::ranges::find(plants, name) != std::end(plants) || name.ends_with("_sapling") || name == "sapling"
        || name.ends_with("_tulip");
}

[[nodiscard]] ::Block const* findAir() {
    static ::Block const* const air = findBlock("minecraft:air");
    return air;
}

// 从树梢向下计层。橡树在侧枝末端形成第二个叶团，云杉的宽窄层交替。
::Block const* treeBlock(TreeKind kind, TreeForm form, TreeBlocks blocks, int dx, int dz, int belowTip,
                         int dirX, int dirZ) {
    if (form == TreeForm::Forked) {
        // 主干在树梢下五格处分成一高一低两股，中央留出可见的枝杈。
        int const along = dx * dirX + dz * dirZ, across = dz * dirX - dx * dirZ;
        if (along == 0 && across == 0 && belowTip >= 5) return blocks.log;
        int const side = along < 0 ? -1 : 1;
        int const tip = side < 0 ? 2 : 1;
        int const reach = std::abs(along);
        if (across == 0 && ((reach == 1 && belowTip >= 3 && belowTip <= 5)
            || (reach == 2 && belowTip >= tip && belowTip <= 3))) return blocks.log;
        int const end = along - 2 * side, layer = belowTip - tip;
        return end * end + across * across + 2 * layer * layer <= (kind == TreeKind::Birch ? 4 : 6)
            ? blocks.leaves : nullptr;
    }
    if (dx == 0 && dz == 0 && belowTip >= 1) return blocks.log;
    int const radiusSq = dx * dx + dz * dz;
    if (form == TreeForm::Shrub)
        return belowTip <= 1 && radiusSq <= 1 + belowTip ? blocks.leaves : nullptr;
    if (kind == TreeKind::Spruce) {
        constexpr int rings[] = {0, 1, 2, 1, 5, 2, 8};
        return belowTip < 7 && radiusSq <= rings[belowTip] ? blocks.leaves : nullptr;
    }
    if (kind == TreeKind::Birch) {
        constexpr int rings[] = {1, 2, 5, 4, 2};
        return belowTip < 5 && radiusSq <= rings[belowTip] ? blocks.leaves : nullptr;
    }
    if (belowTip == 3 && dx == dirX && dz == dirZ) return blocks.log;
    int const branchX = dx - 2 * dirX, branchZ = dz - 2 * dirZ;
    if (branchX * branchX + branchZ * branchZ + 2 * (belowTip - 3) * (belowTip - 3) <= 3)
        return blocks.leaves;
    constexpr int rings[] = {1, 5, 8, 4};
    return belowTip < 4 && radiusSq <= rings[belowTip] ? blocks.leaves : nullptr;
}

::Block const* jungleTreeBlock(TreeForm form, TreeBlocks blocks, int dx, int dz, int dy,
                               int height, int dirX, int dirZ) {
    int const belowTip = height - dy, radiusSq = dx * dx + dz * dz;
    if (form == TreeForm::Shrub) {
        if (dx == 0 && dz == 0 && dy == 1) return blocks.log;
        int const middle = belowTip - 1;
        return radiusSq + 3 * middle * middle <= 4 ? blocks.leaves : nullptr;
    }
    bool const giant = form == TreeForm::Giant;
    if (dx == 0 && dz == 0 && belowTip > 0) return blocks.log;
    if (giant && dx >= 0 && dx <= 1 && dz >= 0 && dz <= 1 && dy <= height * 2 / 3) return blocks.log;

    // 顶冠呈浅伞形，冠底用横枝承托。层冠型在主干两侧错层长出叶盘。
    int const width = giant ? 4 : 3;
    if (belowTip == 2 && (dx == 0 || dz == 0) && radiusSq <= 4) return blocks.log;
    if (belowTip <= 2 && radiusSq <= (belowTip == 1 ? width * width : (width - 1) * (width - 1)))
        return blocks.leaves;
    if (form == TreeForm::Umbrella) return nullptr;
    int const along = dx * dirX + dz * dirZ, across = dz * dirX - dx * dirZ;
    int const tip = along < 0 ? height / 3 : height / 5;
    int const reach = std::abs(along), length = giant ? 3 : 2;
    if (across == 0 && reach > 0 && reach <= length && belowTip == tip) return blocks.log;
    int const end = reach - length, layer = belowTip - tip;
    return end * end + across * across + 3 * layer * layer <= 4 ? blocks.leaves : nullptr;
}

::Block const* savannaTreeBlock(TreeForm form, TreeBlocks blocks, int dx, int dz, int dy, int height,
                                int dirX, int dirZ) {
    bool const baobab = form == TreeForm::Baobab;
    int const fork = height - (baobab ? 6 : 4);
    int const lean = baobab ? 0 : (dy > fork / 2) + (dy > fork - 1);
    int const along = dx * dirX + dz * dirZ, across = dz * dirX - dx * dirZ;
    if (dy <= fork) {
        if (baobab && dx >= 0 && dx <= 1 && dz >= 0 && dz <= 1) return blocks.log;
        if (baobab && dy < fork - 2 && ((dx == -1 && dz == 0) || (dx == 0 && dz == -1))) return blocks.log;
        if (across == 0 && (along == lean || (!baobab && along == lean + 1
            && (dy == fork / 2 || dy == fork - 1)))) return blocks.log;
        return nullptr;
    }
    bool foliage = false;
    int const origin = baobab ? 0 : 2;
    for (int i = 0; i < (baobab ? 4 : 3); ++i) {
        int const reach = (along - origin) * directions[i][0] + across * directions[i][1];
        int const side = across * directions[i][0] - (along - origin) * directions[i][1];
        int const length = i == 0 ? 4 : (baobab ? 3 : 2);
        int const tip = height - 1 - (i % 2);
        int const rise = tip - fork;
        int const branchY = fork + 1 + (rise - 1) * reach / length;
        if (side == 0 && reach >= 0 && reach <= length && (dy == branchY || dy == branchY - 1))
            return blocks.log;
        int const d = reach - length, layer = dy - tip;
        if (layer >= 0 && layer <= 1 && d * d + side * side <= (layer == 0 ? 5 : 3)) foliage = true;
    }
    return foliage ? blocks.leaves : nullptr;
}

::Block const* matureTreeBlock(TreeKind kind, TreeBlocks blocks, TreeForm form, int dx, int dz,
                               int dy, int height, int dirX, int dirZ, uint32_t shape) {
    bool const giant = form == TreeForm::Giant;
    bool const willow = form == TreeForm::Willow;
    int const belowTip = height - dy;
    if (dx == 0 && dz == 0 && belowTip > 0) return blocks.log;
    if (giant && dx >= 0 && dx <= 1 && dz >= 0 && dz <= 1 && dy <= height * 2 / 3) return blocks.log;

    int const radiusSq = dx * dx + dz * dz;
    if (kind == TreeKind::Spruce) {
        int const depth = height * 2 / 3;
        if (belowTip > depth) return nullptr;
        int const width = 1 + 3 * belowTip / depth;
        int const radius = belowTip == 0 ? 0 : width - (belowTip % 3 == 1);
        auto const& offset = directions[(shape + belowTip / 3) % 4];
        int const shift = belowTip >= 4;
        int const cx = dx - shift * offset[0], cz = dz - shift * offset[1];
        if (belowTip % 3 == 0 && (dx == 0 || dz == 0) && radiusSq <= (radius - 1) * (radius - 1)
            && belowTip > 0) return blocks.log;
        return cx * cx + cz * cz <= radius * radius ? blocks.leaves : nullptr;
    }

    // 在四个不同高度抽枝，叶团围绕各自的枝梢，让宽冠橡树有清楚的分叉。
    bool foliage = radiusSq + (belowTip - 1) * (belowTip - 1) <= (giant ? 9 : 5);
    for (int branch = 0; branch < 4; ++branch) {
        int const along = dx * dirX + dz * dirZ, across = dz * dirX - dx * dirZ;
        int const length = willow ? (branch == 0 ? 4 : 2) : (giant ? 3 : 2);
        int const tipY = height - (giant ? 3 + 2 * branch : 2 + branch);
        int const branchY = tipY - (length - along + 1) / 2;
        if (across == 0 && along >= 1 && along <= length && (dy == branchY || dy == branchY - 1))
            return blocks.log;
        int const tipDistance = (along - length) * (along - length) + across * across;
        if (tipDistance + 2 * (dy - tipY) * (dy - tipY) <= (giant ? 8 : 5)) foliage = true;
        int const nextX = -dirZ;
        dirZ = dirX;
        dirX = nextX;
    }
    return foliage ? blocks.leaves : nullptr;
}

float seaWind(ColumnInfo const& c) {
    if (c.kind == Kind::SeaCliffs || c.kind == Kind::RockyShore) return 1;
    float const shore = std::max({c.climate.maritime, c.probe.shorePlatform, c.probe.duneCoast, c.probe.cove});
    return noise::clamp01(shore) * (1 - noise::smoothstep(69, 100, static_cast<float>(c.y)));
}

} // namespace

bool ChunkDecorator::allowsTreeAt(::BlockPos const& foot) {
    int const x = foot.x - mMinX, z = foot.z - mMinZ;
    auto& c = mCols[idx(x, z)];
    if (!c.valid || c.liquid || std::abs(foot.y - 1 - c.y) > 1) return true;
    if (barrenBiome(c.kind) || c.kind == Kind::SaltFlat || c.kind == Kind::AlpineScree
        || c.kind == Kind::AlpineMeadow || c.kind == Kind::StoneForest) return false;
    // 两个原版树木入口会先后询问同一棵树。固定脚下坐标抽样，不消耗世界生成随机数。
    // 幼龄林和恢复林给低矮补植留光，原始林留少量空间给粗干老树。
    float keep = canopyRetention(x, z);
    if (woodland(c) && mConfig.decoration.groveTreeChance > 0)
        keep *= 1 - 0.40f * c.patch.young - 0.60f * c.patch.regrowth - 0.17f * c.patch.ancient;
    if (keep < 1 && noise::hashToUnit(hashAt(x, c.y, z, 0xD3A4u)) >= keep) return false;
    return !mPal.barrenTreeBase.contains(blockAt(x, c.y, z));
}

void ChunkDecorator::removeHighTrees(int x, int z) {
    auto const& c = col(x, z);
    if (!c.valid || c.canopy <= c.y || isHighlandBiome(c.biome)) return;
    if (c.y < rockLineAt(x, z) || c.kind == Kind::Tepui) return;
    auto const* air = findAir();
    if (!air) return;
    // 树冠可能落在邻列。自然土面上连续生长的树干也要清理。
    if (mPal.soil.contains(blockAt(x, c.y, z)) && !nearBlockedColumn(x, z)) {
        for (int y = c.y + 1; y <= c.canopy && blockAt(x, y, z).getTypeName().find("log") != std::string_view::npos; ++y) {
            set(x, y, z, *air);
        }
    }
    bool canopy = false;
    for (int y = c.canopy; y > c.y; --y) {
        auto const& name = blockAt(x, y, z).getTypeName();
        if (name.find("leaves") != std::string_view::npos) canopy = true;
        if (canopy && isTreePart(name)) set(x, y, z, *air);
    }
}

// 同时约束原版落树和模组补植，避免林间空地被后一道生成阶段填回去。
float ChunkDecorator::canopyRetention(int x, int z) const {
    auto const& c = col(x, z);
    float cover = 1 - 0.90f * c.probe.pass;
    if (c.kind != Kind::Tepui) {
        float const line = treeLineAt(x, z);
        cover *= 1 - noise::smoothstep(line - 21, line + 2, static_cast<float>(c.y));
    }
    if (woodland(c)) {
        cover *= 1 - c.patch.glade;
        if (!watersideAt(x, z)) {
            cover *= (0.20f + 0.80f * c.patch.woodlandCover) * (1 - 0.55f * c.patch.decline);
            cover *= 1 - 0.53f * std::max(0.0f, -c.probe.rain);
        }
    }
    if (mConfig.decoration.volcanicSurface) {
        auto const& d = c.probe.deposits;
        cover *= 1 - noise::smoothstep(0.13f, 0.52f, std::max(d.ash, d.lavaFlow));
    }
    return noise::clamp01(cover * (1 - 0.48f * seaWind(c)));
}

void ChunkDecorator::placeGroveTree() {
    if (mConfig.decoration.groveTreeChance <= 0) return;
    uint32_t const h = chunkHash(0x310);
    tryGroveTree(h, false);
    for (uint32_t i = 1; i <= 3; ++i) tryGroveTree(noise::rehash(h, 20 + i), true);
}

void ChunkDecorator::tryGroveTree(uint32_t h, bool companion) {
    auto const& center = col(8, 8);
    float const ancient = woodland(center) ? center.patch.ancient : 0;
    bool const giantCandidate = !companion && noise::rehash(h, 8) % 100 < 10 + 58 * ancient;
    int const margin = giantCandidate ? 5 : 3;
    int const span = 16 - 2 * margin;
    int const x = margin + h % span, z = margin + noise::rehash(h, 1) % span;
    if (mVillage && mVillage->excludesTree(x, z)) return;
    auto const& c = col(x, z);
    float const timber = treeLineAt(x, z);
    int const slope = groundSlope(x, z);
    // 石缝里的树冠从岩唇上方展开。高山草甸只在林线附近长出少量矮杉。
    if (c.kind == Kind::StoneForest || c.kind == Kind::AlpineMeadow) {
        if (!c.valid || c.liquid || c.shaded || nearBlockedColumn(x, z)
            || !mPal.plantSoil.contains(blockAt(x, c.y, z))) return;
        bool const alpine = c.kind == Kind::AlpineMeadow;
        if (alpine ? (companion || slope > 1 || c.y > timber + 12 || c.y >= snowLineAt(x, z)
                      || c.probe.pass > 0.6f) : !inRockCleft(x, z)) return;
        if (noise::rehash(h, 2) % 100 >= mConfig.decoration.groveTreeChance * (alpine ? 0.35f : 1.5f)) return;
        auto const blocks = alpine ? mPal.spruce : mPal.oak;
        if (blocks.log && blocks.leaves)
            placeStandingTree(x, z, alpine ? TreeKind::Spruce : TreeKind::Oak, blocks,
                              alpine ? TreeForm::Windswept : TreeForm::Shrub, 4 + (h >> 16) % 2, directions[h % 4]);
        return;
    }
    bool const jungle = containsAny(c.biome, {"jungle"}) || c.kind == Kind::Atoll;
    bool const forest = containsAny(c.biome, {"forest", "birch"});
    bool const birchGrove = containsAny(c.biome, {"birch"});
    bool const savanna = containsAny(c.biome, {"savanna"});
    bool const highland = isRockyBiome(c.biome) || isSteepProvince(c.probe);
    bool const dwarf = c.kind == Kind::Treeline;
    float const taper = c.kind == Kind::Tepui ? 0.0f : noise::smoothstep(timber - 25, timber, static_cast<float>(c.y));
    bool const shoulder = highland && c.y >= timber - 18 && c.y < snowLineAt(x, z)
        && std::ranges::any_of(directions, [&](auto const& d) {
            auto const& edge = col(x + 2 * d[0], z + 2 * d[1]);
            auto const& back = col(x - d[0], z - d[1]);
            return edge.valid && c.y - edge.y >= 3 && back.valid && std::abs(back.y - c.y) <= 1;
        });
    if (barrenBiome(c.kind) || c.kind == Kind::AlpineScree || c.kind == Kind::SaltFlat) return;
    if (!c.valid || c.liquid || (c.shaded && !jungle) || (!shoulder && !dwarf && c.kind != Kind::Tepui && (c.y >= timber || slope > 2))
        || nearBlockedColumn(x, z)) return;
    auto const& surface = blockAt(x, c.y, z);
    if (!mPal.plantSoil.contains(surface) && !(c.kind == Kind::Atoll && mPal.sand.contains(surface)) && !(shoulder && mPal.rock.contains(surface))) return;
    bool const coastal = seaWind(c) > 0.42f && !jungle && !savanna;
    bool const exposed = dwarf || shoulder || taper > 0.38f || coastal;
    bool const coldFoothill = c.climate.cold > 0.6f && !containsAny(c.biome, {"birch", "flower"})
                           && ((c.probe.dominant == Landform::Hills && forest)
                               || (c.probe.deposits.fan > 0.24f && !isDryBiome(c.biome)));
    bool const conifer = (exposed && !coastal) || coldFoothill
                      || (containsAny(c.biome, {"taiga", "grove"}) && !containsAny(c.biome, {"cherry", "mangrove"}));
    bool const woods = conifer || forest || jungle;
    if (!woods && !savanna && !coastal && !containsAny(c.biome, {"river", "plains", "meadow", "swamp"})) return;
    if (!conifer && !allowsGrass(c.biome)) return;
    int const waterDir = bankDirection(x, z);
    bool const bank = waterDir >= 0 || c.kind == Kind::OxbowWetland;
    bool const fertile = c.kind == Kind::VolcanicFoothills && &surface == mPal.grassBlock;
    float const grove = std::max(bank ? 0.72f : 0.0f, noise::smoothstep(-0.20f, 0.32f, noiseAt(x, z, 84.0, 0xD313u)));
    bool const wetValley = bank || watersideAt(x, z) || containsAny(c.biome, {"river"})
                        || (c.probe.dominant == Landform::Basin && c.climate.wet > 0.45f);
    bool const valley = wetValley || c.probe.deposits.fan > 0.26f || c.probe.talus > 0.20f;
    bool const stand = woodland(c) && !exposed && !bank;
    auto const& patch = c.patch;
    float const saplings = stand ? patch.young + patch.regrowth : 0;
    float const old = stand ? patch.ancient : 0;
    bool const windfall = stand && patch.windfall > 0.52f;
    bool const edge = !woods && containsAny(c.biome, {"plains", "meadow"}) && patch.woodlandCover > 0.12f;
    bool const understory = saplings > 0.27f || old > 0.50f || edge;
    if (companion && (savanna || (!valley && !birchGrove && !windfall && !fertile && !understory)
                      || (grove < 0.43f && !understory))) return;
    // 草甸中心稀疏，外围逐渐恢复林冠。火山外坡在积灰带之外恢复林地。
    float const soil = mConfig.decoration.volcanicSurface ? c.probe.deposits.volcanicSoil : 0;
    float const cover = (1 - 0.94f * c.probe.meadow) * (1 + 2.5f * soil) * canopyRetention(x, z);
    float const growth = std::max({grove, 0.80f * saplings, 0.76f * old, edge ? patch.woodlandCover : 0.0f});
    float const chance = mConfig.decoration.groveTreeChance * growth * cover * (1 + 0.75f * c.probe.rain)
                       * (savanna ? 0.65f : (valley || birchGrove || windfall || fertile ? 2.4f :
                          (woods ? 1.0f + 1.75f * saplings + 0.95f * old : edge ? 1.25f : 0.35f)))
                       * (shoulder ? 1.0f : 1.0f - c.probe.bare);
    float const density = c.kind == Kind::DrumlinPasture ? 0.20f : c.kind == Kind::Floodplain && bank ? 1.6f : 1.0f;
    if (noise::rehash(h, 2) % 100 >= chance * density) return;

    TreeKind kind = TreeKind::Oak;
    if (jungle) kind = TreeKind::Jungle;
    else if (conifer) kind = TreeKind::Spruce;
    else if (savanna) kind = TreeKind::Acacia;
    else if (birchGrove || noise::rehash(h, 3) % 100 < 25) kind = TreeKind::Birch;
    if (conifer && !exposed) {
        auto const mix = noise::rehash(h, 13) % 4;
        if (c.kind == Kind::Alpine && mix == 0) kind = TreeKind::Oak;
        if ((c.kind == Kind::Folded || c.kind == Kind::MoraineLakes) && mix == 0) kind = TreeKind::Birch;
    }
    auto blocks = kind == TreeKind::Acacia ? mPal.acacia : (jungle ? mPal.jungle :
        (kind == TreeKind::Spruce ? mPal.spruce : (kind == TreeKind::Birch ? mPal.birch : mPal.oak)));
    if (c.kind == Kind::VolcanicFoothills && noise::rehash(h, 14) % 2 == 0) blocks = mPal.cherry;
    if (c.kind == Kind::SaltMarsh) blocks = mPal.mangrove;
    if (!blocks.log || !blocks.leaves) return;
    int const baseHeight = kind == TreeKind::Spruce ? 9 : (kind == TreeKind::Birch ? 7 : 6);
    int const normalHeight = baseHeight + static_cast<int>(noise::rehash(h, 4) % 4);
    int const height = std::max(4, normalHeight - static_cast<int>(5 * taper) - (coastal ? 1 : 0));
    auto const [u, v] = windCoords(x, z);
    double const windX = windCoords(x + 1, z).first - u, windZ = windCoords(x, z + 1).first - u;
    size_t const lee = std::abs(windX) > std::abs(windZ) ? (windX > 0 ? 1 : 0) : (windZ > 0 ? 3 : 2);
    auto const& dir = directions[exposed ? lee : noise::rehash(h, 5) % 4];
    auto const variant = noise::rehash(h, 10) % 100;
    if (c.kind == Kind::DolineMeadow && !c.shaded && slope <= 1 && variant < 54) {
        if (placeStandingTree(x, z, kind, blocks, TreeForm::Tiered, 12 + noise::rehash(h, 4) % 8, dir)) return;
    }
    if (c.kind == Kind::Tepui || c.kind == Kind::Atoll || c.kind == Kind::DolineMeadow) {
        placeStandingTree(x, z, kind, blocks, c.kind == Kind::Atoll ? TreeForm::Umbrella : TreeForm::Shrub,
                          c.kind == Kind::Atoll ? 6 : 3, dir);
        return;
    }
    if (kind == TreeKind::Acacia) {
        bool const baobab = noise::rehash(h, 11) % 7 == 0;
        placeStandingTree(x, z, kind, blocks, baobab ? TreeForm::Baobab : TreeForm::Umbrella,
                          (baobab ? 14 : 10) + noise::rehash(h, 4) % 5, dir);
        return;
    }
    bool const sheltered = slope <= 2 && c.y < timber - 15 && c.probe.bare < 0.25f && c.probe.talus < 0.20f;
    if (exposed && !jungle) {
        placeStandingTree(x, z, kind, blocks, TreeForm::Windswept, height, dir);
        return;
    }
    if (kind == TreeKind::Oak && sheltered && mPal.water && waterDir >= 0
        && placeStandingTree(x, z, kind, blocks, TreeForm::Willow, height + 4, directions[waterDir])) return;
    // 衰退林保留少量带断枝的枯立木，恢复林以树桩和新生小树为主。
    if (stand && noise::rehash(h, 31) % 100 < 48 * patch.decline + 15 * patch.regrowth) {
        int const trunk = patch.decline > patch.regrowth ? 4 + noise::rehash(h, 32) % 6 : 1;
        if (c.y + trunk >= mRegion.getMaxHeight()) return;
        for (int dy = 1; dy <= trunk; ++dy)
            if (!acceptsRoot(x, c.y + dy, z)) return;
        for (int dy = 1; dy <= trunk; ++dy) set(x, c.y + dy, z, *blocks.log);
        if (trunk > 3 && blockAt(x + dir[0], c.y + trunk - 2, z + dir[1]).isAir())
            set(x + dir[0], c.y + trunk - 2, z + dir[1], *blocks.log);
        return;
    }
    if ((edge || (stand && (patch.glade > 0.32f || patch.woodlandCover < 0.62f))) && variant < 68) {
        placeStandingTree(x, z, kind, blocks, TreeForm::Shrub, 3, dir);
        return;
    }
    if (variant < 89 * saplings) {
        bool const shrub = noise::rehash(h, 33) % 4 == 0;
        placeStandingTree(x, z, kind, blocks, shrub ? TreeForm::Shrub : TreeForm::Upright,
                          shrub ? 3 : 5 + noise::rehash(h, 34) % 3, dir);
        return;
    }
    if (giantCandidate && !windfall && saplings < 0.25f && !c.shaded && sheltered && growth > 0.45f && kind != TreeKind::Birch
        && (wetValley || old > 0.6f || (woods && (c.climate.wet > 0.45f || kind == TreeKind::Spruce)))) {
        int const giantHeight = conifer ? 18 + noise::rehash(h, 9) % 15 : (jungle ? 24 : 19) + noise::rehash(h, 9) % 9;
        if (placeStandingTree(x, z, kind, blocks, TreeForm::Giant, giantHeight, dir)) return;
    }
    if (jungle && !windfall) {
        if (!c.shaded && !exposed && variant >= 20) {
            bool const tiered = variant >= (wetValley ? 50u : 65u);
            int const jungleHeight = (tiered ? 14 : 9) + noise::rehash(h, 4) % 5;
            if (placeStandingTree(x, z, kind, blocks, tiered ? TreeForm::Tiered : TreeForm::Umbrella,
                                  jungleHeight, dir)) return;
        }
        placeStandingTree(x, z, kind, blocks, TreeForm::Shrub, 3, dir);
        return;
    }
    if (noise::rehash(h, 6) % 100 < (windfall ? 74.0f : 9 + 18 * old)) {
        int const length = 3 + noise::rehash(h, 7) % 2;
        auto const log = ::Block::tryGetFromRegistry(::HashedString{blocks.log->getTypeName()},
            ::Block::BlockStatesType{{"pillar_axis", std::string(dir[0] ? "x" : "z")}});
        if (!log) return;
        for (int i = 0; i < length; ++i) {
            int const px = x + dir[0] * i, pz = z + dir[1] * i;
            auto const& soil = col(px, pz);
            if ((mVillage && mVillage->excludesTree(px, pz)) || !soil.valid || soil.y != c.y || !acceptsRoot(px, c.y + 1, pz)
                || !mPal.plantSoil.contains(blockAt(px, c.y, pz))) return;
        }
        for (int i = 0; i < length; ++i) {
            int const px = x + dir[0] * i, pz = z + dir[1] * i;
            set(px, c.y + 1, pz, *log);
            if (mConfig.decoration.lowlandGrassChance <= 0 || c.y + 2 >= mRegion.getMaxHeight()) continue;
            uint32_t const detail = noise::rehash(h, 30 + i);
            placePlant(px, c.y + 2, pz, detail % 3 == 0 ? pickFrom(mPal.mushrooms, detail) : mPal.mossCarpet);
            for (int side : {-1, 1}) {
                int const sx = px - side * dir[1], sz = pz + side * dir[0];
                auto const& beside = col(sx, sz);
                if (!beside.valid || beside.y != c.y || !mPal.plantSoil.contains(blockAt(sx, c.y, sz))) continue;
                placePlant(sx, c.y + 1, sz, side < 0 ? pickFrom(mPal.mushrooms, detail >> 8) : mPal.fern);
            }
        }
        return;
    }

    if (kind == TreeKind::Birch) {
        placeStandingTree(x, z, kind, blocks, TreeForm::Upright, 10 + noise::rehash(h, 4) % 7 + int(4 * old), dir);
        return;
    }
    if (kind == TreeKind::Oak && wetValley && sheltered
        && placeStandingTree(x, z, kind, blocks, TreeForm::Spreading, height + 2, dir)) return;
    if (forest && kind != TreeKind::Spruce) {
        if (variant < 40 && placeStandingTree(x, z, kind, blocks, TreeForm::Forked, height + 2, dir)) return;
        if (kind == TreeKind::Oak && variant >= 75 && !wetValley
            && placeStandingTree(x, z, kind, blocks, TreeForm::Spreading, height + 1, dir)) return;
    }
    placeStandingTree(x, z, kind, blocks, TreeForm::Upright, height + int(5 * old), dir);
}

bool ChunkDecorator::acceptsRoot(int x, int y, int z) const {
    if (y >= mRegion.getMaxHeight()) return false;
    auto const& b = blockAt(x, y, z);
    return b.isAir() || &b == mPal.shortGrass || &b == mPal.fern || &b == mPal.mossCarpet
        || isLakeVegetation(b.getTypeName());
}

// 每段必须落在自己的地表上，并在上一段的高度与它相接。碰到深沟就收根。
void ChunkDecorator::planSideRoots(std::vector<TreeVoxel>& tree, int x, int z, ::Block const* log, bool thick, uint32_t h) const {
    for (int i = 0; i < 4; ++i) {
        if (!thick && ((i + h) % 4 >= 2)) continue;
        int const dx = directions[i][0], dz = directions[i][1];
        int px = x + (thick && dx > 0), pz = z + (thick && dz > 0);
        int joinY = col(x, z).y + (thick ? 2 : 1);
        int const length = thick ? 2 + noise::rehash(h, i) % 2 : 1;
        for (int j = 0; j < length; ++j) {
            px += dx;
            pz += dz;
            if (px < 0 || px >= 16 || pz < 0 || pz >= 16) break;
            auto const& c = col(px, pz);
            if (!c.valid || c.liquid || c.y >= joinY || joinY - c.y > 4) break;
            auto const& soil = blockAt(px, c.y, pz);
            if (!mPal.plantSoil.contains(soil) && !mPal.rock.contains(soil)) break;
            bool clear = true;
            for (int y = c.y + 1; y <= joinY; ++y) clear &= acceptsRoot(px, y, pz);
            if (!clear) break;
            for (int y = c.y + 1; y <= joinY; ++y) tree.push_back({px, y, pz, log});
            joinY = c.y + 1;
        }
    }
}

void ChunkDecorator::decorateForestFloor(int x, int z, bool redwood) {
    int const radius = redwood ? 4 : 3;
    for (int dx = -radius; dx <= radius; ++dx) {
        for (int dz = -radius; dz <= radius; ++dz) {
            int const px = x + dx, pz = z + dz;
            if (px < 0 || px >= 16 || pz < 0 || pz >= 16) continue;
            auto const& c = col(px, pz);
            if (!c.valid || c.liquid || !mPal.plantSoil.contains(blockAt(px, c.y, pz))) continue;
            auto const h = hashAt(px, c.y, pz, 0xD322u);
            if (dx * dx + dz * dz > radius * radius - static_cast<int>(h % 6)) continue;
            if (redwood && mPal.podzol && h % 5 != 0 && acceptsRoot(px, c.y + 1, pz))
                set(px, c.y, pz, *mPal.podzol);
            else if (!redwood && c.patch.ancient > 0.45f && mPal.coarseDirt && h % 3 == 0
                     && blockAt(px, c.y + 1, pz).isAir()) set(px, c.y, pz, *mPal.coarseDirt);
            if (static_cast<int>((h >> 8) % 100) >= mConfig.decoration.lowlandGrassChance * 3) continue;
            auto* plant = redwood ? (h % 3 ? mPal.fern : mPal.mossCarpet)
                : pickFrom(c.shaded ? mPal.litter : mPal.wildflowers, h >> 16);
            placePlant(px, c.y + 1, pz, plant);
        }
    }
}

bool ChunkDecorator::placeStandingTree(int x, int z, TreeKind kind, TreeBlocks blocks, TreeForm form, int height,
                                   int const (&dir)[2]) {
    auto const& c = col(x, z);
    if (c.y + height >= mRegion.getMaxHeight()) return false;
    bool const giant = form == TreeForm::Giant;
    bool const willow = form == TreeForm::Willow;
    bool const mature = giant || form == TreeForm::Spreading || willow;
    bool const exposed = form == TreeForm::Windswept;
    bool const thick = giant || form == TreeForm::Baobab;
    uint32_t const shape = hashAt(x, c.y, z, 0xD323u);
    std::vector<TreeVoxel> tree;
    for (int dy = 1; dy <= height; ++dy) {
        int radius = height - dy > 6 ? 0 : 3;
        if (mature || form == TreeForm::Forked || form == TreeForm::Tiered) radius = giant ? 5 : 4;
        if (giant && dy < height / 3 - 1) radius = 1;
        if (willow) radius = 6;
        if (kind == TreeKind::Acacia) radius = dy < height - 6 ? 2 : 6;
        for (int dx = -radius; dx <= radius; ++dx) {
            for (int dz = -radius; dz <= radius; ++dz) {
                ::Block const* material;
                if (kind == TreeKind::Acacia)
                    material = savannaTreeBlock(form, blocks, dx, dz, dy, height, dir[0], dir[1]);
                else if (kind == TreeKind::Jungle)
                    material = jungleTreeBlock(form, blocks, dx, dz, dy, height, dir[0], dir[1]);
                else if (mature)
                    material = matureTreeBlock(kind, blocks, form, dx, dz, dy, height, dir[0], dir[1], shape);
                else
                    material = treeBlock(kind, form, blocks, dx, dz, height - dy, dir[0], dir[1]);
                int const lean = exposed ? (dy > height / 3) + (dy > 2 * height / 3) : 0;
                if (exposed && (dy == height / 3 || dy == 2 * height / 3)
                    && dx == dir[0] && dz == dir[1]) material = blocks.log;
                if (exposed && material == blocks.leaves && dx * dir[0] + dz * dir[1] < 0) continue;
                if (!material) continue;
                int const px = x + dx + lean * dir[0], pz = z + dz + lean * dir[1];
                if (px < 0 || px >= 16 || pz < 0 || pz >= 16) return false;
                auto const& base = col(px, pz);
                if (dy == 1 && material == blocks.log) {
                    if (!base.valid || base.liquid || base.y < c.y - 4 || base.y > c.y + 2) return false;
                    auto const& soil = blockAt(px, base.y, pz);
                    if (!mPal.plantSoil.contains(soil) && !(exposed && mPal.rock.contains(soil))
                        && !(c.kind == Kind::Atoll && mPal.sand.contains(soil))) return false;
                    for (int y = base.y + 1; y <= c.y; ++y) {
                        if (!acceptsRoot(px, y, pz)) return false;
                        tree.push_back({px, y, pz, material});
                    }
                }
                if (material == blocks.log && thick && dy <= 2 && base.y >= c.y + dy
                    && mPal.plantSoil.contains(blockAt(px, c.y + dy, pz))) continue;
                auto const& current = blockAt(px, c.y + dy, pz);
                if ((mature || form == TreeForm::Forked || kind == TreeKind::Jungle) && material == blocks.leaves
                    && current.getTypeName().find("leaves") != std::string::npos) continue;
                if (!current.isAir() && !(material == blocks.log && c.y + dy == base.y + 1
                                          && acceptsRoot(px, c.y + dy, pz))) return false;
                tree.push_back({px, c.y + dy, pz, material});
            }
        }
    }
    planSideRoots(tree, x, z, blocks.log, thick, shape);
    for (auto const& v : tree) {
        set(v.x, v.y, v.z, *v.block);
        if (v.block == blocks.leaves) mCols[idx(v.x, v.z)].shaded = true;
    }
    if (willow) {
        for (auto const& v : tree) {
            int const dx = v.x - x, dz = v.z - z;
            if (v.block != blocks.leaves || dx * dx + dz * dz < 9) continue;
            auto const strand = hashAt(v.x, c.y, v.z, 0xD324u);
            if (strand % 3 == 0) continue;
            int const length = 2 + strand % 4;
            for (int y = v.y - 1; y >= v.y - length && y > col(v.x, v.z).y + 1; --y) {
                if (!blockAt(v.x, y, v.z).isAir()) break;
                set(v.x, y, v.z, *blocks.leaves);
            }
        }
    }
    if (giant || kind == TreeKind::Birch || (mature && c.patch.ancient > 0.45f))
        decorateForestFloor(x, z, giant && kind == TreeKind::Spruce);
    return true;
}

} // namespace terra_reshape::worldgen::decoration
