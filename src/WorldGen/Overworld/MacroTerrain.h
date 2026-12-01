#pragma once

#include "WorldGen/Overworld/Coastline.h"
#include "WorldGen/Overworld/Landforms.h"
#include <cstdint>
#include <string_view>

struct OverworldNoises3d;

namespace terra_reshape::worldgen {

struct MacroTerrainEval {
    float           vanillaOffset  = 0.0f;
    float           vanillaFactor  = 0.0f;
    float           vanillaJag     = 0.0f;
    float           reshapedOffset = 0.0f;
    float           reshapedFactor = 0.0f;
    float           reshapedJag    = 0.0f;
    float           inlandMask     = 0.0f;
    float           reliefGate     = 0.0f;
    float           macroElevation = 0.0f;
    float           landformDelta  = 0.0f;
    float           canyonCut      = 0.0f;
    float           coastDelta     = 0.0f;
    float           fjordCut       = 0.0f;
    LandformWeights landforms{}; // 已计入原版亲和度
    LandformSample  cells{};
    CoastWeights    coast{};
};

// 地表装饰用的地貌探针：不依赖原版 offset（亲和度不计入），只给出几何意义上的分区与火山信息。
struct LandformSurfaceProbe {
    Landform dominant   = Landform::Vanilla;
    float    nonVanilla = 0.0f;
    float    volcanic   = 0.0f;
    float    crater     = 0.0f;
    float    glacier    = 0.0f;
    float    badlands   = 0.0f;
    float    moraine    = 0.0f;
    float    foldRidge  = 0.0f;
    float    foldDip    = 0.0f;
    LandformWeights weights{};
};

[[nodiscard]] LandformSurfaceProbe probeLandformSurface(int worldBlockX, int worldBlockZ, uint64_t worldSeed) noexcept;

struct MacroTerrainTelemetry {
    uint64_t sampleCount       = 0;
    uint64_t reshapedCount     = 0;
    float    lastVanillaOffset = 0.0f;
    float    lastReshapedOffset = 0.0f;
    float    maxOffsetDelta    = 0.0f;
};

// Pure deterministic macro-terrain shaping transform for a 2D quart coordinate (block = quart * 4).
[[nodiscard]] MacroTerrainEval evaluateOverworldMacro(
    int      worldBlockX,
    int      worldBlockZ,
    uint64_t worldSeed,
    float    vanillaOffset,
    float    vanillaFactor,
    float    vanillaJag,
    OverworldNoises3d const* noises = nullptr
) noexcept;

// Estimate preliminary surface Y from (offset, factor) using the vanilla BDS formula.
[[nodiscard]] int estimatePreliminarySurfaceY(float offset, float factor, int minY = -64, int maxY = 320) noexcept;

// Apply named preset ("vanilla_plus", "grand", "extreme") to the live config. Returns false if unknown.
bool applyTerrainPreset(std::string_view presetName) noexcept;

void registerOverworldMacroHooks();
void unregisterOverworldMacroHooks();

[[nodiscard]] bool                  isOverworldMacroHookActive() noexcept;
[[nodiscard]] uint64_t              getOverworldMacroSampleCount() noexcept;
[[nodiscard]] MacroTerrainTelemetry getOverworldMacroTelemetry() noexcept;

} // namespace terra_reshape::worldgen
