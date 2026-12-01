#pragma once

#include <cstdint>

namespace terra_reshape::worldgen {

struct NetherTelemetry {
    uint64_t chunksProcessed = 0;
    uint64_t blocksModified  = 0;
};

void registerNetherHooks();
void unregisterNetherHooks();

[[nodiscard]] bool            isNetherHookActive() noexcept;
[[nodiscard]] NetherTelemetry getNetherTelemetry() noexcept;

} // namespace terra_reshape::worldgen
