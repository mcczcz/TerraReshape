#include "WorldGen/Overworld/Landforms.h"

#include "WorldGen/Overworld/LandformShapes.h"

#include <algorithm>
#include <cmath>

namespace terra_reshape::worldgen {

using namespace landform;

namespace {

[[nodiscard]] Landform pickLandform(float u, LandformWeights const& pick, float total) noexcept {
    float acc = 0.0f;
    for (size_t i = 0; i < kLandformCount; ++i) {
        acc += pick[i];
        if (u * total < acc) {
            return static_cast<Landform>(i);
        }
    }
    return Landform::Vanilla;
}

struct GeoContext {
    float aridity;
    float limestone;
    float hotspot;
};

[[nodiscard]] GeoContext geoAt(double x, double z, uint64_t seed, float arid) noexcept {
    float const lime =
        noise::smootherstep(0.0f, 0.4f, noise::fbm2D(x / 6000.0, z / 6000.0, salt(seed, 0x6E03), 2));
    float const hot =
        noise::smootherstep(0.35f, 0.6f, noise::fbm2D(x / 15000.0, z / 15000.0, salt(seed, 0x6E04), 2));
    return {arid, lime * (1.0f - arid), hot};
}

struct MountainBelt {
    double phase, along;
    float core, foreland, foothill, basin, cuesta, fan, ridgeY, summit, gorge;
    BeltProfile profile;
};

MountainBelt mountainBelt(double x, double z, uint64_t seed, LandformConfig const& cfg) noexcept {
    uint32_t const h = static_cast<uint32_t>(salt(seed, 0x6E01));
    float const angle = unit(h, 1) * static_cast<float>(kTwoPi);
    auto const [crossAxis, alongAxis] = rotate(x, z, angle);
    double const u = crossAxis / cfg.beltWidthScale;
    double const v = alongAxis / cfg.beltLengthScale;
    double const period = 4500.0 + 3500.0 * unit(h, 2);
    auto const bend = noise::perlin2DGrad(u / 5100.0, v / 3500.0, salt(seed, 0x6E11));
    auto const drift = noise::perlin2DGrad(u / 9200.0, v / 7800.0, salt(seed, 0x6E12));
    double const phase = u + period * unit(h, 3) + 2300.0 * bend.value + 3600.0 * drift.value;
    double const dx = 1 + (2300.0 / 5100) * bend.dx + (3600.0 / 9200) * drift.dx;
    double const dz = (2300.0 / 3500) * bend.dz + (3600.0 / 7800) * drift.dz;
    // 在轴线附近用相位梯度换算实际横向距离。相位本身不折返，岩层可连续穿过轴线。
    float const distance = static_cast<float>(std::abs(std::remainder(phase, period)) / std::clamp(std::hypot(dx, dz), 0.45, 1.45));
    // 各平行带沿走向错开，每段独立决定 8–20 km 的首尾，端部渐入山麓。
    int const beltId = static_cast<int>(std::round(phase / period));
    double const along = v + 22000.0 * unit(noise::cellHash2D(beltId, 0, seed), 7);
    int const segment = static_cast<int>(std::floor(along / 22000.0));
    uint32_t const key = noise::cellHash2D(beltId, segment, salt(seed, 0x6E17));
    float const length = noise::lerp(8000, 20000, unit(key, 1));
    float const end = static_cast<float>(std::abs(along - (segment + 0.5) * 22000.0));
    float const span = 1 - noise::smootherstep(0.5f * length - 1150, 0.5f * length, end);
    float const peaks = noise::smoothstep(-0.32f, 0.28f,
        noise::perlin2D(v / 850, beltId + 0.37, salt(seed, 0x6E18)));
    // 整段共享地质年龄。只有造山带本身使用该值，段端随 span 淡出。
    float const age = unit(key, 8);
    float const young = 1 - noise::smoothstep(0.17f, 0.43f, age);
    float const old = noise::smoothstep(0.58f, 0.88f, age);
    float const axis = 1 - noise::smoothstep(20 + 42 * old, 460 + 95 * old, distance);
    float const crest = 1 - noise::smoothstep(0, 155, distance);
    float const knife = young * noise::smoothstep(0.38f, 0.84f, peaks);
    // 斜向支脊从主轴分叉并在谷侧隐没，鞍部不断开整条山脉。
    double const fingers = v / 1200.0 + std::abs(std::remainder(phase, period)) / 940.0
                         + 0.65 * noise::perlin2D(u / 1200, v / 1450, salt(seed, 0x6E19));
    float const spur = (1 - noise::smootherstep(0.03f, 0.29f, static_cast<float>(std::abs(std::remainder(fingers, 1.0)))))
                     * (1 - noise::smoothstep(320, 1150, distance));
    float const core = span * std::max(1 - noise::smootherstep(230, 650, distance), 0.79f * spur);
    float const front = span * std::max(1 - noise::smootherstep(750, 1150, distance), spur);
    float const foot = span * (1 - noise::smootherstep(1250, 1550, distance));
    // 主峰下方留一圈高肩，向前山退成较缓的林坡；支脊仍能越过这条台肩。
    float const shoulder = 1 - noise::smootherstep(330, 680, distance);
    float const spine = noise::lerp(axis, 0.48f * axis + 0.52f * crest, knife);
    float const ridgeY = 116 + (44 - 21 * old) * shoulder
        + spine * noise::lerp(70 + 85 * peaks, 37 + 31 * peaks, old)
        + (1 - axis) * (64 - 35 * old) * spur;
    float const summit = spine * peaks * span * (1 - old);
    float const lithology = noise::perlin2D(u / 1450, v / 1870, salt(seed, 0x6E13));
    float const cuesta = noise::smoothstep(-0.18f, 0.18f, lithology);
    float fan = 0;
    if (foot > front) {
        float const run = noise::smoothstep(815, 1440, distance);
        double const mouths = v / 350.0 + 1.35 * noise::perlin2D(u / 640, v / 480, salt(seed, 0x6E14));
        float const cross = static_cast<float>(std::abs(mouths - std::round(mouths)));
        fan = (1 - noise::smoothstep(0.04f, 0.09f + 0.34f * run, cross)) * (1 - 0.55f * run);
    }
    // 两侧槽谷有连续谷底，谷间台肩和山脉端部才让位于随机分区。
    float const valley = noise::smootherstep(850, 1450, distance) * (1 - noise::smootherstep(1950, 2750, distance));
    float const between = noise::smoothstep(0.38f, 0.48f, static_cast<float>(std::abs(std::remainder(phase, period)) / period));
    float const basin = (1 - foot) * valley * noise::lerp(0.45f + 0.55f * span, 0.72f, between);
    float const wall = (unit(key, 4) < 0.5f ? -1 : 1) * static_cast<float>(std::remainder(phase, period));
    float const gorge = span * (1 - 0.74f * old) * (1 - noise::smootherstep(13, 110, std::abs(wall - 420 - 160 * peaks)))
                      * noise::smoothstep(-0.35f, 0.05f, lithology);
    BeltProfile profile{};
    profile.youth = young * core;
    profile.erosion = old * core;
    // 从山前台地缓降到宽谷底。沿脊起伏控制阶地宽度，避开相邻造山带的分界。
    if (span > 0 && distance > 1150 && distance < 2140 && between < 1) {
        float const edge = 1630 + 125 * lithology + 85 * old;
        profile.terrace = span * (1 - between) * noise::smootherstep(1150, 1360, distance)
                        * (1 - noise::smootherstep(edge + 80, edge + 295, distance));
        profile.terraceY = 76 + 6 * (1 - noise::smoothstep(edge - 130, edge - 46, distance))
                         + 4 * lithology;
    }
    float const side = std::copysign(distance, static_cast<float>(std::remainder(phase, period)));
    if (span > 0 && distance < 1550) {
        profile.apron = span * noise::smootherstep(1020, 1320, distance)
                      * (1 - noise::smootherstep(1370, 1550, distance));
        // 沿脊分段选取山口。路径只随横向距离弯曲，中心线连续穿过主脊和两侧前山。
        int const slot = static_cast<int>(std::floor(along / 2600));
        auto const passKey = noise::cellHash2D(beltId, slot, salt(seed, 0x6E20));
        float const offset = static_cast<float>(along - (slot + 0.25 + 0.50 * unit(passKey, 1)) * 2600);
        if (std::abs(offset) < 500 && unit(passKey, 2) < 0.86f) {
            float const track = offset + 128 * noise::perlin2D(side / 480.0, 0.31, passKey);
            float const width = 44 + 32 * unit(passKey, 3);
            float const approach = 1 - noise::smootherstep(1040, 1510, distance);
            profile.pass = span * approach * (1 - noise::smootherstep(width, width + 188, std::abs(track)));
            profile.passY = 81 + (49 + 24 * unit(passKey, 4)) * (1 - noise::smoothstep(0, 1300, distance));
            if (unit(passKey, 5) < 0.23f && distance < 106) {
                // 洞口外先使岩盖完全消失，再收窄净空，避免留下堵住山口的薄墙。
                profile.tunnelRise = (1 - noise::smoothstep(24, 80, distance)) * (54 + 12 * peaks);
                profile.tunnelClearance = (1 - noise::smoothstep(81, 106, distance))
                                        * (1 - noise::smoothstep(9, 31, std::abs(track))) * 29;
            }
        }
    }
    // 相位梯度是弯曲山脊的法向。风沿脊吹时几乎不截留水汽，背风阴影比迎风湿坡更长。
    if (span > 0 && between < 1 && distance < 2450) {
        double const wind = prevailingWindAngle(seed) - angle;
        float const cross = static_cast<float>((std::cos(wind) * dx + std::sin(wind) * dz)
                                             / std::max(0.45, std::hypot(dx, dz)));
        float const facing = std::clamp(-side * cross / 215, -1.0f, 1.0f);
        float const reach = facing > 0 ? 1370.0f : 2450.0f;
        profile.rain = facing * std::abs(cross) * span * (1 - between) * (0.65f + 0.35f * peaks)
                     * (1 - noise::smootherstep(480, reach, distance)) * (1 - 0.68f * profile.pass);
    }
    return {phase, v, core, front - core, foot - front, basin, cuesta, fan, ridgeY, summit, gorge, profile};
}

[[nodiscard]] LandformTraits makeTraits(uint32_t h, uint64_t worldSeed, float variation) noexcept {
    float const    v = noise::clamp01(variation);
    LandformTraits t{};
    t.amplitude = 1.0f + v * (2.0f * unit(h, 0x11u) - 1.0f);
    t.scale     = 1.0f + 0.75f * v * (2.0f * unit(h, 0x12u) - 1.0f);
    t.angle     = unit(h, 0x13u) * 3.14159265f;
    t.variant   = noise::rehash(h, 0x14u);
    t.seed      = noise::deriveSeed(worldSeed, 0x1A0E00ull ^ (static_cast<uint64_t>(h) << 12));
    return t;
}

[[nodiscard]] float climateBlendFactor(Landform kind, ProvinceClimate const& climate) noexcept {
    switch (kind) {
    case Landform::Alpine:
        return 0.7f + 0.8f * climate.cold;
    case Landform::Hills:
        return 0.8f + (0.4f + 0.3f * climate.wet) * (1.0f - climate.cold);
    case Landform::Karst:
    case Landform::Basin:
        return 0.85f + 0.55f * climate.wet;
    case Landform::Plateau:
    case Landform::Butte:
    case Landform::Cuesta:
        return 0.85f + 0.55f * climate.hotDry;
    default:
        return 1.0f;
    }
}

} // namespace

SoftVoronoi sampleSoftVoronoi(double worldX, double worldZ, uint64_t seed, double cellSize, double blendWidth) noexcept {
    SoftVoronoi  out{};
    double const cell  = std::max(64.0, cellSize);
    double const blend = std::clamp(blendWidth, 16.0, cell * 0.5);

    // 先做域扭曲，分区边界呈弯曲状，而不是 Voronoi 的直线。
    auto const [wx, wz] = noise::domainWarp2D(worldX, worldZ, salt(seed, 0x1A0D01ull), 1.0 / (cell * 0.7), cell * 0.22);
    out.x = wx;
    out.z = wz;
    double const   gx        = wx / cell;
    double const   gz        = wz / cell;
    int32_t const  cx        = static_cast<int32_t>(std::floor(gx));
    int32_t const  cz        = static_cast<int32_t>(std::floor(gz));
    uint64_t const seedCells = salt(seed, 0x1A0D02ull);

    // 5x5 邻域保证最近与次近特征点都在搜索范围内，边界混合才连续。
    constexpr int kSpan = 5;
    float         dist[kSpan * kSpan];
    SoftCell      points[kSpan * kSpan];
    float         dMin = 1e30f;
    for (int ox = -2; ox <= 2; ++ox) {
        for (int oz = -2; oz <= 2; ++oz) {
            int const      idx = (ox + 2) * kSpan + (oz + 2);
            uint32_t const h   = noise::cellHash2D(cx + ox, cz + oz, seedCells);
            double const   px  = static_cast<double>(cx + ox) + 0.5 + (noise::hashToUnit(h) - 0.5f) * 0.8;
            double const   pz  = static_cast<double>(cz + oz) + 0.5 + (unit(h, 0x5EEDu) - 0.5f) * 0.8;
            dist[idx]          = static_cast<float>(std::sqrt((px - gx) * (px - gx) + (pz - gz) * (pz - gz)) * cell);
            points[idx]        = {h, 0.0f, px * cell, pz * cell};
            dMin               = std::min(dMin, dist[idx]);
        }
    }

    // 软最小：边界两侧距离差每增加 blend，权重衰减到约 5%，过渡带总宽约 blend。
    // 减去截断处的值，使权重在截断距离上连续降到 0。
    float const     k      = 3.0f / static_cast<float>(blend);
    constexpr float kCut   = 7.0f;
    float const     cutoff = std::exp(-kCut);
    float           sum    = 0.0f;
    for (int i = 0; i < kSpan * kSpan; ++i) {
        float const excess = dist[i] - dMin;
        if (excess * k >= kCut) {
            continue;
        }
        float const w = std::exp(-excess * k) - cutoff;
        if (w <= 0.0f) {
            continue;
        }
        points[i].weight = w;
        if (out.count < kMaxSoftCells) {
            out.cells[out.count++] = points[i];
        } else {
            // 多于上限时替换最小者；只在多个分区几乎交于一点时发生。
            auto smallest = std::min_element(
                out.cells.begin(),
                out.cells.end(),
                [](SoftCell const& a, SoftCell const& b) { return a.weight < b.weight; }
            );
            if (smallest->weight < w) {
                *smallest = points[i];
            }
        }
    }
    for (size_t i = 0; i < out.count; ++i) {
        sum += out.cells[i].weight;
    }
    if (sum <= 0.0f) {
        // dMin 所在格子的权重恒为 1 - cutoff > 0，正常不会到这里。
        out.count = 0;
        return out;
    }
    for (size_t i = 0; i < out.count; ++i) {
        out.cells[i].weight /= sum;
    }
    return out;
}

namespace {

void expandNativePlains(LandformSample& sample, int x, int z, OverworldNoises3d const& noises, uint64_t seed) {
    auto eligible = [](Landform kind) {
        return kind == Landform::Vanilla || kind == Landform::Hills || kind == Landform::Basin;
    };
    auto& weights = sample.weights;
    if (weights[static_cast<size_t>(Landform::Vanilla)] + weights[static_cast<size_t>(Landform::Hills)]
        + weights[static_cast<size_t>(Landform::Basin)] <= 0) return;

    // 原版低地群系作为锚点。相邻同类锚点之间连成腹地，边缘连续淡出。
    constexpr int spacing = kPlainAnchorSpacing;
    int const bx = static_cast<int>(std::floor(double(x) / spacing)) * spacing;
    int const bz = static_cast<int>(std::floor(double(z) / spacing)) * spacing;
    float const fx = noise::smoothstep(0, 1, float(x - bx) / spacing);
    float const fz = noise::smoothstep(0, 1, float(z - bz) / spacing);
    std::array<float, 4> coverage{};
    for (int i = 0; i < 2; ++i) {
        for (int j = 0; j < 2; ++j) {
            auto const biome = nativePlainAt(noises, bx + i * spacing, bz + j * spacing, seed);
            coverage[static_cast<size_t>(biome)] += (i ? fx : 1 - fx) * (j ? fz : 1 - fz);
        }
    }
    float const extent = noise::smootherstep(0.13f, 0.62f, 1 - coverage[0]);
    if (extent <= 0) return;
    auto const best = std::max_element(coverage.begin() + 1, coverage.end());
    sample.plainBiome = static_cast<PlainBiome>(best - coverage.begin());

    float transferred = 0;
    LandformCell plain{};
    for (size_t i = 0; i < sample.count; ++i) {
        auto& cell = sample.cells[i];
        if (!eligible(cell.kind)) continue;
        float const part = extent * cell.weight;
        sample.plainWeight += part;
        if (cell.kind == Landform::Vanilla) continue;
        cell.plainTransfer = part;
        cell.weight -= part;
        weights[static_cast<size_t>(cell.kind)] -= part;
        transferred += part;
    }
    if (transferred > 0) {
        plain.kind = Landform::Vanilla;
        plain.plainTransfer = transferred;
        plain.weight = transferred;
        sample.cells[sample.count++] = plain;
        weights[static_cast<size_t>(Landform::Vanilla)] += transferred;
    }
    sample.foothillFan *= 1 - extent;
}

} // namespace

double prevailingWindAngle(uint64_t seed) noexcept {
    return kTwoPi * noise::hashToUnit(static_cast<uint32_t>(salt(seed, 0xD201u)));
}

LandformSample sampleLandforms(
    int                   worldBlockX,
    int                   worldBlockZ,
    uint64_t              worldSeed,
    LandformConfig const& cfg,
    float                 horizontalScale,
    OverworldNoises3d const* noises
) noexcept {
    LandformSample out{};

    LandformWeights const pick{
        std::max(0.0f, cfg.vanillaWeight),
        std::max(0.0f, cfg.hillsWeight),
        std::max(0.0f, cfg.plateauWeight),
        std::max(0.0f, cfg.alpineWeight),
        std::max(0.0f, cfg.karstWeight),
        std::max(0.0f, cfg.basinWeight),
        std::max(0.0f, cfg.cuestaWeight),
        std::max(0.0f, cfg.foldedWeight),
        std::max(0.0f, cfg.volcanoWeight),
        std::max(0.0f, cfg.butteWeight),
        std::max(0.0f, cfg.riftWeight),
    };
    float total = 0.0f;
    for (float w : pick) {
        total += w;
    }

    double const scale = std::max(0.25, static_cast<double>(horizontalScale));
    double const cell  = std::max(256.0, static_cast<double>(cfg.provinceSize)) * scale;
    SoftVoronoi sv{};
    if (cfg.enabled && total > 1e-4f) {
        // 陆地大区额外的小尺度偏移，海岸与地貌子区仍使用各自的边界尺度。
        auto const [x, z] = noise::domainWarp2D(worldBlockX, worldBlockZ, salt(worldSeed, 0xA40u),
                                                1.0 / (cell * 0.15), cell * 0.03);
        sv = sampleSoftVoronoi(x, z, worldSeed, cell, cfg.blendWidth * scale);
    }
    if (sv.count == 0) {
        out.count                                     = 1;
        out.cells[0]                                  = {Landform::Vanilla, 1.0f, {}};
        out.weights[static_cast<size_t>(Landform::Vanilla)] = 1.0f;
        return out;
    }

    auto provincePick = pick;
    for (auto kind : {Landform::Alpine, Landform::Folded, Landform::Cuesta}) provincePick[static_cast<size_t>(kind)] = 0;
    float baseTotal = 0;
    for (float w : provincePick) baseTotal += w;
    if (baseTotal == 0) { provincePick = pick; baseTotal = total; }
    float const plainShare = provincePick[static_cast<size_t>(Landform::Vanilla)] / baseTotal;
    provincePick[static_cast<size_t>(Landform::Vanilla)] = 0;

    auto const belt = mountainBelt(worldBlockX / scale, worldBlockZ / scale, worldSeed, cfg);
    out.ridgeY = belt.ridgeY;
    out.summit = belt.summit;
    if (cfg.alpineWeight > 0) {
        out.belt = belt.profile;
        out.beltGorge = belt.gorge;
    }
    // 默认权重对应带内的自然宽度；同比缩放所有配置权重不改变地貌。
    std::optional<ProvinceClimate> localClimate;
    if (noises && sv.count > 1) {
        localClimate = sampleProvinceClimate(*noises, worldSeed, worldBlockX, worldBlockZ);
    }
    float provinceSum = 0.0f;
    for (size_t i = 0; i < sv.count; ++i) {
        SoftCell const& c = sv.cells[i];
        // 地质只取分区固定特征点的值，确保整个分区抽到同一地貌。
        auto traits = makeTraits(c.hash, worldSeed, cfg.cellVariation);
        if (noises) traits.climate = sampleProvinceClimate(*noises, worldSeed, c.px, c.pz);
        auto const& climate = traits.climate;
        float const aridity = climate ? climate->hotDry : aridityAt(c.px, c.pz, worldSeed);
        GeoContext const g = geoAt(c.px, c.pz, worldSeed, aridity);
        LandformWeights biased = provincePick;
        biased[static_cast<size_t>(Landform::Plateau)] *= noise::lerp(0.5f, 2.5f, g.aridity);
        biased[static_cast<size_t>(Landform::Butte)]   *= noise::lerp(0.2f, 3.0f, g.aridity);
        biased[static_cast<size_t>(Landform::Karst)]   *= noise::lerp(0.1f, 4.0f, g.limestone);
        biased[static_cast<size_t>(Landform::Volcano)] *= noise::lerp(0.1f, 6.0f, g.hotspot);
        if (climate) {
            biased[static_cast<size_t>(Landform::Cuesta)] *= noise::lerp(0.65f, 3.5f, climate->hotDry);
            biased[static_cast<size_t>(Landform::Alpine)] *= (1.0f + climate->cold) * (1.0f + climate->inlandRelief);
            biased[static_cast<size_t>(Landform::Karst)]  += pick[static_cast<size_t>(Landform::Karst)] * 3.0f * climate->wet;
            biased[static_cast<size_t>(Landform::Basin)]  *= 1.0f + 2.5f * climate->wet * (1.0f - 0.5f * climate->inlandRelief);
        }
        float biasedTotal = 0.0f;
        for (float w : biased) {
            biasedTotal += w;
        }
        Landform const kind = unit(c.hash, 0x6E15u) < plainShare ? Landform::Vanilla
                              : pickLandform(unit(c.hash, 0x7A11u), biased, biasedTotal);
        float const weight = c.weight * (localClimate ? climateBlendFactor(kind, *localClimate) : 1.0f);
        out.cells[i] = {kind, weight, traits,
                        (sv.x - c.px) / scale, (sv.z - c.pz) / scale};
        provinceSum += weight;
    }
    out.count = sv.count;
    LandformTraits beltTraits{};
    beltTraits.seed = salt(worldSeed, 0x6E16u);
    float baseMask = 1;
    auto addBelt = [&](Landform kind, float mask, float referenceWeight) {
        float const w = mask * pick[static_cast<size_t>(kind)] / referenceWeight;
        if (w > 0) {
            out.cells[out.count++] = {kind, w, beltTraits, belt.phase, belt.along, true};
            baseMask -= mask;
        }
        return w;
    };
    float beltSum = addBelt(Landform::Alpine, belt.core, 2.0f);
    beltSum += addBelt(Landform::Folded, belt.foreland * (1 - belt.cuesta), 1.0f);
    beltSum += addBelt(Landform::Cuesta, belt.foreland * belt.cuesta, 1.2f);
    float const hills = addBelt(Landform::Hills, belt.foothill, 3.0f);
    beltSum += hills;
    beltSum += addBelt(Landform::Basin, belt.basin, 1.0f);
    float const base = std::max(0.0f, baseMask) * (1.0f - 0.65f * (1.0f - baseMask)) * (total / 25.5f);
    float const sum = base + beltSum;
    out.foothillFan = belt.fan * hills / sum;
    size_t kept = 0;
    for (size_t i = 0; i < out.count; ++i) {
        auto contribution = out.cells[i];
        if (i < sv.count) contribution.weight *= base / provinceSum;
        if (contribution.weight <= 0) continue;
        contribution.weight /= sum;
        out.weights[static_cast<size_t>(contribution.kind)] += contribution.weight;
        out.cells[kept++] = contribution;
    }
    out.count = kept;
    if (noises && cfg.vanillaWeight > 0 && total > pick[static_cast<size_t>(Landform::Vanilla)]) {
        expandNativePlains(out, worldBlockX, worldBlockZ, *noises, worldSeed);
    }
    if (out.foothillFan > 0 && noises) {
        if (!localClimate) localClimate = sampleProvinceClimate(*noises, worldSeed, worldBlockX, worldBlockZ);
        out.foothillMoraine = out.foothillFan * localClimate->cold;
    }
    return out;
}

Landform dominantLandform(LandformWeights const& weights) noexcept {
    return static_cast<Landform>(std::max_element(weights.begin(), weights.end()) - weights.begin());
}

std::string_view landformName(Landform kind) noexcept {
    switch (kind) {
    case Landform::Vanilla:
        return "vanilla";
    case Landform::Hills:
        return "hills";
    case Landform::Plateau:
        return "plateau";
    case Landform::Alpine:
        return "alpine";
    case Landform::Karst:
        return "karst";
    case Landform::Basin:
        return "basin";
    case Landform::Cuesta:
        return "cuesta";
    case Landform::Folded:
        return "folded";
    case Landform::Volcano:
        return "volcano";
    case Landform::Butte:
        return "butte";
    case Landform::Rift:
        return "rift";
    case Landform::Count:
        break;
    }
    return "unknown";
}

} // namespace terra_reshape::worldgen
