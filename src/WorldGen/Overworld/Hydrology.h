#pragma once

#include <cstdint>
#include <memory>

struct OverworldNoises3d;
namespace terra_reshape { struct Config; }

namespace terra_reshape::worldgen {

struct LakeColumn {
    int   level = 0;
    float bedY = 0.0f;
    float bank = 0.0f;
    bool  interior = false;
};

struct RiverColumn {
    float surfaceY;
    float influence;
};

struct RiverValley {
    float grade{}, valley{};
};

RiverValley riverValleyAt(std::shared_ptr<Config const> const& config, OverworldNoises3d const& noises,
                          int x, int z, uint64_t seed, float coastGate) noexcept;

struct RiverStage {
    int level{}, depth{};
    float pointBar{};
};

RiverStage riverStageAt(std::shared_ptr<Config const> const& config, OverworldNoises3d const& noises,
                       int x, int z, uint64_t seed) noexcept;

float drainageSurfaceY(Config const& config, OverworldNoises3d const& noises, int x, int z, uint64_t seed) noexcept;
RiverColumn carveRiverNetwork(std::shared_ptr<Config const> const& config, OverworldNoises3d const& noises,
                              int x, int z, uint64_t seed, float surfaceY, float coastGate) noexcept;
float vanillaOffsetAt(OverworldNoises3d const& noises, int x, int z) noexcept;
float riverValleyMask(OverworldNoises3d const& noises, int x, int z, float offset, uint64_t seed) noexcept;
LakeColumn lakeAt(int x, int z, uint64_t seed, int chance, OverworldNoises3d const* noises) noexcept;
void registerHighWaterHook();
void unregisterHighWaterHook();

} // namespace terra_reshape::worldgen
