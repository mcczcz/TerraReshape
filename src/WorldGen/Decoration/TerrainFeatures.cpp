#include "WorldGen/Decoration/ChunkDecorator.h"

#include "mc/world/level/ChunkBlockPos.h"
#include "mc/world/level/biome/Biome.h"
#include "mc/world/level/chunk/LevelChunk.h"

#include <algorithm>
#include <cmath>
#include <ranges>

namespace terra_reshape::worldgen::decoration {

void ChunkDecorator::placeDunes() {
    if (!mPal.duneSand || std::ranges::none_of(mCols, [](auto const& c) {
        return c.valid && (c.probe.duneCoast > 0.1f || containsAny(c.biome, {"desert", "beach"}));
    })) return;
    // 在共享的 4 格网格上查群系边界，保留跨区块的 12 格渐隐距离。
    constexpr int span = 11;
    std::array<bool, span * span> sandy{};
    for (int i = 0; i < span; ++i) {
        for (int j = 0; j < span; ++j) {
            int const px = 4 * i - 12, pz = 4 * j - 12;
            auto const& local = col(std::clamp(px, 0, 15), std::clamp(pz, 0, 15));
            auto const point = pos(px, local.y, pz);
            auto biome = local.biome;
            if ((px < 0 || px >= 16 || pz < 0 || pz >= 16) && mRegion.getChunkAt(point)) {
                auto const& name = mRegion.getBiome(point).mHash->getString();
                biome = decorationHabitat(name, customBiome(name));
            }
            sandy[i * span + j] = containsAny(biome, {"desert", "beach"});
        }
    }
    int const ceiling = mRegion.getMaxHeight();
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) {
            ColumnInfo const& c = col(x, z);
            if (!c.valid || c.liquid || c.y < kSeaLevel
                || !mPal.sand.contains(blockAt(x, c.y, z)) || nearBlockedColumn(x, z)) continue;
            float edge = 0.0f;
            if (containsAny(c.biome, {"desert", "beach"})) {
                int nearestSq = 144;
                for (int i = x / 4; i <= x / 4 + 6; ++i) {
                    for (int j = z / 4; j <= z / 4 + 6; ++j) {
                        if (sandy[i * span + j]) continue;
                        int const dx = 4 * i - 12 - x, dz = 4 * j - 12 - z;
                        nearestSq = std::min(nearestSq, dx * dx + dz * dz);
                    }
                }
                edge = noise::smoothstep(3.0f, 12.0f, std::sqrt(static_cast<float>(nearestSq)));
            }
            edge = std::max(edge, noise::smoothstep(0.25f, 0.8f, c.probe.duneCoast));
            if (edge <= 0.0f) continue;
            auto const [u, v] = windCoords(x, z);
            float const crescent = noise::smoothstep(-0.15f, 0.20f, noiseAt(x, z, 370.0, 0xD205u));
            double const lobe = std::cos(v / 15.0 + 0.7 * std::sin(u / 108.0));
            double const phase = u / 44.0 + 0.65 * noiseAt(x, z, 92.0, 0xD202u) + crescent * 0.43 * lobe;
            double const f = phase - std::floor(phase);
            double const ridge = f < 0.78 ? f / 0.78 : (1.0 - f) / 0.22;
            int const slope = groundSlope(x, z);
            float const maxLayers = c.biome.find("desert") != std::string_view::npos ? 8.0f : 4.0f;
            float const supply = noise::lerp(1.0f, noise::smoothstep(-0.80f, 0.50f, static_cast<float>(lobe)), crescent);
            float const heightFade = noise::smoothstep(kSeaLevel, kSeaLevel + 4, static_cast<float>(c.y));
            int const layers = static_cast<int>(std::round(maxLayers * ridge * edge * supply * heightFade)) - slope;
            if (layers <= 0 || slope >= 3) continue;
            if (c.y + layers >= ceiling) continue;
            int level = 1;
            while (level <= layers && blockAt(x, c.y + level, z).isAir()) ++level;
            if (level <= layers) continue;
            for (int dy = 1; dy <= layers; ++dy) set(x, c.y + dy, z, *mPal.duneSand);
        }
    }
}

void ChunkDecorator::placeBankBoulder() {
    if (!mPal.cobble || !mPal.water) return;
    auto const h = chunkHash(0x325);
    if (h % 5 != 0) return;
    for (int attempt = 0; attempt < 8; ++attempt) {
        auto const sample = noise::rehash(h, attempt);
        int const x = 3 + sample % 10, z = 3 + (sample >> 8) % 10;
        auto const& c = col(x, z);
        if (!c.valid || c.liquid || c.shaded || nearBlockedColumn(x, z)
            || containsAny(c.biome, {"beach", "ocean"}) || groundSlope(x, z) > 2) continue;
        int const waterDir = bankDirection(x, z);
        if (waterDir < 0) continue;
        auto const& normal = directions[waterDir];
        int const side = (sample & 1u) ? 1 : -1;
        // 主石与沿岸偏置的小石相交，共用一个埋入河滩的基面。
        for (int dx = -3; dx <= 3; ++dx) {
            for (int dz = -3; dz <= 3; ++dz) {
                int const px = x + dx, pz = z + dz;
                auto const& base = col(px, pz);
                if (!base.valid || base.liquid || nearBlockedColumn(px, pz) || std::abs(base.y - c.y) > 1) continue;
                int const along = side * (dx * normal[1] - dz * normal[0]);
                int const across = dx * normal[0] + dz * normal[1];
                float const main = 2.8f - 0.4f * along * along - 0.75f * across * across;
                float const outer = 1.6f - 0.6f * (along - 2) * (along - 2) - (across + 1) * (across + 1);
                float const profile = std::max(main, outer);
                if (profile <= 0 || !acceptsRoot(px, base.y + 1, pz)) continue;
                int const top = c.y + static_cast<int>(std::ceil(profile)) - 1;
                if (top < base.y || top >= mRegion.getMaxHeight()
                    || (top == base.y && !blockAt(px, top + 1, pz).isAir())) continue;
                for (int y = base.y; y <= top; ++y) {
                    if (y == base.y ? !mPal.ground.contains(blockAt(px, y, pz)) : !acceptsRoot(px, y, pz)) break;
                    bool const mossy = mPal.mossyCobble && hashAt(px, y, pz, 0xD326u) % 4 == 0;
                    set(px, y, pz, *(mossy ? mPal.mossyCobble : mPal.cobble));
                }
            }
        }
        return;
    }
}

void ChunkDecorator::placeBoulder(int x, int z) {
    auto const& c = col(x, z);
    if (!c.valid || c.liquid) return;
    // 格点内抖动的中心与半径跨区块一致，噪声在中心处决定石堆是否成簇。
    int const wx = mMinX + x, wz = mMinZ + z;
    int const gx = static_cast<int>(std::floor(wx / 12.0)), gz = static_cast<int>(std::floor(wz / 12.0));
    uint32_t const h = noise::cellHash2D(gx, gz, noise::deriveSeed(mSeed, 0xD302u));
    int const cx = gx * 12 + 3 + h % 6, cz = gz * 12 + 3 + noise::rehash(h, 1) % 6;
    int const size = 2 + noise::rehash(h, 2) % 3;
    float const d = std::hypot(static_cast<float>(wx - cx), static_cast<float>(wz - cz)) / (0.5f * size);
    if (d >= 1.0f) return;
    if (c.kind == Kind::LavaField && mConfig.decoration.volcanicSurface) {
        if (nearBlockedColumn(x, z) || c.shaded || groundSlope(x, z) > 1) return;
        auto const* base = &blockAt(x, c.y, z);
        if (base != mPal.basalt && base != mPal.blackstone && base != mPal.coarseDirt) return;
        // 每簇共用中心和高度趋势，冷却的外缘偶尔保留一截枯树干。
        bool const snag = (h >> 10) % 4 == 0;
        if (snag && (d > 0 || static_cast<int>((h >> 16) % 100) >= mConfig.decoration.groveTreeChance)) return;
        if (!snag && (base == mPal.coarseDirt || noiseAt(x, z, 45, 0xD3B0u) < 0.05f)) return;
        auto const* material = snag ? mPal.oak.log : mPal.basalt;
        int const height = 2 + static_cast<int>((1 - d) * size) + hashAt(x, c.y, z, 0xD3B1u) % 2;
        if (!material || c.y + height >= mRegion.getMaxHeight()) return;
        for (int dy = 1; dy <= height; ++dy) if (!blockAt(x, c.y + dy, z).isAir()) return;
        for (int dy = 1; dy <= height; ++dy) set(x, c.y + dy, z, *material);
        return;
    }
    // 半径最多两格，中心最近的 4 格采样点必落在本区块的共享网格内。
    int const i = (cx - mMinX + 2) / 4;
    int const j = (cz - mMinZ + 2) / 4;
    auto const& center = (*mSurfaceSamples)[i * 5 + j].probe;
    bool const talusPile = noise::hashToUnit(noise::rehash(h, 3)) < center.talus;
    bool const rocky = center.dominant == Landform::Hills || center.dominant == Landform::Alpine
                    || center.dominant == Landform::Karst || center.volcanic > 0.35f
                    || (center.nonVanilla > 0.5f && isDryBiome(c.biome)) || center.moraine > 0.4f;
    if (!talusPile && (!rocky || noiseAt(cx - mMinX, cz - mMinZ, 76.0, 0xD303u) < 0.23f)) return;
    if (groundSlope(x, z) > 1 || nearBlockedColumn(x, z)) return;
    auto const* stone = !talusPile && (h & 1u) ? mPal.mossyCobble : mPal.cobble;
    if (center.volcanic > 0.35f) stone = mPal.blackstone;
    else if (center.dominant == Landform::Alpine) stone = h & 1u ? mPal.andesite : mPal.deepslate;
    else if (center.dominant == Landform::Karst) stone = h & 1u ? mPal.calcite : mPal.diorite;
    else if (isDryBiome(c.biome)) stone = h & 1u ? mPal.sandstone : mPal.redSandstone;
    float const peak = talusPile ? 1.0f + size * center.talus : static_cast<float>(size);
    float const facet = static_cast<float>((wx - cx) * ((h & 2u) ? 1 : -1) + (wz - cz) * ((h & 4u) ? 1 : -1));
    int const height = static_cast<int>(std::ceil(peak * (1.0f - d * d) - std::max(0.0f, facet - 0.35f)));
    if (!stone || c.y + height >= mRegion.getMaxHeight()) return;
    for (int y = c.y + 1; y <= c.y + height && blockAt(x, y, z).isAir(); ++y) set(x, y, z, *stone);
}

void ChunkDecorator::placeRockfall(int x, int z) {
    auto const& c = col(x, z);
    if (!c.valid || c.liquid || c.shaded || nearBlockedColumn(x,z) || groundSlope(x,z) > 3) return;
    int const wx = mMinX + x, wz = mMinZ + z;
    int const gx = static_cast<int>(std::floor(wx / 32.0)), gz = static_cast<int>(std::floor(wz / 32.0));
    auto const h = noise::cellHash2D(gx, gz, mSeed ^ 0xD460u);
    auto draw = [&](uint32_t n) { return noise::hashToUnit(noise::rehash(h,n)); };
    float const debris = c.kind == Kind::AlpineScree ? 1.0f : noise::clamp01(0.36f + 0.64f * c.probe.talus);
    if (draw(1) >= debris * std::clamp(mConfig.decoration.screeChance, 0, 100) / 100.0f) return;
    int const cx = gx * 32 + 10 + static_cast<int>(12 * draw(2));
    int const cz = gz * 32 + 10 + static_cast<int>(12 * draw(3));
    int const dx = wx - cx, dz = wz - cz;
    if (dx * dx + dz * dz >= 100) return;
    // 32 格网格与区块对齐，一块只需取一次坡向。相邻区块从同一落石中心向下坡展开碎石扇。
    if (!mFallDirection) {
        float ax = 0, az = 0;
        if (mNoises) {
            auto heightAt = [&](int i, int j) {
                return probeBiomeTerrain(mConfigPtr, (cx >> 2) + i, (cz >> 2) + j, mSeed, *mNoises).offset;
            };
            ax = heightAt(-2, 0) - heightAt(2, 0);
            az = heightAt(0, -2) - heightAt(0, 2);
        }
        float const len = std::hypot(ax, az);
        float const angle = draw(6) * 6.2831853f;
        mFallDirection = len > 0.01f ? std::array{ax / len, az / len} : std::array{std::cos(angle), std::sin(angle)};
    }
    auto const [ax, az] = *mFallDirection;
    float const run = dx * ax + dz * az, side = dz * ax - dx * az;
    float const radius = 3 + 3 * draw(4);
    float const body = 1 - std::hypot(run / radius, side / (0.82f * radius));
    float const foot = 1 - std::hypot((run - radius) / 2.4f, (side - 1.5f) / 2.0f);
    float const chips = 1 - std::hypot((run - 5) / 1.8f, (side + 2.5f) / 2.3f);
    float fan = 0;
    if (run > 0 && std::abs(side) < 1.5f + 0.41f * run) {
        float const spread = 1 - run / 10;
        float const scatter = noise::hashToUnit(hashAt(x, c.y, z, 0xD461u));
        if (scatter < spread + 0.22f) fan = 2.6f * spread;
    }
    int const height = static_cast<int>(std::ceil(std::max({body * (4 + 3 * draw(5)), 2.8f * foot, 1.7f * chips, fan})));
    if (height <= 0) return;
    auto* stone = (h & 1u) ? mPal.andesite : mPal.cobble;
    if (!stone) stone = mPal.stone;
    for (int y = c.y + 1; y <= c.y + height && y < mRegion.getMaxHeight() && blockAt(x,y,z).isAir(); ++y)
        set(x,y,z,*stone);
}

void ChunkDecorator::decorateBreach(BreachSite const& site) {
    int const bottom = static_cast<int>(std::floor(site.hallY - site.hallHeight)) - 6;
    int const top = std::min(static_cast<int>(std::ceil(site.hallY + site.hallHeight)) + 6,
                             static_cast<int>(mRegion.getMaxHeight()) - 2);
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) {
            int const wx = mMinX + x, wz = mMinZ + z;
            float const radius = site.hallDistance(wx, static_cast<int>(site.hallY), wz);
            if (radius > 1.16f) continue;
            uint32_t const roll = hashAt(x, bottom, z, 0xD310u);
            float const landing = std::hypot(static_cast<float>(wx - site.x - 6), static_cast<float>(wz - site.z));
            auto const& hallBiome = mChunk.getBiome({static_cast<uchar>(x),
                ::ChunkLocalHeight{static_cast<short>(site.hallY - mMinY)}, static_cast<uchar>(z)});
            bool const sunlit = customBiome(hallBiome.mHash->getString()) == Kind::SunlitHall;
            bool const pool = site.waterfall && mPal.water && landing <= 4.5f;
            bool const lush = sunlit && mConfig.decoration.lowlandGrassChance > 0
                && (landing < 8 || noiseAt(x, z, 14, 0xD3B2u) > 0);
            bool const decorate = radius < 0.96f && (pool || roll % (lush ? 2 : 4) == 0);
            if (!decorate && !mConfig.decoration.strataBands) continue;
            auto const strata = mConfig.decoration.strataBands ? strataAt(x, z) : StrataColumn{};
            for (int y = bottom; y <= top; ++y) {
                if (site.hallDistance(wx, y, wz) > 1.16f || !mPal.rock.contains(blockAt(x, y, z))) continue;
                if (strata.period && (blockAt(x, y + 1, z).isAir() || blockAt(x, y - 1, z).isAir()
                    || std::ranges::any_of(directions, [&](auto const& d) { return blockAt(x+d[0], y, z+d[1]).isAir(); }))) {
                    auto const* layer = strata.at(y);
                    if (layer != &blockAt(x, y, z)) set(x, y, z, *layer);
                }
                if (!decorate) continue;
                if (y < site.hallY && blockAt(x, y + 1, z).isAir()) {
                    if (pool) {
                        if (mPal.rock.contains(blockAt(x, y - 1, z))) {
                            if (sunlit && mPal.clay) set(x, y - 1, z, *mPal.clay);
                            else if (landing < 2.5f) set(x, y - 1, z, *mPal.water);
                        }
                        set(x, y, z, *mPal.water);
                    } else if (mPal.moss) {
                        set(x, y, z, *mPal.moss);
                        if (lush && site.waterfall && landing < 7) placePlant(x, y + 1, z, mPal.dripleaf);
                        else if (sunlit && roll % 13 == 0) placePlant(x, y + 1, z, mPal.azalea);
                        else if (lush && roll % 3 == 0) placePlant(x, y + 1, z, mPal.mossCarpet);
                        else if (sunlit && roll % 17 == 0) placePlant(x, y + 1, z, mPal.dripleaf);
                    }
                } else if (y > site.hallY && roll % 20 == 0 && mPal.berryVine && blockAt(x, y - 1, z).isAir()) {
                    set(x, y - 1, z, *(sunlit && mPal.sporeBlossom && roll % 60 == 0 ? mPal.sporeBlossom : mPal.berryVine));
                }
            }
        }
    }
    // 只有东侧洞唇所属区块放一个泉眼。沿实际岩壁找出口，确认下方有落差。
    int const lip = site.x + 7 - mMinX, z = site.z - mMinZ;
    if (!site.waterfall || !mPal.water || lip < 0 || lip >= 16 || z < 0 || z >= 16) return;
    for (int x = std::max(0, lip - 3); x <= std::min(15, lip + 4); ++x) {
        auto const& c = col(x, z);
        if (!c.valid || c.liquid || c.blocked) continue;
        int const lowest = std::max(static_cast<int>(site.hallY + site.hallHeight), c.y - 24);
        for (int y = c.y - 1; y >= lowest; --y) {
            if (!mPal.ground.contains(blockAt(x, y, z)) || !mPal.ground.contains(blockAt(x, y + 1, z))
                || !blockAt(x - 1, y, z).isAir()) continue;
            bool clear = true;
            for (int dy = 1; dy <= 8; ++dy) {
                if (!blockAt(x - 1, y - dy, z).isAir()) { clear = false; break; }
            }
            if (clear) {
                set(x, y, z, *mPal.water);
                return;
            }
        }
    }
}

// 崖壁瀑布：在落差 ≥ 8 的崖顶列，于崖面下两格处放一个水源，三面与上方均为实心岩体，只从崖面流出。
// 火山锥上改为熔岩瀑布。
void ChunkDecorator::placeWaterfall() {
    auto const& dcfg = mConfig.decoration;
    uint32_t const h = chunkHash(2);
    // 预筛上限同时计入桌山倍率和迎风坡增湿，不能提前丢掉湿坡候选。
    constexpr float rainBoost = 0.72f;
    if (h % 100 >= 3.0f * (1 + rainBoost) * dcfg.waterfallChance) {
        return;
    }
    int const start = static_cast<int>(noise::rehash(h, 1) % 256);
    for (int i = 0; i < 256; ++i) {
        int const k = (start + i) % 256;
        int const x = k / 16;
        int const z = k % 16;
        if (x < 1 || x > 14 || z < 1 || z > 14) {
            continue;
        }
        ColumnInfo const& c = mCols[idx(x, z)];
        float const multiplier = c.kind == Kind::Tepui ? 3.0f : c.kind == Kind::Fjord ? 2.0f
                               : c.kind == Kind::Alpine ? 1.5f : 1.0f;
        float const moisture = c.probe.volcanic > 0.4f ? 1.0f : 1 + rainBoost * c.probe.rain;
        if (h % 100 >= multiplier * moisture * dcfg.waterfallChance || !c.valid || c.liquid || nearBlockedColumn(x, z)
            || (c.probe.nonVanilla < 0.5f && !isRockyBiome(c.biome) && c.kind != Kind::Fjord)) {
            continue;
        }
        constexpr int dirs[4][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}};
        for (auto const& dir : dirs) {
            int const nx = x + dir[0];
            int const nz = z + dir[1];
            if (c.y - mCols[idx(nx, nz)].y < 8) {
                continue;
            }
            int const sy = c.y - 2;
            if (!blockAt(nx, sy, nz).isAir()) {
                continue;
            }
            auto const& self  = blockAt(x, sy, z);
            auto const& above = blockAt(x, sy + 1, z);
            bool const  rocky = [&](::Block const& b) {
                return mPal.rock.contains(b) || mPal.soil.contains(b) || mPal.sand.contains(b);
            }(self);
            if (!rocky || !mRegion.isSolidBlockingBlock(pos(x, sy + 1, z)) || above.isAir()) {
                continue;
            }
            bool sealed = true;
            for (auto const& other : dirs) {
                if (other[0] == dir[0] && other[1] == dir[1]) {
                    continue;
                }
                if (!mRegion.isSolidBlockingBlock(pos(x + other[0], sy, z + other[1]))) {
                    sealed = false;
                    break;
                }
            }
            if (!sealed) {
                continue;
            }
            ::Block const* fluid = c.probe.volcanic > 0.4f && mPal.lava ? mPal.lava : mPal.water;
            if (fluid) {
                set(x, sy, z, *fluid);
            }
            return;
        }
    }
}

} // namespace terra_reshape::worldgen::decoration
