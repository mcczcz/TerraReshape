#pragma once

#include <bitset>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

class BlockSource;
class ChunkPos;
class OverworldGeneratorMultinoise;
class Dimension;

namespace terra_reshape::worldgen {

namespace village {
struct Plan;
}

struct VillageChunk {
    std::vector<std::shared_ptr<village::Plan const>> plans;
    std::bitset<256> treeClearance;

    bool excludesTree(int x, int z) const { return treeClearance[(x & 15) * 16 + (z & 15)]; }
    void place(BlockSource& region, ChunkPos const& chunk) const;
};

VillageChunk planVillages(
    OverworldGeneratorMultinoise& generator,
    BlockSource&                  region,
    ChunkPos const&               chunk,
    uint64_t                      seed
);
struct VillageTemplates {
    int loaded{}, total{};
};
VillageTemplates inspectVillageTemplates(bool report);
bool registerVillageResidentHooks();
void unregisterVillageResidentHooks();
struct VillageLocation {
    int x, y, z;
    bool generated;
};
std::optional<VillageLocation> locateVillage(Dimension& dimension, uint64_t seed, int x, int z, std::string_view style);

} // namespace terra_reshape::worldgen
