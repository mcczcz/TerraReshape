#pragma once

#include <cstdint>
#include <memory>

class BiomeRegistry;
class BiomeSource;
class DimensionHeightRange;
class OverworldGeneratorMultinoise;
struct OverworldNoises3d;

namespace terra_reshape::worldgen {

std::unique_ptr<BiomeSource> wrapTerrainBiomes(
    std::unique_ptr<BiomeSource> source, OverworldGeneratorMultinoise& owner, uint64_t seed,
    OverworldNoises3d const& noises, BiomeRegistry const& registry, DimensionHeightRange const& range
);
void applyBiomeSpawns(BiomeRegistry& registry);
bool enableTerrainBiomes();
struct BiomeStatus {
    bool hooks{};
    int loaded{}, total{};
};
BiomeStatus terrainBiomeStatus();
void disableTerrainBiomes();
bool restoreTerrainBiomeSources();

} // namespace terra_reshape::worldgen
