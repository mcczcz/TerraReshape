#pragma once

#include "mc/world/level/block/Block.h"
#include "mc/world/level/block/BlockVolume.h"

namespace terra_reshape::worldgen {

// 体积的 Y 下标从维度底部算起，区块高度图则存储世界 Y + 1。
class TerrainVolume {
public:
    explicit TerrainVolume(BlockVolume& box)
    : bottom(box.mDimensionBottom), end(bottom + box.mHeight), mBox(box) {}

    bool isChunk() const {
        return mBox.mWidth == 16 && mBox.mDepth == 16 && end > bottom && mBox.mBlocks->mBegin
            && mBox.mBlocks->mEnd - mBox.mBlocks->mBegin >= 256 * (end - bottom);
    }

    Block const*& at(int x, int y, int z) const {
        return mBox.mBlocks->mBegin[(x * 16 + z) * (end - bottom) + y - bottom];
    }

    int top(int x, int z, Block const* air) const {
        int y = end - 1;
        while (y >= bottom && at(x, y, z) == air) --y;
        return y;
    }

    int const bottom, end;

private:
    BlockVolume& mBox;
};

} // namespace terra_reshape::worldgen
