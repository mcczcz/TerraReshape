#pragma once

#include "Core/WorldContext.h"
#include <memory>

class LevelChunk;
namespace terra_reshape { struct Config; }
namespace terra_reshape::worldgen { class TerrainVolume; }

namespace terra_reshape::worldgen::decoration {

void paintSurface(
    LevelChunk& chunk, TerrainVolume const& volume, core::GeneratorBinding binding,
    std::shared_ptr<Config const> const& config, bool paintRiverBars
);

} // namespace terra_reshape::worldgen::decoration
