#include "Core/Noise/Noise.h"

#include <cmath>

namespace terra_reshape::noise {

namespace {

[[nodiscard]] inline uint32_t hash2D(int64_t x, int64_t z, uint64_t seed) noexcept {
    uint64_t h = seed;
    h ^= static_cast<uint64_t>(static_cast<uint32_t>(x)) * 0x9E3779B185EBCA87ull;
    h ^= static_cast<uint64_t>(static_cast<uint32_t>(z)) * 0xC2B2AE3D27D4EB4Full;
    return static_cast<uint32_t>(splitMix64(h));
}

[[nodiscard]] inline uint32_t hash3D(int64_t x, int64_t y, int64_t z, uint64_t seed) noexcept {
    uint64_t h = seed;
    h ^= static_cast<uint64_t>(static_cast<uint32_t>(x)) * 0x9E3779B185EBCA87ull;
    h ^= static_cast<uint64_t>(static_cast<uint32_t>(y)) * 0xC2B2AE3D27D4EB4Full;
    h ^= static_cast<uint64_t>(static_cast<uint32_t>(z)) * 0x165667B19E3779F9ull;
    return static_cast<uint32_t>(splitMix64(h));
}

[[nodiscard]] constexpr float fade(float t) noexcept { return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f); }

struct Gradient { float x, z; };
constexpr float diagonal = 0.70710678f;
constexpr Gradient gradients[] = {{diagonal, diagonal}, {-diagonal, diagonal}, {diagonal, -diagonal},
                                  {-diagonal, -diagonal}, {1, 0}, {-1, 0}, {0, 1}, {0, -1}};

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

template <bool WithGradient>
NoiseGradient2D samplePerlin2D(double x, double z, uint64_t seed) noexcept {
    double const  fx = std::floor(x);
    double const  fz = std::floor(z);
    int64_t const xi = static_cast<int64_t>(fx);
    int64_t const zi = static_cast<int64_t>(fz);
    float const   dx = static_cast<float>(x - fx);
    float const   dz = static_cast<float>(z - fz);

    float const u = fade(dx);
    float const v = fade(dz);

    auto const a = gradients[hash2D(xi, zi, seed) & 7u];
    auto const b = gradients[hash2D(xi + 1, zi, seed) & 7u];
    auto const c = gradients[hash2D(xi, zi + 1, seed) & 7u];
    auto const d = gradients[hash2D(xi + 1, zi + 1, seed) & 7u];
    float const n00 = a.x * dx + a.z * dz;
    float const n10 = b.x * (dx - 1) + b.z * dz;
    float const n01 = c.x * dx + c.z * (dz - 1);
    float const n11 = d.x * (dx - 1) + d.z * (dz - 1);

    float const nx0 = lerp(n00, n10, u);
    float const nx1 = lerp(n01, n11, u);
    float const value = lerp(nx0, nx1, v) * 1.10227f;
    NoiseGradient2D result{std::clamp(value, -1.0f, 1.0f), 0, 0};
    if constexpr (WithGradient) {
        auto const fadeSlope = [](float t) { return 30.0f * t * t * (t - 1) * (t - 1); };
        if (value > -1 && value < 1) {
            result.dx = 1.10227f * (lerp(lerp(a.x, b.x, u), lerp(c.x, d.x, u), v)
                                    + fadeSlope(dx) * lerp(n10 - n00, n11 - n01, v));
            result.dz = 1.10227f * (lerp(lerp(a.z, b.z, u), lerp(c.z, d.z, u), v) + fadeSlope(dz) * (nx1 - nx0));
        }
    }
    return result;
}

} // namespace

float perlin2D(double x, double z, uint64_t seed) noexcept { return samplePerlin2D<false>(x, z, seed).value; }
NoiseGradient2D perlin2DGrad(double x, double z, uint64_t seed) noexcept { return samplePerlin2D<true>(x, z, seed); }

NoiseGradient2D gullies2D(double x, double z, float slopeX, float slopeZ, uint64_t seed) noexcept {
    float const length = std::hypot(slopeX, slopeZ);
    if (length < 1e-6f) return {};
    constexpr float tau = 6.2831853f;
    float const kx = -tau * slopeZ / length, kz = tau * slopeX / length;
    auto const x0 = static_cast<int64_t>(std::floor(x - 1.5));
    auto const z0 = static_cast<int64_t>(std::floor(z - 1.5));
    NoiseGradient2D sum{}, weights{};
    for (int64_t iz = z0; iz <= z0 + 3; ++iz) {
        for (int64_t ix = x0; ix <= x0 + 3; ++ix) {
            uint32_t const h = hash2D(ix, iz, seed);
            float const dx = static_cast<float>(ix - x) + hashToUnit(h);
            float const dz = static_cast<float>(iz - z) + hashToUnit(rehash(h, 1));
            float const r2 = dx * dx + dz * dz;
            // 边缘处权重和导数同时归零，跨过格界时条纹连续。
            float const edge = 1.0f - r2 / 2.25f;
            if (edge <= 0.0f) continue;
            float const gaussian = std::exp(-2.0f * r2);
            float const w = gaussian * edge * edge;
            float const dw = 4.0f * (w + gaussian * edge / 2.25f);
            float const phase = kx * dx + kz * dz;
            float const c = std::cos(phase), s = std::sin(phase);
            weights.value += w;
            weights.dx += dw * dx;
            weights.dz += dw * dz;
            sum.value += w * c;
            sum.dx += dw * dx * c + w * s * kx;
            sum.dz += dw * dz * c + w * s * kz;
        }
    }
    if (weights.value == 0.0f) return {};
    float const value = sum.value / weights.value;
    return {value, (sum.dx - value * weights.dx) / weights.value, (sum.dz - value * weights.dz) / weights.value};
}

float erosionRidges2D(double x, double z, uint64_t seed, int octaves) noexcept {
    double axisX = 1, axisZ = 0; // 旋转和频率组成的变换矩阵的第一列
    double gx = 0, gz = 0;
    float sum = 0, norm = 0, amplitude = 1;
    for (int i = 0; i < octaves; ++i) {
        float const weight = amplitude / static_cast<float>(1.0 + 0.65 * (gx * gx + gz * gz));
        double const u = x + 0.18 * gx, v = z + 0.18 * gz;
        auto const n = perlin2DGrad(axisX * u - axisZ * v, axisZ * u + axisX * v, deriveSeed(seed, i));
        float const radius = std::sqrt(n.value * n.value + 0.0004f);
        float const ridge = std::max(0.0f, 1.0f - 1.6f * (radius - 0.02f));
        sum += weight * ridge * ridge;
        norm += amplitude;
        // 将当前脊形的坡度投回基频空间，再用于下一层的扭曲和衰减。
        float const slope = -3.2f * weight * ridge * n.value / radius;
        gx += slope * (axisX * n.dx + axisZ * n.dz);
        gz += slope * (axisX * n.dz - axisZ * n.dx);
        nextOctave2D(axisX, axisZ, 2.0f);
        amplitude *= 0.47f;
    }
    return norm > 0 ? sum / norm : 0;
}

CellularDistances worley2D(double x, double z, uint64_t seed) noexcept {
    auto const cx = static_cast<int64_t>(std::floor(x)), cz = static_cast<int64_t>(std::floor(z));
    float const fx = static_cast<float>(x - cx), fz = static_cast<float>(z - cz);
    float first = 9, second = 9;
    for (int dz = -2; dz <= 2; ++dz) {
        for (int dx = -2; dx <= 2; ++dx) {
            // 跳过与采样点的最小可能距离已经超过 F2 的格子。
            float const bx = std::max({0.0f, dx + 0.1f - fx, fx - dx - 0.9f});
            float const bz = std::max({0.0f, dz + 0.1f - fz, fz - dz - 0.9f});
            if (bx * bx + bz * bz >= second) continue;
            uint32_t const h = hash2D(cx + dx, cz + dz, seed);
            float const px = dx + 0.1f + 0.8f * hashToUnit(h) - fx;
            float const pz = dz + 0.1f + 0.8f * hashToUnit(rehash(h, 1)) - fz;
            float const distance = px * px + pz * pz;
            second = std::min(second, std::max(first, distance));
            first = std::min(first, distance);
        }
    }
    return {std::sqrt(first), std::sqrt(second)};
}

float perlin3D(double x, double y, double z, uint64_t seed) noexcept {
    double const  fx = std::floor(x);
    double const  fy = std::floor(y);
    double const  fz = std::floor(z);
    int64_t const xi = static_cast<int64_t>(fx);
    int64_t const yi = static_cast<int64_t>(fy);
    int64_t const zi = static_cast<int64_t>(fz);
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
