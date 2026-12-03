#include "WorldGen/Overworld/Coastline.h"

#include "Core/Noise/Noise.h"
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
    // 半径不超过 0.25 格距、抖动 ±0.3，3x3 邻域即可覆盖。
    for (int ox = -1; ox <= 1; ++ox) {
        for (int oz = -1; oz <= 1; ++oz) {
            uint32_t const h = noise::cellHash2D(cx + ox, cz + oz, seedPts);
            if (unit(h, 1u) >= 0.45f * presence) {
                continue;
            }
            double const px = static_cast<double>(cx + ox) + 0.5 + (noise::hashToUnit(h) - 0.5f) * 0.6;
            double const pz = static_cast<double>(cz + oz) + 0.5 + (unit(h, 4u) - 0.5f) * 0.6;
            float const  R  = 0.12f + 0.13f * unit(h, 2u);
            float const  d  = static_cast<float>(std::sqrt((px - gx) * (px - gx) + (pz - gz) * (pz - gz))) / R;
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
        case CoastStyle::Cliffs: {
            // 海崖：海平面一线陆侧陡然抬起，向内陆逐渐收回，岸线成为一道连续陡壁。
            float const landSide   = noise::smoothstep(-0.52f, -0.495f, c);
            float const inlandFade = (1.0f - noise::smoothstep(-0.38f, -0.22f, c)) * (1.0f - riverKeep);
            float const wobble =
                0.7f + 0.3f * noise::perlin2D(sx / 160.0, sz / 160.0, noise::deriveSeed(seed, 0xC0A5720ull));
            delta  += w * cfg.cliffHeight * amp * landSide * inlandFade * wobble;
            rugged += w * 0.6f * landSide * inlandFade;
            out.surfErosion += w * landSide * (1.0f - riverKeep) * (1.0f - noise::smoothstep(-0.49f, -0.43f, c))
                             * noise::smoothstep(0.0f, 0.08f, cfg.cliffHeight);
            break;
        }
        case CoastStyle::Stacks: {
            // 海蚀柱与离岸小岛：只在海平面以下的浅海带抬升，深海保持原状。
            float const seaBand = noise::smoothstep(-0.80f, -0.70f, c) * (1.0f - noise::smoothstep(-0.515f, -0.505f, c))
                                * (1.0f - riverKeep);
            if (seaBand > 1e-4f) {
                float const lift   = stackLift(sx, sz, vanillaY, amp, w, seed, cfg);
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

    out.offsetDelta = delta + stackDelta;
    out.rugged      = noise::clamp01(rugged);
    out.carveMix    = noise::clamp01(carveMix);
    out.carveY      = carveMix > 1e-4f ? carveYSum / carveMix : vanillaY;
    return out;
}

CoastShape evaluateOcean(double x, double z, uint64_t worldSeed, float vanillaY, OceanConfig const& cfg) noexcept {
    CoastWeights const pick{
        std::max(0.0f, cfg.plainWeight), 0.0f, 0.0f, 0.0f, std::max(0.0f, cfg.seamountWeight),
        std::max(0.0f, cfg.volcanicIslandWeight), std::max(0.0f, cfg.atollWeight), std::max(0.0f, cfg.trenchWeight)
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
    for (size_t i = 0; i < ocean.count; ++i) {
        SoftCell const& cell = ocean.cells[i];
        CoastStyle const style = pickStyle(unit(cell.hash, 1u), pick, total);
        out.weights[static_cast<size_t>(style)] += cell.weight;
        if (style == CoastStyle::Vanilla) continue;
        double const dx = (ocean.x - cell.px) / size, dz = (ocean.z - cell.pz) / size;
        float const r = static_cast<float>(std::hypot(dx, dz));
        float delta = 0.0f;
        switch (style) {
        case CoastStyle::Seamount:
        case CoastStyle::VolcanicIsland: {
            bool const island = style == CoastStyle::VolcanicIsland;
            float const radius = 0.22f + 0.10f * unit(cell.hash, 2u);
            float const cone = std::pow(noise::clamp01(1.0f - r / radius), 1.2f);
            float const summit = island ? noise::lerp(85.0f, 112.0f, unit(cell.hash, 3u))
                                        : noise::lerp(40.0f, 56.0f, unit(cell.hash, 3u));
            delta = cone * std::max(0.0f, summit - vanillaY);
            break;
        }
        case CoastStyle::Atoll: {
            float const radius = 0.17f + 0.04f * unit(cell.hash, 2u);
            float const ring = 1.0f - noise::smootherstep(0.012f, 0.065f, std::abs(r - radius));
            float const rimY = 63.0f + noise::perlin2D(dx * 14.0, dz * 14.0, seed);
            delta = ring * std::max(0.0f, rimY - vanillaY);
            break;
        }
        case CoastStyle::Trench: {
            double const angle = 3.14159265 * unit(cell.hash, 2u);
            double const u = dx * std::cos(angle) + dz * std::sin(angle);
            double const v = dz * std::cos(angle) - dx * std::sin(angle);
            float const bend = 0.055f * noise::perlin2D(v * 5.0, 0.0, noise::deriveSeed(seed, cell.hash));
            float const cut = 1.0f - noise::smootherstep(0.018f, 0.115f, static_cast<float>(std::abs(u + bend)));
            delta = cut * std::min(0.0f, -40.0f - vanillaY);
            break;
        }
        default:
            break;
        }
        out.offsetDelta += cell.weight * delta / kBlocksPerOffset;
    }
    return out;
}

} // namespace

CoastShape evaluateCoast(
    int x, int z, uint64_t seed, float vanillaOffset, CoastConfig const& cfg, OceanConfig const& ocean, float scale,
    OverworldNoises3d const* noises, float riverKeep
) noexcept {
    float const mix = ocean.enabled ? 1.0f - noise::smootherstep(-0.82f, -0.68f, vanillaOffset) : 0.0f;
    if (mix <= 0.0f) return evaluateShore(x, z, seed, vanillaOffset, cfg, scale, noises, riverKeep);
    CoastShape const deep = evaluateOcean(x / static_cast<double>(scale), z / static_cast<double>(scale), seed,
                                          (1.0f + vanillaOffset) * kBlocksPerOffset, ocean);
    if (mix >= 1.0f) return deep;
    CoastShape shore = evaluateShore(x, z, seed, vanillaOffset, cfg, scale, noises, riverKeep);
    for (size_t i = 0; i < shore.weights.size(); ++i) {
        shore.weights[i] = noise::lerp(shore.weights[i], deep.weights[i], mix);
    }
    shore.offsetDelta = noise::lerp(shore.offsetDelta, deep.offsetDelta, mix);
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
    case CoastStyle::Count:
        break;
    }
    return "unknown";
}

} // namespace terra_reshape::worldgen
