#pragma once

#include "Core/Noise/Noise.h"
#include "WorldGen/Overworld/MacroTerrain.h"
#include <algorithm>
#include <cmath>

namespace terra_reshape::worldgen::regional {

struct Landmark {
    NaturalWonder kind{};
    float weight{}, targetY{};
    float floor{}, roof{};
    float ice{}, moraine{};
};

// 仅用固定的格心气候选型，不能用当前列的群系或最终高度，否则同一奇观会在分区边界换形。
inline NaturalWonder choose(uint32_t key, ProvinceClimate climate, Config const& config) noexcept {
    using W = NaturalWonder;
    auto const& land = config.landforms;
    bool const volume = config.overworld.volumetricTerrain;
    float const draw = noise::hashToUnit(noise::rehash(key, 3));
    if (draw < 0.15f && land.karstWeight > 0) return W::Sinkholes;
    if (draw < 0.30f && land.basinWeight > 0) return W::RingBasin;
    if (draw < 0.45f && (land.butteWeight > 0 || land.plateauWeight > 0)) return W::Mesa;
    if (draw < 0.57f && volume) return W::StoneBridge;
    if (draw < 0.73f && climate.cold > 0.32f && land.alpineWeight > 0) return W::GlacierValley;
    if (draw < 0.73f && climate.wet > 0.2f && land.basinWeight > 0) return W::DrownedForest;
    if (draw < 0.87f && land.riftWeight > 0) return W::Fissure;
    if (volume && config.caves.enabled) return W::Collapse;
    return W::None;
}

inline Landmark sample(int x, int z, uint64_t seed, Config const& config, OverworldNoises3d const* noises,
                       float land, float pass) noexcept {
    using W = NaturalWonder;
    if (land <= 0 || pass >= 1) return {};
    // 每 2048 格最多一个候选，最外一圈在格界前淡出。负坐标也按向下取整划格。
    constexpr int size = 2048;
    int const gx = static_cast<int>(std::floor(double(x) / size));
    int const gz = static_cast<int>(std::floor(double(z) / size));
    auto const key = noise::cellHash2D(gx, gz, noise::deriveSeed(seed, 0xB31101u));
    if (noise::hashToUnit(key) >= 0.46f) return {};
    auto draw = [key](uint32_t n) { return noise::hashToUnit(noise::rehash(key, n)); };
    int const cx = gx * size + 656 + 4 * static_cast<int>(184 * draw(1));
    int const cz = gz * size + 656 + 4 * static_cast<int>(184 * draw(2));
    float const dx = static_cast<float>(x - cx), dz = static_cast<float>(z - cz);
    float const distance = std::hypot(dx, dz);
    if (distance >= 640) return {};
    auto const climate = noises ? sampleProvinceClimate(*noises, seed, cx, cz) : ProvinceClimate{};
    auto const kind = choose(key, climate, config);
    if (kind == W::None) return {};
    float const length = kind == W::GlacierValley || kind == W::Fissure || kind == W::RingBasin ? 640 : 320;
    if (distance >= length) return {};
    float const angle = 6.2831853f * draw(4);
    float const c = std::cos(angle), s = std::sin(angle);
    float const u = dx * c + dz * s, v = dz * c - dx * s;
    float const rough = noise::fbm2D(u / 114.0, v / 126.0, key, 2);
    float const radius = std::hypot(u, v * 1.15f) * (1 + 0.15f * rough);
    auto fade = [](float start, float end, float d) { return 1 - noise::smootherstep(start, end, d); };
    Landmark out{kind};
    switch (kind) {
    case W::Sinkholes: {
        // 三至五个洼地共享岩溶台面；各自的井口、陡壁与谷底连续过渡。
        float pit = 0;
        int const count = 3 + static_cast<int>(draw(5) * 2.99f);
        for (int i = 0; i < count; ++i) {
            float const a = i * 6.2831853f / count;
            float const r = 73 + 48 * draw(10 + i);
            float const d = std::hypot(u - r * std::cos(a), v - r * std::sin(a)) / (56 + 37 * draw(20 + i));
            pit = std::max(pit, fade(0.61f, 1, d + rough * 0.13f));
        }
        out.weight = fade(205, 307, distance);
        out.targetY = noise::lerp(138 + 23 * rough, 68 + 6 * rough, pit);
        break;
    }
    case W::RingBasin: {
        float const r = radius / (305 + 154 * draw(5));
        float const rim = fade(0.05f, 0.37f, std::abs(r - 0.91f));
        float const outlet = u > 0 ? fade(16, 88, std::abs(v + 31 * rough)) : 0;
        out.weight = fade(1.03f, 1.36f, r);
        out.targetY = 78 + 6 * rough + (89 + 44 * rough) * rim * (1 - outlet);
        break;
    }
    case W::Mesa: {
        float const r = radius / (108 + 106 * draw(5));
        out.weight = fade(1.1f, 1.51f, r);
        out.targetY = 89 + 8 * rough + (78 + 41 * draw(6)) * fade(0.83f, 1, r);
        // 干旱方山的软岩先被蚀去，留下分散的平顶残柱和低矮的共同基座。
        if (climate.hotDry > 0.26f && draw(7) < 0.63f && config.landforms.butteWeight > 0) {
            float pillars = 0;
            for (int i = 0; i < 9; ++i) {
                float const a = i * 2.4f;
                float const d = 51 * std::sqrt(float(i));
                float const gap = std::hypot(u - d * std::cos(a), v - d * std::sin(a));
                float const width = 16 + 21 * draw(30 + i);
                pillars = std::max(pillars, (43 + 68 * draw(40 + i)) * fade(0.48f, 1, gap / width + 0.16f * rough));
            }
            out.weight = fade(182, 258, distance);
            out.targetY = 84 + 7 * rough + 18 * fade(92, 187, radius) + pillars;
        }
        break;
    }
    case W::StoneBridge: {
        // 先在横谷上留出相连的岩梁，再由三维密度阶段掏出拱门。桥墩接回两岸台面。
        float const span = 62 + 42 * draw(5);
        float const across = std::abs(u + 8 * rough) / span;
        float const along = std::abs(v + 7 * rough);
        float const gorge = fade(0.75f, 1.21f, across);
        float const beam = fade(12, 26, along);
        out.weight = fade(158, 278, distance);
        out.targetY = 146 + 9 * rough - 70 * gorge * (1 - beam);
        out.floor = 75 + 4 * rough;
        out.roof = out.floor + fade(28, 62, along) * 51 * std::sqrt(std::max(0.0f, 1 - across * across));
        break;
    }
    case W::GlacierValley: {
        float const run = noise::smoothstep(-490, 430, v);
        float const cross = u + 45 * noise::perlin2D(v / 310.0, 0.5, key);
        float const side = std::abs(cross);
        float const valley = fade(57, 193, side);
        out.weight = fade(365, 612, std::abs(v)) * fade(194, 345, side);
        out.ice = fade(27, 86, side) * fade(32, 148, v + 0.009f * side * side);
        out.moraine = fade(6, 32, std::abs(v + 0.006f * side * side - 158)) * valley;
        out.targetY = 206 - 115 * run + 10 * rough + (76 + 19 * rough) * (1 - valley) + 13 * out.moraine;
        // 支冰川切得较浅，支谷底比主谷高约三十格，在谷口留下陡坎。
        float const arm = cross * (draw(8) < 0.5f ? -1 : 1);
        float const along = v - (draw(9) - 0.5f) * 395 + 0.32f * arm + 13 * rough;
        float const hanging = noise::smoothstep(68, 110, arm) * fade(213, 295, arm)
                            * fade(24, 80, std::abs(along));
        out.targetY = noise::lerp(out.targetY, 231 - 115 * run + 0.08f * arm + 5 * rough, hanging);
        out.ice = std::max(out.ice, hanging * noise::smoothstep(122, 210, arm));
        break;
    }
    case W::Fissure: {
        float const side = std::abs(u + 37 * noise::perlin2D(v / 203.0, 0.25, key) + 10 * rough);
        out.weight = fade(300, 590, std::abs(v)) * fade(82, 210, side);
        out.targetY = 143 + 13 * rough + 0.021f * v - 76 * fade(14, 43, side);
        break;
    }
    case W::DrownedForest:
        out.weight = fade(140, 230, radius);
        out.targetY = 60 + 6 * rough;
        break;
    case W::Collapse:
        // 井口小于地下厅。切至井底的竖井与向岩盖下延伸的穹顶使用同一个边缘。
        out.weight = fade(147, 246, radius);
        out.targetY = 125 + 14 * rough - 54 * fade(42, 85, radius);
        out.floor = 32 + 7 * rough;
        out.roof = out.floor + 61 * fade(68, 155, radius) + 36 * fade(38, 72, radius);
        break;
    default: return {};
    }
    out.weight *= land * (1 - pass) * fade(length - 52, length, distance);
    return out;
}

} // namespace terra_reshape::worldgen::regional
