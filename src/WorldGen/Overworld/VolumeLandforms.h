#pragma once

#include <cstdint>
#include <memory>
#include <vector>

struct OverworldNoises3d;
namespace terra_reshape { struct Config; }
namespace terra_reshape::worldgen {

struct DensitySculptProbe;
class TerrainVolume;

void sculptSurfaceColumn(float* column, int x, int z, int surfaceY, DensitySculptProbe const& probe,
    std::shared_ptr<Config const> const& config, uint64_t seed, OverworldNoises3d const& noises) noexcept;

bool isIslandStone(int x, int y, int z, std::shared_ptr<Config const> const& config,
                   uint64_t seed, OverworldNoises3d const& noises) noexcept;

void sculptVolumeLandforms(float* column, int x, int z, int surfaceY, DensitySculptProbe const& probe,
    std::shared_ptr<Config const> const& config, uint64_t seed, OverworldNoises3d const& noises) noexcept;

void removeDetachedStone(TerrainVolume const& volume, int baseX, int baseZ, std::vector<short>* heights,
    std::shared_ptr<Config const> const& config, uint64_t seed, OverworldNoises3d const& noises);

} // namespace terra_reshape::worldgen
