#include "WorldGen/TerrainDecoration.h"

#include "Config/Config.h"
#include "Core/Noise/Noise.h"
#include "Core/WorldContext.h"
#include "WorldGen/Overworld/MacroTerrain.h"
#include "WorldGen/Overworld/CaveOverhaul.h"
#include "WorldGen/Overworld/Hydrology.h"
#include "WorldGen/Overworld/TerrainVolume.h"
#include "WorldGen/Overworld/TerrainBiome.h"
#include "WorldGen/Overworld/SurfaceEcology.h"
#include "WorldGen/Overworld/Strongholds.h"
#include "WorldGen/Overworld/Villages.h"
#include "mc/world/level/BlockVolumeTarget.h"
#include "mod/Global.h"
#include "ll/api/memory/Hook.h"
#include "mc/world/level/BlockSource.h"
#include "mc/world/level/IBlockWorldGenAPI.h"
#include "mc/world/level/ChunkBlockPos.h"
#include "mc/world/level/block/Block.h"
#include "mc/world/level/block/registry/BlockTypeRegistry.h"
#include "mc/world/level/biome/Biome.h"
#include "mc/world/level/chunk/LevelChunk.h"
#include "mc/world/level/chunk/ChunkViewSource.h"
#include "mc/world/level/levelgen/feature/helpers/tree_helper/TreeHelper.h"
#include "mc/world/level/levelgen/synth/OverworldNoises3d.h"
#include "mc/world/level/levelgen/v1/OverworldGeneratorMultinoise.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

namespace terra_reshape::worldgen {

namespace {

constexpr int   kSeaLevel    = 63;
constexpr int directions[][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}};

uint32_t placementRoll(int x, int z, uint64_t worldSeed, uint64_t biomeHash, uint32_t salt) {
    uint64_t value = static_cast<uint32_t>(x);
    value = (value << 32) | static_cast<uint32_t>(z);
    value ^= noise::splitMix64(worldSeed) + biomeHash + salt + 0x9E3779B97F4A7C15ull;
    value ^= value >> 30;
    value *= 0xBF58476D1CE4E5B9ull;
    value ^= value >> 27;
    value *= 0x94D049BB133111EBull;
    value ^= value >> 31;
    return static_cast<uint32_t>(value % 100);
}

bool containsAny(std::string_view value, std::initializer_list<std::string_view> words) {
    return std::ranges::any_of(words, [value](std::string_view word) { return value.find(word) != value.npos; });
}

// 装饰器按植被环境选树和地被；独立色板不应该让峰林失去丛林、丘陵失去林下植物。
using Kind = TerrainBiome;

std::string_view decorationHabitat(std::string_view biome, Kind kind) {
    switch (kind) {
    case Kind::Karst: case Kind::Tepui: case Kind::DolineMeadow: case Kind::VolcanicIsle: return "jungle";
    case Kind::Hills: return "forest_hills";
    case Kind::Alpine: case Kind::Folded: case Kind::MoraineLakes: return "taiga_forest";
    case Kind::Treeline: case Kind::Fjord: return "taiga";
    case Kind::Basin: case Kind::OxbowWetland: case Kind::SaltMarsh: return "swamp";
    case Kind::Butte: case Kind::BadlandsGully: return "mesa";
    case Kind::Plateau: case Kind::Rift: case Kind::InselbergSavanna: case Kind::StoneForest: return "savanna";
    case Kind::Cuesta: case Kind::FoldedVale: case Kind::Floodplain: case Kind::DrumlinPasture: return "plains";
    case Kind::AlpineMeadow: case Kind::SeaCliffs: case Kind::VolcanicFoothills: return "meadow";
    case Kind::DuneCoast: return "beach";
    default: return biome;
    }
}

bool barrenBiome(Kind kind) {
    return kind == Kind::Glacier || kind == Kind::AlpineCrags || kind == Kind::Caldera
        || kind == Kind::LavaField || kind == Kind::AbyssalTrench;
}

bool isRockyBiome(std::string_view biomeName) {
    return containsAny(biomeName, {"mountain", "hills", "peaks", "stony", "meadow", "grove", "windswept"});
}

// 原版本身就是高地的群系，地表已有雪/裸岩处理；地表材质表只修正被抬高的低地群系。
bool isHighlandBiome(std::string_view biomeName) {
    return containsAny(
        biomeName,
        {"peaks", "slopes", "grove", "meadow", "cherry", "mountain", "extreme_hills", "windswept", "stony"}
    );
}

bool isDryBiome(std::string_view biomeName) {
    return containsAny(biomeName, {"desert", "badlands", "mesa", "savanna"});
}

bool allowsGrass(std::string_view biomeName) {
    return !containsAny(
        biomeName,
        {"desert", "badlands", "mesa", "ocean", "beach", "frozen", "snow", "ice", "nether", "the_end", "mushroom"}
    );
}

bool isTreePart(std::string_view blockName) { return containsAny(blockName, {"leaves", "log"}); }

bool isLiquid(std::string_view blockName) { return containsAny(blockName, {"water", "lava"}); }

bool isLakeVegetation(std::string_view name) {
    if (!name.starts_with("minecraft:")) return false;
    name.remove_prefix(sizeof("minecraft:") - 1);
    static constexpr std::string_view plants[] = {
        "short_grass", "tallgrass", "tall_grass", "fern", "large_fern", "double_plant", "deadbush",
        "dandelion", "poppy", "blue_orchid", "allium", "azure_bluet", "oxeye_daisy", "cornflower",
        "lily_of_the_valley", "sunflower", "lilac", "rose_bush", "peony", "red_flower", "yellow_flower",
        "pink_petals", "wildflowers", "leaf_litter", "short_dry_grass", "bush", "firefly_bush", "moss_carpet"
    };
    return std::ranges::find(plants, name) != std::end(plants) || name.ends_with("_sapling") || name == "sapling"
        || name.ends_with("_tulip");
}

class BlockSet {
public:
    void add(::Block const* block) {
        if (block) {
            mTypes.push_back(&block->getBlockType());
        }
    }

    [[nodiscard]] bool contains(::Block const& block) const {
        return std::ranges::find(mTypes, &block.getBlockType()) != mTypes.end();
    }

private:
    std::vector<::BlockType const*> mTypes;
};

[[nodiscard]] ::Block const* findBlock(std::string_view name) {
    auto&               registry = ::BlockTypeRegistry::get();
    ::HashedString const hashed{name};
    if (!registry.lookupByName(hashed, false)) {
        return nullptr;
    }
    return &registry.getDefaultBlockState(hashed, false);
}

[[nodiscard]] std::vector<::Block const*> findBlocks(std::initializer_list<std::string_view> names) {
    std::vector<::Block const*> out;
    for (auto name : names) {
        if (auto const* block = findBlock(name)) {
            out.push_back(block);
        }
    }
    return out;
}

std::vector<::Block const*> flowerBedStates(std::string_view name) {
    std::vector<::Block const*> states;
    if (auto const* base = findBlock(name)) {
        for (int growth = 0; growth < 4; ++growth) {
            for (auto direction : {"north", "south", "east", "west"}) {
                auto state = ::Block::tryGetFromRegistry(::HashedString{name},
                    {{"growth", growth}, {"minecraft:cardinal_direction", std::string(direction)}});
                if (state) states.push_back(&*state);
            }
        }
        if (states.empty()) states.push_back(base);
    }
    return states;
}

enum class TreeKind { Oak, Birch, Spruce, Jungle, Acacia };
enum class TreeForm { Upright, Windswept, Spreading, Giant, Forked, Umbrella, Tiered, Shrub, Willow, Baobab };

struct TreeBlocks {
    ::Block const* log;
    ::Block const* leaves;
};

// 地表材质表用到的方块；查不到的方块（版本差异）自动跳过，对应规则退化或停用。
struct Palette {
    ::Block const* stone      = nullptr;
    ::Block const* grassBlock = nullptr;
    ::Block const* dirt       = nullptr;
    ::Block const* snow       = nullptr;
    ::Block const* ice        = nullptr;
    ::Block const* packedIce  = nullptr;
    ::Block const* blueIce    = nullptr;
    ::Block const* duneSand   = nullptr;
    ::Block const* gravel     = nullptr;
    ::Block const* clay       = nullptr;
    ::Block const* water      = nullptr;
    ::Block const* lava       = nullptr;
    ::Block const* magma      = nullptr;
    ::Block const* shortGrass = nullptr;
    ::Block const* fern = nullptr;
    ::Block const* reeds = nullptr;
    ::Block const* orchid = nullptr;
    std::vector<::Block const*> meadowFlowers, alpineFlowers;
    BlockSet plantSoil;
    BlockSet barrenTreeBase;
    TreeBlocks oak{}, birch{}, spruce{}, jungle{}, acacia{}, cherry{}, mangrove{};
    std::vector<::Block const*> petals, litter, wildflowers, mushrooms;
    ::Block const* mossCarpet{}, *dryGrass{}, *bush{}, *fireflyBush{};
    std::array<::Block const*, 4> wallVines{};
    ::Block const* azalea{}, *floweringAzalea{}, *berries{}, *deadBush{}, *smoothSandstone{}, *smoothStone{};
    ::Block const* bamboo{}, *cactus{}, *cactusFlower{}, *tallDryGrass{}, *bubbleDown{};
    ::Block const* dripstone{}, *sporeBlossom{}, *dripleaf{}, *lichen{}, *seagrass{}, *kelp{}, *pickle{}, *lily{};
    std::vector<::Block const*> corals;
    ::Block const* moss = nullptr;
    ::Block const* berryVine = nullptr;
    ::Block const* mud = nullptr;
    ::Block const* podzol = nullptr;
    ::Block const* coarseDirt = nullptr;
    ::Block const* calcite = nullptr;
    ::Block const* diorite = nullptr;
    ::Block const* mossyCobble = nullptr;
    ::Block const* cobble = nullptr;
    ::Block const* basalt{}, *obsidian{}, *ash{}, *saltCrust{}, *blackstone{};
    ::Block const* andesite{}, *deepslate{}, *sandstone{}, *redSandstone{};
    ::Block const* redSand{}, *hardenedClay{}, *terracotta{}, *granite{};

    std::vector<::Block const*> strataStone;
    std::vector<::Block const*> strataDry;
    std::vector<::Block const*> volcanic;
    std::vector<::Block const*> scree;
    std::array<::Block const*, 7> snowLayers{};
    ::Block const* tuff{}, *flowing{}, *air{};
    std::vector<::Block const*> shale;

    BlockSet ground; // 判定为自然地面（向下扫描到此为止）
    BlockSet soil;   // 表土：可被雪、碎石、火山岩覆盖
    BlockSet rock;   // 自然岩石：可被岩层条带替换
    BlockSet sand;
    BlockSet frozen;
};

[[nodiscard]] Palette buildPalette() {
    Palette p{};
    p.stone      = findBlock("minecraft:stone");
    p.grassBlock = findBlock("minecraft:grass_block");
    p.dirt       = findBlock("minecraft:dirt");
    p.snow       = findBlock("minecraft:snow");
    p.ice        = findBlock("minecraft:ice");
    p.packedIce  = findBlock("minecraft:packed_ice");
    p.blueIce    = findBlock("minecraft:blue_ice");
    p.duneSand   = findBlock("minecraft:sand");
    p.frozen.add(p.ice);
    p.frozen.add(p.packedIce);
    p.frozen.add(p.blueIce);
    p.gravel     = findBlock("minecraft:gravel");
    p.clay       = findBlock("minecraft:clay");
    p.water      = findBlock("minecraft:water");
    p.lava       = findBlock("minecraft:lava");
    p.magma      = findBlock("minecraft:magma");
    p.shortGrass = findBlock("minecraft:short_grass");
    p.fern = findBlock("minecraft:fern");
    p.reeds = findBlock("minecraft:reeds");
    p.orchid = findBlock("minecraft:blue_orchid");
    p.oak = {findBlock("minecraft:oak_log"), findBlock("minecraft:oak_leaves")};
    p.birch = {findBlock("minecraft:birch_log"), findBlock("minecraft:birch_leaves")};
    p.spruce = {findBlock("minecraft:spruce_log"), findBlock("minecraft:spruce_leaves")};
    p.jungle = {findBlock("minecraft:jungle_log"), findBlock("minecraft:jungle_leaves")};
    p.cherry = {findBlock("minecraft:cherry_log"), findBlock("minecraft:cherry_leaves")};
    p.mangrove = {findBlock("minecraft:mangrove_log"), findBlock("minecraft:mangrove_leaves")};
    p.acacia = {findBlock("minecraft:acacia_log"), findBlock("minecraft:acacia_leaves")};
    p.petals = flowerBedStates("minecraft:pink_petals");
    p.litter = flowerBedStates("minecraft:leaf_litter");
    p.wildflowers = flowerBedStates("minecraft:wildflowers");
    p.mushrooms = findBlocks({"minecraft:brown_mushroom", "minecraft:red_mushroom"});
    p.mossCarpet = findBlock("minecraft:moss_carpet");
    p.dryGrass = findBlock("minecraft:short_dry_grass");
    p.bush = findBlock("minecraft:bush");
    p.azalea = findBlock("minecraft:azalea");
    p.floweringAzalea = findBlock("minecraft:flowering_azalea");
    p.berries = findBlock("minecraft:sweet_berry_bush");
    p.deadBush = findBlock("minecraft:deadbush");
    p.bamboo = findBlock("minecraft:bamboo");
    p.cactus = findBlock("minecraft:cactus");
    p.cactusFlower = findBlock("minecraft:cactus_flower");
    p.tallDryGrass = findBlock("minecraft:tall_dry_grass");
    p.bubbleDown = ::Block::tryGetFromRegistry(::HashedString{"minecraft:bubble_column"}, {{"drag_down", true}}).as_ptr();
    p.dripstone = findBlock("minecraft:dripstone_block");
    p.sporeBlossom = findBlock("minecraft:spore_blossom");
    p.dripleaf = findBlock("minecraft:big_dripleaf");
    p.smoothSandstone = findBlock("minecraft:smooth_sandstone");
    p.smoothStone = findBlock("minecraft:smooth_stone");
    p.seagrass = findBlock("minecraft:seagrass");
    p.kelp = findBlock("minecraft:kelp");
    p.pickle = findBlock("minecraft:sea_pickle");
    p.lily = findBlock("minecraft:waterlily");
    p.lichen = ::Block::tryGetFromRegistry(::HashedString{"minecraft:glow_lichen"},
        {{"multi_face_direction_bits", 1}}).as_ptr();
    p.corals = findBlocks({"minecraft:tube_coral_block", "minecraft:brain_coral_block", "minecraft:fire_coral_block"});
    p.fireflyBush = findBlock("minecraft:firefly_bush");
    // 从岩壁朝藤蔓看，附着面分别朝东、西、南、北。
    constexpr int supportBits[] = {8, 2, 1, 4};
    for (int i = 0; i < 4; ++i) {
        auto vine = ::Block::tryGetFromRegistry(::HashedString{"minecraft:vine"}, {{"vine_direction_bits", supportBits[i]}});
        if (vine) p.wallVines[i] = &*vine;
    }
    p.meadowFlowers = findBlocks({"minecraft:dandelion", "minecraft:oxeye_daisy", "minecraft:cornflower", "minecraft:poppy"});
    p.alpineFlowers = findBlocks({"minecraft:cornflower", "minecraft:oxeye_daisy", "minecraft:azure_bluet", "minecraft:allium"});
    p.moss = findBlock("minecraft:moss_block");
    p.berryVine = findBlock("minecraft:cave_vines_head_with_berries");
    p.mud = findBlock("minecraft:mud");
    p.podzol = findBlock("minecraft:podzol");
    p.coarseDirt = findBlock("minecraft:coarse_dirt");
    for (auto* soil : {p.grassBlock, p.dirt, p.moss, p.podzol, p.coarseDirt, p.mud}) p.plantSoil.add(soil);
    p.calcite = findBlock("minecraft:calcite");
    p.diorite = findBlock("minecraft:diorite");
    p.mossyCobble = findBlock("minecraft:mossy_cobblestone");
    p.cobble = findBlock("minecraft:cobblestone");
    p.basalt = findBlock("minecraft:smooth_basalt");
    p.obsidian = findBlock("minecraft:obsidian");
    p.ash = findBlock("minecraft:gray_concrete_powder");
    p.saltCrust = findBlock("minecraft:white_terracotta");
    p.blackstone = findBlock("minecraft:blackstone");
    p.andesite = findBlock("minecraft:andesite");
    p.deepslate = findBlock("minecraft:deepslate");
    p.sandstone = findBlock("minecraft:sandstone");
    p.redSandstone = findBlock("minecraft:red_sandstone");
    p.redSand = findBlock("minecraft:red_sand");
    p.hardenedClay = findBlock("minecraft:hardened_clay");
    p.terracotta = findBlock("minecraft:orange_terracotta");
    p.granite = findBlock("minecraft:granite");
    if (!p.shortGrass) {
        p.shortGrass = findBlock("minecraft:tallgrass");
    }

    p.flowing = findBlock("minecraft:flowing_water");
    p.air = findBlock("minecraft:air");
    p.tuff = findBlock("minecraft:tuff");
    p.strataStone = findBlocks({"minecraft:stone", "minecraft:calcite", "minecraft:diorite", "minecraft:stone"});
    p.shale = findBlocks({"minecraft:tuff", "minecraft:deepslate", "minecraft:andesite", "minecraft:deepslate"});
    for (int layers = 1; layers <= 7; ++layers) {
        auto state = Block::tryGetFromRegistry(HashedString{"minecraft:snow_layer"}, {{"height", layers - 1}});
        p.snowLayers[layers - 1] = state.as_ptr();
    }
    p.strataDry = findBlocks(
        {"minecraft:hardened_clay",
         "minecraft:orange_terracotta",
         "minecraft:yellow_terracotta",
         "minecraft:hardened_clay",
         "minecraft:white_terracotta",
         "minecraft:red_terracotta",
         "minecraft:brown_terracotta",
         "minecraft:light_gray_terracotta"}
    );
    p.volcanic   = findBlocks({"minecraft:smooth_basalt", "minecraft:basalt", "minecraft:blackstone", "minecraft:tuff"});
    for (auto* layer : p.strataDry) p.rock.add(layer);
    p.scree      = findBlocks({"minecraft:gravel", "minecraft:cobblestone", "minecraft:andesite", "minecraft:gravel"});
    for (auto const* materials : {&p.strataStone, &p.shale, &p.strataDry, &p.volcanic, &p.scree}) {
        for (auto* block : *materials) p.barrenTreeBase.add(block);
    }
    for (auto* block : {p.deepslate, p.sandstone, p.redSandstone, p.obsidian, p.magma, p.mossyCobble,
                        p.ice, p.packedIce, p.blueIce}) p.barrenTreeBase.add(block);

    for (auto name :
         {"minecraft:grass_block",
          "minecraft:dirt",
          "minecraft:coarse_dirt",
          "minecraft:podzol",
          "minecraft:mycelium",
          "minecraft:mud",
          "minecraft:dirt_with_roots",
          "minecraft:moss_block",
          "minecraft:snow",
          "minecraft:gravel"}) {
        p.soil.add(findBlock(name));
    }
    for (auto name :
         {"minecraft:stone",
          "minecraft:andesite",
          "minecraft:diorite",
          "minecraft:granite",
          "minecraft:tuff",
          "minecraft:calcite",
          "minecraft:deepslate",
          "minecraft:sandstone",
          "minecraft:red_sandstone",
          "minecraft:clay"}) {
        p.rock.add(findBlock(name));
    }
    for (auto name : {"minecraft:sand", "minecraft:red_sand", "minecraft:sandstone", "minecraft:red_sandstone"}) {
        p.sand.add(findBlock(name));
    }
    for (auto name :
         {"minecraft:grass_block",
          "minecraft:dirt",
          "minecraft:coarse_dirt",
          "minecraft:podzol",
          "minecraft:mycelium",
          "minecraft:mud",
          "minecraft:dirt_with_roots",
          "minecraft:moss_block",
          "minecraft:snow",
          "minecraft:gravel",
          "minecraft:stone",
          "minecraft:andesite",
          "minecraft:diorite",
          "minecraft:granite",
          "minecraft:tuff",
          "minecraft:calcite",
          "minecraft:deepslate",
          "minecraft:sand",
          "minecraft:red_sand",
          "minecraft:sandstone",
          "minecraft:red_sandstone",
          "minecraft:clay",
          "minecraft:packed_ice",
          "minecraft:blue_ice",
          "minecraft:ice",
          "minecraft:hardened_clay",
          "minecraft:orange_terracotta",
          "minecraft:yellow_terracotta",
          "minecraft:white_terracotta",
          "minecraft:red_terracotta",
          "minecraft:brown_terracotta",
          "minecraft:light_gray_terracotta",
          "minecraft:smooth_basalt",
          "minecraft:basalt",
          "minecraft:blackstone"}) {
        p.ground.add(findBlock(name));
    }
    for (auto name : {"minecraft:magma", "minecraft:smooth_sandstone", "minecraft:dripstone_block",
                      "minecraft:sulfur", "minecraft:cinnabar", "minecraft:cobblestone", "minecraft:smooth_stone"}) {
        auto* block = findBlock(name);
        p.ground.add(block);
        p.rock.add(block);
    }
    return p;
}

[[nodiscard]] Palette const& palette() {
    static Palette const instance = buildPalette();
    return instance;
}

[[nodiscard]] ::Block const* pickFrom(std::vector<::Block const*> const& list, uint32_t h) {
    return list.empty() ? nullptr : list[h % list.size()];
}

// 与群系边界无关的连续斑块。只在共享的四格采样网上求噪声，树木与林下层共用插值结果。
struct HabitatPatch {
    float glade{}, bloom{}, windfall{};
};

HabitatPatch sampleHabitat(int x, int z, uint64_t seed) {
    auto field = [&](double scale, uint64_t salt) {
        return noise::perlin2D(x / scale, z / scale, noise::deriveSeed(seed, salt));
    };
    float const opening = field(109, 0xD3A0u) + 0.38f * field(34, 0xD3A1u);
    return {noise::smoothstep(0.16f, 0.42f, opening),
            noise::smoothstep(0.06f, 0.34f, field(54, 0xD3A2u)),
            noise::smoothstep(0.22f, 0.42f, field(82, 0xD3A3u))};
}

struct ColumnInfo {
    int              y      = 0;
    int              canopy = 0;
    bool             valid  = false; // 顶部为自然地面
    bool             liquid = false;
    bool             blocked = false;
    bool             shaded = false;
    bool             water = false;
    int              waterY{};
    float            dither{};
    ElevationBands   lines{};
    HabitatPatch     patch{};
    ProvinceClimate  climate{};
    std::string_view biome;
    Kind kind{Kind::Original};
    uint64_t         biomeHash = 0;
    LandformSurfaceProbe probe{};
};

struct StrataColumn {
    std::array<Block const*, 12> rock{};
    std::array<uint16_t, 12> top{};
    int period{};
    double phase{}, wx{}, wz{};
    uint64_t seed{};
    Block const* lens{};

    Block const* at(int y) const {
        if (!period) return nullptr;
        if (lens && noise::perlin3D(wx / 40.0, y / 8.0, wz / 40.0, seed) > 0.55f) return lens;
        int const level = static_cast<int>(std::floor(y + phase));
        int const k = (level % period + period) % period;
        return rock[std::upper_bound(top.begin(), top.end(), k) - top.begin()];
    }
};

struct SurfaceSample {
    ProvinceClimate climate{};
    LandformSurfaceProbe probe{};
    HabitatPatch patch{};
};

using SurfaceSamples = std::array<SurfaceSample, 25>;

std::shared_ptr<SurfaceSamples const> surfaceSamplesAt(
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
    std::lock_guard lock(entry.mutex);
    if (entry.config == config && entry.noises == noises && entry.seed == seed && entry.x == chunkX && entry.z == chunkZ) {
        return entry.samples;
    }

    auto samples = std::make_shared<SurfaceSamples>();
    bool const probeLandforms = config->overworld.enabled && (config->landforms.enabled || config->coast.enabled);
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
    entry.config = config;
    entry.noises = noises;
    entry.seed = seed;
    entry.x = chunkX;
    entry.z = chunkZ;
    entry.samples = std::move(samples);
    return entry.samples;
}

class TerrainColumns {
protected:
    TerrainColumns(::LevelChunk& chunk, uint64_t seed, OverworldNoises3d const* noises,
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

    ::LevelChunk&  mChunk;
    Palette const& mPal;
    uint64_t       mSeed;
    OverworldNoises3d const* mNoises;
    std::shared_ptr<Config const> mConfigPtr;
    Config const&  mConfig;
    int            mMinY;
    int            mMinX;
    int            mMinZ;
    int            mChunkX;
    int            mChunkZ;

    std::array<ColumnInfo, 18 * 18> mCols{};
    std::shared_ptr<SurfaceSamples const> mSurfaceSamples;

    [[nodiscard]] static int idx(int x, int z) { return (x + 1) * 18 + z + 1; }

    [[nodiscard]] ColumnInfo const& col(int x, int z) const {
        return mCols[idx(x, z)];
    }

    float sobelSlope(int x, int z) const {
        auto h = [&](int dx, int dz) { return static_cast<float>(col(x + dx, z + dz).y); };
        float const gx = (h(1,-1) + 2*h(1,0) + h(1,1) - h(-1,-1) - 2*h(-1,0) - h(-1,1)) / 8.0f;
        float const gz = (h(-1,1) + 2*h(0,1) + h(1,1) - h(-1,-1) - 2*h(0,-1) - h(1,-1)) / 8.0f;
        return std::hypot(gx, gz);
    }

    float curvature(int x, int z) const {
        return (4.0f * col(x, z).y - col(x-1, z).y - col(x+1, z).y - col(x, z-1).y - col(x, z+1).y) / 4.0f;
    }

    int lowestNeighbor(int x, int z) const {
        return std::min({col(x-1, z).y, col(x+1, z).y, col(x, z-1).y, col(x, z+1).y});
    }

    [[nodiscard]] float noiseAt(int x, int z, double scale, uint64_t salt) const {
        return noise::perlin2D((mMinX + x) / scale, (mMinZ + z) / scale, noise::deriveSeed(mSeed, salt));
    }

    [[nodiscard]] uint32_t hashAt(int x, int y, int z, uint64_t salt) const {
        return noise::rehash(noise::cellHash2D(mMinX + x, mMinZ + z, noise::deriveSeed(mSeed, salt)), static_cast<uint32_t>(y));
    }

    StrataColumn strataAt(int x, int z) const {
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

    template <class ScanGround>
    void sampleColumns(ScanGround scanGround) {
        mSurfaceSamples = surfaceSamplesAt(mConfigPtr, mNoises, mSeed, mChunkX, mChunkZ);
        auto const& samples = *mSurfaceSamples;
        for (int x = 0; x < 16; ++x) {
            for (int z = 0; z < 16; ++z) {
                ColumnInfo& c = mCols[idx(x, z)];
                scanGround(x, z, c);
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
                        c.climate.maritime += w * climate.maritime;
                        c.climate.cold += w * climate.cold;
                        c.climate.hotDry += w * climate.hotDry;
                        c.climate.wet += w * climate.wet;
                        c.probe.rain += w * p.rain;
                        c.probe.pass += w * p.pass;
                        c.probe.drownedForest += w * p.drownedForest;
                        c.probe.duneCoast += w * p.duneCoast;
                        c.probe.shorePlatform += w * p.shorePlatform;
                        c.probe.deposits.add(p.deposits, w);
                        for (size_t k = 0; k < kLandformCount; ++k) c.probe.weights[k] += w * p.weights[k];
                        c.probe.nonVanilla += w * p.nonVanilla;
                        c.probe.cove += w * p.cove;
                        c.probe.volcanic += w * p.volcanic;
                        c.probe.crater += w * p.crater;
                        c.probe.glacier += w * p.glacier;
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
        }
    }

    // 用很宽的南北气候带模拟纬度；中线附近两侧的日照差逐渐消失。
    float exposureAt(int x, int z) const {
        float const latitude = static_cast<float>(std::sin((mMinZ + z) / 14000.0));
        float const southSlope = static_cast<float>(col(x, z - 1).y - col(x, z + 1).y);
        return latitude * southSlope / (1.0f + std::abs(southSlope)) - 0.4f * std::abs(latitude);
    }

    float snowLineAt(int x, int z) const {
        auto const& c = col(x, z);
        return c.lines.snow + 10 * exposureAt(x, z) + 9 * c.dither;
    }

    float rockLineAt(int x, int z) const {
        auto const& c = col(x, z);
        return std::min(c.lines.rock + 7 * exposureAt(x, z) + 7 * c.dither, snowLineAt(x, z) - 4);
    }

    float treeLineAt(int x, int z) const {
        auto const& c = col(x, z);
        float const timber = c.lines.trees + 5 * exposureAt(x, z) + 6 * c.dither - 8 * c.probe.pass;
        return std::min(timber, rockLineAt(x, z) - 4);
    }

    bool watersideAt(int x, int z) const {
        int const y = col(x, z).y;
        for (int dx = -1; dx <= 1; ++dx) {
            for (int dz = -1; dz <= 1; ++dz) {
                auto const& n = col(x + dx, z + dz);
                if (n.water && std::abs(n.waterY - y) <= 3) return true;
            }
        }
        return false;
    }

    [[nodiscard]] static bool isSteepProvince(LandformSurfaceProbe const& probe) {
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

};

class SurfacePainter : private TerrainColumns {
public:
    SurfacePainter(LevelChunk& chunk, TerrainVolume const& volume, core::GeneratorBinding binding,
                   std::shared_ptr<Config const> const& config, bool paintRiverBars)
    : TerrainColumns(chunk, binding.seed, binding.noises, config), mVolume(volume) {
        if (paintRiverBars && mNoises) {
            for (int i = 0; i < 5; ++i)
                for (int j = 0; j < 5; ++j)
                    mPointBars[i][j] = riverStageAt(config, *mNoises, mMinX + 4 * i, mMinZ + 4 * j, mSeed).pointBar;
        }
    }

    void run() {
        if (!mPal.air) return;
        sampleColumns([&](int x, int z, ColumnInfo& c) {
            c.canopy = mVolume.top(x, z, mPal.air);
            c.y = c.canopy;
            if (c.y < mVolume.bottom) return;
            auto const* top = &blockAt(x, c.y, z);
            c.water = top == mPal.water || top->getTypeName() == "minecraft:flowing_water";
            c.waterY = c.y;
            c.liquid = c.water || top == mPal.lava;
            while (c.y > mVolume.bottom && (isSnowLayer(x, c.y, z) ||
                   (c.water && (mVolume.at(x, c.y, z) == mPal.water || mVolume.at(x, c.y, z) == mPal.flowing)))) --c.y;
            c.valid = mPal.ground.contains(blockAt(x, c.y, z));
        });
        // 以边界上的实测高度为锚点，边界两侧共用世界坐标下的塑形高差。
        for (int x = -1; x <= 16; ++x) {
            for (int z = -1; z <= 16; ++z) {
                int const cx = std::clamp(x, 0, 15), cz = std::clamp(z, 0, 15);
                if (cx == x && cz == z) continue;
                auto& edge = mCols[idx(x, z)];
                edge = col(cx, cz);
                if (mNoises) edge.y += static_cast<int>(std::lround(shapedY(x, z) - shapedY(cx, cz)));
            }
        }
        carveExposedCliffs();
        for (int x = 0; x < 16; ++x)
            for (int z = 0; z < 16; ++z) decorateColumn(x, z);
    }

private:
    TerrainVolume const& mVolume;
    std::array<std::array<float, 5>, 5> mPointBars{};
    Block const& blockAt(int x, int y, int z) const { return *mVolume.at(x, y, z); }
    bool isSnowLayer(int x, int y, int z) const {
        return mPal.snowLayers[0] && &blockAt(x, y, z).getBlockType() == &mPal.snowLayers[0]->getBlockType();
    }
    void set(int x, int y, int z, Block const& block) { mVolume.at(x, y, z) = &block; }

    void carveExposedCliffs() {
        for (int x = 0; x < 16; ++x) {
            for (int z = 0; z < 16; ++z) {
                auto const& c = col(x, z);
                if (!c.valid || c.liquid) continue;
                int low = c.y;
                for (auto const& d : directions) {
                    auto const& neighbor = col(x + d[0], z + d[1]);
                    low = std::min(low, neighbor.water ? neighbor.waterY : neighbor.y);
                }
                if (c.y - low < 4) continue;
                double const wx = mMinX + x, wz = mMinZ + z;
                for (int y = std::max(mVolume.bottom, low + 1); y < c.y - 1; ++y) {
                    if (!mPal.rock.contains(blockAt(x, y, z))) continue;
                    float const n = noise::perlin3D(wx / 6.0, y / 3.0, wz / 6.0, mSeed)
                                  + 0.5f * noise::perlin3D(wx / 2.5, y / 1.5, wz / 2.5, mSeed ^ 1);
                    // 破碎区的节理沿岩面跨数格延伸，再以逐块噪声打掉棱角，不把整层挖空。
                    float const joint = c.probe.fracturedRock * noise::smoothstep(0.50f, 0.90f,
                        static_cast<float>(std::cos(y * 0.74 + wx * 0.18 + wz * 0.11)));
                    if (n > 0.45f - 0.24f * joint) set(x, y, z, *mPal.air);
                }
            }
        }
    }

    float shapedY(int x, int z) const {
        int const wx = mMinX + x, wz = mMinZ + z;
        int const qx = wx >> 2, qz = wz >> 2;
        float const fx = (wx & 3) * 0.25f, fz = (wz & 3) * 0.25f;
        auto at = [&](int dx, int dz) {
            return 128.0f * (1.0f + probeBiomeTerrain(mConfigPtr, qx + dx, qz + dz, mSeed, *mNoises).offset);
        };
        return noise::lerp(noise::lerp(at(0, 0), at(1, 0), fx), noise::lerp(at(0, 1), at(1, 1), fx), fz);
    }

    void paint(int x, int y, int z, int depth, Block const* block, std::initializer_list<BlockSet const*> allowed) {
        if (!block) return;
        for (int yy = y; yy > y - depth && yy >= mVolume.bottom; --yy) {
            if (std::ranges::any_of(allowed, [&](BlockSet const* set) { return set->contains(blockAt(x, yy, z)); }))
                mVolume.at(x, yy, z) = block;
        }
    }

    void paintStrata(int x, int z, int top, int bottom) {
        auto const strata = strataAt(x, z);
        for (int yy = top; yy >= bottom; --yy) {
            auto const& current = blockAt(x, yy, z);
            if (!mPal.rock.contains(current) && !mPal.soil.contains(current) && !mPal.sand.contains(current)) continue;
            if (auto layer = strata.at(yy)) set(x, yy, z, *layer);
        }
    }

    bool paintBiomeSurface(int x, int z, float slope, float patch) {
        auto const& c = col(x, z);
        auto const y = c.y;
        auto const& p = mPal;
        Block const* cap = nullptr;
        bool pool = false;
        auto const& sediment = c.probe.deposits;
        if (!c.liquid && mConfig.decoration.volcanicSurface && c.probe.crater < 0.1f
            && sediment.ash > 0.46f + 0.40f * patch && sediment.lavaFlow < 0.24f
            && (c.kind == Kind::VolcanicFoothills || c.kind == Kind::LavaField || c.kind == Kind::Original)) {
            auto const* ash = slope < 1.2f && patch > -0.13f && p.ash ? p.ash : p.tuff;
            paint(x, y, z, 2, ash, {&p.soil, &p.rock, &p.sand});
            return true;
        }
        bool const alpine = c.kind == Kind::AlpineMeadow || c.kind == Kind::AlpineScree
                         || c.kind == Kind::AlpineCrags || c.kind == Kind::Treeline;
        if (alpine && !c.liquid && slope < 1.5f && y + 1 < mVolume.end && blockAt(x, y + 1, z).isAir()) {
            // 阴坡凹地先积雪；接近雪线先出现残雪斑，越过雪线后才连片增厚。
            float const drift = y - snowLineAt(x, z) - 15 * patch - 3 * exposureAt(x, z);
            if (drift > -4) {
                int const layer = std::clamp(static_cast<int>((drift + 4) / 3), 0, 6);
                if (auto* snow = p.snowLayers[layer]) set(x, y + 1, z, *snow);
            }
        }
        switch (c.kind) {
        case Kind::AlpineMeadow:
            cap = y > rockLineAt(x, z) + 12 * patch && slope > 0.55f ? p.gravel : p.grassBlock;
            pool = !c.liquid && y < snowLineAt(x, z) - 16 && (c.probe.deposits.braid > 0.25f
                || (slope < 0.4f && std::abs(noiseAt(x, z, 70, 0xD395u)) < 0.018f));
            break;
        case Kind::Treeline:
            cap = slope > 2 ? p.andesite : y >= treeLineAt(x, z) + 8 * patch ? p.grassBlock
                : patch > 0 ? p.podzol : p.coarseDirt;
            break;
        case Kind::AlpineScree:
            if (curvature(x, z) < -1 && patch < -0.18f) cap = p.moss;
            break; // 其余位置保留行为包的碎石渐变。
        case Kind::AlpineCrags:
            cap = (y + static_cast<int>(patch * 9)) % 11 < 2 ? p.calcite : p.stone;
            break;
        case Kind::Glacier:
            cap = patch < -0.23f ? p.blueIce : p.packedIce;
            if (!c.liquid && patch > -0.05f && p.snowLayers[1] && y + 1 < mVolume.end && blockAt(x, y + 1, z).isAir())
                set(x, y + 1, z, *p.snowLayers[1]);
            break;
        case Kind::Alpine:
            if (c.probe.glacier > 0.06f && c.probe.glacier < 0.24f && slope < 1.2f) {
                cap = patch > 0.1f ? p.cobble : p.gravel;
                pool = patch < -0.28f;
                break;
            }
            return false;
        case Kind::CirqueTarn: cap = c.water && patch < 0 ? p.clay : p.gravel; break;
        case Kind::FoldedVale: case Kind::Floodplain:
            cap = c.water ? p.clay : p.grassBlock;
            if (!c.water) paint(x, y - 1, z, 2, patch > 0 ? p.duneSand : p.clay, {&p.soil, &p.rock});
            break;
        case Kind::DrumlinPasture: cap = p.grassBlock; pool = patch < -0.4f; break;
        case Kind::BrokenHills:
            cap = slope > 1.2f ? p.andesite : (patch < 0.1f && c.probe.meadow < 0.5f ? p.coarseDirt : p.grassBlock);
            break;
        case Kind::Tepui: cap = patch > 0.05f ? p.grassBlock : p.moss; pool = patch < -0.30f; break;
        case Kind::BadlandsGully:
            if (!c.liquid && sediment.wash > 0.18f) {
                cap = patch < 0 ? p.gravel : p.redSand;
            } else if (mConfig.decoration.strataBands && c.probe.talus > 0.12f && slope > 1) {
                paintStrata(x, z, y, std::max(mVolume.bottom, lowestNeighbor(x, z) + 1));
            }
            break;
        case Kind::Butte: return true;
        case Kind::DolineMeadow:
            cap = slope > 2 ? p.stone : patch < -0.12f ? p.clay : p.moss;
            pool = patch < -0.26f; break;
        case Kind::StoneForest: cap = slope > 1.2f || patch > 0.17f ? p.stone : patch < 0 ? p.grassBlock : p.coarseDirt; break;
        case Kind::SaltFlat: {
            auto const cells = noise::worley2D((mMinX + x) / 7.0, (mMinZ + z) / 7.0, mSeed);
            cap = cells.edge() < 0.1f ? p.smoothSandstone : p.calcite;
            if (c.probe.deposits.playa < 0.25f) cap = p.coarseDirt;
            pool = patch < -0.38f;
            break;
        }
        case Kind::MoraineLakes: cap = c.water || slope > 1.0f ? (patch < 0 ? p.gravel : p.cobble) : p.grassBlock; break;
        case Kind::Caldera:
            if (mConfig.decoration.volcanicSurface && c.probe.crater > 0.55f && lowestNeighbor(x,z) >= y && p.lava)
                set(x,y,z,*p.lava);
            return true;
        case Kind::VolcanicFoothills:
            cap = c.probe.deposits.lavaFlow > 0.26f ? p.basalt : p.grassBlock;
            if (cap == p.grassBlock) paint(x, y - 1, z, 4, p.dirt, {&p.rock, &p.soil});
            break;
        case Kind::LavaField: {
            auto const seam = noiseAt(x, z, 52.0, 0xD391u);
            auto const flow = std::sin((mMinX + x) * 0.24 + 6 * seam + (mMinZ + z) * 0.08);
            cap = flow > 0.95 ? p.magma : flow < -0.2 ? p.blackstone : p.basalt;
            // 浅层熔岩管沿同一条曲线穿过区块；局部薄顶塌开成天窗。
            if (mConfig.caves.enabled && std::abs(seam) < 0.055f && y > mVolume.bottom + 8) {
                int const roof = patch < -0.23f ? 0 : 3;
                for (int dy = 6; dy >= roof; --dy)
                    if (p.ground.contains(blockAt(x, y - dy, z))) set(x, y - dy, z, *p.air);
                if (roof == 0) return true;
            }
            break;
        }
        case Kind::InselbergSavanna: cap = slope > 1 ? (patch < 0 ? p.granite : p.smoothStone) : p.grassBlock; break;
        case Kind::RiftLake:
            cap = c.water && patch < -0.32f ? p.magma : slope > 1.2f ? p.stone : patch > 0 ? p.duneSand : p.coarseDirt;
            if (cap == p.magma && c.water && p.bubbleDown) {
                for (int by = y + 1; by <= c.waterY && &blockAt(x, by, z) == p.water; ++by)
                    set(x, by, z, *p.bubbleDown);
            }
            pool = patch < -0.35f; break;
        case Kind::SeaCliffs: cap = slope < 1.2f ? p.grassBlock : (patch < -.18f ? p.calcite : p.tuff); break;
        case Kind::Fjord: cap = slope > 1.2f ? p.stone : y < 66 ? p.gravel : p.podzol; break;
        case Kind::DuneCoast: cap = patch < -0.26f && y < 67 ? p.coarseDirt : p.duneSand; pool = y < 65 && patch < -.35f; break;
        case Kind::SaltMarsh: case Kind::OxbowWetland: cap = c.water ? p.clay : patch > 0.1f ? p.grassBlock : p.mud; break;
        case Kind::RockyShore: cap = patch < 0 ? p.stone : p.andesite; pool = y < 67 && patch < -0.12f; break;
        case Kind::Atoll: cap = c.water && c.waterY - y < 12 && patch > 0.13f
                ? pickFrom(p.corals, hashAt(x, y, z, 0xD392u)) : p.duneSand; break;
        case Kind::VolcanicIsle: cap = y < 69 ? (y <= 65 && patch > .30f ? p.obsidian : patch < -.1f ? p.basalt : p.gravel)
                : y > 92 ? (patch < 0 ? p.tuff : p.basalt) : p.grassBlock; break;
        case Kind::AbyssalTrench:
            cap = slope > 1.2f ? p.deepslate : patch < 0 ? p.clay : p.gravel;

            break;
        default: return false;
        }
        if (pool && !c.liquid && lowestNeighbor(x, z) >= y && mPal.water && slope < 0.8f) {
            set(x, y, z, *p.water);
        } else if (cap) {
            paint(x, y, z, 1, cap, {&p.ground});
        }
        return true;
    }

    void decorateCavernFloor(int x, int z, int surfaceY) {
        auto const& p = mPal;
        if (!mConfig.caves.enabled || !p.water || !p.clay) return;
        auto const& c = col(x, z);
        if (c.probe.weights[static_cast<size_t>(Landform::Karst)] < 0.25f) return;
        int const lo = std::max(mVolume.bottom + 2, mConfig.caves.bedrockFloorY + 1);
        int const hi = std::min({surfaceY - 24, 51, mVolume.end - 2});
        float const channel = noiseAt(x, z, 48, 0xD39Bu);
        auto const cluster = noiseAt(x, z, 12, 0xD39Cu);
        for (int y = lo; y <= hi; ++y) {
            if (!p.rock.contains(blockAt(x, y, z))) continue;
            bool const floor = blockAt(x, y + 1, z).isAir();
            if (!floor && !blockAt(x, y - 1, z).isAir()) continue;
            int const airY = floor ? y + 1 : y - 1;
            auto const& biome = mChunk.getBiome({static_cast<uchar>(x),
                ::ChunkLocalHeight{static_cast<short>(airY - mMinY)}, static_cast<uchar>(z)});
            if (customBiome(biome.mHash->getString()) != Kind::KarstCavern) continue;
            uint32_t const roll = hashAt(x, y, z, 0xD39Du);
            if (floor && std::abs(channel) < 0.08f && p.rock.contains(blockAt(x, y - 1, z))) {
                bool const dam = (y + static_cast<int>(cluster * 12)) % 7 == 0;
                set(x, y - 1, z, *p.clay);
                set(x, y, z, dam && p.calcite ? *p.calcite : *p.water);
            } else if (cluster > 0.24f && p.dripstone) {
                int const step = floor ? 1 : -1;
                int const length = 1 + static_cast<int>((cluster - 0.24f) * 13);
                int placed = 0;
                for (int i = 1; i <= length; ++i) {
                    int const tip = y + step * i;
                    if (tip <= mVolume.bottom || tip >= mVolume.end || !blockAt(x, tip, z).isAir()) break;
                    set(x, tip, z, *p.dripstone);
                    ++placed;
                }
                y += placed;
            } else if (!floor && roll % 41 == 0 && p.berryVine) {
                set(x, airY, z, *p.berryVine);
            } else if (floor && roll % 29 == 0 && p.lichen) {
                set(x, airY, z, *p.lichen);
            }
        }
    }

    void decorateColumn(int x, int z) {
        auto const& dcfg = mConfig.decoration;
        ColumnInfo const& c = mCols[idx(x, z)];
        if (!c.valid) {
            return;
        }
        int const y      = c.y;
        int const minNeighbor = lowestNeighbor(x, z);
        int const drop = y - minNeighbor;
        float const slope = sobelSlope(x, z);
        float const k = curvature(x, z);
        float const altitude = y + 6.0f * c.dither;

        auto const& ground   = blockAt(x, y, z);
        bool const  isSnow   = mPal.snow && &ground.getBlockType() == &mPal.snow->getBlockType();
        bool const  isSoil   = mPal.soil.contains(ground) && !isSnow;
        bool const  isSand   = mPal.sand.contains(ground);
        auto const& probe    = c.probe;
        bool const  dry      = isDryBiome(c.biome);
        auto const& sediment = probe.deposits;
        float const patch = noiseAt(x, z, 22.0, 0xD304u);
        decorateCavernFloor(x, z, y);
        if (paintBiomeSurface(x, z, slope, patch)) return;
        if (c.liquid) {
            if (c.water && (c.canopy > kSeaLevel || c.biome.find("river") != c.biome.npos)) {
                auto const* bed = (slope > 1.5f || patch > 0.09f) ? mPal.gravel
                    : (c.climate.wet > 0.5f ? mPal.mud : mPal.dirt);
                paint(x, y, z, 2, bed, {&mPal.soil, &mPal.rock, &mPal.sand});
            }
            return;
        }
        int const i = x / 4, j = z / 4;
        float const fx = (x % 4) * 0.25f, fz = (z % 4) * 0.25f;
        float const bar = noise::lerp(noise::lerp(mPointBars[i][j], mPointBars[i + 1][j], fx),
                                      noise::lerp(mPointBars[i][j + 1], mPointBars[i + 1][j + 1], fx), fz);
        if (bar > 0.32f && slope <= 2 && !isSnow) {
            paint(x, y, z, 2, patch > 0.04f ? mPal.gravel : mPal.duneSand, {&mPal.soil, &mPal.rock, &mPal.sand});
            return;
        }
        if (sediment.spring > 0.22f || sediment.braid > 0.36f) {
            bool const spring = sediment.spring > 0.22f;
            bool const wet = spring ? sediment.spring > 0.67f : sediment.braid > 0.51f;
            if (wet && mPal.water && minNeighbor >= y
                && y > mVolume.bottom && mPal.ground.contains(blockAt(x, y - 1, z))) {
                set(x, y, z, *mPal.water);
            } else {
                auto const* material = spring ? (patch > 0.02f ? mPal.calcite : mPal.mud) : mPal.gravel;
                paint(x, y, z, 2, material, {&mPal.soil, &mPal.rock, &mPal.sand});
                float const joint = noiseAt(x, z, 4.5, 0xD359u);
                if (spring && !wet && joint > 0.28f && mPal.basalt && slope <= 2) {
                    int const height = 1 + static_cast<int>((joint - 0.28f) * 8);
                    for (int dy = 1; dy <= height && y + dy < mVolume.end && blockAt(x, y + dy, z).isAir(); ++dy)
                        set(x, y + dy, z, *mPal.basalt);
                }
            }
            return;
        }
        if (probe.shorePlatform > 0.40f && altitude < kSeaLevel + 9) {
            paint(x, y, z, 2, patch > 0.18f ? mPal.gravel : mPal.andesite, {&mPal.soil, &mPal.rock, &mPal.sand});
            return;
        }
        if (probe.duneCoast > 0.25f && altitude < kSeaLevel + 12 && slope <= 2 && !isSnow) {
            paint(x, y, z, 2, mPal.duneSand, {&mPal.soil, &mPal.rock, &mPal.sand});
            return;
        }

        if (probe.cove > 0.4f && altitude >= kSeaLevel - 1 && altitude <= kSeaLevel + 4 && slope <= 2 && !isSnow) {
            auto const* sediment = noiseAt(x, z, 32.0, 0xDEC1020u) > 0.12f ? mPal.gravel : mPal.duneSand;
            paint(x, y, z, 2, sediment, {&mPal.soil, &mPal.rock, &mPal.sand});
            return;
        }
        if (probe.glacier > 0.32f && y >= snowLineAt(x, z) && mPal.packedIce) {
            bool const core = probe.glacier > 0.65f && noiseAt(x, z, 21.0, 0xDEC1010u) > -0.1f;
            paint(x, y, z, core ? 3 : 2, core && mPal.blueIce ? mPal.blueIce : mPal.packedIce,
                  {&mPal.soil, &mPal.rock, &mPal.sand, &mPal.frozen});
            return;
        }
        if (slope <= 2 && !isSnow && watersideAt(x, z)) {
            auto const* bed = slope >= 2 ? (patch > 0.12f ? mPal.cobble : mPal.gravel)
                            : (patch > 0.16f ? mPal.clay : (c.climate.wet > 0.55f ? mPal.mud : mPal.duneSand));
            paint(x, y, z, 2, bed, {&mPal.soil, &mPal.rock, &mPal.sand});
            return;
        }
        if (sediment.playa > 0.32f || sediment.wash > 0.30f) {
            auto const* bed = sediment.wash > 0.30f ? mPal.gravel : (patch < -0.10f ? mPal.clay : mPal.saltCrust);
            paint(x, y, z, 2, bed, {&mPal.soil, &mPal.rock, &mPal.sand});
            return;
        }
        if (sediment.fan > 0.34f && slope <= 2 && patch > -0.12f) {
            paint(x, y, z, 2, patch > 0.18f ? mPal.gravel : mPal.coarseDirt, {&mPal.soil, &mPal.rock, &mPal.sand});
            return;
        }
        if (dcfg.strataBands && probe.badlands > 0.45f && !mPal.strataDry.empty()) {
            paintStrata(x, z, y, std::clamp(minNeighbor + 1, std::max(mVolume.bottom, y - 40), y));
            return;
        }

        // 1. 火山：锥体铺玄武岩、黑石、凝灰岩，火口中心积熔岩湖，火口内壁为岩浆块。
        if (dcfg.volcanicSurface && probe.volcanic > 0.3f) {
            if (probe.crater > 0.55f && mPal.lava && minNeighbor >= y) {
                set(x, y, z, *mPal.lava);
                return;
            }
            if (probe.crater > 0.3f && mPal.magma) {
                paint(x, y, z, 1, mPal.magma, {&mPal.soil, &mPal.rock, &mPal.sand});
                return;
            }
            float const n = noiseAt(x, z, 9.0, 0xDEC0005ull);
            if (sediment.lavaFlow > 0.34f) {
                auto const* flow = hashAt(x, y, z, 0xD346u) % 103 == 0 ? mPal.magma : (n > 0.12f ? mPal.obsidian : mPal.basalt);
                paint(x, y, z, 2, flow, {&mPal.soil, &mPal.rock, &mPal.sand});
                return;
            }
            if (slope <= 1 && probe.volcanic < 0.87f && patch > -0.18f) {
                paint(x, y, z, 2, patch > 0.03f && mPal.ash ? mPal.ash : mPal.gravel, {&mPal.soil, &mPal.rock, &mPal.sand});
                return;
            }
            if (probe.volcanic >= 0.5f || n > 0.0f) {
                paint(x, y, z, 3, pickFrom(mPal.volcanic, static_cast<uint32_t>((n + 1.0f) * 2.0f)), {&mPal.soil, &mPal.rock, &mPal.sand});
                return;
            }
        }

        float const snowY = snowLineAt(x, z);
        float const rockY = rockLineAt(x, z);
        bool const reshaped = probe.nonVanilla > 0.5f;
        bool const folded = probe.dominant == Landform::Folded && probe.foldRidge > 0.27f;
        if (dcfg.strataBands && (folded || (drop + c.dither * 1.8f >= 4.5f && (reshaped || isRockyBiome(c.biome))))) {
            paintStrata(x, z, y, std::clamp(minNeighbor + 1, std::max(mVolume.bottom, y - 40), y));
            return;
        }
        if (y >= snowY - 4.0f) {
            float const wind = slope + 2.0f * exposureAt(x, z) + 2.5f * patch;
            bool const drift = k < -1.2f;
            if (wind >= 3.0f && !drift) {
                auto rock = patch < -0.12f ? mPal.packedIce : (patch > 0.14f ? mPal.calcite : mPal.stone);
                paint(x, y, z, 2, rock, {&mPal.soil, &mPal.rock, &mPal.frozen});
                if (y + 1 < mVolume.end && isSnowLayer(x, y + 1, z)) set(x, y + 1, z, *mPal.air);
            } else if (y + 1 < mVolume.end && (blockAt(x, y + 1, z).isAir() || isSnowLayer(x, y + 1, z))) {
                int const layers = std::clamp(1 + static_cast<int>((y - snowY + 4.0f) * 0.55f - wind), 1, 7);
                if (isSnow && y < snowY + 9.0f) set(x, y, z, *mPal.stone);
                if (auto snow = mPal.snowLayers[std::min(7, layers + (drift ? 2 : 0)) - 1]) set(x, y + 1, z, *snow);
            }
            return;
        }
        // 3. 海崖顶上的沙滩群系：沙子换成草皮与泥土，陡处直接露岩。
        if (isSand && altitude >= kSeaLevel + 6 && c.biome.find("beach") != std::string_view::npos) {
            if (slope >= 3) {
                paint(x, y, z, 3, mPal.stone, {&mPal.sand});
            } else {
                paint(x, y, z, 1, mPal.grassBlock, {&mPal.sand});
                paint(x, y - 1, z, 2, mPal.dirt, {&mPal.sand});
            }
            return;
        }


        if (probe.dominant == Landform::Karst && (slope >= 2 || patch > 0.12f)) {
            auto const* block = slope <= 1 ? mPal.moss : (patch > 0.0f ? mPal.calcite : mPal.diorite);
            paint(x, y, z, 2, block, {&mPal.soil, &mPal.rock});
            return;
        }
        if (probe.dominant == Landform::Basin && slope <= 1 && isSoil && c.climate.hotDry < 0.4f) {
            auto const* bed = patch > 0.18f ? mPal.clay : mPal.mud;
            paint(x, y, z, 2, bed, {&mPal.soil});
            return;
        }
        if (probe.dominant == Landform::Plateau && isSoil && slope <= 2 && std::abs(patch) > 0.15f) {
            paint(x, y, z, 1, patch > 0.0f ? mPal.coarseDirt : mPal.podzol, {&mPal.soil});
            return;
        }
        float const rock = noise::smoothstep(0.55f, 1.8f, slope) * (std::clamp(dcfg.hillsideRockChance, 0, 100) / 14.0f)
                         + 0.8f * noise::smoothstep(rockY - 24.0f, rockY + 8.0f, altitude)
                         + 0.35f * noise::clamp01(k / 2.0f) - 0.30f * noise::clamp01(-k / 2.0f)
                         + 0.5f * probe.bare - 0.35f * c.climate.wet + 0.45f * probe.talus
                         + 0.22f * noiseAt(x, z, 28.0, 0xD380u) + 0.10f * noiseAt(x, z, 7.0, 0xD381u);
        float const jitter = (hashAt(x, y, z, 0xD382u) & 255u) / 255.0f - 0.5f;
        int const tier = std::clamp(static_cast<int>(std::floor(rock * 6.0f + 0.6f * jitter)), 0, 6);
        std::array temperate{mPal.grassBlock, mPal.grassBlock, patch < 0 ? mPal.moss : mPal.coarseDirt,
                             mPal.coarseDirt, mPal.gravel, patch < 0 ? mPal.andesite : mPal.tuff, mPal.stone};
        std::array arid{mPal.grassBlock, mPal.coarseDirt, mPal.coarseDirt, mPal.redSand, mPal.hardenedClay,
                        mPal.terracotta, mPal.redSandstone};
        std::array cold{patch < 0 ? mPal.podzol : mPal.grassBlock, mPal.coarseDirt, mPal.gravel, mPal.tuff,
                        mPal.calcite, mPal.stone, mPal.stone};
        auto const& materials = dry || c.climate.hotDry > 0.6f ? arid : c.climate.cold > 0.6f ? cold : temperate;
        auto const* cap = materials[tier];
        if (k < -1.2f) {
            float const gravel = std::clamp(dcfg.screeChance, 0, 100) / 100.0f;
            cap = c.climate.wet + patch > gravel ? mPal.moss : mPal.gravel;
        }
        int const soil = tier <= 1 ? std::max(2, 4 - static_cast<int>(2 * slope)) : tier <= 3 ? 2 : 1;
        paint(x, y, z, 1, cap, {&mPal.soil, &mPal.rock, &mPal.sand});
        if (tier >= 5) {
            paint(x, y - 1, z, 3, materials[tier], {&mPal.soil});
        } else {
            auto const* subsoil = tier <= 1 || cap == mPal.moss || cap == mPal.grassBlock ? mPal.dirt : cap;
            paint(x, y - 1, z, soil - 1, subsoil, {&mPal.soil, &mPal.rock, &mPal.sand});
        }
    }
};

class ChunkDecorator : private TerrainColumns {
public:
    ChunkDecorator(LevelChunk& chunk, BlockSource& region, uint64_t seed, OverworldNoises3d const* noises,
                   std::shared_ptr<Config const> const& config)
    : TerrainColumns(chunk, seed, noises, config), mRegion(region) {}

    void run(std::optional<BreachSite> const& breach) {
        if (!mPal.stone) {
            return;
        }
        scanColumns();
        for (int x = 0; x < 16; ++x) {
            for (int z = 0; z < 16; ++z) {
                if (col(x, z).probe.drownedForest > 0.45f && col(x, z).water) placeDrownedSnag(x, z);
                removeHighTrees(x, z);
                if (col(x, z).probe.pass > 0.7f) continue;
                placeBoulder(x, z);
                if (col(x, z).probe.fracturedRock > 0.18f || col(x, z).probe.talus > 0.28f
                    || col(x, z).kind == Kind::AlpineScree) placeRockfall(x, z);
            }
        }
        placeWaterfall();
        placeDunes();
        placeBankBoulder();
        placeGroveTree();
        if (mConfig.decoration.lowlandGrassChance > 0) {
            for (int x = 0; x < 16; ++x) {
                for (int z = 0; z < 16; ++z) {
                    placeCliffVines(x, z);
                    placeVegetation(x, z);
                }
            }
        }
        if (breach) decorateBreach(*breach);
    }

    void prepareTreeSites() { scanColumns(); }

    bool allowsTreeAt(::BlockPos const& foot) {
        int const x = foot.x - mMinX, z = foot.z - mMinZ;
        auto& c = mCols[idx(x, z)];
        if (!c.valid || c.liquid || std::abs(foot.y - 1 - c.y) > 1) return true;
        if (barrenBiome(c.kind) || c.kind == Kind::SaltFlat || c.kind == Kind::AlpineScree
            || c.kind == Kind::AlpineMeadow) return false;
        // 两个原版树木入口会先后询问同一棵树。固定脚下坐标抽样，不消耗世界生成随机数。
        float const keep = canopyRetention(x, z);
        if (keep < 1 && noise::hashToUnit(hashAt(x, c.y, z, 0xD3A4u)) >= keep) return false;
        return !mPal.barrenTreeBase.contains(blockAt(x, c.y, z));
    }

private:
    ::BlockSource& mRegion;
    std::optional<std::array<float, 2>> mFallDirection;

    [[nodiscard]] ::BlockPos pos(int x, int y, int z) const { return ::BlockPos{mMinX + x, y, mMinZ + z}; }

    [[nodiscard]] ::Block const& blockAt(int x, int y, int z) const { return mRegion.getBlock(pos(x, y, z)); }

    void set(int x, int y, int z, ::Block const& block) {
        mRegion.setBlockAndRetainCompatibleBlockActor(pos(x, y, z), block, 3);
    }

    // 从高度图顶部向下扫描，跳过树冠、树干和小型植物，找到真正的自然地面；
    // 碰到建筑等未知实心方块则判为不可装饰，避免改动结构。
    void scanGround(int x, int z, ColumnInfo& c) {
        int const top = mRegion.getHeightmapPos(pos(x, mMinY, z)).y - 1;
        c.canopy = top;
        c.y = top;
        for (; c.y >= std::max(mMinY, top - 40); --c.y) {
            auto const& block = blockAt(x, c.y, z);
            auto const& name = block.getTypeName();
            if (name.find("leaves") != std::string_view::npos) c.shaded = true;
            if (isLiquid(name)) {
                c.water = name == "minecraft:water" || name == "minecraft:flowing_water";
                c.waterY = c.y;
                c.liquid = true;
                break;
            }
            if (mPal.ground.contains(block)) {
                c.valid = true;
                break;
            }
            if (!block.isAir() && name != "minecraft:snow_layer" && !isTreePart(name) && mRegion.isSolidBlockingBlock(pos(x, c.y, z))) {
                c.blocked = true;
                break;
            }
        }
    }

    void scanColumns() {
        sampleColumns([&](int x, int z, ColumnInfo& c) { scanGround(x, z, c); });
        for (int x = -1; x <= 16; ++x) {
            for (int z = -1; z <= 16; ++z) {
                if (x >= 0 && x < 16 && z >= 0 && z < 16) continue;
                ColumnInfo& c = mCols[idx(x, z)];
                if (mRegion.getChunkAt(pos(x, mMinY, z))) {
                    scanGround(x, z, c);
                    if (c.valid || c.liquid) continue;
                }
                c.y = col(std::clamp(x, 0, 15), std::clamp(z, 0, 15)).y;
            }
        }
    }

    [[nodiscard]] static ::Block const* findAir() {
        static ::Block const* const air = findBlock("minecraft:air");
        return air;
    }

    void placePlant(int x, int y, int z, ::Block const* plant) {
        if (y < mMinY || y >= mRegion.getMaxHeight()) return;
        if (plant && blockAt(x, y, z).isAir() && plant->canSurvive(mRegion, pos(x, y, z)))
            set(x, y, z, *plant);
    }

    void placeCliffVines(int x, int z) {
        auto const& c = col(x, z);
        if (barrenBiome(c.kind) || !c.valid || c.liquid || c.y >= snowLineAt(x, z) || c.probe.volcanic > 0.35f
            || nearBlockedColumn(x, z) || (!c.shaded && c.climate.wet < 0.4f)
            || groundSlope(x, z) < 4 || noiseAt(x, z, 13.0, 0xD320u) < 0.05f) return;
        uint32_t const h = hashAt(x, c.y, z, 0xD321u);
        if (static_cast<int>(h % 100) >= mConfig.decoration.lowlandGrassChance * 2) return;
        for (int i = 0; i < 4; ++i) {
            int const nx = x + directions[i][0], nz = z + directions[i][1];
            if (nx < 0 || nx >= 16 || nz < 0 || nz >= 16 || c.y - col(nx, nz).y < 4) continue;
            auto const* vine = mPal.wallVines[i];
            int const length = 2 + noise::rehash(h, i) % 6;
            for (int y = c.y - 1; y >= c.y - length && y > col(nx, nz).y; --y) {
                if (!vine || !mPal.rock.contains(blockAt(x, y, z)) || !blockAt(nx, y, nz).isAir()
                    || !vine->canSurvive(mRegion, pos(nx, y, nz))) break;
                set(nx, y, nz, *vine);
            }
        }
    }

    void placeDrownedSnag(int x, int z) {
        auto const& c = col(x, z);
        auto const h = hashAt(x, c.waterY, z, 0xD39Bu);
        if (!mPal.oak.log || !mPal.water || nearBlockedColumn(x, z) || c.shaded
            || h % 2100 >= std::clamp(mConfig.decoration.groveTreeChance, 0, 100) * c.probe.drownedForest) return;
        int bed = c.waterY;
        while (bed > mMinY && bed > c.waterY - 7 && &blockAt(x, bed, z) == mPal.water) --bed;
        if (bed == c.waterY || !mPal.ground.contains(blockAt(x, bed, z))) return;
        int const tip = c.waterY + 2 + static_cast<int>(noise::rehash(h, 1) % 5);
        if (tip >= mRegion.getMaxHeight()) return;
        for (int y = c.waterY + 1; y <= tip; ++y) if (!blockAt(x, y, z).isAir()) return;
        for (int y = bed + 1; y <= tip; ++y) set(x, y, z, *mPal.oak.log);
    }

    void placeWaterPlants(int x, int z, ColumnInfo const& c) {
        if (!c.water || nearBlockedColumn(x, z)) return;
        auto const roll = hashAt(x, c.waterY, z, 0xD39Au);
        Block const* plant{};
        switch (c.kind) {
        case Kind::AbyssalTrench: {
            if (roll % 11 != 0 || !mPal.lichen) return;
            int y = c.waterY;
            while (y > mMinY && &blockAt(x, y, z) == mPal.water) --y;
            if (&blockAt(x, y, z) == mPal.deepslate && y < c.waterY) {
                set(x, y + 1, z, *mPal.lichen);
                mRegion.setExtraBlockSimple(pos(x, y + 1, z), *mPal.water);
            }
            return;
        }
        case Kind::Basin: case Kind::OxbowWetland:
            if (roll % 17 == 0) placePlant(x, c.waterY + 1, z, mPal.lily);
            return;
        case Kind::Atoll: plant = roll % 3 == 0 ? mPal.pickle : mPal.seagrass; break;
        case Kind::RockyShore: plant = roll % 4 == 0 ? mPal.kelp : mPal.seagrass; break;
        case Kind::SaltMarsh: case Kind::CirqueTarn: plant = mPal.seagrass; break;
        default: return;
        }
        if (!plant || roll % 9 != 0) return;
        int y = c.waterY;
        while (y > mMinY && y > c.waterY - 12 && &blockAt(x, y, z) == mPal.water) --y;
        if (y < c.waterY && (mPal.ground.contains(blockAt(x, y, z))
                || std::ranges::find(mPal.corals, &blockAt(x, y, z)) != mPal.corals.end())
            && plant->canSurvive(mRegion, pos(x, y + 1, z))) {
            set(x, y + 1, z, *plant);
            mRegion.setExtraBlockSimple(pos(x, y + 1, z), *mPal.water);
        }
    }

    void placeVegetation(int x, int z) {
        auto const& c = col(x, z);
        if (c.liquid) {
            placeWaterPlants(x, z, c);
            return;
        }
        if (barrenBiome(c.kind) || !c.valid || nearBlockedColumn(x, z)) return;
        if (c.y >= snowLineAt(x, z) && c.kind != Kind::Tepui) return;
        {
            auto const roll = hashAt(x, c.y, z, 0xD398u) % 1000;
            Block const* plant{};
            switch (c.kind) {
            case Kind::Butte: case Kind::BadlandsGully:
                if (roll < 16 && mPal.cactus && c.y + 3 < mRegion.getMaxHeight()) {
                    int const height = 1 + roll % 3;
                    for (int i = 1; i <= height; ++i) placePlant(x, c.y + i, z, mPal.cactus);
                    if (roll % 3 == 0) placePlant(x, c.y + height + 1, z, mPal.cactusFlower);
                    return;
                }
                if (roll < 55) plant = mPal.deadBush;
                break;
            case Kind::Karst:
                if (roll < 150 && noiseAt(x, z, 42, 0xD39Eu) > 0.18f && c.y + 7 < mRegion.getMaxHeight()) {
                    for (int i = 1; i <= 3 + static_cast<int>(roll % 5); ++i) placePlant(x, c.y + i, z, mPal.bamboo);
                    return;
                }
                break;
            case Kind::AlpineMeadow:
                if (roll < 38 && c.y < treeLineAt(x, z) + 7) plant = mPal.bush;
                else if (roll < 25 + 210 * c.patch.bloom) plant = pickFrom(mPal.alpineFlowers, roll);
                break;
            case Kind::Plateau: case Kind::Rift: case Kind::Cuesta: case Kind::InselbergSavanna:
                if (roll < 65) plant = roll < 32 ? mPal.tallDryGrass : mPal.dryGrass;
                break;
            case Kind::SaltFlat: if (c.probe.deposits.playa < 0.25f && roll < 12) plant = mPal.deadBush; break;
            case Kind::AlpineScree: case Kind::Volcano: if (roll < 16) plant = mPal.dryGrass; break;
            case Kind::DuneCoast: plant = roll < 26 ? mPal.tallDryGrass : roll < 80 ? mPal.dryGrass : roll < 84 ? mPal.deadBush : nullptr; break;
            case Kind::BrokenHills: case Kind::Tepui: case Kind::DolineMeadow:
                if (roll < 65) plant = roll < 22 ? mPal.floweringAzalea : mPal.azalea;
                else if (roll < 94) plant = c.kind == Kind::BrokenHills ? mPal.berries : mPal.mossCarpet;
                else if (roll < 104 && watersideAt(x, z)) plant = mPal.dripleaf;
                break;
            case Kind::SeaCliffs:
                if (roll < 52) plant = roll < 36 ? mPal.bush : pickFrom(mPal.petals, roll);
                break;
            case Kind::Treeline: case Kind::MoraineLakes: case Kind::Folded:
                if (roll < 72) plant = roll < 35 ? mPal.berries : mPal.mossCarpet;
                break;
            default: break;
            }
            if (plant) { placePlant(x, c.y + 1, z, plant); return; }
        }
        if (!allowsGrass(c.biome) || groundSlope(x, z) > 2) return;
        if (c.y + 1 >= mRegion.getMaxHeight()) return;
        auto const above = pos(x, c.y + 1, z);
        if (!mRegion.getBlock(above).isAir() || !mPal.plantSoil.contains(blockAt(x, c.y, z))) return;

        // 连续的疏密斑块跨过区块边界，裸地与灌丛权重再调节当地覆盖率。
        float const patch = noise::smoothstep(-0.28f, 0.32f, noiseAt(x, z, 25.0, 0xD310u));
        bool const forest = woodland(c);
        bool const meadow = !c.shaded && (containsAny(c.biome, {"plains", "meadow"}) || (forest && c.patch.glade > 0.35f));
        bool const moist = c.climate.wet > 0.42f && (c.shaded || c.kind == Kind::FoldedVale || c.kind == Kind::Floodplain);
        float const bloom = meadow ? c.patch.bloom : 0.0f;
        float const recovery = mConfig.decoration.volcanicSurface ? c.probe.deposits.volcanicSoil : 0.0f;
        float const density = (1 - c.probe.bare) * (1 + c.probe.scrub) * noise::lerp(0.08f, 1.9f, patch)
                            * (1 + 1.6f * bloom + 0.8f * recovery + (moist ? 0.6f : 0.0f));
        if (placementRoll(mMinX + x, mMinZ + z, mSeed, c.biomeHash, 0x72u)
            >= mConfig.decoration.lowlandGrassChance * density) return;

        auto const h = hashAt(x, c.y, z, 0xD311u);
        auto const roll = h % 100;
        constexpr int sides[][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}};
        bool const waterside = std::ranges::any_of(sides, [&](auto const& side) {
            int const nx = x + side[0], nz = z + side[1];
            if (!col(nx, nz).liquid) return false;
            auto const& name = blockAt(nx, c.y, nz).getTypeName();
            return name == "minecraft:water" || name == "minecraft:flowing_water";
        });
        auto const* plant = mPal.shortGrass;
        bool const swamp = containsAny(c.biome, {"swamp", "mangrove"});
        if ((waterside || (swamp && watersideAt(x, z))) && roll < 20 && mPal.fireflyBush) {
            plant = mPal.fireflyBush;
        } else if (waterside && roll < 55) {
            plant = mPal.reeds;
        } else if (containsAny(c.biome, {"cherry"}) && roll < 65 && !mPal.petals.empty()) {
            plant = pickFrom(mPal.petals, h >> 8);
        } else if (moist && roll < 65) {
            plant = roll < 24 ? mPal.mossCarpet : mPal.fern;
        } else if (forest && !c.shaded && c.patch.glade > 0.12f && c.patch.glade < 0.68f && roll < 35) {
            plant = c.climate.cold > 0.45f ? mPal.berries : mPal.bush;
        } else if (bloom > 0.28f && roll < 80 * bloom && !mPal.meadowFlowers.empty()) {
            float const color = noise::smoothstep(-0.35f, 0.35f, noiseAt(x, z, 40, 0xD312u));
            size_t const count = mPal.meadowFlowers.size();
            plant = mPal.meadowFlowers[std::min(static_cast<size_t>(color * count), count - 1)];
        } else if ((containsAny(c.biome, {"savanna"}) || c.climate.hotDry > 0.54f) && roll < 70 && mPal.dryGrass) {
            plant = mPal.dryGrass;
        } else if (c.shaded && containsAny(c.biome, {"forest", "birch"}) && roll < 60 && !mPal.litter.empty()) {
            plant = pickFrom(mPal.litter, h >> 8);
        } else if (!c.shaded && containsAny(c.biome, {"birch", "forest", "meadow"}) && patch > 0.45f
                   && roll < 45 && !mPal.wildflowers.empty()) {
            plant = pickFrom(mPal.wildflowers, h >> 8);
        } else if (!c.shaded && containsAny(c.biome, {"forest", "plains", "savanna"}) && roll >= 88 && mPal.bush) {
            plant = mPal.bush;
        } else if (swamp && roll < 14) {
            plant = mPal.orchid;
        } else if (c.shaded || waterside || swamp || containsAny(c.biome, {"taiga", "jungle"})) {
            if (roll < 70) plant = mPal.fern;
        }
        if (plant && plant->canSurvive(mRegion, above)) set(x, c.y + 1, z, *plant);
    }

    [[nodiscard]] uint32_t chunkHash(uint32_t salt) const {
        return noise::cellHash2D(mChunkX, mChunkZ, noise::deriveSeed(mSeed, 0xDEC1000ull + salt));
    }

    // 从树梢向下计层。橡树在侧枝末端形成第二个叶团，云杉的宽窄层交替。
    static ::Block const* treeBlock(TreeKind kind, TreeForm form, TreeBlocks blocks, int dx, int dz, int belowTip,
                                    int dirX, int dirZ) {
        if (form == TreeForm::Forked) {
            // 主干在树梢下五格处分成一高一低两股，中央留出可见的枝杈。
            int const along = dx * dirX + dz * dirZ, across = dz * dirX - dx * dirZ;
            if (along == 0 && across == 0 && belowTip >= 5) return blocks.log;
            int const side = along < 0 ? -1 : 1;
            int const tip = side < 0 ? 2 : 1;
            int const reach = std::abs(along);
            if (across == 0 && ((reach == 1 && belowTip >= 3 && belowTip <= 5)
                || (reach == 2 && belowTip >= tip && belowTip <= 3))) return blocks.log;
            int const end = along - 2 * side, layer = belowTip - tip;
            return end * end + across * across + 2 * layer * layer <= (kind == TreeKind::Birch ? 4 : 6)
                ? blocks.leaves : nullptr;
        }
        if (dx == 0 && dz == 0 && belowTip >= 1) return blocks.log;
        int const radiusSq = dx * dx + dz * dz;
        if (kind == TreeKind::Spruce) {
            constexpr int rings[] = {0, 1, 2, 1, 5, 2, 8};
            return belowTip < 7 && radiusSq <= rings[belowTip] ? blocks.leaves : nullptr;
        }
        if (kind == TreeKind::Birch) {
            constexpr int rings[] = {1, 2, 5, 4, 2};
            return belowTip < 5 && radiusSq <= rings[belowTip] ? blocks.leaves : nullptr;
        }
        if (belowTip == 3 && dx == dirX && dz == dirZ) return blocks.log;
        int const branchX = dx - 2 * dirX, branchZ = dz - 2 * dirZ;
        if (branchX * branchX + branchZ * branchZ + 2 * (belowTip - 3) * (belowTip - 3) <= 3)
            return blocks.leaves;
        constexpr int rings[] = {1, 5, 8, 4};
        return belowTip < 4 && radiusSq <= rings[belowTip] ? blocks.leaves : nullptr;
    }

    static ::Block const* jungleTreeBlock(TreeForm form, TreeBlocks blocks, int dx, int dz, int dy,
                                          int height, int dirX, int dirZ) {
        int const belowTip = height - dy, radiusSq = dx * dx + dz * dz;
        if (form == TreeForm::Shrub) {
            if (dx == 0 && dz == 0 && dy == 1) return blocks.log;
            int const middle = belowTip - 1;
            return radiusSq + 3 * middle * middle <= 4 ? blocks.leaves : nullptr;
        }
        bool const giant = form == TreeForm::Giant;
        if (dx == 0 && dz == 0 && belowTip > 0) return blocks.log;
        if (giant && dx >= 0 && dx <= 1 && dz >= 0 && dz <= 1 && dy <= height * 2 / 3) return blocks.log;

        // 顶冠呈浅伞形，冠底用横枝承托。层冠型在主干两侧错层长出叶盘。
        int const width = giant ? 4 : 3;
        if (belowTip == 2 && (dx == 0 || dz == 0) && radiusSq <= 4) return blocks.log;
        if (belowTip <= 2 && radiusSq <= (belowTip == 1 ? width * width : (width - 1) * (width - 1)))
            return blocks.leaves;
        if (form == TreeForm::Umbrella) return nullptr;
        int const along = dx * dirX + dz * dirZ, across = dz * dirX - dx * dirZ;
        int const tip = along < 0 ? height / 3 : height / 5;
        int const reach = std::abs(along), length = giant ? 3 : 2;
        if (across == 0 && reach > 0 && reach <= length && belowTip == tip) return blocks.log;
        int const end = reach - length, layer = belowTip - tip;
        return end * end + across * across + 3 * layer * layer <= 4 ? blocks.leaves : nullptr;
    }

    static ::Block const* savannaTreeBlock(TreeForm form, TreeBlocks blocks, int dx, int dz, int dy, int height,
                                           int dirX, int dirZ) {
        bool const baobab = form == TreeForm::Baobab;
        int const fork = height - (baobab ? 6 : 4);
        int const lean = baobab ? 0 : (dy > fork / 2) + (dy > fork - 1);
        int const along = dx * dirX + dz * dirZ, across = dz * dirX - dx * dirZ;
        if (dy <= fork) {
            if (baobab && dx >= 0 && dx <= 1 && dz >= 0 && dz <= 1) return blocks.log;
            if (baobab && dy < fork - 2 && ((dx == -1 && dz == 0) || (dx == 0 && dz == -1))) return blocks.log;
            if (across == 0 && (along == lean || (!baobab && along == lean + 1
                && (dy == fork / 2 || dy == fork - 1)))) return blocks.log;
            return nullptr;
        }
        bool foliage = false;
        int const origin = baobab ? 0 : 2;
        for (int i = 0; i < (baobab ? 4 : 3); ++i) {
            int const reach = (along - origin) * directions[i][0] + across * directions[i][1];
            int const side = across * directions[i][0] - (along - origin) * directions[i][1];
            int const length = i == 0 ? 4 : (baobab ? 3 : 2);
            int const tip = height - 1 - (i % 2);
            int const rise = tip - fork;
            int const branchY = fork + 1 + (rise - 1) * reach / length;
            if (side == 0 && reach >= 0 && reach <= length && (dy == branchY || dy == branchY - 1))
                return blocks.log;
            int const d = reach - length, layer = dy - tip;
            if (layer >= 0 && layer <= 1 && d * d + side * side <= (layer == 0 ? 5 : 3)) foliage = true;
        }
        return foliage ? blocks.leaves : nullptr;
    }

    static ::Block const* matureTreeBlock(TreeKind kind, TreeBlocks blocks, TreeForm form, int dx, int dz,
                                          int dy, int height, int dirX, int dirZ, uint32_t shape) {
        bool const giant = form == TreeForm::Giant;
        bool const willow = form == TreeForm::Willow;
        int const belowTip = height - dy;
        if (dx == 0 && dz == 0 && belowTip > 0) return blocks.log;
        if (giant && dx >= 0 && dx <= 1 && dz >= 0 && dz <= 1 && dy <= height * 2 / 3) return blocks.log;

        int const radiusSq = dx * dx + dz * dz;
        if (kind == TreeKind::Spruce) {
            int const depth = height * 2 / 3;
            if (belowTip > depth) return nullptr;
            int const width = 1 + 3 * belowTip / depth;
            int const radius = belowTip == 0 ? 0 : width - (belowTip % 3 == 1);
            auto const& offset = directions[(shape + belowTip / 3) % 4];
            int const shift = belowTip >= 4;
            int const cx = dx - shift * offset[0], cz = dz - shift * offset[1];
            if (belowTip % 3 == 0 && (dx == 0 || dz == 0) && radiusSq <= (radius - 1) * (radius - 1)
                && belowTip > 0) return blocks.log;
            return cx * cx + cz * cz <= radius * radius ? blocks.leaves : nullptr;
        }

        // 在四个不同高度抽枝，叶团围绕各自的枝梢，让宽冠橡树有清楚的分叉。
        bool foliage = radiusSq + (belowTip - 1) * (belowTip - 1) <= (giant ? 9 : 5);
        for (int branch = 0; branch < 4; ++branch) {
            int const along = dx * dirX + dz * dirZ, across = dz * dirX - dx * dirZ;
            int const length = willow ? (branch == 0 ? 4 : 2) : (giant ? 3 : 2);
            int const tipY = height - (giant ? 3 + 2 * branch : 2 + branch);
            int const branchY = tipY - (length - along + 1) / 2;
            if (across == 0 && along >= 1 && along <= length && (dy == branchY || dy == branchY - 1))
                return blocks.log;
            int const tipDistance = (along - length) * (along - length) + across * across;
            if (tipDistance + 2 * (dy - tipY) * (dy - tipY) <= (giant ? 8 : 5)) foliage = true;
            int const nextX = -dirZ;
            dirZ = dirX;
            dirX = nextX;
        }
        return foliage ? blocks.leaves : nullptr;
    }

    static bool woodland(ColumnInfo const& c) {
        return containsAny(c.biome, {"forest", "birch", "taiga", "grove", "jungle"});
    }

    static float seaWind(ColumnInfo const& c) {
        if (c.kind == Kind::SeaCliffs || c.kind == Kind::RockyShore) return 1;
        float const shore = std::max({c.climate.maritime, c.probe.shorePlatform, c.probe.duneCoast, c.probe.cove});
        return noise::clamp01(shore) * (1 - noise::smoothstep(69, 100, static_cast<float>(c.y)));
    }

    // 同时约束原版落树和模组补植，避免林间空地被后一道生成阶段填回去。
    float canopyRetention(int x, int z) const {
        auto const& c = col(x, z);
        float cover = 1 - 0.90f * c.probe.pass;
        if (c.kind != Kind::Tepui) {
            float const line = treeLineAt(x, z);
            cover *= 1 - noise::smoothstep(line - 21, line + 2, static_cast<float>(c.y));
        }
        if (woodland(c) && !watersideAt(x, z)) cover *= (1 - c.patch.glade) * (1 - 0.54f * c.patch.windfall);
        if (mConfig.decoration.volcanicSurface) {
            auto const& d = c.probe.deposits;
            cover *= 1 - noise::smoothstep(0.13f, 0.52f, std::max(d.ash, d.lavaFlow));
        }
        return noise::clamp01(cover * (1 - 0.48f * seaWind(c)));
    }

    void placeGroveTree() {
        if (mConfig.decoration.groveTreeChance <= 0) return;
        uint32_t const h = chunkHash(0x310);
        tryGroveTree(h, false);
        for (uint32_t i = 1; i <= 3; ++i) tryGroveTree(noise::rehash(h, 20 + i), true);
    }

    // 树心位于可生根的岸上，树冠可越过岸线；按最近水面选择伸枝方向。
    int bankDirection(int x, int z) const {
        int const groundY = col(x, z).y;
        for (int step = 1; step <= 3; ++step) {
            for (int i = 0; i < 4; ++i) {
                int const nx = x + step * directions[i][0], nz = z + step * directions[i][1];
                if (nx < 0 || nx >= 16 || nz < 0 || nz >= 16) continue;
                auto const& n = col(nx, nz);
                if (!n.water && !n.liquid) continue;
                int const level = n.y;
                if (std::abs(level - groundY) <= 3) {
                    auto const& name = blockAt(nx, level, nz).getTypeName();
                    if (name == "minecraft:water" || name == "minecraft:flowing_water") return i;
                }
            }
        }
        return -1;
    }

    void tryGroveTree(uint32_t h, bool companion) {
        bool const giantCandidate = !companion && noise::rehash(h, 8) % 10 == 0;
        int const margin = giantCandidate ? 5 : 3;
        int const span = 16 - 2 * margin;
        int const x = margin + h % span, z = margin + noise::rehash(h, 1) % span;
        auto const& c = col(x, z);
        float const timber = treeLineAt(x, z);
        int const slope = groundSlope(x, z);
        bool const jungle = containsAny(c.biome, {"jungle"}) || c.kind == Kind::Atoll;
        bool const forest = containsAny(c.biome, {"forest", "birch"});
        bool const birchGrove = containsAny(c.biome, {"birch"});
        bool const savanna = containsAny(c.biome, {"savanna"});
        bool const highland = isRockyBiome(c.biome) || isSteepProvince(c.probe);
        bool const dwarf = c.kind == Kind::Treeline || c.kind == Kind::AlpineMeadow;
        float const taper = c.kind == Kind::Tepui ? 0.0f : noise::smoothstep(timber - 25, timber, static_cast<float>(c.y));
        bool const shoulder = highland && c.y >= timber - 18 && c.y < snowLineAt(x, z)
            && std::ranges::any_of(directions, [&](auto const& d) {
                auto const& edge = col(x + 2 * d[0], z + 2 * d[1]);
                auto const& back = col(x - d[0], z - d[1]);
                return edge.valid && c.y - edge.y >= 3 && back.valid && std::abs(back.y - c.y) <= 1;
            });
        if (barrenBiome(c.kind) || c.kind == Kind::AlpineScree || c.kind == Kind::SaltFlat) return;
        if (!c.valid || c.liquid || (c.shaded && !jungle) || (!shoulder && !dwarf && c.kind != Kind::Tepui && (c.y >= timber || slope > 2))
            || nearBlockedColumn(x, z)) return;
        auto const& surface = blockAt(x, c.y, z);
        if (!mPal.plantSoil.contains(surface) && !(c.kind == Kind::Atoll && mPal.sand.contains(surface)) && !(shoulder && mPal.rock.contains(surface))) return;
        bool const coastal = seaWind(c) > 0.42f && !jungle && !savanna;
        bool const exposed = dwarf || shoulder || taper > 0.38f || coastal;
        bool const coldFoothill = c.climate.cold > 0.6f && !containsAny(c.biome, {"birch", "flower"})
                               && ((c.probe.dominant == Landform::Hills && forest)
                                   || (c.probe.deposits.fan > 0.24f && !isDryBiome(c.biome)));
        bool const conifer = (exposed && !coastal) || coldFoothill
                          || (containsAny(c.biome, {"taiga", "grove"}) && !containsAny(c.biome, {"cherry", "mangrove"}));
        bool const woods = conifer || forest || jungle;
        if (!woods && !savanna && !coastal && !containsAny(c.biome, {"river", "plains", "meadow", "swamp"})) return;
        if (!conifer && !allowsGrass(c.biome)) return;
        int const waterDir = bankDirection(x, z);
        bool const bank = waterDir >= 0 || c.kind == Kind::Floodplain || c.kind == Kind::OxbowWetland;
        float const grove = std::max(bank ? 0.72f : 0.0f, noise::smoothstep(-0.20f, 0.32f, noiseAt(x, z, 84.0, 0xD313u)));
        bool const wetValley = bank || watersideAt(x, z) || containsAny(c.biome, {"river"})
                            || (c.probe.dominant == Landform::Basin && c.climate.wet > 0.45f);
        bool const valley = wetValley || c.probe.deposits.fan > 0.26f || c.probe.talus > 0.20f;
        bool const windfall = woods && !exposed && !jungle && !bank && c.patch.windfall > 0.52f;
        if (companion && (savanna || (!valley && !birchGrove && !windfall) || grove < 0.43f)) return;
        // 草甸中心稀疏，外围逐渐恢复林冠。火山外坡在积灰带之外恢复林地。
        float const soil = mConfig.decoration.volcanicSurface ? c.probe.deposits.volcanicSoil : 0;
        float const cover = (1 - 0.94f * c.probe.meadow) * (1 + 2.5f * soil) * canopyRetention(x, z);
        float const chance = mConfig.decoration.groveTreeChance * grove * cover * (1 + 0.75f * c.probe.rain)
                           * (savanna ? 0.65f : (valley || birchGrove || windfall ? 2.4f : (woods ? 1.0f : 0.35f)))
                           * (shoulder ? 1.0f : 1.0f - c.probe.bare);
        float const density = c.kind == Kind::AlpineMeadow ? 0.07f : c.kind == Kind::DrumlinPasture ? 0.20f : 1.0f;
        if (noise::rehash(h, 2) % 100 >= chance * density) return;

        TreeKind kind = TreeKind::Oak;
        if (jungle) kind = TreeKind::Jungle;
        else if (conifer) kind = TreeKind::Spruce;
        else if (savanna) kind = TreeKind::Acacia;
        else if (birchGrove || noise::rehash(h, 3) % 100 < 25) kind = TreeKind::Birch;
        if (conifer && !exposed) {
            auto const mix = noise::rehash(h, 13) % 4;
            if (c.kind == Kind::Alpine && mix == 0) kind = TreeKind::Oak;
            if ((c.kind == Kind::Folded || c.kind == Kind::MoraineLakes) && mix == 0) kind = TreeKind::Birch;
        }
        auto blocks = kind == TreeKind::Acacia ? mPal.acacia : (jungle ? mPal.jungle :
            (kind == TreeKind::Spruce ? mPal.spruce : (kind == TreeKind::Birch ? mPal.birch : mPal.oak)));
        if (c.kind == Kind::VolcanicFoothills && noise::rehash(h, 14) % 2 == 0) blocks = mPal.cherry;
        if (c.kind == Kind::SaltMarsh) blocks = mPal.mangrove;
        if (!blocks.log || !blocks.leaves) return;
        int const baseHeight = kind == TreeKind::Spruce ? 9 : (kind == TreeKind::Birch ? 7 : 6);
        int const normalHeight = baseHeight + static_cast<int>(noise::rehash(h, 4) % 4);
        int const height = std::max(4, normalHeight - static_cast<int>(5 * taper) - (coastal ? 1 : 0));
        auto const [u, v] = windCoords(x, z);
        double const windX = windCoords(x + 1, z).first - u, windZ = windCoords(x, z + 1).first - u;
        size_t const lee = std::abs(windX) > std::abs(windZ) ? (windX > 0 ? 1 : 0) : (windZ > 0 ? 3 : 2);
        auto const& dir = directions[exposed ? lee : noise::rehash(h, 5) % 4];
        if (c.kind == Kind::Tepui || c.kind == Kind::Atoll || c.kind == Kind::DolineMeadow) {
            placeStandingTree(x, z, kind, blocks, c.kind == Kind::Atoll ? TreeForm::Umbrella : TreeForm::Shrub,
                              c.kind == Kind::Atoll ? 6 : 3, dir);
            return;
        }
        if (kind == TreeKind::Acacia) {
            bool const baobab = noise::rehash(h, 11) % 7 == 0;
            placeStandingTree(x, z, kind, blocks, baobab ? TreeForm::Baobab : TreeForm::Umbrella,
                              (baobab ? 14 : 10) + noise::rehash(h, 4) % 5, dir);
            return;
        }
        bool const sheltered = slope <= 2 && c.y < timber - 15 && c.probe.bare < 0.25f && c.probe.talus < 0.20f;
        if (exposed && !jungle) {
            placeStandingTree(x, z, kind, blocks, TreeForm::Windswept, height, dir);
            return;
        }
        if (kind == TreeKind::Oak && sheltered && mPal.water && waterDir >= 0
            && placeStandingTree(x, z, kind, blocks, TreeForm::Willow, height + 4, directions[waterDir])) return;
        if (giantCandidate && !windfall && !c.shaded && sheltered && grove > 0.45f && kind != TreeKind::Birch
            && (wetValley || (woods && (c.climate.wet > 0.45f || kind == TreeKind::Spruce)))) {
            int const giantHeight = conifer ? 18 + noise::rehash(h, 9) % 15 : (jungle ? 24 : 19) + noise::rehash(h, 9) % 9;
            if (placeStandingTree(x, z, kind, blocks, TreeForm::Giant, giantHeight, dir)) return;
        }
        auto const variant = noise::rehash(h, 10) % 100;
        if (jungle) {
            if (!c.shaded && !exposed && variant >= 20) {
                bool const tiered = variant >= (wetValley ? 50u : 65u);
                int const jungleHeight = (tiered ? 14 : 9) + noise::rehash(h, 4) % 5;
                if (placeStandingTree(x, z, kind, blocks, tiered ? TreeForm::Tiered : TreeForm::Umbrella,
                                      jungleHeight, dir)) return;
            }
            placeStandingTree(x, z, kind, blocks, TreeForm::Shrub, 3, dir);
            return;
        }
        if (noise::rehash(h, 6) % 100 < (windfall ? 74u : 9u)) {
            int const length = 3 + noise::rehash(h, 7) % 2;
            auto const log = ::Block::tryGetFromRegistry(::HashedString{blocks.log->getTypeName()},
                ::Block::BlockStatesType{{"pillar_axis", std::string(dir[0] ? "x" : "z")}});
            if (!log) return;
            for (int i = 0; i < length; ++i) {
                int const px = x + dir[0] * i, pz = z + dir[1] * i;
                auto const& soil = col(px, pz);
                if (!soil.valid || soil.y != c.y || !blockAt(px, c.y + 1, pz).isAir()
                    || !mPal.plantSoil.contains(blockAt(px, c.y, pz))) return;
            }
            for (int i = 0; i < length; ++i) {
                int const px = x + dir[0] * i, pz = z + dir[1] * i;
                set(px, c.y + 1, pz, *log);
                if (mConfig.decoration.lowlandGrassChance <= 0 || c.y + 2 >= mRegion.getMaxHeight()) continue;
                uint32_t const detail = noise::rehash(h, 30 + i);
                placePlant(px, c.y + 2, pz, detail % 3 == 0 ? pickFrom(mPal.mushrooms, detail) : mPal.mossCarpet);
                placePlant(px - dir[1], c.y + 1, pz + dir[0], pickFrom(mPal.mushrooms, detail >> 8));
            }
            return;
        }

        if (kind == TreeKind::Birch) {
            placeStandingTree(x, z, kind, blocks, TreeForm::Upright, 10 + noise::rehash(h, 4) % 7, dir);
            return;
        }
        if (kind == TreeKind::Oak && wetValley && sheltered
            && placeStandingTree(x, z, kind, blocks, TreeForm::Spreading, height + 2, dir)) return;
        if (forest && kind != TreeKind::Spruce) {
            if (variant < 40 && placeStandingTree(x, z, kind, blocks, TreeForm::Forked, height + 2, dir)) return;
            if (kind == TreeKind::Oak && variant >= 75 && !wetValley
                && placeStandingTree(x, z, kind, blocks, TreeForm::Spreading, height + 1, dir)) return;
        }
        placeStandingTree(x, z, kind, blocks, TreeForm::Upright, height, dir);
    }

    struct TreeVoxel { int x, y, z; ::Block const* block; };

    bool acceptsRoot(int x, int y, int z) const {
        if (y >= mRegion.getMaxHeight()) return false;
        auto const& b = blockAt(x, y, z);
        return b.isAir() || &b == mPal.shortGrass || &b == mPal.fern || &b == mPal.mossCarpet
            || isLakeVegetation(b.getTypeName());
    }

    // 每段必须落在自己的地表上，并在上一段的高度与它相接。碰到深沟就收根。
    void planSideRoots(std::vector<TreeVoxel>& tree, int x, int z, ::Block const* log, bool thick, uint32_t h) const {
        for (int i = 0; i < 4; ++i) {
            if (!thick && ((i + h) % 4 >= 2)) continue;
            int const dx = directions[i][0], dz = directions[i][1];
            int px = x + (thick && dx > 0), pz = z + (thick && dz > 0);
            int joinY = col(x, z).y + (thick ? 2 : 1);
            int const length = thick ? 2 + noise::rehash(h, i) % 2 : 1;
            for (int j = 0; j < length; ++j) {
                px += dx;
                pz += dz;
                if (px < 0 || px >= 16 || pz < 0 || pz >= 16) break;
                auto const& c = col(px, pz);
                if (!c.valid || c.liquid || c.y >= joinY || joinY - c.y > 4) break;
                auto const& soil = blockAt(px, c.y, pz);
                if (!mPal.plantSoil.contains(soil) && !mPal.rock.contains(soil)) break;
                bool clear = true;
                for (int y = c.y + 1; y <= joinY; ++y) clear &= acceptsRoot(px, y, pz);
                if (!clear) break;
                for (int y = c.y + 1; y <= joinY; ++y) tree.push_back({px, y, pz, log});
                joinY = c.y + 1;
            }
        }
    }

    void decorateForestFloor(int x, int z, bool redwood) {
        int const radius = redwood ? 4 : 3;
        for (int dx = -radius; dx <= radius; ++dx) {
            for (int dz = -radius; dz <= radius; ++dz) {
                int const px = x + dx, pz = z + dz;
                if (px < 0 || px >= 16 || pz < 0 || pz >= 16) continue;
                auto const& c = col(px, pz);
                if (!c.valid || c.liquid || !mPal.plantSoil.contains(blockAt(px, c.y, pz))) continue;
                auto const h = hashAt(px, c.y, pz, 0xD322u);
                if (dx * dx + dz * dz > radius * radius - static_cast<int>(h % 6)) continue;
                if (redwood && mPal.podzol && h % 5 != 0 && acceptsRoot(px, c.y + 1, pz))
                    set(px, c.y, pz, *mPal.podzol);
                if (static_cast<int>((h >> 8) % 100) >= mConfig.decoration.lowlandGrassChance * 3) continue;
                auto* plant = redwood ? (h % 3 ? mPal.fern : mPal.mossCarpet)
                    : pickFrom(c.shaded ? mPal.litter : mPal.wildflowers, h >> 16);
                placePlant(px, c.y + 1, pz, plant);
            }
        }
    }

    bool placeStandingTree(int x, int z, TreeKind kind, TreeBlocks blocks, TreeForm form, int height,
                           int const (&dir)[2]) {
        auto const& c = col(x, z);
        if (c.y + height >= mRegion.getMaxHeight()) return false;
        bool const giant = form == TreeForm::Giant;
        bool const willow = form == TreeForm::Willow;
        bool const mature = giant || form == TreeForm::Spreading || willow;
        bool const exposed = form == TreeForm::Windswept;
        bool const thick = giant || form == TreeForm::Baobab;
        uint32_t const shape = hashAt(x, c.y, z, 0xD323u);
        std::vector<TreeVoxel> tree;
        for (int dy = 1; dy <= height; ++dy) {
            int radius = height - dy > 6 ? 0 : 3;
            if (mature || form == TreeForm::Forked || form == TreeForm::Tiered) radius = giant ? 5 : 4;
            if (giant && dy < height / 3 - 1) radius = 1;
            if (willow) radius = 6;
            if (kind == TreeKind::Acacia) radius = dy < height - 6 ? 2 : 6;
            for (int dx = -radius; dx <= radius; ++dx) {
                for (int dz = -radius; dz <= radius; ++dz) {
                    ::Block const* material;
                    if (kind == TreeKind::Acacia)
                        material = savannaTreeBlock(form, blocks, dx, dz, dy, height, dir[0], dir[1]);
                    else if (kind == TreeKind::Jungle)
                        material = jungleTreeBlock(form, blocks, dx, dz, dy, height, dir[0], dir[1]);
                    else if (mature)
                        material = matureTreeBlock(kind, blocks, form, dx, dz, dy, height, dir[0], dir[1], shape);
                    else
                        material = treeBlock(kind, form, blocks, dx, dz, height - dy, dir[0], dir[1]);
                    int const lean = exposed ? (dy > height / 3) + (dy > 2 * height / 3) : 0;
                    if (exposed && (dy == height / 3 || dy == 2 * height / 3)
                        && dx == dir[0] && dz == dir[1]) material = blocks.log;
                    if (exposed && material == blocks.leaves && dx * dir[0] + dz * dir[1] < 0) continue;
                    if (!material) continue;
                    int const px = x + dx + lean * dir[0], pz = z + dz + lean * dir[1];
                    if (px < 0 || px >= 16 || pz < 0 || pz >= 16) return false;
                    auto const& base = col(px, pz);
                    if (dy == 1 && material == blocks.log) {
                        if (!base.valid || base.liquid || base.y < c.y - 4 || base.y > c.y + 2) return false;
                        auto const& soil = blockAt(px, base.y, pz);
                        if (!mPal.plantSoil.contains(soil) && !(exposed && mPal.rock.contains(soil))) return false;
                        for (int y = base.y + 1; y <= c.y; ++y) {
                            if (!acceptsRoot(px, y, pz)) return false;
                            tree.push_back({px, y, pz, material});
                        }
                    }
                    if (material == blocks.log && thick && dy <= 2 && base.y >= c.y + dy
                        && mPal.plantSoil.contains(blockAt(px, c.y + dy, pz))) continue;
                    auto const& current = blockAt(px, c.y + dy, pz);
                    if ((mature || form == TreeForm::Forked || kind == TreeKind::Jungle) && material == blocks.leaves
                        && current.getTypeName().find("leaves") != std::string::npos) continue;
                    if (!current.isAir() && !(material == blocks.log && c.y + dy == base.y + 1
                                              && acceptsRoot(px, c.y + dy, pz))) return false;
                    tree.push_back({px, c.y + dy, pz, material});
                }
            }
        }
        planSideRoots(tree, x, z, blocks.log, thick, shape);
        for (auto const& v : tree) {
            set(v.x, v.y, v.z, *v.block);
            if (v.block == blocks.leaves) mCols[idx(v.x, v.z)].shaded = true;
        }
        if (willow) {
            for (auto const& v : tree) {
                int const dx = v.x - x, dz = v.z - z;
                if (v.block != blocks.leaves || dx * dx + dz * dz < 9) continue;
                auto const strand = hashAt(v.x, c.y, v.z, 0xD324u);
                if (strand % 3 == 0) continue;
                int const length = 2 + strand % 4;
                for (int y = v.y - 1; y >= v.y - length && y > col(v.x, v.z).y + 1; --y) {
                    if (!blockAt(v.x, y, v.z).isAir()) break;
                    set(v.x, y, v.z, *blocks.leaves);
                }
            }
        }
        if ((giant && kind == TreeKind::Spruce) || kind == TreeKind::Birch)
            decorateForestFloor(x, z, giant);
        return true;
    }

    bool nearBlockedColumn(int x, int z) const {
        return col(x - 1, z).blocked || col(x + 1, z).blocked || col(x, z - 1).blocked || col(x, z + 1).blocked;
    }

    int groundSlope(int x, int z) const {
        int const y = col(x, z).y;
        return std::max({std::abs(y - col(x - 1, z).y), std::abs(y - col(x + 1, z).y),
                         std::abs(y - col(x, z - 1).y), std::abs(y - col(x, z + 1).y)});
    }

    std::pair<double, double> windCoords(int x, int z) const {
        // 对相位平面做有界域扭曲，远离原点时波长仍然稳定。
        double const angle = prevailingWindAngle(mSeed);
        double const c = std::cos(angle), s = std::sin(angle);
        auto const [wx, wz] = noise::domainWarp2D(mMinX + x, mMinZ + z, noise::deriveSeed(mSeed, 0xD204u),
                                                 1.0 / 1450.0, 920.0);
        return {wx * c + wz * s, wz * c - wx * s};
    }

    void placeDunes() {
        if (!mPal.duneSand || std::ranges::none_of(mCols, [](auto const& c) {
            return c.valid && (c.probe.duneCoast > 0.1f || containsAny(c.biome, {"desert", "beach"}));
        })) return;
        // 在共享的 4 格网格上查群系边界，保留跨区块的 12 格渐隐距离。
        constexpr int span = 11;
        std::array<bool, span * span> sandy{};
        for (int i = 0; i < span; ++i) {
            for (int j = 0; j < span; ++j) {
                int const px = 4 * i - 12, pz = 4 * j - 12;
                auto const& local = col(std::clamp(px, 0, 15), std::clamp(pz, 0, 15));
                auto const point = pos(px, local.y, pz);
                auto biome = local.biome;
                if ((px < 0 || px >= 16 || pz < 0 || pz >= 16) && mRegion.getChunkAt(point)) {
                    auto const& name = mRegion.getBiome(point).mHash->getString();
                    biome = decorationHabitat(name, customBiome(name));
                }
                sandy[i * span + j] = containsAny(biome, {"desert", "beach"});
            }
        }
        int const ceiling = mRegion.getMaxHeight();
        for (int x = 0; x < 16; ++x) {
            for (int z = 0; z < 16; ++z) {
                ColumnInfo const& c = col(x, z);
                if (!c.valid || c.liquid || c.y < kSeaLevel
                    || !mPal.sand.contains(blockAt(x, c.y, z)) || nearBlockedColumn(x, z)) continue;
                float edge = 0.0f;
                if (containsAny(c.biome, {"desert", "beach"})) {
                    int nearestSq = 144;
                    for (int i = x / 4; i <= x / 4 + 6; ++i) {
                        for (int j = z / 4; j <= z / 4 + 6; ++j) {
                            if (sandy[i * span + j]) continue;
                            int const dx = 4 * i - 12 - x, dz = 4 * j - 12 - z;
                            nearestSq = std::min(nearestSq, dx * dx + dz * dz);
                        }
                    }
                    edge = noise::smoothstep(3.0f, 12.0f, std::sqrt(static_cast<float>(nearestSq)));
                }
                edge = std::max(edge, noise::smoothstep(0.25f, 0.8f, c.probe.duneCoast));
                if (edge <= 0.0f) continue;
                auto const [u, v] = windCoords(x, z);
                float const crescent = noise::smoothstep(-0.15f, 0.20f, noiseAt(x, z, 370.0, 0xD205u));
                double const lobe = std::cos(v / 15.0 + 0.7 * std::sin(u / 108.0));
                double const phase = u / 44.0 + 0.65 * noiseAt(x, z, 92.0, 0xD202u) + crescent * 0.43 * lobe;
                double const f = phase - std::floor(phase);
                double const ridge = f < 0.78 ? f / 0.78 : (1.0 - f) / 0.22;
                int const slope = groundSlope(x, z);
                float const maxLayers = c.biome.find("desert") != std::string_view::npos ? 8.0f : 4.0f;
                float const supply = noise::lerp(1.0f, noise::smoothstep(-0.80f, 0.50f, static_cast<float>(lobe)), crescent);
                float const heightFade = noise::smoothstep(kSeaLevel, kSeaLevel + 4, static_cast<float>(c.y));
                int const layers = static_cast<int>(std::round(maxLayers * ridge * edge * supply * heightFade)) - slope;
                if (layers <= 0 || slope >= 3) continue;
                if (c.y + layers >= ceiling) continue;
                int level = 1;
                while (level <= layers && blockAt(x, c.y + level, z).isAir()) ++level;
                if (level <= layers) continue;
                for (int dy = 1; dy <= layers; ++dy) set(x, c.y + dy, z, *mPal.duneSand);
            }
        }
    }

    void removeHighTrees(int x, int z) {
        auto const& c = col(x, z);
        if (!c.valid || c.canopy <= c.y || isHighlandBiome(c.biome)) return;
        if (c.y < rockLineAt(x, z) || c.kind == Kind::Tepui) return;
        auto const* air = findAir();
        if (!air) return;
        // 树冠可能落在邻列。自然土面上连续生长的树干也要清理。
        if (mPal.soil.contains(blockAt(x, c.y, z)) && !nearBlockedColumn(x, z)) {
            for (int y = c.y + 1; y <= c.canopy && blockAt(x, y, z).getTypeName().find("log") != std::string_view::npos; ++y) {
                set(x, y, z, *air);
            }
        }
        bool canopy = false;
        for (int y = c.canopy; y > c.y; --y) {
            auto const& name = blockAt(x, y, z).getTypeName();
            if (name.find("leaves") != std::string_view::npos) canopy = true;
            if (canopy && isTreePart(name)) set(x, y, z, *air);
        }
    }

    void placeBankBoulder() {
        if (!mPal.cobble || !mPal.water) return;
        auto const h = chunkHash(0x325);
        if (h % 5 != 0) return;
        for (int attempt = 0; attempt < 8; ++attempt) {
            auto const sample = noise::rehash(h, attempt);
            int const x = 3 + sample % 10, z = 3 + (sample >> 8) % 10;
            auto const& c = col(x, z);
            if (!c.valid || c.liquid || c.shaded || nearBlockedColumn(x, z)
                || containsAny(c.biome, {"beach", "ocean"}) || groundSlope(x, z) > 2) continue;
            int const waterDir = bankDirection(x, z);
            if (waterDir < 0) continue;
            auto const& normal = directions[waterDir];
            int const side = (sample & 1u) ? 1 : -1;
            // 主石与沿岸偏置的小石相交，共用一个埋入河滩的基面。
            for (int dx = -3; dx <= 3; ++dx) {
                for (int dz = -3; dz <= 3; ++dz) {
                    int const px = x + dx, pz = z + dz;
                    auto const& base = col(px, pz);
                    if (!base.valid || base.liquid || nearBlockedColumn(px, pz) || std::abs(base.y - c.y) > 1) continue;
                    int const along = side * (dx * normal[1] - dz * normal[0]);
                    int const across = dx * normal[0] + dz * normal[1];
                    float const main = 2.8f - 0.4f * along * along - 0.75f * across * across;
                    float const outer = 1.6f - 0.6f * (along - 2) * (along - 2) - (across + 1) * (across + 1);
                    float const profile = std::max(main, outer);
                    if (profile <= 0 || !acceptsRoot(px, base.y + 1, pz)) continue;
                    int const top = c.y + static_cast<int>(std::ceil(profile)) - 1;
                    if (top < base.y || top >= mRegion.getMaxHeight()
                        || (top == base.y && !blockAt(px, top + 1, pz).isAir())) continue;
                    for (int y = base.y; y <= top; ++y) {
                        if (y == base.y ? !mPal.ground.contains(blockAt(px, y, pz)) : !acceptsRoot(px, y, pz)) break;
                        bool const mossy = mPal.mossyCobble && hashAt(px, y, pz, 0xD326u) % 4 == 0;
                        set(px, y, pz, *(mossy ? mPal.mossyCobble : mPal.cobble));
                    }
                }
            }
            return;
        }
    }

    void placeBoulder(int x, int z) {
        auto const& c = col(x, z);
        if (!c.valid || c.liquid) return;
        // 格点内抖动的中心与半径跨区块一致，噪声在中心处决定石堆是否成簇。
        int const wx = mMinX + x, wz = mMinZ + z;
        int const gx = static_cast<int>(std::floor(wx / 12.0)), gz = static_cast<int>(std::floor(wz / 12.0));
        uint32_t const h = noise::cellHash2D(gx, gz, noise::deriveSeed(mSeed, 0xD302u));
        int const cx = gx * 12 + 3 + h % 6, cz = gz * 12 + 3 + noise::rehash(h, 1) % 6;
        int const size = 2 + noise::rehash(h, 2) % 3;
        float const d = std::hypot(static_cast<float>(wx - cx), static_cast<float>(wz - cz)) / (0.5f * size);
        if (d >= 1.0f) return;
        // 半径最多两格，中心最近的 4 格采样点必落在本区块的共享网格内。
        int const i = (cx - mMinX + 2) / 4;
        int const j = (cz - mMinZ + 2) / 4;
        auto const& center = (*mSurfaceSamples)[i * 5 + j].probe;
        bool const talusPile = noise::hashToUnit(noise::rehash(h, 3)) < center.talus;
        bool const rocky = center.dominant == Landform::Hills || center.dominant == Landform::Alpine
                        || center.dominant == Landform::Karst || center.volcanic > 0.35f
                        || (center.nonVanilla > 0.5f && isDryBiome(c.biome)) || center.moraine > 0.4f;
        if (!talusPile && (!rocky || noiseAt(cx - mMinX, cz - mMinZ, 76.0, 0xD303u) < 0.23f)) return;
        if (groundSlope(x, z) > 1 || nearBlockedColumn(x, z)) return;
        auto const* stone = !talusPile && (h & 1u) ? mPal.mossyCobble : mPal.cobble;
        if (center.volcanic > 0.35f) stone = mPal.blackstone;
        else if (center.dominant == Landform::Alpine) stone = h & 1u ? mPal.andesite : mPal.deepslate;
        else if (center.dominant == Landform::Karst) stone = h & 1u ? mPal.calcite : mPal.diorite;
        else if (isDryBiome(c.biome)) stone = h & 1u ? mPal.sandstone : mPal.redSandstone;
        float const peak = talusPile ? 1.0f + size * center.talus : static_cast<float>(size);
        float const facet = static_cast<float>((wx - cx) * ((h & 2u) ? 1 : -1) + (wz - cz) * ((h & 4u) ? 1 : -1));
        int const height = static_cast<int>(std::ceil(peak * (1.0f - d * d) - std::max(0.0f, facet - 0.35f)));
        if (!stone || c.y + height >= mRegion.getMaxHeight()) return;
        for (int y = c.y + 1; y <= c.y + height && blockAt(x, y, z).isAir(); ++y) set(x, y, z, *stone);
    }

    void placeRockfall(int x, int z) {
        auto const& c = col(x, z);
        if (!c.valid || c.liquid || c.shaded || nearBlockedColumn(x,z) || groundSlope(x,z) > 3) return;
        int const wx = mMinX + x, wz = mMinZ + z;
        int const gx = static_cast<int>(std::floor(wx / 32.0)), gz = static_cast<int>(std::floor(wz / 32.0));
        auto const h = noise::cellHash2D(gx, gz, mSeed ^ 0xD460u);
        auto draw = [&](uint32_t n) { return noise::hashToUnit(noise::rehash(h,n)); };
        float const debris = c.kind == Kind::AlpineScree ? 1.0f : noise::clamp01(0.36f + 0.64f * c.probe.talus);
        if (draw(1) >= debris * std::clamp(mConfig.decoration.screeChance, 0, 100) / 100.0f) return;
        int const cx = gx * 32 + 10 + static_cast<int>(12 * draw(2));
        int const cz = gz * 32 + 10 + static_cast<int>(12 * draw(3));
        int const dx = wx - cx, dz = wz - cz;
        if (dx * dx + dz * dz >= 100) return;
        // 32 格网格与区块对齐，一块只需取一次坡向。相邻区块从同一落石中心向下坡展开碎石扇。
        if (!mFallDirection) {
            float ax = 0, az = 0;
            if (mNoises) {
                auto heightAt = [&](int i, int j) {
                    return probeBiomeTerrain(mConfigPtr, (cx >> 2) + i, (cz >> 2) + j, mSeed, *mNoises).offset;
                };
                ax = heightAt(-2, 0) - heightAt(2, 0);
                az = heightAt(0, -2) - heightAt(0, 2);
            }
            float const len = std::hypot(ax, az);
            float const angle = draw(6) * 6.2831853f;
            mFallDirection = len > 0.01f ? std::array{ax / len, az / len} : std::array{std::cos(angle), std::sin(angle)};
        }
        auto const [ax, az] = *mFallDirection;
        float const run = dx * ax + dz * az, side = dz * ax - dx * az;
        float const radius = 3 + 3 * draw(4);
        float const body = 1 - std::hypot(run / radius, side / (0.82f * radius));
        float const foot = 1 - std::hypot((run - radius) / 2.4f, (side - 1.5f) / 2.0f);
        float const chips = 1 - std::hypot((run - 5) / 1.8f, (side + 2.5f) / 2.3f);
        float fan = 0;
        if (run > 0 && std::abs(side) < 1.5f + 0.41f * run) {
            float const spread = 1 - run / 10;
            float const scatter = noise::hashToUnit(hashAt(x, c.y, z, 0xD461u));
            if (scatter < spread + 0.22f) fan = 2.6f * spread;
        }
        int const height = static_cast<int>(std::ceil(std::max({body * (4 + 3 * draw(5)), 2.8f * foot, 1.7f * chips, fan})));
        if (height <= 0) return;
        auto* stone = (h & 1u) ? mPal.andesite : mPal.cobble;
        if (!stone) stone = mPal.stone;
        for (int y = c.y + 1; y <= c.y + height && y < mRegion.getMaxHeight() && blockAt(x,y,z).isAir(); ++y)
            set(x,y,z,*stone);
    }

    void decorateBreach(BreachSite const& site) {
        int const bottom = static_cast<int>(std::floor(site.hallY - site.hallHeight)) - 6;
        int const top = std::min(static_cast<int>(std::ceil(site.hallY + site.hallHeight)) + 6,
                                 static_cast<int>(mRegion.getMaxHeight()) - 2);
        for (int x = 0; x < 16; ++x) {
            for (int z = 0; z < 16; ++z) {
                int const wx = mMinX + x, wz = mMinZ + z;
                float const radius = site.hallDistance(wx, static_cast<int>(site.hallY), wz);
                if (radius > 1.16f) continue;
                uint32_t const roll = hashAt(x, bottom, z, 0xD310u);
                float const landing = std::hypot(static_cast<float>(wx - site.x - 6), static_cast<float>(wz - site.z));
                auto const& hallBiome = mChunk.getBiome({static_cast<uchar>(x),
                    ::ChunkLocalHeight{static_cast<short>(site.hallY - mMinY)}, static_cast<uchar>(z)});
                bool const sunlit = customBiome(hallBiome.mHash->getString()) == Kind::SunlitHall;
                bool const pool = site.waterfall && mPal.water && landing <= 4.5f;
                bool const decorate = radius < 0.96f && (pool || roll % 4 == 0);
                if (!decorate && !mConfig.decoration.strataBands) continue;
                auto const strata = mConfig.decoration.strataBands ? strataAt(x, z) : StrataColumn{};
                for (int y = bottom; y <= top; ++y) {
                    if (site.hallDistance(wx, y, wz) > 1.16f || !mPal.rock.contains(blockAt(x, y, z))) continue;
                    if (strata.period && (blockAt(x, y + 1, z).isAir() || blockAt(x, y - 1, z).isAir()
                        || std::ranges::any_of(directions, [&](auto const& d) { return blockAt(x+d[0], y, z+d[1]).isAir(); }))) {
                        auto const* layer = strata.at(y);
                        if (layer != &blockAt(x, y, z)) set(x, y, z, *layer);
                    }
                    if (!decorate) continue;
                    if (y < site.hallY && blockAt(x, y + 1, z).isAir()) {
                        if (pool) {
                            if (mPal.rock.contains(blockAt(x, y - 1, z))) {
                                if (sunlit && mPal.clay) set(x, y - 1, z, *mPal.clay);
                                else if (landing < 2.5f) set(x, y - 1, z, *mPal.water);
                            }
                            set(x, y, z, *mPal.water);
                        } else if (mPal.moss) {
                            set(x, y, z, *mPal.moss);
                            if (sunlit && roll % 13 == 0) placePlant(x, y + 1, z, mPal.azalea);
                            else if (sunlit && roll % 17 == 0) placePlant(x, y + 1, z, mPal.dripleaf);
                        }
                    } else if (y > site.hallY && roll % 20 == 0 && mPal.berryVine && blockAt(x, y - 1, z).isAir()) {
                        set(x, y - 1, z, *(sunlit && mPal.sporeBlossom && roll % 60 == 0 ? mPal.sporeBlossom : mPal.berryVine));
                    }
                }
            }
        }
        // 只有东侧洞唇所属区块放一个泉眼。沿实际岩壁找出口，确认下方有落差。
        int const lip = site.x + 7 - mMinX, z = site.z - mMinZ;
        if (!site.waterfall || !mPal.water || lip < 0 || lip >= 16 || z < 0 || z >= 16) return;
        for (int x = std::max(0, lip - 3); x <= std::min(15, lip + 4); ++x) {
            auto const& c = col(x, z);
            if (!c.valid || c.liquid || c.blocked) continue;
            int const lowest = std::max(static_cast<int>(site.hallY + site.hallHeight), c.y - 24);
            for (int y = c.y - 1; y >= lowest; --y) {
                if (!mPal.ground.contains(blockAt(x, y, z)) || !mPal.ground.contains(blockAt(x, y + 1, z))
                    || !blockAt(x - 1, y, z).isAir()) continue;
                bool clear = true;
                for (int dy = 1; dy <= 8; ++dy) {
                    if (!blockAt(x - 1, y - dy, z).isAir()) { clear = false; break; }
                }
                if (clear) {
                    set(x, y, z, *mPal.water);
                    return;
                }
            }
        }
    }

    // 崖壁瀑布：在落差 ≥ 8 的崖顶列，于崖面下两格处放一个水源，三面与上方均为实心岩体，只从崖面流出。
    // 火山锥上改为熔岩瀑布。
    void placeWaterfall() {
        auto const& dcfg = mConfig.decoration;
        uint32_t const h = chunkHash(2);
        // 预筛上限同时计入桌山倍率和迎风坡增湿，不能提前丢掉湿坡候选。
        constexpr float rainBoost = 0.72f;
        if (h % 100 >= 3.0f * (1 + rainBoost) * dcfg.waterfallChance) {
            return;
        }
        int const start = static_cast<int>(noise::rehash(h, 1) % 256);
        for (int i = 0; i < 256; ++i) {
            int const k = (start + i) % 256;
            int const x = k / 16;
            int const z = k % 16;
            if (x < 1 || x > 14 || z < 1 || z > 14) {
                continue;
            }
            ColumnInfo const& c = mCols[idx(x, z)];
            float const multiplier = c.kind == Kind::Tepui ? 3.0f : c.kind == Kind::Fjord ? 2.0f
                                   : c.kind == Kind::Alpine ? 1.5f : 1.0f;
            float const moisture = c.probe.volcanic > 0.4f ? 1.0f : 1 + rainBoost * c.probe.rain;
            if (h % 100 >= multiplier * moisture * dcfg.waterfallChance || !c.valid || c.liquid || nearBlockedColumn(x, z)
                || (c.probe.nonVanilla < 0.5f && !isRockyBiome(c.biome) && c.kind != Kind::Fjord)) {
                continue;
            }
            constexpr int dirs[4][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}};
            for (auto const& dir : dirs) {
                int const nx = x + dir[0];
                int const nz = z + dir[1];
                if (c.y - mCols[idx(nx, nz)].y < 8) {
                    continue;
                }
                int const sy = c.y - 2;
                if (!blockAt(nx, sy, nz).isAir()) {
                    continue;
                }
                auto const& self  = blockAt(x, sy, z);
                auto const& above = blockAt(x, sy + 1, z);
                bool const  rocky = [&](::Block const& b) {
                    return mPal.rock.contains(b) || mPal.soil.contains(b) || mPal.sand.contains(b);
                }(self);
                if (!rocky || !mRegion.isSolidBlockingBlock(pos(x, sy + 1, z)) || above.isAir()) {
                    continue;
                }
                bool sealed = true;
                for (auto const& other : dirs) {
                    if (other[0] == dir[0] && other[1] == dir[1]) {
                        continue;
                    }
                    if (!mRegion.isSolidBlockingBlock(pos(x + other[0], sy, z + other[1]))) {
                        sealed = false;
                        break;
                    }
                }
                if (!sealed) {
                    continue;
                }
                ::Block const* fluid = c.probe.volcanic > 0.4f && mPal.lava ? mPal.lava : mPal.water;
                if (fluid) {
                    set(x, sy, z, *fluid);
                }
                return;
            }
        }
    }
};

// 同一轮原版装饰可以在邻块种树。按树根所属区块缓存地表采样，
// 生命周期限于本线程的装饰调用，不影响玩家种树或催熟树苗。
struct TreePlacementArea {
    ::ChunkViewSource& view;
    core::GeneratorBinding binding;
    std::shared_ptr<Config const> const& config;
    std::optional<::BlockSource> region;
    ::LevelChunk* sampledChunk{};
    std::unique_ptr<ChunkDecorator> sampled;

    bool allows(::IBlockWorldGenAPI const& target, ::BlockPos const& foot) {
        if (foot.y <= target.getMinHeight()) return false;
        auto const& base = target.getBlock({foot.x, foot.y - 1, foot.z});
        if (palette().barrenTreeBase.contains(base)) return false;
        if (!region) region.emplace(*view.mLevel, *view.mDimension, view, false, true, false, false);
        auto* chunk = region->getChunkAt(foot);
        if (!chunk) return true;
        if (sampledChunk != chunk) {
            sampledChunk = chunk;
            sampled = std::make_unique<ChunkDecorator>(*chunk, *region, binding.seed, binding.noises, config);
            sampled->prepareTreeSites();
        }
        return sampled->allowsTreeAt(foot);
    }
};

thread_local TreePlacementArea* treePlacementArea = nullptr;

LL_TYPE_INSTANCE_HOOK(
    TreeDecorationScopeHook, ::ll::memory::HookPriority::Normal, ::OverworldGenerator,
    &OverworldGenerator::$decorationPostProcessChunk, bool, ::ChunkViewSource& view
) {
    auto const config = ConfigManager::getInstance().snapshot();
    if (!config->enabled || !config->decoration.enabled) return origin(view);
    auto const& ctx = core::WorldContext::getInstance();
    auto binding = ctx.find(this);
    if (!binding) binding = core::GeneratorBinding{ctx.latestSeed(core::DimensionKind::Overworld)};
    TreePlacementArea area{view, *binding, config};
    struct RestoreScope {
        TreePlacementArea* previous;
        ~RestoreScope() { treePlacementArea = previous; }
    } restore{std::exchange(treePlacementArea, &area)};
    return origin(view);
}

using TreePositionCheck = bool (*)(::IBlockWorldGenAPI const&, ::BlockPos const&, ::TreeHelper::TreeParams const&);
LL_STATIC_HOOK(
    NaturalTreePositionHook, ::ll::memory::HookPriority::Normal,
    static_cast<TreePositionCheck>(&::TreeHelper::isValidTreePosition), bool,
    ::IBlockWorldGenAPI const& target, ::BlockPos const& pos, ::TreeHelper::TreeParams const& params
) {
    return origin(target, pos, params) && (!treePlacementArea || treePlacementArea->allows(target, pos));
}

LL_STATIC_HOOK(
    NaturalTreeSpawnHook, ::ll::memory::HookPriority::Normal, &::TreeHelper::prepareSpawn, bool,
    ::IBlockWorldGenAPI const& target, ::BlockPos const& pos, int height,
    ::std::vector<::BlockDescriptor> const& growOn, ::std::vector<::BlockDescriptor> const& growThrough
) {
    return origin(target, pos, height, growOn, growThrough)
        && (!treePlacementArea || treePlacementArea->allows(target, pos));
}

// 此入口紧随整个 BiomeSurfaceSystem，所有专用 SurfaceBuilder 都已完成，加载期特征尚未落块。
LL_TYPE_INSTANCE_HOOK(TerrainSurfaceHook, ll::memory::HookPriority::Normal, OverworldGenerator,
    &OverworldGenerator::$decorateWorldGenLoadChunk, void, Biome const& biome, LevelChunk& chunk,
    BlockVolumeTarget& target, Random& random, ChunkPos const& cp) {
    auto cfg = ConfigManager::getInstance().snapshot();
    if (cfg->enabled && cfg->decoration.enabled) {
        auto binding = core::WorldContext::getInstance().find(this);
        TerrainVolume volume(target.mBlockVolume);
        if (binding && volume.isChunk()) {
            bool const blending = chunkPosNeedsBlending(cp);
            if (!blending) {
                bool const paintRiverBars = cfg->overworld.enabled && cfg->overworld.canyonDepth > 0;
                SurfacePainter(chunk, volume, *binding, cfg, paintRiverBars).run();
            }
        }
    }
    origin(biome, chunk, target, random, cp);
}

LL_TYPE_INSTANCE_HOOK(
    TerrainDecorationHook,
    ::ll::memory::HookPriority::Normal,
    ::OverworldGeneratorMultinoise,
    &OverworldGeneratorMultinoise::$decorateWorldGenPostProcess,
    void,
    ::Biome const& biome,
    ::LevelChunk& chunk,
    ::BlockSource& region,
    ::Random& random
) {
    origin(biome, chunk, region, random);
    auto const config = ConfigManager::getInstance().snapshot();
    if (config->enabled && config->decoration.enabled) {
        auto const& ctx     = core::WorldContext::getInstance();
        auto const  binding = ctx.find(this);
        uint64_t const seed = binding ? binding->seed : ctx.latestSeed(core::DimensionKind::Overworld);
        auto const* noises = binding ? binding->noises : nullptr;
        auto const& cp = chunk.mPosition.get();
        if (!chunkPosNeedsBlending(cp)) {
            auto const breach = noises
                ? BreachSite::sample(config, cp.x * 16, cp.z * 16, seed, *noises) : std::nullopt;
            ChunkDecorator{chunk, region, seed, noises, config}.run(breach);
        }
    }
    if (config->enabled && config->overworld.enabled && config->overworld.villages) {
        if (auto binding = core::WorldContext::getInstance().find(this))
            decorateVillages(*this, region, chunk.mPosition.get(), binding->seed);
    }
}

} // namespace

void registerTerrainDecorationHook() {
    registerStrongholdHook();
    registerVillageResidentHooks();
    registerHighWaterHook();
    TerrainSurfaceHook::hook();
    NaturalTreePositionHook::hook();
    NaturalTreeSpawnHook::hook();
    TreeDecorationScopeHook::hook();
    TerrainDecorationHook::hook();
}

void unregisterTerrainDecorationHook() {
    TerrainDecorationHook::unhook();
    unregisterStrongholdHook();
    unregisterVillageResidentHooks();
    TreeDecorationScopeHook::unhook();
    NaturalTreeSpawnHook::unhook();
    NaturalTreePositionHook::unhook();
    TerrainSurfaceHook::unhook();
    unregisterHighWaterHook();
}

} // namespace terra_reshape::worldgen
