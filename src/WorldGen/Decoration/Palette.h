#pragma once

#include "mc/world/level/block/Block.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <string_view>
#include <vector>

namespace terra_reshape::worldgen::decoration {

class BlockSet {
public:
    void add(::Block const* block) {
        if (block) {
            mTypes.push_back(&block->getBlockType());
        }
    }

    [[nodiscard]] bool contains(::Block const& block) const {
        return std::ranges::find(mTypes, &block.getBlockType()) != mTypes.end();
    }

private:
    std::vector<::BlockType const*> mTypes;
};

struct TreeBlocks {
    ::Block const* log;
    ::Block const* leaves;
};

// 地表材质表用到的方块；查不到的方块（版本差异）自动跳过，对应规则退化或停用。
struct Palette {
    ::Block const* stone      = nullptr;
    ::Block const* grassBlock = nullptr;
    ::Block const* dirt       = nullptr;
    ::Block const* snow       = nullptr;
    ::Block const* ice        = nullptr;
    ::Block const* packedIce  = nullptr;
    ::Block const* blueIce    = nullptr;
    ::Block const* duneSand   = nullptr;
    ::Block const* gravel     = nullptr;
    ::Block const* clay       = nullptr;
    ::Block const* water      = nullptr;
    ::Block const* lava       = nullptr;
    ::Block const* magma      = nullptr;
    ::Block const* shortGrass = nullptr;
    ::Block const* fern = nullptr;
    ::Block const* reeds = nullptr;
    ::Block const* orchid = nullptr;
    std::vector<::Block const*> meadowFlowers, alpineFlowers;
    BlockSet plantSoil;
    BlockSet barrenTreeBase;
    TreeBlocks oak{}, birch{}, spruce{}, jungle{}, acacia{}, cherry{}, mangrove{};
    std::vector<::Block const*> petals, litter, wildflowers, mushrooms;
    ::Block const* mossCarpet{}, *dryGrass{}, *bush{}, *fireflyBush{};
    std::array<::Block const*, 4> wallVines{};
    ::Block const* azalea{}, *floweringAzalea{}, *berries{}, *deadBush{}, *smoothSandstone{}, *smoothStone{};
    ::Block const* bamboo{}, *cactus{}, *cactusFlower{}, *tallDryGrass{}, *bubbleDown{};
    ::Block const* dripstone{}, *sporeBlossom{}, *dripleaf{}, *lichen{}, *seagrass{}, *kelp{}, *pickle{}, *lily{};
    std::vector<::Block const*> corals;
    ::Block const* moss = nullptr;
    ::Block const* berryVine = nullptr;
    ::Block const* caveVine = nullptr;
    // 分别为地面石笋、悬挂钟乳石，按尖端、锥段、中段、基部排列。
    std::array<std::array<::Block const*, 4>, 2> pointedDripstone{};
    ::Block const* mud = nullptr;
    ::Block const* podzol = nullptr;
    ::Block const* coarseDirt = nullptr;
    ::Block const* calcite = nullptr;
    ::Block const* amethyst = nullptr;
    ::Block const* diorite = nullptr;
    ::Block const* mossyCobble = nullptr;
    ::Block const* cobble = nullptr;
    ::Block const* basalt{}, *obsidian{}, *ash{}, *saltCrust{}, *blackstone{};
    ::Block const* andesite{}, *deepslate{}, *sandstone{}, *redSandstone{};
    ::Block const* redSand{}, *hardenedClay{}, *terracotta{}, *granite{};

    std::vector<::Block const*> strataStone;
    std::vector<::Block const*> strataDry;
    std::vector<::Block const*> volcanic;
    std::vector<::Block const*> scree;
    std::array<::Block const*, 7> snowLayers{};
    ::Block const* tuff{}, *flowing{}, *air{};
    std::vector<::Block const*> shale;

    BlockSet ground; // 判定为自然地面（向下扫描到此为止）
    BlockSet soil;   // 表土：可被雪、碎石、火山岩覆盖
    BlockSet rock;   // 自然岩石：可被岩层条带替换
    BlockSet sand;
    BlockSet frozen;
};

[[nodiscard]] ::Block const* findBlock(std::string_view name);
[[nodiscard]] Palette const& palette();

[[nodiscard]] inline ::Block const* pickFrom(std::vector<::Block const*> const& list, uint32_t h) {
    return list.empty() ? nullptr : list[h % list.size()];
}

} // namespace terra_reshape::worldgen::decoration
