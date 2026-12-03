#include "WorldGen/Overworld/Hydrology.h"
#include "Core/Noise/Noise.h"
#include <array>

namespace terra_reshape::worldgen {
namespace {

struct Cell {
    int x, z;
    bool operator==(Cell const&) const = default;
};

std::array<Cell, 6> neighbors(Cell c) noexcept {
    int const side = (c.z & 1) ? 1 : -1;
    return {{{c.x - 1, c.z}, {c.x + 1, c.z}, {c.x, c.z - 1}, {c.x, c.z + 1},
             {c.x + side, c.z - 1}, {c.x + side, c.z + 1}}};
}

struct Node {
    Cell cell{}, outlet{};
    double x{}, z{}; // 河网格坐标
    float height{};
    bool valid{}, routed{};
    int area{};
};

// 每个节点只有一个更低的出口。相邻区块按需重建同一张有向图，生成顺序不影响汇流。
struct Drainage {
    OverworldNoises3d const* noises{};
    uint64_t seed{};
    double spacing{};
    std::array<Node, 32 * 32> nodes{};

    Node& node(Cell c) noexcept {
        auto& n = nodes[(static_cast<unsigned>(c.z) & 31u) * 32 + (static_cast<unsigned>(c.x) & 31u)];
        if (n.valid && n.cell == c) return n;
        auto const h = noise::cellHash2D(c.x, c.z, seed);
        double const x = c.x + ((c.z & 1) ? 0.72 : 0.28) + 0.28 * (noise::hashToUnit(h) - 0.5);
        double const z = c.z + 0.26 + 0.48 * noise::hashToUnit(noise::rehash(h, 1));
        float const offset = vanillaOffsetAt(*noises, static_cast<int>(std::round(x * spacing)),
                                             static_cast<int>(std::round(z * spacing)));
        n = {c, c, x, z, 128.0f * (1.0f + offset), true};
        return n;
    }

    Node& route(Cell c) noexcept {
        auto& n = node(c);
        if (n.routed) return n;
        n.routed = true;
        if (n.height <= 61.0f) return n;
        double bestSlope = 0.0;
        for (Cell next : neighbors(c)) {
            auto const& d = node(next);
            double const slope = (n.height - d.height) / std::hypot(d.x - n.x, d.z - n.z);
            if (slope > bestSlope) {
                bestSlope = slope;
                n.outlet = next;
            }
        }
        return n;
    }

    // 河宽饱和后无需继续追溯。只缓存完整结果，受调用者剩余额度截断的部分不能复用。
    int drainageArea(Cell c, int limit) noexcept {
        auto& n = node(c);
        if (n.area) return std::min(n.area, limit);
        int area = 1;
        for (Cell upstream : neighbors(c)) {
            if (area == limit) break;
            if (route(upstream).outlet == c) area += drainageArea(upstream, limit - area);
        }
        if (area < limit || limit == 12) n.area = area;
        return area;
    }
};

float bedHeight(float height) noexcept {
    // 海口接入浅海，高地保留纵坡；同一节点在所有汇入、汇出河段上取同一床高。
    return 57.0f + (height - 63.0f) * 0.25f;
}

} // namespace

RiverColumn carveRiverNetwork(OverworldNoises3d const& noises, int x, int z, uint64_t seed,
                              float scale, float surfaceY, float coastGate) noexcept {
    thread_local Drainage graph;
    double const spacing = 640.0 * scale;
    if (graph.noises != &noises || graph.seed != seed || graph.spacing != spacing) {
        graph.noises = &noises;
        graph.seed = seed;
        graph.spacing = spacing;
        graph.nodes.fill({});
    }
    auto const [wx, wz] = noise::domainWarp2D(x / spacing, z / spacing, noise::deriveSeed(seed, 0xA11CE08u), 2.3, 0.18);
    Cell const center{static_cast<int>(std::floor(wx)), static_cast<int>(std::floor(wz))};
    RiverColumn result{surfaceY, 0.0f};
    // 节点与格边至少相距 0.14 格，河岸小于 0.10 格，只需检查九宫格中的起点。
    for (int dz = -1; dz <= 1; ++dz) {
        for (int dx = -1; dx <= 1; ++dx) {
            Cell const c{center.x + dx, center.z + dz};
            auto const& from = graph.route(c);
            if (from.outlet == c) continue;
            auto const& to = graph.node(from.outlet);
            double const vx = to.x - from.x, vz = to.z - from.z;
            double const t = std::clamp(((wx - from.x) * vx + (wz - from.z) * vz) / (vx * vx + vz * vz), 0.0, 1.0);
            double const rx = wx - from.x - t * vx, rz = wz - from.z - t * vz;
            double const distSq = rx * rx + rz * rz;
            if (distSq >= 0.10 * 0.10) continue;
            int const area = graph.drainageArea(c, 12);
            float const width = 0.010f * std::sqrt(static_cast<float>(area));
            float const bank = width * 2.7f;
            float const distance = static_cast<float>(std::sqrt(distSq));
            float strength = 1.0f - noise::smootherstep(width * 0.65f, bank, distance);
            if (area == 1) strength *= noise::smootherstep(0.0f, 0.20f, static_cast<float>(t));
            strength *= coastGate;
            float const bed = noise::lerp(bedHeight(from.height), bedHeight(to.height), static_cast<float>(t));
            result.surfaceY = std::min(result.surfaceY, noise::lerp(surfaceY, std::min(surfaceY, bed), strength));
            result.influence = std::max(result.influence, strength);
        }
    }
    return result;
}

} // namespace terra_reshape::worldgen
