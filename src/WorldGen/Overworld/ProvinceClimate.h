#pragma once

#include <cstdint>

struct OverworldNoises3d;

namespace terra_reshape::worldgen {

enum class PlainBiome : uint8_t { None, Grass, Sunflower, Snow };
inline constexpr int kPlainAnchorSpacing = 320;

[[nodiscard]] PlainBiome nativePlainAt(OverworldNoises3d const& noises, int x, int z, uint64_t seed) noexcept;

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
