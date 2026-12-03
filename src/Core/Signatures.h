#pragma once

#include <cstddef>
#include <string_view>

namespace terra_reshape::core::signatures {

// Target binary verified in IDA: bedrock_server_mod.exe (LeviLamina 26.60.10, win-x64)
// All signatures below were verified to match uniquely (count == 1) across .text.

struct TargetSpec {
    std::string_view name;
    std::string_view signature;
    int              vtableSlot; // -1 if non-virtual or static
};

// NetherGenerator::$prepareHeights (vtable slot 46)
inline constexpr TargetSpec kNetherPrepareHeights{
    "NetherGenerator::$prepareHeights",
    "41 57 41 56 41 55 41 54 56 57 55 53 B8 C8 1F 00 00 E8 ? ? ? ? 48 29 C4",
    46
};

// TheEndGenerator::$prepareHeights (vtable slot 46)
inline constexpr TargetSpec kEndPrepareHeights{
    "TheEndGenerator::$prepareHeights",
    "41 57 41 56 41 55 41 54 56 57 55 53 B8 E8 14 00 00 E8 ? ? ? ? 48 29 C4",
    46
};

} // namespace terra_reshape::core::signatures
