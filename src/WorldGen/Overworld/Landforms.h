#pragma once

#include "Config/Config.h"
#include "WorldGen/Overworld/ProvinceClimate.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace terra_reshape::worldgen {

enum class Landform : uint8_t {
    Vanilla,
    Hills,
    Plateau,
    Alpine,
    Karst,
    Basin,
    Cuesta,
    Folded,
    Volcano,
    Butte,
    Rift,
    Count
};

inline constexpr size_t kLandformCount = static_cast<size_t>(Landform::Count);

// 每种地貌在某点的混合权重，和为 1。
using LandformWeights = std::array<float, kLandformCount>;

// 单个分区格子的个体特征，由格子 hash 决定；同类地貌的不同分区因此各不相同。
struct LandformTraits {
    float    amplitude = 1.0f; // 振幅倍率
    float    scale     = 1.0f; // 水平尺度倍率
    float    angle     = 0.0f; // 主走向（弧度），用于单面山、褶皱、鼓丘等有方向的地貌
    uint32_t variant   = 0;    // 子类型选择
    uint64_t seed      = 0;    // 该格子独立的噪声种子
    std::optional<ProvinceClimate> climate;
};

// 软 Voronoi 中对某点有贡献的一个格子。
struct SoftCell {
    uint32_t hash   = 0;
    float    weight = 0.0f;
    double   px     = 0.0; // 扭曲后的特征点坐标，单位为方块
    double   pz     = 0.0;
};

inline constexpr size_t kMaxSoftCells = 6;

struct SoftVoronoi {
    std::array<SoftCell, kMaxSoftCells> cells{};
    size_t                              count = 0;
    double                              x = 0.0, z = 0.0; // 与特征点同坐标系的查询位置
};

struct LandformCell {
    Landform       kind   = Landform::Vanilla;
    float          weight = 0.0f;
    LandformTraits traits{};
    double         localX = 0.0, localZ = 0.0; // 相对分区中心的塑形坐标
    bool           onBelt = false; // 带内使用跨区连续的横向相位和纵向坐标
    float          detailGain = 1.0f;
    float          plainTransfer = 0.0f; // 扩展平原时转移的权重
};

// 迎风为正，背风为负；山口和山前平原沿用同一条山脉的横剖面。
struct BeltProfile {
    float rain{}, pass{}, passY{}, apron{};
    float tunnelRise{}, tunnelClearance{};
    float youth{}, erosion{}; // 两端分别偏向新生尖脊、侵蚀圆顶，成熟山系居中
    float terrace{}, terraceY{};
};

[[nodiscard]] double prevailingWindAngle(uint64_t seed) noexcept;

struct LandformSample {
    // 分区格子之外，造山带最多贡献五种地貌，原版平原可再贡献一项。
    std::array<LandformCell, kMaxSoftCells + 6> cells{};
    float plainWeight{};
    PlainBiome plainBiome{};
    float ridgeY{}, summit{}, beltGorge{}; // 造山带横截面和主峰锚定权重
    BeltProfile belt{};
    float foothillFan = 0.0f;
    float foothillMoraine = 0.0f;
    size_t                                     count = 0;
    LandformWeights                            weights{}; // 按种类汇总，供诊断与峡谷等全局量使用
};

struct SurfaceDeposits {
    float fan{}, braid{}, playa{}, wash{}, lavaFlow{}, spring{};
    float ash{}, volcanicSoil{};

    void add(SurfaceDeposits const& s, float w) noexcept {
        fan += w * s.fan;
        braid += w * s.braid;
        playa += w * s.playa;
        wash += w * s.wash;
        lavaFlow += w * s.lavaFlow;
        spring += w * s.spring;
        ash += w * s.ash;
        volcanicSoil += w * s.volcanicSoil;
    }
};

enum class Subform { Ordinary, Sinkholes, GlacialValley, Tepui, Badlands, Moraine };

// 分区及其子区在某点的塑形结果，已计入混合权重和离散要素的出现判定。
struct LandformShape {
    Subform subform{Subform::Ordinary};
    uint32_t variant{};
    float tepuiTop{};
    SurfaceDeposits deposits{};
    float offsetDelta = 0.0f; // 连续高度增量，offset 单位下 1 格 = 1/128
    float featureDelta = 0.0f; // 分区内的离散峰体高度
    float landmark    = 0.0f; // 台地顶面、高山主脊或盆底的覆盖权重
    float levelGround = 0.0f; // 单格子内部的平缓腹地比例，汇总时再乘分区权重
    float rugged      = 0.0f; // [0, 1]，越高越崎岖（降低 factor）
    float flatten     = 0.0f; // [0, 1]，越高越平整（提高 factor、压低 jag）
    float jagSignal   = 0.0f; // [0, 1]，额外 jag，最终乘 jaggednessBoost
    float volcanic    = 0.0f; // [0, 1]，火山锥覆盖度，供地表材质使用
    float crater      = 0.0f; // [0, 1]，火口内部程度，1 为火口中心
    float canyon      = 0.0f; // [0, 1]，台地子区的峡谷强度
    float glacier     = 0.0f; // 冰舌覆盖度
    float crevasse{}, sinkholeFloor{}, tepuiRim{};
    float foldDip     = 0.0f; // 褶皱岩层随背斜起伏的高度（格）
    float badlands    = 0.0f; // 劣地冲沟子区权重
    float gullyWall   = 0.0f; // 冲沟坡面，供地表密度侵蚀使用
    float moraine     = 0.0f;
    float bare        = 0.0f; // 裸露地表覆盖度
    float scrub       = 0.0f; // 低矮植被斑块覆盖度
    float talus       = 0.0f; // 孤丘坡脚落石堆积强度
};

// 通用软 Voronoi：先域扭曲再取邻近格子，权重在截断处连续衰减到 0，最多保留 kMaxSoftCells 个。
[[nodiscard]] SoftVoronoi sampleSoftVoronoi(
    double   worldX,
    double   worldZ,
    uint64_t seed,
    double   cellSize,
    double   blendWidth
) noexcept;

// 地貌分区采样：按方块坐标返回各贡献格子及其个体特征。horizontalScale 即 continentScale。
[[nodiscard]] LandformSample sampleLandforms(
    int                   worldBlockX,
    int                   worldBlockZ,
    uint64_t              worldSeed,
    LandformConfig const& cfg,
    float                 horizontalScale,
    OverworldNoises3d const* noises = nullptr
) noexcept;

// wx / wz 为已缩放、已域扭曲的坐标；presence 为分区在该点的权重。
[[nodiscard]] LandformShape evaluateLandform(
    LandformCell const&   cell,
    double                wx,
    double                wz,
    float                 presence,
    uint64_t              worldSeed,
    float                 horizontalScale,
    LandformConfig const& cfg,
    OverworldNoises3d const* noises = nullptr
) noexcept;

[[nodiscard]] Landform         dominantLandform(LandformWeights const& weights) noexcept;
[[nodiscard]] LandformShape transitionLandform(LandformSample const& sample, LandformConfig const& cfg) noexcept;
[[nodiscard]] std::string_view landformName(Landform kind) noexcept;

} // namespace terra_reshape::worldgen
