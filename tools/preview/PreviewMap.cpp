#include "PreviewMap.h"
#include "PreviewNoise.h"
#include "Core/Noise/Noise.h"
#include "WorldGen/Overworld/VolumeLandforms.h"
#include <algorithm>
#include <cmath>
#include <future>
#include <thread>

namespace terra_reshape::worldgen {
namespace {
// 与 MacroTerrainHooks 的列探针保持相同的输入和单位。岩壁和浮岛可能查询图外的锚点。
struct Probe {
    int x, z;
    OverworldNoises3d const* input;
    BiomeTerrain biome;
    DensitySculptProbe sculpt;
};

Probe& slot(int x, int z) {
    thread_local std::vector<Probe> probes(4096);
    return probes[(unsigned(x) + unsigned(z)*131u) % probes.size()];
}

MacroTerrainEval evaluate(std::shared_ptr<Config const> const& cfg, int qx, int qz,
                          uint64_t seed, OverworldNoises3d const& input) {
    auto const v = input.sample(qx*4,qz*4);
    auto result = evaluateOverworldMacro(cfg,qx*4,qz*4,seed,v.offset,v.factor,v.jag,&input);
    auto& b = result.biome;
    b.offset = result.reshapedOffset;
    b.factor = result.reshapedFactor;
    b.uplift = 128 * (b.offset - v.offset);
    b.fjordCut = 128 * result.fjordCut;
    slot(qx,qz) = {qx,qz,&input,b,result.sculpt};
    return result;
}

Probe const& probe(std::shared_ptr<Config const> const& cfg, int x, int z, uint64_t seed, OverworldNoises3d const& n) {
    auto& p = slot(x,z);
    if (p.input != &n || p.x != x || p.z != z) evaluate(cfg,x,z,seed,n);
    return p;
}
} // namespace

BiomeTerrain probeBiomeTerrain(std::shared_ptr<Config const> const& cfg, int x, int z,
                               uint64_t seed, OverworldNoises3d const& input) noexcept {
    return probe(cfg,x,z,seed,input).biome;
}

DensitySculptProbe probeDensitySculpt(std::shared_ptr<Config const> const& cfg, int x, int z,
                                      uint64_t seed, OverworldNoises3d const& input) noexcept {
    return probe(cfg,x,z,seed,input).sculpt;
}
} // namespace terra_reshape::worldgen

namespace preview {
namespace {
using namespace terra_reshape::worldgen;
using Density = std::array<float, 41>;

struct Column {
    Density original{}, shaped{};
    float offset{}, mountain{};
    LandformWeights landforms{};
    CoastWeights coast{};
    Gates gates{};
    float bare{}, scrub{}, talus{}, river{};
};

// _generateDensityCellsForChunk (0x1485E51B8, 0x1485E58EC)。正密度侧梯度为负侧的四倍。
// 这里模拟新地形，省略原版 Cavifier、含水层和旧区块混合。
float density(int i, float offset, float factor, float jag, float blended) {
    float const base = (1 - (bottom + i*8) / 128.0f + offset + jag) * factor;
    float const d = (base > 0 ? 4*base : base) + blended;
    float const ceiling = noise::lerp(-10, d, noise::clamp01((40 - i) * 0.5f));
    return noise::lerp(15, ceiling, noise::clamp01(i / 3.0f));
}

struct Sampler {
    std::shared_ptr<Config const> const& cfg;
    OverworldNoises3d const& input;
    uint64_t seed;
    struct Entry { bool valid; int x, z; Column data; };
    std::vector<Entry> cache = std::vector<Entry>(8192);

    Column const& column(int qx, int qz) {
        auto& entry = cache[(unsigned(qx) + unsigned(qz)*2053u) % cache.size()];
        if (entry.valid && entry.x == qx && entry.z == qz) return entry.data;
        entry = {true,qx,qz,{}};
        auto& col = entry.data;
        int const x = qx*4, z = qz*4;
        auto const m = worldgen::evaluate(cfg,qx,qz,seed,input);
        auto const& g = m.gates;
        col.gates = {m.inlandMask,m.reliefGate,g.nonVanilla,g.presence,g.profile,g.blend,
                     g.view,g.summit,g.canyonKeep,g.coastKeep,g.lakeKeep,g.riverKeep};
        col.landforms = m.landforms;
        col.coast = m.coast;
        col.river = m.biome.river;
        bool const enabled = cfg->enabled && cfg->overworld.enabled && (cfg->landforms.enabled || cfg->coast.enabled);
        if (enabled && cfg->decoration.enabled) {
            auto const p = probeLandformSurface(*cfg,x,z,seed,m.vanillaOffset,&input);
            col.bare = p.bare;
            col.scrub = p.scrub;
            col.talus = p.talus;
        }
        int surfaceY = bottom;
        for (int i = 0; i <= 40; ++i) {
            float const blend = input.blended(qx,i + bottom/8,qz);
            col.original[i] = density(i,m.vanillaOffset,m.vanillaFactor,m.vanillaJag,blend);
            col.shaped[i] = density(i,m.reshapedOffset,m.reshapedFactor,m.reshapedJag,blend);
            if (col.shaped[i] > 0) surfaceY = bottom + 8*i;
        }
        if (enabled && surfaceY >= 56)
            sculptSurfaceColumn(col.shaped.data(),x,z,surfaceY,m.sculpt,cfg,seed,input);
        if (enabled && surfaceY >= 40 && cfg->overworld.volumetricTerrain)
            sculptVolumeLandforms(col.shaped.data(),x,z,surfaceY,m.sculpt,cfg,seed,input);
        col.offset = m.reshapedOffset;
        col.mountain = m.biome.mountain;
        return col;
    }

    // 区块的负坐标也向下取整。先在 XZ 平面混合密度，不能插值四个已求出的高度。
    Column interpolate(int x, int z) {
        int const qx = x >> 2, qz = z >> 2;
        float const fx = (x & 3) * 0.25f, fz = (z & 3) * 0.25f;
        if (!fx && !fz) return column(qx,qz);
        Column out;
        for (int i = 0; i <= 1; ++i) for (int j = 0; j <= 1; ++j) {
            float const w = (i ? fx : 1-fx) * (j ? fz : 1-fz);
            if (!w) continue;
            auto const& src = column(qx+i,qz+j);
            auto add = [w](auto& dst, auto const& from) {
                for (size_t k = 0; k < dst.size(); ++k) dst[k] += w * from[k];
            };
            add(out.shaped,src.shaped);
            add(out.original,src.original);
            add(out.landforms,src.landforms);
            add(out.coast,src.coast);
            add(out.gates,src.gates);
            out.bare += w*src.bare;
            out.scrub += w*src.scrub;
            out.talus += w*src.talus;
            out.river += w*src.river;
            out.offset += w * src.offset;
            out.mountain += w * src.mountain;
        }
        return out;
    }

    // 对应 HighWater::fillHighWater，先判湖，再按旧顶面约束河流水位，最后处理干岸。
    void waterAt(Sample& p, int x, int z, std::bitset<levels>* section) const {
        constexpr int sea = 62; // 原版海平面 Y=63 以下的最高水方块
        int const oldTop = std::max(sea,p.ground);
        if (oldTop > p.ground) {
            p.depth = oldTop - p.ground;
            p.water = Water::SeaLevel;
        }
        if (!cfg->enabled || !cfg->overworld.enabled ||
            (cfg->overworld.canyonDepth <= 0 && cfg->decoration.tarnChance <= 0)) return;
        auto const lake = lakeAt(cfg,input,x,z,seed);
        RiverStage river{};
        if (!lake.level && cfg->overworld.canyonDepth > 0) river = riverStageAt(cfg,input,x,z,seed);
        int const level = lake.level ? lake.waterLevel(oldTop-1) : std::min(oldTop-1,river.level);
        if (!lake.level && level <= 63) return;
        if (lake.wet() || river.level > 63) {
            p.ground = std::max(bottom, lake.level ? int(std::floor(lake.bottomAt(level))) : level - river.depth);
            p.water = lake.level ? Water::Lake : river.activeChannel ? Water::River : Water::Backwater;
            p.lake = lake.kind;
            p.depth = level - p.ground;
            if (section) {
                int const seal = lake.level ? std::max(bottom,level-24) : p.ground;
                for (int y = seal; y <= top; ++y) (*section)[y-bottom] = y <= p.ground;
            }
        } else if (lake.level && lake.bank >= 0.99f) {
            int const rim = level + 1;
            p.ground = std::max(p.ground,rim);
            p.depth = 0;
            p.water = Water::Dry;
            if (section) for (int y = std::max(bottom,rim-25); y <= std::min(top,rim); ++y) (*section)[y-bottom] = true;
        }
    }

    static int highest(Density const& d, std::bitset<levels>* section = nullptr) {
        int highestY = bottom;
        for (int i = 39; i >= 0; --i) {
            if (d[i] <= 0 && d[i+1] <= 0) continue;
            for (int k = 7; k >= 0; --k) {
                if (noise::lerp(d[i],d[i+1],k/8.0f) <= 0) continue;
                int const y = bottom + i*8 + k;
                if (!section) return y;
                highestY = std::max(highestY,y);
                (*section)[y-bottom] = true;
            }
        }
        return highestY;
    }

    Sample sample(int x, int z, std::bitset<levels>* section) {
        auto const col = interpolate(x,z);
        Sample p;
        p.original = highest(col.original);
        p.ground = highest(col.shaped,section);
        p.gates = col.gates;
        p.landform = dominantLandform(col.landforms);
        p.coast = CoastStyle(std::max_element(col.coast.begin(),col.coast.end()) - col.coast.begin());
        p.bare = col.bare;
        p.scrub = col.scrub;
        p.talus = col.talus;
        p.river = col.river;
        waterAt(p,x,z,section);
        if (p.ground >= 240 && !p.depth) {
            int const peak = mountainTopY(*cfg, col.offset, col.mountain, top + 1);
            if (section) for (int y = p.ground + 1; y <= peak; ++y) (*section)[y - bottom] = true;
            p.ground = std::max(p.ground, peak);
        }
        return p;
    }
};
} // namespace

Map generate(std::shared_ptr<Config const> const& config, Area area, uint64_t seed) {
    OverworldNoises3d const input(seed);
    int const size = area.size, mid = size/2;
    Map map;
    map.samples.resize(size*size);
    map.east.resize(size);
    map.south.resize(size);
    int const count = std::min(std::clamp(int(std::thread::hardware_concurrency()),1,8), 1 + size / 32);
    std::vector<std::future<void>> workers;
    for (int i = 0; i < count; ++i) {
        workers.push_back(std::async(std::launch::async, [&,i] {
            Sampler sampler{config,input,seed};
            for (int row = size*i/count; row < size*(i+1)/count; ++row) {
                for (int col = 0; col < size; ++col) {
                    auto* section = row == mid ? &map.east[col] : col == mid ? &map.south[row] : nullptr;
                    map.samples[row*size+col] = sampler.sample(area.x(col),area.z(row),section);
                }
            }
        }));
    }
    for (auto& worker : workers) worker.get();
    map.south[mid] = map.east[mid];
    return map;
}
} // namespace preview
