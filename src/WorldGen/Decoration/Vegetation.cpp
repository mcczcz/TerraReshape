#include "WorldGen/Decoration/ChunkDecorator.h"

#include <algorithm>
#include <cmath>

namespace terra_reshape::worldgen::decoration {

namespace {

uint32_t placementRoll(int x, int z, uint64_t worldSeed, uint64_t biomeHash, uint32_t salt) {
    uint64_t value = static_cast<uint32_t>(x);
    value = (value << 32) | static_cast<uint32_t>(z);
    value ^= noise::splitMix64(worldSeed) + biomeHash + salt + 0x9E3779B97F4A7C15ull;
    value ^= value >> 30;
    value *= 0xBF58476D1CE4E5B9ull;
    value ^= value >> 27;
    value *= 0x94D049BB133111EBull;
    value ^= value >> 31;
    return static_cast<uint32_t>(value % 100);
}

} // namespace

void ChunkDecorator::placePlant(int x, int y, int z, ::Block const* plant) {
    if (y < mMinY || y >= mRegion.getMaxHeight()) return;
    if (plant && blockAt(x, y, z).isAir() && plant->canSurvive(mRegion, pos(x, y, z)))
        set(x, y, z, *plant);
}

void ChunkDecorator::placeCliffVines(int x, int z) {
    auto const& c = col(x, z);
    bool const humid = c.kind == Kind::DolineMeadow || c.kind == Kind::Tepui || c.kind == Kind::VolcanicIsle;
    int const drop = humid ? 3 : 4;
    if (barrenBiome(c.kind) || !c.valid || c.liquid || c.y >= snowLineAt(x, z) || c.probe.volcanic > 0.35f
        || nearBlockedColumn(x, z) || (!humid && !c.shaded && c.climate.wet < 0.4f)
        || groundSlope(x, z) < drop || noiseAt(x, z, 13.0, 0xD320u) < (humid ? -0.18f : 0.05f)) return;
    uint32_t const h = hashAt(x, c.y, z, 0xD321u);
    if (static_cast<int>(h % 100) >= mConfig.decoration.lowlandGrassChance * (humid ? 5 : 2)) return;
    for (int i = 0; i < 4; ++i) {
        int const nx = x + directions[i][0], nz = z + directions[i][1];
        if (nx < 0 || nx >= 16 || nz < 0 || nz >= 16 || c.y - col(nx, nz).y < drop) continue;
        auto const* vine = mPal.wallVines[i];
        int const length = humid ? 4 + noise::rehash(h, i) % 10 : 2 + noise::rehash(h, i) % 6;
        for (int y = c.y - 1; y >= c.y - length && y > col(nx, nz).y; --y) {
            auto const& support = blockAt(x, y, z);
            if (!vine || (!mPal.rock.contains(support) && !(humid && mPal.soil.contains(support))) || !blockAt(nx, y, nz).isAir()
                || !vine->canSurvive(mRegion, pos(nx, y, nz))) break;
            set(nx, y, nz, *vine);
        }
    }
}

void ChunkDecorator::placeDrownedSnag(int x, int z) {
    if (mVillage && mVillage->excludesTree(x, z)) return;
    auto const& c = col(x, z);
    auto const h = hashAt(x, c.waterY, z, 0xD39Bu);
    if (!mPal.oak.log || !mPal.water || nearBlockedColumn(x, z) || c.shaded
        || h % 2100 >= std::clamp(mConfig.decoration.groveTreeChance, 0, 100) * c.probe.drownedForest) return;
    int bed = c.waterY;
    while (bed > mMinY && bed > c.waterY - 7 && &blockAt(x, bed, z) == mPal.water) --bed;
    if (bed == c.waterY || !mPal.ground.contains(blockAt(x, bed, z))) return;
    int const tip = c.waterY + 2 + static_cast<int>(noise::rehash(h, 1) % 5);
    if (tip >= mRegion.getMaxHeight()) return;
    for (int y = c.waterY + 1; y <= tip; ++y) if (!blockAt(x, y, z).isAir()) return;
    for (int y = bed + 1; y <= tip; ++y) set(x, y, z, *mPal.oak.log);
}

void ChunkDecorator::placeMarinePlants(int x, int z, ColumnInfo const& c) {
    auto const roll = hashAt(x, c.waterY, z, 0xD3C6u);
    auto const& m = c.probe.marine;
    bool const trench = m.trench > 0.18f || c.kind == Kind::AbyssalTrench;
    float const patch = noiseAt(x, z, 19, 0xD3C7u) + 0.45f * c.dither;
    float const cover = noise::smoothstep(-0.14f, 0.25f, patch);
    // 先稀疏选点，仅海沟的发光地衣需要向深水搜索。
    if (!mPal.water || roll % 100 >= (trench ? 3 + 15 * cover : 4 + 38 * cover)) return;
    int const bottom = std::max(mMinY, c.waterY - (trench ? 116 : 28));
    int y = c.waterY;
    while (y > bottom && &blockAt(x, y, z) == mPal.water) --y;
    int const depth = c.waterY - y;
    if (depth < 2) return;
    auto const* bed = &blockAt(x, y, z);
    bool const coral = std::ranges::find(mPal.corals, bed) != mPal.corals.end();
    if ((!coral && !mPal.ground.contains(*bed)) || bed == mPal.magma) return;
    auto const species = noise::rehash(roll, 2);
    auto const* plant = mPal.seagrass;
    int height = 1;
    switch (seabedAt(c, depth)) {
    case Seabed::Trench:
        if (bed != mPal.deepslate) return;
        plant = mPal.lichen;
        break;
    case Seabed::Reef:
        if (coral) plant = mPal.pickle;
        else if (species % 3 != 0) return;
        break;
    case Seabed::Kelp:
        if (species % 5 != 0) {
            plant = mPal.kelp;
            height = std::min(depth - 1, 3 + int(9 * cover) + int(noise::rehash(roll, 3) % 8));
        }
        break;
    case Seabed::Sand:
        if (depth > 20 || (depth > 14 && species % 3 != 0)) return;
        break;
    case Seabed::Rock: case Seabed::Mudflat:
        if (depth > 11 || species % 4 != 0) return;
        break;
    default: return;
    }
    if (!plant) return;
    // 逐节检查承托和原版生存条件，主层放植物，附加层保水。
    for (int dy = 1; dy <= height; ++dy) {
        auto const at = pos(x, y + dy, z);
        if (&mRegion.getBlock(at) != mPal.water || !plant->canSurvive(mRegion, at)) break;
        if (!mRegion.setBlockAndRetainCompatibleBlockActor(at, *plant, 3)) break;
        if (!mRegion.setExtraBlockSimple(at, *mPal.water) && &mRegion.getLiquidBlock(at) != mPal.water) {
            set(x, y + dy, z, *mPal.water);
            break;
        }
    }
}

void ChunkDecorator::placeWaterPlants(int x, int z, ColumnInfo const& c) {
    if (!c.water || nearBlockedColumn(x, z)) return;
    auto const roll = hashAt(x, c.waterY, z, 0xD39Au);
    Block const* plant{};
    switch (c.kind) {
    case Kind::AbyssalTrench: {
        if (!mPal.lichen || roll % (noiseAt(x, z, 18, 0xD3B3u) > 0.14f ? 4 : 23) != 0) return;
        int y = c.waterY;
        while (y > mMinY && &blockAt(x, y, z) == mPal.water) --y;
        if (&blockAt(x, y, z) == mPal.deepslate && y < c.waterY) {
            set(x, y + 1, z, *mPal.lichen);
            mRegion.setExtraBlockSimple(pos(x, y + 1, z), *mPal.water);
        }
        return;
    }
    case Kind::Basin:
        if (roll % 17 == 0) placePlant(x, c.waterY + 1, z, mPal.lily);
        return;
    case Kind::OxbowWetland: case Kind::DolineMeadow: case Kind::Tepui:
        if (roll % 6 == 0 && noiseAt(x, z, 16, 0xD3B4u) > -0.1f)
            placePlant(x, c.waterY + 1, z, mPal.lily);
        return;
    case Kind::Atoll: case Kind::RockyShore: case Kind::SaltMarsh: case Kind::CirqueTarn:
    case Kind::MoraineLakes: case Kind::RiftLake: case Kind::Fjord: case Kind::VolcanicIsle: break;
    default: return;
    }
    if (roll % 9 != 0) return;
    int y = c.waterY;
    while (y > mMinY && y > c.waterY - 12 && &blockAt(x, y, z) == mPal.water) --y;
    auto const* bed = &blockAt(x, y, z);
    bool const reef = std::ranges::find(mPal.corals, bed) != mPal.corals.end();
    if (y == c.waterY || (!reef && !mPal.ground.contains(*bed)) || bed == mPal.magma) return;
    // 落点和物种分开抽取，避免能通过九分之一筛选的环礁落点全变成海泡菜。
    auto const species = noise::rehash(roll, 1);
    bool const kelpCoast = c.kind == Kind::RockyShore || c.kind == Kind::Fjord;
    if (c.kind == Kind::Atoll && (reef || species % 4 == 0)) plant = mPal.pickle;
    else if (kelpCoast && c.waterY - y >= 3 && species % 2 == 0) plant = mPal.kelp;
    else plant = mPal.seagrass;
    if (plant && plant->canSurvive(mRegion, pos(x, y + 1, z))) {
        set(x, y + 1, z, *plant);
        mRegion.setExtraBlockSimple(pos(x, y + 1, z), *mPal.water);
    }
}

void ChunkDecorator::placeVegetation(int x, int z) {
    auto const& c = col(x, z);
    if (c.liquid) {
        placeWaterPlants(x, z, c);
        return;
    }
    if (!c.valid || c.planted || nearBlockedColumn(x, z)) return;
    if (c.y >= snowLineAt(x, z) && c.kind != Kind::Tepui) return;
    int plants = 0;
    for (int i = x - 1; i <= x + 1; ++i)
        for (int j = z - 1; j <= z + 1; ++j) plants += col(i, j).planted;
    if (plants && hashAt(x, c.y, z, 0xD39Fu) % 8 < static_cast<unsigned>(plants)) return;
    bool const forest = woodland(c);
    // 阴湿的林下岩面长地衣，留出道路与结构周边。
    if (forest && c.shaded && c.climate.wet > 0.38f && exposureAt(x, z) < 0
        && mPal.lichen && mPal.rock.contains(blockAt(x, c.y, z))
        && int(hashAt(x, c.y, z, 0xD365u) % 100) < mConfig.decoration.lowlandGrassChance) {
        placePlant(x, c.y + 1, z, mPal.lichen);
        return;
    }
    if (c.kind != Kind::Original) {
        auto const* soil = &blockAt(x, c.y, z);
        auto const h = hashAt(x, c.y, z, 0xD398u);
        auto const roll = h % 1000;
        auto const variant = noise::rehash(h, 1);
        if (c.kind == Kind::LavaField && mConfig.decoration.volcanicSurface && soil == mPal.coarseDirt && roll < 90)
            placePlant(x, c.y + 1, z, roll < 30 ? mPal.deadBush : mPal.dryGrass);
        if (barrenBiome(c.kind)) return;
        Block const* plant{};
        switch (c.kind) {
        case Kind::Butte: case Kind::BadlandsGully:
            if (c.kind == Kind::BadlandsGully && soil == mPal.coarseDirt) {
                if (roll < 110) plant = roll < 32 ? mPal.deadBush : mPal.dryGrass;
                break;
            }
            if (roll < 16 && mPal.cactus && c.y + 3 < mRegion.getMaxHeight()) {
                int const height = 1 + roll % 3;
                for (int i = 1; i <= height; ++i) placePlant(x, c.y + i, z, mPal.cactus);
                if (roll % 3 == 0) placePlant(x, c.y + height + 1, z, mPal.cactusFlower);
                return;
            }
            if (roll < 55) plant = mPal.deadBush;
            break;
        case Kind::Karst:
            if (roll < 150 && noiseAt(x, z, 42, 0xD39Eu) > 0.18f && c.y + 7 < mRegion.getMaxHeight()) {
                for (int i = 1; i <= 3 + static_cast<int>(roll % 5); ++i) placePlant(x, c.y + i, z, mPal.bamboo);
                return;
            }
            break;
        case Kind::AlpineMeadow: case Kind::FoldedVale: case Kind::VolcanicFoothills: {
            if (soil != mPal.grassBlock || c.shaded) break;
            bool const alpine = c.kind == Kind::AlpineMeadow;
            float const flowers = c.kind == Kind::FoldedVale ? 0.55f : 1.0f;
            if (roll < mConfig.decoration.lowlandGrassChance * flowers * (2 + 32 * c.patch.bloom)) {
                auto const& palette = alpine ? mPal.alpineFlowers : mPal.meadowFlowers;
                float const hue = noise::smoothstep(-0.38f, 0.38f, noiseAt(x, z, 32, 0xD3B6u));
                if (!palette.empty()) plant = variant % 6 == 0 ? pickFrom(palette, variant >> 8)
                    : palette[std::min(palette.size() - 1, static_cast<size_t>(hue * palette.size()))];
            } else if (alpine && roll > 970 && c.y < treeLineAt(x, z) + 7) plant = mPal.bush;
            break;
        }
        case Kind::DrumlinPasture:
            if (roll < 180) plant = curvature(x, z) < -0.2f && roll < 45 ? mPal.bush : mPal.shortGrass;
            break;
        case Kind::InselbergSavanna:
            if (soil == mPal.grassBlock && roll < 80 + 170 * c.climate.hotDry)
                plant = watersideAt(x, z) ? mPal.shortGrass : variant % 3 == 0 ? mPal.tallDryGrass : mPal.dryGrass;
            break;
        case Kind::Plateau: case Kind::Rift: case Kind::Cuesta:
            if (roll < 65) plant = roll < 32 ? mPal.tallDryGrass : mPal.dryGrass;
            break;
        case Kind::SaltFlat:
            if (soil == mPal.coarseDirt && roll < 16) placePlant(x, c.y + 1, z, roll < 10 ? mPal.deadBush : mPal.dryGrass);
            return;
        case Kind::AlpineScree:
            if (soil == mPal.moss && roll < 240) plant = roll < 70 ? mPal.fern : mPal.mossCarpet;
            else if (roll < 16) plant = mPal.dryGrass;
            break;
        case Kind::Volcano: if (roll < 16) plant = mPal.dryGrass; break;
        case Kind::DuneCoast:
            if (c.y >= 66) plant = roll < 26 ? mPal.tallDryGrass : roll < 80 ? mPal.dryGrass : roll < 84 ? mPal.deadBush : nullptr;
            break;
        case Kind::StoneForest:
            if (mPal.plantSoil.contains(*soil) && inRockCleft(x, z) && roll < 320)
                placePlant(x, c.y + 1, z, roll < 80 ? mPal.azalea : mPal.bush);
            else if (roll < 28) placePlant(x, c.y + 1, z, mPal.dryGrass);
            return;
        case Kind::BrokenHills:
            if (roll < 60 + 180 * c.probe.scrub || (curvature(x, z) < -0.25f && roll < 190))
                plant = variant % 3 == 0 ? mPal.berries : variant % 2 == 0 ? mPal.azalea : mPal.bush;
            break;
        case Kind::Tepui: case Kind::DolineMeadow:
            if (watersideAt(x, z) && roll < 140) plant = mPal.dripleaf;
            else if (roll < 65) plant = roll < 22 ? mPal.floweringAzalea : mPal.azalea;
            else if (roll < (c.kind == Kind::DolineMeadow ? 390u : 260u))
                plant = variant % 4 == 0 ? mPal.fern : mPal.mossCarpet;
            break;
        case Kind::VolcanicIsle:
            if (soil == mPal.grassBlock && roll < 180)
                plant = c.shaded ? mPal.fern : roll < 50 ? mPal.bush : mPal.shortGrass;
            break;
        case Kind::SeaCliffs:
            if (roll < 52 + 110 * c.patch.bloom) plant = roll < 36 ? mPal.bush : pickFrom(mPal.petals, variant);
            break;
        case Kind::Treeline: case Kind::MoraineLakes: case Kind::Fjord: case Kind::CirqueTarn:
            if (c.shaded || watersideAt(x, z)) {
                if (roll < 170) plant = roll < 100 ? mPal.mossCarpet : mPal.fern;
            } else if (roll < 46 && c.kind != Kind::CirqueTarn) plant = mPal.berries;
            break;
        case Kind::Folded:
            if (roll < 72) plant = roll < 35 ? mPal.berries : mPal.mossCarpet;
            break;
        default: break;
        }
        if (plant) { placePlant(x, c.y + 1, z, plant); return; }
    }
    if (!allowsGrass(c.biome) || groundSlope(x, z) > 2) return;
    if (c.y + 1 >= mRegion.getMaxHeight()) return;
    auto const above = pos(x, c.y + 1, z);
    if (!mRegion.getBlock(above).isAir() || !mPal.plantSoil.contains(blockAt(x, c.y, z))) return;

    // 连续的疏密斑块跨过区块边界，裸地与灌丛权重再调节当地覆盖率。
    float const patch = noise::smoothstep(-0.28f, 0.32f, noiseAt(x, z, 25.0, 0xD310u));
    float const margin = forest ? 1 - c.patch.woodlandCover : c.patch.woodlandCover;
    float const edge = forest || containsAny(c.biome, {"plains", "meadow"}) ? noise::smoothstep(0, 0.5f, margin) : 0;
    float const clearing = forest && !c.shaded ? c.patch.glade : 0;
    float const renewal = forest ? c.patch.regrowth + 0.45f * c.patch.young : 0;
    bool const meadow = !c.shaded && (containsAny(c.biome, {"plains", "meadow"}) || (forest && c.patch.glade > 0.35f));
    bool const riparian = c.kind == Kind::Floodplain || c.kind == Kind::OxbowWetland
                       || c.kind == Kind::SaltMarsh || c.kind == Kind::RiftLake;
    bool const moist = riparian || (c.climate.wet > 0.42f && (c.shaded || c.kind == Kind::FoldedVale));
    float const bloom = meadow ? c.patch.bloom : 0.0f;
    float const recovery = mConfig.decoration.volcanicSurface
        ? std::max(c.kind == Kind::VolcanicFoothills ? 1.0f : 0.0f, c.probe.deposits.volcanicSoil) : 0.0f;
    float const density = (1 - c.probe.bare) * (1 + c.probe.scrub) * noise::lerp(0.08f, 1.9f, patch)
                        * (1 + 1.6f * bloom + 0.8f * recovery + (moist ? 0.6f : 0.0f)
                           + 0.85f * edge + renewal + clearing);
    float const cover = riparian && watersideAt(x, z) ? std::max(density, 3.5f) : density;
    if (placementRoll(mMinX + x, mMinZ + z, mSeed, c.biomeHash, 0x72u)
        >= mConfig.decoration.lowlandGrassChance * cover) return;

    auto const h = hashAt(x, c.y, z, 0xD311u);
    auto const roll = h % 100;
    constexpr int sides[][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}};
    bool const waterside = std::ranges::any_of(sides, [&](auto const& side) {
        int const nx = x + side[0], nz = z + side[1];
        if (!col(nx, nz).liquid) return false;
        auto const& name = blockAt(nx, c.y, nz).getTypeName();
        return name == "minecraft:water" || name == "minecraft:flowing_water";
    });
    auto const* plant = mPal.shortGrass;
    bool const swamp = containsAny(c.biome, {"swamp", "mangrove"});
    if ((waterside || (swamp && watersideAt(x, z))) && roll < 20 && mPal.fireflyBush) {
        plant = mPal.fireflyBush;
    } else if (waterside && roll < (riparian ? 88u : 55u)) {
        plant = mPal.reeds;
    } else if (containsAny(c.biome, {"cherry"}) && roll < 65 && !mPal.petals.empty()) {
        plant = pickFrom(mPal.petals, h >> 8);
    } else if (forest && c.shaded && roll < 72 * c.patch.ancient) {
        plant = roll < 14 ? pickFrom(mPal.mushrooms, h >> 8)
              : moist ? mPal.mossCarpet : pickFrom(mPal.litter, h >> 8);
    } else if (!c.shaded && roll < 54 * std::max(edge, renewal) * (1 - clearing)) {
        plant = c.climate.cold > 0.45f ? mPal.berries : mPal.bush;
    } else if (forest && watersideAt(x, z) && roll < 67) {
        plant = roll < 32 ? mPal.fern : mPal.bush;
    } else if (moist && roll < 65) {
        plant = roll < 24 ? mPal.mossCarpet : mPal.fern;
    } else if (forest && !c.shaded && c.patch.glade > 0.12f && c.patch.glade < 0.68f && roll < 35) {
        plant = c.climate.cold > 0.45f ? mPal.berries : mPal.bush;
    } else if (bloom > 0.28f && roll < 80 * bloom && !mPal.meadowFlowers.empty()) {
        float const color = noise::smoothstep(-0.35f, 0.35f, noiseAt(x, z, 40, 0xD312u));
        size_t const count = mPal.meadowFlowers.size();
        plant = mPal.meadowFlowers[std::min(static_cast<size_t>(color * count), count - 1)];
    } else if ((containsAny(c.biome, {"savanna"}) || c.climate.hotDry > 0.54f) && roll < 70 && mPal.dryGrass) {
        plant = mPal.dryGrass;
    } else if (c.shaded && containsAny(c.biome, {"forest", "birch"}) && roll < 60 && !mPal.litter.empty()) {
        plant = pickFrom(mPal.litter, h >> 8);
    } else if (!c.shaded && containsAny(c.biome, {"birch", "forest", "meadow"}) && patch > 0.45f
               && roll < 45 && !mPal.wildflowers.empty()) {
        plant = pickFrom(mPal.wildflowers, h >> 8);
    } else if (!c.shaded && containsAny(c.biome, {"forest", "plains", "savanna"}) && roll >= 88 && mPal.bush) {
        plant = mPal.bush;
    } else if (swamp && roll < 14) {
        plant = mPal.orchid;
    } else if (c.shaded || waterside || swamp || containsAny(c.biome, {"taiga", "jungle"})) {
        if (roll < 70) plant = mPal.fern;
    }
    if (plant && plant->canSurvive(mRegion, above)) set(x, c.y + 1, z, *plant);
}

} // namespace terra_reshape::worldgen::decoration
