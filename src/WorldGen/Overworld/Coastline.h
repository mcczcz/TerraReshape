#pragma once

#include "Config/Config.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

struct OverworldNoises3d;

namespace terra_reshape::worldgen {

enum class CoastStyle : uint8_t { Vanilla, Cliffs, Stacks, Fjord, Seamount, VolcanicIsland, Atoll, Trench,
                                  Dunes, Spit, Platform, TidalFlat, Ridge, Cay, Skerries, TableIsland, Count };

inline constexpr size_t kCoastStyleCount = static_cast<size_t>(CoastStyle::Count);

using CoastWeights = std::array<float, kCoastStyleCount>;

// 宏观地貌与逐方块绘制共用的实际覆盖度，按四格网点插值。
struct MarineProfile {
    float sea{}, reef{}, ridge{}, trench{}, volcanic{};
    float cay{}, skerries{}, table{}, tidal{}, surf{};

    void add(MarineProfile const& p, float w) noexcept {
        sea += w * p.sea;
        reef += w * p.reef;
        ridge += w * p.ridge;
        trench += w * p.trench;
        volcanic += w * p.volcanic;
        cay += w * p.cay;
        skerries += w * p.skerries;
        table += w * p.table;
        tidal += w * p.tidal;
        surf += w * p.surf;
    }
};

struct CoastShape {
    MarineProfile marine{};
    float        cove = 0.0f;
    CoastWeights footprints{}; // 每种风格实际塑形的位置，区别于整片分区的权重。
    float lagoon{};
    float        dunes{}, platform{};
    float        pinnacles{}, chain{};
    float        surfErosion = 0.0f; // 迎浪崖面和实际海蚀柱的覆盖度
    float        offsetDelta = 0.0f; // 叠加到 offset 的增量：海崖抬升、海蚀柱与小岛、峡湾两岸抬升
    float        carveY      = 0.0f; // 峡湾谷底目标高度（方块）
    float        carveMix    = 0.0f; // [0, 1]，向 carveY 下切的程度
    float        rugged      = 0.0f; // [0, 1]，降低 factor 让岸壁更破碎
    CoastWeights weights{};
};

// 海岸与深海独立分区，在大陆架处交叠过渡。
[[nodiscard]] CoastShape evaluateCoast(
    int                worldBlockX,
    int                worldBlockZ,
    uint64_t           worldSeed,
    float              vanillaOffset,
    CoastConfig const& cfg,
    OceanConfig const& ocean,
    float              horizontalScale,
    OverworldNoises3d const* noises = nullptr,
    float riverKeep = 0.0f
) noexcept;

[[nodiscard]] std::string_view coastStyleName(CoastStyle style) noexcept;

} // namespace terra_reshape::worldgen
