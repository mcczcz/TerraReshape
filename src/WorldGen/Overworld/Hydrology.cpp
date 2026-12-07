#include "WorldGen/Overworld/Hydrology.h"

#include "Core/Noise/Noise.h"
#include "WorldGen/Overworld/FeatureOutline.h"
#include <array>

namespace terra_reshape::worldgen {

float riverValleyMask(OverworldNoises3d const& noises, int x, int z, float offset, uint64_t seed) noexcept {
    float const band = noise::smootherstep(-0.65f, -0.58f, offset) * (1.0f - noise::smootherstep(-0.27f, -0.20f, offset));
    if (band == 0.0f) return 0.0f;
    // 沿任一横截面两岸均高于中心即可，纵向缓降的河床也能通过。
    // 相邻地形列经常复用同一侧岸高；格点之外的河网探针仍按实际坐标取样。
    struct BankSample {
        OverworldNoises3d const* noises{};
        uint64_t seed{};
        int x{}, z{};
        float offset{};
    };
    thread_local std::array<BankSample, 64 * 64> cache{};
    auto const bankHeight = [&](int bx, int bz) {
        auto& slot = cache[((static_cast<unsigned>(bz) >> 2) & 63u) * 64 + ((static_cast<unsigned>(bx) >> 2) & 63u)];
        if (slot.noises != &noises || slot.seed != seed || slot.x != bx || slot.z != bz) {
            slot = {&noises, seed, bx, bz, vanillaOffsetAt(noises, bx, bz)};
        }
        return slot.offset;
    };
    auto const banks = [&](int dx, int dz) {
        return std::min(bankHeight(x - dx, z - dz), bankHeight(x + dx, z + dz)) - offset;
    };
    float relief = std::max(banks(32, 0), banks(0, 32));
    if (relief < 0.035f) relief = std::max({relief, banks(24, 24), banks(24, -24)});
    if (relief < 0.035f) {
        // 宽谷中心在近处仍是平地，远岸较低的权重可限制对缓丘的干扰。
        float const wide = std::max({banks(72, 0), banks(0, 72), banks(52, 52), banks(52, -52)});
        relief = std::max(relief, 0.60f * wide);
    }
    return band * noise::smootherstep(0.003f, 0.035f, relief);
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
    constexpr float shoreRoughness = 0.42f;
    constexpr float outerBank = 1.40f;
    int const localX = cx - gx * spacing, localZ = cz - gz * spacing;
    int const margin = std::min({localX, spacing - localX, localZ, spacing - localZ});
    float const fit = std::min(1.0f, margin / (outerBank * (1.0f + shoreRoughness) * std::max(rx, rz)));
    float const d = outlineDistance(x - cx, z - cz, rx * fit, rz * fit, h, shoreRoughness, outerBank);
    if (d >= outerBank) return {};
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
    return {level, bed, 1.0f - noise::smootherstep(1.12f, outerBank, d), d < 1.0f,
            d <= 1.0f || std::hypot(float(x - cx), float(z - cz)) * (1.0f - 1.0f / d) <= 12.0f};
}

} // namespace terra_reshape::worldgen
