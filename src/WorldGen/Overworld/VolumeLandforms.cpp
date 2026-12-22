#include "WorldGen/Overworld/VolumeLandforms.h"
#include "WorldGen/Overworld/MacroTerrain.h"
#include "WorldGen/Overworld/TerrainVolume.h"
#include "Core/Noise/Noise.h"
#include <algorithm>
#include <array>
#include <cmath>

namespace terra_reshape::worldgen {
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

void removeDetachedStone(TerrainVolume const& volume, int baseX, int baseZ, std::vector<short>* heights,
    std::shared_ptr<Config const> const& cfg, uint64_t seed, OverworldNoises3d const& noises) {
    // 在三线性插值后的真实方块上做六邻接。只删完整观测到、四周为空气的小石块；
    // 接到区块边界或保护带的组件交给原版保留，不能把邻块中的桥墩判为悬空。
    std::array<float,25> patch{};
    bool any = false;
    for (int i = 0; i < 5; ++i) for (int j = 0; j < 5; ++j) {
        patch[i*5+j] = probeDensitySculpt(cfg, baseX/4+i, baseZ/4+j, seed, noises).shattered;
        any |= patch[i*5+j] > 0.12f;
    }
    if (!any) return;
    static auto* const air = Block::tryGetFromRegistry("minecraft:air").as_ptr();
    static auto* const stone = Block::tryGetFromRegistry("minecraft:stone").as_ptr();
    if (!air || !stone) return;
    int const lo = std::max(48, volume.bottom + 1), hi = std::min(255, volume.end - 2);
    if (lo >= hi) return;
    int const layers = hi - lo + 1;
    std::vector<uint8_t> visited(256 * layers);
    std::vector<int> component;
    std::array<bool,256> changed{};
    constexpr int steps[][3] = {{-1,0,0},{1,0,0},{0,-1,0},{0,1,0},{0,0,-1},{0,0,1}};
    for (int x = 1; x < 15; ++x) for (int z = 1; z < 15; ++z) {
        if (patch[((x+2)/4)*5+(z+2)/4] <= 0.12f) continue;
        for (int y = hi; y > lo; --y) {
            int const start = ((x*16+z)*layers) + y-lo;
            if (visited[start] || volume.at(x,y,z) != stone || volume.at(x,y-1,z) != air) continue;
            component.clear();
            component.push_back(start);
            visited[start] = 2; // 2：本次组件，1：已确定保留
            bool anchored = false;
            for (size_t i = 0; !anchored && component.size() <= 48 && i < component.size(); ++i) {
                int const n = component[i], c = n / layers, cy = lo + n % layers;
                for (auto const& dir : steps) {
                    int const xx = c/16+dir[0], yy = cy+dir[1], zz = c%16+dir[2];
                    if (xx < 0 || xx >= 16 || zz < 0 || zz >= 16 || yy < lo || yy > hi) { anchored=true; continue; }
                    auto* b = volume.at(xx,yy,zz);
                    if (b == air) continue;
                    if (b != stone) { anchored=true; continue; }
                    int const k = (xx*16+zz)*layers+yy-lo;
                    if (visited[k] == 1) { anchored=true; break; }
                    if (!visited[k]) { visited[k]=2; component.push_back(k); }
                }
            }
            for (int n : component) visited[n]=1;
            if (anchored || component.size() > 48) continue;
            // 岛的薄边可能与岛体仅对角邻接，即使小于清理阈值也不删。
            bool islandStone = false;
            for (int n : component) {
                int const c = n/layers, yy = lo+n%layers;
                auto const site = islandAt(baseX+c/16, baseZ+c%16, cfg, seed, noises);
                if (site.radial < 1.18f && yy >= site.centerY-site.lower-8 && yy <= site.centerY+site.upper+8) {
                    islandStone = true; break;
                }
            }
            if (islandStone) continue;
            for (int n : component) {
                int const c = n/layers;
                volume.at(c/16,lo+n%layers,c%16)=air;
                changed[c]=true;
            }
        }
    }
    if (heights && heights->size() >= 256)
        for (int c = 0; c < 256; ++c) if (changed[c])
            (*heights)[(c%16)*16+c/16] = static_cast<short>(volume.top(c/16,c%16,air)+1);
}

} // namespace terra_reshape::worldgen
