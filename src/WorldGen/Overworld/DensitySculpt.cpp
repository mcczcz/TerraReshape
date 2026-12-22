#include "WorldGen/Overworld/VolumeLandforms.h"
#include "WorldGen/Overworld/MacroTerrain.h"
#include "WorldGen/Overworld/CaveOverhaul.h"
#include "Core/Noise/Noise.h"
#include <algorithm>
#include <array>
#include <cmath>

namespace terra_reshape::worldgen {
KarstArchColumn KarstArchColumn::sample(int x, int z, DensitySculptProbe const& probe, float karstHeight) noexcept {
    KarstArchColumn arch{};
    arch.rise = probe.karstRise;
    arch.tower = noise::smoothstep(8.0f, 22.0f, arch.rise);
    if (arch.tower > 0) {
        double const c = std::cos(static_cast<double>(probe.karstAngle));
        double const s = std::sin(static_cast<double>(probe.karstAngle));
        arch.along = (-x * s + z * c) / 74.0;
        arch.across = (x * c + z * s) / 20.0;
        arch.neckEdge = 1.0f - noise::smoothstep(0.52f, 0.92f, arch.rise / std::max(1.0f, karstHeight * 128.0f));
    }
    return arch;
}

float KarstArchColumn::erosionAt(int y, float depth, uint64_t seed) const noexcept {
    if (tower <= 0 || depth >= rise) return 0;
    float const height = 1.0f - depth / rise;
    // 横向噪声零面穿过峰腰，两侧留作桥墩；峰肩只侵蚀外缘。
    float const vein = noise::perlin3D(along, y / 30.0, across, seed ^ 0xD302u);
    float const arch = 1.0f - noise::smoothstep(0.45f, 1.0f, std::hypot((height - 0.49f) / 0.36f, vein / 0.40f));
    float const neck = neckEdge * (1.0f - noise::smoothstep(0.06f, 0.23f, std::abs(height - 0.73f)));
    return tower * std::max(arch, neck);
}

namespace {
constexpr int kGridY = 41;
constexpr int kMinY = -64;
constexpr int kStepY = 8;

// 四个邻点均用世界坐标取样。按水平位移在相邻地形高度间插值，区块边缘也能借到另一侧的峰体。
struct WallProfile {
    float east, west, south, north;
    float nx, nz, steep;

    float displacedHeight(float blocks) const noexcept {
        float const dx = nx * blocks, dz = nz * blocks;
        return (std::abs(dx) * (dx > 0 ? east : west) + std::abs(dz) * (dz > 0 ? south : north)) / 16.0f;
    }
};

WallProfile sampleWall(std::shared_ptr<Config const> const& config, int x, int z, uint64_t seed,
                       OverworldNoises3d const& noises) noexcept {
    auto height = [&](int dx, int dz) {
        return 128.0f * probeBiomeTerrain(config, x / 4 + dx, z / 4 + dz, seed, noises).offset;
    };
    float const center = height(0, 0);
    WallProfile w{height(4, 0) - center, height(-4, 0) - center, height(0, 4) - center, height(0, -4) - center};
    float const dx = w.east - w.west, dz = w.south - w.north;
    float const length = std::hypot(dx, dz);
    if (length > 0) {
        w.nx = dx / length;
        w.nz = dz / length;
        w.steep = noise::smoothstep(4, 22, length);
    }
    return w;
}

} // namespace

void sculptSurfaceColumn(
    float* column, int x, int z, int surfaceY, DensitySculptProbe const& probe,
    std::shared_ptr<Config const> const& config, uint64_t seed, OverworldNoises3d const& noises
) noexcept {
    auto const karst = KarstArchColumn::sample(x, z, probe, config->landforms.karstHeight);
    float const warp = noise::smoothstep(0.04f, 0.52f, probe.warpWall);
    float const strata = noise::smoothstep(0.06f, 0.48f, probe.strataWall);
    float const gorge = noise::smoothstep(0.06f, 0.58f, probe.gorgeWall) * (1.0f - strata);
    float const surf = probe.surfErosion;
    if (karst.tower + strata + gorge + surf + warp <= 0.001f) return;

    WallProfile const wall = warp + strata > 0 ? sampleWall(config, x, z, seed, noises) : WallProfile{};
    int const top = (surfaceY - kMinY) / kStepY;
    float const gradient = top + 1 < kGridY ? (column[top] - column[top + 1]) / kStepY : 0.0f;
    float const period = std::clamp(config->landforms.plateauStep * 1.65f, 34.0f, 55.0f);
    double dip = 0;
    float support = 0;
    if (strata > 0) {
        // 平面倾角叠加区域褶曲；同一软层跨过分区和区块仍可沿崖追踪。
        double const angle = 6.283185307 * noise::hashToUnit(static_cast<uint32_t>(seed));
        dip = 0.105 * (x * std::cos(angle) + z * std::sin(angle))
            + 18.0 * noise::perlin2D(x / 410.0, z / 410.0, seed ^ 0xD305u);
        support = noise::smoothstep(0.18f, 0.48f, noise::perlin2D(x / 33.0, z / 33.0, seed ^ 0xD306u));
    }
    int const reach = std::max(64, static_cast<int>(std::ceil(karst.rise / kStepY)) * kStepY);
    int const firstY = surf > 0 ? 56 : std::max(56, surfaceY - reach);
    int const lastY = std::min(kMinY + (kGridY - 1) * kStepY, surfaceY + 40);
    float const ledgePhase = warp * wall.steep > 0
        ? 2.5f * noise::perlin2D(x / 90.0, z / 90.0, seed ^ 0xD309u) : 0.0f;
    for (int y = firstY; y <= lastY; y += kStepY) {
        float& density = column[(y - kMinY) / kStepY];
        float const depth = static_cast<float>(surfaceY - y);
        float const band = 1.0f - noise::smoothstep(32, 64, std::abs(depth));
        float offset = 0;
        float erosion = karst.erosionAt(y, depth, seed);
        if (warp * wall.steep * band > 0) {
            float const fold = noise::fbm3D(x / 68.0, y / 22.0, z / 68.0, seed ^ 0xD308u, 3);
            float const shift = std::clamp(10.0f * std::sin(y / 10.0f + 3.0f * fold) + 15.0f * fold, -15.0f, 15.0f);
            offset += warp * shift;
            float const ledge = std::sin(y * 6.2831853f / 13.0f + ledgePhase);
            float const pit = noise::fbm3D(x / 20.0, y / 8.0, z / 20.0, seed ^ 0xD30Au, 2);
            offset += warp * (6.0f * noise::smoothstep(0.55f, 0.95f, ledge) + 6.0f * pit);
        }
        if (strata > 0 && band > 0) {
            float const layer = static_cast<float>(std::cos((y - dip) * 6.283185307 / period));
            float const soft = noise::smoothstep(-0.48f, 0.35f, layer);
            offset += strata * (6.0f * (1 - soft) - 14.0f * soft * (1 - support));
            if (depth >= 8) erosion = std::max(erosion, strata * soft * (1 - support) * band);
        }
        density += gradient * band * wall.steep * std::clamp(wall.displacedHeight(offset), -40.0f, 40.0f);
        if (density <= 0) continue;
        if (surf > 0 && y <= 72 && depth >= 8) {
            float const pocket = noise::perlin3D(x / 34.0, y / 24.0, z / 34.0, seed ^ 0xD303u);
            erosion = std::max(erosion, surf * noise::smoothstep(-0.38f, 0.22f, pocket) * (y == 72 ? 0.65f : 1.0f));
        }
        if (gorge > 0 && depth >= 8 && depth <= 48) {
            float const wobble = noise::perlin3D(x / 42.0, y / 24.0, z / 42.0, seed ^ 0xD304u);
            erosion = std::max(erosion, gorge * noise::smoothstep(-0.32f, 0.26f, wobble));
        }
        density = noise::lerp(density, -std::max(8.0f, density), erosion);
    }
}

namespace {

// 固定世界中心，完整轮廓落在自己的格点内。相邻区块对同一个要素使用同一个标高。
struct Site {
    int x, z;
    uint32_t hash;
    float draw(uint32_t n) const { return noise::hashToUnit(noise::rehash(hash, n)); }
};

Site siteAt(int x, int z, int spacing, int margin, uint64_t seed) {
    int const gx = static_cast<int>(std::floor(double(x) / spacing));
    int const gz = static_cast<int>(std::floor(double(z) / spacing));
    Site site{gx * spacing + margin, gz * spacing + margin, noise::cellHash2D(gx, gz, seed)};
    int const span = (spacing - 2 * margin) / 4;
    site.x += 4 * static_cast<int>(span * site.draw(1));
    site.z += 4 * static_cast<int>(span * site.draw(2));
    return site;
}

float groundY(BiomeTerrain const& t) { return 128 * (1 + t.offset); }

// 输入是到形状边缘的有符号距离（格）。保留负值外壳，让采样点之间的零交叉靠近几何边缘。
void addSolid(float& d, float inside) { d = std::max(d, 10 * inside); }
void cutSolid(float& d, float inside) { d = std::min(d, -10 * inside); }

struct Island {
    float radial = 2, centerY{}, upper{}, lower{};
};

Island islandAt(int x, int z, std::shared_ptr<Config const> const& cfg, uint64_t seed, OverworldNoises3d const& noises) {
    Site const site = siteAt(x, z, 320, 68, seed ^ 0xD453u);
    if (site.draw(3) >= 0.075f) return {};
    double const dx = x - site.x, dz = z - site.z;
    double const a = 6.283185307 * site.draw(4);
    double const rx = 28 + 21 * site.draw(5), rz = 20 + 12 * site.draw(6);
    float r = static_cast<float>(std::hypot((dx * std::cos(a) + dz * std::sin(a)) / rx,
                                            (dz * std::cos(a) - dx * std::sin(a)) / rz));
    if (r > 1.35f) return {};
    r += 0.12f * noise::perlin2D(x / 23.0, z / 23.0, site.hash);
    if (r > 1.16f) return {};
    auto at = [&](int ox, int oz) { return probeBiomeTerrain(cfg, site.x / 4 + ox, site.z / 4 + oz, seed, noises); };
    auto const t = at(0, 0);
    if (t.mountain + t.plateau < 0.60f || t.river > 0.15f || t.waterY || groundY(t) < 105) return {};
    float high = groundY(t);
    for (auto const& d : std::array<std::array<int,2>,4>{{{7,0},{-7,0},{0,7},{0,-7}}})
        high = std::max(high, groundY(at(d[0], d[1])));
    float const lower = 14 + 9 * site.draw(7), upper = 8 + 5 * site.draw(8);
    float const centerY = high + lower + 24 + 13 * site.draw(9);
    if (centerY + upper > 248) return {}; // 保留网格顶端的空气样本，不把岛压成平板。
    auto const local = probeBiomeTerrain(cfg, x / 4, z / 4, seed, noises);
    if (local.waterY || local.river > 0.12f) return {};
    return {r, centerY, upper, lower};
}

} // namespace

void sculptVolumeLandforms(float* col, int x, int z, int surfaceY, DensitySculptProbe const& p,
    std::shared_ptr<Config const> const& cfg, uint64_t seed, OverworldNoises3d const& noises) noexcept {
    // 石林按岩带成簇，每根柱有独立基准、半径、倾斜方向和尖顶，不把整列地表抬高。
    auto const pillar = siteAt(x, z, 48, 14, seed ^ 0xD451u);
    float const px = static_cast<float>(x - pillar.x), pz = static_cast<float>(z - pillar.z);
    float root = 0, tip = 0, radius = 0;
    if (p.spires > 0.08f && std::hypot(px, pz) < 15) {
        auto const pc = probeDensitySculpt(cfg, pillar.x / 4, pillar.z / 4, seed, noises);
        float const belt = noise::smoothstep(-0.18f, 0.20f, noise::perlin2D(pillar.x / 120.0, pillar.z / 75.0, seed ^ 0xD455u));
        if (pillar.draw(3) < belt * pc.spires) {
            float const anchor = groundY(probeBiomeTerrain(cfg, pillar.x / 4, pillar.z / 4, seed, noises));
            root = std::min(static_cast<float>(surfaceY), anchor) - 13;
            tip = std::min(248.0f, anchor + 24 + 40 * pillar.draw(4));
            radius = (6 + 4 * pillar.draw(5)) * noise::smoothstep(0.08f, 0.50f, p.spires);
        }
    }

    // 二维椭圆拱洞沿岩壁法线贯穿拱身；拱顶和两墩是独立的实体场，不依赖恰好存在的山峰。
    auto const arch = siteAt(x, z, 128, 40, seed ^ 0xD452u);
    float u = 0, v = 0, base = 0, span = 0, height = 0, thick = 0;
    if (p.seaArch + p.cuestaArch > 0.08f && arch.draw(3) < 0.42f && std::hypot(x - arch.x, z - arch.z) < 39) {
        auto const ap = probeDensitySculpt(cfg, arch.x / 4, arch.z / 4, seed, noises);
        bool const coast = ap.seaArch > 0.35f;
        if (coast || ap.cuestaArch > 0.45f) {
            float const anchor = groundY(probeBiomeTerrain(cfg, arch.x / 4, arch.z / 4, seed, noises));
            double const angle = 6.283185307 * arch.draw(4);
            u = static_cast<float>((x - arch.x) * std::cos(angle) + (z - arch.z) * std::sin(angle));
            v = static_cast<float>((z - arch.z) * std::cos(angle) - (x - arch.x) * std::sin(angle));
            base = coast ? 60.0f : anchor - 17;
            span = 17 + 11 * arch.draw(5);
            height = 19 + 11 * arch.draw(6);
            thick = 7 + 4 * arch.draw(7);
        }
    }
    auto const island = islandAt(x, z, cfg, seed, noises);
    bool const opening = p.openingRoof > p.openingFloor;
    if (!opening && p.shattered <= 0 && !radius && !span && island.radial > 1.16f) return;
    // 5×5×41 覆盖 Y=-64..256，顶层密度保持原样。大尺度实体和洞都至少跨两个垂直采样间隔。
    for (int gy = 1; gy < 40; ++gy) {
        int const y = -64 + 8 * gy;
        float& d = col[gy];
        float const depth = static_cast<float>(surfaceY - y);
        if (p.shattered > 0 && y > 48 && std::abs(depth) < 58) {
            float const band = 1 - noise::smoothstep(27, 58, std::abs(depth));
            float const fold = noise::fbm3D(x / 54.0, y / 24.0, z / 49.0, seed ^ 0xD454u, 3);
            // 横向连续、纵向反复变号：低 factor 下能长出岩棚与反坡，而非平移整面崖壁。
            d += 150 * p.shattered * band * (fold + 0.32f * std::sin(y / 8.0f + 4 * fold));
        }
        if (radius > 0 && y >= root - 8 && y <= tip + 8 && tip > root) {
            float const t = noise::clamp01((y - root) / (tip - root));
            float const r = radius * (1.16f - 0.77f * t * t);
            float const shaft = r - std::hypot(px - t * (pillar.draw(6) - 0.5f) * 7,
                                               1.12f * pz - t * (pillar.draw(7) - 0.5f) * 7);
            addSolid(d, std::min({shaft, tip - y, y - root}));
        }
        if (span && std::abs(u) < span + 5 && std::abs(v) < thick + 17 && y >= std::min(base - 8, surfaceY - 8.0f)
            && y < base + height + 12) {
            float const dy = std::max(0.0f, y - base);
            float const outer = (1 - std::hypot(u / span, dy / height)) * height;
            float const body = std::min({outer, thick - std::abs(v), y - std::min(base - 4, surfaceY - 6.0f)});
            addSolid(d, body);
            float const hole = (1 - std::hypot(u / (span - 7), (y - base - 2) / (height - 9))) * (height - 9);
            if (hole > -4) cutSolid(d, std::min(hole, thick + 13 - std::abs(v)));
        }
        if (island.radial < 1.16f && y > surfaceY + 12 && std::abs(y - island.centerY) < island.lower + 8) {
            float const dy = y - island.centerY;
            float const side = dy >= 0 ? island.upper : island.lower;
            float const inside = (1 - std::hypot(island.radial, dy / side)) * side;
            addSolid(d, inside);
        }
        if (opening && y >= p.openingFloor - 8 && y <= p.openingRoof + 8)
            cutSolid(d, std::min(y - p.openingFloor, p.openingRoof - y));
    }
}

bool isIslandStone(int x, int y, int z, std::shared_ptr<Config const> const& cfg,
                   uint64_t seed, OverworldNoises3d const& noises) noexcept {
    auto const site = islandAt(x, z, cfg, seed, noises);
    return site.radial < 1.18f && y >= site.centerY-site.lower-8 && y <= site.centerY+site.upper+8;
}

} // namespace terra_reshape::worldgen
