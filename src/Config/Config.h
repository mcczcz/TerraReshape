#pragma once

#include "Reflectable.h"
#include "ll/api/io/LogLevel.h"
#include <string>

namespace terra_reshape {

// 所有改动都以原版 offset 为基准叠加增量，不再替换原版地形。
struct OverworldMacroConfig {
    bool  enabled             = true;
    float continentScale      = 1.0f;
    float elevationAmplitude  = 0.05f;
    float jaggednessBoost     = 0.06f;
    float mountainFactor      = 0.85f;
    float canyonDepth         = 0.12f;
    int   peakHeight          = 250;
    float oceanProtectionMin  = -0.50f;
    float oceanProtectionMax  = -0.44f;
};

// 地貌分区：造山带决定主峰、前陆与山麓，带外分区提供平原和局部地貌。
// 权重是各地貌的相对权重，全部为 0 时等同原版。
struct LandformConfig {
    bool  enabled             = true;
    int   provinceSize        = 2600;
    int   blendWidth          = 360;
    float vanillaWeight       = 12.0f;
    float hillsWeight         = 3.0f;
    float plateauWeight       = 2.0f;
    float alpineWeight        = 2.0f;
    float karstWeight         = 1.0f;
    float basinWeight         = 1.0f;
    float cuestaWeight        = 1.2f;
    float foldedWeight        = 1.0f;
    float volcanoWeight       = 0.5f;
    float butteWeight         = 1.0f;
    float riftWeight          = 0.8f;
    // 原版地形亲和度 [0, 1]：越高，越会按原版海拔把失配地貌的部分权重转给伴生地貌。
    float terrainAffinity     = 0.6f;
    // 分区个体差异 [0, 1]：每个分区独立抽取振幅、尺度、走向与变体，同类地貌各不相同。
    float cellVariation       = 0.4f;
    float hillsAmplitude      = 0.14f;
    float plateauHeight       = 0.30f;
    int   plateauStep         = 18;
    float alpineHeight        = 1.00f;
    float karstHeight         = 0.50f;
    int   karstSpacing        = 80;
    float basinDepth          = 0.14f;
    float cuestaHeight        = 0.22f;
    float foldedHeight        = 0.30f;
    float volcanoHeight       = 0.85f;
    int   volcanoSpacing      = 900;
    float butteHeight         = 0.30f;
    int   butteSpacing        = 240;
};

// 海岸分区：独立的软 Voronoi，只作用于原版海岸带，内陆地貌不受影响。
struct CoastConfig {
    bool  enabled             = true;
    int   regionSize          = 900;
    float vanillaWeight       = 1.5f;
    float cliffWeight         = 1.5f;
    float stackWeight         = 1.0f;
    float fjordWeight         = 0.8f;
    float duneWeight          = 0.85f;
    float spitWeight          = 0.55f;
    float platformWeight      = 0.60f;
    float cliffHeight         = 0.16f;
    float stackHeight         = 0.20f;
    int   stackSpacing        = 72;
    int   fjordFloorY         = 38;
};

struct OceanConfig {
    bool  enabled            = true;
    int   regionSize         = 1100;
    float plainWeight        = 3.0f;
    float seamountWeight     = 2.0f;
    float volcanicIslandWeight = 1.0f;
    float atollWeight        = 0.8f;
    float trenchWeight       = 1.2f;
};

struct CaveConfig {
    bool  enabled             = true;
    float cavernStrength      = 0.35f;
    float fissureStrength     = 0.25f;
    int   surfaceShellBlocks  = 18;
    int   bedrockFloorY       = -54;
};

struct NetherConfig {
    bool  enabled             = true;
    float hallOpenness        = 0.30f;
    float pillarStrength      = 0.25f;
    int   ceilingProtectY     = 121;
    int   floorProtectY       = 6;
};

struct EndConfig {
    bool  enabled             = true;
    float outerIslandBoost    = 0.35f;
    float verticalLayering    = 0.30f;
    int   mainIslandSafeRadius = 1000;
};

struct SurfaceDecorationConfig {
    bool enabled              = true;
    int  hillsideRockChance   = 14;
    int  lowlandGrassChance   = 12;
    int  groveTreeChance      = 36;
    // 地表材质表：按高度、坡度与地貌重写地表，不依赖群系是否为山地类。
    int  snowLineY            = 190;
    int  rockLineY            = 165;
    bool strataBands          = true;
    int  screeChance          = 55;
    bool volcanicSurface      = true;
    // 每个 384 格网格的湖泊候选概率、每区块崖壁瀑布概率（百分比）。
    int  tarnChance           = 6;
    int  waterfallChance      = 10;
};

struct Config {
    int                     version          = 4;
    ll::io::LogLevel        logLevel         = ll::io::LogLevel::Info;
    std::string             language         = "zh_CN";
    bool                    enabled          = true;
    std::string             preset           = "grand";
    OverworldMacroConfig    overworld{};
    LandformConfig          landforms{};
    CoastConfig             coast{};
    OceanConfig             ocean{};
    CaveConfig              caves{};
    NetherConfig            nether{};
    EndConfig               end{};
    SurfaceDecorationConfig decoration{};
};

template <>
struct is_reflectable<OverworldMacroConfig> : std::true_type {};

template <>
struct is_reflectable<LandformConfig> : std::true_type {};

template <>
struct is_reflectable<CoastConfig> : std::true_type {};

template <>
struct is_reflectable<OceanConfig> : std::true_type {};

template <>
struct is_reflectable<CaveConfig> : std::true_type {};

template <>
struct is_reflectable<NetherConfig> : std::true_type {};

template <>
struct is_reflectable<EndConfig> : std::true_type {};

template <>
struct is_reflectable<SurfaceDecorationConfig> : std::true_type {};

template <>
struct is_reflectable<Config> : std::true_type {};

} // namespace terra_reshape
