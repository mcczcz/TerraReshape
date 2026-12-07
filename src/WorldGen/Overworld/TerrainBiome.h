#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <string_view>

namespace terra_reshape::worldgen {

enum class TerrainBiome : uint8_t {
    Meadow, Grove, Pine, Stony, Jagged, Frozen, SnowSlope, Mesa, Eroded, Wooded, SnowTaiga, IceRiver,
    Shore, Bamboo, Jungle, Lush, Dripstone, Swamp, Mangrove, Gravel, Plains, SunflowerPlains, IcePlains,
    Hills, Plateau, Alpine, Karst, Basin, Cuesta, Folded, Volcano, Butte, Rift,
    Treeline, AlpineMeadow, AlpineScree, AlpineCrags, Glacier, CirqueTarn,
    FoldedVale, DrumlinPasture, BrokenHills, Tepui, BadlandsGully, DolineMeadow,
    StoneForest, SaltFlat, MoraineLakes, Caldera, VolcanicFoothills, LavaField,
    InselbergSavanna, RiftLake, SeaCliffs, Fjord, DuneCoast, SaltMarsh,
    RockyShore, Atoll, VolcanicIsle, AbyssalTrench, OxbowWetland, Floodplain,
    KarstCavern, SunlitHall,
    Original
};
inline constexpr std::array biomeNames{
    "meadow", "grove", "mega_taiga", "stony_peaks", "jagged_peaks", "frozen_peaks", "snowy_slopes",
    "mesa", "mesa_bryce", "mesa_plateau_stone", "cold_taiga", "frozen_river", "stone_beach",
    "bamboo_jungle", "jungle", "lush_caves", "dripstone_caves", "swampland", "mangrove_swamp", "extreme_hills_mutated",
    "plains", "sunflower_plains", "ice_plains",
    "hills", "plateau", "alpine", "karst", "basin", "cuesta", "folded", "volcano", "butte", "rift",
    "treeline", "alpine_meadow", "alpine_scree", "alpine_crags", "glacier",
    "cirque_tarn", "folded_vale", "drumlin_pasture", "broken_hills", "tepui",
    "badlands_gully", "doline_meadow", "stone_forest", "salt_flat", "moraine_lakes",
    "caldera", "volcanic_foothills", "lava_field", "inselberg_savanna", "rift_lake",
    "sea_cliffs", "fjord", "dune_coast", "salt_marsh", "rocky_shore",
    "atoll", "volcanic_isle", "abyssal_trench", "oxbow_wetland", "floodplain",
    "karst_cavern", "sunlit_hall",
};
static_assert(biomeNames.size() == static_cast<size_t>(TerrainBiome::Original));

inline TerrainBiome customBiome(std::string_view id) {
    if (!id.starts_with("terrareshape:")) return TerrainBiome::Original;
    id.remove_prefix(sizeof("terrareshape:") - 1);
    auto it = std::find(biomeNames.begin() + static_cast<size_t>(TerrainBiome::Hills), biomeNames.end(), id);
    return static_cast<TerrainBiome>(it - biomeNames.begin());
}

} // namespace terra_reshape::worldgen
