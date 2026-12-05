#pragma once

#include "Core/Noise/Noise.h"

namespace terra_reshape::worldgen {

// 以地貌自身的长短轴为单位采样，主轮廓和细部随地貌一起缩放。
// limit 是调用方最外层的影响范围，包含缓坡、堤岸或落石带。
[[nodiscard]] inline float outlineDistance(
    double dx, double dz, double axisX, double axisZ, uint32_t hash, float roughness, float limit = 1.0f
) noexcept {
    double const reach = std::max(axisX, axisZ) * (1.0 + roughness) * limit;
    if (std::abs(dx) >= reach || std::abs(dz) >= reach) return limit;

    double const angle = 6.283185307179586 * noise::hashToUnit(noise::rehash(hash, 0xC01u));
    double const c = std::cos(angle), s = std::sin(angle);
    double const u = (dx * c + dz * s) / axisX;
    double const v = (dz * c - dx * s) / axisZ;
    double const r = std::sqrt(u * u + v * v);
    if (r >= (1.0 + roughness) * limit) return limit;

    float const edge = noise::fbm2D(u * 1.35, v * 1.35, hash, 2, 2.0f, 0.4f);
    return std::min(limit, static_cast<float>(r) / (1.0f + roughness * edge));
}

} // namespace terra_reshape::worldgen
