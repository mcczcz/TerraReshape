#include "WorldGen/Overworld/Coastline.h"

#include "Core/Noise/Noise.h"
#include "WorldGen/Overworld/FeatureOutline.h"
#include "WorldGen/Overworld/Landforms.h"
#include <algorithm>
#include <cmath>

namespace terra_reshape::worldgen {

namespace {

constexpr float kBlocksPerOffset = 128.0f;
constexpr float kSeaLevelY       = 63.0f;

[[nodiscard]] inline float unit(uint32_t h, uint32_t s) noexcept { return noise::hashToUnit(noise::rehash(h, s)); }

[[nodiscard]] CoastStyle pickStyle(float u, CoastWeights const& pick, float total) noexcept {
    float acc = 0.0f;
    for (size_t i = 0; i < kCoastStyleCount; ++i) {
        acc += pick[i];
        if (u * total < acc) {
            return static_cast<CoastStyle>(i);
        }
    }
    return CoastStyle::Vanilla;
}

// 海蚀柱：返回需要抬升的方块数（只抬不降）。
[[nodiscard]] float stackLift(
    double sx,
    double sz,
    float vanillaY,
    float amp,
    float presence,
    uint64_t seed,
    CoastConfig const& cfg
) noexcept {
    double const   spacing = static_cast<double>(std::clamp(cfg.stackSpacing, 24, 400));
    double const   gx      = sx / spacing;
    double const   gz      = sz / spacing;
    int32_t const  cx      = static_cast<int32_t>(std::floor(gx));
    int32_t const  cz      = static_cast<int32_t>(std::floor(gz));
    uint64_t const seedPts = noise::deriveSeed(seed, 0xC0A5710ull);
    float          want    = 0.0f;
    // 扰动后的柱脚仍在一个格距内。
    for (int ox = -1; ox <= 1; ++ox) {
        for (int oz = -1; oz <= 1; ++oz) {
            uint32_t const h = noise::cellHash2D(cx + ox, cz + oz, seedPts);
            if (unit(h, 1u) >= 0.45f * presence) {
                continue;
            }
            double const px = static_cast<double>(cx + ox) + 0.5 + (noise::hashToUnit(h) - 0.5f) * 0.6;
            double const pz = static_cast<double>(cz + oz) + 0.5 + (unit(h, 4u) - 0.5f) * 0.6;
            float const  R  = 0.12f + 0.13f * unit(h, 2u);
            float const  d  = outlineDistance(gx - px, gz - pz, R * 1.24, R * 0.76, h, 0.45f);
            if (d >= 1.0f) {
                continue;
            }
            float const s    = 1.0f - noise::smootherstep(0.55f, 1.0f, d);
            float const topY = kSeaLevelY + 1.0f + cfg.stackHeight * kBlocksPerOffset * amp * (0.3f + 0.7f * unit(h, 3u));
            want             = std::max(want, s * (topY - vanillaY));
        }
    }
    return want;
}

// 低矮离岸小岛群，岛顶略高于海面。
[[nodiscard]] float islandLift(double sx, double sz, float vanillaY, uint64_t seed) noexcept {
    float const isl = noise::fbm2D(sx / 260.0, sz / 260.0, noise::deriveSeed(seed, 0xC0A5711ull), 3, 2.0f, 0.5f);
    float const islMask = noise::smootherstep(0.20f, 0.42f, isl);
    float const islTop  = kSeaLevelY + 3.0f + 8.0f * noise::smootherstep(0.42f, 0.60f, isl);
    return islMask * (islTop - vanillaY);
}

CoastShape evaluateShore(
    int                worldBlockX,
    int                worldBlockZ,
    uint64_t           worldSeed,
    float              vanillaOffset,
    CoastConfig const& cfg,
    float              horizontalScale,
    OverworldNoises3d const* noises, float riverKeep
) noexcept {
    CoastShape out{};
    out.weights[static_cast<size_t>(CoastStyle::Vanilla)] = 1.0f;
    // 只处理浅海到近岸低地；深海与内陆直接跳过，也省去分区采样开销。
    if (!cfg.enabled || vanillaOffset < -0.82f || vanillaOffset > 0.25f) {
        return out;
    }

    CoastWeights const pick{
        std::max(0.0f, cfg.vanillaWeight),
        std::max(0.0f, cfg.cliffWeight),
        std::max(0.0f, cfg.stackWeight),
        std::max(0.0f, cfg.fjordWeight),
        0.0f, 0.0f, 0.0f, 0.0f,
        std::max(0.0f, cfg.duneWeight), std::max(0.0f, cfg.spitWeight), std::max(0.0f, cfg.platformWeight),
        std::max(0.0f, cfg.tidalFlatWeight)
    };
    float total = 0.0f;
    for (float w : pick) {
        total += w;
    }
    if (total <= 1e-4f) {
        return out;
    }

    double const   scale     = std::max(0.25, static_cast<double>(horizontalScale));
    double const   cell      = std::max(256.0, static_cast<double>(cfg.regionSize)) * scale;
    uint64_t const coastSeed = noise::deriveSeed(worldSeed, 0xC0A5701ull);
    SoftVoronoi const sv =
        sampleSoftVoronoi(static_cast<double>(worldBlockX), static_cast<double>(worldBlockZ), coastSeed, cell, cell * 0.35);
    if (sv.count == 0) {
        return out;
    }

    double const sx       = static_cast<double>(worldBlockX) / scale;
    double const sz       = static_cast<double>(worldBlockZ) / scale;
    float const  c        = vanillaOffset;
    float const  vanillaY = (c + 1.0f) * kBlocksPerOffset;

    out.weights = {};
    float delta     = 0.0f;
    float stackDelta = 0.0f;
    float rugged    = 0.0f;
    float carveMix  = 0.0f;
    float carveYSum = 0.0f;
    for (size_t i = 0; i < sv.count; ++i) {
        SoftCell const&  cellInfo = sv.cells[i];
        float const      w        = cellInfo.weight;
        CoastWeights biased = pick;
        size_t constexpr fjord = static_cast<size_t>(CoastStyle::Fjord);
        if (noises && pick[fjord] > 0.0f) {
            auto const climate = sampleProvinceClimate(*noises, worldSeed, cellInfo.px, cellInfo.pz);
            biased[fjord] *= noise::lerp(0.10f, 4.0f, climate.cold);
        }
        float const biasedTotal = (total - pick[fjord]) + biased[fjord];
        CoastStyle const style = pickStyle(unit(cellInfo.hash, 0x7A12u), biased, biasedTotal);
        float const      amp      = 0.7f + 0.6f * unit(cellInfo.hash, 0x21u);
        uint64_t const   seed     = noise::deriveSeed(coastSeed, 0xC0A5800ull ^ (static_cast<uint64_t>(cellInfo.hash) << 12));
        out.weights[static_cast<size_t>(style)] += w;

        switch (style) {
        case CoastStyle::TidalFlat:
        case CoastStyle::Dunes:
        case CoastStyle::Spit:
        case CoastStyle::Platform: {
            float const cover = w * noise::smoothstep(-0.65f, -0.55f, c)
                              * (1.0f - noise::smoothstep(-0.45f, -0.35f, c)) * (1.0f - riverKeep);
            if (cover <= 0.0f) break;
            float const drift = noise::perlin2D(sx / 230.0, sz / 230.0, seed);
            float target;
            if (style == CoastStyle::TidalFlat) {
                // 浅海侧张开潮沟，向陆侧分汊、收窄。保留海平面上下的泥滩与沙脊。
                float const land = noise::smoothstep(-0.60f, -0.45f, c + drift * 0.022f);
                float const fork = noise::perlin2D(sx / 64.0, sz / 64.0, seed ^ 0x735u);
                float const throat = std::abs(drift + 0.32f * fork) - land * 0.21f;
                float const channel = 1 - noise::smoothstep(0.012f, 0.11f - 0.05f * land, std::abs(throat));
                target = kSeaLevelY - 3.5f + 6.0f * land + 1.8f * fork - (4 - 2 * land) * channel;
                out.marine.tidal += cover;
            } else if (style == CoastStyle::Platform) {
                float const tread = noise::smoothstep(-0.524f, -0.510f, c + 0.014f * drift)
                                  + noise::smoothstep(-0.475f, -0.46f, c + 0.016f * drift);
                float const joint = std::abs(noise::perlin2D(sx / 45.0, sz / 45.0, seed ^ 0x736u));
                target = kSeaLevelY - 2.5f + 3.8f * tread + 1.6f * drift
                       - 2.8f * (1 - noise::smoothstep(0.02f, 0.12f, joint));
                out.platform += cover;
            } else if (style == CoastStyle::Spit) {
                // 沙嘴一端接回陆岸，另一端向浅海弯出并留出潮汐水道。
                float const along = noise::smoothstep(-0.32f, 0.35f, drift);
                float const crest = noise::lerp(-0.474f, -0.55f, along);
                float const bar = (1.0f - noise::smoothstep(0.005f, 0.025f, std::abs(c - crest)))
                                * (1.0f - noise::smoothstep(0.82f, 1.0f, along));
                float const lagoon = noise::smoothstep(crest, crest + 0.028f, c)
                                   * (1.0f - noise::smoothstep(-0.49f, -0.45f, c));
                target = noise::lerp(vanillaY, kSeaLevelY - 3.0f, lagoon);
                target = noise::lerp(target, kSeaLevelY + 3.5f, bar);
                out.lagoon += cover * lagoon;
                out.cove += cover;
            } else {
                float const crest = c + 0.026f * drift + 0.013f * noise::perlin2D(sx / 60, sz / 60, seed);
                float const berm = 1 - noise::smoothstep(0.004f, 0.022f, std::abs(crest + 0.50f));
                float const swale = 1 - noise::smoothstep(0.006f, 0.025f, std::abs(crest + 0.467f));
                target = kSeaLevelY + 2.8f + 0.54f * (vanillaY - kSeaLevelY) + 2.8f * drift
                       + 2.2f * berm - 3.4f * swale;
                out.dunes += cover;
            }
            out.footprints[static_cast<size_t>(style)] += cover;
            delta += cover * (target - vanillaY) / kBlocksPerOffset;
            break;
        }
        case CoastStyle::Cliffs: {
            float const exposure = noise::fbm2D(sx / 380.0, sz / 380.0, noise::deriveSeed(seed, 0xC0A5720ull), 3);
            float const headland = noise::smootherstep(-0.18f, 0.20f, exposure);
            float const front = noise::lerp(-0.495f, -0.55f, headland);
            float const landSide = noise::smoothstep(front, front + 0.028f, c);
            float const inlandFade = (1.0f - noise::smoothstep(-0.38f, -0.22f, c)) * (1.0f - riverKeep);
            float const cliff = w * headland * landSide * inlandFade;
            out.footprints[static_cast<size_t>(style)] += cliff;
            delta  += cliff * cfg.cliffHeight * amp;
            rugged += cliff * 0.6f;
            out.surfErosion += cliff * (1.0f - noise::smoothstep(-0.49f, -0.43f, c))
                             * noise::smoothstep(0.0f, 0.08f, cfg.cliffHeight);
            float const bay = w * (1.0f - headland) * (1.0f - riverKeep)
                            * noise::smoothstep(-0.60f, -0.53f, c) * (1.0f - noise::smoothstep(-0.46f, -0.37f, c))
                            * noise::smoothstep(0.0f, 0.08f, cfg.cliffHeight);
            out.cove += bay;
            carveMix += bay;
            carveYSum += bay * (kSeaLevelY - 2.5f + 0.48f * (vanillaY - kSeaLevelY));
            break;
        }
        case CoastStyle::Stacks: {
            // 海蚀柱与离岸小岛：只在海平面以下的浅海带抬升，深海保持原状。
            float const seaBand = noise::smoothstep(-0.80f, -0.70f, c) * (1.0f - noise::smoothstep(-0.515f, -0.505f, c))
                                * (1.0f - riverKeep);
            out.footprints[static_cast<size_t>(style)] += w * seaBand;
            if (seaBand > 1e-4f) {
                // 少数海蚀柱分区在同一片浅滩上形成一簇高耸孤峰，外围逐渐回到普通石柱。
                float cluster = 0;
                if (unit(cellInfo.hash, 0x817u) < 0.18f && cfg.stackHeight > 0) {
                    float const r = outlineDistance(sv.x - cellInfo.px, sv.z - cellInfo.pz,
                                                    0.41 * cell, 0.28 * cell, cellInfo.hash, 0.24f);
                    cluster = w * (1 - noise::smoothstep(0.31f, 1, r));
                }
                float const lift = stackLift(sx, sz, vanillaY, amp * (1 + 2.6f * cluster), w, seed, cfg);
                out.pinnacles += seaBand * cluster * noise::smoothstep(8, 28, lift);
                float const island = w * islandLift(sx, sz, vanillaY, seed);
                out.surfErosion += seaBand * noise::smoothstep(2.0f, 12.0f, lift);
                delta             += seaBand * island / kBlocksPerOffset;
                stackDelta         = std::max(stackDelta, seaBand * (lift - island) / kBlocksPerOffset);
                rugged            += seaBand * 0.5f
                          * std::max(noise::smoothstep(0.0f, 12.0f, lift), noise::smoothstep(0.0f, 12.0f, island));
            }
            break;
        }
        case CoastStyle::Fjord: {
            // 峡湾：沿岸整体抬高成岩岸，再沿弯曲的谷线向海平面以下下切 U 形谷，海水自动灌入。
            float const zone = noise::smoothstep(-0.58f, -0.50f, c) * (1.0f - noise::smoothstep(0.0f, 0.25f, c));
            float const bank = noise::smoothstep(-0.53f, -0.47f, c) * (1.0f - noise::smoothstep(-0.10f, 0.25f, c));
            auto const [fx, fz] =
                noise::domainWarp2D(sx, sz, noise::deriveSeed(seed, 0xC0A5730ull), 1.0 / 500.0, 120.0);
            float const line = 1.0f
                             - noise::smootherstep(
                                   0.04f,
                                   0.11f,
                                   std::abs(noise::fbm2D(fx / 700.0, fz / 700.0, noise::deriveSeed(seed, 0xC0A5731ull), 2, 2.0f, 0.4f))
                               );
            // 谷底向内陆逐渐抬升，峡湾尽头自然收成谷地。
            float const floorY = noise::lerp(
                static_cast<float>(std::clamp(cfg.fjordFloorY, 0, 62)),
                vanillaY,
                noise::smoothstep(-0.15f, 0.20f, c)
            );
            out.footprints[static_cast<size_t>(style)] += w * zone;
            delta     += w * 0.14f * amp * bank;
            carveMix  += w * line * zone;
            carveYSum += w * line * zone * floorY;
            rugged    += w * 0.5f * zone;
            break;
        }
        case CoastStyle::Vanilla:
        default:
            break;
        }
    }

    out.marine.surf = noise::clamp01(out.surfErosion + out.platform);
    out.offsetDelta = delta + stackDelta;
    out.rugged      = noise::clamp01(rugged);
    out.carveMix    = noise::clamp01(carveMix);
    out.carveY      = carveMix > 1e-4f ? carveYSum / carveMix : vanillaY;
    return out;
}

CoastShape evaluateOcean(double x, double z, uint64_t worldSeed, float vanillaY, OceanConfig const& cfg) noexcept {
    CoastWeights const pick{
        std::max(0.0f, cfg.plainWeight), 0.0f, 0.0f, 0.0f, std::max(0.0f, cfg.seamountWeight),
        std::max(0.0f, cfg.volcanicIslandWeight), std::max(0.0f, cfg.atollWeight), std::max(0.0f, cfg.trenchWeight),
        0, 0, 0, 0, std::max(0.0f, cfg.ridgeWeight), std::max(0.0f, cfg.cayWeight),
        std::max(0.0f, cfg.skerryWeight), std::max(0.0f, cfg.tableIslandWeight)
    };
    float total = 0.0f;
    for (float w : pick) total += w;
    CoastShape out{};
    if (total <= 0.0f) {
        out.weights[static_cast<size_t>(CoastStyle::Vanilla)] = 1.0f;
        return out;
    }
    double const size = std::max(256, cfg.regionSize);
    uint64_t const seed = noise::deriveSeed(worldSeed, 0x0CEA01u);
    SoftVoronoi const ocean = sampleSoftVoronoi(x, z, seed, size, size * 0.22);
    // 先铺连续深海盆地，再从同一海床算岛体和海沟，避免把盆地沉降重复扣在岛顶上。
    float const swell = noise::fbm2D(x / 340, z / 340, seed ^ 0x741u, 3);
    float const bed = std::min(vanillaY, 17 + 17 * swell);
    out.marine.sea = 1;
    out.offsetDelta = (bed - vanillaY) / kBlocksPerOffset;
    for (size_t i = 0; i < ocean.count; ++i) {
        SoftCell const& cell = ocean.cells[i];
        CoastStyle const style = pickStyle(unit(cell.hash, 1u), pick, total);
        out.weights[static_cast<size_t>(style)] += cell.weight;
        if (style == CoastStyle::Vanilla) continue;
        double const dx = (ocean.x - cell.px) / size, dz = (ocean.z - cell.pz) / size;
        float delta = 0.0f;
        switch (style) {
        case CoastStyle::Cay:
        case CoastStyle::Skerries:
        case CoastStyle::TableIsland: {
            double const angle = 3.14159265 * unit(cell.hash, 6);
            double const u = dx * std::cos(angle) + dz * std::sin(angle);
            double const v = dz * std::cos(angle) - dx * std::sin(angle);
            float cover = 0;
            if (style == CoastStyle::Cay) {
                // 一侧向外弯曲，背侧的浅滩宽于外海侧。只有沙脊的不同段露出水面。
                float const t = float(u) / (0.25f + 0.14f * unit(cell.hash, 2));
                float const drift = noise::perlin2D(u * 12, v * 9, cell.hash);
                float const across = float(v) + 0.12f * t * t + 0.026f * drift;
                float const r = std::hypot(t, across / (across > 0 ? 0.082f : 0.14f));
                cover = 1 - noise::smoothstep(0.56f, 1.13f, r);
                float const crest = 1 - noise::smoothstep(0.012f, 0.06f, std::abs(across));
                delta = cover * (59 + 8 * crest + 4 * drift - bed);
                out.marine.cay += cell.weight * cover;
            } else if (style == CoastStyle::Skerries) {
                // 同一走向的岩脊成组出露，中间保留窄水道。
                for (int j = 0; j < 9; ++j) {
                    auto const h = noise::rehash(cell.hash, 0x730u + j);
                    float const along = float(u) - 0.43f * (unit(h, 1) - 0.5f);
                    float const across = float(v) - (j - 4) * 0.061f - 0.022f * noise::perlin2D(u * 9, j, h);
                    float const r = std::hypot(along / (0.075f + 0.13f * unit(h, 2)),
                                               across / (0.025f + 0.03f * unit(h, 3)));
                    float const rock = 1 - noise::smoothstep(0.08f, 1.0f, r);
                    cover = std::max(cover, rock);
                    delta = std::max(delta, rock * (66 + 25 * unit(h, 4) - bed));
                }
                out.marine.skerries += cell.weight * cover;
            } else {
                float const r = outlineDistance(dx, dz, 0.30, 0.205, cell.hash, 0.60f);
                float const bench = 1 - noise::smoothstep(0.73f, 1, r);
                float const crown = 1 - noise::smoothstep(0.48f, 0.64f, r);
                float const ravine = std::abs(float(v) + 0.046f * noise::perlin2D(7 * u, 0, cell.hash));
                float const cut = 1 - noise::smoothstep(0.005f, 0.038f, ravine);
                cover = bench;
                delta = bench * (66 - bed) + crown * (31 + 24 * unit(cell.hash, 3) + 11 * swell) * (1 - 0.88f * cut);
                out.marine.table += cell.weight * cover;
            }
            out.footprints[static_cast<size_t>(style)] += cell.weight * cover;
            break;
        }
        case CoastStyle::Seamount:
        case CoastStyle::VolcanicIsland: {
            bool const island = style == CoastStyle::VolcanicIsland;
            // 火山岛链共用裂隙走向，五座锥体各有半径、锥顶和火口，海床取并集而不叠加。
            if (island && unit(cell.hash, 0x818u) < 0.19f) {
                double const angle = 3.14159265 * unit(cell.hash, 4u);
                double const u = dx * std::cos(angle) + dz * std::sin(angle);
                double const v = dz * std::cos(angle) - dx * std::sin(angle);
                float cover = 0;
                for (int j = 0; j < 5; ++j) {
                    auto const coneKey = noise::rehash(cell.hash, 0x820u + j);
                    double const axis = 0.13 + 0.077 * unit(coneKey, 1);
                    double const bend = 0.12 * (unit(coneKey, 2) - 0.5);
                    float const r = outlineDistance(u - (j - 2) * 0.22, v - bend, axis, axis * 0.78, coneKey, 0.23f);
                    if (r >= 1) continue;
                    float const summit = 92 + 43 * unit(coneKey, 3);
                    float const cone = (1 - r) * (summit - bed) - 21 * (1 - noise::smoothstep(0, 0.13f, r));
                    delta = std::max(delta, cone);
                    cover = std::max(cover, 1 - r);
                }
                out.footprints[static_cast<size_t>(style)] += cell.weight * cover;
                out.chain += cell.weight * cover;
                break;
            }
            float const radius = 0.22f + 0.10f * unit(cell.hash, 2u);
            float const d = outlineDistance(
                dx, dz, radius * (island ? 1.13 : 1.32), radius * (island ? 0.90 : 0.80), cell.hash, 0.45f
            );
            float const cone = std::pow(1.0f - d, 1.2f);
            float const summit = island ? noise::lerp(85.0f, 112.0f, unit(cell.hash, 3u))
                                        : noise::lerp(40.0f, 56.0f, unit(cell.hash, 3u));
            out.footprints[static_cast<size_t>(style)] += cell.weight * cone;
            delta = cone * std::max(0.0f, summit - bed);
            break;
        }
        case CoastStyle::Atoll: {
            float const radius = 0.17f + 0.04f * unit(cell.hash, 2u);
            float const d = outlineDistance(dx, dz, radius * 1.18, radius * 0.86, cell.hash, 0.40f, 1.40f);
            out.footprints[static_cast<size_t>(style)] += cell.weight * (1 - noise::smoothstep(1.05f, 1.4f, d));
            if (d >= 1.40f) break;
            float const shoal = noise::perlin2D(dx * 18.0, dz * 18.0, cell.hash);
            float const ring = 1.0f - noise::smootherstep(0.055f, 0.30f + 0.10f * shoal, std::abs(d - 1.0f));

            // 沿一侧穿过礁脊，水道中心回落到海床，两侧平滑抬升。
            double const angle = 6.283185307179586 * unit(cell.hash, 4u);
            double const c = std::cos(angle), s = std::sin(angle);
            double const along = (dx * c + dz * s) / radius;
            double const across = (dz * c - dx * s) / radius;
            float const bend = 0.16f * noise::perlin2D(along * 2.0, 0.0, cell.hash);
            float const pass = noise::smoothstep(0.0f, 0.35f, static_cast<float>(along))
                             * (1.0f - noise::smoothstep(0.10f, 0.30f, static_cast<float>(std::abs(across - bend))));
            float const rimY = kSeaLevelY + 1.0f + 3.0f * shoal;
            float const lagoon = 1.0f - noise::smoothstep(0.86f, 1.12f, d);
            float const lagoonBed = kSeaLevelY - 6.0f + 2.0f * shoal;
            delta = (1.0f - pass) * std::max(lagoon * std::max(0.0f, lagoonBed - bed),
                                              ring * std::max(0.0f, rimY - bed));
            out.marine.reef += cell.weight * ring * (1 - pass);
            break;
        }
        case CoastStyle::Ridge:
        case CoastStyle::Trench: {
            double const angle = 3.14159265 * unit(cell.hash, 2u);
            double const u = dx * std::cos(angle) + dz * std::sin(angle);
            double const v = dz * std::cos(angle) - dx * std::sin(angle);
            float const bend = 0.055f * noise::perlin2D(v * 5.0, 0.0, noise::deriveSeed(seed, cell.hash));
            float const distance = static_cast<float>(std::abs(u + bend));
            if (style == CoastStyle::Ridge) {
                float const flank = 1 - noise::smoothstep(0.025f, 0.25f, distance);
                float const rift = 1 - noise::smoothstep(0.006f, 0.037f, distance);
                float const fault = noise::perlin2D(u * 11, v * 28, cell.hash);
                delta = flank * (49 + 12 * fault - bed) - 16 * rift;
                out.marine.ridge += cell.weight * rift;
                out.footprints[static_cast<size_t>(style)] += cell.weight * flank;
                break;
            }
            float const cut = 1.0f - noise::smootherstep(0.018f, 0.115f, distance);
            out.footprints[static_cast<size_t>(style)] += cell.weight * cut;
            delta = cut * std::min(0.0f, -40.0f - bed);
            break;
        }
        default:
            break;
        }
        out.offsetDelta += cell.weight * delta / kBlocksPerOffset;
    }
    out.marine.trench = out.footprints[static_cast<size_t>(CoastStyle::Trench)];
    out.marine.volcanic = out.footprints[static_cast<size_t>(CoastStyle::VolcanicIsland)];
    return out;
}

} // namespace

CoastShape evaluateCoast(
    int x, int z, uint64_t seed, float vanillaOffset, CoastConfig const& cfg, OceanConfig const& ocean, float scale,
    OverworldNoises3d const* noises, float riverKeep
) noexcept {
    // 原版大陆度样条的常见深、浅海平台分别在 -0.72595 和 -0.62375。
    float const mix = ocean.enabled ? 1 - noise::smootherstep(-0.72f, -0.63f, vanillaOffset) : 0;
    double const sx = x / double(scale), sz = z / double(scale);
    float const vanillaY = (1 + vanillaOffset) * kBlocksPerOffset;
    if (mix >= 1) return evaluateOcean(sx, sz, seed, vanillaY, ocean);
    CoastShape shore = evaluateShore(x, z, seed, vanillaOffset, cfg, scale, noises, riverKeep);
    if (!ocean.enabled) return shore;
    if (vanillaOffset < -0.51f && noises) {
        auto const climate = sampleProvinceClimate(*noises, seed, x, z);
        float const shelf = climate.maritime * (1 - riverKeep) * (1 - noise::smoothstep(-0.59f, -0.51f, vanillaOffset));
        if (shelf > 0) {
            // 暖水礁坪向上生长，冷水岩架切出槽谷。沿岸已有的岛礁、沙嘴和海崖保留原剖面。
            float const bank = noise::fbm2D(sx / 155, sz / 155, seed ^ 0x0CEA02u, 3);
            float const field = noise::perlin2D(sx / 53, sz / 53, seed ^ 0x0CEA03u);
            float const reef = climate.warm * noise::smoothstep(-0.12f, 0.24f, bank + 0.45f * field);
            float const rock = climate.cold * (8 * field - 5 * (1 - noise::smoothstep(0.01f, 0.11f, std::abs(bank))));
            float const open = 1 - noise::smoothstep(0.005f, 0.055f, std::abs(shore.offsetDelta));
            float const floor = noise::lerp(std::min(57.0f, vanillaY + 7 * bank + rock),
                                             57 + 3 * field, reef);
            shore.offsetDelta += open * shelf * (floor - vanillaY) / kBlocksPerOffset;
            shore.marine.sea = shelf;
            shore.marine.reef = shelf * reef * open;
        }
    }
    if (mix <= 0) return shore;
    CoastShape const deep = evaluateOcean(sx, sz, seed, vanillaY, ocean);
    MarineProfile profile{};
    profile.add(shore.marine, 1 - mix);
    profile.add(deep.marine, mix);
    shore.marine = profile;
    for (size_t i = 0; i < shore.weights.size(); ++i) {
        shore.footprints[i] = noise::lerp(shore.footprints[i], deep.footprints[i], mix);
        shore.weights[i] = noise::lerp(shore.weights[i], deep.weights[i], mix);
    }
    shore.offsetDelta = noise::lerp(shore.offsetDelta, deep.offsetDelta, mix);
    shore.lagoon *= 1.0f - mix;
    shore.pinnacles *= 1.0f - mix;
    shore.chain = deep.chain * mix;
    shore.rugged *= 1.0f - mix;
    shore.surfErosion *= 1.0f - mix;
    shore.carveMix *= 1.0f - mix;
    return shore;
}

std::string_view coastStyleName(CoastStyle style) noexcept {
    switch (style) {
    case CoastStyle::Vanilla:
        return "vanilla";
    case CoastStyle::Cliffs:
        return "cliffs";
    case CoastStyle::Stacks:
        return "stacks";
    case CoastStyle::Fjord:
        return "fjord";
    case CoastStyle::Seamount:
        return "seamount";
    case CoastStyle::VolcanicIsland:
        return "volcanic_island";
    case CoastStyle::Atoll:
        return "atoll";
    case CoastStyle::Trench:
        return "trench";
    case CoastStyle::Dunes:
        return "dunes";
    case CoastStyle::Spit:
        return "spit";
    case CoastStyle::Platform:
        return "shore_platform";
    case CoastStyle::TidalFlat:
        return "tidal_flat";
    case CoastStyle::Ridge:
        return "ocean_ridge";
    case CoastStyle::Cay:
        return "cay";
    case CoastStyle::Skerries:
        return "skerries";
    case CoastStyle::TableIsland:
        return "table_island";
    case CoastStyle::Count:
        break;
    }
    return "unknown";
}

} // namespace terra_reshape::worldgen
