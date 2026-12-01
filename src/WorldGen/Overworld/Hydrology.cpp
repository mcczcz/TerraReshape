#include "WorldGen/Overworld/Hydrology.h"

#include "Core/Noise/Noise.h"
#include "mc/world/level/BlockPos.h"
#include "mc/world/level/biome/TargetPoint.h"
#include "mc/world/level/levelgen/synth/OverworldNoises3d.h"

namespace terra_reshape::worldgen {

float vanillaOffsetAt(OverworldNoises3d const& noises, int x, int z) noexcept {
    // depth = 1 - Y/128 + offset；气候坐标以万分之一定点数返回。
    return static_cast<float>(noises.sample({x, 128, z}).mDepth) * 0.0001f;
}

float riverValleyMask(OverworldNoises3d const& noises, int x, int z, float offset) noexcept {
    float const band = noise::smootherstep(-0.65f, -0.58f, offset) * (1.0f - noise::smootherstep(-0.27f, -0.20f, offset));
    if (band == 0.0f) return 0.0f;
    // 沿任一横截面两岸均高于中心即可，纵向缓降的河床也能通过。
    float const acrossX = std::min(vanillaOffsetAt(noises, x - 32, z), vanillaOffsetAt(noises, x + 32, z));
    float const acrossZ = std::min(vanillaOffsetAt(noises, x, z - 32), vanillaOffsetAt(noises, x, z + 32));
    return band * noise::smootherstep(0.003f, 0.035f, std::max(acrossX, acrossZ) - offset);
}

LakeColumn lakeAt(int x, int z, uint64_t seed, int chance, OverworldNoises3d const* noises) noexcept {
    if (!noises || chance <= 0) return {};
    constexpr int spacing = 384;
    int const gx = static_cast<int>(std::floor(static_cast<double>(x) / spacing));
    int const gz = static_cast<int>(std::floor(static_cast<double>(z) / spacing));
    uint32_t const h = noise::cellHash2D(gx, gz, noise::deriveSeed(seed, 0x1A4E01u));
    if (static_cast<int>(h % 100) >= chance) return {};
    // 外堤也位于所属网格内，相邻湖泊的水位互不影响。
    auto const draw = [h](uint32_t s) { return noise::hashToUnit(noise::rehash(h, s)); };
    int const cx = gx * spacing + 128 + static_cast<int>(128 * draw(1));
    int const cz = gz * spacing + 128 + static_cast<int>(128 * draw(2));
    float const rx = 48.0f + 40.0f * draw(3), rz = 35.0f + 36.0f * draw(4);
    float const d = std::hypot((x - cx) / rx, (z - cz) / rz);
    if (d >= 1.40f) return {};
    // 选址和水位都取湖心原版高度，不会在跨区块时随查询列变化。
    // 同一生成线程通常连续采样同一湖泊，湖心只需查询一次原版气候噪声。
    struct CachedLevel {
        OverworldNoises3d const* noises = nullptr;
        uint64_t seed = 0;
        int x = 0, z = 0, level = 0;
    };
    thread_local CachedLevel cached;
    if (cached.noises != noises || cached.seed != seed || cached.x != cx || cached.z != cz) {
        int const height = static_cast<int>(std::floor(128.0f * (1.0f + vanillaOffsetAt(*noises, cx, cz))));
        cached = {noises, seed, cx, cz, height - 2};
    }
    int const level = cached.level;
    if (level < 71 || level > 220) return {};
    float const depth = 8.0f + 12.0f * draw(5);
    float const bed = level - depth + (depth + 3.0f) * noise::smootherstep(0.45f, 1.0f, d);
    return {level, bed, 1.0f - noise::smootherstep(1.12f, 1.40f, d), d < 1.0f};
}

} // namespace terra_reshape::worldgen
