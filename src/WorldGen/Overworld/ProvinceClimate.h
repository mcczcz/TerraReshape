#pragma once

#include <algorithm>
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
    float warm{}; // 海水温度分带不受陆地湿度、雨影影响
};

// 不修改原始气候缓存：地质选区使用原值，湖型与植被各在消费时应用一次地形降水。
[[nodiscard]] inline ProvinceClimate withMountainRain(ProvinceClimate climate, float rain) noexcept {
    climate.wet = std::clamp(climate.wet + 0.58f * rain, 0.0f, 1.0f);
    climate.hotDry = std::clamp(climate.hotDry - 0.52f * rain * (1 - climate.cold), 0.0f, 1.0f);
    return climate;
}

[[nodiscard]] constexpr float mountainSnowShift(float rain) noexcept { return -14 * rain; }

[[nodiscard]] ProvinceClimate sampleProvinceClimate(
    OverworldNoises3d const& noises, uint64_t worldSeed, double centerX, double centerZ
) noexcept;

} // namespace terra_reshape::worldgen
