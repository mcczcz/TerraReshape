#pragma once

#include <cstdint>

struct OverworldNoises3d;

namespace terra_reshape::worldgen {

struct LakeColumn {
    int   level = 0;
    float bedY = 0.0f;
    float bank = 0.0f;
    bool  interior = false;
};

struct RiverColumn {
    float surfaceY;
    float influence;
};

RiverColumn carveRiverNetwork(OverworldNoises3d const& noises, int x, int z, uint64_t seed,
                              float scale, float surfaceY, float coastGate) noexcept;
float vanillaOffsetAt(OverworldNoises3d const& noises, int x, int z) noexcept;
float riverValleyMask(OverworldNoises3d const& noises, int x, int z, float offset) noexcept;
LakeColumn lakeAt(int x, int z, uint64_t seed, int chance, OverworldNoises3d const* noises) noexcept;

} // namespace terra_reshape::worldgen
