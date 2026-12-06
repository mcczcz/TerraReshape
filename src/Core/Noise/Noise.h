#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <utility>

namespace terra_reshape::noise {

// Pure, stateless, thread-safe deterministic math & noise primitives keyed by world seed.

[[nodiscard]] constexpr uint64_t splitMix64(uint64_t x) noexcept {
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}

[[nodiscard]] constexpr uint64_t deriveSeed(uint64_t worldSeed, uint64_t salt) noexcept {
    return splitMix64(worldSeed ^ splitMix64(salt));
}

[[nodiscard]] constexpr float clamp01(float v) noexcept { return std::clamp(v, 0.0f, 1.0f); }

[[nodiscard]] constexpr float smoothstep(float edge0, float edge1, float x) noexcept {
    if (edge0 == edge1) {
        return x < edge0 ? 0.0f : 1.0f;
    }
    float const t = clamp01((x - edge0) / (edge1 - edge0));
    return t * t * (3.0f - 2.0f * t);
}

[[nodiscard]] constexpr float smootherstep(float edge0, float edge1, float x) noexcept {
    if (edge0 == edge1) {
        return x < edge0 ? 0.0f : 1.0f;
    }
    float const t = clamp01((x - edge0) / (edge1 - edge0));
    return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f);
}

[[nodiscard]] constexpr float lerp(float a, float b, float t) noexcept { return a + (b - a) * t; }

// Deterministic 2D & 3D gradient Perlin noise in roughly [-1, 1].
[[nodiscard]] float perlin2D(double x, double z, uint64_t seed) noexcept;
struct NoiseGradient2D {
    float value, dx, dz;
};
[[nodiscard]] NoiseGradient2D perlin2DGrad(double x, double z, uint64_t seed) noexcept;
[[nodiscard]] NoiseGradient2D gullies2D(double x, double z, float slopeX, float slopeZ, uint64_t seed) noexcept;
[[nodiscard]] float erosionRidges2D(double x, double z, uint64_t seed, int octaves) noexcept;

struct CellularDistances {
    float f1, f2;
    [[nodiscard]] float edge() const noexcept { return f2 - f1; }
};
[[nodiscard]] CellularDistances worley2D(double x, double z, uint64_t seed) noexcept;
[[nodiscard]] float perlin3D(double x, double y, double z, uint64_t seed) noexcept;

// Fractal Brownian Motion in [-1, 1].
[[nodiscard]] float
fbm2D(double x, double z, uint64_t seed, int octaves, float lacunarity = 2.0f, float gain = 0.5f) noexcept;

[[nodiscard]] float
fbm3D(double x, double y, double z, uint64_t seed, int octaves, float lacunarity = 2.0f, float gain = 0.5f) noexcept;

// Ridged multifractal noise in [0, 1] (sharp mountain spines / fissures).
[[nodiscard]] float
ridged2D(double x, double z, uint64_t seed, int octaves, float lacunarity = 2.0f, float gain = 0.5f) noexcept;

[[nodiscard]] float
ridged3D(double x, double y, double z, uint64_t seed, int octaves, float lacunarity = 2.0f, float gain = 0.5f) noexcept;

// 2D domain warp returning displaced (wx, wz).
[[nodiscard]] std::pair<double, double>
domainWarp2D(double x, double z, uint64_t seed, double frequency, double amplitude) noexcept;

// Deterministic 32-bit hash of an integer lattice cell.
[[nodiscard]] uint32_t cellHash2D(int32_t x, int32_t z, uint64_t seed) noexcept;

// Map a 32-bit hash to [0, 1).
[[nodiscard]] constexpr float hashToUnit(uint32_t h) noexcept {
    return static_cast<float>(h >> 8) * (1.0f / 16777216.0f);
}

// Re-mix a hash so several independent values can be drawn from one cell.
[[nodiscard]] constexpr uint32_t rehash(uint32_t h, uint32_t salt) noexcept {
    return static_cast<uint32_t>(splitMix64((static_cast<uint64_t>(h) << 32) | salt));
}

} // namespace terra_reshape::noise
