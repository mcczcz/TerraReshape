#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <optional>

struct OverworldNoises3d;

namespace terra_reshape { struct Config; }

namespace terra_reshape::worldgen {

struct DensitySculptProbe;

// 密度与洞内岩面共用同一组世界坐标剖面，按洞段所在高度选择材质。
enum class CaveLayer : uint8_t {
    KarstStream, SinkholeHall, LavaTube, MagmaChamber, IceTunnel, IceCrack,
    Fault, Sandstone, SeaCave, LowerShelf, UpperShelf,
    PillarHall, HangingGarden, RiftBridge, DeepGallery, Ramp, Mouth, Count
};

struct CaveSection {
    float centerY{}, halfHeight{}, weight{};
    float opening(float y) const noexcept;
};

struct GeologicCaves {
    std::array<CaveSection, static_cast<size_t>(CaveLayer::Count)> layers{};
    float top{};
    bool surfaceEntry{};

    static GeologicCaves sample(
        std::shared_ptr<Config const> const& config, int x, int z, uint64_t seed, OverworldNoises3d const& noises
    ) noexcept;
    float opening(float y) const noexcept;
};

struct BreachSite {
    int x, z;
    float rimY, hallY, hallRadius, hallHeight, mouth;
    bool waterfall;
    float exitX{}, exitZ{}, exitY{}; // 非零水平位移表示通往下坡侧的廊道，而非竖井

    static std::optional<BreachSite> sample(
        std::shared_ptr<Config const> const& config, int x, int z, uint64_t seed, OverworldNoises3d const& noises
    ) noexcept;
    float hallDistance(int wx, int y, int wz) const noexcept;
    float opening(int wx, int y, int wz) const noexcept;
};

struct KarstArchColumn {
    float rise{}, tower{}, neckEdge{};
    double along{}, across{};

    static KarstArchColumn sample(int x, int z, DensitySculptProbe const& probe, float karstHeight) noexcept;
    float erosionAt(int y, float depth, uint64_t seed) const noexcept;
};

struct CaveTelemetry {
    uint64_t chunksProcessed = 0;
    uint64_t cellsCarved     = 0;
};

void registerOverworldCaveHooks();
void unregisterOverworldCaveHooks();

[[nodiscard]] bool          isOverworldCaveHookActive() noexcept;
[[nodiscard]] CaveTelemetry getOverworldCaveTelemetry() noexcept;

} // namespace terra_reshape::worldgen
