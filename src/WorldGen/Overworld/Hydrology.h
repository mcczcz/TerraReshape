#pragma once

#include <cstdint>
#include <memory>

struct OverworldNoises3d;
namespace terra_reshape { struct Config; }

namespace terra_reshape::worldgen {

enum class LakeKind : uint8_t { None, Cirque, Dammed, Rift, Crater, Basin, Karst, Salt };

struct LakeColumn {
    int   level = 0;
    float bedY = 0.0f;
    float bank = 0.0f;
    bool  interior = false;
    bool  nearShore = false;
    LakeKind kind{};
    bool connected{};
    float distance{}; // 归一化湖岸距离，1 为岸顶
    bool wet() const { return interior && bedY < level; }
};

struct RiverColumn {
    float surfaceY;
    float influence;
    float center{};
    float oxbow{}, terrace{};
    float channel{};
};

struct RiverStage {
    int level{}, depth{};
    float pointBar{};
    int bankY{};
    float spray{}, rapids{}, island{};
};

struct RiverAnchor {
    int x{}, z{}, level{};
    double dx{}, dz{};
    float slope{};
};

RiverAnchor riverAnchorAt(std::shared_ptr<Config const> const& config, OverworldNoises3d const& noises,
                          int x, int z, uint64_t seed, int range) noexcept;

RiverStage riverStageAt(std::shared_ptr<Config const> const& config, OverworldNoises3d const& noises,
                       int x, int z, uint64_t seed) noexcept;

float drainageSurfaceY(Config const& config, OverworldNoises3d const& noises, int x, int z, uint64_t seed) noexcept;
RiverColumn carveRiverNetwork(std::shared_ptr<Config const> const& config, OverworldNoises3d const& noises,
                              int x, int z, uint64_t seed, float surfaceY, float coastGate) noexcept;
float vanillaOffsetAt(OverworldNoises3d const& noises, int x, int z) noexcept;
float riverValleyMask(OverworldNoises3d const& noises, int x, int z, float offset, uint64_t seed) noexcept;
LakeColumn lakeAt(std::shared_ptr<Config const> const& config, OverworldNoises3d const& noises,
                  int x, int z, uint64_t seed) noexcept;
void registerHighWaterHook();
void unregisterHighWaterHook();

} // namespace terra_reshape::worldgen
