#pragma once

#include "Config/Config.h"
#include "WorldGen/Overworld/ProvinceClimate.h"
#include <algorithm>

namespace terra_reshape::worldgen {

struct ElevationBands {
    float snow{}, rock{}, trees{};
};

struct EnvironmentalProfile {
    ProvinceClimate climate;
    ElevationBands lines;
};

// 输入必须是未做海拔、雨影修正的气候。群系取四格网点，落块在网点之间插值后再叠加坡向和残雪斑块。
[[nodiscard]] inline EnvironmentalProfile surfaceEnvironment(
    SurfaceDecorationConfig const& config, ProvinceClimate raw, float rain
) noexcept {
    auto const local = withMountainRain(raw, rain);
    // 雪线的降水项单独计算，不能再用已经受雨影影响的干湿指标。
    float const snow = config.snowLineY + 22 * raw.hotDry - 28 * raw.cold - 7 * raw.wet + mountainSnowShift(rain);
    float const rock = std::min(snow - 4, config.rockLineY - 19 * local.cold + 13 * local.wet + 7 * local.hotDry);
    float const trees = std::min(snow - 16, rock - 6 - 7 * local.hotDry - 3 * local.cold);
    return {local, {snow, rock, trees}};
}

} // namespace terra_reshape::worldgen
