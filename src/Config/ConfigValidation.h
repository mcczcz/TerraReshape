#pragma once

#include "Config.h"
#include <boost/pfr.hpp>
#include <algorithm>
#include <cmath>
#include <limits>

namespace terra_reshape {

// 服务器与预览共用生效范围。只修正内存副本，保留文件中服主填写的原值。
template <class Report>
void normalizeConfig(Config& c, Report report) {
    auto limit = [&]<class T>(char const* key, T& value, T lo, T hi) {
        auto const effective = std::clamp(value, lo, hi);
        if (effective != value) report(key, value, effective);
        value = effective;
    };
    constexpr float maxFloat = std::numeric_limits<float>::max();
    constexpr int maxInt = std::numeric_limits<int>::max();
    auto& o = c.overworld;
    limit("overworld.continentScale", o.continentScale, 0.25f, maxFloat);
    limit("overworld.viewReliefBlocks", o.viewReliefBlocks, 0.f, 60.f);
    limit("overworld.jaggednessBoost", o.jaggednessBoost, 0.f, 0.30f);
    limit("overworld.mountainFactor", o.mountainFactor, 0.5f, 1.2f);
    limit("overworld.canyonDepth", o.canyonDepth, 0.f, 0.5f);
    limit("overworld.canyonFloorY", o.canyonFloorY, -54, 120);
    limit("overworld.peakHeight", o.peakHeight, 160, 315);
    limit("overworld.oceanProtectionMin", o.oceanProtectionMin, -maxFloat, o.oceanProtectionMax - 0.01f);
    limit("rivers.widthScale", c.rivers.widthScale, 0.25f, 2.f);
    limit("rivers.depthScale", c.rivers.depthScale, 0.25f, 2.f);
    limit("rivers.density", c.rivers.density, 0.5f, 2.f);
    auto& land = c.landforms;
    limit("landforms.beltWidthScale", land.beltWidthScale, 0.25f, 4.f);
    limit("landforms.beltLengthScale", land.beltLengthScale, 0.25f, 4.f);
    limit("landforms.provinceSize", land.provinceSize, 256, maxInt);
    limit("landforms.blendWidth", land.blendWidth, int(std::ceil(16 / o.continentScale)), land.provinceSize / 2);
    limit("landforms.cellVariation", land.cellVariation, 0.f, 1.f);
    limit("landforms.plateauStep", land.plateauStep, 6, 48);
    limit("landforms.karstSpacing", land.karstSpacing, 32, 200);
    limit("landforms.volcanoSpacing", land.volcanoSpacing, 300, 3000);
    limit("landforms.butteSpacing", land.butteSpacing, 80, 800);
    limit("coast.regionSize", c.coast.regionSize, 256, maxInt);
    limit("coast.stackSpacing", c.coast.stackSpacing, 24, 400);
    limit("coast.fjordFloorY", c.coast.fjordFloorY, 0, 62);
    limit("ocean.regionSize", c.ocean.regionSize, 256, maxInt);
    auto weights = [&]<class Section>(std::string_view prefix, Section& section) {
        boost::pfr::for_each_field(section, [&](auto& value, auto index) {
            constexpr std::string_view name = boost::pfr::get_name<decltype(index)::value, Section>();
            if constexpr (name.ends_with("Weight")) {
                if (value < 0) {
                    report(std::string(prefix) + std::string(name), value, 0.f);
                    value = 0;
                }
            }
        });
    };
    weights("landforms.", land);
    weights("coast.", c.coast);
    weights("ocean.", c.ocean);
    limit("caves.networkStrength", c.caves.networkStrength, 0.f, 1.f);
    limit("caves.cavernStrength", c.caves.cavernStrength, 0.f, 1.f);
    limit("caves.fissureStrength", c.caves.fissureStrength, 0.f, 1.f);
    limit("caves.surfaceShellBlocks", c.caves.surfaceShellBlocks, 4, 64);
    limit("caves.bedrockFloorY", c.caves.bedrockFloorY, -60, 0);
    limit("nether.floorProtectY", c.nether.floorProtectY, 2, 24);
    limit("nether.ceilingProtectY", c.nether.ceilingProtectY, 96, 125);
    limit("end.mainIslandSafeRadius", c.end.mainIslandSafeRadius, 900, maxInt);
    limit("end.verticalLayering", c.end.verticalLayering, 0.f, 1.f);
    auto& d = c.decoration;
    limit("decoration.hillsideRockChance", d.hillsideRockChance, 0, 100);
    limit("decoration.groveTreeChance", d.groveTreeChance, 0, 100);
    limit("decoration.lowlandGrassChance", d.lowlandGrassChance, 0, 100);
    limit("decoration.screeChance", d.screeChance, 0, 100);
    limit("decoration.tarnChance", d.tarnChance, 0, 100);
    limit("decoration.waterfallChance", d.waterfallChance, 0, 100);
}

} // namespace terra_reshape
