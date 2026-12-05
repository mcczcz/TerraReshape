#include "Core/Noise/Noise.h"

#include <cmath>

namespace terra_reshape::noise {

namespace {

[[nodiscard]] inline uint32_t hash2D(int32_t x, int32_t z, uint64_t seed) noexcept {
    uint64_t h = seed;
    h ^= static_cast<uint64_t>(static_cast<uint32_t>(x)) * 0x9E3779B185EBCA87ull;
    h ^= static_cast<uint64_t>(static_cast<uint32_t>(z)) * 0xC2B2AE3D27D4EB4Full;
    return static_cast<uint32_t>(splitMix64(h));
}

[[nodiscard]] inline uint32_t hash3D(int32_t x, int32_t y, int32_t z, uint64_t seed) noexcept {
    uint64_t h = seed;
    h ^= static_cast<uint64_t>(static_cast<uint32_t>(x)) * 0x9E3779B185EBCA87ull;
    h ^= static_cast<uint64_t>(static_cast<uint32_t>(y)) * 0xC2B2AE3D27D4EB4Full;
    h ^= static_cast<uint64_t>(static_cast<uint32_t>(z)) * 0x165667B19E3779F9ull;
    return static_cast<uint32_t>(splitMix64(h));
}

[[nodiscard]] constexpr float fade(float t) noexcept { return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f); }

[[nodiscard]] constexpr float grad2D(uint32_t hash, float x, float z) noexcept {
    constexpr float diagonal = 0.70710678f;
    switch (hash & 7u) {
    case 0:
        return diagonal * (x + z);
    case 1:
        return diagonal * (-x + z);
    case 2:
        return diagonal * (x - z);
    case 3:
        return diagonal * (-x - z);
    case 4:
        return x;
    case 5:
        return -x;
    case 6:
        return z;
    default:
        return -z;
    }
}

void nextOctave2D(double& x, double& z, float lacunarity) noexcept {
    constexpr double c = 0.7986355100472928, s = 0.6018150231520483; // 37°
    double const nextX = lacunarity * (c * x - s * z);
    z = lacunarity * (s * x + c * z);
    x = nextX;
}

[[nodiscard]] constexpr float grad3D(uint32_t hash, float x, float y, float z) noexcept {
    uint32_t const h = hash & 15u;
    float const    u = h < 8u ? x : y;
    float const    v = h < 4u ? y : ((h == 12u || h == 14u) ? x : z);
    return ((h & 1u) == 0u ? u : -u) + ((h & 2u) == 0u ? v : -v);
}

} // namespace

float perlin2D(double x, double z, uint64_t seed) noexcept {
    double const  fx = std::floor(x);
    double const  fz = std::floor(z);
    int32_t const xi = static_cast<int32_t>(fx);
    int32_t const zi = static_cast<int32_t>(fz);
    float const   dx = static_cast<float>(x - fx);
    float const   dz = static_cast<float>(z - fz);

    float const u = fade(dx);
    float const v = fade(dz);

    float const n00 = grad2D(hash2D(xi, zi, seed), dx, dz);
    float const n10 = grad2D(hash2D(xi + 1, zi, seed), dx - 1.0f, dz);
    float const n01 = grad2D(hash2D(xi, zi + 1, seed), dx, dz - 1.0f);
    float const n11 = grad2D(hash2D(xi + 1, zi + 1, seed), dx - 1.0f, dz - 1.0f);

    float const nx0 = lerp(n00, n10, u);
    float const nx1 = lerp(n01, n11, u);
    return std::clamp(lerp(nx0, nx1, v) * 1.10227f, -1.0f, 1.0f);
}

float perlin3D(double x, double y, double z, uint64_t seed) noexcept {
    double const  fx = std::floor(x);
    double const  fy = std::floor(y);
    double const  fz = std::floor(z);
    int32_t const xi = static_cast<int32_t>(fx);
    int32_t const yi = static_cast<int32_t>(fy);
    int32_t const zi = static_cast<int32_t>(fz);
    float const   dx = static_cast<float>(x - fx);
    float const   dy = static_cast<float>(y - fy);
    float const   dz = static_cast<float>(z - fz);

    float const u = fade(dx);
    float const v = fade(dy);
    float const w = fade(dz);

    float const n000 = grad3D(hash3D(xi, yi, zi, seed), dx, dy, dz);
    float const n100 = grad3D(hash3D(xi + 1, yi, zi, seed), dx - 1.0f, dy, dz);
    float const n010 = grad3D(hash3D(xi, yi + 1, zi, seed), dx, dy - 1.0f, dz);
    float const n110 = grad3D(hash3D(xi + 1, yi + 1, zi, seed), dx - 1.0f, dy - 1.0f, dz);
    float const n001 = grad3D(hash3D(xi, yi, zi + 1, seed), dx, dy, dz - 1.0f);
    float const n101 = grad3D(hash3D(xi + 1, yi, zi + 1, seed), dx - 1.0f, dy, dz - 1.0f);
    float const n011 = grad3D(hash3D(xi, yi + 1, zi + 1, seed), dx, dy - 1.0f, dz - 1.0f);
    float const n111 = grad3D(hash3D(xi + 1, yi + 1, zi + 1, seed), dx - 1.0f, dy - 1.0f, dz - 1.0f);

    float const nx00 = lerp(n000, n100, u);
    float const nx10 = lerp(n010, n110, u);
    float const nx01 = lerp(n001, n101, u);
    float const nx11 = lerp(n011, n111, u);

    float const nxy0 = lerp(nx00, nx10, v);
    float const nxy1 = lerp(nx01, nx11, v);
    return std::clamp(lerp(nxy0, nxy1, w), -1.0f, 1.0f);
}

float fbm2D(double x, double z, uint64_t seed, int octaves, float lacunarity, float gain) noexcept {
    if (octaves <= 0) {
        return 0.0f;
    }
    float  sum       = 0.0f;
    float  amp       = 1.0f;
    float  norm      = 0.0f;
    for (int i = 0; i < octaves; ++i) {
        sum  += perlin2D(x, z, deriveSeed(seed, static_cast<uint64_t>(i) + 0x101u)) * amp;
        norm += amp;
        nextOctave2D(x, z, lacunarity);
        amp  *= gain;
    }
    return norm > 0.0f ? (sum / norm) : 0.0f;
}

float fbm3D(double x, double y, double z, uint64_t seed, int octaves, float lacunarity, float gain) noexcept {
    if (octaves <= 0) {
        return 0.0f;
    }
    float  sum  = 0.0f;
    float  amp  = 1.0f;
    float  norm = 0.0f;
    double freq = 1.0;
    for (int i = 0; i < octaves; ++i) {
        sum  += perlin3D(x * freq, y * freq, z * freq, deriveSeed(seed, static_cast<uint64_t>(i) + 0x203u)) * amp;
        norm += amp;
        freq *= static_cast<double>(lacunarity);
        amp  *= gain;
    }
    return norm > 0.0f ? (sum / norm) : 0.0f;
}

float ridged2D(double x, double z, uint64_t seed, int octaves, float lacunarity, float gain) noexcept {
    if (octaves <= 0) {
        return 0.0f;
    }
    float  sum  = 0.0f;
    float  amp  = 1.0f;
    float  norm = 0.0f;
    for (int i = 0; i < octaves; ++i) {
        float const n = perlin2D(x, z, deriveSeed(seed, static_cast<uint64_t>(i) + 0x307u));
        float       r = 1.0f - std::abs(n);
        r             = r * r;
        sum          += r * amp;
        norm         += amp;
        nextOctave2D(x, z, lacunarity);
        amp          *= gain;
    }
    return norm > 0.0f ? clamp01(sum / norm) : 0.0f;
}

float ridged3D(double x, double y, double z, uint64_t seed, int octaves, float lacunarity, float gain) noexcept {
    if (octaves <= 0) {
        return 0.0f;
    }
    float  sum  = 0.0f;
    float  amp  = 1.0f;
    float  norm = 0.0f;
    double freq = 1.0;
    for (int i = 0; i < octaves; ++i) {
        float const n = perlin3D(x * freq, y * freq, z * freq, deriveSeed(seed, static_cast<uint64_t>(i) + 0x409u));
        float       r = 1.0f - std::abs(n);
        r             = r * r;
        sum          += r * amp;
        norm         += amp;
        freq         *= static_cast<double>(lacunarity);
        amp          *= gain;
    }
    return norm > 0.0f ? clamp01(sum / norm) : 0.0f;
}

std::pair<double, double> domainWarp2D(double x, double z, uint64_t seed, double frequency, double amplitude) noexcept {
    float const wx = perlin2D(x * frequency, z * frequency, deriveSeed(seed, 0x511u));
    float const wz = perlin2D((x + 37.3) * frequency, (z - 19.7) * frequency, deriveSeed(seed, 0x523u));
    return {x + static_cast<double>(wx) * amplitude, z + static_cast<double>(wz) * amplitude};
}

uint32_t cellHash2D(int32_t x, int32_t z, uint64_t seed) noexcept { return hash2D(x, z, seed); }

} // namespace terra_reshape::noise
