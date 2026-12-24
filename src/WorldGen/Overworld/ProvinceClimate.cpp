#include "WorldGen/Overworld/ProvinceClimate.h"

#include "WorldGen/Overworld/Hydrology.h"
#include "Core/Noise/Noise.h"
#include "mc/world/level/BlockPos.h"
#include "mc/world/level/biome/TargetPoint.h"
#include "mc/world/level/levelgen/synth/OverworldNoises3d.h"
#include <array>
#include <cmath>

namespace terra_reshape::worldgen {

float vanillaOffsetAt(OverworldNoises3d const& noises, int x, int z) noexcept {
    // depth = 1 - Y/128 + offset；气候坐标以万分之一定点数返回。
    return static_cast<float>(noises.sample({x, 128, z}).mDepth) * 0.0001f;
}

ProvinceClimate sampleProvinceClimate(
    OverworldNoises3d const& noises, uint64_t worldSeed, double centerX, double centerZ
) noexcept {
    int const x = static_cast<int>(std::floor(centerX));
    int const z = static_cast<int>(std::floor(centerZ));
    // 相邻采样列通常共享几个陆地和海岸分区，按线程复用这些中心的气候。
    struct Entry {
        OverworldNoises3d const* noises;
        uint64_t seed;
        int x, z;
        ProvinceClimate climate;
    };
    thread_local std::array<Entry, 16> cache{};
    thread_local size_t next = 0;
    for (auto const& entry : cache) {
        if (entry.noises == &noises && entry.seed == worldSeed && entry.x == x && entry.z == z) return entry.climate;
    }

    auto const point = noises.sample({x, 128, z});
    constexpr float unit = 0.0001f;
    float const temperature = static_cast<float>(point.mTemperature) * unit;
    float const humidity = static_cast<float>(point.mHumidity) * unit;
    float const continentalness = static_cast<float>(point.mContinentalness) * unit;
    float const erosion = static_cast<float>(point.mErosion) * unit;
    ProvinceClimate const climate{
        noise::smoothstep(0.05f, 0.55f, temperature) * (1.0f - noise::smoothstep(-0.45f, 0.05f, humidity)),
        1.0f - noise::smoothstep(-0.55f, 0.05f, temperature),
        noise::smoothstep(0.0f, 0.45f, humidity),
        noise::smoothstep(-0.11f, 0.30f, continentalness) * (1.0f - noise::smoothstep(-0.5f, 0.2f, erosion)),
        1.0f - noise::smoothstep(-0.20f, -0.08f, continentalness),
        noise::smoothstep(0.08f, 0.42f, temperature),
    };
    cache[next] = {&noises, worldSeed, x, z, climate};
    next = (next + 1) % cache.size();
    return climate;
}

} // namespace terra_reshape::worldgen
