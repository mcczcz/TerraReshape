#pragma once

#include "WorldGen/Overworld/MacroTerrain.h"

namespace terra_reshape::worldgen::macro {

inline constexpr float kBlocksPerOffset = 128.0f;

// 原版参考高度换算：surfaceY ~= 128 * (1 + offset)。
[[nodiscard]] constexpr float offsetToY(float offset) noexcept { return (offset + 1.0f) * kBlocksPerOffset; }
[[nodiscard]] constexpr float yToOffset(float y) noexcept { return y / kBlocksPerOffset - 1.0f; }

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
) noexcept;

} // namespace terra_reshape::worldgen::macro
