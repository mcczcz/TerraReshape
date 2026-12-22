#include "WorldGen/Overworld/MacroTerrain.h"
#include "WorldGen/Overworld/Hydrology.h"
#include "WorldGen/Overworld/RegionalLandmarks.h"
#include "Core/Noise/Noise.h"
#include <algorithm>
#include <cmath>
#include <iterator>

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

// 群系和装饰分别采样，但山口、奇观替换原有地表的权重必须一致。
float applyRegionalSurface(auto& surface, regional::Landmark const& site) noexcept {
    float const keep = (1 - surface.pass) * (1 - site.weight);
    if (keep < 1) {
        float const weight = (1 - surface.pass) * site.weight;
        surface.glacier = keep * surface.glacier + weight * site.ice;
        surface.moraine = keep * surface.moraine + weight * site.moraine;
        surface.volcanic *= keep;
        surface.crater *= keep;
        surface.badlands *= keep;
    }
    return keep;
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
        sumSquares += cell.weight * cell.weight;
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

// 分区内沿地貌走向采样两种尺度，造山带直接使用弯曲的横剖面和沿脊距离。
float viewRelief(LandformCell const& cell, LandformShape const& shape, float presence,
                 double wx, double wz, float amplitude) noexcept {
    if (amplitude <= 0 || presence <= 0) return 0;
    auto const& t = cell.traits;
    double const c = std::cos(t.angle), s = std::sin(t.angle);
    double const x = cell.onBelt || cell.kind == Landform::Rift ? cell.localX : wx;
    double const z = cell.onBelt || cell.kind == Landform::Rift ? cell.localZ : wz;
    double const u = (x * c + z * s) / t.scale, v = (z * c - x * s) / t.scale;
    float const flat = noise::clamp01(shape.flatten / presence);
    double across = 260, along = 430;
    float gain;
    switch (cell.kind) {
    case Landform::Hills: gain = 1.0f; break;
    case Landform::Alpine:
        across = 185;
        along = 550;
        gain = (1.35f + 0.65f * noise::clamp01(shape.rugged / presence)) * (1 - 0.90f * flat);
        break;
    case Landform::Cuesta:
    case Landform::Folded: across = 170; along = 610; gain = 0.83f; break;
    case Landform::Plateau: gain = 0.42f - 0.20f * flat; break;
    case Landform::Basin: gain = 0.58f * (1 - flat) + 0.08f; break;
    case Landform::Rift: across = 330; along = 640; gain = 0.56f - 0.46f * flat; break;
    case Landform::Volcano:
        // 锥面和流道已有径向坡度，外围低地才叠加缓丘。
        gain = 0.44f * (1 - noise::clamp01(shape.volcanic / presence));
        break;
    case Landform::Karst: gain = 0.18f; break;
    case Landform::Butte: gain = 0.24f; break;
    default: return 0;
    }
    auto const key = noise::deriveSeed(t.seed, 0xA11CE08ull);
    float const wide = noise::perlin2D(u / across, v / along, key);
    float const detail = noise::perlin2D((u + 0.36 * v) / (across * 0.54), v / (along * 0.72), key ^ 0x91u);
    float const level = shape.levelGround;
    return amplitude * t.amplitude * noise::lerp(gain, 0.085f, level)
         * (1.48f * wide + 0.52f * detail * (1 - level));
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
    float levelGround = 0;
    float detailKeep = 1;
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
        float blendWeight = 0.0f, activeWeight = 0.0f, sumPresence = 0.0f, profileSum = 0.0f, summitPin = 0.0f;
        float reliefY = 0.0f;
        float const amplitude = std::clamp(cfg.viewReliefBlocks, 0.0f, 60.0f);
        float rugged        = 0.0f;
        float flatten       = reliefGate * transition.flatten;
        float jagSignal     = 0.0f;
        float subCanyon     = transition.canyon;
        out.biome.badlands = inlandMask * reliefGate * transition.badlands;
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
            levelGround += coverage * cell.weight * shape.levelGround;
            reliefY += coverage * std::min(cell.weight, presence) * viewRelief(cell, shape, presence, wx, wz, amplitude);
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
            float const localStrength = noise::lerp(profile.strength, 0.97f, shape.levelGround);
            float const w = cell.weight * gate * localStrength;
            float targetY = landformTargetY(cell, shape, profile.baseY, regionalY, presence, peakY,
                                                  config.landforms.plateauStep);
            if (cell.onBelt && cell.kind == Landform::Alpine) {
                float const valley = noise::clamp01(shape.flatten / std::max(presence, cell.weight));
                targetY = noise::lerp(targetY, sample.ridgeY, 0.86f * (1 - valley));
                summitPin += cell.weight * sample.summit * (1 - valley);
            } else if (cell.onBelt && cell.kind == Landform::Basin) {
                // 山间槽谷留出高于海面的宽谷底，独立盆地仍按原有深度沉降。
                targetY = noise::lerp(targetY, 76.0f + 0.42f * regionalY, 0.94f);
            } else if (cell.kind == Landform::Hills) {
                targetY = noise::lerp(targetY, 89.0f + 0.50f * regionalY, shape.levelGround);
            }
            sumPresence += cell.weight * presence;
            profileSum += cell.weight * localStrength;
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
        // 扇面越接近谷底，越少受周边山坡的起伏干扰。
        float const apron = inlandMask * reliefGate * noise::clamp01(transition.flatten);
        levelGround = std::max(levelGround, apron);
        float y = offsetToY(noise::lerp(vanillaOffset, targetOffset, strength));
        y += reliefY * (1 - 0.85f * apron);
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
        out.biome.rain = landGate * sample.belt.rain;
        out.biome.pass = landGate * sample.belt.pass;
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

        levelGround = noise::clamp01(levelGround) * (1 - incision);
        float const plain = inlandMask * sample.plainWeight * (1 - incision);
        if (plain > 0) {
            // 地势在河网选线之前收平。宽缓的基面随区域起伏，留下浅洼和低丘。
            float const plainY = 77 + regionalY * 0.32f
                + 4 * noise::perlin2D(wx / 240, wz / 240, noise::deriveSeed(worldSeed, 0xA110B1u));
            newOffset = noise::lerp(newOffset, yToOffset(plainY), plain);
            levelGround = std::max(levelGround, plain);
            if (plain >= 0.65f) out.biome.plainBiome = sample.plainBiome;
        }

        // 山前平原承接冲积扇，山口最后压平主峰、支脊和峡谷；河湖选线仍读取这份基面。
        auto const& belt = sample.belt;
        float const foreplain = 0.84f * landGate * belt.apron * (1 - incision);
        newOffset = noise::lerp(newOffset, yToOffset(81 + 0.4f * regionalY), foreplain);
        levelGround = std::max(levelGround, foreplain);
        float const pass = out.biome.pass;
        auto const site = regional::sample(worldBlockX, worldBlockZ, worldSeed, config, noises,
                                           landGate * nonVanilla, pass);
        if (site.weight > 0) {
            newOffset = noise::lerp(newOffset, yToOffset(site.targetY), site.weight);
            if (site.weight * (1 - pass) > 0.35f) {
                out.biome.wonder = site.kind;
                out.biome.plainBiome = PlainBiome::None;
            }
            if (site.roof > site.floor) {
                out.sculpt.openingFloor = site.floor;
                out.sculpt.openingRoof = noise::lerp(site.floor, site.roof, noise::smoothstep(0.55f, 0.95f, site.weight));
            }
        }
        if (pass > 0) {
            float const portal = cfg.volumetricTerrain ? noise::smoothstep(0.8f, 1, pass) : 0;
            newOffset = noise::lerp(newOffset, yToOffset(belt.passY + portal * belt.tunnelRise), pass);
            if (portal > 0 && belt.tunnelClearance > 0) {
                out.sculpt.openingFloor = belt.passY - 4;
                out.sculpt.openingRoof = out.sculpt.openingFloor + portal * belt.tunnelClearance;
            }
        }
        detailKeep = applyRegionalSurface(out.biome, site);
        levelGround = std::max(levelGround, 1 - detailKeep);
        out.biome.playa *= detailKeep;
        out.biome.sinkholeFloor *= detailKeep;
        out.sculpt.sinkholeFloor *= detailKeep;
        out.sculpt.faultFloor *= detailKeep;
        out.sculpt.warpWall *= detailKeep;
        out.sculpt.strataWall *= detailKeep;
        out.sculpt.gorgeWall *= detailKeep;
        out.sculpt.karstRise *= detailKeep;
        out.macroElevation = strength * regionalY / kBlocksPerOffset;
        out.landformDelta  = strength * (targetOffset - vanillaOffset);
        out.canyonCut      = canyonCut;
    }

    float const riverKeep = noises && config.overworld.canyonDepth > 0.0f
        ? riverValleyMask(*noises, worldBlockX, worldBlockZ, vanillaOffset, worldSeed) : 0.0f;
    CoastShape const coast = evaluateCoast(worldBlockX, worldBlockZ, worldSeed, vanillaOffset, config.coast, config.ocean,
                                           hScale, noises, riverKeep);
    out.coast = coast.weights;
    auto const dominant = std::max_element(coast.weights.begin(), coast.weights.end());
    auto const style = static_cast<size_t>(dominant - coast.weights.begin());
    out.biome.coastStyle = static_cast<CoastStyle>(style);
    out.biome.coastFeature = coast.footprints[style];
    if (coast.pinnacles > 0.20f) out.biome.wonder = NaturalWonder::SeaPinnacles;
    if (coast.chain > 0.20f) out.biome.wonder = NaturalWonder::VolcanicChain;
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
        newOffset      = std::clamp(coastOffset, std::min(vanillaOffset, floor), yToOffset(315.0f));
        newFactor     *= noise::lerp(1.0f, mountainFactor, coast.rugged);
    }

    // 只在低缓的陆侧铺开滨海平原，海崖、峡湾和沙丘等专属海岸仍按各自剖面生成。
    float const lowland = out.landforms[static_cast<size_t>(Landform::Hills)]
                        + out.landforms[static_cast<size_t>(Landform::Basin)];
    if (config.coast.enabled && noises && lowland > 0 && inlandMask > 0 && vanillaOffset < -0.31f) {
        float const plain = inlandMask * lowland * coast.weights[static_cast<size_t>(CoastStyle::Vanilla)]
                          * sampleProvinceClimate(*noises, worldSeed, worldBlockX, worldBlockZ).maritime
                          * (1 - noise::smootherstep(-0.44f, -0.31f, vanillaOffset)) * out.gates.canyonKeep;
        newOffset = noise::lerp(newOffset, yToOffset(70.0f + 0.35f * kBlocksPerOffset * out.macroElevation), plain);
        levelGround = std::max(levelGround, plain);
    }
    newFactor = noise::lerp(newFactor, std::max(newFactor, 640.0f), levelGround);
    newJag *= 1 - levelGround;
    if (gullyCoverage) *gullyCoverage *= 1 - levelGround;
    if (cfg.volumetricTerrain) {
        float const cliffs = coast.weights[static_cast<size_t>(CoastStyle::Cliffs)];
        float const stacks = coast.weights[static_cast<size_t>(CoastStyle::Stacks)];
        float const land = inlandMask * reliefGate;
        auto& p = out.sculpt;
        p.shattered = fractureZone(worldBlockX, worldBlockZ, worldSeed, out.landforms, cliffs)
                    * std::max(land * (1 - levelGround), cliffs);
        p.spires = std::max(p.shattered, land * (1 - levelGround) * out.landforms[static_cast<size_t>(Landform::Karst)]);
        p.cuestaArch = land * detailKeep * out.landforms[static_cast<size_t>(Landform::Cuesta)];
        p.seaArch = noise::clamp01(cliffs + stacks);
        if (p.shattered > 0) {
            float const local = noise::perlin2D(worldBlockX / 155.0, worldBlockZ / 155.0, worldSeed ^ 0xD402u);
            newFactor = noise::lerp(newFactor, vanillaFactor * (0.40f + 0.10f * local), p.shattered);
        }
    }

    out.reshapedOffset = newOffset;
    if (gullyCoverage) *gullyCoverage = noise::clamp01(*gullyCoverage);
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

MacroTerrainEval drainageTerrain(Config const& config, OverworldNoises3d const& noises, int x, int z, uint64_t seed) noexcept {
    float const offset = vanillaOffsetAt(noises, x, z);
    return terrainBeforeRivers(config, x, z, seed, offset, 0.0f, 0.0f, &noises);
}

float drainageSurfaceY(Config const& config, OverworldNoises3d const& noises, int x, int z, uint64_t seed) noexcept {
    return offsetToY(drainageTerrain(config, noises, x, z, seed).reshapedOffset);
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
    RiverColumn river{surfaceY, 0};
    if (coastGate > 0) {
        river = carveRiverNetwork(config, *noises, x, z, seed, surfaceY, coastGate);
        surfaceY = river.surfaceY;
        out.gates.riverKeep = 1 - river.center;
        out.biome.river = river.influence;
        out.biome.oxbow = river.oxbow;
        out.biome.terrace = river.terrace;
        out.biome.river = std::max(out.biome.river, river.channel);
    }
    // 河床和湖盆共用河口。只收紧两侧堤岸，给入湖支流和溢流口留出缺口。
    auto const lake = lakeAt(config, *noises, x, z, seed);
    if (lake.level) {
        out.biome.lakeShore = lake.nearShore;
        if (lake.nearShore) out.biome.lakeKind = lake.kind;
        if (lake.wet()) out.biome.waterY = static_cast<float>(lake.level);
        float const shore = lake.interior ? lake.bedY : std::max(surfaceY, lake.level + 2.0f);
        float const passage = lake.connected ? river.channel * noise::smoothstep(0.68f, 0.94f, lake.distance) : 0;
        float const target = noise::lerp(shore, std::min(shore, surfaceY), passage);
        surfaceY = noise::lerp(surfaceY, target, lake.bank);
        out.gates.lakeKeep = 1 - lake.bank;
    }
    if (surfaceY != baseY) out.reshapedOffset = yToOffset(surfaceY);
    float const keep = std::min(out.gates.riverKeep, 1 - river.terrace) * out.gates.lakeKeep;
    if (keep < 1) {
        out.reshapedJag *= keep;
        out.reshapedFactor = noise::lerp(std::max(out.reshapedFactor, 640.0f), out.reshapedFactor, keep);
        out.sculpt.shattered *= keep;
        out.sculpt.spires *= keep;
        out.sculpt.cuestaArch *= keep;
        out.sculpt.seaArch *= keep;
        out.sculpt.karstRise *= keep;
        out.sculpt.strataWall *= keep;
        out.sculpt.surfErosion *= keep;
        out.sculpt.gorgeWall *= keep;
        out.sculpt.warpWall *= keep;
        out.sculpt.plain *= keep;
        out.sculpt.faultFloor *= keep;
        out.sculpt.sinkholeFloor *= keep;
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
        && vanillaOffset > -0.65f && vanillaOffset < -0.22f) {
        float const riverKeep = noises && config.overworld.canyonDepth > 0.0f
            ? riverValleyMask(*noises, worldBlockX, worldBlockZ, vanillaOffset, worldSeed) : 0.0f;
        auto const shore = evaluateCoast(worldBlockX, worldBlockZ, worldSeed, vanillaOffset, config.coast, config.ocean,
                                         hScale, noises, riverKeep);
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
    auto const transition = transitionLandform(sample, config.landforms);
    float const land = masks.inland * masks.relief;
    probe.rain = land * sample.belt.rain;
    probe.pass = land * sample.belt.pass;
    probe.deposits.add(transition.deposits, land);
    probe.moraine = land * transition.moraine;
    probe.badlands = land * transition.badlands;
    probe.talus = land * transition.talus;
    float levelGround = 0;
    for (size_t i = 0; i < sample.count; ++i) {
        LandformCell const& cell = sample.cells[i];
        if (cell.kind == Landform::Vanilla || cell.weight <= 0.0f) {
            continue;
        }
        LandformShape const shape = evaluateLandform(cell, wx, wz, presenceOf(cell), worldSeed, hScale, config.landforms, noises);
        float const gate = masks.inland * (cell.kind == Landform::Hills ? 1.0f : masks.relief);
        float const level = gate * cell.weight * shape.levelGround;
        levelGround += level;
        if (cell.kind == Landform::Hills) probe.meadow += level;
        probe.volcanic = std::max(probe.volcanic, gate * shape.volcanic);
        probe.crater   = std::max(probe.crater, gate * shape.crater);
        probe.glacier += gate * shape.glacier;
        probe.badlands += gate * shape.badlands;
        probe.moraine += gate * shape.moraine;
        probe.deposits.add(shape.deposits, gate);
        probe.bare += gate * shape.bare;
        probe.scrub += gate * shape.scrub;
        probe.talus += gate * shape.talus;
        if (cell.kind == Landform::Folded) {
            probe.foldRidge += 2.0f * gate * shape.rugged;
            probe.foldDip += gate * shape.foldDip;
        }
    }
    probe.fracturedRock *= 1 - std::max(levelGround, land * noise::clamp01(transition.flatten)) * (1 - cliffWeight);
    if (config.decoration.volcanicSurface) {
        probe.bare = noise::lerp(probe.bare, 0.92f, probe.deposits.ash);
        probe.bare *= 1 - 0.85f * probe.deposits.volcanicSoil;
    }
    auto const site = regional::sample(worldBlockX, worldBlockZ, worldSeed, config, noises,
                                       land * probe.nonVanilla, probe.pass);
    float const keep = applyRegionalSurface(probe, site);
    if (site.kind == NaturalWonder::DrownedForest) probe.drownedForest = site.weight * (1 - probe.pass);
    if (keep < 1) {
        SurfaceDeposits deposits{};
        deposits.add(probe.deposits, keep);
        probe.deposits = deposits;
        probe.fracturedRock *= keep;
        probe.talus *= keep;
    }
    probe.meadow = std::max(probe.meadow, probe.pass);
    probe.bare = noise::clamp01(probe.bare * (1 - probe.pass) - 0.25f * probe.rain);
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
    // 各预设以 grand 为基准，只列出不同的参数。
    static constexpr TerrainPreset presets[] = {
        kGrandTerrainPreset,
        {
            .name = "vanilla_plus",
            .overworld = {
                .elevationAmplitude = 0.03f,
                .viewReliefBlocks   = 42.0f,
                .jaggednessBoost    = 0.03f,
                .mountainFactor     = 0.92f,
                .canyonDepth        = 0.06f,
                .peakHeight         = 307,
                .oceanProtectionMax = -0.42f,
            },
            .landforms = {
                .provinceSize   = 2200,
                .blendWidth     = 400,
                .vanillaWeight  = 14.0f,
                .plateauWeight  = 1.0f,
                .alpineWeight   = 1.5f,
                .karstWeight    = 0.5f,
                .basinWeight    = 0.5f,
                .cuestaWeight   = 0.8f,
                .foldedWeight   = 0.6f,
                .volcanoWeight  = 0.2f,
                .butteWeight    = 0.6f,
                .riftWeight     = 0.4f,
                .cellVariation  = 0.3f,
                .hillsAmplitude = 0.10f,
                .plateauHeight  = 0.20f,
                .plateauStep    = 16,
                .alpineHeight   = 0.70f,
                .karstHeight    = 0.28f,
                .karstSpacing   = 72,
                .basinDepth     = 0.10f,
                .cuestaHeight   = 0.15f,
                .foldedHeight   = 0.20f,
                .volcanoHeight  = 0.55f,
                .volcanoSpacing = 1000,
                .butteHeight    = 0.20f,
                .butteSpacing   = 260,
            },
            .coast = {
                .vanillaWeight  = 3.0f,
                .cliffWeight    = 1.0f,
                .stackWeight    = 0.6f,
                .fjordWeight    = 0.4f,
                .duneWeight     = 0.55f,
                .spitWeight     = 0.30f,
                .platformWeight = 0.35f,
                .cliffHeight    = 0.10f,
                .stackHeight    = 0.14f,
                .stackSpacing   = 80,
                .fjordFloorY    = 46,
            },
            .caves  = {.cavernStrength = 0.20f, .fissureStrength = 0.15f},
            .nether = {.hallOpenness = 0.18f, .pillarStrength = 0.15f},
            .end    = {.outerIslandBoost = 0.20f, .verticalLayering = 0.15f},
        },
        {
            .name = "extreme",
            .overworld = {
                .continentScale     = 1.3f,
                .elevationAmplitude = 0.08f,
                .viewReliefBlocks   = 60.0f,
                .jaggednessBoost    = 0.14f,
                .mountainFactor     = 0.72f,
                .canyonDepth        = 0.22f,
                .peakHeight         = 315,
            },
            .landforms = {
                .provinceSize   = 3200,
                .blendWidth     = 420,
                .vanillaWeight  = 1.0f,
                .hillsWeight    = 2.0f,
                .plateauWeight  = 2.5f,
                .alpineWeight   = 3.0f,
                .karstWeight    = 1.5f,
                .cuestaWeight   = 1.5f,
                .foldedWeight   = 1.5f,
                .volcanoWeight  = 1.0f,
                .butteWeight    = 1.2f,
                .riftWeight     = 1.1f,
                .cellVariation  = 0.55f,
                .hillsAmplitude = 0.20f,
                .plateauHeight  = 0.42f,
                .plateauStep    = 22,
                .alpineHeight   = 1.35f,
                .karstHeight    = 0.65f,
                .karstSpacing   = 88,
                .basinDepth     = 0.18f,
                .cuestaHeight   = 0.30f,
                .foldedHeight   = 0.42f,
                .volcanoHeight  = 1.10f,
                .volcanoSpacing = 800,
                .butteHeight    = 0.42f,
                .butteSpacing   = 220,
            },
            .coast = {
                .regionSize     = 1000,
                .vanillaWeight  = 0.8f,
                .cliffWeight    = 2.0f,
                .stackWeight    = 1.4f,
                .fjordWeight    = 1.2f,
                .duneWeight     = 1.0f,
                .spitWeight     = 0.70f,
                .platformWeight = 0.85f,
                .cliffHeight    = 0.22f,
                .stackHeight    = 0.28f,
                .stackSpacing   = 64,
                .fjordFloorY    = 30,
            },
            .caves  = {.cavernStrength = 0.50f, .fissureStrength = 0.40f},
            .nether = {.hallOpenness = 0.45f, .pillarStrength = 0.40f},
            .end    = {.outerIslandBoost = 0.55f, .verticalLayering = 0.48f},
        },
    };

    auto const* preset = std::ranges::find(presets, presetName, &TerrainPreset::name);
    if (preset == std::end(presets)) {
        return false;
    }

    auto overworld = preset->overworld;
    overworld.enabled           = config.overworld.enabled;
    overworld.villages          = config.overworld.villages;
    overworld.volumetricTerrain = config.overworld.volumetricTerrain;

    config.preset    = preset->name;
    config.overworld = overworld;
    config.landforms = preset->landforms;
    config.coast     = preset->coast;
    config.ocean     = preset->ocean;

    config.caves.cavernStrength   = preset->caves.cavernStrength;
    config.caves.fissureStrength  = preset->caves.fissureStrength;
    config.nether.hallOpenness    = preset->nether.hallOpenness;
    config.nether.pillarStrength  = preset->nether.pillarStrength;
    config.end.outerIslandBoost   = preset->end.outerIslandBoost;
    config.end.verticalLayering   = preset->end.verticalLayering;
    return true;
}

} // namespace terra_reshape::worldgen
