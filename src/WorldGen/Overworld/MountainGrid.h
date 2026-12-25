#pragma once

#include "Config/Config.h"
#include "Core/WorldContext.h"
#include "WorldGen/Overworld/MacroTerrain.h"
#include "mc/world/level/ChunkPos.h"
#include <array>
#include <cmath>

namespace terra_reshape::worldgen {

// 仅对到达原生网格顶部的山体接续。建村勘测、结构高度图和落块使用同一张四格网。
struct MountainGrid {
    std::array<BiomeTerrain, 25> grid{};

    bool sample(std::shared_ptr<Config const> const& cfg, ChunkPos const& cp,
                core::GeneratorBinding const& binding, int end) {
        if (!binding.noises || end <= 256 || !cfg->enabled || !cfg->overworld.enabled
            || !cfg->landforms.enabled || cfg->overworld.peakHeight < 256 || !isOverworldMacroHookActive()) return false;
        bool high = false;
        for (int i = 0; i <= 4; ++i) {
            for (int j = 0; j <= 4; ++j) {
                auto& t = grid[i * 5 + j];
                t = probeBiomeTerrain(cfg, cp.x * 4 + i, cp.z * 4 + j, binding.seed, *binding.noises);
                high |= t.offset >= 1.0f;
            }
        }
        return high;
    }

    int top(Config const& cfg, int x, int z, int end) const {
        int const i = (x / 4) * 5 + z / 4;
        float const fx = (x % 4) * 0.25f, fz = (z % 4) * 0.25f;
        auto interpolate = [&](float BiomeTerrain::*field) {
            return std::lerp(std::lerp(grid[i].*field, grid[i+5].*field, fx),
                             std::lerp(grid[i+1].*field, grid[i+6].*field, fx), fz);
        };
        return mountainTopY(cfg, interpolate(&BiomeTerrain::offset), interpolate(&BiomeTerrain::mountain), end);
    }
};

} // namespace terra_reshape::worldgen
