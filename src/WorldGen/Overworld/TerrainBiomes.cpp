#include "WorldGen/Overworld/TerrainBiomes.h"
#include "WorldGen/Overworld/TerrainBiome.h"
#include "WorldGen/Overworld/StructureTerrain.h"
#include "WorldGen/Overworld/SurfaceEcology.h"

#include "Config/ConfigManager.h"
#include "Core/Noise/Noise.h"
#include "WorldGen/Overworld/MacroTerrain.h"
#include "WorldGen/Overworld/CaveOverhaul.h"
#include "mod/Global.h"
#include "ll/api/memory/Hook.h"
#include "mc/world/level/ILevel.h"
#include "mc/world/level/biome/Biome.h"
#include "mc/world/level/biome/MobSpawnerData.h"
#include "mc/world/level/levelgen/v2/SpawnerData.h"
#include "mc/world/level/biome/BiomeHashType.h"
#include "mc/world/level/biome/GetBiomeOptions.h"
#include "mc/world/level/biome/TargetPoint.h"
#include "mc/world/level/biome/registry/BiomeRegistry.h"
#include "mc/world/level/biome/source/BiomeArea.h"
#include "mc/world/level/biome/source/BiomeSource.h"
#include "mc/world/level/chunk/LevelChunk.h"
#include "mc/world/level/dimension/Dimension.h"
#include "mc/world/level/levelgen/structure/BoundingBox.h"
#include "mc/world/level/levelgen/v1/OverworldGeneratorMultinoise.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <unordered_map>

namespace terra_reshape::worldgen {
namespace {

using Entry = ChunkLocalNoiseCache::CacheEntry;
using Volume = ChunkVolume::VolumeOf<Biome>;
using Snapshot = std::shared_ptr<Config const>;

bool hasBiomeStorage(Volume const& volume, size_t count) {
    auto const& sections = volume.mSubChunkVectors;
    return sections.size() >= count && std::ranges::all_of(sections, [](auto const& section) {
        return section.size() >= 16 * 16 * 16;
    });
}

using Kind = TerrainBiome;

// 复用当前行为包栈已解析的生物规则。共享旧生成表条目，新表随原版分类和权重复制。
// 目标群系已有该物种时尊重其现有规则，避免按相同物种重复加权。
void inheritSpawns(BiomeRegistry& registry) {
    auto add = [&](char const* mob, char const* source, std::initializer_list<Kind> targets) {
        auto* native = registry.lookupByName(std::string("minecraft:") + source);
        if (!native) return;
        auto matches = [mob](ActorDefinitionIdentifier const& id) {
            return id.mNamespace.get() == "minecraft" && id.mIdentifier.get() == mob;
        };
        for (Kind k : targets) {
            auto* dst = registry.lookupByName(std::string("terrareshape:") + biomeNames[static_cast<size_t>(k)]);
            if (!dst) continue;
            auto& entries = dst->mMobs.get();
            auto hasMob = [&](auto const& entry) { return entry && matches(entry->mIdentifier.get()); };
            if (std::ranges::none_of(entries, hasMob)) {
                for (auto const& entry : native->mMobs.get())
                    if (hasMob(entry)) entries.push_back(entry);
            }
            auto& pools = dst->mMobsMap.get();
            for (size_t i = 0; i < pools.size(); ++i) {
                auto& pool = pools[i];
                if (std::ranges::any_of(pool.mData, [&](auto const& item) { return matches(item.first.entity.get()); }))
                    continue;
                for (auto const& [entry, weight] : native->mMobsMap.get()[i].mData)
                    if (matches(entry.entity.get())) pool.push(entry, weight);
            }
        }
    };
    add("axolotl", "lush_caves", {Kind::KarstCavern});
    add("bee", "meadow", {Kind::VolcanicFoothills});
    add("fox", "taiga", {Kind::BrokenHills});
    add("frog", "swampland", {Kind::Tepui, Kind::DolineMeadow, Kind::RiftLake, Kind::CirqueTarn});
    add("goat", "snowy_slopes", {Kind::AlpineMeadow, Kind::Treeline, Kind::AlpineCrags, Kind::AlpineScree});
    add("horse", "plains", {Kind::Cuesta, Kind::DrumlinPasture, Kind::FoldedVale});
    add("magma_cube", "basalt_deltas", {Kind::Caldera});
    add("rabbit", "desert", {Kind::DrumlinPasture, Kind::BrokenHills, Kind::Plateau, Kind::StoneForest,
                             Kind::SaltFlat, Kind::Cuesta, Kind::SeaCliffs});
    add("salmon", "river", {Kind::CirqueTarn, Kind::MoraineLakes, Kind::Fjord, Kind::RiftLake, Kind::OxbowWetland});
    add("squid", "ocean", {Kind::RockyShore});
    add("turtle", "beach", {Kind::Atoll, Kind::VolcanicIsle, Kind::SaltMarsh, Kind::RockyShore});
}

struct World {
    OverworldGeneratorMultinoise& owner;
    OverworldNoises3d const& noises;
    uint64_t seed;
    short minY, maxY;
    float windX, windZ;
};

class TerrainSource;
std::mutex gMutex;
std::unordered_map<ChunkBlenderFactory const*, TerrainSource*> gSources;
std::atomic_uint64_t gSourceGeneration{};
std::atomic_bool gEnabled{};

void adjustClimate(Entry& entry, BiomeTerrain const& t) {
    float const rise = std::clamp(t.uplift / 100.0f, -1.0f, 1.0f);
    float const ice = std::clamp(std::max(t.glacier, t.fjord), 0.0f, 1.0f);
    float const ridge = std::max(rise, 0.0f);
    if (t.rain != 0) entry.humidity = std::clamp(entry.humidity + 0.38f * t.rain, -1.0f, 1.0f);
    if (rise == 0 && ice == 0) return;
    entry.temperature = std::clamp(entry.temperature - 0.48f * ridge - 0.26f * ice, -1.0f, 1.0f);
    entry.erosion = std::clamp(entry.erosion - 0.60f * rise, -1.0f, 1.0f);
    // 原版两侧的脊线位于 weirdness 的正负 2/3 附近。
    float const target = rise > 0 ? std::copysign(2.0f / 3.0f, entry.weirdness) : 0.0f;
    entry.weirdness = noise::lerp(entry.weirdness, target, std::abs(rise) * 0.8f);
}

struct Column {
    BiomeTerrain terrain;
    Entry climate;
    int x, z, height;
    float slope, downwind;
    float caveRegion;
    KarstArchColumn arch;
    std::optional<BreachSite> breach{};
    Kind surface{Kind::Original};
};

Kind classifySurface(Column const& c, Config const& cfg, World const& world);

Column columnAt(World const& world, Snapshot const& cfg, int qx, int qz, Entry const* cached = nullptr) {
    auto terrainAt = [&](int x, int z) { return probeBiomeTerrain(cfg, x, z, world.seed, world.noises); };
    auto t = terrainAt(qx, qz);
    auto entry = cached ? *cached : world.noises.computeNoiseValues({qx, qz});
    if (!cached) {
        entry.offset = t.offset;
        entry.factor = t.factor;
        adjustClimate(entry, t);
    }
    float dx = 0, dz = 0;
    if (t.mountain > 0.2f || t.province == Landform::Volcano || t.province == Landform::Plateau
        || t.river > 0 || t.fjord > 0.2f || t.glacier > 0.2f || t.pass > 0.65f
        || t.wonder == NaturalWonder::Mesa || t.wonder == NaturalWonder::Sinkholes
        || t.wonder == NaturalWonder::GlacierValley) {
        dx = 16.0f * (terrainAt(qx + 1, qz).offset - terrainAt(qx - 1, qz).offset);
        dz = 16.0f * (terrainAt(qx, qz + 1).offset - terrainAt(qx, qz - 1).offset);
    }
    int const x = qx * 4, z = qz * 4;
    float caveRegion = 0;
    KarstArchColumn arch{};
    if (t.karst > 0.32f && entry.humidity > 0) {
        auto sculpt = probeDensitySculpt(cfg, qx, qz, world.seed, world.noises);
        arch = KarstArchColumn::sample(x, z, sculpt, cfg->landforms.karstHeight);
        if (cfg->caves.enabled)
            caveRegion = noise::fbm2D(x / 320.0, z / 320.0, noise::deriveSeed(world.seed, 0xCAFE102ull), 3);
    }
    int const peak = mountainTopY(*cfg, entry.offset, t.mountain, world.maxY);
    int const height = peak >= 256 ? peak : estimatePreliminarySurfaceY(entry.offset, entry.factor, world.minY, world.maxY);
    Column column{t, entry, x, z, height, std::hypot(dx, dz), dx * world.windX + dz * world.windZ, caveRegion, arch};
    column.surface = classifySurface(column, *cfg, world);
    return column;
}

Kind classifyCave(Column const& c, int y, Config const& cfg, uint64_t seed) {
    auto const& t = c.terrain;
    float const wet = c.climate.humidity;
    int const depth = c.height - y;
    if (c.breach && y < c.breach->rimY - 10 && c.breach->opening(c.x, y, c.z) > 0.5f) return Kind::SunlitHall;
    if (y >= 64 && depth >= 8 && c.arch.erosionAt(y, static_cast<float>(depth), seed) > 0.5f)
        return wet > 0.25f ? Kind::Lush : Kind::Dripstone;
    if (depth > 24 && t.karst > 0.32f && wet > 0 && c.caveRegion > -0.10f && cfg.caves.enabled
        && cfg.caves.cavernStrength > 0 && y > std::clamp(cfg.caves.bedrockFloorY, -60, 0)
        && y < std::min(c.height - std::clamp(cfg.caves.surfaceShellBlocks, 4, 64), 52)
        && noise::fbm3D(c.x / 96.0, y / 44.0, c.z / 96.0, noise::deriveSeed(seed, 0xCAFE101ull), 3, 2.05f) > 0.18f) {
        return wet > 0.25f ? Kind::Lush : Kind::KarstCavern;
    }
    return Kind::Original;
}

Kind classifySurface(Column const& c, Config const& cfg, World const& world) {
    auto const& t = c.terrain;
    auto const province = t.province;
    float const altitude = 128.0f * (1.0f + t.offset);
    bool const gentle = c.slope < 0.6f;
    if (t.lakeShore) {
        switch (t.lakeKind) {
        case LakeKind::Cirque: return Kind::CirqueTarn;
        case LakeKind::Rift: return Kind::RiftLake;
        case LakeKind::Crater: return Kind::Caldera;
        case LakeKind::Salt: return Kind::SaltFlat;
        case LakeKind::Dammed: case LakeKind::Karst: case LakeKind::Basin:
            return Kind::MoraineLakes;
        default: break;
        }
    }
    if (t.wonder == NaturalWonder::DrownedForest && altitude < 68) return Kind::OxbowWetland;
    if (province == Landform::Rift && (t.waterY > 0 || altitude < 63)) return Kind::RiftLake;
    if (t.oxbow > 0.15f) return Kind::OxbowWetland;
    if (t.lagoon > 0.2f) return Kind::SaltMarsh;
    // 缓存列的 Entry 已经修正过温湿度，不能拿来再次计算雪线。只在实际需要垂直分带时读取原始气候。
    auto const bands = [&] {
        auto const raw = sampleProvinceClimate(world.noises, world.seed, c.x, c.z);
        return surfaceEnvironment(cfg.decoration, raw, t.rain).lines;
    };
    bool const foothill = province == Landform::Hills || province == Landform::Basin
                       || province == Landform::Cuesta || province == Landform::Folded;
    bool const rainBelt = foothill && std::abs(t.rain) > 0.40f && t.wonder == NaturalWonder::None;
    if (t.wonder == NaturalWonder::GlacierValley) {
        if (t.glacier > 0.24f) return Kind::Glacier;
        if (t.moraine > 0.4f) return Kind::MoraineLakes;
        if (altitude >= bands().snow) return Kind::AlpineCrags;
        return gentle ? Kind::AlpineMeadow : Kind::AlpineScree;
    }
    if (t.wonder == NaturalWonder::Mesa && altitude > 145 && gentle) return Kind::Tepui;
    if (t.wonder == NaturalWonder::Sinkholes && altitude < 84 && gentle) return Kind::DolineMeadow;
    if (t.pass > 0.65f && gentle && altitude > 95 && altitude < bands().snow) return Kind::AlpineMeadow;
    if (t.crater > 0.25f) return Kind::Caldera;
    if (t.volcanic > 0.58f && gentle) return Kind::LavaField;
    if ((t.glacier > 0.24f || t.subform == Subform::GlacialValley) && altitude >= bands().rock)
        return Kind::Glacier;
    if (t.badlands > 0.25f || (province == Landform::Plateau && t.subform == Subform::Badlands))
        return Kind::BadlandsGully;
    if (province == Landform::Basin && t.playa > 0.18f && c.climate.temperature > 0.2f && c.climate.humidity < 0)
        return Kind::SaltFlat;
    if (t.coastFeature > 0.1f) {
        switch (t.coastStyle) {
        case CoastStyle::Cliffs: if (altitude > 64) return Kind::SeaCliffs; break;
        case CoastStyle::Fjord: if (t.fjord > 0.4f) return Kind::Fjord; break;
        case CoastStyle::Atoll: return Kind::Atoll;
        case CoastStyle::TidalFlat: if (altitude >= 58) return Kind::SaltMarsh; break;
        case CoastStyle::Cay: if (altitude >= 62) return Kind::DuneCoast; break;
        case CoastStyle::Skerries: if (altitude >= 58) return Kind::RockyShore; break;
        case CoastStyle::TableIsland:
            if (altitude >= 70) return gentle ? Kind::Hills : Kind::SeaCliffs;
            if (altitude >= 60) return Kind::RockyShore;
            break;
        case CoastStyle::Dunes: return Kind::DuneCoast;
        case CoastStyle::Platform: return Kind::RockyShore;
        case CoastStyle::Stacks: if (altitude >= 55) return Kind::RockyShore; break;
        case CoastStyle::VolcanicIsland: if (altitude >= 63) return Kind::VolcanicIsle; break;
        case CoastStyle::Trench: return Kind::AbyssalTrench;
        default: break;
        }
    }
    if (gentle && (t.terrace > 0.25f || (altitude < 95 && t.river >= 0.2f && t.river <= 0.5f)))
        return Kind::Floodplain;
    // 只在前山和山麓的低坡替换植被带，保留河滩、盐湖和高处的垂直分带。
    if (rainBelt && t.pass < 0.35f && t.waterY <= 0 && t.river < 0.2f
        && altitude > 68 && altitude < bands().trees - 16 && c.slope < 0.85f) {
        if (t.rain > 0.40f && c.climate.humidity > 0.22f)
            return c.climate.temperature > 0.32f ? Kind::Jungle : Kind::Pine;
        if (t.rain < -0.40f && c.climate.humidity < -0.15f && c.climate.temperature > -0.12f)
            return c.climate.temperature > 0.24f ? Kind::InselbergSavanna : Kind::Plains;
    }
    if (t.waterY <= 0 && t.river < 0.5f && altitude > 63 && std::abs(t.rain) < 0.40f) {
        switch (t.plainBiome) {
        case PlainBiome::Grass: return Kind::Plains;
        case PlainBiome::Sunflower: return Kind::SunflowerPlains;
        case PlainBiome::Snow: return Kind::IcePlains;
        default: break;
        }
    }
    switch (province) {
    case Landform::Alpine:
    case Landform::Folded: {
        auto const lines = bands();
        if (altitude >= lines.snow || (altitude >= lines.rock && c.slope > 1.2f)) return Kind::AlpineCrags;
        if (altitude >= lines.trees) {
            if (gentle && (altitude < lines.rock || c.climate.temperature > -0.35f)) return Kind::AlpineMeadow;
            return Kind::AlpineScree;
        }
        if (altitude >= lines.trees - 16 && c.slope < 1.2f) return Kind::Treeline;
        if (province == Landform::Folded && gentle && t.foldDip < 0 && t.foldRidge < 0.27f) return Kind::FoldedVale;
        break;
    }
    case Landform::Hills:
    case Landform::Basin:
        if (t.subform == Subform::Moraine || t.moraine > 0.4f) return Kind::MoraineLakes;
        if (province == Landform::Hills && t.variant == 1) return Kind::BrokenHills;
        if (province == Landform::Hills && t.variant == 2) return Kind::DrumlinPasture;
        break;
    case Landform::Plateau: if (t.tepuiTop > 0.4f) return Kind::Tepui; break;
    case Landform::Karst:
        if (t.subform == Subform::Sinkholes && t.sinkholeFloor > 0.05f) return Kind::DolineMeadow;
        if (c.climate.humidity <= 0.12f) return Kind::StoneForest;
        break;
    case Landform::Volcano:
        if (gentle && t.volcanic < 0.3f && altitude < bands().rock - 25) return Kind::VolcanicFoothills;
        break;
    case Landform::Butte: if (t.variant == 1) return Kind::InselbergSavanna; break;
    default: break;
    }
    return Kind::Original;
}

Kind vanillaFallback(Column const& c, int y) {
    auto const& t = c.terrain;
    float const temp = c.climate.temperature, wet = c.climate.humidity;
    if (std::max(t.volcanic, t.crater) > 0.30f) return t.crater > 0.25f || t.volcanic > 0.58f ? Kind::Stony : Kind::Gravel;
    if (t.badlands > 0.25f || (t.plateau > 0.42f && temp > 0.22f && wet < -0.16f)) {
        if (t.gully > 0.20f) return Kind::Eroded;
        return c.height >= 96 && wet > -0.32f ? Kind::Wooded : Kind::Mesa;
    }
    if (t.glacier > 0.24f || t.fjord > 0.40f) {
        if (c.height <= 64 && (t.river > 0.22f || t.fjordCut > 5 || t.glacier > 0.24f) && temp < 0.05f) return Kind::IceRiver;
        if (c.height >= 50 && c.height <= 78 && c.slope > 0.25f) return Kind::Shore;
        if (c.height >= 62) return Kind::SnowTaiga;
    }
    if (t.karst > 0.35f && wet > 0.12f && temp > 0 && c.height < 116 && t.uplift < 25) {
        return wet > 0.42f ? Kind::Bamboo : Kind::Jungle;
    }
    if (t.basin > 0.36f && t.playa < 0.18f && wet > 0.10f && c.height <= std::max(72.0f, t.waterY + 4)
        && (c.height >= 55 || t.waterY > 0)) {
        return temp > 0.32f && (c.height <= 65 || t.river > 0.20f || t.waterY > 0) ? Kind::Mangrove : Kind::Swamp;
    }
    if (t.mountain < 0.25f || t.uplift < 8) return Kind::Original;
    int const altitude = std::min(y, c.height);
    if (altitude >= 136 && c.slope < 0.85f && c.downwind < -0.02f && temp < 0.12f) return Kind::SnowSlope;
    if (altitude >= 164 || (altitude >= 140 && c.slope > 0.85f)) {
        if (temp < -0.35f) return Kind::Frozen;
        return c.slope > 0.70f ? Kind::Jagged : Kind::Stony;
    }
    if (altitude >= 108) return temp < -0.08f ? Kind::Grove : Kind::Pine;
    return altitude >= 80 ? Kind::Meadow : Kind::Original;
}

// 仅在原版的无缓存群系查询中替换 TargetPoint。地貌评估内部的 noises.sample 始终读取原始气候。
struct Query {
    World const& world;
    Snapshot config;
    bool blend;
    std::optional<Column> last;
    std::optional<ChunkPos> blendChunk;
    bool blending{};

    bool keepBlended(int x, int z) {
        if (!blend) return false;
        ChunkPos cp{x >> 4, z >> 4};
        if (blendChunk != cp) {
            blendChunk = cp;
            blending = world.owner.chunkPosNeedsBlending(cp);
        }
        return blending;
    }

    Column const& column(int x, int z) {
        if (!last || (last->x >> 2) != (x >> 2) || (last->z >> 2) != (z >> 2)) {
            last = columnAt(world, config, x >> 2, z >> 2);
            last->breach = BreachSite::sample(config, last->x, last->z, world.seed, world.noises);
        }
        return *last;
    }
};
thread_local Query* gQuery = nullptr;

struct QueryScope {
    Query* previous;
    explicit QueryScope(Query* query) : previous(std::exchange(gQuery, query)) {}
    ~QueryScope() { gQuery = previous; }
};

// MS x64：104 字节的 TargetPoint 使用隐藏返回指针。后七项是搜索树实际读取的 TargetSpace。
struct ClimatePoint {
    std::array<int64_t, 6> values;
    std::array<int64_t, 7> space;
};
static_assert(sizeof(ClimatePoint) == sizeof(TargetPoint) && offsetof(ClimatePoint, space) == offsetof(TargetPoint, mTargetSpace));
LL_TYPE_INSTANCE_HOOK(ClimateSampleHook, ll::memory::HookPriority::Normal, OverworldNoises3d,
                      reinterpret_cast<uintptr_t>(ll::memory::toFuncPtr(&OverworldNoises3d::sample)), ClimatePoint, BlockPos pos) {
    auto* query = gQuery;
    if (!query || this != &query->world.noises) return origin(pos);
    QueryScope raw(nullptr);
    if (query->keepBlended(pos.x, pos.z)) return origin(pos);
    auto const& e = query->column(pos.x, pos.z).climate;
    auto quantize = [](float v) { return static_cast<int64_t>(static_cast<double>(v) * 10000.0); };
    ClimatePoint point{{quantize(e.temperature), quantize(e.humidity), quantize(e.continentalness),
                        quantize(e.erosion), quantize(1.0f - pos.y / 128.0f + e.offset), quantize(e.weirdness)}, {}};
    std::copy(point.values.begin(), point.values.end(), point.space.begin());
    return point;
}

class TerrainSource final : public BiomeSource {
public:
    std::unique_ptr<BiomeSource> inner;
    World world;
    ChunkBlenderFactory const* factory;

    TerrainSource(std::unique_ptr<BiomeSource> source, World w, BiomeRegistry const& registry, ChunkBlenderFactory const* f)
    : inner(std::move(source)), world(w), factory(f) {
        installMembershipSlots();
        std::string missing;
        auto lookup = [&](std::string const& id) {
            auto* biome = registry.lookupByName(id);
            if (!biome && id.starts_with("terrareshape:")) {
                if (!missing.empty()) missing += ", ";
                missing += id;
            }
            return biome;
        };
        for (size_t i = 0; i < biomeNames.size(); ++i) {
            std::string id = i < static_cast<size_t>(Kind::Hills) ? "minecraft:" : "terrareshape:";
            palette[i] = lookup(id + biomeNames[i]);
        }
        // 群系替身只供结构选址使用。深海、海滩保留各自的原版筛选条件。
        auto aliases = [&](char const* name, std::initializer_list<Kind> kinds) {
            auto* vanilla = lookup(std::string("minecraft:") + name);
            for (auto k : kinds) structureBiomes[static_cast<size_t>(k)] = vanilla;
        };
        aliases("plains", {Kind::Floodplain, Kind::DrumlinPasture, Kind::FoldedVale, Kind::Cuesta});
        aliases("savanna", {Kind::Plateau, Kind::InselbergSavanna});
        aliases("meadow", {Kind::AlpineMeadow});
        aliases("taiga", {Kind::Treeline, Kind::Folded, Kind::Alpine});
        aliases("forest", {Kind::Hills, Kind::BrokenHills});
        aliases("jungle", {Kind::Karst, Kind::Tepui, Kind::DolineMeadow});
        aliases("swampland", {Kind::Basin, Kind::OxbowWetland, Kind::SaltMarsh});
        aliases("deep_ocean", {Kind::AbyssalTrench});
        aliases("beach", {Kind::DuneCoast});
        aliases("stone_beach", {Kind::RockyShore});
        aliases("mesa", {Kind::Butte, Kind::BadlandsGully});
        aliases("frozen_peaks", {Kind::Glacier});
        aliases("jagged_peaks", {Kind::AlpineCrags});
        aliases("stony_peaks", {Kind::AlpineScree});
        if (!missing.empty()) logger.warn(tr("biomes.missing_provinces", missing));
        std::lock_guard lock(gMutex);
        gSources.emplace(factory, this);
        ++gSourceGeneration;
    }
    ~TerrainSource() override {
        std::lock_guard lock(gMutex);
        gSources.erase(factory);
        ++gSourceGeneration;
    }

    int loadedBiomes() const {
        return int(std::count_if(palette.begin() + static_cast<size_t>(Kind::Hills), palette.end(),
                                 [](auto* biome) { return biome != nullptr; }));
    }

    Snapshot activeConfig() const {
        if (!gEnabled.load(std::memory_order_acquire)) return {};
        auto cfg = ConfigManager::getInstance().snapshot();
        return cfg->enabled && cfg->overworld.enabled ? cfg : nullptr;
    }

    Volume getBiomeVolumeToFill(short height, BlockPos min, uint seed, ChunkLocalNoiseCache const* cache) const override {
        if (!cache) {
            auto local = world.owner.createNoiseCache(ChunkPos(min));
            return getBiomeVolumeToFill(height, min, seed, &local);
        }
        auto volume = inner->getBiomeVolumeToFill(height, min, seed, cache);
        auto cfg = activeConfig();
        if (cfg && hasBiomeStorage(volume, 1) && !world.owner.chunkPosNeedsBlending(ChunkPos(min)))
            overlay(cfg, min, static_cast<int>(volume.mSubChunkVectors.size()) * 16, *cache, [&](int x, int y, int z, Biome const* b) {
                volume.mSubChunkVectors[y >> 4][(x << 8) | (z << 4) | (y & 15)] = b;
            });
        return volume;
    }

    void fillBiomes(LevelChunk& chunk, ChunkLocalNoiseCache const* cache) const override {
        if (!cache) {
            auto local = world.owner.createNoiseCache(chunk.mPosition.get());
            return fillBiomes(chunk, &local);
        }
        auto cfg = activeConfig();
        if (!cfg || !chunk.mUse3DBiomeMaps || world.owner.chunkPosNeedsBlending(chunk.mPosition.get()))
            return inner->fillBiomes(chunk, cache);
        auto const min = chunk.mMin.get();
        auto const count = chunk.mDimension.getHeightInSubchunks();
        auto const height = static_cast<short>(count * 16);
        // 替换规则源没有 volume 接口，必须先执行其原始 fill 以保留资源包的替换结果。
        if (inner->getType() == BiomeSourceType::ReplacememtBiomeSource) {
            inner->fillBiomes(chunk, cache);
            overlay(cfg, min, height, *cache, [&](int x, int y, int z, Biome const* b) {
                chunk._setBiome(*b, {static_cast<uchar>(x), ChunkLocalHeight{static_cast<short>(y)}, static_cast<uchar>(z)}, false);
            });
            return;
        }
        // 无命中时走原版压缩填充，避免为每个普通区块展开 16×16×height 个指针。
        std::optional<Volume> volume;
        bool usable = false;
        overlay(cfg, min, height, *cache, [&](int x, int y, int z, Biome const* b) {
            if (!volume) {
                volume.emplace(inner->getBiomeVolumeToFill(height, min, chunk.mLevel.getSeed(), cache));
                usable = hasBiomeStorage(*volume, count);
            }
            if (!usable) return;
            volume->mSubChunkVectors[y >> 4][(x << 8) | (z << 4) | (y & 15)] = b;
        });
        if (usable) chunk.mBiomes->setBiomeFromVolume(*volume, count);
        else inner->fillBiomes(chunk, cache);
    }

    // 两种主世界源都继承原版 getBiomeAreaToFill 的空结果实现，保留其原生返回 ABI。

    BiomeArea getBiomeArea(BoundingBox const& box, uint scale) const override {
        return getBiomeArea(box, scale, {box.min, true});
    }

    BiomeArea getBiomeArea(BoundingBox const& box, uint scale, GetBiomeOptions const& opts) const override {
        Query q{world, activeConfig(), opts.mUseBlendingAttenuation};
        if (!q.config) return inner->getBiomeArea(box, scale, opts);
        auto area = [&] {
            QueryScope scope(&q);
            return inner->getBiomeArea(box, scale, opts);
        }();
        auto& biomes = area.mBiomes.get();
        for (size_t index = 0; index < biomes.size(); ++index) {
            auto const plane = index % area.mStrideX;
            int x = box.min.x + static_cast<int>(plane / area.mStrideY * scale);
            int y = box.min.y + static_cast<int>(plane % area.mStrideY * scale);
            int z = box.min.z + static_cast<int>(index / area.mStrideX * scale);
            if (q.keepBlended(x, z)) continue;
            if (auto* b = choose(q.column(x, z), y, *q.config, structureQueryActive())) biomes[index] = b;
        }
        return area;
    }

    Biome const* _getBiome(GetBiomeOptions const& opts) const override {
        if (!activeConfig()) return inner->_getBiome(opts);
        // 原版单点缓存不含配置版本。区域入口走同一个分类树，并按当次快照取值。
        auto const& p = opts.mBlockPos.get();
        auto area = getBiomeArea({p, p + BlockPos{1, 1, 1}}, 1, opts);
        return area.mBiomes->empty() ? inner->_getBiome(opts) : area.mBiomes->front();
    }

    bool containsOnly(int x, int y, int z, int r, gsl::span<BiomeIdType const> allowed) const override {
        if (!activeConfig()) return inner->containsOnly(x, y, z, r, allowed);
        int const lo = std::max<int>(y - r, world.minY), hi = std::min<int>(y + r, world.maxY);
        if (lo > hi) return true;
        for (int bx = x - r; bx <= x + r; bx += 4) {
            for (int bz = z - r; bz <= z + r; bz += 4) {
                auto column = sampleColumn(bx, bz, lo, hi);
                for (auto* b : column.mBiomes.get()) {
                    if (b && std::find(allowed.begin(), allowed.end(), b->mId.get()) == allowed.end()) return false;
                }
            }
        }
        return true;
    }

    bool collectBiomesInColumn(int x, int z, int minY, int maxY, std::vector<BiomeIdType>& out) const override {
        if (!activeConfig()) return inner->collectBiomesInColumn(x, z, minY, maxY, out);
        if (minY > maxY) return true;
        auto column = sampleColumn(x, z, minY, maxY);
        for (auto* b : column.mBiomes.get()) {
            if (!b) return false;
            if (std::find(out.begin(), out.end(), b->mId.get()) == out.end()) out.push_back(b->mId.get());
        }
        return true;
    }

    bool hasBiomeById(BiomeIdType id) const override {
        return hasNativeId(this, id.mValue);
    }
    bool hasBiomeByNameHash(BiomeHashType h) const override {
        return hasNativeHash(this, h.mValue);
    }
    BiomeSourceType const getType() const override { return inner->getType(); }

private:
    std::array<Biome const*, biomeNames.size()> palette{};
    std::array<Biome const*, biomeNames.size()> structureBiomes{};


    bool paletteContains(auto matches) const {
        return activeConfig() && std::ranges::any_of(palette, matches);
    }

    // BDS Win64 的槽 8/9 分别取 DX/RDX 中的值。SDK 的 NewType 有自定义复制构造，
    // clang-cl 据此生成间接传参。跨 BDS 边界时，入口和转发都要使用标量签名。
    static constexpr size_t idSlot = 8, hashSlot = 9, biomeSourceSlots = 12;
    using Slot = ll::memory::FuncPtr;
    static Slot const* vtable(BiomeSource const* source) {
        Slot const* table;
        std::memcpy(&table, static_cast<void const*>(source), sizeof(table));
        return table;
    }

    static bool hasNativeId(TerrainSource const* self, uint16_t id) {
        using HasId = bool (*)(BiomeSource const*, uint16_t);
        auto* source = self->inner.get();
        auto original = reinterpret_cast<HasId>(vtable(source)[idSlot]);
        return original(source, id) || self->paletteContains([id](auto b) {
            return b && b->mId->mValue == id;
        });
    }

    static bool hasNativeHash(TerrainSource const* self, uint64_t hash) {
        using HasHash = bool (*)(BiomeSource const*, uint64_t);
        auto* source = self->inner.get();
        auto original = reinterpret_cast<HasHash>(vtable(source)[hashSlot]);
        return original(source, hash) || self->paletteContains([hash](auto b) {
            return b && b->mHash->getHash() == hash;
        });
    }

    void installMembershipSlots() {
        // 仅包装器实例使用这张表。连同 MSVC RTTI 前缀一起保留其余槽位和析构入口。
        static auto const table = [this] {
            std::array<Slot, 1 + biomeSourceSlots> slots;
            std::copy_n(vtable(this) - 1, slots.size(), slots.begin());
            slots[1 + idSlot] = ll::memory::toFuncPtr(&hasNativeId);
            slots[1 + hashSlot] = ll::memory::toFuncPtr(&hasNativeHash);
            return slots;
        }();
        auto const* addressPoint = table.data() + 1;
        std::memcpy(static_cast<void*>(this), &addressPoint, sizeof(addressPoint));
    }

    BiomeArea sampleColumn(int x, int z, int lo, int hi) const {
        return getBiomeArea({{x, lo, z}, {x + 4, lo + ((hi - lo) / 4 + 1) * 4, z + 4}}, 4);
    }

    Biome const* choose(Column const& c, int y, Config const& cfg, bool structure = false) const {
        auto surfaceBiome = [&](size_t i) {
            if (structure && palette[i] && structureBiomes[i]) return structureBiomes[i];
            return palette[i];
        };
        y = (y >> 2) * 4;
        Kind cave = classifyCave(c, y, cfg, world.seed);
        if (cave != Kind::Original) {
            if (auto* b = palette[static_cast<size_t>(cave)]) return b;
            if (cave == Kind::SunlitHall) return palette[static_cast<size_t>(Kind::Lush)];
            if (cave == Kind::KarstCavern) return palette[static_cast<size_t>(Kind::Dripstone)];
        }
        if (c.height - y > 24) return nullptr;
        auto kind = c.surface;
        if (kind != Kind::Original) {
            if (auto* b = surfaceBiome(static_cast<size_t>(kind))) return b;
        }
        if (c.terrain.province != Landform::Vanilla) {
            static_assert(static_cast<size_t>(Kind::Rift) - static_cast<size_t>(Kind::Hills) + 2 == kLandformCount);
            auto const base = static_cast<size_t>(Kind::Hills) + static_cast<size_t>(c.terrain.province) - 1;
            if (auto* b = surfaceBiome(base)) return b;
        }
        if (kind == Kind::Original && c.terrain.province == Landform::Vanilla) return nullptr;
        auto fallback = vanillaFallback(c, y);
        return fallback == Kind::Original ? nullptr : palette[static_cast<size_t>(fallback)];
    }

    template <class Write>
    void overlay(Snapshot const& snapshot, BlockPos min, int height,
                 ChunkLocalNoiseCache const& cache, Write write) const {
        auto const first = cache.mFirstQuartPos.get();
        int const side = cache.mCellCountXZ;
        auto const& entries = cache.mNoiseCacheEntries.get();
        auto const breach = BreachSite::sample(snapshot, min.x, min.z, world.seed, world.noises);
        for (int x = 0; x < 16; x += 4) {
            for (int z = 0; z < 16; z += 4) {
                int const qx = (min.x + x) >> 2, qz = (min.z + z) >> 2;
                int const cx = qx - first.x, cz = qz - first.z;
                Entry const* entry = nullptr;
                if (cx >= 0 && cx < side && cz >= 0 && cz < side) {
                    auto const index = static_cast<size_t>(cx) * side + cz;
                    if (index < entries.size()) entry = &entries[index];
                }
                auto col = columnAt(world, snapshot, qx, qz, entry);
                col.breach = breach;
                for (int y = 0; y < height; y += 4) {
                    auto* b = choose(col, min.y + y, *snapshot);
                    if (!b) continue;
                    for (int dx = 0; dx < 4; ++dx)
                        for (int dz = 0; dz < 4; ++dz)
                            for (int dy = 0; dy < 4; ++dy) write(x + dx, y + dy, z + dz, b);
                }
            }
        }
    }
};

using CacheFn = ChunkLocalNoiseCache (*)(ChunkPos, OverworldNoises3d const&, ChunkBlender const*, ChunkBlenderFactory&);
LL_STATIC_HOOK(ClimateCacheHook, ll::memory::HookPriority::Normal,
               static_cast<CacheFn>(&OverworldGeneratorMultinoise::createNoiseCache), ChunkLocalNoiseCache,
               ChunkPos pos, OverworldNoises3d const& noises, ChunkBlender const* fixed, ChunkBlenderFactory& factory) {
    auto cache = origin(pos, noises, fixed, factory);
    if (fixed || !gEnabled.load(std::memory_order_acquire)) return cache;
    auto cfg = ConfigManager::getInstance().snapshot();
    if (!cfg->enabled || !cfg->overworld.enabled) return cache;
    auto world = [&]() -> std::optional<World> {
        std::lock_guard lock(gMutex);
        auto it = gSources.find(&factory);
        if (it == gSources.end()) return {};
        return it->second->world;
    }();
    if (!world) return cache;
    Query q{*world, cfg, true};
    auto const first = cache.mFirstQuartPos.get();
    int const side = cache.mCellCountXZ;
    if (side <= 0 || cache.mNoiseCacheEntries->size() < static_cast<size_t>(side) * side) return cache;
    for (int dx = 0; dx < cache.mCellCountXZ; ++dx) {
        for (int dz = 0; dz < cache.mCellCountXZ; ++dz) {
            int const x = first.x + dx, z = first.z + dz;
            if (q.keepBlended(x * 4, z * 4)) continue;
            auto& e = cache.mNoiseCacheEntries.get()[static_cast<size_t>(dx) * side + dz];
            adjustClimate(e, probeBiomeTerrain(cfg, x, z, world->seed, noises));
        }
    }
    return cache;
}

} // namespace

PlainBiome nativePlainAt(OverworldNoises3d const& noises, int x, int z, uint64_t seed) noexcept {
    // 生成和河网采样会多次经过同一个锚点。缓存原版查询结果，不缓存重塑后的群系。
    struct Anchor {
        OverworldNoises3d const* noises{};
        uint64_t seed{}, generation{};
        int x{}, z{};
        PlainBiome biome{};
    };
    thread_local std::array<Anchor, 16 * 16> anchors{};
    auto& anchor = anchors[((static_cast<unsigned>(x / kPlainAnchorSpacing) & 15u) << 4)
                           | (static_cast<unsigned>(z / kPlainAnchorSpacing) & 15u)];
    auto const generation = gSourceGeneration.load(std::memory_order_relaxed);
    if (anchor.noises == &noises && anchor.seed == seed && anchor.generation == generation
        && anchor.x == x && anchor.z == z) return anchor.biome;

    BiomeSource const* inner = nullptr;
    {
        std::lock_guard lock(gMutex);
        for (auto const& [factory, source] : gSources) {
            if (&source->world.noises == &noises && source->world.seed == seed) {
                inner = source->inner.get();
                break;
            }
        }
    }
    if (!inner) return PlainBiome::None;
    QueryScope raw(nullptr);
    auto const entry = noises.computeNoiseValues({x >> 2, z >> 2});
    BlockPos const pos{x, static_cast<int>(128 * (1 + entry.offset)) + 4, z};
    auto area = inner->getBiomeArea({pos, pos + BlockPos{1, 1, 1}}, 1, {pos, false});
    PlainBiome result{};
    if (!area.mBiomes->empty() && area.mBiomes->front()) {
        std::string_view name = area.mBiomes->front()->mHash->getString();
        if (name.starts_with("minecraft:")) name.remove_prefix(sizeof("minecraft:") - 1);
        if (name == "plains") result = PlainBiome::Grass;
        else if (name == "sunflower_plains") result = PlainBiome::Sunflower;
        else if (name == "ice_plains") result = PlainBiome::Snow;
    }
    anchor = {&noises, seed, generation, x, z, result};
    return result;
}

std::unique_ptr<BiomeSource> wrapTerrainBiomes(std::unique_ptr<BiomeSource> source, OverworldGeneratorMultinoise& owner,
    uint64_t seed, OverworldNoises3d const& noises, BiomeRegistry const& registry, DimensionHeightRange const& range) {
    if (!source || (source->getType() != BiomeSourceType::BiomeSource3d &&
                    source->getType() != BiomeSourceType::ReplacememtBiomeSource)) return source;
    float const angle = static_cast<float>(prevailingWindAngle(seed));
    World world{owner, noises, seed, range.mMin, range.mMax, std::cos(angle), std::sin(angle)};
    return std::make_unique<TerrainSource>(std::move(source), world, registry, owner.mChunkBlenderFactory.get());
}

BiomeStatus terrainBiomeStatus() {
    std::lock_guard lock(gMutex);
    BiomeStatus status{gEnabled.load(), 0, int(biomeNames.size()) - int(TerrainBiome::Hills)};
    if (!gSources.empty()) {
        status.loaded = status.total;
        for (auto const& [factory, source] : gSources)
            status.loaded = std::min(status.loaded, source->loadedBiomes());
    }
    return status;
}

void applyBiomeSpawns(BiomeRegistry& registry) { inheritSpawns(registry); }

bool enableTerrainBiomes() {
    if (!isOverworldMacroHookActive()) return false;
    registerStructureTerrain();
    if (ClimateSampleHook::hook() != 0) return false;
    if (ClimateCacheHook::hook() != 0) {
        ClimateSampleHook::unhook();
        return false;
    }
    gEnabled.store(true, std::memory_order_release);
    return true;
}
void disableTerrainBiomes() {
    unregisterStructureTerrain();
    if (!gEnabled.exchange(false, std::memory_order_acq_rel)) return;
    ClimateCacheHook::unhook();
    ClimateSampleHook::unhook();
}
bool restoreTerrainBiomeSources() {
    // 源可能已随维度销毁。只恢复仍在生成器中、由本模组直接包装的实例。
    std::vector<std::unique_ptr<BiomeSource>> retired;
    {
        std::lock_guard lock(gMutex);
        for (auto const& [factory, source] : gSources) {
            if (source->world.owner.mBiomeSource.get() != source) return false;
        }
        for (auto const& [factory, source] : gSources) {
            auto& owner = source->world.owner.mBiomeSource;
            retired.push_back(std::move(owner));
            owner = std::move(source->inner);
        }
    }
    return true;
}

} // namespace terra_reshape::worldgen
