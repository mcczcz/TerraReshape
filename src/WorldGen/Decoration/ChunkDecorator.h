#pragma once

#include "WorldGen/Decoration/TerrainColumns.h"

#include "WorldGen/Overworld/CaveOverhaul.h"
#include "WorldGen/Overworld/Villages.h"
#include "mc/world/level/BlockSource.h"

#include <optional>
#include <utility>
#include <vector>

class OverworldGeneratorMultinoise;

namespace terra_reshape::worldgen::decoration {

enum class TreeKind { Oak, Birch, Spruce, Jungle, Acacia };
enum class TreeForm { Upright, Windswept, Spreading, Giant, Forked, Umbrella, Tiered, Shrub, Willow, Baobab };

class ChunkDecorator : private TerrainColumns {
public:
    ChunkDecorator(LevelChunk& chunk, BlockSource& region, uint64_t seed, OverworldNoises3d const* noises,
                   std::shared_ptr<Config const> const& config, VillageChunk const* village = nullptr)
    : TerrainColumns(chunk, seed, noises, config), mRegion(region), mVillage(village) {}

    void run(std::optional<BreachSite> const& breach);
    void placeWaysideSite(::OverworldGeneratorMultinoise& generator);
    void prepareTreeSites() { scanColumns(); }
    bool allowsTreeAt(::BlockPos const& foot);

private:
    ::BlockSource& mRegion;
    VillageChunk const* mVillage;
    std::optional<std::array<float, 2>> mFallDirection;

    [[nodiscard]] ::BlockPos pos(int x, int y, int z) const { return ::BlockPos{mMinX + x, y, mMinZ + z}; }

    [[nodiscard]] ::Block const& blockAt(int x, int y, int z) const { return mRegion.getBlock(pos(x, y, z)); }

    void set(int x, int y, int z, ::Block const& block) {
        mRegion.setBlockAndRetainCompatibleBlockActor(pos(x, y, z), block, 3);
    }

    [[nodiscard]] uint32_t chunkHash(uint32_t salt) const {
        return noise::cellHash2D(mChunkX, mChunkZ, noise::deriveSeed(mSeed, 0xDEC1000ull + salt));
    }

    bool nearBlockedColumn(int x, int z) const {
        return col(x - 1, z).blocked || col(x + 1, z).blocked || col(x, z - 1).blocked || col(x, z + 1).blocked;
    }

    int groundSlope(int x, int z) const {
        int const y = col(x, z).y;
        return std::max({std::abs(y - col(x - 1, z).y), std::abs(y - col(x + 1, z).y),
                         std::abs(y - col(x, z - 1).y), std::abs(y - col(x, z + 1).y)});
    }

    void scanGround(int x, int z, ColumnInfo& c);
    void scanColumns();
    void sampleForestEdge();
    int bankDirection(int x, int z) const;
    std::pair<double, double> windCoords(int x, int z) const;

    void placePlant(int x, int y, int z, ::Block const* plant);
    void placeCliffVines(int x, int z);
    void placeDrownedSnag(int x, int z);
    void placeMarinePlants(int x, int z, ColumnInfo const& c);
    void placeWaterPlants(int x, int z, ColumnInfo const& c);
    void placeVegetation(int x, int z);

    static bool woodland(std::string_view biome) {
        return containsAny(biome, {"forest", "birch", "taiga", "grove", "jungle"});
    }
    static bool woodland(ColumnInfo const& c) { return woodland(c.biome); }

    struct TreeVoxel { int x, y, z; ::Block const* block; };
    float canopyRetention(int x, int z) const;
    void removeHighTrees(int x, int z);
    void placeGroveTree();
    void tryGroveTree(uint32_t h, bool companion);
    bool acceptsRoot(int x, int y, int z) const;
    void planSideRoots(std::vector<TreeVoxel>& tree, int x, int z, ::Block const* log, bool thick, uint32_t h) const;
    void decorateForestFloor(int x, int z, bool redwood);
    bool placeStandingTree(int x, int z, TreeKind kind, TreeBlocks blocks, TreeForm form, int height,
                           int const (&dir)[2]);

    void placeDunes();
    void placeBankBoulder();
    void placeBoulder(int x, int z);
    void placeRockfall(int x, int z);
    void decorateBreach(BreachSite const& site);
    void placeWaterfall();
};

} // namespace terra_reshape::worldgen::decoration
