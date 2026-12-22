#include "WorldGen/Overworld/Landforms.h"

#include "Core/Noise/Noise.h"
#include "WorldGen/Overworld/FeatureOutline.h"
#include <algorithm>
#include <cmath>

namespace terra_reshape::worldgen {

namespace {

constexpr double kTwoPi           = 6.283185307179586;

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

[[nodiscard]] inline uint64_t salt(uint64_t seed, uint64_t value) noexcept { return noise::deriveSeed(seed, value); }

[[nodiscard]] inline float unit(uint32_t h, uint32_t s) noexcept { return noise::hashToUnit(noise::rehash(h, s)); }

struct GeoContext {
    float aridity;
    float limestone;
    float hotspot;
};

[[nodiscard]] float aridityAt(double x, double z, uint64_t seed) noexcept {
    return noise::smootherstep(-0.2f, 0.4f, noise::fbm2D(x / 12000.0, z / 12000.0, salt(seed, 0x6E02), 2));
}

[[nodiscard]] GeoContext geoAt(double x, double z, uint64_t seed, float arid) noexcept {
    float const lime =
        noise::smootherstep(0.0f, 0.4f, noise::fbm2D(x / 6000.0, z / 6000.0, salt(seed, 0x6E03), 2));
    float const hot =
        noise::smootherstep(0.35f, 0.6f, noise::fbm2D(x / 15000.0, z / 15000.0, salt(seed, 0x6E04), 2));
    return {arid, lime * (1.0f - arid), hot};
}

struct Uv {
    double u;
    double v;
};

// 旋转到地貌主走向坐标系：u 垂直于走向，v 沿走向。
[[nodiscard]] inline Uv rotate(double x, double z, float angle) noexcept {
    double const c = std::cos(static_cast<double>(angle));
    double const s = std::sin(static_cast<double>(angle));
    return {x * c + z * s, -x * s + z * c};
}

struct MountainBelt {
    double phase, along;
    float core, foreland, foothill, basin, cuesta, fan, ridgeY, summit, gorge;
    BeltProfile profile;
};

MountainBelt mountainBelt(double x, double z, uint64_t seed) noexcept {
    uint32_t const h = static_cast<uint32_t>(salt(seed, 0x6E01));
    float const angle = unit(h, 1) * static_cast<float>(kTwoPi);
    auto const [u, v] = rotate(x, z, angle);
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
    float const axis = 1 - noise::smoothstep(20, 460, distance);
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
    float const ridgeY = 116 + 44 * shoulder + axis * (70 + 85 * peaks) + (1 - axis) * 64 * spur;
    float const summit = axis * peaks * span;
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
    float const gorge = span * (1 - noise::smootherstep(13, 110, std::abs(wall - 420 - 160 * peaks)))
                      * noise::smoothstep(-0.35f, 0.05f, lithology);
    BeltProfile profile{};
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

[[nodiscard]] LandformShape shapeHills(LandformTraits const& t, double wx, double wz, LandformConfig const& cfg) noexcept {
    LandformShape shape{};
    double const  L   = 420.0 * t.scale;
    float const   amp = cfg.hillsAmplitude * t.amplitude;
    switch (t.variant % 3u) {
    case 0: {
        // 宽缓长丘，带少量谷地；整体略微抬升。
        float const h     = noise::fbm2D(wx / L, wz / L, salt(t.seed, 0x1A0D10ull), 4, 2.0f, 0.5f);
        float const hf = 0.65f * h + 0.35f * std::sqrt(h * h + 0.004f);
        shape.offsetDelta = amp * (0.25f + 1.4f * hf);
        shape.rugged      = 0.15f;
        break;
    }
    case 1: {
        // 破碎丘陵：叠加脊状噪声，坡面更短更陡。
        float const base = noise::fbm2D(wx / L, wz / L, salt(t.seed, 0x1A0D10ull), 3, 2.0f, 0.5f);
        float const ridge =
            noise::ridged2D(wx / (L * 0.45), wz / (L * 0.45), salt(t.seed, 0x1A0D11ull), 3, 2.0f, 0.5f);
        shape.offsetDelta = amp * (0.15f + 0.8f * base + 0.9f * (ridge - 0.4f));
        shape.rugged      = 0.35f;
        shape.jagSignal   = 0.25f * ridge;
        break;
    }
    default: {
        // 鼓丘群：沿主走向拉长的椭圆丘成排出现。
        auto const [u, v] = rotate(wx, wz, t.angle);
        float const drum  = noise::smootherstep(
            0.05f,
            0.55f,
            noise::perlin2D(u / (L * 0.16), v / (L * 0.55), salt(t.seed, 0x1A0D12ull))
        );
        float const base =
            noise::fbm2D(wx / (L * 1.5), wz / (L * 1.5), salt(t.seed, 0x1A0D10ull), 2, 2.0f, 0.5f);
        shape.offsetDelta = amp * (0.15f + 0.5f * base + 0.9f * drum);
        shape.rugged      = 0.1f;
        shape.flatten     = 0.15f * (1.0f - drum);
        break;
    }
    }
    return shape;
}

[[nodiscard]] LandformShape
shapePlateau(LandformTraits const& t, double wx, double wz, LandformConfig const& cfg) noexcept {
    // 方山台地：陡峭崖壁围出平顶，阶梯在所有地貌的高度汇总后生成。
    // 变体 1 为破碎台地：方山更小更碎，夹杂孤立残丘。
    LandformShape shape{};
    double const  L     = 650.0 * t.scale;
    bool const    frag  = (t.variant % 2u) == 1u;
    double const  fL    = frag ? L * 0.5 : L;
    float const   field = noise::fbm2D(wx / fL, wz / fL, salt(t.seed, 0x1A0D20ull), 3, 2.0f, 0.5f);
    float const   mesa  = frag ? noise::smootherstep(0.04f, 0.14f, field) : noise::smootherstep(-0.06f, 0.10f, field);
    float const   variation =
        0.8f + 0.2f * noise::perlin2D(wx / (1400.0 * t.scale), wz / (1400.0 * t.scale), salt(t.seed, 0x1A0D21ull));
    shape.offsetDelta     = cfg.plateauHeight * t.amplitude * mesa * variation;
    shape.landmark        = mesa;
    shape.flatten         = 0.2f + 0.8f * mesa;
    shape.rugged          = 4.0f * mesa * (1.0f - mesa) * 0.6f;
    return shape;
}

[[nodiscard]] LandformShape shapeAlpine(LandformTraits const& t, double wx, double wz, LandformConfig const& cfg) noexcept {
    // 次脊沿主脊侧翼分出，又在鞍部并回；山体包络决定各段峰高。
    LandformShape shape{};
    double const  s     = t.scale;
    float const   H     = cfg.alpineHeight * t.amplitude;
    auto const [ax, az] = noise::domainWarp2D(wx, wz, salt(t.seed, 0x1A0D30ull), 1.0 / (700.0 * s), 160.0 * s);
    float const massif  = noise::smootherstep(
        -0.25f,
        0.35f,
        noise::fbm2D(wx / (1500.0 * s), wz / (1500.0 * s), salt(t.seed, 0x1A0D33ull), 2, 2.0f, 0.5f)
    );
    float const jagNoise = noise::perlin2D(wx / 240.0, wz / 240.0, salt(t.seed, 0x1A0D34ull));

    auto const sharpRidge = [&]() {
        auto const [u, v] = rotate(ax / s, az / s, t.angle);
        return noise::erosionRidges2D(u / 510.0, v / 950.0, salt(t.seed, 0x1A0D31ull), 4);
    };

    switch (t.variant % 3u) {
    case 0: {
        // 年轻褶皱山：尖锐分叉脊线。
        float const summit = std::pow(noise::clamp01(sharpRidge() * (0.5f + 0.5f * massif)), 1.7f);
        shape.landmark = noise::smoothstep(0.22f, 0.62f, summit);
        shape.offsetDelta  = 1.15f * H * (summit + 0.25f * massif);
        shape.rugged       = noise::clamp01(summit * 1.2f);
        shape.jagSignal    = summit * (0.5f + 0.5f * jagNoise);
        break;
    }
    case 1: {
        // 老年山地：圆缓山体，峰顶浑圆，崎岖度低。
        float const dome =
            noise::fbm2D(ax / (1100.0 * s), az / (1100.0 * s), salt(t.seed, 0x1A0D35ull), 4, 2.0f, 0.45f);
        float const body = noise::smootherstep(-0.15f, 0.45f, dome);
        float const summit =
            body * (0.75f + 0.25f * noise::ridged2D(ax / (500.0 * s), az / (500.0 * s), salt(t.seed, 0x1A0D37ull), 2));
        shape.landmark = noise::smoothstep(0.45f, 0.90f, summit);
        shape.offsetDelta = H * 0.75f * (summit + 0.2f * massif);
        shape.rugged      = 0.6f * summit;
        shape.jagSignal   = 0.15f * summit;
        break;
    }
    default: {
        // 切割山地：脊线被深谷网切开，形成独立峰群与 U 形谷。
        float const valley = 1.0f
                           - noise::smootherstep(
                                 0.025f,
                                 0.09f,
                                 std::abs(noise::fbm2D(
                                     wx / (520.0 * s),
                                     wz / (520.0 * s),
                                     salt(t.seed, 0x1A0D36ull),
                                     3,
                                     2.0f,
                                     0.45f
                                 ))
                             );
        float const summit = noise::clamp01(sharpRidge() * (0.55f + 0.45f * massif)) * (1.0f - 0.65f * valley);
        shape.landmark = noise::smoothstep(0.35f, 0.75f, summit);
        shape.offsetDelta  = H * (summit + 0.3f * massif * (1.0f - 0.5f * valley));
        shape.rugged       = noise::clamp01(summit * 1.3f);
        shape.jagSignal    = noise::clamp01(summit * (0.6f + 0.6f * jagNoise));
        break;
    }
    }
    return shape;
}

Uv featureCoords(LandformTraits const& t, double x, double z, double spacing) noexcept {
    auto const [u, v] = rotate(x / spacing, z / spacing, t.angle);
    auto const [a, b] = noise::domainWarp2D(u * 1.25, v * 0.72, salt(t.seed, 0xAD51), 0.34, 0.86);
    return {a, b};
}

float clusterKeep(double x, double z, uint64_t seed) noexcept {
    float const cluster = noise::smoothstep(-0.21f, 0.23f, noise::perlin2D(x / 3.3, z / 5.8, seed));
    return noise::lerp(0.13f, 0.88f, cluster);
}

[[nodiscard]] LandformShape
shapeKarst(LandformTraits const& t, double wx, double wz, float presence, LandformConfig const& cfg) noexcept {
    bool const cones = (t.variant % 2u) == 1u;
    double const spacing = std::clamp(cfg.karstSpacing, 32, 200) * t.scale;
    auto const [x, z] = featureCoords(t, wx, wz, spacing);
    auto const sites = salt(t.seed, 0x1A0D40u);
    int const cx = static_cast<int>(std::floor(x)), cz = static_cast<int>(std::floor(z));
    float nearest = 1.5f, second = 1.5f, tower = 0.0f;
    for (int dz = -1; dz <= 1; ++dz) for (int dx = -1; dx <= 1; ++dx) {
        auto const h = noise::cellHash2D(cx + dx, cz + dz, sites);
        double const px = cx + dx + unit(h, 1), pz = cz + dz + unit(h, 2);
        if (unit(h, 3) >= clusterKeep(px, pz, salt(sites, 1))) continue;
        float const d = static_cast<float>(std::hypot(x - px, z - pz));
        if (d < nearest) { second = nearest; nearest = d; } else second = std::min(second, d);
        float const r = noise::lerp(0.18f, 0.70f, unit(h, 4));
        float const flank = cones ? std::pow(1 - noise::smoothstep(0, r, d), 1.6f)
                                  : 1 - noise::smootherstep(0.2f * r, r, d);
        tower = std::max(tower, flank * noise::lerp(0.55f, 1.45f, unit(h, 5)));
    }
    auto const dolines = noise::worley2D(x / 4.7, z / 4.7, salt(t.seed, 0x1A0D42u));
    float const hollow = 1 - noise::smootherstep(0.13f, 0.61f, dolines.f1);
    // F2 小意味着两峰都近，岩座在两峰之间抬成鞍部。大尺度洼地切穿部分鞍部。
    float const saddle = (1 - noise::smootherstep(0.48f, 0.97f, second)) * (1 - 0.85f * hollow);
    float const amp = cfg.karstHeight * t.amplitude * presence;
    LandformShape shape{};
    shape.offsetDelta = amp * ((cones ? 0.47f : 0.28f) * saddle - 0.23f * hollow);
    shape.featureDelta = amp * tower * (0.95f - 0.48f * hollow);
    shape.rugged = presence * (0.6f * tower + 0.18f * saddle);
    shape.flatten = presence * hollow * (1 - tower) * 0.45f;
    return shape;
}

[[nodiscard]] LandformShape shapeBasin(LandformTraits const& t, double wx, double wz, LandformConfig const& cfg) noexcept {
    // 内陆盆地：中心下沉，低于海平面处自动积水成湖；边缘有一圈缓坡外缘。变体 1 为多个小盆地相连。
    LandformShape shape{};
    double const  L     = ((t.variant % 2u) == 1u ? 480.0 : 850.0) * t.scale;
    float const   depth = cfg.basinDepth * t.amplitude;
    float const   b =
        noise::smootherstep(-0.15f, 0.30f, noise::fbm2D(wx / L, wz / L, salt(t.seed, 0x1A0D50ull), 3, 2.0f, 0.5f));
    float const rim   = 4.0f * b * (1.0f - b);
    float const dry = t.climate ? t.climate->hotDry : aridityAt(wx, wz, t.seed);
    float const floor = noise::smoothstep(0.65f, 0.96f, b);
    float const shoreSteps = 0.5f * (noise::smoothstep(0.28f, 0.37f, b) + noise::smoothstep(0.58f, 0.66f, b));
    auto const [u, v] = rotate(wx / t.scale, wz / t.scale, t.angle);
    float const knob = noise::smoothstep(0.20f, 0.48f, noise::perlin2D(u / 105.0, v / 140.0, salt(t.seed, 0xD150)));
    float const flat = floor * dry * (1.0f - knob);
    float const wind = noise::perlin2D(u / 22.0, v / 138.0, salt(t.seed, 0xD151));
    float const yardang = noise::smoothstep(0.15f, 0.4f, wind);
    float const wash = 1.0f - noise::smoothstep(0.025f, 0.11f, std::abs(noise::fbm2D(u / 210.0, v / 145.0, salt(t.seed, 0xD152), 2)));
    shape.deposits.playa = flat * (1.0f - yardang);
    shape.deposits.wash = flat * wash;
    shape.offsetDelta = -depth * b + depth * 0.3f * rim
                      + 0.008f * noise::perlin2D(wx / 120.0, wz / 120.0, salt(t.seed, 0x1A0D51ull));
    shape.offsetDelta += depth * (0.32f * (b - shoreSteps) + floor * knob * 1.2f
                                 + flat * (0.55f + 0.38f * yardang - 0.16f * wash));
    shape.landmark = floor * (1.0f - knob);
    shape.flatten = b * (0.6f + 0.35f * flat);
    return shape;
}

struct StrataCoords {
    double across, along;
    float exposure;
};

StrataCoords strataCoords(LandformTraits const& t, double x, double z) noexcept {
    auto const broad = noise::domainWarp2D(x, z, salt(t.seed, 0x1A0D60u), 1 / (1280 * t.scale), 490 * t.scale);
    auto const fine = noise::domainWarp2D(broad.first, broad.second, salt(t.seed, 0x1A0D65u),
                                           1 / (330 * t.scale), 79 * t.scale);
    auto const [u, v] = rotate(fine.first, fine.second, t.angle);
    float const fault = noise::perlin2D(u / (820 * t.scale), v / (990 * t.scale), salt(t.seed, 0x1A0D67u));
    return {u, v, noise::smootherstep(-0.31f, 0.09f, fault)};
}

[[nodiscard]] LandformShape shapeCuesta(LandformTraits const& t, double wx, double wz, LandformConfig const& cfg) noexcept {
    // 单面山：沿倾向缓缓抬升的倾斜岩层面，末端以陡崖断开，再起下一级；多级陡崖平行排列。
    LandformShape shape{};
    auto const [u, v, exposure] = strataCoords(t, wx, wz);
    bool const hogback = (t.variant % 2u) == 1u;
    double const lambda = (hogback ? 165.0 : 300.0) * t.scale;
    double const tt = u / lambda;
    double const    k      = std::floor(tt);
    float const     f      = static_cast<float>(tt - k);
    float const kScarp = hogback ? 0.60f : 0.83f;
    // f 从 0 到 kScarp 为缓倾的岩层面，kScarp 到 1 为陡崖；f = 0 与 f = 1 处高度都为 0，跨级连续。
    float const h = f < kScarp ? std::pow(f / kScarp, hogback ? 3.1f : 1.3f)
                               : 1.0f - noise::smootherstep(kScarp, hogback ? 0.82f : 0.93f, f);
    float const apron = noise::smoothstep(kScarp, hogback ? 0.8f : 0.91f, f)
                      * (1.0f - noise::smoothstep(hogback ? 0.8f : 0.91f, 1.0f, f));
    auto const  level = static_cast<int32_t>(k);
    float const layer = 0.6f + 0.4f * noise::hashToUnit(noise::cellHash2D(level, 0, salt(t.seed, 0x1A0D61ull)));
    float const strike =
        0.7f
        + 0.3f * noise::perlin2D(v / (900.0 * t.scale), static_cast<double>(level) * 1.37, salt(t.seed, 0x1A0D62ull));
    float const amp   = cfg.cuestaHeight * t.amplitude;
    shape.offsetDelta = amp * (h + 0.23f * apron) * layer * strike * exposure + 0.02f * t.amplitude;
    shape.talus = apron * exposure;
    float const c     = noise::smootherstep(kScarp - 0.04f, 1.0f, f);
    shape.rugged      = exposure * 0.8f * 4.0f * c * (1.0f - c);
    shape.flatten     = 0.3f * (1.0f - c);
    return shape;
}

[[nodiscard]] LandformShape shapeFolded(LandformTraits const& t, double wx, double wz, LandformConfig const& cfg) noexcept {
    // 平行岭谷：褶皱形成一排排平行长岭，沿走向起伏、倾伏；变体 0 窄岭宽谷，变体 1 宽缓背斜。
    LandformShape shape{};
    auto const [u, v, exposure] = strataCoords(t, wx, wz);
    double const s = t.scale;
    double const tt = u / (220.0 * s);
    float const  wave  = 0.5f + 0.5f * static_cast<float>(std::cos(kTwoPi * tt));
    float const  ridge = (t.variant % 2u) == 0u ? wave * wave * wave : std::pow(wave, 1.6f);
    float const  along = noise::smootherstep(
        -0.3f,
        0.3f,
        noise::perlin2D(u / (650.0 * s), v / (1200.0 * s), salt(t.seed, 0x1A0D66ull))
    );
    float const amp   = cfg.foldedHeight * t.amplitude;
    shape.offsetDelta = amp * exposure * ridge * (0.3f + 0.7f * along) + 0.03f * t.amplitude;
    shape.rugged      = 0.5f * ridge * exposure;
    shape.jagSignal   = 0.3f * ridge * along * exposure;
    shape.foldDip = 18.0f * exposure * (2 * wave - 1);
    shape.flatten     = 0.25f * (1.0f - ridge);
    return shape;
}

// 河网和坡度估算会反复访问同一火山，子区只在火山中心查询一次。
uint32_t volcanoVariant(LandformTraits const& t, uint32_t vent, double px, double pz) noexcept {
    struct Entry {
        uint64_t seed{};
        double x{}, z{};
        uint32_t variant{}, province{};
        bool valid{};
    };
    thread_local std::array<Entry, 32> cache{};
    auto& e = cache[vent % cache.size()];
    if (!e.valid || e.seed != t.seed || e.x != px || e.z != pz || e.province != t.variant) {
        auto const subs = sampleSoftVoronoi(px, pz, salt(t.seed, 0x5A8E), 450.0, 120.0);
        auto const& sub = *std::max_element(subs.cells.begin(), subs.cells.begin() + subs.count,
            [](SoftCell const& a, SoftCell const& b) { return a.weight < b.weight; });
        e = {t.seed, px, pz, (t.variant + noise::rehash(sub.hash, 0xB2u)) % 3u, t.variant, true};
    }
    return e.variant;
}

[[nodiscard]] LandformShape
shapeVolcano(LandformTraits const& t, double wx, double wz, float presence, LandformConfig const& cfg) noexcept {
    // 在火山中心选择子区类型，避免同一座火山在子区边界被切成两种剖面。
    // 山麓最远仍在一个格距内，3x3 邻域即可覆盖。
    LandformShape  shape{};
    double const   spacing = static_cast<double>(std::clamp(cfg.volcanoSpacing, 300, 3000)) * t.scale;
    auto const [gx, gz] = featureCoords(t, wx, wz, spacing);
    int32_t const  cx      = static_cast<int32_t>(std::floor(gx));
    int32_t const  cz      = static_cast<int32_t>(std::floor(gz));
    uint64_t const seedPts = salt(t.seed, 0x1A0D70ull);
    float          cone    = 0.0f;
    float          volc    = 0.0f;
    float          crater  = 0.0f;
    auto const     profile = [](float x) { return std::pow(1.0f - x, 1.5f); };
    for (int ox = -1; ox <= 1; ++ox) {
        for (int oz = -1; oz <= 1; ++oz) {
            uint32_t const h = noise::cellHash2D(cx + ox, cz + oz, seedPts);
            double const px = static_cast<double>(cx + ox) + 0.5 + (noise::hashToUnit(h) - 0.5f) * 0.96;
            double const pz = static_cast<double>(cz + oz) + 0.5 + (unit(h, 4u) - 0.5f) * 0.96;
            if (unit(h, 1u) >= clusterKeep(px, pz, salt(seedPts, 1))) continue;
            float const R = 0.16f + 0.24f * unit(h, 2u);
            double const dx = gx - px, dz = gz - pz;
            float const reach = static_cast<float>(std::hypot(dx, dz) / R);
            if (reach >= 2.45f) continue;
            auto const variant = volcanoVariant(t, h, px * spacing, pz * spacing);
            if (variant == 2u) {
                for (uint32_t j = 0; j < 5; ++j) {
                    uint32_t const plug = noise::rehash(h, 20 + j);
                    float const radius = R * (0.10f + 0.12f * unit(plug, 1));
                    float const d = outlineDistance(dx - R * (unit(plug, 2) - 0.5f),
                        dz - R * (unit(plug, 3) - 0.5f), radius, 0.73 * radius, plug, 0.40f);
                    float const body = 1.0f - noise::smoothstep(0.52f, 1.0f, d);
                    float const value = body * (0.28f + 0.45f * unit(plug, 4)) * (1.0f - 0.22f * d);
                    if (value > cone) { cone = value; crater = 0.0f; shape.deposits.lavaFlow = 0.0f; }
                    volc = std::max(volc, body);
                }
                continue;
            }
            bool const shield = variant == 1u;
            float const radius = shield ? R * 1.54f : R;
            float const flank = outlineDistance(dx, dz, radius * 1.15, radius * 0.89, h, 0.38f, 1.30f);
            if (flank >= 1.30f) continue;
            // 外坡沉积沿火山本身的轮廓扩散，流道与火口在下方单独扣除。
            float const fringe = 1 - noise::smootherstep(2.12f, 2.45f, reach);
            float const ash = noise::smoothstep(0.48f, 0.78f, flank) * (1 - noise::smoothstep(0.88f, 1.12f, flank));
            float const soil = noise::smoothstep(0.86f, 1.08f, flank) * (1 - noise::smoothstep(1.16f, 1.30f, flank));
            shape.deposits.ash = std::max(shape.deposits.ash, ash * fringe);
            shape.deposits.volcanicSoil = std::max(shape.deposits.volcanicSoil, soil * fringe);
            bool const  caldera = !shield && unit(h, 5u) < 0.3f;
            float const c       = caldera ? 0.30f + 0.10f * unit(h, 6u) : 0.10f + 0.08f * unit(h, 6u);
            float d = flank;
            if (flank < 2.4f * c) {
                // 火口有自己的中心和走向，越过口缘后逐渐接回山腰。
                double const vent = radius * c;
                float const lip = outlineDistance(
                    dx - vent * 0.55 * (unit(h, 7u) - 0.5f), dz - vent * 0.55 * (unit(h, 8u) - 0.5f),
                    vent * 1.10, vent * 0.85, noise::rehash(h, 9u), 0.28f, 4.0f
                );
                d = noise::clamp01(noise::lerp(lip * c, flank, noise::smoothstep(1.3f, 2.4f, flank / c)));
            }
            float const depth   = caldera ? 0.45f : 0.30f;
            float const rim     = profile(c);
            float const hgt =
                d >= c ? profile(std::min(1.0f, d))
                       : rim * (1.0f - depth * (1.0f - noise::smootherstep(caldera ? 0.6f : 0.0f, 1.0f, d / c)));
            auto const [across, along] = rotate(dx / radius, dz / radius, t.angle);
            float const fissure = 1.0f - noise::smoothstep(0.02f, 0.10f, static_cast<float>(std::abs(
                across - 0.12 * std::sin(5.0 * along))));
            float const bench = (1.0f - noise::smoothstep(0.60f, 0.68f, d)) * noise::smoothstep(0.23f, 0.35f, d);
            double const azimuth = std::atan2(dz, dx);
            float const side = static_cast<float>(std::abs(std::sin(3 * azimuth + unit(h, 10) * kTwoPi
                                                       + flank + 0.35 * std::sin(7 * flank))));
            float const flow = noise::smoothstep(c, c + 0.14f, d) * (1 - noise::smoothstep(1.04f, 1.30f, flank))
                             * std::max(shield ? fissure : 0.0f, 1 - noise::smoothstep(0.09f, 0.42f, side));
            float const terraces = (1 - noise::smoothstep(0.49f, 0.55f, flank))
                                 + (1 - noise::smoothstep(0.76f, 0.81f, flank))
                                 + (1 - noise::smoothstep(1.05f, 1.11f, flank));
            float satellites = 0;
            for (uint32_t j = 0; j < 3; ++j) {
                uint32_t const vent = noise::rehash(h, 40 + j);
                double const bearing = kTwoPi * (unit(h, 12) + (j + 0.55 * unit(vent, 1)) / 3);
                double const orbit = radius * (0.53 + 0.31 * unit(vent, 2));
                float const r = static_cast<float>(std::hypot(dx - orbit * std::cos(bearing), dz - orbit * std::sin(bearing))
                                                   / (radius * (0.14 + 0.14 * unit(vent, 3))));
                satellites = std::max(satellites, std::max(0.0f, 1 - r) * (0.16f + 0.21f * unit(vent, 4)));
            }
            float columns = 0;
            if (flow > 0) {
                auto const rock = noise::worley2D(wx / 17, wz / 17, salt(t.seed, 0xD346u));
                columns = noise::smoothstep(0.025f, 0.22f, rock.edge());
            }
            float const outer = 1 - noise::smoothstep(1.04f, 1.30f, flank);
            float const value = ((shield ? 0.49f * hgt + 0.055f * bench + 0.065f * fissure * std::max(0.0f, 1 - d) : hgt)
                                 + satellites * outer + flow * (0.035f + 0.048f * terraces + 0.024f * columns))
                              * (0.50f + 0.85f * unit(h, 3u)) * fringe;
            if (value > cone) {
                cone   = value;
                crater = d < c ? 1.0f - d / c : 0.0f;
                shape.deposits.lavaFlow = flow * fringe;
            }
            float const coverage = std::max({flow, satellites * outer * 2.5f, 1 - noise::smootherstep(0.75f, 1.0f, flank)});
            volc = std::max(volc, coverage * fringe);
        }
    }
    float const amp   = cfg.volcanoHeight * t.amplitude;
    shape.offsetDelta = 0.015f * presence;
    shape.featureDelta = presence * amp * cone;
    shape.rugged      = presence * 0.35f * volc;
    shape.flatten     = 0.3f * (1.0f - volc) * presence;
    shape.volcanic    = presence * volc;
    shape.crater      = presence * crater;
    float const shoulder = presence * (1 - shape.deposits.lavaFlow) * (1 - noise::smoothstep(0.16f, 0.38f, cone));
    shape.deposits.ash *= shoulder;
    shape.deposits.volcanicSoil *= shoulder * (1 - volc);
    shape.deposits.lavaFlow *= presence;
    return shape;
}

[[nodiscard]] LandformShape
shapeButte(LandformTraits const& t, double wx, double wz, float presence, LandformConfig const& cfg) noexcept {
    // 孤丘：平原上散落的孤立高地。变体 0 为平顶陡壁的方山残丘，变体 1 为圆顶岛山（inselberg）。
    LandformShape  shape{};
    bool const     mesa    = (t.variant % 2u) == 0u;
    double const   spacing = static_cast<double>(std::clamp(cfg.butteSpacing, 80, 800)) * t.scale;
    auto const [gx, gz] = featureCoords(t, wx, wz, spacing);
    int32_t const  cx      = static_cast<int32_t>(std::floor(gx));
    int32_t const  cz      = static_cast<int32_t>(std::floor(gz));
    uint64_t const seedPts     = salt(t.seed, 0x1A0D80ull);
    uint64_t const seedCluster = salt(t.seed, 0x1A0D81ull);
    float          tower       = 0.0f;
    float          side        = 0.0f;
    for (int ox = -1; ox <= 1; ++ox) {
        for (int oz = -1; oz <= 1; ++oz) {
            uint32_t const h  = noise::cellHash2D(cx + ox, cz + oz, seedPts);
            double const   px = static_cast<double>(cx + ox) + 0.5 + (noise::hashToUnit(h) - 0.5f) * 0.96;
            double const   pz = static_cast<double>(cz + oz) + 0.5 + (unit(h, 4u) - 0.5f) * 0.96;
            if (unit(h, 1u) >= clusterKeep(px, pz, seedCluster)) continue;
            float const R = 0.12f + 0.28f * unit(h, 2u);
            float const d = outlineDistance(gx - px, gz - pz, R * 1.23, R * 0.78, h, mesa ? 0.43f : 0.32f, 1.55f);
            // 从崖壁外缘向平地堆积，圆顶孤丘的落石带较弱。
            float const apron = noise::smoothstep(0.80f, 1.02f, d) * (1.0f - noise::smoothstep(1.02f, 1.55f, d));
            shape.talus = std::max(shape.talus, apron * presence * (mesa ? 1.0f : 0.48f));
            if (d >= 1.0f) {
                continue;
            }
            float const s = mesa ? (1.0f - noise::smootherstep(0.7f, 1.0f, d)) * (0.97f + 0.03f * (1.0f - d * d))
                                 : std::pow(1.0f - d * d, 0.6f) * (1.0f - noise::smoothstep(0.78f, 1.0f, d));
            tower = std::max(tower, s * (0.55f + 0.65f * unit(h, 3u)));
            side  = std::max(side, s);
        }
    }
    float const plain = -0.01f + 0.012f * noise::perlin2D(wx / 110.0, wz / 110.0, salt(t.seed, 0x1A0D82ull));
    shape.offsetDelta = plain * presence;
    shape.featureDelta = presence * cfg.butteHeight * t.amplitude * tower;
    shape.rugged      = presence * (mesa ? 0.8f * 4.0f * side * (1.0f - side) : 0.4f * side);
    shape.flatten     = presence * (0.35f * (1.0f - side)
                      + (mesa ? 0.4f * noise::smootherstep(0.85f, 1.0f, side) : 0.0f));
    return shape;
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

    auto const belt = mountainBelt(worldBlockX, worldBlockZ, worldSeed);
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

namespace {


[[nodiscard]] Subform pickSubform(
    Landform kind, SoftCell const& sub, std::optional<ProvinceClimate> const& climate, uint64_t worldSeed, double scale
) noexcept {
    float const roll = unit(sub.hash, 0xD10u);
    float const moraineChance = climate ? 0.65f * climate->cold : 0.30f;
    switch (kind) {
    case Landform::Karst:
        if (roll < (climate ? 0.24f + 0.24f * climate->wet : 0.24f)) return Subform::Sinkholes;
        break;
    case Landform::Alpine:
        if (unit(sub.hash, 0xB1u) < 0.12f) return roll < moraineChance ? Subform::Moraine : Subform::Ordinary;
        if (roll < (climate ? 0.60f * climate->cold : 0.20f)) return Subform::GlacialValley;
        break;
    case Landform::Plateau:
        if (roll < 0.05f) return Subform::Tepui;
        if (climate) {
            if (roll < 0.05f + 0.75f * climate->hotDry) return Subform::Badlands;
        } else if (roll < 0.45f && aridityAt(sub.px * scale, sub.pz * scale, worldSeed) >= 0.70f) {
            return Subform::Badlands;
        }
        break;
    case Landform::Hills:
        if (unit(sub.hash, 0xB1u) < 0.12f && roll < moraineChance) return Subform::Moraine;
        break;
    case Landform::Basin:
        if (roll < moraineChance) return Subform::Moraine;
        break;
    default:
        break;
    }
    return Subform::Ordinary;
}

// 共享抖动格点。天坑壁陡、底平，冰碛洼地间距更小、岸坡更缓。
[[nodiscard]] LandformShape shapePits(
    LandformTraits const& t, double x, double z, LandformConfig const& cfg, bool moraine
) noexcept {
    double const spacing = t.scale * (moraine ? 64.0 : 1.3 * std::clamp(cfg.karstSpacing, 32, 200));
    double const gx = x / spacing, gz = z / spacing;
    auto const cx = static_cast<int32_t>(std::floor(gx)), cz = static_cast<int32_t>(std::floor(gz));
    uint64_t const seed = salt(t.seed, moraine ? 0xD101u : 0xD102u);
    float depth = 0.0f, floorMask = 0.0f;
    for (int dx = -1; dx <= 1; ++dx) {
        for (int dz = -1; dz <= 1; ++dz) {
            uint32_t const h = noise::cellHash2D(cx + dx, cz + dz, seed);
            double const px = cx + dx + 0.2 + 0.6 * unit(h, 1u);
            double const pz = cz + dz + 0.2 + 0.6 * unit(h, 2u);
            float const radius = 0.23f + 0.22f * unit(h, 3u);
            float const d = outlineDistance(
                gx - px, gz - pz, radius * (moraine ? 1.30 : 1.10), radius * (moraine ? 0.74 : 0.90),
                h, moraine ? 0.31f : 0.46f
            );
            float const pit = 1.0f - noise::smootherstep(moraine ? 0.25f : 0.69f, 1.0f, d);
            depth = std::max(depth, pit * (0.65f + 0.35f * unit(h, 4u)));
            floorMask = std::max(floorMask, pit);
        }
    }
    LandformShape shape{};
    if (moraine) {
        shape = shapeBasin(t, x, z, cfg);
        shape.offsetDelta -= cfg.basinDepth * t.amplitude * 1.45f * depth;
    } else {
        shape.offsetDelta = -cfg.karstHeight * t.amplitude * depth;
        shape.sinkholeFloor = floorMask;
    }
    shape.flatten = std::max(shape.flatten, floorMask);
    return shape;
}

[[nodiscard]] LandformShape shapeGlacialValley(
    LandformTraits const& t, Uv local, LandformConfig const& cfg, LandformShape shape
) noexcept {
    double const u = local.u / t.scale, v = local.v / t.scale;
    // 谷头位于子区中心，向负 v 收成半圆冰斗，向正 v 延伸为宽底 U 谷。
    double const bend = noise::fbm2D(u / 440.0, v / 620.0, salt(t.seed, 0xD103u), 3);
    float const width = 100.0f + 62.0f * noise::smoothstep(0, 185, static_cast<float>(v));
    float const cross = static_cast<float>(std::abs((u + 85.0 * bend) / width));
    float const d = static_cast<float>(std::hypot(cross, std::min(0.0, v) / 112.0));
    float const valley = 1.0f - noise::smootherstep(0.38f, 1.05f, d);
    float const descent = noise::smoothstep(0.0f, 300.0f, static_cast<float>(v));
    float const amp = cfg.alpineHeight * t.amplitude;
    float const floor = std::min(shape.offsetDelta * 0.68f, amp * (0.44f - 0.20f * descent));
    float const levee = (1.0f - noise::smoothstep(0.035f, 0.19f, std::abs(d - 0.64f)))
                      * noise::smoothstep(-60.0f, 40.0f, static_cast<float>(v));
    shape.offsetDelta = noise::lerp(shape.offsetDelta, floor, valley) + amp * 0.075f * levee;
    shape.landmark *= 1.0f - valley;
    shape.rugged *= 1.0f - valley;
    shape.jagSignal *= 1.0f - valley;
    shape.flatten = noise::lerp(shape.flatten, 1.0f, valley);
    float const along = static_cast<float>(v);
    float const tongueEnd = 99.0f - 45.0f * cross * cross;
    float const outlet = along - tongueEnd;
    float const arc = (1.0f - noise::smoothstep(4.0f, 18.0f, std::abs(outlet)))
                    * (1.0f - noise::smoothstep(0.68f, 0.98f, cross));
    float const run = noise::smoothstep(-6.0f, 108.0f, outlet);
    float const spread = 0.18f + 0.72f * run;
    float const fan = noise::smoothstep(-12.0f, 8.0f, outlet) * (1.0f - noise::smoothstep(96.0f, 166.0f, outlet))
                    * (1.0f - noise::smoothstep(0.65f * spread, spread, cross));
    float const split = static_cast<float>(std::abs(std::sin(outlet / 32.0))) * spread * 0.54f;
    float const branch = 1.0f - noise::smoothstep(0.035f, 0.125f, std::abs(cross - split));
    shape.deposits.fan = fan;
    shape.deposits.braid = fan * branch;
    shape.moraine = std::max(levee, arc);
    shape.offsetDelta += amp * (0.085f * arc * noise::smoothstep(0.05f, 0.16f, cross)
                              + fan * (0.055f * (1.0f - run) - 0.037f * branch));
    shape.glacier = (1.0f - noise::smootherstep(0.28f, 0.63f, d)) * (1.0f - noise::smoothstep(-28.0f, 0.0f, outlet));
    if (shape.glacier > 0) {
        auto const ice = noise::worley2D(u / 63.0 + bend, v / 27.0, salt(t.seed, 0xD109u));
        float const crack = (1 - noise::smoothstep(0.02f, 0.20f, ice.edge())) * shape.glacier;
        shape.offsetDelta -= 0.045f * amp * crack;
        shape.crevasse = crack;
    }
    return shape;
}

[[nodiscard]] LandformShape shapeTepui(LandformTraits const& t, Uv local, uint32_t h) noexcept {
    double const edge = 1.0 + 0.10 * noise::fbm2D(local.u / 95.0, local.v / 95.0, salt(t.seed, 0xD104u), 2);
    float const r = static_cast<float>(std::hypot(local.u / 148.0, local.v / 112.0) / (edge * t.scale));
    float const top = 1.0f - noise::smootherstep(0.94f, 1.0f, r);
    LandformShape shape{};
    shape.offsetDelta = top * noise::lerp(80.0f, 120.0f, unit(h, 6u)) / 128.0f;
    shape.landmark = top;
    shape.flatten = top;
    shape.rugged = 4.0f * top * (1.0f - top);
    shape.tepuiRim = 1.0f - noise::smoothstep(0.035f, 0.18f, std::abs(r - 0.97f));
    return shape;
}

[[nodiscard]] LandformShape shapeBadlands(
    LandformTraits const& t, double x, double z, float horizontalScale, LandformConfig const& cfg
) noexcept {
    LandformShape shape = shapePlateau(t, x, z, cfg);
    double const scale = 230.0 * t.scale;
    float const main = 1.0f - noise::ridged2D(x / scale, z / scale, salt(t.seed, 0xD105u), 2);
    if (main >= 0.75f) return shape;

    // 从侵蚀前的台地高度估计坡度，每个差分跨越约 8 个世界方块。
    double const step = 8.0 / horizontalScale;
    float const dx = shapePlateau(t, x + step, z, cfg).offsetDelta - shape.offsetDelta;
    float const dz = shapePlateau(t, x, z + step, cfg).offsetDelta - shape.offsetDelta;
    float const slope = noise::smoothstep(0.08f, 0.8f, std::hypot(dx, dz) * (128.0f / 8.0f));
    float const branch = 1.0f - noise::ridged2D(x / (scale * 0.38), z / (scale * 0.38), salt(t.seed, 0xD106u), 3);
    float const channel = 1.0f - noise::smootherstep(0.04f, 0.30f, main);
    float const tributary = (1.0f - noise::smootherstep(0.40f, 0.75f, main))
                          * (1.0f - noise::smootherstep(0.06f, noise::lerp(0.20f, 0.38f, slope), branch));
    float const branchDepth = noise::lerp(0.35f, 0.90f, slope);
    float const cut = std::max(channel, branchDepth * tributary);
    shape.landmark *= 1.0f - cut;
    shape.offsetDelta -= cfg.plateauHeight * t.amplitude * cut;
    shape.gullyWall = 4.0f * std::max(channel * (1.0f - channel), branchDepth * tributary * (1.0f - tributary));
    return shape;
}

[[nodiscard]] LandformShape shapeRift(
    LandformCell const& cell, LandformTraits const& t, double x, double z, float presence, LandformConfig const& cfg
) noexcept {
    auto const [u, v] = rotate(cell.localX, cell.localZ, t.angle);
    float const width = 100.0f * t.scale;
    float const bend = 0.4f * width * noise::perlin2D(v / 510.0, 0.0, salt(t.seed, 0xD107u));
    float const side = static_cast<float>((u + bend) / width);
    float const fault = noise::perlin2D(v / (width * 3.2), side < 0.0f ? 3.7 : 8.3, salt(t.seed, 0xD10Au));
    float const r = std::abs(side) / (1.0f + 0.24f * fault);
    float const inner = noise::smootherstep(0.60f, 0.82f, r);
    float const outer = noise::smootherstep(1.02f, 1.28f, r);
    float const shoulder = 1.0f - noise::smootherstep(1.36f, 2.50f, r);
    float const floor = 1.0f - inner;
    LandformShape shape{};
    shape.offsetDelta = presence * t.amplitude * shoulder
                      * (-0.27f + 0.15f * inner + (0.22f + 0.08f * fault) * outer);
    shape.flatten = presence * floor;
    shape.rugged = presence * 4.0f * (inner * (1.0f - inner) + outer * (1.0f - outer));
    if (shoulder > 0) {
        auto const faults = noise::worley2D(u / (1.3 * width) + bend / width, v / (3.4 * width), salt(t.seed, 0xD10Bu));
        float const branch = shoulder * (1 - noise::smoothstep(0.02f, 0.19f, faults.edge()));
        shape.offsetDelta -= presence * t.amplitude * 0.10f * branch;
        shape.rugged = std::max(shape.rugged, presence * branch);
    }
    if (floor > 0.0f) {
        float const w = presence * floor;
        float const vent = noise::perlin2D(x / 46.0, z / 46.0, salt(t.seed, 0xD157));
        shape.deposits.spring = w * noise::smoothstep(0.32f, 0.55f, vent);
        shape.offsetDelta -= 0.026f * shape.deposits.spring;
        SoftVoronoi const sub = sampleSoftVoronoi(x, z, salt(t.seed, 0x5A8E), 450.0, 120.0);
        float basinWeight = 0.0f;
        for (size_t i = 0; i < sub.count; ++i) {
            if (unit(sub.cells[i].hash, 0xD108u) < 0.40f) basinWeight += sub.cells[i].weight;
        }
        if (basinWeight > 0.0f) shape.offsetDelta += w * basinWeight * shapeBasin(t, x, z, cfg).offsetDelta;
    }
    return shape;
}

// 顺坡取样把同一尺度的起伏沿流向拉长，保留横坡的山嘴和冲沟。
float slopeChannels(double x, double z, double dx, double dz, double scale, uint64_t seed) noexcept {
    x /= scale;
    z /= scale;
    float sum = 0.0f;
    for (int i = -2; i <= 2; ++i) {
        sum += noise::perlin2D(x + i * 0.50 * dx, z + i * 0.50 * dz, seed);
    }
    return 1.0f - noise::smoothstep(0.025f, 0.21f, std::abs(sum * 0.2f));
}

[[nodiscard]] LandformShape evaluateVariant(
    Landform kind,
    LandformTraits const& t,
    double wx,
    double wz,
    float presence,
    float horizontalScale,
    LandformConfig const& cfg
) noexcept {
    LandformShape shape{};
    switch (kind) {
    case Landform::Alpine:
        shape = shapeAlpine(t, wx, wz, cfg);
        break;
    case Landform::Hills:
    case Landform::Volcano: {
        auto const sample = [&](double x, double z) {
            if (kind == Landform::Volcano) return shapeVolcano(t, x, z, presence, cfg);
            return shapeHills(t, x, z, cfg);
        };
        shape = sample(wx, wz);
        bool const volcano = kind == Landform::Volcano;
        if (volcano && shape.featureDelta <= 0.0f) return shape;
        double const step = std::max(8.0 * t.scale, 4.0 / horizontalScale);
        float const height = shape.offsetDelta + shape.featureDelta;
        auto const xNext = sample(wx + step, wz);
        auto const zNext = sample(wx, wz + step);
        double const dx = xNext.offsetDelta + xNext.featureDelta - height;
        double const dz = zNext.offsetDelta + zNext.featureDelta - height;
        double const rise = std::hypot(dx, dz);
        float const slope = static_cast<float>(rise * 128.0 / (step * horizontalScale));
        float const drain = noise::smoothstep(0.025f, 0.38f, slope) * (1.0f - shape.crater);
        if (drain > 0.0f) {
            double const scale = std::max(58.0 * t.scale, 40.0 / horizontalScale);
            float const main = slopeChannels(wx, wz, dx / rise, dz / rise, scale, salt(t.seed, 0xA45u));
            float const fine = slopeChannels(wx, wz, dx / rise, dz / rise, scale * 0.42, salt(t.seed, 0xA46u));
            float const cut = drain * t.amplitude * (5.0f * main + 3.2f * drain * fine - 1.4f) / 128.0f;
            if (volcano) shape.featureDelta -= cut * noise::smoothstep(0.0f, 0.09f, shape.featureDelta);
            else shape.offsetDelta -= cut;
        }
        if (volcano) return shape;
        break;
    }
    case Landform::Plateau:
        shape = shapePlateau(t, wx, wz, cfg);
        break;
    case Landform::Karst:
        return shapeKarst(t, wx, wz, presence, cfg);
    case Landform::Basin:
        shape = shapeBasin(t, wx, wz, cfg);
        break;
    case Landform::Cuesta:
        shape = shapeCuesta(t, wx, wz, cfg);
        break;
    case Landform::Folded:
        shape = shapeFolded(t, wx, wz, cfg);
        break;
    case Landform::Butte:
        return shapeButte(t, wx, wz, presence, cfg);
    case Landform::Vanilla:
    case Landform::Rift:
    case Landform::Count:
        break;
    }
    shape.offsetDelta *= presence;
    shape.landmark *= presence;
    shape.talus *= presence;
    shape.foldDip *= presence;
    SurfaceDeposits weighted{};
    weighted.add(shape.deposits, presence);
    shape.deposits = weighted;
    shape.rugged      *= presence;
    shape.flatten     *= presence;
    shape.jagSignal   *= presence;
    return shape;
}

LandformShape evaluateBaseLandform(
    LandformCell const&   cell,
    LandformTraits        traits,
    double                worldX,
    double                worldZ,
    float                 presence,
    uint64_t              worldSeed,
    float                 horizontalScale,
    LandformConfig const& cfg,
    OverworldNoises3d const* noises
) noexcept {
    Landform const kind = cell.kind;
    double const wx = cell.onBelt ? cell.localX : worldX;
    double const wz = cell.onBelt ? cell.localZ : worldZ;
    if (kind == Landform::Rift) {
        return shapeRift(cell, traits, wx, wz, presence, cfg);
    }
    if (kind == Landform::Volcano) {
        return evaluateVariant(kind, traits, wx, wz, presence, horizontalScale, cfg);
    }

    uint64_t const subSeed = salt(traits.seed, 0x5A8E);
    SoftVoronoi const subregions = sampleSoftVoronoi(worldX, worldZ, subSeed, 450.0, 120.0);
    uint32_t const variantCount = (kind == Landform::Alpine || kind == Landform::Hills) ? 3u : 2u;
    std::array<float, 3> variantWeights{};
    float companionWeight = 0.0f;
    float canyonWeight = 0.0f;
    float badlandsWeight = 0.0f;
    float dominantWeight = -1.0f;
    LandformShape out{};
    for (size_t i = 0; i < subregions.count; ++i) {
        SoftCell const& sub = subregions.cells[i];
        float const weight = sub.weight * presence;
        uint32_t const variant = (traits.variant + noise::rehash(sub.hash, 0xB2u)) % variantCount;
        auto climate = traits.climate;
        if (cell.onBelt && noises && (kind == Landform::Alpine || kind == Landform::Basin)) {
            climate = sampleProvinceClimate(*noises, worldSeed, sub.px * horizontalScale, sub.pz * horizontalScale);
        }
        Subform const form = pickSubform(kind, sub, climate, worldSeed, horizontalScale);
        if (weight > dominantWeight) {
            dominantWeight = weight;
            out.subform = form;
            out.variant = variant;
        }
        if (form != Subform::Ordinary) {
            LandformShape shape{};
            switch (form) {
            case Subform::Sinkholes:
            case Subform::Moraine:
                shape = shapePits(traits, wx, wz, cfg, form == Subform::Moraine);
                break;
            case Subform::GlacialValley:
            case Subform::Tepui: {
                Uv const local = rotate(subregions.x - sub.px, subregions.z - sub.pz, traits.angle);
                if (form == Subform::Tepui) {
                    shape = shapeTepui(traits, local, sub.hash);
                    out.tepuiTop += weight * shape.landmark;
                } else {
                    auto alpine = traits;
                    alpine.variant = variant;
                    auto base = evaluateVariant(kind, alpine, wx, wz, 1.0f, horizontalScale, cfg);
                    shape = shapeGlacialValley(alpine, local, cfg, base);
                }
                break;
            }
            case Subform::Badlands:
                badlandsWeight += weight;
                continue;
            case Subform::Ordinary:
                break;
            }
            out.landmark += weight * shape.landmark;
            out.offsetDelta += weight * shape.offsetDelta;
            out.flatten += weight * shape.flatten;
            out.rugged += weight * shape.rugged;
            out.jagSignal += weight * shape.jagSignal;
            out.glacier += weight * shape.glacier;
            out.crevasse += weight * shape.crevasse;
            out.sinkholeFloor += weight * shape.sinkholeFloor;
            out.tepuiRim += weight * shape.tepuiRim;
            out.moraine += weight * shape.moraine;
            out.deposits.add(shape.deposits, weight);
            if (form == Subform::Moraine) out.moraine += weight;
            continue;
        }
        if (unit(sub.hash, 0xB1u) < 0.12f) {
            if (kind == Landform::Alpine || kind == Landform::Hills) {
                companionWeight += weight;
                continue;
            }
            if (kind == Landform::Plateau) {
                canyonWeight += weight;
            }
        }
        // 汇总同一变体的子区，避免对同一形状反复求值。
        variantWeights[variant] += weight;
    }

    if (badlandsWeight > 0.0f) {
        auto const shape = shapeBadlands(traits, wx, wz, horizontalScale, cfg);
        out.landmark += badlandsWeight * shape.landmark;
        out.offsetDelta += badlandsWeight * shape.offsetDelta;
        out.flatten += badlandsWeight * shape.flatten;
        out.rugged += badlandsWeight * shape.rugged;
        out.badlands = badlandsWeight;
        out.gullyWall = badlandsWeight * shape.gullyWall;
    }
    auto const blend = [&out, kind](LandformShape const& shape) {
        out.deposits.add(shape.deposits, 1.0f);
        out.offsetDelta += shape.offsetDelta;
        out.landmark += shape.landmark;
        if (kind == Landform::Karst || kind == Landform::Butte) out.featureDelta += shape.featureDelta;
        else out.featureDelta = std::max(out.featureDelta, shape.featureDelta);
        out.rugged      += shape.rugged;
        out.flatten     += shape.flatten;
        out.jagSignal   += shape.jagSignal;
        out.talus       += shape.talus;
        out.foldDip     += shape.foldDip;
    };
    for (uint32_t variant = 0; variant < variantCount; ++variant) {
        if (variantWeights[variant] > 0.0f) {
            traits.variant = variant;
            blend(evaluateVariant(kind, traits, wx, wz, variantWeights[variant], horizontalScale, cfg));
        }
    }
    if (companionWeight > 0.0f) {
        traits.variant = 1u;
        if (kind == Landform::Alpine) {
            traits.scale *= 0.55f;
            auto valley = evaluateVariant(Landform::Basin, traits, wx, wz, companionWeight, horizontalScale, cfg);
            valley.landmark = 0.0f; // 伴生盆底不是高山主脊。
            blend(valley);
        } else {
            blend(evaluateVariant(Landform::Butte, traits, wx, wz, companionWeight, horizontalScale, cfg));
        }
    }
    if (canyonWeight > 0.0f) {
        float const field = std::abs(noise::fbm2D(wx / 380.0, wz / 380.0, salt(subSeed, 0xB3), 2));
        out.canyon = canyonWeight * (1.0f - noise::smootherstep(0.02f, 0.14f, field));
    }
    return out;
}

} // namespace

LandformShape evaluateLandform(
    LandformCell const& cell, double wx, double wz, float presence, uint64_t worldSeed,
    float horizontalScale, LandformConfig const& cfg, OverworldNoises3d const* noises
) noexcept {
    if (cell.kind == Landform::Vanilla || presence <= 0.0f) return {};
    auto traits = cell.traits;
    float const ampNoise = noise::fbm2D(wx / 700.0, wz / 700.0, salt(traits.seed, 0xA3), 2);
    traits.amplitude *= noise::lerp(0.55f, 1.35f, 0.5f + 0.5f * ampNoise);
    auto shape = evaluateBaseLandform(cell, traits, wx, wz, presence, worldSeed, horizontalScale, cfg, noises);

    // 仅保留宽、中尺度底纹。顺坡冲沟在各分区混合后的实际坡面上生成。
    double const scale = std::max(256.0 * traits.scale, 192.0 / horizontalScale);
    double const x = wx / scale, z = wz / scale;
    float const rough = std::min(shape.rugged, presence);
    float const broad = noise::perlin2D(x, z, salt(traits.seed, 0xA41u));
    float const mid = noise::perlin2D(x * 4.0, z * 4.0, salt(traits.seed, 0xA42u));
    // 取连续面内部，保留崖缘、盆缘、冰碛垄、孤峰和裂谷支断层。
    float const flat = noise::clamp01(shape.flatten / presence);
    float const gentle = 1 - noise::smoothstep(0.12f, 0.42f, rough / presence);
    switch (cell.kind) {
    case Landform::Hills: {
        float const wet = traits.climate ? traits.climate->wet : 0.5f;
        shape.levelGround = noise::smootherstep(0.07f, 0.40f, -broad + 0.15f * wet)
                          * (1 - noise::smoothstep(0, 0.05f, shape.featureDelta / presence))
                          * (1 - noise::clamp01(shape.moraine / presence));
        break;
    }
    case Landform::Plateau:
        shape.levelGround = noise::smootherstep(0.76f, 0.99f, shape.landmark / presence)
                          * (1 - noise::clamp01((shape.badlands + shape.canyon) / presence));
        break;
    case Landform::Alpine:
        shape.levelGround = noise::smoothstep(0.42f, 0.94f, flat)
                          * (1 - noise::clamp01((shape.glacier + shape.moraine) / presence));
        break;
    case Landform::Basin:
        shape.levelGround = cell.onBelt ? 1.0f : noise::smoothstep(0.16f, 0.48f, flat);
        break;
    case Landform::Karst:
        shape.levelGround = noise::smoothstep(0.04f, 0.34f, flat) * (1 - noise::clamp01(shape.sinkholeFloor / presence));
        break;
    case Landform::Rift: shape.levelGround = flat; break;
    default: break;
    }
    shape.levelGround *= gentle * std::min(1.0f, presence / cell.weight);
    float const relief = (1 - flat) * (1 - shape.levelGround);
    float const detail = presence * cell.detailGain * (2.5f * broad + 1.5f * mid);
    shape.offsetDelta += detail * relief * traits.amplitude / 128.0f;

    // 同一片中尺度噪声将坡脚打散为落石带，也让较平缓处的草丛聚成斑块。
    float const patch = noise::smoothstep(-0.28f, 0.28f, mid);
    shape.talus *= 0.3f + 0.7f * patch;
    shape.bare = std::min(presence, std::max(shape.talus, patch * (0.80f * presence + 0.20f * rough)));
    shape.scrub = (presence - shape.bare) * (1.0f - patch);
    return shape;
}

LandformShape transitionLandform(LandformSample const& sample, LandformConfig const& cfg) noexcept {
    LandformShape out{};
    out.deposits.fan = sample.foothillFan;
    out.offsetDelta = cfg.hillsAmplitude * 0.45f * sample.foothillFan;
    out.flatten = 0.85f * sample.foothillFan;
    out.talus = 0.32f * sample.foothillFan;
    out.moraine = sample.foothillMoraine;
    for (size_t i = 0; i < sample.count; ++i) {
        auto const& high = sample.cells[i];
        if (high.onBelt || high.weight <= 0) continue;
        bool const plateau = high.kind == Landform::Plateau;
        if (!plateau && high.kind != Landform::Alpine && high.kind != Landform::Folded) continue;
        for (size_t j = 0; j < sample.count; ++j) {
            auto const& low = sample.cells[j];
            if (low.onBelt || low.traits.seed == high.traits.seed) continue;
            // 平原扩展转走的权重仍按各自的低地中心塑形，跳过汇总用的虚拟格子。
            if (low.kind == Landform::Vanilla && low.plainTransfer > 0) continue;
            bool const lowland = low.kind == Landform::Vanilla || low.kind == Landform::Basin || low.kind == Landform::Hills;
            if (!lowland && !(plateau && (low.kind == Landform::Karst || low.kind == Landform::Butte))) continue;
            float const edge = 4.0f * high.weight * (low.weight + low.plainTransfer);
            if (edge <= 0.0001f) continue;
            double const dx = high.localX - low.localX, dz = high.localZ - low.localZ;
            double const length = std::hypot(dx, dz);
            double const along = (high.localX * dx + high.localZ * dz) / length - length * 0.5;
            double const across = (high.localZ * dx - high.localX * dz) / length;
            auto const seed = salt(high.traits.seed, low.traits.seed);
            float const run = noise::smoothstep(-0.40f, 0.65f, static_cast<float>(along) / std::max(16, cfg.blendWidth));
            double const slots = across / (230.0 * high.traits.scale)
                               + 0.52 * noise::perlin2D(across / 410.0, along / 300.0, seed);
            float const distance = static_cast<float>(std::abs(slots - std::round(slots)));
            if (plateau && low.kind == Landform::Karst) {
                // 台地崖脚被溶沟分割为低矮的石灰岩台阶。
                float const bench = noise::smoothstep(0.06f, 0.18f, distance) * (1.0f - run);
                out.offsetDelta += edge * cfg.plateauHeight * (0.25f * bench - 0.12f * (1.0f - bench));
                continue;
            }
            if (plateau) {
                // 干旱台缘沿沟间分水线残留方山，向荒漠一侧逐渐蚀成窄石柱。
                float const dry = low.traits.climate ? low.traits.climate->hotDry : aridityAt(low.localX, low.localZ, seed);
                float const apron = edge * noise::smoothstep(0.18f, 0.75f, dry);
                if (apron <= 0) continue;
                float const erosion = noise::perlin2D(across / 125, along / 85, salt(seed, 0xD201));
                float const remnant = noise::smoothstep(-0.10f, 0.20f, erosion);
                float const radius = noise::lerp(0.22f, 0.052f, run);
                float const pillar = 1 - noise::smootherstep(radius * 0.52f, radius, 0.5f - distance);
                float const wash = 1 - noise::smoothstep(0.025f, 0.13f, distance);
                out.offsetDelta += apron * cfg.plateauHeight * (0.92f * pillar * remnant - 0.14f * wash);
                out.talus += apron * remnant * 4 * pillar * (1 - pillar);
                out.deposits.wash += apron * wash;
                out.canyon += apron * wash * 0.32f * (1 - run);
                out.badlands += apron;
                continue;
            }
            float const width = noise::lerp(0.08f, 0.47f, run);
            float const fan = edge * (1.0f - noise::smoothstep(0.32f * width, width, distance));
            float const height = high.kind == Landform::Alpine ? cfg.alpineHeight : cfg.foldedHeight;
            // 支脊向低处变矮，谷口向外展宽。冲积扇两侧留下碎石和寒区冰碛。
            float const spur = edge * (1 - run) * noise::smoothstep(0.12f, 0.39f, distance);
            float const cold = high.traits.climate ? high.traits.climate->cold : 0.0f;
            out.offsetDelta += height * (0.13f * spur + fan * (0.13f - 0.11f * run));
            out.talus += 0.68f * spur + 0.30f * fan * (1 - run);
            out.moraine += cold * fan * noise::smoothstep(0.12f, 0.52f, distance / width);
            out.flatten += fan * (0.35f + 0.55f * run);
            out.deposits.fan += fan;
        }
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
