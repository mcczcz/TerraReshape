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

// OverworldGeneratorMultinoise: shared between createNoiseCache & $getPreliminarySurfaceLevel
inline constexpr TargetSpec kOverworldAttenuateOffsetAndFactor{
    "OverworldGeneratorMultinoise::_attenuateOffsetAndFactor",
    "56 57 48 83 EC 48 4C 89 C7 48 89 CE 48 89 54 24 40 48 89 D0 48 C1 E8 20",
    -1
};

// OverworldGeneratorMultinoise::createNoiseCache (static)
inline constexpr TargetSpec kOverworldCreateNoiseCacheStatic{
    "OverworldGeneratorMultinoise::createNoiseCache(static)",
    "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 78 01 00 00 48 8D AC 24 ? ? ? ? "
    "44 0F 29 BD ? ? ? ? 44 0F 29 B5 ? ? ? ? 44 0F 29 AD ? ? ? ? 44 0F 29 A5 ? ? ? ? "
    "44 0F 29 9D ? ? ? ? 44 0F 29 95 ? ? ? ? 44 0F 29 8D ? ? ? ? 44 0F 29 45 70 "
    "0F 29 7D 60 0F 29 75 50 48 C7 45 ? ? ? ? FF 4C 89 4D D0",
    -1
};

// OverworldGeneratorMultinoise::_generateDensityCellsForChunk (terrain + cave density grid 5x5x41)
inline constexpr TargetSpec kOverworldGenerateDensityCellsInternal{
    "OverworldGeneratorMultinoise::_generateDensityCellsForChunk",
    "41 57 41 56 41 55 41 54 56 57 55 53 B8 18 32 00 00 E8 ? ? ? ? 48 29 C4",
    -1
};

// OverworldGeneratorMultinoise::$getPreliminarySurfaceLevel (vtable slot 64)
inline constexpr TargetSpec kOverworldGetPreliminarySurfaceLevel{
    "OverworldGeneratorMultinoise::$getPreliminarySurfaceLevel",
    "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 38 01 00 00 48 8D AC 24 ? ? ? ? "
    "44 0F 29 BD ? ? ? ? 44 0F 29 B5 ? ? ? ? 44 0F 29 AD ? ? ? ? 44 0F 29 65 70 "
    "44 0F 29 5D 60 44 0F 29 55 50 44 0F 29 4D 40 44 0F 29 45 30",
    64
};

// OverworldGeneratorMultinoise::$generateDensityCellsForChunk (vtable slot 55)
inline constexpr TargetSpec kOverworldGenerateDensityCellsVirtual{
    "OverworldGeneratorMultinoise::$generateDensityCellsForChunk",
    "55 41 57 41 56 56 57 53 48 83 EC 78 48 8D 6C 24 70 48 C7 45 ? ? ? ? FF "
    "4C 89 C7 48 89 D6 48 89 CB 49 8B 10",
    55
};

// OverworldGeneratorMultinoise::$_prepareHeights (vtable slot 62)
inline constexpr TargetSpec kOverworldPrepareHeights{
    "OverworldGeneratorMultinoise::$_prepareHeights",
    "55 41 57 41 56 41 55 41 54 56 57 53 B8 38 23 00 00 E8 ? ? ? ? 48 29 C4",
    62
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

// Vtable slot index of OverworldGeneratorMultinoise::$createNoiseCache
inline constexpr int kOverworldCreateNoiseCacheVtableSlot = 59;

} // namespace terra_reshape::core::signatures
