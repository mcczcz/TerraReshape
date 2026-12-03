#include "WorldGen/Overworld/MacroTerrain.h"
#include "WorldGen/Overworld/Hydrology.h"
#include "mc/world/level/levelgen/synth/OverworldNoises3d.h"

#include "Config/Config.h"
#include "Core/HookResolver.h"
#include "Core/Noise/Noise.h"
#include "mc/world/level/levelgen/v1/OverworldGeneratorMultinoise.h"
#include "mc/world/level/storage/TerrainInfo.h"
#include "Core/WorldContext.h"
#include "mod/Global.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <utility>

namespace terra_reshape::worldgen {

namespace {

// Exact 12-byte POD matching mc/world/level/storage/TerrainInfo layout:
// offset (+0), factor (+4), jag (+8).
struct RawTerrainInfo {
    float offset;
    float factor;
    float jag;
};
static_assert(sizeof(RawTerrainInfo) == sizeof(TerrainInfo) && alignof(RawTerrainInfo) == alignof(TerrainInfo));

// Verified MSVC x64 ABI for OverworldGeneratorMultinoise::_attenuateOffsetAndFactor (0x1485E31F0):
//   rcx = outResult* (hidden RVO return pointer, also returned in rax)
//   rdx = DividedPos2d<4> packed as uint64_t (low32 = quartX, high32 = quartZ)
//   r8  = defaultTerrainInfo* (12-byte struct passed by hidden pointer)
//   r9  = ChunkBlender const* testFixedChunkBlender
//   arg4 ([rsp+28h]) = ChunkBlenderFactory* chunkBlenderFactory
using AttenuateFn = RawTerrainInfo* (*)(
    RawTerrainInfo*       outResult,
    uint64_t              packedQuartPos,
    RawTerrainInfo const* defaultTerrainInfo,
    void const*           testFixedChunkBlender,
    void*                 chunkBlenderFactory
);

constexpr float kBlocksPerOffset = 128.0f;

// 原版参考高度换算：surfaceY ~= 128 * (1 + offset)。
[[nodiscard]] constexpr float offsetToY(float offset) noexcept { return (offset + 1.0f) * kBlocksPerOffset; }
[[nodiscard]] constexpr float yToOffset(float y) noexcept { return y / kBlocksPerOffset - 1.0f; }

// 所有台地区共享同一套绝对高度层级，层厚随高度浮动。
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
    return sample;
}

core::DynamicHook     gAttenuateHook;
AttenuateFn           gOrigAttenuate = nullptr;
std::atomic<uint64_t> gSampleCounter{0};
std::atomic<uint64_t> gReshapedCounter{0};
std::atomic<float>    gLastVanillaOffset{0.0f};
std::atomic<float>    gLastReshapedOffset{0.0f};
std::atomic<float>    gMaxAbsDelta{0.0f};

// 密度生成通常紧跟同线程的地形缓存填充。跨线程或被覆盖的列用同一组原版参数重算。
struct SculptCacheEntry {
    int x = 0, z = 0;
    bool valid = false;
    DensitySculptProbe probe{};
};

SculptCacheEntry& sculptCacheSlot(
    std::shared_ptr<Config const> const& config, int x, int z, uint64_t seed, OverworldNoises3d const* noises
) {
    struct Cache {
        std::shared_ptr<Config const> config;
        uint64_t seed = 0;
        OverworldNoises3d const* noises = nullptr;
        std::array<SculptCacheEntry, 16 * 16> columns{};
    };
    thread_local Cache cache;
    if (cache.config != config || cache.seed != seed || cache.noises != noises) {
        cache.config = config;
        cache.seed = seed;
        cache.noises = noises;
        cache.columns = {};
    }
    return cache.columns[(static_cast<unsigned>(x) & 15u) * 16 + (static_cast<unsigned>(z) & 15u)];
}

[[nodiscard]] core::GeneratorBinding resolveOverworld(void const* fixedBlender, void const* blenderFactory) noexcept {
    auto const& ctx = core::WorldContext::getInstance();
    if (blenderFactory) {
        if (auto binding = ctx.find(blenderFactory)) {
            return *binding;
        }
    }
    if (fixedBlender) {
        if (auto binding = ctx.find(fixedBlender)) {
            return *binding;
        }
    }
    return {ctx.latestSeed(core::DimensionKind::Overworld), core::DimensionKind::Overworld};
}

RawTerrainInfo* attenuateDetour(
    RawTerrainInfo*       outResult,
    uint64_t              packedQuartPos,
    RawTerrainInfo const* defaultTerrainInfo,
    void const*           testFixedChunkBlender,
    void*                 chunkBlenderFactory
) {
    auto const config = ConfigManager::getInstance().snapshot();
    if (!config->enabled || !config->overworld.enabled || !defaultTerrainInfo) {
        return gOrigAttenuate(outResult, packedQuartPos, defaultTerrainInfo, testFixedChunkBlender, chunkBlenderFactory);
    }

    int32_t const  quartX = static_cast<int32_t>(packedQuartPos & 0xFFFFFFFFull);
    int32_t const  quartZ = static_cast<int32_t>((packedQuartPos >> 32) & 0xFFFFFFFFull);
    auto const binding = resolveOverworld(testFixedChunkBlender, chunkBlenderFactory);

    MacroTerrainEval const eval = evaluateOverworldMacro(
        *config,
        quartX * 4,
        quartZ * 4,
        binding.seed,
        defaultTerrainInfo->offset,
        defaultTerrainInfo->factor,
        defaultTerrainInfo->jag,
        binding.noises
    );

    RawTerrainInfo modified{eval.reshapedOffset, eval.reshapedFactor, eval.reshapedJag};
    sculptCacheSlot(config, quartX, quartZ, binding.seed, binding.noises) = {quartX, quartZ, true, eval.sculpt};

    gSampleCounter.fetch_add(1, std::memory_order_relaxed);
    float const delta = std::abs(eval.reshapedOffset - eval.vanillaOffset);
    if (delta > 0.005f) {
        gReshapedCounter.fetch_add(1, std::memory_order_relaxed);
    }
    gLastVanillaOffset.store(eval.vanillaOffset, std::memory_order_relaxed);
    gLastReshapedOffset.store(eval.reshapedOffset, std::memory_order_relaxed);
    float prevMax = gMaxAbsDelta.load(std::memory_order_relaxed);
    while (delta > prevMax && !gMaxAbsDelta.compare_exchange_weak(prevMax, delta, std::memory_order_relaxed)) {}

    return gOrigAttenuate(outResult, packedQuartPos, &modified, testFixedChunkBlender, chunkBlenderFactory);
}

} // namespace

MacroTerrainEval evaluateOverworldMacro(
    Config const& config,
    int      worldBlockX,
    int      worldBlockZ,
    uint64_t worldSeed,
    float    vanillaOffset,
    float    vanillaFactor,
    float    vanillaJag,
    OverworldNoises3d const* noises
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
    float riverMix = 0.0f;
    float const riverKeep = noises && (inlandMask > 1e-4f || config.coast.enabled)
        ? riverValleyMask(*noises, worldBlockX, worldBlockZ, vanillaOffset) : 0.0f;

    // 河口延伸到浅海，海岸塑形完成后再下切，避免海崖挡住水路。
    double wx = 0.0, wz = 0.0;
    float canyonZone = 0.0f, canyonField = 0.0f;
    auto const channelField = [&](double x, double z) {
        return noise::fbm2D(x / 1100.0, z / 1100.0, noise::deriveSeed(worldSeed, 0xA11CE05ull), 2, 2.0f, 0.35f);
    };
    if (inlandMask > 1e-4f || (cfg.canyonDepth > 0.0f && vanillaOffset > -0.62f)) {
        auto const coords = warpLandformCoords(worldBlockX, worldBlockZ, worldSeed, hScale);
        wx = coords.first;
        wz = coords.second;
        canyonZone = noise::smootherstep(0.0f, 0.25f, noise::fbm2D(wx / 2600.0, wz / 2600.0,
                                                                  noise::deriveSeed(worldSeed, 0xA11CE04ull), 2));
        canyonField = std::abs(channelField(wx, wz));
        if (cfg.canyonDepth > 0.0f && canyonField < 0.25f) {
            double const step = 4.0 / hScale;
            float const gradient = std::hypot(channelField(wx + step, wz) - channelField(wx - step, wz),
                                              channelField(wx, wz + step) - channelField(wx, wz - step)) / 8.0f;
            float const distance = canyonField / std::max(gradient, 0.00005f) * hScale;
            float const halfWidth = noise::lerp(4.0f, 10.0f, canyonZone);
            riverMix = (1.0f - noise::smootherstep(halfWidth, halfWidth + 6.0f, distance))
                     * noise::smootherstep(-0.62f, -0.55f, vanillaOffset);
        }
    }

    if (inlandMask > 1e-4f) {
        // 所有地貌都以原版 offset 为基准叠加增量：原版的平原、河谷、沼泽、山峰都保留，
        // 只在其上按地貌分区改变起伏，不再把内陆压成同一基面。
        auto const sample = sampleInlandLandforms(worldBlockX, worldBlockZ, worldSeed, vanillaOffset, config.landforms, hScale, noises);
        LandformWeights const& weights = sample.weights;
        out.landforms                  = weights;
        out.cells                      = sample;

        // 每个贡献格子按自己的个体特征单独求形状再加权，同类相邻分区也各不相同。
        float landformDelta = 0.0f;
        float featureDelta  = 0.0f;
        float rugged        = 0.0f;
        float flatten       = 0.0f;
        float jagSignal     = 0.0f;
        float subCanyon     = 0.0f;
        for (size_t i = 0; i < sample.count; ++i) {
            LandformCell const& cell = sample.cells[i];
            if (cell.kind == Landform::Vanilla || cell.weight <= 0.0f) {
                continue;
            }
            LandformShape const shape = evaluateLandform(cell, wx, wz, cell.weight, worldSeed, hScale, config.landforms);
            // 丘陵可以延伸到海岸附近；其余大地貌只在 reliefGate 内生效。
            float const gate = cell.kind == Landform::Hills ? 1.0f : reliefGate;
            landformDelta   += gate * shape.offsetDelta;
            featureDelta     = std::max(featureDelta, gate * shape.featureDelta);
            rugged          += gate * shape.rugged;
            flatten         += gate * shape.flatten;
            jagSignal       += gate * shape.jagSignal;
            subCanyon       += gate * shape.canyon;
            if (cell.kind == Landform::Karst) {
                out.sculpt.karstRise = std::max(out.sculpt.karstRise, shape.featureDelta * kBlocksPerOffset);
            } else if (cell.kind == Landform::Plateau || cell.kind == Landform::Cuesta) {
                out.sculpt.strataWall += std::max(shape.rugged, shape.gullyWall);
            } else if (cell.kind == Landform::Rift) {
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
            float const terracedY = terraceJitter(y, step, noise::deriveSeed(worldSeed, 0x1A0D22ull));
            float const terraceDelta = (terracedY - y) / kBlocksPerOffset * plateauWeight * reliefGate;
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
    out.sculpt.surfErosion = noise::clamp01(coast.surfErosion);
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

    // 在海岸和陆地汇总后保护河谷，海崖和台地阶梯也不会重新堵住河口。
    if (riverMix > 0.0f) {
        // 低地河床通到海平面，高地河床最多再切入已塑形地表 32 格。
        float const riverBed = std::max(yToOffset(61.0f), newOffset - 32.0f / kBlocksPerOffset);
        newOffset = noise::lerp(newOffset, riverBed, riverMix);
        newJag *= 1.0f - riverMix;
        newFactor = noise::lerp(newFactor, std::max(newFactor, 640.0f), riverMix);
    }
    float sculptKeep = 1.0f - riverMix;
    if (config.decoration.enabled) {
        LakeColumn const lake = lakeAt(worldBlockX, worldBlockZ, worldSeed, config.decoration.tarnChance, noises);
        if (lake.level) {
            sculptKeep *= 1.0f - lake.bank;
            float const target = lake.interior ? yToOffset(lake.bedY) : std::max(newOffset, yToOffset(lake.level + 3.0f));
            newOffset = noise::lerp(newOffset, target, lake.bank);
            newFactor = noise::lerp(newFactor, std::max(newFactor, 640.0f), lake.bank);
            newJag *= 1.0f - lake.bank;
        }
    }
    out.reshapedOffset = newOffset;
    out.sculpt.karstRise *= sculptKeep;
    out.sculpt.strataWall *= sculptKeep;
    out.sculpt.surfErosion *= sculptKeep;
    out.sculpt.gorgeWall *= sculptKeep;
    out.reshapedFactor = newFactor;
    out.reshapedJag    = newJag;
    return out;
}

DensitySculptProbe probeDensitySculpt(
    std::shared_ptr<Config const> const& config, int quartX, int quartZ, uint64_t seed, OverworldNoises3d const& noises
) noexcept {
    auto& slot = sculptCacheSlot(config, quartX, quartZ, seed, &noises);
    if (!slot.valid || slot.x != quartX || slot.z != quartZ) {
        auto const raw = noises.computeNoiseValues({quartX, quartZ});
        auto const eval = evaluateOverworldMacro(*config, quartX * 4, quartZ * 4, seed, raw.offset, raw.factor, raw.jag, &noises);
        slot = {quartX, quartZ, true, eval.sculpt};
    }
    return slot.probe;
}

LandformSurfaceProbe probeLandformSurface(
    Config const& config, int worldBlockX, int worldBlockZ, uint64_t worldSeed, float vanillaOffset, OverworldNoises3d const* noises
) noexcept {
    LandformSurfaceProbe probe{};
    auto const masks = inlandMasks(vanillaOffset, config.overworld);
    if (!config.enabled || !config.overworld.enabled || !config.landforms.enabled
        || masks.inland <= 1e-4f) {
        probe.weights[static_cast<size_t>(Landform::Vanilla)] = 1.0f;
        return probe;
    }
    float const          hScale = std::max(0.25f, config.overworld.continentScale);
    auto const sample = sampleInlandLandforms(worldBlockX, worldBlockZ, worldSeed, vanillaOffset, config.landforms, hScale, noises);
    probe.dominant              = dominantLandform(sample.weights);
    probe.weights               = sample.weights;
    probe.nonVanilla            = 1.0f - sample.weights[static_cast<size_t>(Landform::Vanilla)];
    auto const [wx, wz] = warpLandformCoords(worldBlockX, worldBlockZ, worldSeed, hScale);
    for (size_t i = 0; i < sample.count; ++i) {
        LandformCell const& cell = sample.cells[i];
        if (cell.kind != Landform::Volcano && cell.kind != Landform::Alpine && cell.kind != Landform::Plateau
            && cell.kind != Landform::Basin && cell.kind != Landform::Folded) {
            continue;
        }
        LandformShape const shape = evaluateLandform(cell, wx, wz, cell.weight, worldSeed, hScale, config.landforms);
        probe.volcanic = std::max(probe.volcanic, shape.volcanic);
        probe.crater   = std::max(probe.crater, shape.crater);
        probe.glacier += shape.glacier;
        probe.badlands += shape.badlands;
        probe.moraine += shape.moraine;
        float const gate = masks.inland * (cell.kind == Landform::Hills ? 1.0f : masks.relief);
        probe.bare += gate * shape.bare;
        probe.scrub += gate * shape.scrub;
        probe.talus += gate * shape.talus;
        if (cell.kind == Landform::Folded) {
            probe.foldRidge += 2.0f * shape.rugged;
            probe.foldDip += cell.weight * static_cast<float>(0.24 * (cell.localX * std::cos(cell.traits.angle)
                                                                     + cell.localZ * std::sin(cell.traits.angle)));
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
        lf.provinceSize       = 2000;
        lf.blendWidth         = 400;
        lf.vanillaWeight      = 5.0f;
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
        lf.provinceSize       = 1400;
        lf.blendWidth         = 360;
        lf.vanillaWeight      = 2.5f;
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
        lf.provinceSize       = 2400;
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

void registerOverworldMacroHooks() {
    core::ResolvedTarget const target{
        ll::memory::toFuncPtr(&OverworldGeneratorMultinoise::_attenuateOffsetAndFactor),
        core::ResolveSource::Direct,
        "OverworldGeneratorMultinoise::_attenuateOffsetAndFactor"
    };
    gAttenuateHook.install(
        target,
        reinterpret_cast<ll::memory::FuncPtr>(&attenuateDetour),
        reinterpret_cast<ll::memory::FuncPtr*>(&gOrigAttenuate),
        ll::memory::HookPriority::Normal
    );
}

void unregisterOverworldMacroHooks() {
    gAttenuateHook.uninstall();
    gOrigAttenuate = nullptr;
}

bool isOverworldMacroHookActive() noexcept { return gAttenuateHook.isInstalled(); }

uint64_t getOverworldMacroSampleCount() noexcept { return gSampleCounter.load(std::memory_order_relaxed); }

MacroTerrainTelemetry getOverworldMacroTelemetry() noexcept {
    return MacroTerrainTelemetry{
        gSampleCounter.load(std::memory_order_relaxed),
        gReshapedCounter.load(std::memory_order_relaxed),
        gLastVanillaOffset.load(std::memory_order_relaxed),
        gLastReshapedOffset.load(std::memory_order_relaxed),
        gMaxAbsDelta.load(std::memory_order_relaxed),
    };
}

} // namespace terra_reshape::worldgen
