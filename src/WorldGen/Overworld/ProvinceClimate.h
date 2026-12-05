#pragma once

#include <cstdint>

struct OverworldNoises3d;

namespace terra_reshape::worldgen {

struct ProvinceClimate {
    float hotDry;
    float cold;
    float wet;
    float inlandRelief;
    float maritime;
};

[[nodiscard]] ProvinceClimate sampleProvinceClimate(
    OverworldNoises3d const& noises, uint64_t worldSeed, double centerX, double centerZ
) noexcept;

} // namespace terra_reshape::worldgen
