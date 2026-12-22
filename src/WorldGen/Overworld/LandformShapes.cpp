#include "WorldGen/Overworld/LandformShapes.h"

#include "WorldGen/Overworld/FeatureOutline.h"
#include <algorithm>
#include <cmath>

namespace terra_reshape::worldgen::landform {

namespace {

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

} // namespace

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

namespace {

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

} // namespace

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

namespace {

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

} // namespace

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

} // namespace terra_reshape::worldgen::landform
