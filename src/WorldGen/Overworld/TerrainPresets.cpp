#include "WorldGen/Overworld/MacroTerrain.h"
#include <algorithm>
#include <iterator>

namespace terra_reshape::worldgen {

bool applyTerrainPreset(Config& config, std::string_view presetName) {
    // 各预设以 grand 为基准，只列出不同的参数。
    static constexpr TerrainPreset presets[] = {
        kGrandTerrainPreset,
        {
            .name = "vanilla_plus",
            .overworld = {
                .elevationAmplitude = 0.03f,
                .viewReliefBlocks   = 42.0f,
                .jaggednessBoost    = 0.03f,
                .mountainFactor     = 0.92f,
                .canyonDepth        = 0.06f,
                .peakHeight         = 307,
                .oceanProtectionMax = -0.42f,
            },
            .landforms = {
                .provinceSize   = 2200,
                .blendWidth     = 400,
                .vanillaWeight  = 14.0f,
                .plateauWeight  = 1.0f,
                .alpineWeight   = 1.5f,
                .karstWeight    = 0.5f,
                .basinWeight    = 0.5f,
                .cuestaWeight   = 0.8f,
                .foldedWeight   = 0.6f,
                .volcanoWeight  = 0.2f,
                .butteWeight    = 0.6f,
                .riftWeight     = 0.4f,
                .cellVariation  = 0.3f,
                .hillsAmplitude = 0.10f,
                .plateauHeight  = 0.20f,
                .plateauStep    = 16,
                .alpineHeight   = 0.70f,
                .karstHeight    = 0.28f,
                .karstSpacing   = 72,
                .basinDepth     = 0.10f,
                .cuestaHeight   = 0.15f,
                .foldedHeight   = 0.20f,
                .volcanoHeight  = 0.55f,
                .volcanoSpacing = 1000,
                .butteHeight    = 0.20f,
                .butteSpacing   = 260,
            },
            .coast = {
                .vanillaWeight  = 3.0f,
                .cliffWeight    = 1.0f,
                .stackWeight    = 0.6f,
                .fjordWeight    = 0.4f,
                .duneWeight     = 0.55f,
                .spitWeight     = 0.30f,
                .platformWeight = 0.35f,
                .cliffHeight    = 0.10f,
                .stackHeight    = 0.14f,
                .stackSpacing   = 80,
                .fjordFloorY    = 46,
            },
            .caves  = {.cavernStrength = 0.20f, .fissureStrength = 0.15f, .networkStrength = 0.18f},
            .nether = {.hallOpenness = 0.18f, .pillarStrength = 0.15f},
            .end    = {.outerIslandBoost = 0.20f, .verticalLayering = 0.15f},
        },
        {
            .name = "extreme",
            .overworld = {
                .continentScale     = 1.3f,
                .elevationAmplitude = 0.08f,
                .viewReliefBlocks   = 60.0f,
                .jaggednessBoost    = 0.14f,
                .mountainFactor     = 0.72f,
                .canyonDepth        = 0.22f,
                .peakHeight         = 315,
            },
            .landforms = {
                .provinceSize   = 3200,
                .blendWidth     = 420,
                .vanillaWeight  = 1.0f,
                .hillsWeight    = 2.0f,
                .plateauWeight  = 2.5f,
                .alpineWeight   = 3.0f,
                .karstWeight    = 1.5f,
                .cuestaWeight   = 1.5f,
                .foldedWeight   = 1.5f,
                .volcanoWeight  = 1.0f,
                .butteWeight    = 1.2f,
                .riftWeight     = 1.1f,
                .cellVariation  = 0.55f,
                .hillsAmplitude = 0.20f,
                .plateauHeight  = 0.42f,
                .plateauStep    = 22,
                .alpineHeight   = 1.35f,
                .karstHeight    = 0.65f,
                .karstSpacing   = 88,
                .basinDepth     = 0.18f,
                .cuestaHeight   = 0.30f,
                .foldedHeight   = 0.42f,
                .volcanoHeight  = 1.10f,
                .volcanoSpacing = 800,
                .butteHeight    = 0.42f,
                .butteSpacing   = 220,
            },
            .coast = {
                .regionSize     = 1000,
                .vanillaWeight  = 0.8f,
                .cliffWeight    = 2.0f,
                .stackWeight    = 1.4f,
                .fjordWeight    = 1.2f,
                .duneWeight     = 1.0f,
                .spitWeight     = 0.70f,
                .platformWeight = 0.85f,
                .cliffHeight    = 0.22f,
                .stackHeight    = 0.28f,
                .stackSpacing   = 64,
                .fjordFloorY    = 30,
            },
            .caves  = {.cavernStrength = 0.50f, .fissureStrength = 0.40f, .networkStrength = 0.55f},
            .nether = {.hallOpenness = 0.45f, .pillarStrength = 0.40f},
            .end    = {.outerIslandBoost = 0.55f, .verticalLayering = 0.48f},
        },
    };

    auto const* preset = std::ranges::find(presets, presetName, &TerrainPreset::name);
    if (preset == std::end(presets)) {
        return false;
    }

    // 预设只调整生成参数，保留服主选择的功能开关。
    auto apply = [](auto& section, auto values) {
        values.enabled = section.enabled;
        section = values;
    };
    auto overworld = preset->overworld;
    overworld.villages          = config.overworld.villages;
    overworld.dungeons          = config.overworld.dungeons;
    overworld.mineshafts        = config.overworld.mineshafts;
    overworld.volumetricTerrain = config.overworld.volumetricTerrain;
    overworld.canyonFloorY      = config.overworld.canyonFloorY;
    auto landforms = preset->landforms;
    landforms.beltWidthScale = config.landforms.beltWidthScale;
    landforms.beltLengthScale = config.landforms.beltLengthScale;

    config.preset = preset->name;
    apply(config.overworld, overworld);
    apply(config.landforms, landforms);
    apply(config.coast, preset->coast);
    apply(config.ocean, preset->ocean);

    config.caves.cavernStrength   = preset->caves.cavernStrength;
    config.caves.fissureStrength  = preset->caves.fissureStrength;
    config.caves.networkStrength  = preset->caves.networkStrength;
    config.nether.hallOpenness    = preset->nether.hallOpenness;
    config.nether.pillarStrength  = preset->nether.pillarStrength;
    config.end.outerIslandBoost   = preset->end.outerIslandBoost;
    config.end.verticalLayering   = preset->end.verticalLayering;
    return true;
}

} // namespace terra_reshape::worldgen
