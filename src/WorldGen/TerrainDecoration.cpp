#include "WorldGen/TerrainDecoration.h"

#include "Config/Config.h"
#include "Core/Noise/Noise.h"
#include "Core/WorldContext.h"
#include "WorldGen/Overworld/MacroTerrain.h"
#include "WorldGen/Overworld/Hydrology.h"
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
#include <ranges>
#include <string_view>
#include <vector>

namespace terra_reshape::worldgen {

namespace {

// perlin2D 输出近似正态分布的标准差（离线采样测得），用于把百分比换算成噪声阈值。
constexpr float kPerlinSigma = 0.238f;
constexpr int   kSeaLevel    = 63;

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
        "lily_of_the_valley", "sunflower", "lilac", "rose_bush", "peony", "red_flower", "yellow_flower"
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

enum class TreeKind { Oak, Birch, Spruce };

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
    std::vector<::Block const*> meadowFlowers;
    BlockSet plantSoil;
    BlockSet barrenTreeBase;
    TreeBlocks oak{}, birch{}, spruce{};
    ::Block const* moss = nullptr;
    ::Block const* mud = nullptr;
    ::Block const* podzol = nullptr;
    ::Block const* coarseDirt = nullptr;
    ::Block const* calcite = nullptr;
    ::Block const* diorite = nullptr;
    ::Block const* mossyCobble = nullptr;
    ::Block const* cobble = nullptr;
    ::Block const* basalt{}, *obsidian{}, *ash{}, *saltCrust{}, *blackstone{};
    ::Block const* andesite{}, *deepslate{}, *sandstone{}, *redSandstone{};

    std::vector<::Block const*> strataStone;
    std::vector<::Block const*> strataDry;
    std::vector<::Block const*> volcanic;
    std::vector<::Block const*> scree;
    std::vector<::Block const*> alpineRock;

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
    p.meadowFlowers = findBlocks({"minecraft:dandelion", "minecraft:oxeye_daisy", "minecraft:cornflower", "minecraft:poppy"});
    p.moss = findBlock("minecraft:moss_block");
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
    if (!p.shortGrass) {
        p.shortGrass = findBlock("minecraft:tallgrass");
    }

    p.strataStone = findBlocks(
        {"minecraft:stone",
         "minecraft:andesite",
         "minecraft:tuff",
         "minecraft:stone",
         "minecraft:calcite",
         "minecraft:diorite",
         "minecraft:granite",
         "minecraft:stone"}
    );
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
    p.scree      = findBlocks({"minecraft:gravel", "minecraft:cobblestone", "minecraft:andesite", "minecraft:gravel"});
    p.alpineRock = findBlocks({"minecraft:stone", "minecraft:andesite", "minecraft:stone", "minecraft:gravel"});
    for (auto const* materials : {&p.strataStone, &p.strataDry, &p.volcanic, &p.scree}) {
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
    return p;
}

[[nodiscard]] Palette const& palette() {
    static Palette const instance = buildPalette();
    return instance;
}

[[nodiscard]] ::Block const* pickFrom(std::vector<::Block const*> const& list, uint32_t h) {
    return list.empty() ? nullptr : list[h % list.size()];
}

struct ColumnInfo {
    int              y      = 0;
    int              canopy = 0;
    bool             valid  = false; // 顶部为自然地面
    bool             liquid = false;
    bool             blocked = false;
    bool             shaded = false;
    bool             water = false;
    LakeColumn       lake{};
    ProvinceClimate  climate{};
    std::string_view biome;
    uint64_t         biomeHash = 0;
    LandformSurfaceProbe probe{};
};

class ChunkDecorator {
public:
    ChunkDecorator(::LevelChunk& chunk, ::BlockSource& region, uint64_t seed, OverworldNoises3d const* noises, Config const& config)
    : mChunk(chunk),
      mRegion(region),
      mPal(palette()),
      mSeed(seed),
      mNoises(noises),
      mConfig(config),
      mMinY(chunk.mMin->y),
      mMinX(chunk.mPosition->x * 16),
      mMinZ(chunk.mPosition->z * 16),
      mChunkX(chunk.mPosition->x),
      mChunkZ(chunk.mPosition->z) {}

    void run() {
        if (!mPal.stone) {
            return;
        }
        scanColumns();
        for (int x = 0; x < 16; ++x) {
            for (int z = 0; z < 16; ++z) {
                removeHighTrees(x, z);
                if (fillLake(x, z)) continue;
                decorateColumn(x, z);
                placeBoulder(x, z);
            }
        }
        placeWaterfall();
        placeDunes();
        placeGroveTree();
        if (mConfig.decoration.lowlandGrassChance > 0) {
            for (int x = 0; x < 16; ++x) {
                for (int z = 0; z < 16; ++z) placeVegetation(x, z);
            }
        }
    }

    void prepareTreeSites() { scanColumns(); }

    bool allowsTreeAt(::BlockPos const& foot) {
        int const x = foot.x - mMinX, z = foot.z - mMinZ;
        auto& c = mCols[idx(x, z)];
        if (!c.valid || c.liquid || std::abs(foot.y - 1 - c.y) > 1) return true;
        if (c.lake.interior && c.lake.bedY < c.lake.level && c.y < c.lake.level) return false;
        if (!isHighlandBiome(c.biome) && c.y >= rockLineAt(x, z)) return false;
        auto const& ground = blockAt(x, c.y, z);
        mProjectedSurface = &ground;
        decorateColumn(x, z);
        auto const* surface = mProjectedSurface;
        mProjectedSurface = nullptr;
        if (surface == &ground) return !mPal.barrenTreeBase.contains(*surface);
        return mPal.plantSoil.contains(*surface);
    }

private:
    ::LevelChunk&  mChunk;
    ::BlockSource& mRegion;
    Palette const& mPal;
    uint64_t       mSeed;
    OverworldNoises3d const* mNoises;
    Config const&  mConfig;
    int            mMinY;
    int            mMinX;
    int            mMinZ;
    int            mChunkX;
    int            mChunkZ;

    std::array<ColumnInfo, 18 * 18> mCols{};
    std::array<LandformSurfaceProbe, 25> mProbeGrid{};
    ::Block const* mProjectedSurface = nullptr;

    [[nodiscard]] static int idx(int x, int z) { return (x + 1) * 18 + z + 1; }

    [[nodiscard]] ColumnInfo const& col(int x, int z) const {
        return mCols[idx(x, z)];
    }

    [[nodiscard]] ::BlockPos pos(int x, int y, int z) const { return ::BlockPos{mMinX + x, y, mMinZ + z}; }

    [[nodiscard]] ::Block const& blockAt(int x, int y, int z) const { return mRegion.getBlock(pos(x, y, z)); }

    void set(int x, int y, int z, ::Block const& block) {
        if (mProjectedSurface) {
            if (y == col(x, z).y) mProjectedSurface = &block;
            return;
        }
        mRegion.setBlockAndRetainCompatibleBlockActor(pos(x, y, z), block, 3);
    }

    [[nodiscard]] float noiseAt(int x, int z, double scale, uint64_t salt) const {
        return noise::perlin2D((mMinX + x) / scale, (mMinZ + z) / scale, noise::deriveSeed(mSeed, salt));
    }

    [[nodiscard]] uint32_t hashAt(int x, int y, int z, uint64_t salt) const {
        return noise::rehash(noise::cellHash2D(mMinX + x, mMinZ + z, noise::deriveSeed(mSeed, salt)), static_cast<uint32_t>(y));
    }

    // 从高度图顶部向下扫描，跳过树冠、树干和小型植物，找到真正的自然地面；
    // 碰到建筑等未知实心方块则判为不可装饰，避免改动结构。
    void scanGround(int x, int z, ColumnInfo& c) {
        if (mConfig.overworld.enabled)
            c.lake = lakeAt(mMinX + x, mMinZ + z, mSeed, mConfig.decoration.tarnChance, mNoises);
        int const top = mRegion.getHeightmapPos(pos(x, mMinY, z)).y - 1;
        c.canopy = top;
        c.y = top;
        for (; c.y >= std::max(mMinY, top - 40); --c.y) {
            auto const& block = blockAt(x, c.y, z);
            auto const& name = block.getTypeName();
            if (name.find("leaves") != std::string_view::npos) c.shaded = true;
            if (isLiquid(name)) {
                c.water = name == "minecraft:water" || name == "minecraft:flowing_water";
                c.liquid = true;
                break;
            }
            if (mPal.ground.contains(block)) {
                c.valid = true;
                break;
            }
            if (!block.isAir() && !isTreePart(name) && mRegion.isSolidBlockingBlock(pos(x, c.y, z))) {
                c.blocked = true;
                break;
            }
        }
    }

    void scanColumns() {
        std::array<ProvinceClimate, 25> climates{};
        if (mNoises) {
            for (int i = 0; i < 5; ++i)
                for (int j = 0; j < 5; ++j)
                    climates[i * 5 + j] = sampleProvinceClimate(*mNoises, mSeed, mMinX + 4 * i, mMinZ + 4 * j);
        }
        if (mNoises && mConfig.overworld.enabled && (mConfig.landforms.enabled || mConfig.coast.enabled)) {
            for (int i = 0; i < 5; ++i) {
                for (int j = 0; j < 5; ++j) {
                    float const offset = mNoises->computeNoiseValues({mChunkX * 4 + i, mChunkZ * 4 + j}).offset;
                    mProbeGrid[i * 5 + j] = probeLandformSurface(mConfig, mMinX + 4 * i, mMinZ + 4 * j, mSeed, offset, mNoises);
                }
            }
        }
        for (int x = 0; x < 16; ++x) {
            for (int z = 0; z < 16; ++z) {
                ColumnInfo& c = mCols[idx(x, z)];
                scanGround(x, z, c);
                auto const localY = static_cast<short>(std::clamp(c.y - mMinY, 0, 32767));
                auto const& biome = mChunk.getBiome({static_cast<uchar>(x), ::ChunkLocalHeight{localY}, static_cast<uchar>(z)});
                c.biomeHash = biome.mHash->getHash();
                c.biome = biome.mHash->getString();
                float const fx = (x % 4) * 0.25f, fz = (z % 4) * 0.25f;
                for (int i = 0; i < 2; ++i) {
                    for (int j = 0; j < 2; ++j) {
                        float const w = (i ? fx : 1.0f - fx) * (j ? fz : 1.0f - fz);
                        auto const index = (x / 4 + i) * 5 + z / 4 + j;
                        auto const& p = mProbeGrid[index];
                        c.climate.cold += w * climates[index].cold;
                        c.climate.hotDry += w * climates[index].hotDry;
                        c.climate.wet += w * climates[index].wet;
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
                        c.probe.bare += w * p.bare;
                        c.probe.scrub += w * p.scrub;
                        c.probe.talus += w * p.talus;
                        c.probe.foldRidge += w * p.foldRidge;
                        c.probe.foldDip += w * p.foldDip;
                    }
                }
                c.probe.dominant = dominantLandform(c.probe.weights);
            }
        }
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

    // 移除地面上方的小型植物（含双格高植物），避免地面换材质后植物悬空或掉落。
    void clearCover(int x, int y, int z) {
        if (mProjectedSurface) return;
        for (int yy = y + 2; yy > y; --yy) {
            auto const& block = blockAt(x, yy, z);
            if (block.isAir() || isLiquid(block.getTypeName()) || isTreePart(block.getTypeName())
                || mRegion.isSolidBlockingBlock(pos(x, yy, z))) {
                continue;
            }
            if (auto const* air = findAir()) {
                set(x, yy, z, *air);
            }
        }
    }

    [[nodiscard]] static ::Block const* findAir() {
        static ::Block const* const air = findBlock("minecraft:air");
        return air;
    }

    // 从 yTop 向下替换 depth 层，只替换 replaceable 中的方块。
    void paint(int x, int yTop, int z, int depth, ::Block const* block, std::initializer_list<BlockSet const*> replaceable) {
        if (!block) {
            return;
        }
        clearCover(x, yTop, z);
        for (int yy = yTop; yy > yTop - depth; --yy) {
            auto const& current = blockAt(x, yy, z);
            if (std::ranges::any_of(replaceable, [&](BlockSet const* s) { return s->contains(current); })) {
                set(x, yy, z, *block);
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
        auto const& climate = col(x, z).climate;
        return mConfig.decoration.snowLineY + 22.0f * climate.hotDry - 28.0f * climate.cold - 7.0f * climate.wet
             + 16.0f * exposureAt(x, z) + 10.0f * noiseAt(x, z, 70.0, 0xDEC0002ull);
    }

    float rockLineAt(int x, int z) const {
        auto const& climate = col(x, z).climate;
        float const rock = mConfig.decoration.rockLineY - 19.0f * climate.cold + 13.0f * climate.wet
                         + 7.0f * climate.hotDry + 10.0f * exposureAt(x, z) + 9.0f * noiseAt(x, z, 75.0, 0xDEC0006ull);
        return std::min(rock, snowLineAt(x, z) - 4.0f);
    }

    bool watersideAt(int x, int z) const {
        int const y = col(x, z).y;
        for (int dx = -1; dx <= 1; ++dx) {
            for (int dz = -1; dz <= 1; ++dz) {
                auto const& n = col(x + dx, z + dz);
                if (n.water && std::abs(n.y - y) <= 3) return true;
                if (n.lake.interior && n.lake.bedY < n.lake.level && n.y < n.lake.level
                    && std::abs(n.lake.level - y) <= 3) return true;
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

    void paintStrata(int x, int z, int top, int bottom, std::vector<::Block const*> const& bands, float dip = 0.0f) {
        float const warp = dip + 5.0f * noiseAt(x, z, 60.0, 0xDEC0003ull);
        for (int yy = top; yy >= bottom; --yy) {
            auto const& current = blockAt(x, yy, z);
            if (!mPal.rock.contains(current) && !mPal.soil.contains(current) && !mPal.sand.contains(current)) continue;
            auto const band = static_cast<int32_t>(std::floor((static_cast<float>(yy) + warp) / 3.0f));
            if (auto const* block = pickFrom(bands, noise::cellHash2D(band, 0, noise::deriveSeed(mSeed, 0xDEC0008ull)))) {
                set(x, yy, z, *block);
            }
        }
    }

    void decorateColumn(int x, int z) {
        auto const& dcfg = mConfig.decoration;
        ColumnInfo const& c = mCols[idx(x, z)];
        if (!c.valid || c.liquid) {
            return;
        }
        int const y      = c.y;
        int const worldX = mMinX + x;
        int const worldZ = mMinZ + z;

        int const n[4] = {col(x - 1, z).y, col(x + 1, z).y, col(x, z - 1).y, col(x, z + 1).y};
        int       slope = 0;
        int       drop  = 0;
        int       rise  = 0;
        for (int ny : n) {
            slope = std::max(slope, std::abs(y - ny));
            drop  = std::max(drop, y - ny);
            rise  = std::max(rise, ny - y);
        }
        int const minNeighbor = std::min({n[0], n[1], n[2], n[3]});

        auto const& ground   = blockAt(x, y, z);
        bool const  isSnow   = mPal.snow && &ground.getBlockType() == &mPal.snow->getBlockType();
        bool const  isSoil   = mPal.soil.contains(ground) && !isSnow;
        bool const  isSand   = mPal.sand.contains(ground);
        auto const& probe    = c.probe;
        bool const  highland = isHighlandBiome(c.biome);
        bool const  dry      = isDryBiome(c.biome);
        auto const& sediment = probe.deposits;
        float const patch = noiseAt(x, z, 22.0, 0xD304u);
        if (sediment.spring > 0.22f || sediment.braid > 0.36f) {
            bool const spring = sediment.spring > 0.22f;
            bool const wet = spring ? sediment.spring > 0.67f : sediment.braid > 0.51f;
            if (wet && mPal.water && minNeighbor >= y && !nearBlockedColumn(x, z)
                && mPal.ground.contains(blockAt(x, y - 1, z)) && !c.shaded) {
                clearCover(x, y, z);
                set(x, y, z, *mPal.water);
                if (!mProjectedSurface) mCols[idx(x, z)].liquid = true;
            } else {
                auto const* material = spring ? (patch > 0.02f ? mPal.calcite : mPal.mud) : mPal.gravel;
                paint(x, y, z, 2, material, {&mPal.soil, &mPal.rock, &mPal.sand});
                float const joint = noiseAt(x, z, 4.5, 0xD359u);
                if (spring && !wet && joint > 0.28f && mPal.basalt && slope <= 2 && !nearBlockedColumn(x, z)) {
                    int const height = 1 + static_cast<int>((joint - 0.28f) * 8);
                    for (int dy = 1; dy <= height && y + dy < mRegion.getMaxHeight() && blockAt(x, y + dy, z).isAir(); ++dy)
                        set(x, y + dy, z, *mPal.basalt);
                }
            }
            return;
        }
        if (probe.shorePlatform > 0.40f && y < kSeaLevel + 9) {
            paint(x, y, z, 2, patch > 0.18f ? mPal.gravel : mPal.andesite, {&mPal.soil, &mPal.rock, &mPal.sand});
            return;
        }
        if (probe.duneCoast > 0.25f && y < kSeaLevel + 12 && slope <= 2 && !isSnow) {
            paint(x, y, z, 2, mPal.duneSand, {&mPal.soil, &mPal.rock, &mPal.sand});
            return;
        }

        if (probe.cove > 0.4f && y >= kSeaLevel - 1 && y <= kSeaLevel + 4 && slope <= 2 && !isSnow) {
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
        if (slope <= 2 && !isSnow && (watersideAt(x, z) || (c.lake.bank > 0.35f && std::abs(y - c.lake.level) <= 3))) {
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
            clearCover(x, y, z);
            paintStrata(x, z, y, std::clamp(minNeighbor + 1, y - 40, y), mPal.strataDry);
            return;
        }

        // 1. 火山：锥体铺玄武岩、黑石、凝灰岩，火口中心积熔岩湖，火口内壁为岩浆块。
        if (dcfg.volcanicSurface && probe.volcanic > 0.3f) {
            bool const interior = x >= 1 && x <= 14 && z >= 1 && z <= 14;
            if (probe.crater > 0.55f && mPal.lava && interior && minNeighbor >= y) {
                clearCover(x, y, z);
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

        // 2. 高度带：被抬高的低地群系（例如 Y=230 的 plains）补雪线与裸岩带，原版高地群系保持原样。
        if (!highland) {
            float const snowY = snowLineAt(x, z);
            if (static_cast<float>(y) >= snowY) {
                if (slope >= 3) {
                    paint(x, y, z, 3, mPal.stone, {&mPal.soil, &mPal.sand});
                } else {
                    paint(x, y, z, static_cast<float>(y) >= snowY + 10.0f ? 2 : 1, mPal.snow, {&mPal.soil, &mPal.sand});
                }
                return;
            }
            float const rockY = rockLineAt(x, z);
            if (static_cast<float>(y) >= rockY && slope >= 2 && (isSoil || isSand)) {
                paint(x, y, z, 3, pickFrom(mPal.alpineRock, hashAt(x, y, z, 0xDEC0007ull)), {&mPal.soil, &mPal.sand});
                return;
            }
        }

        // 3. 海崖顶上的沙滩群系：沙子换成草皮与泥土，陡处直接露岩。
        if (isSand && y >= kSeaLevel + 6 && c.biome.find("beach") != std::string_view::npos) {
            if (slope >= 3) {
                paint(x, y, z, 3, mPal.stone, {&mPal.sand});
            } else {
                paint(x, y, z, 1, mPal.grassBlock, {&mPal.sand});
                paint(x, y - 1, z, 2, mPal.dirt, {&mPal.sand});
            }
            return;
        }

        bool const reshaped = probe.nonVanilla > 0.5f;

        if (probe.dominant == Landform::Karst && (slope >= 2 || patch > 0.12f)) {
            auto const* block = slope <= 1 ? mPal.moss : (patch > 0.0f ? mPal.calcite : mPal.diorite);
            paint(x, y, z, 2, block, {&mPal.soil, &mPal.rock});
            return;
        }
        if (probe.dominant == Landform::Basin && slope <= 1 && isSoil) {
            auto const* bed = patch > 0.18f ? mPal.clay : mPal.mud;
            paint(x, y, z, 2, bed, {&mPal.soil});
            return;
        }
        if (probe.dominant == Landform::Plateau && isSoil && slope <= 2 && std::abs(patch) > 0.15f) {
            paint(x, y, z, 1, patch > 0.0f ? mPal.coarseDirt : mPal.podzol, {&mPal.soil});
            return;
        }
        if (dcfg.strataBands && probe.dominant == Landform::Folded && probe.foldRidge > 0.27f) {
            paintStrata(x, z, y, std::clamp(minNeighbor + 1, y - 40, y), mPal.strataStone, probe.foldDip);
            return;
        }
        // 4. 岩层条带：崖壁露出面按高度分层换材质，层界随噪声起伏；干旱群系用陶瓦色带。
        if (dcfg.strataBands && reshaped && drop >= 5) {
            auto const& bands  = dry && !mPal.strataDry.empty() ? mPal.strataDry : mPal.strataStone;
            int const   bottom = std::max(minNeighbor + 1, y - 40);
            int const   top    = slope >= 4 ? y : y - 1;
            paintStrata(x, z, top, bottom, bands);
        }

        // 5. 碎石坡：陡崖脚下堆积碎石、圆石与安山岩。
        if ((reshaped || isRockyBiome(c.biome)) && rise >= 5 && isSoil
            && static_cast<int>(placementRoll(worldX, worldZ, mSeed, c.biomeHash, 0x5Cu)) < dcfg.screeChance) {
            paint(x, y, z, 2, pickFrom(mPal.scree, hashAt(x, y, z, 0xDEC0004ull)), {&mPal.soil});
            return;
        }

        // 6. 岩石露头：按噪声成片出现，而不是逐格随机散点；chance 近似为陡坡上的露头面积比例。
        float const rockFraction  = std::clamp(dcfg.hillsideRockChance, 0, 100) / 100.0f;
        float const rockThreshold = kPerlinSigma * 1.6f * (1.0f - 2.0f * rockFraction);
        if (slope >= 2 && (isRockyBiome(c.biome) || isSteepProvince(probe)) && isSoil) {
            float const patch = noise::perlin2D(worldX / 7.0, worldZ / 7.0, noise::deriveSeed(mSeed, 0xDEC0001ull));
            // 越陡越容易露出岩石。
            if (patch > rockThreshold - 0.06f * static_cast<float>(std::min(slope, 6) - 2)) {
                paint(x, y, z, 1, mPal.stone, {&mPal.soil});
                return;
            }
        }

    }

    void placeVegetation(int x, int z) {
        auto const& c = col(x, z);
        if (!c.valid || c.liquid || !allowsGrass(c.biome) || nearBlockedColumn(x, z)
            || c.y >= snowLineAt(x, z) || groundSlope(x, z) > 2) return;
        auto const above = pos(x, c.y + 1, z);
        if (!mRegion.getBlock(above).isAir() || !mPal.plantSoil.contains(blockAt(x, c.y, z))) return;

        // 连续的疏密斑块跨过区块边界，裸地与灌丛权重再调节当地覆盖率。
        float const patch = noise::smoothstep(-0.28f, 0.32f, noiseAt(x, z, 25.0, 0xD310u));
        float const density = (1.0f - c.probe.bare) * (1.0f + c.probe.scrub) * noise::lerp(0.08f, 1.9f, patch);
        if (placementRoll(mMinX + x, mMinZ + z, mSeed, c.biomeHash, 0x72u)
            >= mConfig.decoration.lowlandGrassChance * density) return;

        auto const roll = hashAt(x, c.y, z, 0xD311u) % 100;
        constexpr int sides[][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}};
        bool const waterside = std::ranges::any_of(sides, [&](auto const& side) {
            int const nx = x + side[0], nz = z + side[1];
            if (!col(nx, nz).liquid) return false;
            auto const& name = blockAt(nx, c.y, nz).getTypeName();
            return name == "minecraft:water" || name == "minecraft:flowing_water";
        });
        auto const* plant = mPal.shortGrass;
        bool const swamp = containsAny(c.biome, {"swamp", "mangrove"});
        if (waterside && roll < 55) {
            plant = mPal.reeds;
        } else if (swamp && roll < 14) {
            plant = mPal.orchid;
        } else if (c.shaded || waterside || swamp || containsAny(c.biome, {"taiga", "jungle"})) {
            if (roll < 70) plant = mPal.fern;
        } else if (containsAny(c.biome, {"plains", "meadow", "forest", "cherry"}) && roll < 52 && patch > 0.62f
                   && !mPal.meadowFlowers.empty()) {
            float const band = noise::smoothstep(-0.35f, 0.35f, noiseAt(x, z, 40.0, 0xD312u));
            auto const count = mPal.meadowFlowers.size();
            plant = mPal.meadowFlowers[std::min(static_cast<size_t>(band * count), count - 1)];
        }
        if (plant && plant->canSurvive(mRegion, above)) set(x, c.y + 1, z, *plant);
    }

    [[nodiscard]] uint32_t chunkHash(uint32_t salt) const {
        return noise::cellHash2D(mChunkX, mChunkZ, noise::deriveSeed(mSeed, 0xDEC1000ull + salt));
    }

    // 从树梢向下计层。橡树在侧枝末端形成第二个叶团，云杉的宽窄层交替。
    static ::Block const* treeBlock(TreeKind kind, TreeBlocks blocks, int dx, int dz, int belowTip,
                                    int dirX, int dirZ) {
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

    void placeGroveTree() {
        if (mConfig.decoration.groveTreeChance <= 0) return;
        uint32_t const h = chunkHash(0x310);
        tryGroveTree(h, false);
        for (uint32_t i = 1; i <= 3; ++i) tryGroveTree(noise::rehash(h, 20 + i), true);
    }

    void tryGroveTree(uint32_t h, bool companion) {
        int const x = 3 + h % 10, z = 3 + noise::rehash(h, 1) % 10;
        auto const& c = col(x, z);
        float const timber = rockLineAt(x, z);
        if (!c.valid || c.liquid || c.shaded || c.y >= timber
            || groundSlope(x, z) > 2 || nearBlockedColumn(x, z)
            || !mPal.plantSoil.contains(blockAt(x, c.y, z))) return;
        bool const exposed = c.y > timber - 15 && (isRockyBiome(c.biome) || isSteepProvince(c.probe));
        bool const conifer = exposed || (containsAny(c.biome, {"taiga", "grove"}) && !containsAny(c.biome, {"cherry", "mangrove"}));
        bool const woods = conifer || containsAny(c.biome, {"forest", "birch"});
        if (!woods && !containsAny(c.biome, {"river", "plains", "meadow"})) return;
        if (!conifer && !allowsGrass(c.biome)) return;
        float const grove = noise::smoothstep(-0.20f, 0.32f, noiseAt(x, z, 84.0, 0xD313u));
        bool const valley = watersideAt(x, z) || containsAny(c.biome, {"river"}) || c.probe.deposits.fan > 0.26f
                         || c.probe.talus > 0.20f;
        if (companion && (!valley || grove < 0.43f)) return;
        float const chance = mConfig.decoration.groveTreeChance * grove * (valley ? 2.4f : (woods ? 1.0f : 0.35f))
                           * (1.0f - c.probe.bare);
        if (noise::rehash(h, 2) % 100 >= chance) return;

        TreeKind kind = TreeKind::Oak;
        if (conifer) kind = TreeKind::Spruce;
        else if (containsAny(c.biome, {"birch"}) || noise::rehash(h, 3) % 100 < 25) kind = TreeKind::Birch;
        auto const blocks = kind == TreeKind::Spruce ? mPal.spruce : (kind == TreeKind::Birch ? mPal.birch : mPal.oak);
        if (!blocks.log || !blocks.leaves) return;
        int const baseHeight = kind == TreeKind::Spruce ? 9 : (kind == TreeKind::Birch ? 7 : 6);
        int const height = exposed ? 3 + noise::rehash(h, 4) % 3 : baseHeight + noise::rehash(h, 4) % 4;
        if (c.y + height >= mRegion.getMaxHeight()) return;
        constexpr int directions[][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}};
        auto const [u, v] = windCoords(x, z);
        double const windX = windCoords(x + 1, z).first - u, windZ = windCoords(x, z + 1).first - u;
        size_t const lee = std::abs(windX) > std::abs(windZ) ? (windX > 0 ? 1 : 0) : (windZ > 0 ? 3 : 2);
        auto const& dir = directions[exposed ? lee : noise::rehash(h, 5) % 4];
        if (!exposed && noise::rehash(h, 6) % 11 == 0) {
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
            for (int i = 0; i < length; ++i) set(x + dir[0] * i, c.y + 1, z + dir[1] * i, *log);
            return;
        }

        struct TreeVoxel { int x, y, z; ::Block const* block; };
        std::vector<TreeVoxel> tree;
        for (int dy = 1; dy <= height; ++dy) {
            int const radius = height - dy > 6 ? 0 : 3;
            for (int dx = -radius; dx <= radius; ++dx) {
                for (int dz = -radius; dz <= radius; ++dz) {
                    auto const* material = treeBlock(kind, blocks, dx, dz, height - dy, dir[0], dir[1]);
                    int const lean = exposed && dy > height / 2 ? 1 : 0;
                    if (exposed && dy == height / 2 && dx == dir[0] && dz == dir[1]) material = blocks.log;
                    if (exposed && material == blocks.leaves && dx * dir[0] + dz * dir[1] < -1) continue;
                    if (!material) continue;
                    int const px = x + dx + lean * dir[0], pz = z + dz + lean * dir[1];
                    auto const& current = blockAt(px, c.y + dy, pz);
                    if (!current.isAir() && !(dy == 1 && (&current == mPal.shortGrass || &current == mPal.fern))) return;
                    tree.push_back({px, c.y + dy, pz, material});
                }
            }
        }
        for (auto const& v : tree) {
            set(v.x, v.y, v.z, *v.block);
            if (v.block == blocks.leaves) mCols[idx(v.x, v.z)].shaded = true;
        }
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
        double const angle = 6.283185307179586 * noise::hashToUnit(static_cast<uint32_t>(noise::deriveSeed(mSeed, 0xD201u)));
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
                if ((px < 0 || px >= 16 || pz < 0 || pz >= 16) && mRegion.getChunkAt(point))
                    biome = mRegion.getBiome(point).mHash->getString();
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
        if (c.y < rockLineAt(x, z)) return;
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

    bool fillLake(int x, int z) {
        if (!mConfig.overworld.enabled || !mPal.water) return false;
        LakeColumn const& lake = col(x, z).lake;
        if (!lake.interior || lake.bedY >= lake.level) return false;
        auto& c = mCols[idx(x, z)];
        if ((!c.valid && !c.liquid) || c.y >= lake.level || nearBlockedColumn(x, z)) return false;
        if (c.valid && mPal.gravel && mPal.soil.contains(blockAt(x, c.y, z))) {
            set(x, c.y, z, *mPal.gravel);
        }
        for (int y = lake.level; y > c.y; --y) {
            auto const& block = blockAt(x, y, z);
            auto const& name = block.getTypeName();
            if (block.isAir() || isTreePart(name) || isLakeVegetation(name)) {
                set(x, y, z, *mPal.water);
            }
        }
        c.liquid = true;
        return true;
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
        auto const& center = mProbeGrid[i * 5 + j];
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

    // 崖壁瀑布：在落差 ≥ 8 的崖顶列，于崖面下两格处放一个水源，三面与上方均为实心岩体，只从崖面流出。
    // 火山锥上改为熔岩瀑布。
    void placeWaterfall() {
        auto const& dcfg = mConfig.decoration;
        uint32_t const h = chunkHash(2);
        if (static_cast<int>(h % 100) >= dcfg.waterfallChance) {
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
            if (!c.valid || c.liquid || nearBlockedColumn(x, z) || (c.probe.nonVanilla < 0.5f && !isRockyBiome(c.biome))) {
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
    Config const& config;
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
    auto const binding = core::WorldContext::getInstance().find(this);
    if (!config->enabled || !config->decoration.enabled || !binding || !binding->noises) return origin(view);
    TreePlacementArea area{view, *binding, *config};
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
        ChunkDecorator{chunk, region, seed, binding ? binding->noises : nullptr, *config}.run();
    }
}

} // namespace

void registerTerrainDecorationHook() {
    NaturalTreePositionHook::hook();
    NaturalTreeSpawnHook::hook();
    TreeDecorationScopeHook::hook();
    TerrainDecorationHook::hook();
}

void unregisterTerrainDecorationHook() {
    TerrainDecorationHook::unhook();
    TreeDecorationScopeHook::unhook();
    NaturalTreeSpawnHook::unhook();
    NaturalTreePositionHook::unhook();
}

} // namespace terra_reshape::worldgen
