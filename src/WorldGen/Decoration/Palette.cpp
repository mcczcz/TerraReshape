#include "WorldGen/Decoration/Palette.h"

#include "mc/world/level/block/VanillaStates.h"
#include "mc/world/level/block/registry/BlockTypeRegistry.h"
#include <initializer_list>
#include <string>

namespace terra_reshape::worldgen::decoration {

[[nodiscard]] ::Block const* findBlock(std::string_view name) {
    auto&               registry = ::BlockTypeRegistry::get();
    ::HashedString const hashed{name};
    if (!registry.lookupByName(hashed, false)) {
        return nullptr;
    }
    return &registry.getDefaultBlockState(hashed, false);
}

namespace {

[[nodiscard]] std::vector<::Block const*> findBlocks(std::initializer_list<std::string_view> names) {
    std::vector<::Block const*> out;
    for (auto name : names) {
        if (auto const* block = findBlock(name)) {
            out.push_back(block);
        }
    }
    return out;
}

std::vector<::Block const*> flowerBedStates(std::string_view name) {
    std::vector<::Block const*> states;
    if (auto const* base = findBlock(name)) {
        for (int growth = 0; growth < 4; ++growth) {
            for (auto direction : {"north", "south", "east", "west"}) {
                auto state = ::Block::tryGetFromRegistry(::HashedString{name},
                    {{"growth", growth}, {"minecraft:cardinal_direction", std::string(direction)}});
                if (state) states.push_back(&*state);
            }
        }
        if (states.empty()) states.push_back(base);
    }
    return states;
}

[[nodiscard]] Palette buildPalette() {
    Palette p{};
    p.stone      = findBlock("minecraft:stone");
    p.grassBlock = findBlock("minecraft:grass_block");
    p.dirt       = findBlock("minecraft:dirt");
    p.snow       = findBlock("minecraft:snow");
    p.ice        = findBlock("minecraft:ice");
    p.packedIce  = findBlock("minecraft:packed_ice");
    p.blueIce    = findBlock("minecraft:blue_ice");
    p.duneSand   = findBlock("minecraft:sand");
    p.frozen.add(p.ice);
    p.frozen.add(p.packedIce);
    p.frozen.add(p.blueIce);
    p.gravel     = findBlock("minecraft:gravel");
    p.clay       = findBlock("minecraft:clay");
    p.water      = findBlock("minecraft:water");
    p.lava       = findBlock("minecraft:lava");
    p.magma      = findBlock("minecraft:magma");
    p.shortGrass = findBlock("minecraft:short_grass");
    p.fern = findBlock("minecraft:fern");
    p.reeds = findBlock("minecraft:reeds");
    p.orchid = findBlock("minecraft:blue_orchid");
    p.oak = {findBlock("minecraft:oak_log"), findBlock("minecraft:oak_leaves")};
    p.birch = {findBlock("minecraft:birch_log"), findBlock("minecraft:birch_leaves")};
    p.spruce = {findBlock("minecraft:spruce_log"), findBlock("minecraft:spruce_leaves")};
    p.jungle = {findBlock("minecraft:jungle_log"), findBlock("minecraft:jungle_leaves")};
    p.cherry = {findBlock("minecraft:cherry_log"), findBlock("minecraft:cherry_leaves")};
    p.mangrove = {findBlock("minecraft:mangrove_log"), findBlock("minecraft:mangrove_leaves")};
    p.acacia = {findBlock("minecraft:acacia_log"), findBlock("minecraft:acacia_leaves")};
    p.petals = flowerBedStates("minecraft:pink_petals");
    p.litter = flowerBedStates("minecraft:leaf_litter");
    p.wildflowers = flowerBedStates("minecraft:wildflowers");
    p.mushrooms = findBlocks({"minecraft:brown_mushroom", "minecraft:red_mushroom"});
    p.mossCarpet = findBlock("minecraft:moss_carpet");
    p.dryGrass = findBlock("minecraft:short_dry_grass");
    p.bush = findBlock("minecraft:bush");
    p.azalea = findBlock("minecraft:azalea");
    p.floweringAzalea = findBlock("minecraft:flowering_azalea");
    p.berries = findBlock("minecraft:sweet_berry_bush");
    p.deadBush = findBlock("minecraft:deadbush");
    p.bamboo = findBlock("minecraft:bamboo");
    p.cactus = findBlock("minecraft:cactus");
    p.cactusFlower = findBlock("minecraft:cactus_flower");
    p.tallDryGrass = findBlock("minecraft:tall_dry_grass");
    p.bubbleDown = ::Block::tryGetFromRegistry(::HashedString{"minecraft:bubble_column"}, {{"drag_down", true}}).as_ptr();
    p.dripstone = findBlock("minecraft:dripstone_block");
    if (auto const* pointed = findBlock("minecraft:pointed_dripstone")) {
        for (int hanging = 0; hanging < 2; ++hanging) {
            auto oriented = pointed->setState(VanillaStates::HangingBit(), hanging != 0);
            if (!oriented) continue;
            auto& parts = p.pointedDripstone[hanging];
            for (size_t i = 0; i < parts.size(); ++i) {
                parts[i] = oriented->setState(VanillaStates::SpeleothemThickness(), static_cast<int>(i)).as_ptr();
            }
        }
    }
    p.sporeBlossom = findBlock("minecraft:spore_blossom");
    p.dripleaf = findBlock("minecraft:big_dripleaf");
    p.smoothSandstone = findBlock("minecraft:smooth_sandstone");
    p.smoothStone = findBlock("minecraft:smooth_stone");
    p.seagrass = findBlock("minecraft:seagrass");
    p.kelp = findBlock("minecraft:kelp");
    p.amethyst = findBlock("minecraft:amethyst_block");
    p.pickle = findBlock("minecraft:sea_pickle");
    p.lily = findBlock("minecraft:waterlily");
    p.lichen = ::Block::tryGetFromRegistry(::HashedString{"minecraft:glow_lichen"},
        {{"multi_face_direction_bits", 1}}).as_ptr();
    p.corals = findBlocks({"minecraft:tube_coral_block", "minecraft:brain_coral_block", "minecraft:fire_coral_block",
                           "minecraft:bubble_coral_block", "minecraft:horn_coral_block"});
    p.fireflyBush = findBlock("minecraft:firefly_bush");
    // 从岩壁朝藤蔓看，附着面分别朝东、西、南、北。
    constexpr int supportBits[] = {8, 2, 1, 4};
    for (int i = 0; i < 4; ++i) {
        auto vine = ::Block::tryGetFromRegistry(::HashedString{"minecraft:vine"}, {{"vine_direction_bits", supportBits[i]}});
        if (vine) p.wallVines[i] = &*vine;
    }
    p.meadowFlowers = findBlocks({"minecraft:dandelion", "minecraft:oxeye_daisy", "minecraft:cornflower", "minecraft:poppy"});
    p.alpineFlowers = findBlocks({"minecraft:cornflower", "minecraft:oxeye_daisy", "minecraft:azure_bluet", "minecraft:allium"});
    p.moss = findBlock("minecraft:moss_block");
    p.berryVine = findBlock("minecraft:cave_vines_head_with_berries");
    p.caveVine = findBlock("minecraft:cave_vines");
    p.mud = findBlock("minecraft:mud");
    p.podzol = findBlock("minecraft:podzol");
    p.coarseDirt = findBlock("minecraft:coarse_dirt");
    for (auto* soil : {p.grassBlock, p.dirt, p.moss, p.podzol, p.coarseDirt, p.mud}) p.plantSoil.add(soil);
    p.calcite = findBlock("minecraft:calcite");
    p.diorite = findBlock("minecraft:diorite");
    p.mossyCobble = findBlock("minecraft:mossy_cobblestone");
    p.cobble = findBlock("minecraft:cobblestone");
    p.basalt = findBlock("minecraft:smooth_basalt");
    p.obsidian = findBlock("minecraft:obsidian");
    p.ash = findBlock("minecraft:gray_concrete_powder");
    p.saltCrust = findBlock("minecraft:white_terracotta");
    p.blackstone = findBlock("minecraft:blackstone");
    p.andesite = findBlock("minecraft:andesite");
    p.deepslate = findBlock("minecraft:deepslate");
    p.sandstone = findBlock("minecraft:sandstone");
    p.redSandstone = findBlock("minecraft:red_sandstone");
    p.redSand = findBlock("minecraft:red_sand");
    p.hardenedClay = findBlock("minecraft:hardened_clay");
    p.terracotta = findBlock("minecraft:orange_terracotta");
    p.granite = findBlock("minecraft:granite");
    if (!p.shortGrass) {
        p.shortGrass = findBlock("minecraft:tallgrass");
    }

    p.flowing = findBlock("minecraft:flowing_water");
    p.air = findBlock("minecraft:air");
    p.tuff = findBlock("minecraft:tuff");
    p.strataStone = findBlocks({"minecraft:stone", "minecraft:calcite", "minecraft:diorite", "minecraft:stone"});
    p.shale = findBlocks({"minecraft:tuff", "minecraft:deepslate", "minecraft:andesite", "minecraft:deepslate"});
    for (int layers = 1; layers <= 7; ++layers) {
        auto state = Block::tryGetFromRegistry(HashedString{"minecraft:snow_layer"}, {{"height", layers - 1}});
        p.snowLayers[layers - 1] = state.as_ptr();
    }
    p.strataDry = findBlocks(
        {"minecraft:hardened_clay",
         "minecraft:orange_terracotta",
         "minecraft:yellow_terracotta",
         "minecraft:hardened_clay",
         "minecraft:white_terracotta",
         "minecraft:red_terracotta",
         "minecraft:brown_terracotta",
         "minecraft:light_gray_terracotta"}
    );
    p.volcanic   = findBlocks({"minecraft:smooth_basalt", "minecraft:basalt", "minecraft:blackstone", "minecraft:tuff"});
    for (auto* layer : p.strataDry) p.rock.add(layer);
    p.scree      = findBlocks({"minecraft:gravel", "minecraft:cobblestone", "minecraft:andesite", "minecraft:gravel"});
    for (auto const* materials : {&p.strataStone, &p.shale, &p.strataDry, &p.volcanic, &p.scree}) {
        for (auto* block : *materials) p.barrenTreeBase.add(block);
    }
    for (auto* block : {p.deepslate, p.sandstone, p.redSandstone, p.obsidian, p.magma, p.mossyCobble,
                        p.ice, p.packedIce, p.blueIce}) p.barrenTreeBase.add(block);

    for (auto name :
         {"minecraft:grass_block",
          "minecraft:dirt",
          "minecraft:coarse_dirt",
          "minecraft:podzol",
          "minecraft:mycelium",
          "minecraft:mud",
          "minecraft:dirt_with_roots",
          "minecraft:moss_block",
          "minecraft:snow",
          "minecraft:gravel"}) {
        p.soil.add(findBlock(name));
    }
    for (auto name :
         {"minecraft:stone",
          "minecraft:andesite",
          "minecraft:diorite",
          "minecraft:granite",
          "minecraft:tuff",
          "minecraft:calcite",
          "minecraft:deepslate",
          "minecraft:sandstone",
          "minecraft:red_sandstone",
          "minecraft:clay"}) {
        p.rock.add(findBlock(name));
    }
    for (auto name : {"minecraft:sand", "minecraft:red_sand", "minecraft:sandstone", "minecraft:red_sandstone"}) {
        p.sand.add(findBlock(name));
    }
    for (auto name :
         {"minecraft:grass_block",
          "minecraft:dirt",
          "minecraft:coarse_dirt",
          "minecraft:podzol",
          "minecraft:mycelium",
          "minecraft:mud",
          "minecraft:dirt_with_roots",
          "minecraft:moss_block",
          "minecraft:snow",
          "minecraft:gravel",
          "minecraft:stone",
          "minecraft:andesite",
          "minecraft:diorite",
          "minecraft:granite",
          "minecraft:tuff",
          "minecraft:calcite",
          "minecraft:deepslate",
          "minecraft:sand",
          "minecraft:red_sand",
          "minecraft:sandstone",
          "minecraft:red_sandstone",
          "minecraft:clay",
          "minecraft:packed_ice",
          "minecraft:blue_ice",
          "minecraft:ice",
          "minecraft:hardened_clay",
          "minecraft:orange_terracotta",
          "minecraft:yellow_terracotta",
          "minecraft:white_terracotta",
          "minecraft:red_terracotta",
          "minecraft:brown_terracotta",
          "minecraft:light_gray_terracotta",
          "minecraft:smooth_basalt",
          "minecraft:basalt",
          "minecraft:blackstone"}) {
        p.ground.add(findBlock(name));
    }
    for (auto name : {"minecraft:magma", "minecraft:smooth_sandstone", "minecraft:dripstone_block",
                      "minecraft:sulfur", "minecraft:cinnabar", "minecraft:cobblestone", "minecraft:smooth_stone"}) {
        auto* block = findBlock(name);
        p.ground.add(block);
        p.rock.add(block);
    }
    return p;
}

} // namespace

[[nodiscard]] Palette const& palette() {
    static Palette const instance = buildPalette();
    return instance;
}

} // namespace terra_reshape::worldgen::decoration
