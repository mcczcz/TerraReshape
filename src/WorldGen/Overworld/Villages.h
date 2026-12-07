#pragma once

#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>

class BlockSource;
class ChunkPos;
class OverworldGeneratorMultinoise;
class Dimension;

namespace terra_reshape::worldgen {

void decorateVillages(
    OverworldGeneratorMultinoise& generator,
    BlockSource&                  region,
    ChunkPos const&               chunk,
    uint64_t                      seed
);
void registerVillageResidentHooks();
void unregisterVillageResidentHooks();
struct VillageLocation {
    int x, y, z;
    bool generated;
};
std::optional<VillageLocation> locateVillage(Dimension& dimension, uint64_t seed, int x, int z, std::string_view style);

} // namespace terra_reshape::worldgen
