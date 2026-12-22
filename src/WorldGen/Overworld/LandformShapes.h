#pragma once

#include "WorldGen/Overworld/Landforms.h"
#include "Core/Noise/Noise.h"
#include <cmath>

namespace terra_reshape::worldgen::landform {

inline constexpr double kTwoPi = 6.283185307179586;

[[nodiscard]] inline uint64_t salt(uint64_t seed, uint64_t value) noexcept { return noise::deriveSeed(seed, value); }

[[nodiscard]] inline float unit(uint32_t h, uint32_t s) noexcept { return noise::hashToUnit(noise::rehash(h, s)); }

[[nodiscard]] inline float aridityAt(double x, double z, uint64_t seed) noexcept {
    return noise::smootherstep(-0.2f, 0.4f, noise::fbm2D(x / 12000.0, z / 12000.0, salt(seed, 0x6E02), 2));
}

struct Uv {
    double u;
    double v;
};

// 旋转到地貌主走向坐标系：u 垂直于走向，v 沿走向。
[[nodiscard]] inline Uv rotate(double x, double z, float angle) noexcept {
    double const c = std::cos(static_cast<double>(angle));
    double const s = std::sin(static_cast<double>(angle));
    return {x * c + z * s, -x * s + z * c};
}

[[nodiscard]] LandformShape
shapePlateau(LandformTraits const& t, double wx, double wz, LandformConfig const& cfg) noexcept;

[[nodiscard]] LandformShape shapeBasin(LandformTraits const& t, double wx, double wz, LandformConfig const& cfg) noexcept;

[[nodiscard]] LandformShape evaluateVariant(
    Landform kind,
    LandformTraits const& t,
    double wx,
    double wz,
    float presence,
    float horizontalScale,
    LandformConfig const& cfg
) noexcept;

} // namespace terra_reshape::worldgen::landform
