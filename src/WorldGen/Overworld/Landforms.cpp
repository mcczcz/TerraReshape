#include "WorldGen/Overworld/Landforms.h"

#include "Core/Noise/Noise.h"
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
    float orogeny;
    float flank;
    float aridity;
    float limestone;
    float hotspot;
};

[[nodiscard]] float aridityAt(double x, double z, uint64_t seed) noexcept {
    return noise::smootherstep(-0.2f, 0.4f, noise::fbm2D(x / 12000.0, z / 12000.0, salt(seed, 0x6E02), 2));
}

[[nodiscard]] GeoContext geoAt(double x, double z, uint64_t seed, float arid) noexcept {
    float const belt  = std::abs(noise::fbm2D(x / 9000.0, z / 9000.0, salt(seed, 0x6E01), 2));
    float const orog  = 1.0f - noise::smootherstep(0.00f, 0.10f, belt);
    float const flank = 1.0f - noise::smootherstep(0.10f, 0.22f, belt) - orog;
    float const lime =
        noise::smootherstep(0.0f, 0.4f, noise::fbm2D(x / 6000.0, z / 6000.0, salt(seed, 0x6E03), 2));
    float const hot =
        noise::smootherstep(0.35f, 0.6f, noise::fbm2D(x / 15000.0, z / 15000.0, salt(seed, 0x6E04), 2));
    return {orog, std::max(0.0f, flank), arid, lime * (1.0f - arid), hot};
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

// 原版亲和度原始值：elev 为原版高低程度 [0, 1]，返回该地貌在此处的适宜度 [0, 1]。
[[nodiscard]] float rawSuitability(Landform kind, float elev) noexcept {
    switch (kind) {
    case Landform::Plateau:
        return 0.65f + 0.35f * elev;
    case Landform::Alpine:
        return 0.3f + 0.7f * elev;
    case Landform::Folded:
        return 0.55f + 0.45f * elev;
    case Landform::Karst:
        return 1.0f - 0.55f * elev;
    case Landform::Basin:
        return 1.0f - 0.7f * elev;
    case Landform::Butte:
        return 1.0f - 0.6f * elev;
    case Landform::Cuesta:
        return 1.0f - 0.3f * elev;
    default:
        return 1.0f;
    }
}

[[nodiscard]] Landform affinityPartner(Landform kind) noexcept {
    switch (kind) {
    case Landform::Plateau:
        return Landform::Butte;
    case Landform::Alpine:
    case Landform::Cuesta:
    case Landform::Folded:
        return Landform::Hills;
    case Landform::Basin:
    case Landform::Butte:
        return Landform::Plateau;
    case Landform::Karst:
        return Landform::Folded;
    default:
        return kind;
    }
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
        shape.offsetDelta = amp * (0.25f + 1.4f * h);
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
    shape.flatten         = 0.2f + 0.8f * mesa;
    shape.rugged          = 4.0f * mesa * (1.0f - mesa) * 0.6f;
    return shape;
}

[[nodiscard]] LandformShape shapeAlpine(LandformTraits const& t, double wx, double wz, LandformConfig const& cfg) noexcept {
    // 两级域扭曲脊线：主脊 r1 决定走向，次脊 r2 产生分叉；山体包络 massif 让峰高沿脊变化。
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
        float const n1 = noise::perlin2D(ax / (900.0 * s), az / (900.0 * s), salt(t.seed, 0x1A0D31ull));
        float const n2 = noise::perlin2D(ax / (360.0 * s), az / (360.0 * s), salt(t.seed, 0x1A0D32ull));
        float const a1 = 1.0f - std::abs(n1);
        float const a2 = 1.0f - std::abs(n2);
        return a1 * a1 * a1 * (0.6f + 0.4f * a2 * a2);
    };

    switch (t.variant % 3u) {
    case 0: {
        // 年轻褶皱山：尖锐分叉脊线。
        float const summit = noise::clamp01(sharpRidge() * (0.5f + 0.5f * massif));
        shape.offsetDelta  = H * (summit + 0.25f * massif);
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
        shape.offsetDelta = H * 0.75f * (summit + 0.2f * massif);
        shape.rugged      = 0.6f * summit;
        shape.jagSignal   = 0.15f * summit;
        break;
    }
    default: {
        // 切割山地：脊线被深谷网切开，形成独立峰群与 U 形谷。
        float const valley = 1.0f
                           - noise::smootherstep(
                                 0.0f,
                                 0.07f,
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
        shape.offsetDelta  = H * (summit + 0.3f * massif * (1.0f - 0.5f * valley));
        shape.rugged       = noise::clamp01(summit * 1.3f);
        shape.jagSignal    = noise::clamp01(summit * (0.6f + 0.6f * jagNoise));
        break;
    }
    }
    return shape;
}

[[nodiscard]] LandformShape
shapeKarst(LandformTraits const& t, double wx, double wz, float presence, LandformConfig const& cfg) noexcept {
    // 峰林（变体 0）：每个格点一座陡壁圆顶石峰，峰间为平缓谷底；低频噪声让石峰成簇分布。
    // 峰丛（变体 1）：锥状石峰底座相连，整体抬升，只露出峰顶。
    // 每座石峰独立求形状再取最大值，石峰半径小于一个格距，3x3 邻域即可覆盖。
    LandformShape  shape{};
    bool const     cone    = (t.variant % 2u) == 1u;
    double const   spacing = static_cast<double>(std::clamp(cfg.karstSpacing, 32, 200)) * t.scale;
    double const   gx      = wx / spacing;
    double const   gz      = wz / spacing;
    int32_t const  cx      = static_cast<int32_t>(std::floor(gx));
    int32_t const  cz      = static_cast<int32_t>(std::floor(gz));
    uint64_t const seedPts     = salt(t.seed, 0x1A0D40ull);
    uint64_t const seedCluster = salt(t.seed, 0x1A0D42ull);
    float          tower       = 0.0f;
    float          side        = 0.0f;
    for (int ox = -1; ox <= 1; ++ox) {
        for (int oz = -1; oz <= 1; ++oz) {
            uint32_t const h  = noise::cellHash2D(cx + ox, cz + oz, seedPts);
            double const   px = static_cast<double>(cx + ox) + 0.5 + (noise::hashToUnit(h) - 0.5f) * 0.75;
            double const   pz = static_cast<double>(cz + oz) + 0.5 + (unit(h, 4u) - 0.5f) * 0.75;
            // 成簇噪声取石峰中心，分区权重调节出现概率。
            float const cluster = noise::smootherstep(
                -0.25f,
                0.25f,
                noise::perlin2D(px * spacing / 420.0, pz * spacing / 420.0, seedCluster)
            );
            float const threshold = cone ? 0.45f + 0.5f * cluster : 0.25f + 0.7f * cluster;
            if (unit(h, 1u) >= threshold * presence) {
                continue;
            }
            float const d      = static_cast<float>(std::sqrt((px - gx) * (px - gx) + (pz - gz) * (pz - gz)));
            float const towerH = 0.55f + 0.45f * unit(h, 3u);
            if (cone) {
                float const radius = 0.42f + 0.16f * unit(h, 2u);
                if (d >= radius) {
                    continue;
                }
                float const p = std::pow(1.0f - d / radius, 1.4f);
                tower         = std::max(tower, p * towerH);
                side          = std::max(side, p);
                continue;
            }
            float const radius = 0.26f + 0.14f * unit(h, 2u);
            float const s      = 1.0f - noise::smootherstep(radius * 0.55f, radius, d);
            if (s <= 0.0f) {
                continue;
            }
            float const tt   = noise::clamp01(d / radius);
            float const dome = (1.0f - tt * tt) * 0.25f * s;
            tower            = std::max(tower, (s * 0.8f + dome) * towerH);
            side             = std::max(side, s);
        }
    }
    float const amp   = cfg.karstHeight * t.amplitude;
    float const plain = -0.02f + 0.015f * noise::perlin2D(wx / 90.0, wz / 90.0, salt(t.seed, 0x1A0D41ull));
    if (cone) {
        shape.offsetDelta = (plain + 0.04f * t.amplitude) * presence;
        shape.featureDelta = amp * 0.8f * tower;
        shape.rugged      = tower * 0.5f;
        shape.flatten     = (1.0f - side) * 0.2f * presence;
    } else {
        shape.offsetDelta = plain * presence;
        shape.featureDelta = amp * tower;
        shape.rugged      = tower * 0.7f;
        shape.flatten     = (1.0f - side) * 0.4f * presence;
    }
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
    shape.offsetDelta = -depth * b + depth * 0.3f * rim
                      + 0.008f * noise::perlin2D(wx / 120.0, wz / 120.0, salt(t.seed, 0x1A0D51ull));
    shape.flatten = b * 0.6f;
    return shape;
}

[[nodiscard]] LandformShape shapeCuesta(LandformTraits const& t, double wx, double wz, LandformConfig const& cfg) noexcept {
    // 单面山：沿倾向缓缓抬升的倾斜岩层面，末端以陡崖断开，再起下一级；多级陡崖平行排列。
    LandformShape shape{};
    auto const [u, v]   = rotate(wx, wz, t.angle);
    double const lambda = 300.0 * t.scale;
    float const  warp =
        0.6f * noise::fbm2D(wx / (700.0 * t.scale), wz / (700.0 * t.scale), salt(t.seed, 0x1A0D60ull), 2, 2.0f, 0.5f);
    double const    tt     = u / lambda + static_cast<double>(warp);
    double const    k      = std::floor(tt);
    float const     f      = static_cast<float>(tt - k);
    constexpr float kScarp = 0.9f;
    // f 从 0 到 kScarp 为缓倾的岩层面，kScarp 到 1 为陡崖；f = 0 与 f = 1 处高度都为 0，跨级连续。
    float const h     = f < kScarp ? std::pow(f / kScarp, 1.3f) : 1.0f - noise::smootherstep(kScarp, 1.0f, f);
    auto const  level = static_cast<int32_t>(k);
    float const layer = 0.6f + 0.4f * noise::hashToUnit(noise::cellHash2D(level, 0, salt(t.seed, 0x1A0D61ull)));
    float const strike =
        0.7f
        + 0.3f * noise::perlin2D(v / (900.0 * t.scale), static_cast<double>(level) * 1.37, salt(t.seed, 0x1A0D62ull));
    float const amp   = cfg.cuestaHeight * t.amplitude;
    shape.offsetDelta = amp * h * layer * strike + 0.02f * t.amplitude;
    float const c     = noise::smootherstep(kScarp - 0.04f, 1.0f, f);
    shape.rugged      = 0.8f * 4.0f * c * (1.0f - c);
    shape.flatten     = 0.3f * (1.0f - c);
    return shape;
}

[[nodiscard]] LandformShape shapeFolded(LandformTraits const& t, double wx, double wz, LandformConfig const& cfg) noexcept {
    // 平行岭谷：褶皱形成一排排平行长岭，沿走向起伏、倾伏；变体 0 窄岭宽谷，变体 1 宽缓背斜。
    LandformShape shape{};
    auto const [u, v]   = rotate(wx, wz, t.angle);
    double const s      = t.scale;
    double const lambda = 220.0 * s;
    float const  warp =
        0.9f * noise::fbm2D(wx / (800.0 * s), wz / (800.0 * s), salt(t.seed, 0x1A0D65ull), 2, 2.0f, 0.5f);
    double const tt    = u / lambda + static_cast<double>(warp);
    float const  wave  = 0.5f + 0.5f * static_cast<float>(std::cos(kTwoPi * tt));
    float const  ridge = (t.variant % 2u) == 0u ? wave * wave * wave : std::pow(wave, 1.6f);
    float const  along = noise::smootherstep(
        -0.3f,
        0.3f,
        noise::perlin2D(u / (650.0 * s), v / (1200.0 * s), salt(t.seed, 0x1A0D66ull))
    );
    float const amp   = cfg.foldedHeight * t.amplitude;
    shape.offsetDelta = amp * ridge * (0.3f + 0.7f * along) + 0.03f * t.amplitude;
    shape.rugged      = 0.5f * ridge;
    shape.jagSignal   = 0.3f * ridge * along;
    shape.flatten     = 0.25f * (1.0f - ridge);
    return shape;
}

[[nodiscard]] LandformShape
shapeVolcano(LandformTraits const& t, double wx, double wz, float presence, LandformConfig const& cfg) noexcept {
    // 火山群：格点上随机出现层状火山（小火口）或破火山口（大而平的火口），锥体为下凹剖面。
    // 半径小于半个格距且格点抖动有限，3x3 邻域即可覆盖。
    LandformShape  shape{};
    double const   spacing = static_cast<double>(std::clamp(cfg.volcanoSpacing, 300, 3000)) * t.scale;
    double const   gx      = wx / spacing;
    double const   gz      = wz / spacing;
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
            if (unit(h, 1u) >= 0.65f * presence) {
                continue;
            }
            double const px = static_cast<double>(cx + ox) + 0.5 + (noise::hashToUnit(h) - 0.5f) * 0.5;
            double const pz = static_cast<double>(cz + oz) + 0.5 + (unit(h, 4u) - 0.5f) * 0.5;
            float const  R  = 0.28f + 0.14f * unit(h, 2u);
            float const  d =
                static_cast<float>(std::sqrt((px - gx) * (px - gx) + (pz - gz) * (pz - gz))) / R;
            if (d >= 1.0f) {
                continue;
            }
            bool const  caldera = unit(h, 5u) < 0.3f;
            float const c       = caldera ? 0.30f + 0.10f * unit(h, 6u) : 0.10f + 0.08f * unit(h, 6u);
            float const depth   = caldera ? 0.45f : 0.30f;
            float const rim     = profile(c);
            float const hgt =
                d >= c ? profile(d)
                       : rim * (1.0f - depth * (1.0f - noise::smootherstep(caldera ? 0.6f : 0.0f, 1.0f, d / c)));
            float const value = hgt * (0.6f + 0.5f * unit(h, 3u));
            if (value > cone) {
                cone   = value;
                crater = d < c ? 1.0f - d / c : 0.0f;
            }
            volc = std::max(volc, 1.0f - noise::smootherstep(0.75f, 1.0f, d));
        }
    }
    // 熔岩冲沟：锥面上叠加细小起伏，避免完美圆锥。
    float const gully = 0.9f + 0.1f * noise::perlin2D(wx / 36.0, wz / 36.0, salt(t.seed, 0x1A0D71ull));
    float const amp   = cfg.volcanoHeight * t.amplitude;
    shape.offsetDelta = 0.015f * presence;
    shape.featureDelta = amp * cone * gully;
    shape.rugged      = 0.35f * volc;
    shape.flatten     = 0.3f * (1.0f - volc) * presence;
    shape.volcanic    = volc;
    shape.crater      = crater;
    return shape;
}

[[nodiscard]] LandformShape
shapeButte(LandformTraits const& t, double wx, double wz, float presence, LandformConfig const& cfg) noexcept {
    // 孤丘：平原上散落的孤立高地。变体 0 为平顶陡壁的方山残丘，变体 1 为圆顶岛山（inselberg）。
    LandformShape  shape{};
    bool const     mesa    = (t.variant % 2u) == 0u;
    double const   spacing = static_cast<double>(std::clamp(cfg.butteSpacing, 80, 800)) * t.scale;
    double const   gx      = wx / spacing;
    double const   gz      = wz / spacing;
    int32_t const  cx      = static_cast<int32_t>(std::floor(gx));
    int32_t const  cz      = static_cast<int32_t>(std::floor(gz));
    uint64_t const seedPts     = salt(t.seed, 0x1A0D80ull);
    uint64_t const seedCluster = salt(t.seed, 0x1A0D81ull);
    float          tower       = 0.0f;
    float          side        = 0.0f;
    for (int ox = -1; ox <= 1; ++ox) {
        for (int oz = -1; oz <= 1; ++oz) {
            uint32_t const h  = noise::cellHash2D(cx + ox, cz + oz, seedPts);
            double const   px = static_cast<double>(cx + ox) + 0.5 + (noise::hashToUnit(h) - 0.5f) * 0.6;
            double const   pz = static_cast<double>(cz + oz) + 0.5 + (unit(h, 4u) - 0.5f) * 0.6;
            float const    cluster = noise::smootherstep(
                -0.25f,
                0.25f,
                noise::perlin2D(px * spacing / 600.0, pz * spacing / 600.0, seedCluster)
            );
            if (unit(h, 1u) >= (0.3f + 0.55f * cluster) * presence) {
                continue;
            }
            float const R = 0.18f + 0.16f * unit(h, 2u);
            float const d = static_cast<float>(std::sqrt((px - gx) * (px - gx) + (pz - gz) * (pz - gz))) / R;
            // 从崖壁外缘向平地堆积，圆顶孤丘的落石带较弱。
            float const apron = noise::smoothstep(0.80f, 1.02f, d) * (1.0f - noise::smoothstep(1.02f, 1.55f, d));
            shape.talus = std::max(shape.talus, apron * presence * (mesa ? 1.0f : 0.48f));
            if (d >= 1.0f) {
                continue;
            }
            float const s = mesa ? (1.0f - noise::smootherstep(0.7f, 1.0f, d)) * (0.97f + 0.03f * (1.0f - d * d))
                                 : std::pow(1.0f - d * d, 0.6f);
            tower = std::max(tower, s * (0.55f + 0.65f * unit(h, 3u)));
            side  = std::max(side, s);
        }
    }
    float const plain = -0.01f + 0.012f * noise::perlin2D(wx / 110.0, wz / 110.0, salt(t.seed, 0x1A0D82ull));
    shape.offsetDelta = plain * presence;
    shape.featureDelta = cfg.butteHeight * t.amplitude * tower;
    shape.rugged      = mesa ? 0.8f * 4.0f * side * (1.0f - side) : 0.4f * side;
    shape.flatten     = 0.35f * (1.0f - side) * presence
                      + (mesa ? 0.4f * noise::smootherstep(0.85f, 1.0f, side) : 0.0f);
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

    std::optional<ProvinceClimate> localClimate;
    if (noises && sv.count > 1) {
        localClimate = sampleProvinceClimate(*noises, worldSeed, worldBlockX, worldBlockZ);
    }
    float weightSum = 0.0f;
    for (size_t i = 0; i < sv.count; ++i) {
        SoftCell const& c = sv.cells[i];
        // 地质只取分区固定特征点的值，确保整个分区抽到同一地貌。
        auto traits = makeTraits(c.hash, worldSeed, cfg.cellVariation);
        if (noises) traits.climate = sampleProvinceClimate(*noises, worldSeed, c.px, c.pz);
        auto const& climate = traits.climate;
        float const aridity = climate ? climate->hotDry : aridityAt(c.px, c.pz, worldSeed);
        GeoContext const g = geoAt(c.px, c.pz, worldSeed, aridity);
        LandformWeights biased = pick;
        biased[static_cast<size_t>(Landform::Alpine)]  *= noise::lerp(0.15f, 4.0f, g.orogeny);
        biased[static_cast<size_t>(Landform::Folded)]  *= noise::lerp(0.4f, 3.0f, g.flank);
        biased[static_cast<size_t>(Landform::Hills)]   *= noise::lerp(0.8f, 2.0f, g.flank);
        biased[static_cast<size_t>(Landform::Plateau)] *= noise::lerp(0.5f, 2.5f, g.aridity);
        biased[static_cast<size_t>(Landform::Butte)]   *= noise::lerp(0.2f, 3.0f, g.aridity);
        biased[static_cast<size_t>(Landform::Karst)]   *= noise::lerp(0.1f, 4.0f, g.limestone);
        biased[static_cast<size_t>(Landform::Volcano)] *= noise::lerp(0.1f, 6.0f, g.hotspot);
        biased[static_cast<size_t>(Landform::Basin)]   *= noise::lerp(1.5f, 0.5f, g.orogeny);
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
        Landform const kind = pickLandform(unit(c.hash, 0x7A11u), biased, biasedTotal);
        float const weight = c.weight * (localClimate ? climateBlendFactor(kind, *localClimate) : 1.0f);
        out.cells[i] = {kind, weight, traits,
                        (sv.x - c.px) / scale, (sv.z - c.pz) / scale};
        weightSum += weight;
    }
    for (size_t i = 0; i < sv.count; ++i) {
        auto& contribution = out.cells[i];
        contribution.weight /= weightSum;
        out.weights[static_cast<size_t>(contribution.kind)] += contribution.weight;
    }
    out.count = sv.count;
    return out;
}

void applyTerrainAffinity(LandformSample& sample, float vanillaOffset, LandformConfig const& cfg) noexcept {
    float const strength = noise::clamp01(cfg.terrainAffinity);
    if (strength <= 0.0f) {
        return;
    }
    // 原版高低程度：平原约 -0.40 以下为 0，原版山地 0.15 以上为 1。
    float const elev = noise::smoothstep(-0.40f, 0.15f, vanillaOffset);
    size_t const provinceCount = sample.count;
    for (size_t i = 0; i < provinceCount; ++i) {
        LandformCell& cell = sample.cells[i];
        if (cell.kind == Landform::Vanilla) {
            continue;
        }
        float const suit  = noise::lerp(1.0f, rawSuitability(cell.kind, elev), strength);
        float const moved = cell.weight * (1.0f - suit);
        if (moved <= 0.0f) {
            continue;
        }
        Landform const partner = affinityPartner(cell.kind);
        cell.weight      -= moved;
        sample.weights[static_cast<size_t>(cell.kind)]         -= moved;
        sample.weights[static_cast<size_t>(partner)]           += moved;
        sample.cells[sample.count++] = {partner, moved, cell.traits, cell.localX, cell.localZ};
    }
}

namespace {

enum class Subform { Ordinary, Sinkholes, GlacialValley, Tepui, Badlands, Moraine };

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
            float const d = static_cast<float>(std::hypot(gx - px, gz - pz)) / radius;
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
    }
    shape.flatten = std::max(shape.flatten, floorMask);
    return shape;
}

[[nodiscard]] LandformShape shapeGlacialValley(
    LandformTraits const& t, Uv local, LandformConfig const& cfg
) noexcept {
    double const u = local.u / t.scale, v = local.v / t.scale;
    // 谷头位于子区中心，向负 v 收成半圆冰斗，向正 v 延伸为宽底 U 谷。
    double const bend = noise::fbm2D(u / 440.0, v / 620.0, salt(t.seed, 0xD103u), 3);
    float const cross = static_cast<float>(std::abs(u / 100.0 + 0.85 * bend));
    float const d = static_cast<float>(std::hypot(cross, std::min(0.0, v) / 112.0));
    float const wall = noise::clamp01((d - 0.25f) / 0.75f);
    float const valley = 1.0f - wall * wall;
    float const descent = noise::smoothstep(0.0f, 300.0f, static_cast<float>(v));
    float const upland = 0.80f + 0.44f * noise::ridged2D(u / 510.0, v / 620.0, salt(t.seed, 0xD109u), 3);
    LandformShape shape{};
    shape.offsetDelta = cfg.alpineHeight * t.amplitude * noise::lerp(upland, 0.64f - 0.25f * descent, valley);
    shape.rugged = wall;
    shape.flatten = valley;
    shape.glacier = (1.0f - noise::smootherstep(0.28f, 0.63f, d)) * (1.0f - 0.45f * descent);
    return shape;
}

[[nodiscard]] LandformShape shapeTepui(LandformTraits const& t, Uv local, uint32_t h) noexcept {
    double const edge = 1.0 + 0.10 * noise::fbm2D(local.u / 95.0, local.v / 95.0, salt(t.seed, 0xD104u), 2);
    float const r = static_cast<float>(std::hypot(local.u / 148.0, local.v / 112.0) / (edge * t.scale));
    float const top = 1.0f - noise::smootherstep(0.94f, 1.0f, r);
    LandformShape shape{};
    shape.offsetDelta = top * noise::lerp(80.0f, 120.0f, unit(h, 6u)) / 128.0f;
    shape.flatten = top;
    shape.rugged = 4.0f * top * (1.0f - top);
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
    float const floor = 1.0f - noise::smootherstep(0.82f * width, width, static_cast<float>(std::abs(u + bend)));
    LandformShape shape{};
    if (floor > 0.0f) {
        float const w = presence * floor;
        shape.offsetDelta = -0.27f * t.amplitude * w;
        shape.flatten = w;
        shape.rugged = presence * 4.0f * floor * (1.0f - floor);
        SoftVoronoi const sub = sampleSoftVoronoi(x, z, salt(t.seed, 0x5A8E), 450.0, 120.0);
        float basinWeight = 0.0f;
        for (size_t i = 0; i < sub.count; ++i) {
            if (unit(sub.cells[i].hash, 0xD108u) < 0.40f) basinWeight += sub.cells[i].weight;
        }
        if (basinWeight > 0.0f) shape.offsetDelta += w * basinWeight * shapeBasin(t, x, z, cfg).offsetDelta;
    }
    return shape;
}

[[nodiscard]] LandformShape evaluateVariant(
    Landform kind,
    LandformTraits const& t,
    double wx,
    double wz,
    float presence,
    LandformConfig const& cfg
) noexcept {
    LandformShape shape{};
    switch (kind) {
    case Landform::Hills:
        shape = shapeHills(t, wx, wz, cfg);
        break;
    case Landform::Plateau:
        shape = shapePlateau(t, wx, wz, cfg);
        break;
    case Landform::Alpine:
        shape = shapeAlpine(t, wx, wz, cfg);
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
    case Landform::Volcano:
        return shapeVolcano(t, wx, wz, presence, cfg);
    case Landform::Butte:
        return shapeButte(t, wx, wz, presence, cfg);
    case Landform::Vanilla:
    case Landform::Rift:
    case Landform::Count:
        break;
    }
    shape.offsetDelta *= presence;
    shape.rugged      *= presence;
    shape.flatten     *= presence;
    shape.jagSignal   *= presence;
    return shape;
}

LandformShape evaluateBaseLandform(
    LandformCell const&   cell,
    LandformTraits        traits,
    double                wx,
    double                wz,
    float                 presence,
    uint64_t              worldSeed,
    float                 horizontalScale,
    LandformConfig const& cfg
) noexcept {
    Landform const kind = cell.kind;
    if (kind == Landform::Rift) {
        return shapeRift(cell, traits, wx, wz, presence, cfg);
    }
    if (kind == Landform::Cuesta || kind == Landform::Volcano) {
        return evaluateVariant(kind, traits, wx, wz, presence, cfg);
    }

    uint64_t const subSeed = salt(traits.seed, 0x5A8E);
    SoftVoronoi const subregions = sampleSoftVoronoi(wx, wz, subSeed, 450.0, 120.0);
    uint32_t const variantCount = (kind == Landform::Alpine || kind == Landform::Hills) ? 3u : 2u;
    std::array<float, 3> variantWeights{};
    float companionWeight = 0.0f;
    float canyonWeight = 0.0f;
    float badlandsWeight = 0.0f;
    LandformShape out{};
    for (size_t i = 0; i < subregions.count; ++i) {
        SoftCell const& sub = subregions.cells[i];
        float const weight = sub.weight * presence;
        Subform const form = pickSubform(kind, sub, traits.climate, worldSeed, horizontalScale);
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
                shape = form == Subform::Tepui ? shapeTepui(traits, local, sub.hash)
                                               : shapeGlacialValley(traits, local, cfg);
                break;
            }
            case Subform::Badlands:
                badlandsWeight += weight;
                continue;
            case Subform::Ordinary:
                break;
            }
            out.offsetDelta += weight * shape.offsetDelta;
            out.flatten += weight * shape.flatten;
            out.rugged += weight * shape.rugged;
            out.glacier += weight * shape.glacier;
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
        uint32_t const variant = (traits.variant + noise::rehash(sub.hash, 0xB2u)) % variantCount;
        variantWeights[variant] += weight;
    }

    if (badlandsWeight > 0.0f) {
        auto const shape = shapeBadlands(traits, wx, wz, horizontalScale, cfg);
        out.offsetDelta += badlandsWeight * shape.offsetDelta;
        out.flatten += badlandsWeight * shape.flatten;
        out.rugged += badlandsWeight * shape.rugged;
        out.badlands = badlandsWeight;
        out.gullyWall = badlandsWeight * shape.gullyWall;
    }
    auto const blend = [&out](LandformShape const& shape) {
        out.offsetDelta += shape.offsetDelta;
        out.featureDelta = std::max(out.featureDelta, shape.featureDelta);
        out.rugged      += shape.rugged;
        out.flatten     += shape.flatten;
        out.jagSignal   += shape.jagSignal;
        out.talus       += shape.talus;
    };
    for (uint32_t variant = 0; variant < variantCount; ++variant) {
        if (variantWeights[variant] > 0.0f) {
            traits.variant = variant;
            blend(evaluateVariant(kind, traits, wx, wz, variantWeights[variant], cfg));
        }
    }
    if (companionWeight > 0.0f) {
        traits.variant = 1u;
        if (kind == Landform::Alpine) {
            traits.scale *= 0.55f;
            blend(evaluateVariant(Landform::Basin, traits, wx, wz, companionWeight, cfg));
        } else {
            blend(evaluateVariant(Landform::Butte, traits, wx, wz, companionWeight, cfg));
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
    float horizontalScale, LandformConfig const& cfg
) noexcept {
    if (cell.kind == Landform::Vanilla || presence <= 0.0f) return {};
    auto traits = cell.traits;
    float const ampNoise = noise::fbm2D(wx / 700.0, wz / 700.0, salt(traits.seed, 0xA3), 2);
    traits.amplitude *= noise::lerp(0.55f, 1.35f, 0.5f + 0.5f * ampNoise);
    auto shape = evaluateBaseLandform(cell, traits, wx, wz, presence, worldSeed, horizontalScale, cfg);

    // 最短一档至少跨三个 4 格采样间隔，缩小大陆时仍能分辨山脊细节。
    double const scale = std::max(256.0 * traits.scale, 192.0 / horizontalScale);
    double const x = wx / scale, z = wz / scale;
    float const rough = std::min(shape.rugged, presence);
    float const relief = 1.0f - noise::clamp01(shape.flatten / presence);
    float const broad = noise::perlin2D(x, z, salt(traits.seed, 0xA41u));
    float const mid = noise::perlin2D(x * 4.0, z * 4.0, salt(traits.seed, 0xA42u));
    float detail = presence * (2.5f * broad + 1.5f * mid);
    if (rough > 0.0f) {
        float const fine = noise::perlin2D(x * 8.0, z * 8.0, salt(traits.seed, 0xA43u));
        float const grit = noise::perlin2D(x * 16.0, z * 16.0, salt(traits.seed, 0xA44u));
        detail += rough * (6.0f * fine + 3.0f * grit);
    }
    shape.offsetDelta += detail * relief * traits.amplitude / 128.0f;

    // 同一片中尺度噪声将坡脚打散为落石带，也让较平缓处的草丛聚成斑块。
    float const patch = noise::smoothstep(-0.28f, 0.28f, mid);
    shape.talus *= 0.3f + 0.7f * patch;
    shape.bare = std::min(presence, std::max(shape.talus, patch * (0.80f * presence + 0.20f * rough)));
    shape.scrub = (presence - shape.bare) * (1.0f - patch);
    return shape;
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
