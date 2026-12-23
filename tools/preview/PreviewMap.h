#pragma once

#include "WorldGen/Overworld/MacroTerrain.h"
#include <array>
#include <bitset>
#include <vector>

namespace preview {
using namespace terra_reshape;

constexpr int bottom = -64, top = 319, levels = top - bottom + 1;
constexpr std::array gateNames{"inlandMask", "reliefGate", "nonVanilla", "presence", "profileStrength", "targetBlend",
                               "viewCoverage", "summitAnchor", "canyonKeep", "coastKeep", "lakeKeep", "riverCenterKeep"};
using Gates = std::array<float, gateNames.size()>;
enum class Water : uint8_t { Dry, SeaLevel, River, Lake, Backwater, Count };

struct Area {
    int cx, cz, size, step;
    int x(int col) const { return cx + (col - size/2) * step; }
    int z(int row) const { return cz + (row - size/2) * step; }
};

struct Sample {
    int ground{}, original{}, depth{};
    Water water{};
    worldgen::Landform landform{};
    worldgen::CoastStyle coast{};
    worldgen::LakeKind lake{};
    float bare{}, scrub{}, talus{}, river{}, slope{};
    Gates gates{};

    int delta() const { return ground - original; }
    bool reshapedInland() const { return gates[0] > 0 && landform != worldgen::Landform::Vanilla; }
};

using Section = std::vector<std::bitset<levels>>;
struct Map {
    std::vector<Sample> samples;
    Section east, south;
};

Map generate(std::shared_ptr<Config const> const& config, Area area, uint64_t seed);
} // namespace preview
