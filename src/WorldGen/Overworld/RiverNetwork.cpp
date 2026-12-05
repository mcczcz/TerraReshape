#include "WorldGen/Overworld/Hydrology.h"
#include "WorldGen/Overworld/ProvinceClimate.h"
#include "Config/Config.h"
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

struct Point {
    double x, z;
};

struct Reach {
    double bend{}, wave{}, phase{};
    float steep{}, depth{4.0f};
};

constexpr int kSteps = 20;

struct Node {
    Cell cell{}, outlet{};
    double x{}, z{}; // 河网格坐标
    float height{};
    bool valid{}, routed{};
    int area{};
    Reach reach{};
    bool curveReady{};
    float estuary{};
    Point lo{}, hi{};
    std::array<Point, kSteps + 1> curve{};
};

// 两级摆动在端点的位置和一阶导数都为零，汇流点由上下游共用。
Point curvePoint(Node const& from, Node const& to, Reach const& reach, double length, double t) noexcept {
    double const vx = to.x - from.x, vz = to.z - from.z;
    double const envelope = 4.0 * t * (1.0 - t);
    double const bend = envelope * envelope * (reach.bend + reach.wave * std::sin(6.28318530718 * t + reach.phase));
    return {from.x + vx * t - vz / length * bend, from.z + vz * t + vx / length * bend};
}

// 每个节点只有一个更低的出口。相邻区块按需重建同一张有向图，生成顺序不影响汇流。
struct Drainage {
    std::shared_ptr<Config const> config;
    OverworldNoises3d const* noises{};
    uint64_t seed{};
    double spacing{};
    std::array<Node, 32 * 32> nodes{};

    float heightAt(double x, double z) const noexcept {
        return drainageSurfaceY(*config, *noises, static_cast<int>(std::round(x * spacing)),
                                static_cast<int>(std::round(z * spacing)), seed);
    }

    Node& node(Cell c) noexcept {
        auto& n = nodes[(static_cast<unsigned>(c.z) & 31u) * 32 + (static_cast<unsigned>(c.x) & 31u)];
        if (n.valid && n.cell == c) return n;
        auto const h = noise::cellHash2D(c.x, c.z, seed);
        double const x = c.x + ((c.z & 1) ? 0.72 : 0.28) + 0.28 * (noise::hashToUnit(h) - 0.5);
        double const z = c.z + 0.26 + 0.48 * noise::hashToUnit(noise::rehash(h, 1));
        n = {c, c, x, z, heightAt(x, z), true};
        return n;
    }

    Node& route(Cell c) noexcept {
        auto& n = node(c);
        if (n.routed) return n;
        n.routed = true;
        if (n.height <= 61.0f) {
            if (config->coast.enabled) n.estuary = sampleProvinceClimate(*noises, seed, n.x * spacing, n.z * spacing).maritime;
            return n;
        }
        double bestScore = 0.0;
        uint32_t const h = noise::cellHash2D(c.x, c.z, noise::deriveSeed(seed, 0xA11CE08u));
        double const swing = 2.0 * noise::hashToUnit(h) - 1.0;
        for (Cell next : neighbors(c)) {
            auto const& d = node(next);
            float const drop = n.height - d.height;
            if (drop <= 0.0f) continue;
            double const length = std::hypot(d.x - n.x, d.z - n.z);
            double const slope = drop / (length * spacing);
            if (slope <= bestScore) continue;
            Reach reach;
            reach.steep = noise::smoothstep(0.012f, 0.105f, static_cast<float>(slope));
            reach.depth += std::min(drop * 0.48f, 12.0f * reach.steep);
            reach.bend = swing * noise::lerp(0.17f, 0.025f, reach.steep);
            reach.wave = noise::lerp(0.083f, 0.009f, reach.steep);
            reach.phase = 6.28318530718 * noise::hashToUnit(noise::rehash(h, 2u));
            // 常规河道遇到脊线时，再比较从山脊两侧绕行的代价。
            double const naturalBend = reach.bend;
            for (double bend : {naturalBend, -0.22, 0.22}) {
                reach.bend = bend;
                float ridge = 0.0f, crest = n.height;
                for (double t : {0.25, 0.50, 0.75}) {
                    Point const p = curvePoint(n, d, reach, length, t);
                    float const height = heightAt(p.x, p.z);
                    ridge = std::max(ridge, height - noise::lerp(n.height, d.height, static_cast<float>(t)));
                    crest = std::max(crest, height);
                }
                double const score = slope / (1.0 + 0.16 * ridge + 0.5 * std::abs(bend - naturalBend));
                if (crest <= n.height + 8.0f && score > bestScore) {
                    bestScore = score;
                    n.outlet = next;
                    n.reach = reach;
                }
                if (ridge < 4.0f) break;
            }
        }
        return n;
    }

    void buildCurve(Node& from, Node const& to) noexcept {
        if (from.curveReady) return;
        double const vx = to.x - from.x, vz = to.z - from.z;
        double const length = std::hypot(vx, vz);
        Point turn{};
        if (!(to.outlet == to.cell)) {
            auto const& next = node(to.outlet);
            double const dx = next.x - to.x, dz = next.z - to.z;
            double const ratio = length / std::hypot(dx, dz);
            turn = {vx - ratio * dx, vz - ratio * dz};
        }
        from.lo = from.hi = {from.x, from.z};
        for (int i = 0; i <= kSteps; ++i) {
            double const t = static_cast<double>(i) / kSteps;
            Point const p = curvePoint(from, to, from.reach, length, t);
            // 最后一段向下游切线靠拢，汇入口不会出现格边折角。
            double const join = (1.0 - t) * noise::smoothstep(0.75f, 1.0f, static_cast<float>(t));
            from.curve[i] = {p.x + join * turn.x, p.z + join * turn.z};
            Point const q = from.curve[i];
            from.lo = {std::min(from.lo.x, q.x), std::min(from.lo.z, q.z)};
            from.hi = {std::max(from.hi.x, q.x), std::max(from.hi.z, q.z)};
        }
        from.curveReady = true;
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

} // namespace

RiverColumn carveRiverNetwork(std::shared_ptr<Config const> const& config, OverworldNoises3d const& noises,
                              int x, int z, uint64_t seed, float surfaceY, float coastGate) noexcept {
    thread_local Drainage graph;
    double const spacing = 640.0 * std::max(0.25f, config->overworld.continentScale);
    if (graph.noises != &noises || graph.seed != seed || graph.config != config) {
        graph.config = config;
        graph.noises = &noises;
        graph.seed = seed;
        graph.spacing = spacing;
        graph.nodes.fill({});
    }
    double const wx = x / spacing, wz = z / spacing;
    RiverColumn result{surfaceY, 0.0f};
    float deposit = 0.0f;
    // 纳入邻格外弯与河岸。先按缓存的包围盒筛选，再求距河心最近的位置。
    constexpr double bankLimit = 0.15;
    for (int cz = static_cast<int>(std::floor(wz - 0.70)) - 1; cz <= static_cast<int>(std::floor(wz + 0.70)) + 1; ++cz) {
        for (int cx = static_cast<int>(std::floor(wx - 0.70)) - 1; cx <= static_cast<int>(std::floor(wx + 0.70)) + 1; ++cx) {
            Cell const c{cx, cz};
            auto& from = graph.route(c);
            if (from.outlet == c) continue;
            auto const& to = graph.route(from.outlet);
            graph.buildCurve(from, to);
            if (wx < from.lo.x - bankLimit || wx > from.hi.x + bankLimit ||
                wz < from.lo.z - bankLimit || wz > from.hi.z + bankLimit) continue;
            double distSq = bankLimit * bankLimit;
            float t = 0.0f;
            float side = 1.0f;
            for (int i = 0; i < kSteps; ++i) {
                Point const a = from.curve[i], b = from.curve[i + 1];
                double const vx = b.x - a.x, vz = b.z - a.z;
                double const u = std::clamp(((wx - a.x) * vx + (wz - a.z) * vz) / (vx * vx + vz * vz), 0.0, 1.0);
                double const rx = wx - a.x - u * vx, rz = wz - a.z - u * vz;
                if (rx * rx + rz * rz < distSq) {
                    distSq = rx * rx + rz * rz;
                    t = static_cast<float>((i + u) / kSteps);
                    side = vx * rz >= vz * rx ? 1.0f : -1.0f;
                }
            }
            if (distSq >= bankLimit * bankLimit) continue;
            int const area = graph.drainageArea(c, 12);
            float const join = noise::smoothstep(0.74f, 1.0f, t);
            float const flow = noise::lerp(static_cast<float>(area), static_cast<float>(graph.drainageArea(to.cell, 12)), join);
            float const steep = noise::lerp(from.reach.steep, to.reach.steep, join);
            float const width = noise::lerp(0.013f, 0.008f, steep) * std::sqrt(flow);
            float const r = static_cast<float>(std::sqrt(distSq)) / width;
            // 平原河槽两侧留漫滩平肩，山地逐渐收成窄 V 谷。
            float const banks = 1.0f - noise::smootherstep(1.95f, 3.2f, r);
            float const channel = 1.0f - noise::smootherstep(0.30f, 1.15f, r);
            float const valley = noise::clamp01(1.0f - r / 1.65f);
            float const influence = noise::lerp(banks, valley, steep);
            if (to.estuary > 0.0f && area >= 2 && from.reach.steep < 0.55f) {
                float const mouth = to.estuary * (1.0f - noise::smoothstep(0.08f, 0.55f, from.reach.steep))
                                  * noise::smoothstep(0.36f, 0.76f, t) * (1.0f - noise::smoothstep(0.92f, 1.0f, t))
                                  * noise::smoothstep(53.0f, 59.0f, surfaceY) * (1.0f - noise::smoothstep(66.0f, 74.0f, surfaceY));
                float const span = 0.015f + 0.119f * noise::smoothstep(0.38f, 0.95f, t);
                float const cross = side * static_cast<float>(std::sqrt(distSq)) / span;
                float const fan = mouth * (1.0f - noise::smoothstep(0.76f, 1.0f, std::abs(cross)));
                float const fork = side > 0.0f ? 0.67f : 0.48f;
                float const branch = 1.0f - noise::smoothstep(0.045f, 0.20f, std::abs(std::abs(cross) - fork));
                // 在分流槽之间堆高浅滩，主槽和两支汊道都保留出海口。
                float const bar = fan * (1.0f - channel) * (1.0f - branch);
                deposit = std::max(deposit, bar * std::clamp(65.0f - surfaceY, 0.0f, 6.0f));
                result.surfaceY = std::min(result.surfaceY, surfaceY - fan * branch * std::clamp(surfaceY - 60.5f, 0.0f, 5.0f));
                result.influence = std::max(result.influence, fan);
            }
            if (influence <= 0.0f) continue;
            float const depth = noise::lerp(from.reach.depth, to.reach.depth, t);
            float const grade = noise::lerp(from.height, to.height, t);
            // 沿中心线保留纵坡，局部突起只允许有限下切，高台地上也能留下浅河床。
            float const relief = surfaceY - grade;
            float const localDepth = depth + 0.75f * relief / (1.0f + std::abs(relief) / depth);
            float const shoulderCut = std::clamp(surfaceY - (grade - depth * 0.25f), 0.0f, localDepth);
            float const plainCut = banks * noise::lerp(shoulderCut, localDepth, channel);
            float gate = coastGate;
            if (area == 1) gate *= noise::smootherstep(0.0f, 0.20f, t);
            result.surfaceY = std::min(result.surfaceY, surfaceY - gate * noise::lerp(plainCut, localDepth * valley, steep));
            result.influence = std::max(result.influence, gate * influence);
        }
    }
    result.surfaceY += deposit * (1.0f - noise::smoothstep(0.0f, 1.8f, surfaceY - result.surfaceY));
    return result;
}

} // namespace terra_reshape::worldgen
