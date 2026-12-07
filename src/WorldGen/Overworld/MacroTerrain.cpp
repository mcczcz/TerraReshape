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

InlandMasks inlandMasks(float vanillaOffset, OverworldMacroConfig const& cfg, int x, int z, uint64_t seed, OverworldNoises3d const* noises) noexcept {
    float const lo = std::min(cfg.oceanProtectionMin, cfg.oceanProtectionMax - 0.01f);
    float const hi = std::max(cfg.oceanProtectionMax, lo + 0.01f);
    float const relief = noise::smootherstep(lo, hi + 0.03f, vanillaOffset);
    // 夹在两岸之间的低列不是海岸；原版谷形只用于找回陆地，不削弱该处地貌。
    float valley = 0;
    if (noises && relief < 1 && vanillaOffset > -0.65f)
        valley = riverValleyMask(*noises, x, z, vanillaOffset, seed)
               * (1 - sampleProvinceClimate(*noises, seed, x, z).maritime);
    return {std::max(valley, noise::smootherstep(lo, hi, vanillaOffset)), std::max(valley, relief)};
}

LandformSample sampleInlandLandforms(
    int x, int z, uint64_t seed, LandformConfig const& cfg, float scale, OverworldNoises3d const* noises
) noexcept {
    auto sample = sampleLandforms(x, z, seed, cfg, scale, noises);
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
    case Landform::Volcano: return noise::smootherstep(0.05f, 0.45f, cell.weight);
    default: return cell.weight;
    }
}

// 主波沿走向弯曲但不会因多层 fBm 相消而消失。使用世界方块坐标，不随大陆缩放。
float viewWave(int x, int z, uint64_t seed, float configuredAmplitude, float valleyFloor) noexcept {
    if (configuredAmplitude <= 0) return 0;
    constexpr double tau = 6.283185307179586;
    auto const key = noise::deriveSeed(seed, 0xA11CE08ull);
    double const angle = tau * noise::hashToUnit(static_cast<uint32_t>(key));
    double const u = x * std::cos(angle) + z * std::sin(angle), v = z * std::cos(angle) - x * std::sin(angle);
    double const phase = u / 254.0 + 0.26 * std::sin(tau * v / 540.0)
                       + 0.36 * noise::perlin2D(u / 1600.0, v / 1260.0, key);
    float const amplitude = std::clamp(configuredAmplitude + 12.0f * noise::perlin2D(u / 920, v / 750, key), 30.0f, 60.0f);
    return amplitude * (static_cast<float>(std::sin(tau * phase)) + valleyFloor);
}

float fractureZone(int x, int z, uint64_t seed, LandformWeights const& w, float cliffs) noexcept {
    auto weight = [&](Landform k) { return w[static_cast<size_t>(k)]; };
    float const eligible = cliffs + weight(Landform::Hills) + weight(Landform::Folded)
                         + weight(Landform::Plateau) + weight(Landform::Rift) + weight(Landform::Cuesta);
    if (eligible <= 0) return 0;
    float const zone = noise::fbm2D(x / 410.0, z / 410.0, seed ^ 0xD401u, 2);
    return noise::smoothstep(0.20f, 0.75f, eligible) * noise::smoothstep(0.08f, 0.26f, zone);
}

struct HeightProfile {
    float baseY;
    float strength;
};

// 基面是绝对方块高度，地貌内部的坡面、岩塔和谷槽都从这里起算。
constexpr HeightProfile heightProfile(Landform kind) noexcept {
    switch (kind) {
    case Landform::Hills:   return {96, 0.65f};
    case Landform::Plateau: return {90, 0.82f};
    case Landform::Alpine:  return {122, 0.85f};
    case Landform::Karst:   return {84, 0.78f};
    case Landform::Basin:   return {79, 0.85f};
    case Landform::Cuesta:  return {105, 0.74f};
    case Landform::Folded:  return {124, 0.80f};
    case Landform::Volcano: return {103, 0.83f};
    case Landform::Butte:   return {88, 0.75f};
    case Landform::Rift:    return {92, 0.78f};
    default:                return {0, 0}; // 原版分区不贡献目标。
    }
}

float landformTargetY(LandformCell const& cell, LandformShape const& shape, float baseY, float regionalY,
                      float presence, float peakY, int plateauStep) noexcept {
    float const invWeight = 1.0f / std::max(presence, cell.weight);
    float const landmark = noise::clamp01(shape.landmark * invWeight);
    float const reliefY = (shape.offsetDelta + shape.featureDelta) * invWeight * kBlocksPerOffset;
    float y = baseY + reliefY + regionalY;
    switch (cell.kind) {
    case Landform::Plateau: {
        auto const& t = cell.traits;
        float const tilt = static_cast<float>(0.016 * (cell.localX * std::cos(t.angle) + cell.localZ * std::sin(t.angle)));
        float const step = std::clamp(plateauStep, 6, 48) * (0.80f + 0.4f * noise::hashToUnit(t.variant));
        float const top = noise::lerp(140.0f, 190.0f, noise::smoothstep(0.0f, 95.0f, reliefY + regionalY));
        y = terraceJitter(noise::lerp(y, top, landmark) - tilt, step, t.seed) + tilt;
        return noise::lerp(y, std::clamp(y, 140.0f, 190.0f), landmark);
    }
    case Landform::Alpine: {
        // peakHeight 是区域主脊的参考高度；较低的自定义上限仍然有效。
        float const crest = std::clamp(peakY + 0.32f * (reliefY - 110.0f) + regionalY,
                                       std::min(260.0f, peakY), std::min(315.0f, peakY + 15.0f));
        return noise::lerp(std::min(y, 315.0f), crest, landmark);
    }
    case Landform::Basin: {
        float const bed = noise::lerp(50.0f, 60.0f, noise::smoothstep(-45.0f, 0.0f, reliefY + regionalY));
        return noise::lerp(y, bed, landmark);
    }
    default:
        return y;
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
    auto const [inlandMask, reliefGate] = inlandMasks(vanillaOffset, cfg, worldBlockX, worldBlockZ, worldSeed, noises);
    out.inlandMask         = inlandMask;
    out.reliefGate         = reliefGate;

    float const hScale         = std::max(0.25f, cfg.continentScale);
    float const mountainFactor = std::clamp(cfg.mountainFactor, 0.5f, 1.2f);
    float       newOffset      = vanillaOffset;
    float       newFactor      = vanillaFactor;
    float       newJag         = vanillaJag;
    if (inlandMask > 1e-4f) {
        auto const [wx, wz] = warpLandformCoords(worldBlockX, worldBlockZ, worldSeed, hScale);
        float const canyonZone = noise::smootherstep(0.0f, 0.25f, noise::fbm2D(wx / 2600.0, wz / 2600.0,
                                                                  noise::deriveSeed(worldSeed, 0xA11CE04ull), 2));
        float const canyonField = std::abs(noise::fbm2D(wx / 1100.0, wz / 1100.0,
                                                         noise::deriveSeed(worldSeed, 0xA11CE05ull), 2, 2.0f, 0.35f));

        // 原版只参与最后的混合，不作为各地貌的基面。
        auto const sample = sampleInlandLandforms(worldBlockX, worldBlockZ, worldSeed, config.landforms, hScale, noises);
        LandformWeights const& weights = sample.weights;
        if (inlandMask >= 0.5f) out.biome.province = dominantLandform(weights);
        float dominantWeight = 0;
        out.landforms                  = weights;
        out.cells                      = sample;

        // 每个贡献格子按自己的个体特征单独求形状再加权，同类相邻分区也各不相同。
        auto const transition = transitionLandform(sample, config.landforms);
        float const regionalY = kBlocksPerOffset * cfg.elevationAmplitude
            * noise::fbm2D(wx / 1000.0, wz / 1000.0, noise::deriveSeed(worldSeed, 0xA11CE02ull), 3, 2.0f, 0.35f);
        float const peakY = std::clamp(static_cast<float>(cfg.peakHeight), 160.0f, 315.0f);
        float targetSum = 0.0f;
        float blendWeight = 0.0f, activeWeight = 0.0f, sumPresence = 0.0f, profileSum = 0.0f, summitPin = 0.0f, valleyFloor = 0.0f;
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
            float const coverage = inlandMask * gate;
            if (gullyCoverage) *gullyCoverage += coverage * std::max(0.0f, presence - shape.flatten);
            out.biome.volcanic = std::max(out.biome.volcanic, coverage * shape.volcanic);
            out.biome.crater = std::max(out.biome.crater, coverage * shape.crater);
            out.biome.glacier += coverage * shape.glacier;
            out.biome.badlands += coverage * shape.badlands;
            out.biome.gully += coverage * shape.gullyWall;
            out.biome.playa += coverage * shape.deposits.playa;
            if (cell.kind == out.biome.province && cell.weight > dominantWeight) {
                dominantWeight = cell.weight;
                out.biome.subform = shape.subform;
                out.biome.variant = shape.variant;
            }
            if (cell.kind == Landform::Folded) {
                out.biome.foldRidge += coverage * 2 * shape.rugged;
                out.biome.foldDip += coverage * shape.foldDip;
            }
            out.biome.moraine += coverage * shape.moraine;
            out.biome.sinkholeFloor += coverage * shape.sinkholeFloor;
            out.biome.tepuiTop += coverage * shape.tepuiTop;
            auto const profile = heightProfile(cell.kind);
            float const w = cell.weight * gate * profile.strength;
            float targetY = landformTargetY(cell, shape, profile.baseY, regionalY, presence, peakY,
                                                  config.landforms.plateauStep);
            if (cell.onBelt && cell.kind == Landform::Alpine) {
                targetY = noise::lerp(targetY, sample.ridgeY, 0.86f);
                summitPin += cell.weight * sample.summit;
            } else if (cell.onBelt && cell.kind == Landform::Basin) {
                targetY = noise::lerp(targetY, 60.0f, 0.90f);
                valleyFloor += cell.weight;
            }
            sumPresence += cell.weight * presence;
            profileSum += cell.weight * profile.strength;
            activeWeight += cell.weight * gate;
            targetSum += w * yToOffset(targetY);
            blendWeight += w;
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
                float const rise = shape.featureDelta * kBlocksPerOffset * profile.strength;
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
        float const nonVanilla = 1.0f - weights[static_cast<size_t>(Landform::Vanilla)];
        float const plateauWeight = weights[static_cast<size_t>(Landform::Plateau)];
        float const strength = inlandMask * blendWeight;
        float const targetOffset = blendWeight > 0.0f ? targetSum / blendWeight + transition.offsetDelta : vanillaOffset;

        out.gates.nonVanilla = nonVanilla;
        if (nonVanilla > 0) {
            out.gates.presence = sumPresence / nonVanilla;
            out.gates.profile = profileSum / nonVanilla;
        }
        out.gates.blend = strength;
        out.gates.view = cfg.viewReliefBlocks > 0 ? inlandMask * activeWeight : 0;
        out.gates.summit = inlandMask * reliefGate * summitPin;
        // 混合之后再放入视距尺度的起伏，避免台地、盆地的平整度和目标混合重复衰减它。
        float y = offsetToY(noise::lerp(vanillaOffset, targetOffset, strength));
        y += out.gates.view * viewWave(worldBlockX, worldBlockZ, worldSeed, cfg.viewReliefBlocks, valleyFloor);
        y = noise::lerp(y, peakY, out.gates.summit);
        // 峡谷网按区域出现，台地分区内加深成峡谷地。
        float const canyonLine  = 1.0f - noise::smootherstep(0.02f, 0.12f, canyonField);
        float const canyonFloorY = 45.0f + 5.0f * noise::perlin2D(wx / 710, wz / 710, noise::deriveSeed(worldSeed, 0xA11CE09));
        float const canyonMix = canyonLine * canyonZone * reliefGate * nonVanilla
                              * (1.0f + plateauWeight + weights[static_cast<size_t>(Landform::Cuesta)]);
        float const incision = inlandMask * noise::clamp01(std::max(sample.beltGorge, canyonMix + 2.0f * subCanyon))
                             * noise::smoothstep(0, 0.12f, cfg.canyonDepth);
        out.gates.canyonKeep = 1 - incision;
        float const canyonCut = incision * std::max(0.0f, y - canyonFloorY) / kBlocksPerOffset;
        if (nonVanilla > 0)
            newOffset = std::clamp(yToOffset(y) - canyonCut, yToOffset(-64), yToOffset(315));
        float const landGate = inlandMask * reliefGate;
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
        out.sculpt.gorgeWall = landGate * std::max(out.sculpt.gorgeWall, std::max(canyonBank, 4 * sample.beltGorge * (1 - sample.beltGorge)) * noise::smoothstep(0.0f, 0.03f, canyonCut));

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

        float const plain = inlandMask * sample.plainWeight;
        if (plain > 0) {
            // 地势在河网选线之前收平。宽缓的基面随区域起伏，留下浅洼和低丘。
            float const plainY = 77 + regionalY * 0.32f
                + 4 * noise::perlin2D(wx / 240, wz / 240, noise::deriveSeed(worldSeed, 0xA110B1u));
            newOffset = noise::lerp(newOffset, yToOffset(plainY), plain);
            newFactor = noise::lerp(newFactor, std::max(newFactor, 640.0f), plain);
            newJag *= 1 - plain;
            if (plain >= 0.65f) out.biome.plainBiome = sample.plainBiome;
        }

        out.macroElevation = strength * regionalY / kBlocksPerOffset;
        out.landformDelta  = strength * (targetOffset - vanillaOffset);
        out.canyonCut      = canyonCut;
    }

    CoastShape const coast = evaluateCoast(worldBlockX, worldBlockZ, worldSeed, vanillaOffset, config.coast, config.ocean,
                                           hScale, noises);
    out.coast = coast.weights;
    auto const dominant = std::max_element(coast.weights.begin(), coast.weights.end());
    auto const style = static_cast<size_t>(dominant - coast.weights.begin());
    out.biome.coastStyle = static_cast<CoastStyle>(style);
    out.biome.coastFeature = coast.footprints[style];
    out.biome.lagoon = coast.lagoon;
    out.biome.fjord = coast.weights[static_cast<size_t>(CoastStyle::Fjord)];
    out.gates.coastKeep = 1 - coast.carveMix;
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

    if (cfg.volumetricTerrain) {
        float const cliffs = coast.weights[static_cast<size_t>(CoastStyle::Cliffs)];
        float const stacks = coast.weights[static_cast<size_t>(CoastStyle::Stacks)];
        float const land = inlandMask * reliefGate;
        auto& p = out.sculpt;
        p.shattered = fractureZone(worldBlockX, worldBlockZ, worldSeed, out.landforms, cliffs) * std::max(land, cliffs);
        p.spires = std::max(p.shattered, land * out.landforms[static_cast<size_t>(Landform::Karst)]);
        p.cuestaArch = land * out.landforms[static_cast<size_t>(Landform::Cuesta)];
        p.seaArch = noise::clamp01(cliffs + stacks);
        if (p.shattered > 0) {
            float const local = noise::perlin2D(worldBlockX / 155.0, worldBlockZ / 155.0, worldSeed ^ 0xD402u);
            newFactor = noise::lerp(newFactor, vanillaFactor * (0.40f + 0.10f * local), p.shattered);
        }
    }

    float sculptKeep = 1.0f;
    if (config.decoration.enabled) {
        LakeColumn const lake = lakeAt(worldBlockX, worldBlockZ, worldSeed, config.decoration.tarnChance, noises);
        if (lake.level) {
            out.biome.lakeShore = lake.nearShore;
            if (lake.interior) out.biome.waterY = static_cast<float>(lake.level);
            out.gates.lakeKeep = 1 - lake.bank;
            sculptKeep *= out.gates.lakeKeep;
            float const target = lake.interior ? yToOffset(lake.bedY) : std::max(newOffset, yToOffset(lake.level + 3.0f));
            newOffset = noise::lerp(newOffset, target, lake.bank);
            newFactor = noise::lerp(newFactor, std::max(newFactor, 640.0f), lake.bank);
            newJag *= 1.0f - lake.bank;
        }
    }
    out.reshapedOffset = newOffset;
    if (gullyCoverage) *gullyCoverage = noise::clamp01(*gullyCoverage) * sculptKeep;
    out.sculpt.shattered *= sculptKeep;
    out.sculpt.spires *= sculptKeep;
    out.sculpt.cuestaArch *= sculptKeep;
    out.sculpt.seaArch *= sculptKeep;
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

float riverCoastGate(Config const& config, float offset) noexcept {
    return config.overworld.canyonDepth > 0.0f ? noise::smootherstep(-0.62f, -0.55f, offset) : 0.0f;
}

// 坡向与汇流都取下切前的完整地面，避免河网反向影响自己的选线。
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
        slot = {qx, qz, offsetToY(base.reshapedOffset), true};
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
    float surfaceY = baseY;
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
        out.gates.riverKeep = 1 - river.center;
        out.biome.river = river.influence;
        out.biome.oxbow = river.oxbow;
        out.biome.terrace = river.terrace;
        out.reshapedOffset = yToOffset(river.surfaceY);
        out.reshapedJag *= out.gates.riverKeep;
        out.reshapedFactor = noise::lerp(out.reshapedFactor, std::max(out.reshapedFactor, 640.0f), river.center);
        out.sculpt.shattered *= out.gates.riverKeep;
        out.sculpt.spires *= out.gates.riverKeep;
        out.sculpt.cuestaArch *= out.gates.riverKeep;
        out.sculpt.seaArch *= out.gates.riverKeep;
        out.sculpt.karstRise *= out.gates.riverKeep;
        out.sculpt.strataWall *= out.gates.riverKeep;
        out.sculpt.surfErosion *= out.gates.riverKeep;
        out.sculpt.gorgeWall *= out.gates.riverKeep;
        out.sculpt.warpWall *= out.gates.riverKeep;
        out.sculpt.plain *= out.gates.riverKeep;
        out.sculpt.faultFloor *= out.gates.riverKeep;
        out.sculpt.sinkholeFloor *= out.gates.riverKeep;
    }
    return out;
}

LandformSurfaceProbe probeLandformSurface(
    Config const& config, int worldBlockX, int worldBlockZ, uint64_t worldSeed, float vanillaOffset, OverworldNoises3d const* noises
) noexcept {
    LandformSurfaceProbe probe{};
    float const hScale = std::max(0.25f, config.overworld.continentScale);
    float cliffWeight = 0;
    if (config.enabled && config.overworld.enabled && config.coast.enabled
        && vanillaOffset > -0.65f && vanillaOffset < -0.35f) {
        auto const shore = evaluateCoast(worldBlockX, worldBlockZ, worldSeed, vanillaOffset, config.coast, config.ocean,
                                         hScale, noises);
        cliffWeight = shore.weights[static_cast<size_t>(CoastStyle::Cliffs)];
        probe.cove = shore.cove;
        probe.duneCoast = shore.dunes;
        probe.shorePlatform = shore.platform;
    }
    if (config.overworld.volumetricTerrain && cliffWeight > 0)
        probe.fracturedRock = cliffWeight * fractureZone(worldBlockX, worldBlockZ, worldSeed, {}, cliffWeight);
    auto const masks = inlandMasks(vanillaOffset, config.overworld, worldBlockX, worldBlockZ, worldSeed, noises);
    if (!config.enabled || !config.overworld.enabled || !config.landforms.enabled
        || masks.inland <= 1e-4f) {
        probe.weights[static_cast<size_t>(Landform::Vanilla)] = 1.0f;
        return probe;
    }
    auto const sample = sampleInlandLandforms(worldBlockX, worldBlockZ, worldSeed, config.landforms, hScale, noises);
    probe.dominant              = dominantLandform(sample.weights);
    probe.weights               = sample.weights;
    if (config.overworld.volumetricTerrain)
        probe.fracturedRock = std::max(masks.inland * masks.relief, cliffWeight)
                            * fractureZone(worldBlockX, worldBlockZ, worldSeed, sample.weights, cliffWeight);
    probe.nonVanilla            = 1.0f - sample.weights[static_cast<size_t>(Landform::Vanilla)];
    auto const [wx, wz] = warpLandformCoords(worldBlockX, worldBlockZ, worldSeed, hScale);
    probe.deposits.add(transitionLandform(sample, config.landforms).deposits, masks.inland * masks.relief);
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
        ow.viewReliefBlocks   = 42.0f;
        ow.jaggednessBoost    = 0.03f;
        ow.mountainFactor     = 0.92f;
        ow.canyonDepth        = 0.06f;
        ow.peakHeight         = 307;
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
        ow.viewReliefBlocks   = 35.0f;
        ow.jaggednessBoost    = 0.06f;
        ow.mountainFactor     = 0.85f;
        ow.canyonDepth        = 0.12f;
        ow.peakHeight         = 314;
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
        ow.viewReliefBlocks   = 60.0f;
        ow.jaggednessBoost    = 0.14f;
        ow.mountainFactor     = 0.72f;
        ow.canyonDepth        = 0.22f;
        ow.peakHeight         = 315;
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
