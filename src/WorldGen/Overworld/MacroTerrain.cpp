#include "WorldGen/Overworld/MacroTerrain.h"
#include "WorldGen/Overworld/Hydrology.h"
#include "Core/Noise/Noise.h"
#include <algorithm>
#include <cmath>

namespace terra_reshape::worldgen {

namespace {

constexpr float kBlocksPerOffset = 128.0f;

// 原版参考高度换算：surfaceY ~= 128 * (1 + offset)。
[[nodiscard]] constexpr float offsetToY(float offset) noexcept { return (offset + 1.0f) * kBlocksPerOffset; }
[[nodiscard]] constexpr float yToOffset(float y) noexcept { return y / kBlocksPerOffset - 1.0f; }

// 在单个台地的层面坐标内，对相邻层界做连续插值。
[[nodiscard]] float terraceJitter(float y, float step, uint64_t seed) noexcept {
    auto const boundary = [&](int32_t k) {
        return (static_cast<float>(k) + 0.6f * (noise::hashToUnit(noise::cellHash2D(k, 0, seed)) - 0.5f)) * step;
    };
    int32_t const k = static_cast<int32_t>(std::floor(y / step));
    float lo = boundary(k);
    float hi = boundary(k + 1);
    if (y < lo) {
        hi = lo;
        lo = boundary(k - 1);
    } else if (y >= hi) {
        lo = hi;
        hi = boundary(k + 2);
    }
    return noise::lerp(lo, hi, noise::smootherstep(0.34f, 0.66f, (y - lo) / (hi - lo)));
}

// 地貌塑形使用的坐标：先按 continentScale 缩放，再做低频域扭曲让各地貌走向弯曲，减少规则排列。
[[nodiscard]] std::pair<double, double>
warpLandformCoords(int worldBlockX, int worldBlockZ, uint64_t worldSeed, float hScale) noexcept {
    double const sx = static_cast<double>(worldBlockX) / hScale;
    double const sz = static_cast<double>(worldBlockZ) / hScale;
    return noise::domainWarp2D(sx, sz, noise::deriveSeed(worldSeed, 0xA11CE01ull), 1.0 / 1600.0, 100.0);
}

struct InlandMasks {
    float inland;
    float relief;
};

InlandMasks inlandMasks(float vanillaOffset, OverworldMacroConfig const& cfg) noexcept {
    float const lo = std::min(cfg.oceanProtectionMin, cfg.oceanProtectionMax - 0.01f);
    float const hi = std::max(cfg.oceanProtectionMax, lo + 0.01f);
    return {noise::smootherstep(lo, hi, vanillaOffset), noise::smootherstep(lo, hi + 0.03f, vanillaOffset)};
}

LandformSample sampleInlandLandforms(
    int x, int z, uint64_t seed, float offset, LandformConfig const& cfg, float scale, OverworldNoises3d const* noises
) noexcept {
    auto sample = sampleLandforms(x, z, seed, cfg, scale, noises);
    applyTerrainAffinity(sample, offset, cfg);
    float sumSquares = 0.0f;
    for (size_t i = 0; i < sample.count; ++i) {
        auto const& cell = sample.cells[i];
        if (cell.kind != Landform::Vanilla) sumSquares += cell.weight * cell.weight;
    }
    if (sumSquares > 0.0f) {
        float const gain = 1.0f / std::sqrt(sumSquares);
        for (size_t i = 0; i < sample.count; ++i) sample.cells[i].detailGain = gain;
    }
    return sample;
}

float presenceOf(LandformCell const& cell) noexcept {
    switch (cell.kind) {
    case Landform::Alpine:
    case Landform::Plateau:
    case Landform::Butte:
    case Landform::Volcano:
        return noise::smootherstep(0.15f, 0.75f, cell.weight);
    default:
        return cell.weight;
    }
}

MacroTerrainEval terrainBeforeRivers(
    Config const& config,
    int      worldBlockX,
    int      worldBlockZ,
    uint64_t worldSeed,
    float    vanillaOffset,
    float    vanillaFactor,
    float    vanillaJag,
    OverworldNoises3d const* noises,
    float* gullyCoverage = nullptr
) noexcept {
    MacroTerrainEval out{};
    out.vanillaOffset  = vanillaOffset;
    out.vanillaFactor  = vanillaFactor;
    out.vanillaJag     = vanillaJag;
    out.reshapedOffset = vanillaOffset;
    out.reshapedFactor = vanillaFactor;
    out.reshapedJag    = vanillaJag;
    out.landforms[static_cast<size_t>(Landform::Vanilla)] = 1.0f;

    auto const& cfg = config.overworld;
    if (!config.enabled || !cfg.enabled) {
        return out;
    }

    // Verified from OverworldGeneratorMultinoise::_generateDensityCellsForChunk (0x1485E51B8):
    //   surfaceY ~= 128 * (1 + offset)
    //   deep ocean: -1.0..-0.70, shallow ocean: -0.68..-0.52, coast: -0.50..-0.44, plains: -0.43..-0.28.
    auto const [inlandMask, reliefGate] = inlandMasks(vanillaOffset, cfg);
    out.inlandMask         = inlandMask;
    out.reliefGate         = reliefGate;

    float const hScale         = std::max(0.25f, cfg.continentScale);
    float const mountainFactor = std::clamp(cfg.mountainFactor, 0.5f, 1.2f);
    float       newOffset      = vanillaOffset;
    float       newFactor      = vanillaFactor;
    float       newJag         = vanillaJag;
    float const riverKeep = noises && (inlandMask > 1e-4f || config.coast.enabled)
        ? riverValleyMask(*noises, worldBlockX, worldBlockZ, vanillaOffset, worldSeed) : 0.0f;

    if (inlandMask > 1e-4f) {
        auto const [wx, wz] = warpLandformCoords(worldBlockX, worldBlockZ, worldSeed, hScale);
        float const canyonZone = noise::smootherstep(0.0f, 0.25f, noise::fbm2D(wx / 2600.0, wz / 2600.0,
                                                                  noise::deriveSeed(worldSeed, 0xA11CE04ull), 2));
        float const canyonField = std::abs(noise::fbm2D(wx / 1100.0, wz / 1100.0,
                                                         noise::deriveSeed(worldSeed, 0xA11CE05ull), 2, 2.0f, 0.35f));

        // 所有地貌都以原版 offset 为基准叠加增量：原版的平原、河谷、沼泽、山峰都保留，
        // 只在其上按地貌分区改变起伏，不再把内陆压成同一基面。
        auto const sample = sampleInlandLandforms(worldBlockX, worldBlockZ, worldSeed, vanillaOffset, config.landforms, hScale, noises);
        LandformWeights const& weights = sample.weights;
        out.landforms                  = weights;
        out.cells                      = sample;

        // 每个贡献格子按自己的个体特征单独求形状再加权，同类相邻分区也各不相同。
        auto const transition = transitionLandform(sample, config.landforms, vanillaOffset);
        float landformDelta = reliefGate * transition.offsetDelta;
        float featureDelta  = 0.0f;
        float rugged        = 0.0f;
        float flatten       = reliefGate * transition.flatten;
        float jagSignal     = 0.0f;
        float subCanyon     = 0.0f;
        for (size_t i = 0; i < sample.count; ++i) {
            LandformCell const& cell = sample.cells[i];
            if (cell.kind == Landform::Vanilla || cell.weight <= 0.0f) {
                continue;
            }
            float const presence = presenceOf(cell);
            LandformShape const shape = evaluateLandform(cell, wx, wz, presence, worldSeed, hScale, config.landforms, noises);
            // 丘陵可以延伸到海岸附近；其余大地貌只在 reliefGate 内生效。
            float const gate = cell.kind == Landform::Hills ? 1.0f : reliefGate;
            float const coverage = inlandMask * gate * (1.0f - riverKeep);
            if (gullyCoverage) *gullyCoverage += coverage * std::max(0.0f, presence - shape.flatten);
            out.biome.volcanic = std::max(out.biome.volcanic, coverage * shape.volcanic);
            out.biome.crater = std::max(out.biome.crater, coverage * shape.crater);
            out.biome.glacier += coverage * shape.glacier;
            out.biome.badlands += coverage * shape.badlands;
            out.biome.gully += coverage * shape.gullyWall;
            out.biome.playa += coverage * shape.deposits.playa;
            landformDelta   += gate * shape.offsetDelta;
            featureDelta     = std::max(featureDelta, gate * shape.featureDelta);
            rugged          += gate * shape.rugged;
            flatten         += gate * shape.flatten;
            jagSignal       += gate * shape.jagSignal;
            subCanyon       += gate * shape.canyon;
            out.sculpt.sinkholeFloor += coverage * shape.sinkholeFloor;
            out.sculpt.faultFloor += coverage * shape.crevasse;
            out.sculpt.warpWall += coverage * shape.tepuiRim;
            if (cell.kind == Landform::Alpine || cell.kind == Landform::Folded)
                out.sculpt.warpWall += coverage * shape.rugged;
            if (cell.kind == Landform::Hills) out.sculpt.warpWall += 0.5f * coverage * shape.rugged;
            if (cell.kind == Landform::Karst) {
                out.sculpt.warpWall += coverage * cell.weight;
                float const rise = shape.featureDelta * kBlocksPerOffset;
                if (rise > out.sculpt.karstRise) {
                    out.sculpt.karstRise = rise;
                    out.sculpt.karstAngle = cell.traits.angle;
                }
            } else if (cell.kind == Landform::Plateau || cell.kind == Landform::Cuesta) {
                out.sculpt.strataWall += std::max(shape.rugged, shape.gullyWall);
            } else if (cell.kind == Landform::Rift) {
                out.sculpt.faultFloor += coverage * shape.flatten;
                out.sculpt.strataWall += shape.rugged;
                out.sculpt.gorgeWall += shape.rugged;
            }
        }
        landformDelta += featureDelta;
        landformDelta *= 1.0f - riverKeep;
        float const nonVanilla = 1.0f - weights[static_cast<size_t>(Landform::Vanilla)];

        // 全局缓丘；原版分区不叠加，保留一块原汁原味的对照区域。
        float const macroElevation =
            noise::fbm2D(wx / 1000.0, wz / 1000.0, noise::deriveSeed(worldSeed, 0xA11CE02ull), 3, 2.0f, 0.35f)
            * cfg.elevationAmplitude * nonVanilla;

        float const plateauWeight = weights[static_cast<size_t>(Landform::Plateau)];
        float preOffset = vanillaOffset + landformDelta + macroElevation;
        if (plateauWeight > 0.0f) {
            float const y = offsetToY(preOffset);
            float const step = static_cast<float>(std::clamp(config.landforms.plateauStep, 6, 48));
            float terraceDelta = 0.0f;
            for (size_t i = 0; i < sample.count; ++i) {
                auto const& cell = sample.cells[i];
                if (cell.kind != Landform::Plateau) continue;
                auto const& t = cell.traits;
                float const tilt = static_cast<float>(0.016 * (cell.localX * std::cos(t.angle) + cell.localZ * std::sin(t.angle)));
                float const localStep = step * (0.80f + 0.4f * noise::hashToUnit(t.variant));
                float const level = y - tilt;
                terraceDelta += presenceOf(cell) * (terraceJitter(level, localStep, t.seed) - level);
            }
            terraceDelta *= reliefGate * (1.0f - riverKeep) / kBlocksPerOffset;
            preOffset += terraceDelta;
            landformDelta += terraceDelta;
        }

        // 峡谷网按区域出现，台地分区内加深成峡谷地。
        float const canyonLine  = 1.0f - noise::smootherstep(0.02f, 0.12f, canyonField);
        float const canyonFloor = yToOffset(61.0f);
        float const canyonMix = canyonLine * canyonZone * reliefGate * nonVanilla
                              * (1.0f + plateauWeight + weights[static_cast<size_t>(Landform::Cuesta)]);
        float const canyonWant = std::max(0.0f, cfg.canyonDepth) * (canyonMix + 2.0f * subCanyon);
        float const canyonCut    = std::min(canyonWant, std::max(0.0f, preOffset - canyonFloor));
        float const shapedOffset = preOffset - canyonCut;
        float const landGate = inlandMask * reliefGate * (1.0f - riverKeep);
        auto weight = [&](Landform kind) { return landGate * weights[static_cast<size_t>(kind)]; };
        out.biome.mountain = weight(Landform::Alpine) + weight(Landform::Folded);
        out.biome.plateau = weight(Landform::Plateau);
        out.biome.karst = weight(Landform::Karst);
        out.biome.basin = weight(Landform::Basin);
        out.sculpt.plain = weight(Landform::Vanilla) * (1.0f - noise::smoothstep(-0.32f, -0.20f, vanillaOffset));
        out.biome.playa += landGate * transition.deposits.playa;
        out.sculpt.karstRise *= landGate;
        out.sculpt.strataWall *= landGate;
        // 峡谷网只取下切带的两侧，平坦谷底不参与岩壁塑形。
        float const canyonBank = std::max(canyonZone * nonVanilla * 4.0f * canyonLine * (1.0f - canyonLine),
                                          4.0f * subCanyon * (1.0f - subCanyon));
        out.sculpt.gorgeWall = landGate * std::max(out.sculpt.gorgeWall, canyonBank * noise::smoothstep(0.0f, 0.03f, canyonCut));

        // 峰顶软上限随区域浮动 ±10%，避免所有山顶齐平；在上限前 24 格开始连续压缩。
        float const peakBase = std::clamp(static_cast<float>(cfg.peakHeight), 160.0f, 300.0f);
        float const peakY =
            peakBase
            * (1.0f + 0.10f * noise::perlin2D(wx / 3000.0, wz / 3000.0, noise::deriveSeed(worldSeed, 0xA11CE07ull)));
        constexpr float kneeWidth = 24.0f / kBlocksPerOffset;
        float const     kneeStart = yToOffset(peakY) - kneeWidth;
        float const     excess    = std::max(0.0f, shapedOffset - kneeStart);
        float           limited   = shapedOffset - excess * (excess / (excess + kneeWidth));
        // 原版自身已高于上限的山峰不压低，只限制新增部分。
        limited   = std::max(limited, std::min(shapedOffset, vanillaOffset));
        newOffset = std::clamp(noise::lerp(vanillaOffset, limited, inlandMask), -1.05f, 1.28f);

        // 缓存与地表预估传入的 factor 已乘 TerrainShaper::FACTOR_SCALER (128)，必须保留该尺度。
        // factor 越大，垂直密度梯度越陡，3D 噪声的扰动占比越小，地表越平滑；
        // 因此崎岖地貌降低 factor，台地/盆地等平整地貌适度提高 factor。
        float const ruggedMix  = noise::clamp01(rugged);
        float const flatMix    = noise::clamp01(flatten);
        float const factorMult = noise::lerp(1.0f, mountainFactor, ruggedMix) * noise::lerp(1.0f, 1.12f, flatMix);
        newFactor              = vanillaFactor * noise::lerp(1.0f, factorMult, inlandMask);

        // 保留原版 jag（含正负号），只在平整地貌压低、在高山脊线上额外增加。
        float const jagKeep  = noise::lerp(1.0f, 0.25f, flatMix);
        float const jagBoost = std::clamp(cfg.jaggednessBoost, 0.0f, 0.30f);
        float const landJag  = vanillaJag * jagKeep + jagSignal * jagBoost;
        newJag               = noise::lerp(vanillaJag, landJag, inlandMask);

        out.macroElevation = macroElevation;
        out.landformDelta  = landformDelta;
        out.canyonCut      = canyonCut;
    }

    CoastShape const coast = evaluateCoast(worldBlockX, worldBlockZ, worldSeed, vanillaOffset, config.coast, config.ocean,
                                           hScale, noises, riverKeep);
    out.coast              = coast.weights;
    out.biome.fjord = coast.weights[static_cast<size_t>(CoastStyle::Fjord)];
    out.biome.river = riverKeep;
    out.sculpt.surfErosion = noise::clamp01(coast.surfErosion);
    out.sculpt.warpWall += std::min(out.sculpt.surfErosion, coast.weights[static_cast<size_t>(CoastStyle::Cliffs)]);
    if (std::abs(coast.offsetDelta) > 1e-5f || coast.carveMix > 1e-4f) {
        float coastOffset = newOffset + coast.offsetDelta;
        if (coast.carveMix > 1e-4f) {
            float const carved = std::min(coastOffset, yToOffset(coast.carveY));
            float const next   = noise::lerp(coastOffset, carved, coast.carveMix);
            out.fjordCut       = coastOffset - next;
            coastOffset        = next;
        }
        out.coastDelta = coastOffset - newOffset;
        float const floor = coast.weights[static_cast<size_t>(CoastStyle::Trench)] > 0.0f ? yToOffset(-40.0f) : -1.05f;
        newOffset      = std::clamp(coastOffset, std::min(vanillaOffset, floor), 1.28f);
        newFactor     *= noise::lerp(1.0f, mountainFactor, coast.rugged);
    }

    float sculptKeep = 1.0f;
    if (config.decoration.enabled) {
        LakeColumn const lake = lakeAt(worldBlockX, worldBlockZ, worldSeed, config.decoration.tarnChance, noises);
        if (lake.level) {
            if (lake.interior) out.biome.waterY = static_cast<float>(lake.level);
            sculptKeep *= 1.0f - lake.bank;
            float const target = lake.interior ? yToOffset(lake.bedY) : std::max(newOffset, yToOffset(lake.level + 3.0f));
            newOffset = noise::lerp(newOffset, target, lake.bank);
            newFactor = noise::lerp(newFactor, std::max(newFactor, 640.0f), lake.bank);
            newJag *= 1.0f - lake.bank;
        }
    }
    out.reshapedOffset = newOffset;
    if (gullyCoverage) *gullyCoverage = noise::clamp01(*gullyCoverage) * sculptKeep;
    out.sculpt.karstRise *= sculptKeep;
    out.sculpt.strataWall *= sculptKeep;
    out.sculpt.surfErosion *= sculptKeep;
    out.sculpt.gorgeWall *= sculptKeep;
    out.sculpt.warpWall *= sculptKeep;
    out.sculpt.plain *= sculptKeep;
    out.sculpt.faultFloor *= sculptKeep;
    out.sculpt.sinkholeFloor *= sculptKeep;
    out.reshapedFactor = newFactor;
    out.reshapedJag    = newJag;
    return out;
}

float valleySurfaceY(std::shared_ptr<Config const> const& config, OverworldNoises3d const& noises,
                     int x, int z, uint64_t seed, float y, float coastGate) noexcept {
    if (coastGate <= 0.0f) return y;
    auto const valley = riverValleyAt(config, noises, x, z, seed, coastGate);
    if (valley.valley <= 0.0f || y <= valley.grade) return y;
    float const keep = noise::lerp(1.0f, 0.4f, valley.valley * valley.valley);
    return valley.grade + (y - valley.grade) * keep;
}

float riverCoastGate(Config const& config, float offset) noexcept {
    return config.overworld.canyonDepth > 0.0f ? noise::smootherstep(-0.62f, -0.55f, offset) : 0.0f;
}

// 坡向取自河谷压低后的地面。河网自身仍只查询 terrainBeforeRivers，避免递归。
float baseHeightAt(std::shared_ptr<Config const> const& config, OverworldNoises3d const& noises,
                   int qx, int qz, uint64_t seed) noexcept {
    struct Slot { int x{}, z{}; float y{}; bool valid{}; };
    struct Cache {
        std::shared_ptr<Config const> config;
        OverworldNoises3d const* noises{};
        uint64_t seed{};
        std::array<Slot, 64 * 64> slots{};
    };
    thread_local Cache cache;
    if (cache.config != config || cache.noises != &noises || cache.seed != seed) {
        cache.config = config;
        cache.noises = &noises;
        cache.seed = seed;
        cache.slots.fill({});
    }
    auto& slot = cache.slots[((static_cast<unsigned>(qx) & 63u) << 6) | (static_cast<unsigned>(qz) & 63u)];
    if (!slot.valid || slot.x != qx || slot.z != qz) {
        int const x = qx * 4, z = qz * 4;
        float const v = vanillaOffsetAt(noises, x, z);
        auto const base = terrainBeforeRivers(*config, x, z, seed, v, 0.0f, 0.0f, &noises);
        slot = {qx, qz, valleySurfaceY(config, noises, x, z, seed, offsetToY(base.reshapedOffset),
                                       riverCoastGate(*config, v)), true};
    }
    return slot.y;
}

float gullyHeight(int x, int z, float sx, float sz, uint64_t seed) noexcept {
    float const steep = noise::smootherstep(0.30f, 0.85f, std::hypot(sx, sz));
    if (steep <= 0.0f) return 0.0f;
    float height = 0.0f, amplitude = 9.0f, wavelength = 96.0f;
    for (int i = 0; i < 3; ++i) {
        auto const g = noise::gullies2D(static_cast<double>(x) / wavelength, static_cast<double>(z) / wavelength,
                                        sx, sz, noise::deriveSeed(seed, i));
        height += amplitude * g.value;
        sx += 0.5f * amplitude * g.dx / wavelength;
        sz += 0.5f * amplitude * g.dz / wavelength;
        amplitude *= 0.45f;
        wavelength *= 0.5f;
    }
    return steep * height;
}

} // namespace

float drainageSurfaceY(Config const& config, OverworldNoises3d const& noises, int x, int z, uint64_t seed) noexcept {
    float const offset = vanillaOffsetAt(noises, x, z);
    return offsetToY(terrainBeforeRivers(config, x, z, seed, offset, 0.0f, 0.0f, &noises).reshapedOffset);
}

MacroTerrainEval evaluateOverworldMacro(
    std::shared_ptr<Config const> const& config, int x, int z, uint64_t seed,
    float vanillaOffset, float vanillaFactor, float vanillaJag, OverworldNoises3d const* noises
) noexcept {
    float coverage = 0.0f;
    auto out = terrainBeforeRivers(*config, x, z, seed, vanillaOffset, vanillaFactor, vanillaJag, noises, &coverage);
    if (!noises || !config->enabled || !config->overworld.enabled) return out;
    float const coastGate = riverCoastGate(*config, vanillaOffset);
    float const baseY = offsetToY(out.reshapedOffset);
    float surfaceY = valleySurfaceY(config, *noises, x, z, seed, baseY, coastGate);
    if (coverage > 0.0f) {
        int const qx = x >> 2, qz = z >> 2;
        auto const height = [&](int dx, int dz) { return baseHeightAt(config, *noises, qx + dx, qz + dz, seed); };
        float const sx = (height(2, 0) - height(-2, 0)) / 16.0f;
        float const sz = (height(0, 2) - height(0, -2)) / 16.0f;
        surfaceY += coverage * gullyHeight(x, z, sx, sz, noise::deriveSeed(seed, 0xA45u));
    }
    if (surfaceY != baseY) out.reshapedOffset = yToOffset(surfaceY);
    if (coastGate <= 0.0f) return out;
    auto const river = carveRiverNetwork(config, *noises, x, z, seed, surfaceY, coastGate);
    if (river.influence > 0.0f) {
        out.biome.river = std::max(out.biome.river, river.influence);
        out.reshapedOffset = yToOffset(river.surfaceY);
        out.reshapedJag *= 1.0f - river.influence;
        out.reshapedFactor = noise::lerp(out.reshapedFactor, std::max(out.reshapedFactor, 640.0f), river.influence);
        out.sculpt.karstRise *= 1.0f - river.influence;
        out.sculpt.strataWall *= 1.0f - river.influence;
        out.sculpt.surfErosion *= 1.0f - river.influence;
        out.sculpt.gorgeWall *= 1.0f - river.influence;
        out.sculpt.warpWall *= 1.0f - river.influence;
        out.sculpt.plain *= 1.0f - river.influence;
        out.sculpt.faultFloor *= 1.0f - river.influence;
        out.sculpt.sinkholeFloor *= 1.0f - river.influence;
    }
    return out;
}

LandformSurfaceProbe probeLandformSurface(
    Config const& config, int worldBlockX, int worldBlockZ, uint64_t worldSeed, float vanillaOffset, OverworldNoises3d const* noises
) noexcept {
    LandformSurfaceProbe probe{};
    float const hScale = std::max(0.25f, config.overworld.continentScale);
    if (config.enabled && config.overworld.enabled && config.coast.enabled
        && vanillaOffset > -0.65f && vanillaOffset < -0.35f) {
        float const riverKeep = noises ? riverValleyMask(*noises, worldBlockX, worldBlockZ, vanillaOffset, worldSeed) : 0.0f;
        auto const shore = evaluateCoast(worldBlockX, worldBlockZ, worldSeed, vanillaOffset, config.coast, config.ocean,
                                         hScale, noises, riverKeep);
        probe.cove = shore.cove;
        probe.duneCoast = shore.dunes;
        probe.shorePlatform = shore.platform;
    }
    auto const masks = inlandMasks(vanillaOffset, config.overworld);
    if (!config.enabled || !config.overworld.enabled || !config.landforms.enabled
        || masks.inland <= 1e-4f) {
        probe.weights[static_cast<size_t>(Landform::Vanilla)] = 1.0f;
        return probe;
    }
    auto const sample = sampleInlandLandforms(worldBlockX, worldBlockZ, worldSeed, vanillaOffset, config.landforms, hScale, noises);
    probe.dominant              = dominantLandform(sample.weights);
    probe.weights               = sample.weights;
    probe.nonVanilla            = 1.0f - sample.weights[static_cast<size_t>(Landform::Vanilla)];
    auto const [wx, wz] = warpLandformCoords(worldBlockX, worldBlockZ, worldSeed, hScale);
    probe.deposits.add(transitionLandform(sample, config.landforms, vanillaOffset).deposits, masks.inland * masks.relief);
    for (size_t i = 0; i < sample.count; ++i) {
        LandformCell const& cell = sample.cells[i];
        if (cell.kind == Landform::Vanilla || cell.weight <= 0.0f) {
            continue;
        }
        LandformShape const shape = evaluateLandform(cell, wx, wz, presenceOf(cell), worldSeed, hScale, config.landforms, noises);
        probe.volcanic = std::max(probe.volcanic, shape.volcanic);
        probe.crater   = std::max(probe.crater, shape.crater);
        probe.glacier += shape.glacier;
        probe.badlands += shape.badlands;
        probe.moraine += shape.moraine;
        float const gate = masks.inland * (cell.kind == Landform::Hills ? 1.0f : masks.relief);
        probe.deposits.add(shape.deposits, gate);
        probe.bare += gate * shape.bare;
        probe.scrub += gate * shape.scrub;
        probe.talus += gate * shape.talus;
        if (cell.kind == Landform::Folded) {
            probe.foldRidge += 2.0f * shape.rugged;
            probe.foldDip += shape.foldDip;
        }
    }
    return probe;
}

int estimatePreliminarySurfaceY(float offset, float factor, int minY, int maxY) noexcept {
    int const minCellY = minY / 8;
    int const cellSpan = (maxY - minY) / 8 - 8;
    for (int cell = 39; cell >= 0; --cell) {
        int const y    = 8 * (cell + minCellY);
        float     base = ((static_cast<float>(y) * -0.0078125f) + 1.0f + offset) * factor;
        base           = base * (base > 0.0f ? 4.0f : 1.0f) - 90.0f;

        float const topT = static_cast<float>(cellSpan - cell) * 0.5f;
        float       d    = -10.0f;
        if (topT >= 0.0f) {
            d = (topT <= 1.0f) ? (topT * (base + 10.0f) - 10.0f) : base;
        }
        float const botT = static_cast<float>(cell) / 3.0f;
        if (botT <= 1.0f) {
            d = (d - 15.0f) * botT + 15.0f;
        }
        if (d > 50.0f) {
            return y;
        }
    }
    return minY;
}

bool applyTerrainPreset(Config& config, std::string_view presetName) {
    auto& ow = config.overworld;
    auto& lf = config.landforms;
    auto& co = config.coast;
    auto& cv = config.caves;
    auto& nt = config.nether;
    auto& ed = config.end;

    if (presetName == "vanilla_plus") {
        config.preset         = "vanilla_plus";
        ow.continentScale     = 1.0f;
        ow.elevationAmplitude = 0.03f;
        ow.jaggednessBoost    = 0.03f;
        ow.mountainFactor     = 0.92f;
        ow.canyonDepth        = 0.06f;
        ow.peakHeight         = 230;
        ow.oceanProtectionMin = -0.50f;
        ow.oceanProtectionMax = -0.42f;
        lf.enabled            = true;
        lf.provinceSize       = 2200;
        lf.blendWidth         = 400;
        lf.vanillaWeight      = 14.0f;
        lf.hillsWeight        = 3.0f;
        lf.plateauWeight      = 1.0f;
        lf.alpineWeight       = 1.5f;
        lf.karstWeight        = 0.5f;
        lf.basinWeight        = 0.5f;
        lf.hillsAmplitude     = 0.10f;
        lf.plateauHeight      = 0.20f;
        lf.plateauStep        = 16;
        lf.alpineHeight       = 0.70f;
        lf.karstHeight        = 0.28f;
        lf.karstSpacing       = 72;
        lf.basinDepth         = 0.10f;
        lf.cuestaWeight       = 0.8f;
        lf.foldedWeight       = 0.6f;
        lf.volcanoWeight      = 0.2f;
        lf.butteWeight        = 0.6f;
        lf.riftWeight         = 0.4f;
        lf.terrainAffinity    = 0.75f;
        lf.cellVariation      = 0.3f;
        lf.cuestaHeight       = 0.15f;
        lf.foldedHeight       = 0.20f;
        lf.volcanoHeight      = 0.55f;
        lf.volcanoSpacing     = 1000;
        lf.butteHeight        = 0.20f;
        lf.butteSpacing       = 260;
        co.enabled            = true;
        co.regionSize         = 900;
        co.vanillaWeight      = 3.0f;
        co.cliffWeight        = 1.0f;
        co.stackWeight        = 0.6f;
        co.fjordWeight        = 0.4f;
        co.duneWeight         = 0.55f;
        co.spitWeight         = 0.30f;
        co.platformWeight     = 0.35f;
        co.cliffHeight        = 0.10f;
        co.stackHeight        = 0.14f;
        co.stackSpacing       = 80;
        co.fjordFloorY        = 46;
        cv.cavernStrength     = 0.20f;
        cv.fissureStrength    = 0.15f;
        nt.hallOpenness       = 0.18f;
        nt.pillarStrength     = 0.15f;
        ed.outerIslandBoost   = 0.20f;
        ed.verticalLayering   = 0.15f;
        return true;
    }
    if (presetName == "grand") {
        config.preset         = "grand";
        ow.continentScale     = 1.0f;
        ow.elevationAmplitude = 0.05f;
        ow.jaggednessBoost    = 0.06f;
        ow.mountainFactor     = 0.85f;
        ow.canyonDepth        = 0.12f;
        ow.peakHeight         = 250;
        ow.oceanProtectionMin = -0.50f;
        ow.oceanProtectionMax = -0.44f;
        lf.enabled            = true;
        lf.provinceSize       = 2600;
        lf.blendWidth         = 360;
        lf.vanillaWeight      = 4.0f;
        lf.hillsWeight        = 3.0f;
        lf.plateauWeight      = 2.0f;
        lf.alpineWeight       = 2.0f;
        lf.karstWeight        = 1.0f;
        lf.basinWeight        = 1.0f;
        lf.hillsAmplitude     = 0.14f;
        lf.plateauHeight      = 0.30f;
        lf.plateauStep        = 18;
        lf.alpineHeight       = 1.00f;
        lf.karstHeight        = 0.50f;
        lf.karstSpacing       = 80;
        lf.basinDepth         = 0.14f;
        lf.cuestaWeight       = 1.2f;
        lf.foldedWeight       = 1.0f;
        lf.volcanoWeight      = 0.5f;
        lf.butteWeight        = 1.0f;
        lf.riftWeight         = 0.8f;
        lf.terrainAffinity    = 0.6f;
        lf.cellVariation      = 0.4f;
        lf.cuestaHeight       = 0.22f;
        lf.foldedHeight       = 0.30f;
        lf.volcanoHeight      = 0.85f;
        lf.volcanoSpacing     = 900;
        lf.butteHeight        = 0.30f;
        lf.butteSpacing       = 240;
        co.enabled            = true;
        co.regionSize         = 900;
        co.vanillaWeight      = 1.5f;
        co.cliffWeight        = 1.5f;
        co.stackWeight        = 1.0f;
        co.fjordWeight        = 0.8f;
        co.duneWeight         = 0.85f;
        co.spitWeight         = 0.55f;
        co.platformWeight     = 0.60f;
        co.cliffHeight        = 0.16f;
        co.stackHeight        = 0.20f;
        co.stackSpacing       = 72;
        co.fjordFloorY        = 38;
        cv.cavernStrength     = 0.35f;
        cv.fissureStrength    = 0.25f;
        nt.hallOpenness       = 0.30f;
        nt.pillarStrength     = 0.25f;
        ed.outerIslandBoost   = 0.35f;
        ed.verticalLayering   = 0.30f;
        return true;
    }
    if (presetName == "extreme") {
        config.preset         = "extreme";
        ow.continentScale     = 1.3f;
        ow.elevationAmplitude = 0.08f;
        ow.jaggednessBoost    = 0.14f;
        ow.mountainFactor     = 0.72f;
        ow.canyonDepth        = 0.22f;
        ow.peakHeight         = 290;
        ow.oceanProtectionMin = -0.50f;
        ow.oceanProtectionMax = -0.44f;
        lf.enabled            = true;
        lf.provinceSize       = 3200;
        lf.blendWidth         = 420;
        lf.vanillaWeight      = 1.0f;
        lf.hillsWeight        = 2.0f;
        lf.plateauWeight      = 2.5f;
        lf.alpineWeight       = 3.0f;
        lf.karstWeight        = 1.5f;
        lf.basinWeight        = 1.0f;
        lf.hillsAmplitude     = 0.20f;
        lf.plateauHeight      = 0.42f;
        lf.plateauStep        = 22;
        lf.alpineHeight       = 1.35f;
        lf.karstHeight        = 0.65f;
        lf.karstSpacing       = 88;
        lf.basinDepth         = 0.18f;
        lf.cuestaWeight       = 1.5f;
        lf.foldedWeight       = 1.5f;
        lf.volcanoWeight      = 1.0f;
        lf.butteWeight        = 1.2f;
        lf.riftWeight         = 1.1f;
        lf.terrainAffinity    = 0.45f;
        lf.cellVariation      = 0.55f;
        lf.cuestaHeight       = 0.30f;
        lf.foldedHeight       = 0.42f;
        lf.volcanoHeight      = 1.10f;
        lf.volcanoSpacing     = 800;
        lf.butteHeight        = 0.42f;
        lf.butteSpacing       = 220;
        co.enabled            = true;
        co.regionSize         = 1000;
        co.vanillaWeight      = 0.8f;
        co.cliffWeight        = 2.0f;
        co.stackWeight        = 1.4f;
        co.fjordWeight        = 1.2f;
        co.duneWeight         = 1.0f;
        co.spitWeight         = 0.70f;
        co.platformWeight     = 0.85f;
        co.cliffHeight        = 0.22f;
        co.stackHeight        = 0.28f;
        co.stackSpacing       = 64;
        co.fjordFloorY        = 30;
        cv.cavernStrength     = 0.50f;
        cv.fissureStrength    = 0.40f;
        nt.hallOpenness       = 0.45f;
        nt.pillarStrength     = 0.40f;
        ed.outerIslandBoost   = 0.55f;
        ed.verticalLayering   = 0.48f;
        return true;
    }
    return false;
}

} // namespace terra_reshape::worldgen
