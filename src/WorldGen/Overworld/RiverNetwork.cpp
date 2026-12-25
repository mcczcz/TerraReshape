#include "WorldGen/Overworld/Hydrology.h"
#include "WorldGen/Overworld/ProvinceClimate.h"
#include "Config/Config.h"
#include "Core/Noise/Noise.h"
#include <array>
#include <bit>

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
constexpr double kValleyLimit = 0.30;
static_assert(kSteps <= 32);

double bankRadius(float widthScale, bool waterOnly) noexcept {
    return (waterOnly ? 0.033 : 0.15) * std::max(1.0f, widthScale);
}

struct AbandonedBend {
    Point apex{}, outward{};
    float apexT{}, side{}, radius{};
    int level{};
    bool wet{};

    // 缺口朝向活河道。缺口两端按圆帽收口，地形和水体使用相同的旧槽断面。
    float channel(double x, double z) const noexcept {
        double const dx = x - apex.x, dz = z - apex.z;
        double const across = dx * outward.x + dz * outward.z - 0.082;
        double const along = std::abs(dx * outward.z - dz * outward.x);
        if (along > radius + 0.016 || std::abs(across) > radius + 0.016) return 0;
        double const radial = std::hypot(along, across);
        double const distance = across >= -0.5 * radial ? std::abs(radial - radius)
            : std::hypot(along - 0.8660254 * radius, across + 0.5 * radius);
        return 1.0f - noise::smoothstep(0.003f, 0.016f, static_cast<float>(distance));
    }
};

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
    std::array<double, kSteps + 1> distance{};
    AbandonedBend oldBend{};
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

    struct Candidate {
        Cell cell{};
        uint32_t valleySegments{}, waterSegments{};
    };
    struct Reaches {
        int chunkX{}, chunkZ{};
        bool ready{};
        std::array<Candidate, 36> reaches{};
        int count{};
    };
    struct StageEntry {
        int x{}, z{};
        bool valid{};
        RiverStage stage{};
    };
    std::array<Reaches, 4 * 4> nearby{};
    std::array<StageEntry, 32 * 32> stages{};

    // 填水逐行扫过区块两侧的边界，保留相邻区块的候选河段。
    Reaches const& selectReaches(int x, int z) noexcept {
        int const cx = x >> 4, cz = z >> 4;
        auto& list = nearby[(cx & 3) * 4 + (cz & 3)];
        if (list.ready && cx == list.chunkX && cz == list.chunkZ) return list;
        list.ready = true;
        list.chunkX = cx;
        list.chunkZ = cz;
        list.count = 0;
        double const x0 = cx * 16 / spacing, z0 = cz * 16 / spacing;
        double const x1 = (cx * 16 + 15) / spacing, z1 = (cz * 16 + 15) / spacing;
        double const valleyLimit = bankRadius(config->rivers.widthScale, false);
        for (int gz = static_cast<int>(std::floor(z0 - 0.70)) - 1; gz <= static_cast<int>(std::floor(z1 + 0.70)) + 1; ++gz) {
            for (int gx = static_cast<int>(std::floor(x0 - 0.70)) - 1; gx <= static_cast<int>(std::floor(x1 + 0.70)) + 1; ++gx) {
                Cell const c{gx, gz};
                auto& from = route(c);
                if (from.outlet == c) continue;
                buildCurve(from, route(from.outlet));
                if (x1 < from.lo.x - kValleyLimit || x0 > from.hi.x + kValleyLimit ||
                    z1 < from.lo.z - kValleyLimit || z0 > from.hi.z + kValleyLimit) continue;

                // 按区块筛掉整段都在搜索半径外的折线。旧河弯填水仍需搜索整个河谷。
                double const waterLimit = bankRadius(config->rivers.widthScale, !from.oldBend.level);
                Candidate candidate{c};
                for (int i = 0; i < kSteps; ++i) {
                    auto const a = from.curve[i], b = from.curve[i + 1];
                    auto intersects = [&](double limit) {
                        return x1 >= std::min(a.x, b.x) - limit && x0 <= std::max(a.x, b.x) + limit &&
                               z1 >= std::min(a.z, b.z) - limit && z0 <= std::max(a.z, b.z) + limit;
                    };
                    if (!intersects(valleyLimit)) continue;
                    candidate.valleySegments |= 1u << i;
                    if (intersects(waterLimit)) candidate.waterSegments |= 1u << i;
                }
                if (candidate.valleySegments) list.reaches[list.count++] = candidate;
            }
        }
        return list;
    }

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
                    // 候选线已越过允许的最高山脊，后面的采样无法使它重新合格。
                    if (crest > n.height + 8.0f) break;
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

    AbandonedBend selectBend(Node const& from, Node const& to, Point normal) noexcept {
        if (to.height < 67 || from.height > 112 || from.reach.steep > 0.16f || to.estuary > 0) return {};
        double displacement = 0;
        int apex = 0;
        for (int i = 3; i <= kSteps - 3; ++i) {
            auto const p = from.curve[i];
            double const offset = (p.x - from.x) * normal.x + (p.z - from.z) * normal.z;
            if (std::abs(offset) > std::abs(displacement)) {
                displacement = offset;
                apex = i;
            }
        }
        if (std::abs(displacement) < 0.085 || drainageArea(from.cell, 12) < 2) return {};
        float const side = displacement > 0 ? 1.0f : -1.0f;
        Point const outward{side * normal.x, side * normal.z};
        Point const p = from.curve[apex];
        uint32_t const h = noise::cellHash2D(from.cell.x, from.cell.z, seed ^ 0xA11CE09u);
        float const radius = noise::lerp(0.035f, 0.048f, noise::hashToUnit(h));
        float const t = static_cast<float>(apex) / kSteps;
        float const grade = noise::lerp(from.height, to.height, t);
        // 在旧弯顶和两臂实采地势，避免把山坡或低洼谷底横截成平水面。
        float low = grade, high = grade;
        for (int arm : {-1, 0, 1}) {
            double const across = 0.082 + (arm ? -0.5 : 1.0) * radius;
            double const along = arm * 0.8660254 * radius;
            float const y = heightAt(p.x + across * outward.x - along * outward.z,
                                     p.z + across * outward.z + along * outward.x);
            low = std::min(low, y);
            high = std::max(high, y);
            if (low < 66 || high - low > 8) return {};
        }
        return {p, outward, t, side, radius, static_cast<int>(std::floor(low)) - 1,
                noise::hashToUnit(noise::rehash(h, 1)) < 0.65f};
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
            if (i) from.distance[i] = from.distance[i - 1]
                + spacing * std::hypot(q.x - from.curve[i - 1].x, q.z - from.curve[i - 1].z);
            from.lo = {std::min(from.lo.x, q.x), std::min(from.lo.z, q.z)};
            from.hi = {std::max(from.hi.x, q.x), std::max(from.hi.z, q.z)};
        }
        from.oldBend = selectBend(from, to, {-vz / length, vx / length});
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

Drainage& drainageFor(std::shared_ptr<Config const> const& config, OverworldNoises3d const& noises,
                      uint64_t seed) noexcept {
    thread_local Drainage graph;
    if (graph.noises != &noises || graph.seed != seed || graph.config != config) {
        graph.config = config;
        graph.noises = &noises;
        graph.seed = seed;
        graph.spacing = 640.0 * std::max(0.25f, config->overworld.continentScale) / config->rivers.density;
        graph.nodes.fill({});
        graph.nearby.fill({});
        graph.stages.fill({});
    }
    return graph;
}

struct ReachPoint {
    double distSq;
    float t{};
    double along{};
    float side{1.0f};
};

ReachPoint closestPoint(Node const& from, double wx, double wz, double limit, uint32_t segments) noexcept {
    ReachPoint point{limit * limit};
    if (wx < from.lo.x - limit || wx > from.hi.x + limit ||
        wz < from.lo.z - limit || wz > from.hi.z + limit) return point;
    // 从低位到高位遍历，等距时仍优先选择上游线段。
    for (; segments; segments &= segments - 1) {
        int const i = std::countr_zero(segments);
        Point const a = from.curve[i], b = from.curve[i + 1];
        double const vx = b.x - a.x, vz = b.z - a.z;
        double const u = std::clamp(((wx - a.x) * vx + (wz - a.z) * vz) / (vx * vx + vz * vz), 0.0, 1.0);
        double const rx = wx - a.x - u * vx, rz = wz - a.z - u * vz;
        double const distSq = rx * rx + rz * rz;
        if (distSq < point.distSq) {
            point = {distSq, static_cast<float>((i + u) / kSteps), std::lerp(from.distance[i], from.distance[i + 1], u),
                     vx * rz >= vz * rx ? 1.0f : -1.0f};
        }
    }
    return point;
}

float headwaterGate(int area, float t) noexcept {
    return area == 1 ? noise::smootherstep(0.0f, 0.20f, t) : 1.0f;
}

RiverColumn sampleNetwork(Drainage& graph, int x, int z, float surfaceY, float coastGate, RiverStage* stage) noexcept {
    auto const& candidates = graph.selectReaches(x, z);
    double const wx = x / graph.spacing, wz = z / graph.spacing;
    RiverColumn result{surfaceY, 0.0f};
    float deposit = 0.0f;
    float nearest = 0.72f;
    RiverStage backwater{};
    // 纳入邻格外弯与河岸。先按缓存的包围盒筛选，再求距河心最近的位置。
    for (int index = 0; index < candidates.count; ++index) {
        auto const& candidate = candidates.reaches[index];
        uint32_t const segments = stage ? candidate.waterSegments : candidate.valleySegments;
        if (!segments) continue;
        Cell const c = candidate.cell;
        auto& from = graph.route(c);
        auto const& to = graph.route(from.outlet);
        // 远距离查询可能已替换节点，候选列表只存坐标。
        if (!from.curveReady) graph.buildCurve(from, to);
        auto const& bend = from.oldBend;
        auto const& rivers = graph.config->rivers;
        double const bankLimit = bankRadius(rivers.widthScale, stage && !bend.level);
        auto const [distSq, t, along, side] = closestPoint(from, wx, wz, bankLimit, segments);
        if (distSq >= bankLimit * bankLimit) continue;
        int const area = graph.drainageArea(c, 12);
        float const join = noise::smoothstep(0.74f, 1.0f, t);
        float const flow = join > 0.0f
            ? noise::lerp(static_cast<float>(area), static_cast<float>(graph.drainageArea(to.cell, 12)), join)
            : static_cast<float>(area);
        float const steep = noise::lerp(from.reach.steep, to.reach.steep, join);
        float const width = noise::lerp(0.013f, 0.008f, steep) * std::sqrt(flow) * rivers.widthScale;
        float const r = static_cast<float>(std::sqrt(distSq)) / width;
        float const grade = noise::lerp(from.height, to.height, t);
        if (stage && !bend.level && (grade <= 63.0f || r >= nearest)) continue;
        float gate = coastGate;
        if (stage && grade > 63.0f)
            gate = noise::smootherstep(-0.62f, -0.55f, vanillaOffsetAt(*graph.noises, x, z));
        gate *= headwaterGate(area, t);
        float oldChannel = 0, bench = 0, pointBar = 0, oldBed = 0;
        if (bend.level) {
            oldChannel = bend.channel(wx, wz) * gate;
            oldBed = bend.level + (bend.wet ? 2.0f - 6.0f * oldChannel : 3.0f - 4.5f * oldChannel);
            float const span = gate * (1.0f - noise::smoothstep(0.08f, 0.23f, std::abs(t - bend.apexT)));
            if (side == bend.side) {
                bench = span * noise::smoothstep(0.76f, 1.12f, r) * (1.0f - noise::smoothstep(1.85f, 2.65f, r));
            } else {
                pointBar = span * noise::smoothstep(0.70f, 0.98f, r) * (1.0f - noise::smoothstep(1.35f, 2.0f, r));
            }
        }
        if (stage) {
            stage->pointBar = std::max(stage->pointBar, pointBar);
            if (bend.wet && oldBed <= bend.level - 1 && (!backwater.level || bend.level < backwater.level)) {
                backwater.level = bend.level;
                backwater.depth = bend.level - static_cast<int>(std::ceil(oldBed));
            }
            if (grade <= 63.0f || r >= nearest || r >= 0.72f * gate) continue;
            // 以弧长分塘，两端锚定公共节点。很缓的河段会有相邻同高塘，
            // 极陡河段加密跌水，避免在汇入口一次补齐全部落差。
            double const length = from.distance.back();
            int const head = static_cast<int>(std::lround(from.height));
            int const drop = head - static_cast<int>(std::lround(to.height));
            int const pools = std::max({1, (drop + 2) / 3,
                static_cast<int>(std::lround(length / noise::lerp(32.0f, 16.0f, from.reach.steep)))});
            int const step = static_cast<int>(std::floor(along / length * pools + 0.5));
            stage->activeChannel = true;
            stage->level = std::max(63, head - static_cast<int>(std::lround(double(drop) * step / pools)));
            stage->depth = 1 + static_cast<int>((1.0f - r / 0.72f) * gate * (1.0f + 0.65f * std::sqrt(flow)) * rivers.depthScale);
            stage->rapids = std::max(stage->rapids,
                noise::smoothstep(0.05f, 0.22f, steep) * noise::smoothstep(1.0f, 5.0f, static_cast<float>(drop)));
            nearest = r;
            continue;
        }
        // 平原河槽两侧留漫滩平肩，山地逐渐收成窄 V 谷。
        float const banks = 1.0f - noise::smootherstep(1.95f, 3.2f, r);
        float const channel = 1.0f - noise::smootherstep(0.30f, 1.15f, r);
        float const center = gate * (1.0f - noise::smootherstep(0.22f, 0.72f, r));
        result.oxbow = std::max(result.oxbow, oldChannel);
        result.channel = std::max(result.channel, channel);
        result.center = std::max(result.center, center);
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
        if (influence <= 0.0f && oldChannel <= 0.0f) continue;
        float const depth = noise::lerp(from.reach.depth, to.reach.depth, t) * rivers.depthScale;
        // 沿中心线保留纵坡，局部突起只允许有限下切，高台地上也能留下浅河床。
        float const relief = surfaceY - grade;
        float const localDepth = depth + 0.75f * relief / (1.0f + std::abs(relief) / depth);
        float const shoulderCut = std::clamp(surfaceY - (grade - depth * 0.25f), 0.0f, localDepth);
        float const plainCut = banks * noise::lerp(shoulderCut, localDepth, channel);
        float bed = surfaceY - gate * noise::lerp(plainCut, localDepth * valley, steep);
        // 河网在完整地形上选线，再在自己的河心压到纵剖面，不压掉两岸地貌。
        bed = noise::lerp(bed, std::min(bed, grade - depth), center);
        // 缓流两岸连成略向河心倾斜的漫滩，遇到高岸、陡坡和河口逐渐收窄。
        float const floodplain = gate * banks * noise::smoothstep(0.94f, 1.32f, r)
                               * (1 - noise::smoothstep(0.04f, 0.36f, steep))
                               * (1 - noise::smoothstep(5, 17, std::abs(relief)))
                               * noise::smoothstep(63, 69, grade) * (1 - noise::smoothstep(98, 125, grade))
                               * (1 - noise::clamp01(oldChannel + pointBar));
        bed = noise::lerp(bed, grade + 1.55f + 0.48f * r, floodplain);
        result.terrace = std::max({result.terrace, bench, floodplain});
        bed = noise::lerp(bed, grade + 3.5f, bench);
        bed = noise::lerp(bed, grade + 0.75f, pointBar);
        // 积水线以内完整采用同一湖床标高，只有干岸向周围地面渐变。
        bed = noise::lerp(bed, oldBed, noise::smoothstep(0.0f, 0.50f, oldChannel));
        deposit = std::max(deposit, bed - surfaceY);
        result.surfaceY = std::min(result.surfaceY, bed);
        result.influence = std::max({result.influence, gate * influence, oldChannel});
    }
    if (stage && !stage->level) {
        stage->level = backwater.level;
        stage->depth = backwater.depth;
    }
    result.surfaceY += deposit * (1.0f - noise::smoothstep(0.0f, 1.8f, surfaceY - result.surfaceY));
    return result;
}

} // namespace

RiverColumn carveRiverNetwork(std::shared_ptr<Config const> const& config, OverworldNoises3d const& noises,
                              int x, int z, uint64_t seed, float surfaceY, float coastGate) noexcept {
    return sampleNetwork(drainageFor(config, noises, seed), x, z, surfaceY, coastGate, nullptr);
}

RiverStage riverStageAt(std::shared_ptr<Config const> const& config, OverworldNoises3d const& noises,
                       int x, int z, uint64_t seed) noexcept {
    auto& graph = drainageFor(config, noises, seed);
    // 18×18 的填水采样与后续沙洲绘制共用水位，空河段也可复用。
    auto& cached = graph.stages[(x & 31) * 32 + (z & 31)];
    if (cached.valid && cached.x == x && cached.z == z) return cached.stage;
    RiverStage stage;
    sampleNetwork(graph, x, z, 0.0f, 1.0f, &stage);
    cached = {x, z, true, stage};
    return stage;
}

RiverAnchor riverAnchorAt(std::shared_ptr<Config const> const& config, OverworldNoises3d const& noises,
                          int x, int z, uint64_t seed, int range) noexcept {
    RiverAnchor best{};
    int const step = std::max(8, range / 4);
    for (int ox = -range; ox <= range; ox += step) {
        for (int oz = -range; oz <= range; oz += step) {
            auto const stage = riverStageAt(config, noises, x + ox, z + oz, seed);
            if (!stage.activeChannel) continue;
            float const hL = drainageSurfaceY(*config, noises, x + ox - 12, z + oz, seed);
            float const hR = drainageSurfaceY(*config, noises, x + ox + 12, z + oz, seed);
            float const hD = drainageSurfaceY(*config, noises, x + ox, z + oz - 12, seed);
            float const hU = drainageSurfaceY(*config, noises, x + ox, z + oz + 12, seed);
            float const gx = (hR - hL) / 24.0f, gz = (hU - hD) / 24.0f;
            float const slope = std::hypot(gx, gz);
            if (!best.level || slope < best.slope) {
                float const length = std::max(0.001f, slope);
                best = {x + ox, z + oz, stage.level, -gx / length, -gz / length, slope};
            }
        }
    }
    return best;
}

} // namespace terra_reshape::worldgen
