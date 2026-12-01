#pragma once

#include <cstdint>

namespace terra_reshape::worldgen {

struct CaveTelemetry {
    uint64_t chunksProcessed = 0;
    uint64_t cellsCarved     = 0;
};

void registerOverworldCaveHooks();
void unregisterOverworldCaveHooks();

[[nodiscard]] bool          isOverworldCaveHookActive() noexcept;
[[nodiscard]] CaveTelemetry getOverworldCaveTelemetry() noexcept;

} // namespace terra_reshape::worldgen
