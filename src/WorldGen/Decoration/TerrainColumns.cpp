#include "WorldGen/Decoration/TerrainColumns.h"

#include "mc/world/level/ChunkBlockPos.h"
#include "mc/world/level/biome/Biome.h"
#include "mc/world/level/chunk/LevelChunk.h"
#include "mc/world/level/levelgen/synth/OverworldNoises3d.h"

#include <mutex>
#include <utility>

namespace terra_reshape::worldgen::decoration {

namespace {

HabitatPatch sampleHabitat(int x, int z, uint64_t seed) {
    auto field = [&](double scale, uint64_t salt) {
        return noise::perlin2D(x / scale, z / scale, noise::deriveSeed(seed, salt));
    };
    float const opening = field(109, 0xD3A0u) + 0.38f * field(34, 0xD3A1u);
    // 每个候选空地完全落在自己的格子内，中心留空，外围约十格逐渐恢复树冠。
    int const gx = int(std::floor(x / 144.0)), gz = int(std::floor(z / 144.0));
    auto const h = noise::cellHash2D(gx, gz, noise::deriveSeed(seed, 0xD3A5u));
    float clearing = 0;
    if (h % 5 < 2) {
        int const dx = x - gx * 144 - 45 - int(noise::rehash(h, 1) % 55);
        int const dz = z - gz * 144 - 45 - int(noise::rehash(h, 2) % 55);
        float const radius = 10 + noise::rehash(h, 3) % 21;
        clearing = 1 - noise::smoothstep(radius, radius + 11, std::hypot(float(dx), float(dz)) + 5 * opening);
    }
    float const age = field(238, 0xD3A6u) + 0.30f * field(65, 0xD3A7u);
    float const damage = noise::smoothstep(0.15f, 0.41f, field(82, 0xD3A3u));
    float const recovery = noise::smoothstep(-0.12f, 0.16f, field(126, 0xD3A8u));
    HabitatPatch patch{};
    patch.glade = std::max(clearing, noise::smoothstep(0.16f, 0.42f, opening));
    patch.bloom = std::max(0.78f * clearing, noise::smoothstep(0.06f, 0.34f, field(54, 0xD3A2u)));
    patch.windfall = damage;
    patch.young = (1 - damage) * (1 - noise::smoothstep(-0.32f, -0.09f, age));
    patch.ancient = (1 - damage) * noise::smoothstep(0.10f, 0.34f, age);
    patch.regrowth = damage * recovery;
    patch.decline = damage * (1 - recovery);
    return patch;
}

} // namespace

bool isSeaColumn(ColumnInfo const& c) {
    if (!c.water || c.waterY < kSeaLevel - 1 || c.waterY > kSeaLevel) return false;
    auto const& m = c.probe.marine;
    if (containsAny(c.biome, {"river", "lake", "mushroom"})) return false;
    if (c.kind == Kind::Atoll || c.kind == Kind::AbyssalTrench || c.kind == Kind::VolcanicIsle
        || c.kind == Kind::Fjord || c.kind == Kind::RockyShore || c.kind == Kind::SeaCliffs) return true;
    if (m.tidal > 0.25f || m.sea > 0.35f) return true;
    return containsAny(c.biome, {"ocean", "beach"}) && c.climate.maritime > 0.15f;
}

Seabed seabedAt(ColumnInfo const& c, int depth) {
    auto const& m = c.probe.marine;
    if (m.trench > 0.18f || c.kind == Kind::AbyssalTrench) return Seabed::Trench;
    if (depth >= 15 && (m.ridge > 0.33f || m.volcanic > 0.29f)) return Seabed::Vent;
    if (m.volcanic > 0.12f || c.kind == Kind::VolcanicIsle) return Seabed::Basalt;
    if (depth > 33 + 6 * c.dither) return Seabed::Abyss;
    if (m.tidal > 0.25f && depth < 8) return Seabed::Mudflat;
    bool const rocky = m.skerries > 0.22f || m.surf > 0.27f || c.kind == Kind::Fjord || c.kind == Kind::RockyShore;
    if (depth >= 4 && depth <= 27 && (c.climate.cold > 0.38f || rocky)
        && c.dither > -0.12f && c.climate.warm < 0.4f) return Seabed::Kelp;
    if (rocky || c.climate.cold > 0.52f) return Seabed::Rock;
    if (depth <= 16 && (c.kind == Kind::Atoll || m.reef > 0.23f
        || (c.climate.warm > 0.52f && c.dither > 0.06f))) return Seabed::Reef;
    return Seabed::Sand;
}

TerrainColumns::TerrainColumns(::LevelChunk& chunk, uint64_t seed, OverworldNoises3d const* noises,
               std::shared_ptr<Config const> const& config)
: mChunk(chunk),
  mPal(palette()),
  mSeed(seed),
  mNoises(noises),
  mConfigPtr(config),
  mConfig(*mConfigPtr),
  mMinY(chunk.mMin->y),
  mMinX(chunk.mPosition->x * 16),
  mMinZ(chunk.mPosition->z * 16),
  mChunkX(chunk.mPosition->x),
  mChunkZ(chunk.mPosition->z) {}

std::shared_ptr<SurfaceSamples const> TerrainColumns::surfaceSamplesAt(
    std::shared_ptr<Config const> const& config, OverworldNoises3d const* noises, uint64_t seed, int chunkX, int chunkZ
) {
    if (!noises) {
        static auto const empty = std::make_shared<SurfaceSamples const>();
        return empty;
    }

    struct Entry {
        std::mutex mutex;
        std::shared_ptr<Config const> config;
        OverworldNoises3d const* noises{};
        uint64_t seed{};
        int x{}, z{};
        std::shared_ptr<SurfaceSamples const> samples;
    };
    // 地表绘制和后处理可在不同线程运行，按附近区块复用采样。
    constexpr unsigned span = 16;
    static std::array<Entry, span * span> cache{};
    auto& entry = cache[(static_cast<unsigned>(chunkX) % span) * span + static_cast<unsigned>(chunkZ) % span];
    auto matches = [&] {
        return entry.config == config && entry.noises == noises && entry.seed == seed
            && entry.x == chunkX && entry.z == chunkZ;
    };
    {
        std::lock_guard lock(entry.mutex);
        if (matches()) return entry.samples;
    }

    // 锁外采样，映射到同一槽位的其他区块不必等待整张网格计算完成。
    auto samples = std::make_shared<SurfaceSamples>();
    bool const probeLandforms = config->overworld.enabled
        && (config->landforms.enabled || config->coast.enabled || config->ocean.enabled);
    for (int i = 0; i < 5; ++i) {
        for (int j = 0; j < 5; ++j) {
            int const qx = chunkX * 4 + i, qz = chunkZ * 4 + j;
            auto& sample = (*samples)[i * 5 + j];
            sample.climate = sampleProvinceClimate(*noises, seed, qx * 4, qz * 4);
            sample.patch = sampleHabitat(qx * 4, qz * 4, seed);
            if (probeLandforms) {
                float const offset = noises->computeNoiseValues({qx, qz}).offset;
                sample.probe = probeLandformSurface(*config, qx * 4, qz * 4, seed, offset, noises);
            }
        }
    }
    std::lock_guard lock(entry.mutex);
    if (matches()) return entry.samples;
    entry.config = config;
    entry.noises = noises;
    entry.seed = seed;
    entry.x = chunkX;
    entry.z = chunkZ;
    entry.samples = std::move(samples);
    return entry.samples;
}

void TerrainColumns::sampleEnvironment(int x, int z, ColumnInfo& c) {
    auto const& samples = *mSurfaceSamples;
    c.dither = noiseAt(x, z, 48.0, 0xDEC0002u) + 0.4f * noiseAt(x, z, 5.0, 0xDEC0006u);
    auto const localY = static_cast<short>(std::clamp(c.y - mMinY, 0, 32767));
    auto const& biome = mChunk.getBiome({static_cast<uchar>(x), ::ChunkLocalHeight{localY}, static_cast<uchar>(z)});
    c.biomeHash = biome.mHash->getHash();
    auto const& name = biome.mHash->getString();
    c.kind = customBiome(name);
    c.biome = decorationHabitat(name, c.kind);
    float const fx = (x % 4) * 0.25f, fz = (z % 4) * 0.25f;
    for (int i = 0; i < 2; ++i) {
        for (int j = 0; j < 2; ++j) {
            float const w = (i ? fx : 1.0f - fx) * (j ? fz : 1.0f - fz);
            auto const& [climate, p, patch] = samples[(x / 4 + i) * 5 + z / 4 + j];
            c.patch.glade += w * patch.glade;
            c.patch.bloom += w * patch.bloom;
            c.patch.windfall += w * patch.windfall;
            c.patch.young += w * patch.young;
            c.patch.ancient += w * patch.ancient;
            c.patch.regrowth += w * patch.regrowth;
            c.patch.decline += w * patch.decline;
            c.climate.maritime += w * climate.maritime;
            c.climate.cold += w * climate.cold;
            c.climate.warm += w * climate.warm;
            c.climate.hotDry += w * climate.hotDry;
            c.climate.wet += w * climate.wet;
            c.probe.rain += w * p.rain;
            c.probe.pass += w * p.pass;
            c.probe.drownedForest += w * p.drownedForest;
            c.probe.duneCoast += w * p.duneCoast;
            c.probe.shorePlatform += w * p.shorePlatform;
            c.probe.marine.add(p.marine, w);
            c.probe.deposits.add(p.deposits, w);
            for (size_t k = 0; k < kLandformCount; ++k) c.probe.weights[k] += w * p.weights[k];
            c.probe.nonVanilla += w * p.nonVanilla;
            c.probe.cove += w * p.cove;
            c.probe.volcanic += w * p.volcanic;
            c.probe.crater += w * p.crater;
            c.probe.glacier += w * p.glacier;
            c.probe.crevasse += w * p.crevasse;
            c.probe.badlands += w * p.badlands;
            c.probe.moraine += w * p.moraine;
            c.probe.meadow += w * p.meadow;
            c.probe.bare += w * p.bare;
            c.probe.scrub += w * p.scrub;
            c.probe.talus += w * p.talus;
            c.probe.fracturedRock += w * p.fracturedRock;
            c.probe.foldRidge += w * p.foldRidge;
            c.probe.foldDip += w * p.foldDip;
        }
    }
    c.probe.dominant = dominantLandform(c.probe.weights);
    auto const env = surfaceEnvironment(mConfig.decoration, c.climate, c.probe.rain);
    c.climate = env.climate;
    c.lines = env.lines;
}

StrataColumn TerrainColumns::strataAt(int x, int z) const {
    StrataColumn s{};
    s.wx = mMinX + x;
    s.wz = mMinZ + z;
    s.seed = mSeed;
    auto const regions = sampleSoftVoronoi(s.wx, s.wz, mSeed ^ 0x57A7Au, 1400, 60);
    auto const strongest = std::max_element(regions.cells.begin(), regions.cells.begin() + regions.count,
        [](SoftCell const& a, SoftCell const& b) { return a.weight < b.weight; });
    uint32_t const h = strongest->hash;
    auto const& c = col(x, z);
    bool const dry = isDryBiome(c.biome) || c.probe.badlands > 0.35f || c.probe.dominant == Landform::Butte;
    bool const limestone = c.probe.dominant == Landform::Karst || (h & 3u) == 0;
    auto const& pool = dry ? mPal.strataDry : limestone ? mPal.strataStone : mPal.shale;
    if (pool.empty()) return s;
    for (size_t i = 0; i < s.rock.size(); ++i) {
        uint32_t const r = noise::rehash(h, static_cast<uint32_t>(i));
        int const thickness = r % 10 < 3 ? 1 + (r >> 8) % 2 : 4 + (r >> 12) % 6;
        s.period += thickness;
        s.rock[i] = pool[(r >> 16) % pool.size()];
        s.top[i] = static_cast<uint16_t>(s.period);
    }
    double const angle = 6.283185307 * noise::hashToUnit(noise::rehash(h, 99));
    double const dip = 0.02 + 0.10 * noise::hashToUnit(noise::rehash(h, 98));
    s.phase = dip * (s.wx * std::cos(angle) + s.wz * std::sin(angle))
            + 5.0 * noise::perlin2D(s.wx / 160.0, s.wz / 160.0, mSeed) - c.probe.foldDip;
    s.lens = (h & 1u) ? mPal.granite : mPal.diorite;
    return s;
}

// 用很宽的南北气候带模拟纬度；中线附近两侧的日照差逐渐消失。
float TerrainColumns::exposureAt(int x, int z) const {
    float const latitude = static_cast<float>(std::sin((mMinZ + z) / 14000.0));
    auto row = [&](int dz) { return col(x-1,z+dz).y + 2*col(x,z+dz).y + col(x+1,z+dz).y; };
    float const southSlope = 0.25f * (row(-1) - row(1));
    return latitude * southSlope / (1.0f + std::abs(southSlope)) - 0.4f * std::abs(latitude);
}

float TerrainColumns::snowLineAt(int x, int z) const {
    auto const& c = col(x, z);
    return c.lines.snow + 16 * exposureAt(x, z) + 9 * c.dither;
}

float TerrainColumns::rockLineAt(int x, int z) const {
    auto const& c = col(x, z);
    return std::min(c.lines.rock + 7 * exposureAt(x, z) + 7 * c.dither, snowLineAt(x, z) - 4);
}

float TerrainColumns::treeLineAt(int x, int z) const {
    auto const& c = col(x, z);
    float const timber = c.lines.trees + 5 * exposureAt(x, z) + 6 * c.dither - 8 * c.probe.pass;
    return std::min(timber, rockLineAt(x, z) - 4);
}

bool TerrainColumns::watersideAt(int x, int z) const {
    int const y = col(x, z).y;
    for (int dx = -1; dx <= 1; ++dx) {
        for (int dz = -1; dz <= 1; ++dz) {
            auto const& n = col(x + dx, z + dz);
            if (n.water && std::abs(n.waterY - y) <= 3) return true;
        }
    }
    return false;
}

[[nodiscard]] bool TerrainColumns::isSteepProvince(LandformSurfaceProbe const& probe) {
    if (probe.nonVanilla < 0.5f) {
        return false;
    }
    switch (probe.dominant) {
    case Landform::Alpine:
    case Landform::Karst:
    case Landform::Plateau:
    case Landform::Cuesta:
    case Landform::Folded:
    case Landform::Butte:
    case Landform::Volcano:
    case Landform::Rift:
        return true;
    default:
        return false;
    }
}

} // namespace terra_reshape::worldgen::decoration
