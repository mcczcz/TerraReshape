#include "WorldGen/Overworld/Hydrology.h"

#include "Core/Noise/Noise.h"
#include "WorldGen/Overworld/MacroTerrain.h"
#include <array>

namespace terra_reshape::worldgen {

float riverValleyMask(OverworldNoises3d const& noises, int x, int z, float offset, uint64_t seed) noexcept {
    float const band = noise::smootherstep(-0.65f, -0.58f, offset) * (1.0f - noise::smootherstep(-0.27f, -0.20f, offset));
    if (band == 0.0f) return 0.0f;
    // 沿任一横截面两岸均高于中心即可，纵向缓降的河床也能通过。
    // 相邻地形列经常复用同一侧岸高；格点之外的河网探针仍按实际坐标取样。
    struct BankSample {
        OverworldNoises3d const* noises{};
        uint64_t seed{};
        int x{}, z{};
        float offset{};
    };
    thread_local std::array<BankSample, 64 * 64> cache{};
    auto const bankHeight = [&](int bx, int bz) {
        auto& slot = cache[((static_cast<unsigned>(bz) >> 2) & 63u) * 64 + ((static_cast<unsigned>(bx) >> 2) & 63u)];
        if (slot.noises != &noises || slot.seed != seed || slot.x != bx || slot.z != bz) {
            slot = {&noises, seed, bx, bz, vanillaOffsetAt(noises, bx, bz)};
        }
        return slot.offset;
    };
    auto const banks = [&](int dx, int dz) {
        return std::min(bankHeight(x - dx, z - dz), bankHeight(x + dx, z + dz)) - offset;
    };
    float relief = std::max(banks(32, 0), banks(0, 32));
    if (relief < 0.035f) relief = std::max({relief, banks(24, 24), banks(24, -24)});
    if (relief < 0.035f) {
        // 宽谷中心在近处仍是平地，远岸较低的权重可限制对缓丘的干扰。
        float const wide = std::max({banks(72, 0), banks(0, 72), banks(52, 52), banks(52, -52)});
        relief = std::max(relief, 0.60f * wide);
    }
    return band * noise::smootherstep(0.003f, 0.035f, relief);
}

namespace {
constexpr int lakeGrid = 384;
constexpr float outerBank = 1.42f;

struct LakePlan {
    int x{}, z{}, level{};
    LakeKind kind{};
    double dx{}, dz{};
    float length{}, width{}, depth{}, rough{};
    bool linked{};
    uint32_t key{};
};

LakePlan planLake(std::shared_ptr<Config const> const& cfg, OverworldNoises3d const& noises,
                  int gx, int gz, uint64_t seed, uint32_t h) noexcept {
    auto unit = [h](uint32_t salt) { return noise::hashToUnit(noise::rehash(h, salt)); };
    int const cx = gx * lakeGrid + 192, cz = gz * lakeGrid + 192;
    // 仅在抽中的网格探测谷底。河道投影落在网格中央时优先选用，避免跨网格争用。
    bool const rivers = cfg->overworld.canyonDepth > 0;
    auto const anchor = rivers ? riverAnchorAt(cfg, noises, cx, cz, seed, 104) : RiverAnchor{};
    bool const linked = anchor.level >= 66 && anchor.level <= 264 && anchor.slope < 0.24f;
    int x = linked ? anchor.x : cx, z = linked ? anchor.z : cz;
    auto terrain = drainageTerrain(*cfg, noises, x, z, seed);
    auto height = [](MacroTerrainEval const& t) { return 128.0f * (1 + t.reshapedOffset); };
    if (!linked) {
        auto score = [&](MacroTerrainEval const& t) {
            return height(t) - 90 * t.biome.crater - 16 * t.biome.sinkholeFloor - 12 * t.sculpt.faultFloor;
        };
        for (int i = 0; i < 8; ++i) {
            double const a = (i + unit(1)) * 0.7853981634;
            int const px = cx + int(64 * std::cos(a)), pz = cz + int(64 * std::sin(a));
            auto t = drainageTerrain(*cfg, noises, px, pz, seed);
            if (height(t) >= 62 && score(t) < score(terrain)) {
                terrain = t;
                x = px;
                z = pz;
            }
        }
    }
    auto const& b = terrain.biome;
    float const ground = height(terrain);
    if (ground < 60 || ground > 268 || terrain.vanillaOffset < -0.55f || b.pass > 0.4f
        || b.wonder == NaturalWonder::StoneBridge || b.wonder == NaturalWonder::Collapse) return {};
    auto const climate = withMountainRain(sampleProvinceClimate(noises, seed, x, z), b.rain);
    // 八个方向测量鞍部和横坡。长轴沿谷底，连通湖沿河流切线。
    float low = ground + 500, high = -500, best = 1e6f;
    double angle = 0;
    for (int i = 0; i < 4; ++i) {
        double const a = (i + unit(2)) * 0.7853981634;
        int const ox = int(42 * std::cos(a)), oz = int(42 * std::sin(a));
        float const l = drainageSurfaceY(*cfg, noises, x - ox, z - oz, seed);
        float const r = drainageSurfaceY(*cfg, noises, x + ox, z + oz, seed);
        low = std::min({low, l, r});
        high = std::max({high, l, r});
        float const relief = std::abs(l - ground) + std::abs(r - ground);
        if (relief < best) { best = relief; angle = a; }
    }
    if (low < ground - (linked ? 22 : 10) || best > 56) return {};
    int const level = linked ? anchor.level : int(std::floor(std::clamp(low - 1, ground - 3, ground + 4)));
    if (level < 65 || level > 264 || std::abs(ground - level) > 14) return {};
    LakePlan p{x, z, level, LakeKind::Basin, linked ? anchor.dx : std::cos(angle),
               linked ? anchor.dz : std::sin(angle), 74, 54, 8, 0.32f, linked, h};
    if (b.crater > 0.16f && !linked && unit(7) < 0.55f) {
        // 仅部分封闭火口作为休眠火山，其余仍交给原有熔岩装饰。
        p.kind = LakeKind::Crater;
        p.length = 21 + 24 * b.crater; p.width = p.length * 0.88f; p.depth = 16; p.rough = 0.12f;
    } else if (b.volcanic > 0.46f || b.crater > 0.12f) {
        return {};
    } else if (b.province == Landform::Rift) {
        p.kind = LakeKind::Rift;
        p.length = 99; p.width = 23; p.depth = 22; p.rough = 0.18f;
    } else if (b.karst > 0.32f || b.sinkholeFloor > 0.1f) {
        p.kind = LakeKind::Karst;
        p.length = 28; p.width = 21; p.depth = 19; p.rough = 0.34f;
    } else if (b.glacier > 0.12f || b.subform == Subform::GlacialValley ||
               (b.mountain > 0.32f && (ground > 140 || climate.cold > 0.5f))) {
        p.kind = LakeKind::Cirque;
        p.length = 53; p.width = 38; p.depth = 15; p.rough = 0.24f;
    } else if (!linked && (b.playa > 0.1f || climate.hotDry > 0.4f) && climate.wet < 0.25f) {
        p.kind = LakeKind::Salt;
        p.depth = 3; p.rough = 0.38f;
    } else if (linked && (high - low > 10 || anchor.slope > 0.025f)) {
        p.kind = LakeKind::Dammed;
        p.length = 84; p.width = 32; p.depth = 13;
    } else if (!linked && low < ground - 5 && b.basin < 0.2f) {
        return {};
    }
    // 湖岸、外堤和溢流段均落在本格中。孤立湖避开河流，不能堵住经过的干流。
    float const margin = float(192 - std::max(std::abs(x - cx), std::abs(z - cz)));
    float const scale = std::min(0.78f + 0.38f * unit(3), (margin - 3) / (outerBank * (1 + p.rough) * p.length));
    p.length *= scale;
    p.width *= scale;
    p.depth *= 0.74f + 0.26f * unit(4);
    if (rivers && !linked && riverAnchorAt(cfg, noises, x, z, seed, int(p.length * 1.7f + 30)).level) return {};
    return p;
}
} // namespace

LakeColumn lakeAt(std::shared_ptr<Config const> const& config, OverworldNoises3d const& noises,
                  int x, int z, uint64_t seed) noexcept {
    if (!config->enabled || !config->overworld.enabled || config->decoration.tarnChance <= 0) return {};
    int const gx = int(std::floor(double(x) / lakeGrid)), gz = int(std::floor(double(z) / lakeGrid));
    auto const h = noise::cellHash2D(gx, gz, noise::deriveSeed(seed, 0x1A4E01u));
    if (int(h % 100) >= config->decoration.tarnChance) return {};
    struct Slot {
        std::shared_ptr<Config const> config;
        OverworldNoises3d const* noises{};
        uint64_t seed{};
        int x{}, z{};
        LakePlan plan{};
    };
    thread_local std::array<Slot, 16> cache;
    auto& slot = cache[(gx & 3) * 4 + (gz & 3)];
    if (slot.config != config || slot.noises != &noises || slot.seed != seed || slot.x != gx || slot.z != gz)
        slot = {config, &noises, seed, gx, gz, planLake(config, noises, gx, gz, seed, h)};
    auto const& p = slot.plan;
    if (!p.level) return {};
    double const u = ((x - p.x) * p.dx + (z - p.z) * p.dz) / p.length;
    double const v = ((z - p.z) * p.dx - (x - p.x) * p.dz) / p.width;
    float const radius = float(std::hypot(u, v));
    if (radius >= outerBank * (1 + p.rough)) return {};
    float const d = radius / (1 + p.rough * noise::fbm2D(u * 1.6, v * 1.6, p.key, 2, 2, 0.4f));
    if (d >= outerBank) return {};
    float const shelf = p.kind == LakeKind::Salt ? 0.20f : p.kind == LakeKind::Rift ? 0.61f : 0.40f;
    float bed = p.level - p.depth + (p.depth + 2) * noise::smootherstep(shelf, 1, d);
    // 只在宽阔的封闭山湖内保留孤峰，岸线和连通河槽仍沿用原湖盆。
    if (!p.linked && p.kind == LakeKind::Cirque && p.width >= 32 && noise::rehash(p.key, 19) % 4 == 0) {
        float const r = float(std::hypot(u - 0.09, v + 0.06)) + 0.06f * noise::perlin2D(u * 6, v * 6, p.key);
        float const summit = p.level + 14 + noise::rehash(p.key, 20) % 18;
        bed = noise::lerp(bed, summit, 1 - noise::smoothstep(0.04f, 0.47f, r));
    }
    LakeColumn lake{p.level, bed, 1 - noise::smootherstep(1.04f, outerBank, d), d < 1, d < 1.13f,
                    p.kind, p.linked, d};
    // 只在连通湖的岸带查实际有水的河槽。湖心保持原湖床，干谷和旧河湾不破堤。
    if (lake.connected && lake.distance >= 0.68f) {
        auto const river = riverStageAt(config, noises, x, z, seed);
        if (river.activeChannel) {
            lake.channelLevel = river.level;
            lake.channelDepth = river.depth;
        }
    }
    return lake;
}

int LakeColumn::waterLevel(int riverCeiling) const noexcept {
    if (!channelLevel) return level;
    // 湖内与岸顶维持同一水面，穿过外堤后逐渐恢复河道纵坡。
    int const riverY = std::clamp(riverCeiling, 63, channelLevel);
    return static_cast<int>(std::lround(noise::lerp(float(riverY), float(level), bank)));
}

float LakeColumn::bottomAt(int waterY) const noexcept {
    if (!channelLevel) return bedY;
    float const channelBed = static_cast<float>(waterY - channelDepth);
    return interior ? std::min(bedY, channelBed) : channelBed;
}

} // namespace terra_reshape::worldgen
