#pragma once

#include "WorldGen/Overworld/TerrainBiome.h"

#include <algorithm>
#include <initializer_list>
#include <ranges>
#include <string_view>

namespace terra_reshape::worldgen::decoration {

inline bool containsAny(std::string_view value, std::initializer_list<std::string_view> words) {
    return std::ranges::any_of(words, [value](std::string_view word) { return value.find(word) != value.npos; });
}

// 装饰器按植被环境选树和地被；独立色板不应该让峰林失去丛林、丘陵失去林下植物。
using Kind = TerrainBiome;

inline std::string_view decorationHabitat(std::string_view biome, Kind kind) {
    switch (kind) {
    case Kind::Karst: case Kind::Tepui: case Kind::DolineMeadow: case Kind::VolcanicIsle: return "jungle";
    case Kind::Hills: return "forest_hills";
    case Kind::Alpine: case Kind::Folded: case Kind::MoraineLakes: return "taiga_forest";
    case Kind::Treeline: case Kind::Fjord: return "taiga";
    case Kind::Basin: case Kind::OxbowWetland: case Kind::SaltMarsh: return "swamp";
    case Kind::Butte: case Kind::BadlandsGully: return "mesa";
    case Kind::Plateau: case Kind::Rift: case Kind::InselbergSavanna: case Kind::StoneForest: return "savanna";
    case Kind::Cuesta: case Kind::FoldedVale: case Kind::Floodplain: case Kind::DrumlinPasture: return "plains";
    case Kind::AlpineMeadow: case Kind::SeaCliffs: case Kind::VolcanicFoothills: return "meadow";
    case Kind::DuneCoast: return "beach";
    default: return biome;
    }
}

inline bool barrenBiome(Kind kind) {
    return kind == Kind::Glacier || kind == Kind::AlpineCrags || kind == Kind::Caldera
        || kind == Kind::LavaField || kind == Kind::AbyssalTrench;
}

inline bool isRockyBiome(std::string_view biomeName) {
    return containsAny(biomeName, {"mountain", "hills", "peaks", "stony", "meadow", "grove", "windswept"});
}

inline bool isDryBiome(std::string_view biomeName) {
    return containsAny(biomeName, {"desert", "badlands", "mesa", "savanna"});
}

inline bool allowsGrass(std::string_view biomeName) {
    return !containsAny(
        biomeName,
        {"desert", "badlands", "mesa", "ocean", "beach", "frozen", "snow", "ice", "nether", "the_end", "mushroom"}
    );
}

inline bool groundPlant(std::string_view name) {
    if (!name.starts_with("minecraft:")) return false;
    name.remove_prefix(sizeof("minecraft:") - 1);
    static constexpr std::string_view plants[] = {
        "short_grass", "tallgrass", "tall_grass", "fern", "large_fern", "double_plant", "deadbush",
        "dandelion", "poppy", "blue_orchid", "allium", "azure_bluet", "oxeye_daisy", "cornflower",
        "lily_of_the_valley", "sunflower", "lilac", "rose_bush", "peony", "red_flower", "yellow_flower",
        "pink_petals", "wildflowers", "leaf_litter", "short_dry_grass", "bush", "firefly_bush", "moss_carpet"
    };
    return std::ranges::find(plants, name) != std::end(plants) || name.ends_with("_sapling") || name == "sapling"
        || name.ends_with("_tulip");
}

inline bool isTreePart(std::string_view blockName) { return containsAny(blockName, {"leaves", "log"}); }

} // namespace terra_reshape::worldgen::decoration
