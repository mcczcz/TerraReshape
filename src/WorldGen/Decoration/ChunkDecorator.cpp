#include "WorldGen/Decoration/ChunkDecorator.h"
#include "mc/world/level/biome/Biome.h"

#include <algorithm>
#include <cmath>

namespace terra_reshape::worldgen::decoration {

namespace {

bool isLiquid(std::string_view blockName) { return containsAny(blockName, {"water", "lava"}); }

} // namespace

void ChunkDecorator::run(std::optional<BreachSite> const& breach) {
    if (!mPal.stone) {
        return;
    }
    scanColumns();
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) {
            if (col(x, z).probe.drownedForest > 0.45f && col(x, z).water) placeDrownedSnag(x, z);
            removeHighTrees(x, z);
            if (col(x, z).probe.pass > 0.7f) continue;
            placeBoulder(x, z);
            if (col(x, z).probe.fracturedRock > 0.18f || col(x, z).probe.talus > 0.28f
                || col(x, z).kind == Kind::AlpineScree) placeRockfall(x, z);
        }
    }
    placeWaterfall();
    placeDunes();
    placeBankBoulder();
    placeGroveTree();
    bool const grasses = mConfig.decoration.lowlandGrassChance > 0;
    bool const ocean = mConfig.overworld.enabled && mConfig.ocean.enabled;
    if (grasses || ocean) {
        for (int x = 0; x < 16; ++x) {
            for (int z = 0; z < 16; ++z) {
                auto const& c = col(x, z);
                if (ocean && isSeaColumn(c)) {
                    if (!nearBlockedColumn(x, z)) placeMarinePlants(x, z, c);
                } else if (grasses) {
                    placeCliffVines(x, z);
                    placeVegetation(x, z);
                }
            }
        }
    }
    if (breach) decorateBreach(*breach);
}

// 从高度图顶部向下扫描，跳过树冠、树干和小型植物，找到真正的自然地面；
// 碰到建筑等未知实心方块则判为不可装饰，避免改动结构。
void ChunkDecorator::scanGround(int x, int z, ColumnInfo& c) {
    int const top = mRegion.getHeightmapPos(pos(x, mMinY, z)).y - 1;
    c.canopy = top;
    c.y = top;
    for (; c.y >= std::max(mMinY, top - 40); --c.y) {
        auto const& block = blockAt(x, c.y, z);
        auto const& name = block.getTypeName();
        if (name.find("leaves") != std::string_view::npos) c.shaded = true;
        if (isLiquid(name)) {
            c.water = name == "minecraft:water" || name == "minecraft:flowing_water";
            c.waterY = c.y;
            c.liquid = true;
            break;
        }
        if (mPal.ground.contains(block)) {
            c.valid = true;
            if (c.y + 1 < mRegion.getMaxHeight()) {
                auto const& above = blockAt(x, c.y + 1, z);
                c.planted = !above.isAir() && groundPlant(above.getTypeName());
            }
            break;
        }
        if (!block.isAir() && name != "minecraft:snow_layer" && !isTreePart(name) && mRegion.isSolidBlockingBlock(pos(x, c.y, z))) {
            c.blocked = true;
            break;
        }
    }
}

void ChunkDecorator::scanColumns() {
    sampleColumns([&](int x, int z, ColumnInfo& c) { scanGround(x, z, c); });
    for (int x = -1; x <= 16; ++x) {
        for (int z = -1; z <= 16; ++z) {
            if (x >= 0 && x < 16 && z >= 0 && z < 16) continue;
            ColumnInfo& c = mCols[idx(x, z)];
            if (mRegion.getChunkAt(pos(x, mMinY, z))) {
                scanGround(x, z, c);
                if (c.valid || c.liquid) continue;
            }
            c.y = col(std::clamp(x, 0, 15), std::clamp(z, 0, 15)).y;
        }
    }
    sampleForestEdge();
}

// 以世界坐标的八格网点模糊林地边界。仅查询装饰视图已有的区块，不请求生成邻块。
void ChunkDecorator::sampleForestEdge() {
    float woods[5][5]{}, cover[3][3]{};
    for (int i = 0; i < 5; ++i) {
        for (int j = 0; j < 5; ++j) {
            int const x = (i - 1) * 8, z = (j - 1) * 8;
            auto const& local = col(std::clamp(x, 0, 15), std::clamp(z, 0, 15));
            if ((x >= 0 && x < 16 && z >= 0 && z < 16) || !mRegion.getChunkAt(pos(x, mMinY, z))) {
                woods[i][j] = woodland(local);
            } else {
                int const y = std::clamp(int(mRegion.getHeightmapPos(pos(x, mMinY, z)).y) - 1,
                                         mMinY, int(mRegion.getMaxHeight()) - 1);
                auto const& name = mRegion.getBiome(pos(x, y, z)).mHash->getString();
                woods[i][j] = woodland(decorationHabitat(name, customBiome(name)));
            }
        }
    }
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            for (int a = 0; a < 3; ++a)
                for (int b = 0; b < 3; ++b)
                    cover[i][j] += woods[i+a][j+b] * (a == 1 ? 0.5f : 0.25f) * (b == 1 ? 0.5f : 0.25f);
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) {
            int const i = x / 8, j = z / 8;
            float const u = (x % 8) / 8.0f, v = (z % 8) / 8.0f;
            mCols[idx(x,z)].patch.woodlandCover = std::lerp(std::lerp(cover[i][j], cover[i+1][j], u),
                                                            std::lerp(cover[i][j+1], cover[i+1][j+1], u), v);
        }
    }
}

// 树心位于可生根的岸上，树冠可越过岸线；按最近水面选择伸枝方向。
int ChunkDecorator::bankDirection(int x, int z) const {
    int const groundY = col(x, z).y;
    for (int step = 1; step <= 3; ++step) {
        for (int i = 0; i < 4; ++i) {
            int const nx = x + step * directions[i][0], nz = z + step * directions[i][1];
            if (nx < 0 || nx >= 16 || nz < 0 || nz >= 16) continue;
            auto const& n = col(nx, nz);
            if (!n.water && !n.liquid) continue;
            int const level = n.y;
            if (std::abs(level - groundY) <= 3) {
                auto const& name = blockAt(nx, level, nz).getTypeName();
                if (name == "minecraft:water" || name == "minecraft:flowing_water") return i;
            }
        }
    }
    return -1;
}

std::pair<double, double> ChunkDecorator::windCoords(int x, int z) const {
    // 对相位平面做有界域扭曲，远离原点时波长仍然稳定。
    double const angle = prevailingWindAngle(mSeed);
    double const c = std::cos(angle), s = std::sin(angle);
    auto const [wx, wz] = noise::domainWarp2D(mMinX + x, mMinZ + z, noise::deriveSeed(mSeed, 0xD204u),
                                             1.0 / 1450.0, 920.0);
    return {wx * c + wz * s, wz * c - wx * s};
}

} // namespace terra_reshape::worldgen::decoration
