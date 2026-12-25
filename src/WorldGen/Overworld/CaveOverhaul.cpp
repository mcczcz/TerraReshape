#include "WorldGen/Overworld/CaveOverhaul.h"

#include "Config/Config.h"
#include "WorldGen/Overworld/VolumeLandforms.h"
#include "ll/api/memory/Hook.h"
#include "Core/Noise/Noise.h"
#include "Core/WorldContext.h"
#include "WorldGen/Overworld/MacroTerrain.h"
#include "mc/world/level/ChunkPos.h"
#include "mc/world/level/levelgen/v1/ChunkLocalNoiseCache.h"
#include "mc/world/level/levelgen/v1/OverworldGeneratorMultinoise.h"
#include "mod/Global.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>

namespace terra_reshape::worldgen {

std::optional<BreachSite> BreachSite::sample(
    std::shared_ptr<Config const> const& config, int wx, int wz, uint64_t seed, OverworldNoises3d const& noises
) noexcept {
    auto const& caves = config->caves;
    if (!config->landforms.enabled || !config->overworld.enabled || !caves.enabled || caves.cavernStrength <= 0
        || !isOverworldMacroHookActive() || !isOverworldCaveHookActive()) return {};
    // 厅室完整落在自己的 128 格网格中，所有生成阶段从同一中心判断地貌和标高。
    int const cx = wx >> 7, cz = wz >> 7;
    auto const h = noise::cellHash2D(cx, cz, seed ^ 0xCAFE106u);
    int const x = cx * 128 + 44 + 4 * static_cast<int>(noise::rehash(h, 1) % 11);
    int const z = cz * 128 + 44 + 4 * static_cast<int>(noise::rehash(h, 2) % 11);
    if (std::abs((wx & ~15) + 8 - x) > 48 || std::abs((wz & ~15) + 8 - z) > 48) return {};
    auto const probe = probeDensitySculpt(config, x / 4, z / 4, seed, noises);
    bool const karst = probe.sinkholeFloor > 0.34f;
    bool const fault = probe.faultFloor > 0.25f;
    auto const t = probeBiomeTerrain(config, x / 4, z / 4, seed, noises);
    // 不在山口路面、天然桥面和已经掏空的塌陷厅上再开侧洞或竖井。
    if (t.pass > 0.35f || t.wonder == NaturalWonder::StoneBridge || t.wonder == NaturalWonder::Collapse) return {};
    float const rim = 128.0f * (1.0f + t.offset);
    if (config->overworld.volumetricTerrain && !karst && !fault && rim > 94 && rim < 244
        && (t.mountain + t.plateau + probe.cuestaArch + probe.shattered > 0.45f)
        && !t.waterY && t.river < 0.18f && noise::hashToUnit(h) < 0.26f * std::min(1.0f, caves.cavernStrength / 0.35f)) {
        // 从同一固定厅室向八个方向找下坡，侧洞唇一直切到坡外，而不是开成山顶天坑。
        int ex = 0, ez = 0;
        float outlet = rim;
        constexpr int dirs[][2] = {{32,0},{-32,0},{0,32},{0,-32},{24,24},{24,-24},{-24,24},{-24,-24}};
        for (auto const& d : dirs) {
            auto const foot = probeBiomeTerrain(config, (x+d[0])/4, (z+d[1])/4, seed, noises);
            float const y = 128 * (1 + foot.offset);
            if (y < outlet && y > 66 && !foot.waterY && foot.river < 0.18f) { ex=d[0]; ez=d[1]; outlet=y; }
        }
        if (rim - outlet >= 22) {
            float const hallY = std::min(rim - 27, outlet + 2);
            return BreachSite{x, z, rim, hallY, 17, 11, 9, false, float(ex), float(ez), outlet + 5};
        }
    }
    float const chance = karst ? 0.80f : fault ? 0.52f : probe.plain > 0.75f ? 1.0f / 256.0f : 0.0f;
    if (noise::hashToUnit(h) >= chance * std::min(1.0f, caves.cavernStrength / 0.35f)) return {};
    if (rim < 60 || t.waterY > 0 || t.river > 0.18f || (!karst && !fault && rim > 96)) return {};
    float const height = 15.0f + 5.0f * noise::hashToUnit(noise::rehash(h, 3));
    float const floor = static_cast<float>(std::clamp(caves.bedrockFloorY, -60, 0));
    float const hallY = std::max(floor + height + 9, rim - 50 - 16 * noise::hashToUnit(noise::rehash(h, 4)));
    float const radius = 26.0f + 9.0f * noise::hashToUnit(noise::rehash(h, 5));
    float const mouth = 13.0f + 5.0f * noise::hashToUnit(noise::rehash(h, 6));
    bool const wet = static_cast<int>(noise::rehash(h, 7) % 100)
                   < std::clamp(config->decoration.waterfallChance, 0, 100) * (karst ? 4 : 1);
    return BreachSite{x, z, rim, hallY, radius, height, mouth, wet};
}

float BreachSite::hallDistance(int wx, int y, int wz) const noexcept {
    float const dx = (wx - x) / hallRadius, dz = (wz - z) / (0.84f * hallRadius);
    float const dy = (y - hallY) / hallHeight;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

float BreachSite::opening(int wx, int y, int wz) const noexcept {
    float const hall = 1.0f - noise::smoothstep(0.88f, 1.10f, hallDistance(wx, y, wz));
    if (exitX || exitZ) {
        float const dx = static_cast<float>(wx - x), dz = static_cast<float>(wz - z);
        float const u = noise::clamp01((dx * exitX + dz * exitZ) / (exitX * exitX + exitZ * exitZ));
        float const axisY = noise::lerp(hallY, exitY, u);
        float const d = std::hypot(std::hypot(dx - u * exitX, dz - u * exitZ) / mouth, (y - axisY) / (mouth + 2));
        return std::max(hall, 1 - noise::smoothstep(0.76f, 1.18f, d));
    }
    if (y < hallY) return hall;
    float const radius = noise::lerp(7.0f, mouth, noise::smoothstep(hallY + hallHeight, rimY, static_cast<float>(y)));
    // 漏斗偏向一侧展开，东侧岩壁下方直接连到大厅，给瀑布留出连续落差。
    float const d = std::hypot(wx - x + radius - 7.0f, (wz - z) * 1.12f);
    return std::max(hall, 1.0f - noise::smoothstep(radius - 2, radius + 2, d));
}

float CaveSection::opening(float y) const noexcept {
    if (weight <= 0) return 0;
    return weight * (1 - noise::smoothstep(0.58f, 1.22f, std::abs(y - centerY) / halfHeight));
}

float GeologicCaves::opening(float y) const noexcept {
    float result = 0;
    for (auto const& layer : layers) result = std::max(result, layer.opening(y));
    return result;
}

namespace {
void sampleExpedition(GeologicCaves& out, std::shared_ptr<Config const> const& cfg, int x, int z,
                      uint64_t seed, OverworldNoises3d const& noises, BiomeTerrain const& terrain);
}

GeologicCaves GeologicCaves::sample(
    std::shared_ptr<Config const> const& config, int x, int z, uint64_t seed, OverworldNoises3d const& noises
) noexcept {
    GeologicCaves result;
    auto const& cfg = config->caves;
    auto const t = probeBiomeTerrain(config, x / 4, z / 4, seed, noises);
    auto const p = probeDensitySculpt(config, x / 4, z / 4, seed, noises);
    auto field = [&](double scale, uint64_t salt) {
        return noise::perlin2D(x / scale, z / scale, noise::deriveSeed(seed, salt));
    };
    auto ribbon = [](float fieldValue, float width) {
        return 1 - noise::smoothstep(width * 0.45f, width * 1.45f, std::abs(fieldValue));
    };
    auto add = [&](CaveLayer layer, float center, float radius, float weight) {
        if (weight <= 0.001f) return;
        result.layers[static_cast<size_t>(layer)] = {center, radius, noise::clamp01(weight)};
        result.top = std::max(result.top, center + 1.22f * radius);
    };
    float const tube = std::sqrt(std::clamp(cfg.networkStrength, 0.0f, 1.0f) / 0.35f);
    float const hall = std::sqrt(std::clamp(cfg.cavernStrength, 0.0f, 1.0f) / 0.35f);
    float const crack = std::sqrt(std::clamp(cfg.fissureStrength, 0.0f, 1.0f) / 0.25f);
    float const ground = 128 * (1 + t.offset);
    if (config->coast.enabled && p.surfErosion > 0 && tube > 0) {
        // 在已有的迎浪侵蚀凹口后方延伸，限定在海平面附近的厚岩体内。
        add(CaveLayer::SeaCave, 64, 6 + 3 * tube, noise::smoothstep(0.10f, 0.50f, p.surfErosion)
            * ribbon(field(58, 0xCAFE301u), 0.16f * tube));
    }
    if (!config->landforms.enabled) return result;

    if (t.karst > 0.12f) {
        float const karst = noise::smoothstep(0.12f, 0.62f, t.karst);
        float const streamY = 24 + 6 * field(150, 0xCAFE302u);
        // 复用洞底水道的中心线，河谷下方另有分支，天坑底部向上扩厅。
        if (tube > 0) {
            float const line = ribbon(field(48, 0xD39Bu), 0.16f * tube);
            float const river = noise::smoothstep(0.22f, 0.82f, t.river);
            add(CaveLayer::KarstStream, streamY, 6 + tube * (4 + 4 * river), karst * std::max(line, river));
        }
        if (hall > 0) {
            float const sink = noise::smoothstep(0.06f, 0.48f, p.sinkholeFloor);
            add(CaveLayer::SinkholeHall, streamY + 8, 9 + 13 * hall, karst * sink * hall);
        }
    }
    float const cone = noise::smoothstep(0.06f, 0.45f, t.volcanic + t.crater);
    if (cone > 0) {
        float const level = 32 + 0.32f * std::max(0.0f, ground - 72);
        if (tube > 0) add(CaveLayer::LavaTube, level, 5 + 3 * tube,
            cone * ribbon(field(92, 0xCAFE303u), 0.105f * tube));
        if (hall > 0) add(CaveLayer::MagmaChamber, level - 10, 10 + 12 * hall,
            cone * noise::smoothstep(0.02f, 0.44f, t.crater) * hall);
    }

    auto const climate = withMountainRain(sampleProvinceClimate(noises, seed, x, z), t.rain);
    float const snow = t.mountain * noise::smoothstep(132, 200, ground + 50 * climate.cold);
    float const ice = noise::smoothstep(0.10f, 0.55f, std::max(t.glacier, snow));
    if (ice > 0) {
        float const level = std::min(ground, 248.0f) - 44;
        if (tube > 0) add(CaveLayer::IceTunnel, level, 6 + 3 * tube,
            ice * ribbon(field(80, 0xCAFE304u), 0.13f * tube));
        if (crack > 0) add(CaveLayer::IceCrack, level - 8, 14 + 12 * crack,
            ice * noise::smoothstep(0.04f, 0.44f, p.faultFloor) * crack);
    }
    if (p.faultFloor > 0 && crack > 0) {
        float const fault = (1 - ice) * noise::smoothstep(0.08f, 0.52f, p.faultFloor);
        add(CaveLayer::Fault, 4, 32 + 15 * crack, fault * ribbon(field(132, 0xCAFE305u), 0.074f * crack));
    }
    if (tube > 0) {
        float const dry = noise::smoothstep(0.20f, 0.68f, std::max(t.badlands, climate.hotDry));
        if (dry > 0) add(CaveLayer::Sandstone, 32 + 8 * field(110, 0xCAFE306u), 4 + 2 * tube,
            dry * (1 - cone) * ribbon(field(72, 0xCAFE307u), 0.18f * tube));
        if (t.plateau > 0.16f) {
            float const shelf = noise::smoothstep(0.16f, 0.66f, t.plateau);
            float const dip = 5 * field(180, 0xCAFE308u);
            add(CaveLayer::LowerShelf, 64 + dip, 5 + 2 * tube,
                shelf * ribbon(field(96, 0xCAFE309u), 0.15f * tube));
            add(CaveLayer::UpperShelf, 96 + dip, 5 + 2 * tube,
                shelf * ribbon(field(112, 0xCAFE30Au), 0.14f * tube));
        }
    }
    if (cfg.expeditions && hall > 0) sampleExpedition(result, config, x, z, seed, noises, t);
    return result;
}

namespace {

using DensityGrid = Util::MultidimensionalArray<float, 5, 5, 41>;
bool                  gDensityHookActive = false;
std::atomic<uint64_t> gChunksProcessed{0};
std::atomic<uint64_t> gCellsCarved{0};

constexpr int kGridX  = 5;
constexpr int kGridZ  = 5;
constexpr int kGridY  = 41;
constexpr int kMinY   = -64;
constexpr int kStepXZ = 4;
constexpr int kStepY  = 8;

struct Passage {
    float centerY;
    float halfHeight;
    float lateral;

    float opening(float y) const noexcept {
        float const dy = (y - centerY) / halfHeight;
        return 1.0f - noise::smoothstep(0.45f, 1.65f, lateral * lateral + dy * dy);
    }
};

// 沿扭曲后的沃罗诺伊边界开洞，边界在交点自然分叉。宽度、标高只需每列采样一次。
Passage samplePassage(int x, int z, uint64_t seed, float level, double spacing, float strength, float region) {
    auto const [u, v] = noise::domainWarp2D(x, z, seed, 1.0 / 64.0, 27.0);
    auto const cells = noise::worley2D(u / spacing, v / spacing, seed);
    float const distance = cells.edge() * static_cast<float>(spacing * 0.5);
    float const rise = noise::perlin2D(u / 96.0, v / 96.0, seed ^ 0x51u);
    float const swell = noise::perlin2D(u / 47.0, v / 47.0, seed ^ 0x52u);
    float const hall = noise::smoothstep(0.32f, 0.62f, swell + 0.22f * region + 0.30f * strength);
    float const size = std::sqrt(strength / 0.35f);
    float const width = size * (5.5f + 2.0f * swell + 11.0f * hall);
    float const height = (6.0f + 3.0f * size + 7.0f * hall);
    return {level + 20.0f * rise, height, distance / width};
}

struct CaveNetwork {
    Passage upper, lower;
    float shaft;

    float opening(float y) const noexcept {
        float const passage = std::max(upper.opening(y), lower.opening(y));
        return y >= lower.centerY && y <= upper.centerY ? std::max(passage, shaft) : passage;
    }
};

CaveNetwork sampleNetwork(int x, int z, uint64_t seed, float strength, float region) {
    auto const upper = samplePassage(x, z, seed, 20.0f, 176.0, strength, region);
    auto const lower = samplePassage(x, z, seed ^ 0x78u, -25.0f, 148.0, strength, region);
    // 只在两条通道上下交叠的地方贯通，避免孤立竖井。
    float const overlap = std::max(upper.lateral, lower.lateral);
    float const radius = 0.40f + 0.55f * strength + 0.35f * region;
    float const shaft = 1.0f - noise::smoothstep(radius - 0.25f, radius + 0.25f, overlap);
    return {upper, lower, shaft};
}

// 每个 384 格区域的中央 128 格格子可能有原生天坑或山腰侧洞。优先借用它作为入口。
struct Expedition {
    int x{}, z{}, dx{}, dz{};
    CaveLayer kind{CaveLayer::Count};
    float upper{}, lower{}, mouthY{}, endU{}, endV{}, endY{};
    bool breach{};
};

Expedition planExpedition(std::shared_ptr<Config const> const& config, int cx, int cz, uint64_t seed,
                          OverworldNoises3d const& noises) {
    auto const& cfg = config->caves;
    auto const h = noise::cellHash2D(cx, cz, seed ^ 0xCAFE401u);
    int const mx = cx * 384 + 192, mz = cz * 384 + 192;
    auto const breach = BreachSite::sample(config, mx, mz, seed, noises);
    if (!breach && noise::hashToUnit(h) > std::min(0.78f, cfg.cavernStrength * 1.35f)) return {};
    Expedition site;
    site.x = breach ? breach->x : mx + 4 * (int(noise::rehash(h, 1) % 11) - 5);
    site.z = breach ? breach->z : mz + 4 * (int(noise::rehash(h, 2) % 11) - 5);
    auto const center = probeBiomeTerrain(config, site.x / 4, site.z / 4, seed, noises);
    float const ground = 128 * (1 + center.offset);
    if (ground < 68 || center.waterY || center.lakeShore || center.river > 0.28f) return {};
    auto const climate = withMountainRain(sampleProvinceClimate(noises, seed, site.x, site.z), center.rain);
    site.kind = center.karst > 0.3f || climate.wet > 0.56f ? CaveLayer::HangingGarden
              : center.mountain > 0.25f || center.volcanic > 0.24f || h % 3 == 0 ? CaveLayer::RiftBridge
              : CaveLayer::PillarHall;
    site.upper = std::min(22.0f, ground - cfg.surfaceShellBlocks - 28);
    site.lower = std::max(-25.0f, float(cfg.bedrockFloorY + 19));
    if (site.upper < site.lower + 24) return {};

    // 在四个朝向中选择较低的干燥坡脚。高山上没有合适出口时保留完全地下的洞区。
    int const first = noise::rehash(h, 3) % 4;
    constexpr int dirs[][2] = {{1,0},{0,1},{-1,0},{0,-1}};
    site.dx = dirs[first][0];
    site.dz = dirs[first][1];
    if (breach && breach->hallY < site.upper + 110) {
        site.breach = true;
        site.mouthY = breach->hallY;
    } else {
        for (int n = 0; n < 4; ++n) {
            auto const& d = dirs[(first + n) % 4];
            int const qx = site.x / 4 - d[0] * 30, qz = site.z / 4 - d[1] * 30;
            auto const t = probeBiomeTerrain(config, qx, qz, seed, noises);
            float const y = 128 * (1 + t.offset);
            if (y < 71 || y > 105 || t.waterY || t.lakeShore || t.river > 0.08f || t.pass > 0.25f
                || t.wonder != NaturalWonder::None || (site.mouthY && y >= site.mouthY)) continue;
            site.dx = d[0];
            site.dz = d[1];
            site.mouthY = y;
        }
    }
    // 下层尽端寻找真实的深层洞网中心线，找不到时以盲厅收尾。
    if (cfg.networkStrength > 0) {
        auto const key = noise::deriveSeed(seed, 0xCAFE107ull) ^ 0x78u;
        float best = 0.88f;
        for (int u = 76; u <= 132; u += 8) {
            for (int v = -48; v <= 48; v += 12) {
                auto const pass = samplePassage(site.x + site.dx*u - site.dz*v, site.z + site.dz*u + site.dx*v,
                                                key, -25, 148, cfg.networkStrength, 0);
                float const score = pass.lateral + 0.004f * std::abs(v);
                if (score >= best || pass.centerY < cfg.bedrockFloorY + 12) continue;
                best = score;
                site.endU = float(u);
                site.endV = float(v);
                site.endY = pass.centerY;
            }
        }
    }
    return site;
}

void sampleExpedition(GeologicCaves& out, std::shared_ptr<Config const> const& cfg, int x, int z,
                      uint64_t seed, OverworldNoises3d const& noises, BiomeTerrain const& terrain) {
    int const cx = int(std::floor(x / 384.0)), cz = int(std::floor(z / 384.0));
    struct Cache {
        std::shared_ptr<Config const> config;
        OverworldNoises3d const* noises{};
        uint64_t seed{};
        int x{}, z{};
        Expedition site{};
    };
    thread_local std::array<Cache, 16> slots{};
    auto& cache = slots[(unsigned(cx) & 3) * 4 + (unsigned(cz) & 3)];
    if (cache.config != cfg || cache.noises != &noises || cache.seed != seed || cache.x != cx || cache.z != cz)
        cache = {cfg, &noises, seed, cx, cz, planExpedition(cfg, cx, cz, seed, noises)};
    auto const& site = cache.site;
    if (site.kind == CaveLayer::Count) return;
    float const u = float((x - site.x) * site.dx + (z - site.z) * site.dz);
    float const v = float((z - site.z) * site.dx - (x - site.x) * site.dz);
    if (std::abs(u) > 152 || std::abs(v) > 90) return;
    float const bend = noise::perlin2D(x / 48.0, z / 48.0, seed ^ 0xCAFE402u);
    float const scale = std::clamp(std::sqrt(cfg->caves.cavernStrength / 0.35f), 0.45f, 1.3f);
    auto add = [&](CaveLayer kind, float y, float radius, float cover) {
        auto& layer = out.layers[size_t(kind)];
        if (cover <= layer.weight) return;
        layer = {y, radius, cover};
        out.top = std::max(out.top, y + 1.22f * radius);
    };
    float const across = v + 12 * bend;
    float const r = std::hypot(u / 76, across / 42) + 0.12f * bend;
    float const roof = std::sqrt(std::max(0.0f, 1 - r * r));
    float const cover = 1 - noise::smoothstep(0.80f, 1.04f, r);
    if (cover > 0) {
        float height = 9 + 16 * roof * scale;
        float keep = 1;
        if (site.kind == CaveLayer::PillarHall) {
            float const rock = noise::worley2D(x / 31.0, z / 31.0, seed ^ 0xCAFE403u).f1;
            keep = noise::smoothstep(0.12f, 0.27f, rock + 0.06f * bend);
        } else if (site.kind == CaveLayer::HangingGarden) {
            height -= 7 * noise::smoothstep(0.38f, 0.62f, r);
        }
        add(site.kind, site.upper + 5 * bend, height, cover * keep);
    }
    if (cfg->caves.networkStrength <= 0) return;
    float const lower = site.lower + 4 * bend;
    float const cut = std::hypot((u - 9) / 72, across / 18);
    add(CaveLayer::DeepGallery, lower, 10 + 3 * scale, 1 - noise::smoothstep(0.70f, 1.1f, cut));
    if (site.kind == CaveLayer::RiftBridge) {
        // 中间保留一道横跨深谷的岩梁，岩梁两侧打通上下两层。
        float const gap = noise::smoothstep(4, 13, std::abs(u + bend * 8));
        add(CaveLayer::Fault, (site.upper + lower) / 2, 29, gap * (1 - noise::smoothstep(0.48f, 0.89f, cut)));
    }
    auto path = [&](CaveLayer kind, float ax, float az, float ay, float bx, float bz, float by, float width) {
        float const dx = bx - ax, dz = bz - az;
        float const t = noise::clamp01(((u - ax)*dx + (v - az)*dz) / (dx*dx + dz*dz));
        float const d = std::hypot(u - ax - t*dx, v - az - t*dz) + 2 * bend;
        add(kind, noise::lerp(ay, by, t), 9.5f, 1 - noise::smoothstep(width * 0.55f, width * 1.35f, d));
    };
    // 沿洞厅外壁盘降，绕开中部的悬崖。
    float const mid = (site.upper + site.lower) * 0.5f;
    path(CaveLayer::Ramp, -52, 0, site.upper, -38, 39, site.upper - 9, 10);
    path(CaveLayer::Ramp, -38, 39, site.upper - 9, 22, 44, mid - 5, 10);
    path(CaveLayer::Ramp, 22, 44, mid - 5, 55, 0, site.lower, 10);
    if (site.endU) path(CaveLayer::Ramp, 55, 0, site.lower, site.endU, site.endV, site.endY, 9);
    if (!site.mouthY) return;
    float const y = site.mouthY;
    if (site.breach) {
        path(CaveLayer::Mouth, 0, 0, y, -30, -51, noise::lerp(y, site.upper, 0.36f), 10);
        path(CaveLayer::Mouth, -30, -51, noise::lerp(y, site.upper, 0.36f), -83, -41,
             noise::lerp(y, site.upper, 0.68f), 10);
    } else {
        path(CaveLayer::Mouth, -120, 0, y, -83, -41, noise::lerp(y, site.upper, 0.48f), 10);
    }
    path(CaveLayer::Mouth, -83, -41, noise::lerp(y, site.upper, site.breach ? 0.68f : 0.48f), -52, 0, site.upper, 10);
    out.surfaceEntry = out.layers[size_t(CaveLayer::Mouth)].weight > 0 && !site.breach
                    && !terrain.waterY && !terrain.lakeShore && terrain.river < 0.16f
                    && terrain.pass < 0.25f && terrain.wonder == NaturalWonder::None
                    && 128 * (1 + terrain.offset) >= 67;
}

LL_TYPE_INSTANCE_HOOK(
    DensityHook,
    ll::memory::HookPriority::Normal,
    OverworldGeneratorMultinoise,
    &OverworldGeneratorMultinoise::_generateDensityCellsForChunk,
    DensityGrid,
    ChunkPos const&             chunkPos,
    ChunkLocalNoiseCache const& noiseCache,
    NoodleCavifier*             noodleCavifier,
    OreVeinifier*               oreVeinifier
) {
    auto result = origin(chunkPos, noiseCache, noodleCavifier, oreVeinifier);

    auto const config = ConfigManager::getInstance().snapshot();
    auto const& cfg = config->caves;
    bool const sculptEnabled = config->overworld.enabled && (config->landforms.enabled || config->coast.enabled)
                            && isOverworldMacroHookActive();
    if (!config->enabled || (!cfg.enabled && !sculptEnabled) || chunkPosNeedsBlending(chunkPos)) {
        return result;
    }

    auto const& ctx = core::WorldContext::getInstance();
    auto const binding = ctx.find(this);
    uint64_t const seed = binding ? binding->seed : ctx.latestSeed(core::DimensionKind::Overworld);
    auto const* sculptNoises = sculptEnabled && binding ? binding->noises : nullptr;
    int const      baseBlockX    = chunkPos.x * 16;
    int const      baseBlockZ    = chunkPos.z * 16;
    int const      shellBlocks   = std::clamp(cfg.surfaceShellBlocks, 4, 64);
    int const      bedrockFloorY = std::clamp(cfg.bedrockFloorY, -60, 0);

    uint64_t const seedCavern  = noise::deriveSeed(seed, 0xCAFE101ull);
    uint64_t const seedCRegion = noise::deriveSeed(seed, 0xCAFE102ull);
    uint64_t const seedFissure = noise::deriveSeed(seed, 0xCAFE103ull);
    uint64_t const seedFMask   = noise::deriveSeed(seed, 0xCAFE104ull);
    uint64_t const seedPillar  = noise::deriveSeed(seed, 0xCAFE105ull);
    uint64_t const seedNetwork = noise::deriveSeed(seed, 0xCAFE107ull);
    float const networkStrength = std::clamp(cfg.networkStrength, 0.0f, 1.0f);
    int const firstLayer = (bedrockFloorY - kMinY) / kStepY + 1;
    std::array<float, kGridY> floorFades{};
    if (cfg.enabled) {
        for (int gy = firstLayer; gy < kGridY; ++gy) {
            floorFades[gy] = noise::smoothstep(bedrockFloorY, bedrockFloorY + 14, kMinY + gy * kStepY);
        }
    }

    uint64_t carvedInChunk = 0;
    auto const breach = sculptNoises
        ? BreachSite::sample(config, baseBlockX, baseBlockZ, seed, *sculptNoises) : std::nullopt;

    for (int gx = 0; gx < kGridX; ++gx) {
        int const wx = baseBlockX + gx * kStepXZ;
        for (int gz = 0; gz < kGridZ; ++gz) {
            int const wz      = baseBlockZ + gz * kStepXZ;
            float*    col     = result.data() + (gx * kGridZ + gz) * kGridY;

            // Find column's actual highest solid density cell (respects MacroTerrain & ocean bed).
            int surfaceY = kMinY;
            for (int gy = kGridY - 1; gy >= 0; --gy) {
                if (col[gy] > 0.0f) {
                    surfaceY = kMinY + gy * kStepY;
                    break;
                }
            }

            // 保护河湖床附近的原版密度，深处仍允许地下通道通过。
            auto const water = binding && binding->noises && config->overworld.enabled && surfaceY >= 40
                ? plannedWater(config, *binding->noises, wx, wz, seed) : WaterProfile{};
            if (sculptNoises && surfaceY >= 40 && !water.level) {
                auto const probe = probeDensitySculpt(config, wx / kStepXZ, wz / kStepXZ, seed, *sculptNoises);
                if (surfaceY >= 56) sculptSurfaceColumn(col, wx, wz, surfaceY, probe, config, seed, *sculptNoises);
                if (config->overworld.volumetricTerrain)
                    sculptVolumeLandforms(col, wx, wz, surfaceY, probe, config, seed, *sculptNoises);
            }

            if (breach && !water.level) {
                for (int gy = 0; gy < kGridY; ++gy) {
                    int const y = kMinY + gy * kStepY;
                    if (col[gy] <= 0 || y <= bedrockFloorY || y < breach->hallY - 1.1f * breach->hallHeight) continue;
                    float const opening = breach->opening(wx, y, wz);
                    col[gy] = noise::lerp(col[gy], -std::max(8.0f, col[gy]), opening);
                    if (col[gy] <= 0) ++carvedInChunk;
                }
            }

            // Skip oceans/low basins where there is no thick crust above bedrock floor.
            int const safeCeilingY = std::min(surfaceY - shellBlocks, 52);
            if (!cfg.enabled || safeCeilingY <= bedrockFloorY + 8) {
                continue;
            }

            // 洞厅与通道共用区域噪声。裂隙先判分区，区外无需再求裂隙线。
            float regionMask = 0.0f;
            if (cfg.cavernStrength > 0.0f || networkStrength > 0.0f) {
                float const regionRaw = noise::fbm2D(wx / 320.0, wz / 320.0, seedCRegion, 3);
                regionMask = noise::smoothstep(-0.10f, 0.45f, regionRaw);
            }
            float fissureMask = 0.0f;
            if (cfg.fissureStrength > 0.0f) {
                float const zone = noise::smoothstep(0.05f, 0.50f, noise::fbm2D(wx / 520.0, wz / 520.0, seedFMask, 2));
                if (zone > 1e-3f) {
                    float const line = std::abs(noise::fbm2D(wx / 240.0, wz / 240.0, seedFissure, 3));
                    fissureMask = (1.0f - noise::smoothstep(0.0f, 0.085f, line)) * zone;
                }
            }

            std::optional<CaveNetwork> network;
            if (networkStrength > 0.0f) {
                network = sampleNetwork(wx, wz, seedNetwork, networkStrength, regionMask);
                if (std::min(network->upper.lateral, network->lower.lateral) > 1.3f) network.reset();
            }
            GeologicCaves geology;
            if (sculptNoises && cfg.geology && surfaceY >= 40) {
                geology = GeologicCaves::sample(config, wx, wz, seed, *sculptNoises);
            }
            bool const hasCaverns = regionMask > 1e-3f && cfg.cavernStrength > 0.0f;
            bool const hasFissures = fissureMask > 1e-3f;
            if (!hasCaverns && !hasFissures && !network && !geology.top) {
                continue;
            }

            int const rockCeiling = surfaceY - shellBlocks;
            bool const entrance = geology.surfaceEntry && surfaceY >= 68;
            int const caveCeiling = hasCaverns || network ? safeCeilingY : std::min(safeCeilingY, 24);
            float pillarKeep = 0.0f;
            for (int gy = firstLayer; gy < kGridY; ++gy) {
                int const y = kMinY + gy * kStepY;
                if (water.level && y >= water.bed - std::max(8, shellBlocks)) break;
                if ((!entrance && y >= rockCeiling) || (y >= caveCeiling && y >= geology.top)) break;

                // Only carve existing solid rock (never touch already-air cells or weaken ocean floor).
                float const origDensity = col[gy];
                if (origDensity <= 0.0f) {
                    continue;
                }

                // Smooth vertical fade near bedrock floor and below surface shell.
                float const floorFade   = floorFades[gy];
                float const ceilingFade = 1.0f - noise::smoothstep(static_cast<float>(safeCeilingY - 16), static_cast<float>(safeCeilingY), static_cast<float>(y));
                float const vertGate    = floorFade * ceilingFade;
                float carve = 0.0f;

                // 1. Grand cathedral caverns (anisotropic 3D FBM: wide chambers, vaulted ceilings, organic pillars).
                if (hasCaverns && vertGate > 1e-3f) {
                    float const cav3D = noise::fbm3D(wx / 96.0, y / 44.0, wz / 96.0, seedCavern, 3, 2.05f, 0.5f);
                    float const hall  = noise::smoothstep(0.18f, 0.62f, cav3D);
                    if (hall > 0.0f) {
                        // 石柱系数在 [0.15, 1]，同列首次遇到洞厅时才采样。
                        if (pillarKeep == 0.0f) {
                            float const pillarNoise = noise::perlin2D(wx / 26.0, wz / 26.0, seedPillar);
                            pillarKeep = 1.0f - 0.85f * noise::smoothstep(0.56f, 0.76f, pillarNoise);
                        }
                        carve += hall * pillarKeep * regionMask * cfg.cavernStrength * 42.0f;
                    }
                }

                // 2. Deep tectonic fissures (tall narrow chasms in deep underground, Y < 20).
                if (hasFissures && y < 24 && y < safeCeilingY) {
                    float const depthBias = 1.0f - noise::smoothstep(-20.0f, 24.0f, static_cast<float>(y));
                    float const wobble    = noise::perlin3D(wx / 48.0, y / 36.0, wz / 48.0, seedFissure ^ 0x55AAu);
                    float const crack     = noise::smoothstep(-0.15f, 0.45f, fissureMask + wobble * 0.28f);
                    carve += crack * depthBias * cfg.fissureStrength * 48.0f;
                }

                // 按原岩密度塑形，让深层通道也能挖通。与已有洞穴取并集，不叠加扩大交界。
                if (network && y < safeCeilingY) {
                    float const opening = network->opening(static_cast<float>(y));
                    carve = std::max(carve, opening * (origDensity + std::max(8.0f, origDensity)));
                }
                carve *= vertGate;
                // 普通洞网仍在 Y52 以下。山体内的洞层按实测岩顶单独衰减。
                if (geology.top > 0 && y < geology.top) {
                    float const roof = noise::smoothstep(0, 12, static_cast<float>(rockCeiling - y));
                    // 只有入洞坡道可以穿过保护壳，洞厅与下层洞网仍服从正常岩顶限制。
                    float const entry = entrance ? geology.layers[size_t(CaveLayer::Mouth)].opening(float(y)) : 0;
                    float const opening = std::max(entry, geology.opening(float(y)) * roof) * floorFade;
                    carve = std::max(carve, opening * (origDensity + std::max(8.0f, origDensity)));
                }
                if (carve > 0.0f) {
                    float const nextDensity = origDensity - carve;
                    if (nextDensity < origDensity) {
                        col[gy] = std::max(nextDensity, -32.0f);
                        if (nextDensity <= 0.0f) {
                            ++carvedInChunk;
                        }
                    }
                }
            }
        }
    }

    if (cfg.enabled) gChunksProcessed.fetch_add(1, std::memory_order_relaxed);
    if (carvedInChunk > 0) {
        gCellsCarved.fetch_add(carvedInChunk, std::memory_order_relaxed);
    }
    return result;
}

} // namespace

void registerOverworldCaveHooks() {
    if (!gDensityHookActive) gDensityHookActive = DensityHook::hook() == 0;
}

void unregisterOverworldCaveHooks() {
    if (gDensityHookActive && DensityHook::unhook()) gDensityHookActive = false;
}

bool isOverworldCaveHookActive() noexcept { return gDensityHookActive; }

CaveTelemetry getOverworldCaveTelemetry() noexcept {
    return CaveTelemetry{
        gChunksProcessed.load(std::memory_order_relaxed),
        gCellsCarved.load(std::memory_order_relaxed),
    };
}

} // namespace terra_reshape::worldgen
