#pragma once

#include "WorldGen/Overworld/Coastline.h"
#include "WorldGen/Overworld/Landforms.h"
#include "WorldGen/Overworld/Hydrology.h"
#include <cstdint>
#include <memory>
#include <string_view>

struct OverworldNoises3d;

namespace terra_reshape::worldgen {

enum class NaturalWonder : uint8_t {
    None, Sinkholes, RingBasin, Mesa, StoneBridge, GlacierValley, Fissure, DrownedForest,
    SeaPinnacles, VolcanicChain, Collapse, Count
};

struct DensitySculptProbe {
    float openingFloor{}, openingRoof{}; // 天然桥、塌陷厅和山口隧洞共用的净空区间
    float shattered{}, spires{}, cuestaArch{}, seaArch{};
    float karstRise = 0.0f; // 峰体相对基底的抬升量（方块）
    float karstAngle = 0.0f; // 该峰体所属分区的主走向
    float strataWall = 0.0f;
    float surfErosion = 0.0f;
    float gorgeWall = 0.0f;
    float warpWall{}, sinkholeFloor{}, faultFloor{}, plain{};
};

struct BiomeTerrain {
    Landform province{Landform::Vanilla};
    PlainBiome plainBiome{};
    Subform subform{Subform::Ordinary};
    uint32_t variant{};
    CoastStyle coastStyle{CoastStyle::Vanilla};
    float coastFeature{}, lagoon{}, foldRidge{}, foldDip{}, moraine{}, sinkholeFloor{}, tepuiTop{};
    float oxbow{}, terrace{};
    float rain{}, pass{};
    NaturalWonder wonder{};
    bool lakeShore{};
    LakeKind lakeKind{};
    float offset{}, factor{}, uplift{}, mountain{}, plateau{}, karst{}, basin{}, fjord{}, fjordCut{};
    float volcanic{}, crater{}, glacier{}, badlands{}, gully{}, river{}, waterY{}, playa{};
};

BiomeTerrain probeBiomeTerrain(
    std::shared_ptr<Config const> const& config, int quartX, int quartZ, uint64_t seed, OverworldNoises3d const& noises
) noexcept;

[[nodiscard]] DensitySculptProbe probeDensitySculpt(
    std::shared_ptr<Config const> const& config, int quartX, int quartZ, uint64_t seed, OverworldNoises3d const& noises
) noexcept;

struct TerrainGates {
    float nonVanilla{}, presence{}, profile{}, blend{}, view{}, summit{}, canyonKeep{1}, coastKeep{1}, lakeKeep{1}, riverKeep{1};
};

struct MacroTerrainEval {
    TerrainGates gates{};
    DensitySculptProbe sculpt{};
    BiomeTerrain    biome{};
    float           vanillaOffset  = 0.0f;
    float           vanillaFactor  = 0.0f;
    float           vanillaJag     = 0.0f;
    float           reshapedOffset = 0.0f;
    float           reshapedFactor = 0.0f;
    float           reshapedJag    = 0.0f;
    float           inlandMask     = 0.0f;
    float           reliefGate     = 0.0f;
    float           macroElevation = 0.0f;
    float           landformDelta  = 0.0f;
    float           canyonCut      = 0.0f;
    float           coastDelta     = 0.0f;
    float           fjordCut       = 0.0f;
    LandformWeights landforms{};
    LandformSample  cells{};
    CoastWeights    coast{};
};

// 地表装饰与地形塑形使用相同的海陆遮罩与地貌权重。
struct LandformSurfaceProbe {
    SurfaceDeposits deposits{};
    MarineProfile marine{};
    float duneCoast{}, shorePlatform{};
    float rain{}, pass{}, drownedForest{};
    float    fracturedRock = 0.0f;
    float    cove = 0.0f;
    Landform dominant   = Landform::Vanilla;
    float    nonVanilla = 0.0f;
    float    volcanic   = 0.0f;
    float    crater     = 0.0f;
    float    glacier    = 0.0f;
    float    crevasse   = 0.0f;
    float    badlands   = 0.0f;
    float    moraine    = 0.0f;
    float    meadow     = 0.0f;
    float    bare       = 0.0f;
    float    scrub      = 0.0f;
    float    talus      = 0.0f;
    float    foldRidge  = 0.0f;
    float    foldDip    = 0.0f;
    LandformWeights weights{};
};

[[nodiscard]] LandformSurfaceProbe probeLandformSurface(
    Config const& config, int worldBlockX, int worldBlockZ, uint64_t worldSeed, float vanillaOffset,
    OverworldNoises3d const* noises = nullptr
) noexcept;

// 只读重塑地表，湖盆选址和河网选线都不再进入水系计算。
MacroTerrainEval drainageTerrain(Config const& config, OverworldNoises3d const& noises, int x, int z, uint64_t seed) noexcept;

struct MacroTerrainTelemetry {
    uint64_t sampleCount       = 0;
    uint64_t reshapedCount     = 0;
    float    lastVanillaOffset = 0.0f;
    float    lastReshapedOffset = 0.0f;
    float    maxOffsetDelta    = 0.0f;
};

// Pure deterministic macro-terrain shaping transform for a 2D quart coordinate (block = quart * 4).
[[nodiscard]] MacroTerrainEval evaluateOverworldMacro(
    std::shared_ptr<Config const> const& config,
    int      worldBlockX,
    int      worldBlockZ,
    uint64_t worldSeed,
    float    vanillaOffset,
    float    vanillaFactor,
    float    vanillaJag,
    OverworldNoises3d const* noises = nullptr
) noexcept;

// 低于原生网格上沿或不属于山地时返回 -1。endY 是维度的排他上界。
[[nodiscard]] int mountainTopY(Config const& cfg, float offset, float mountain, int endY = 320) noexcept;

// Estimate preliminary surface Y from (offset, factor) using the vanilla BDS formula.
[[nodiscard]] int estimatePreliminarySurfaceY(float offset, float factor, int minY = -64, int maxY = 320) noexcept;

bool applyTerrainPreset(Config& config, std::string_view presetName);

void registerOverworldMacroHooks();
void unregisterOverworldMacroHooks();

[[nodiscard]] bool                  isOverworldMacroHookActive() noexcept;
[[nodiscard]] uint64_t              getOverworldMacroSampleCount() noexcept;
[[nodiscard]] MacroTerrainTelemetry getOverworldMacroTelemetry() noexcept;

} // namespace terra_reshape::worldgen
