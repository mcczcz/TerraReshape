#pragma once

#include <cstdint>

namespace terra_reshape::worldgen {

struct EndTelemetry {
    uint64_t islandSamples   = 0;
    uint64_t chunksLayered   = 0;
    uint64_t blocksModified  = 0;
};

void registerEndHooks();
void unregisterEndHooks();

[[nodiscard]] bool         isEndIslandHookActive() noexcept;
[[nodiscard]] bool         isEndLayerHookActive() noexcept;
[[nodiscard]] EndTelemetry getEndTelemetry() noexcept;

} // namespace terra_reshape::worldgen
