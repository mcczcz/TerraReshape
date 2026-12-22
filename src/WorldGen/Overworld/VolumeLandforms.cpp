#include "WorldGen/Overworld/VolumeLandforms.h"
#include "WorldGen/Overworld/MacroTerrain.h"
#include "WorldGen/Overworld/TerrainVolume.h"
#include "Core/Noise/Noise.h"
#include <algorithm>
#include <array>
#include <cmath>

namespace terra_reshape::worldgen {
void removeDetachedStone(TerrainVolume const& volume, int baseX, int baseZ, std::vector<short>* heights,
    std::shared_ptr<Config const> const& cfg, uint64_t seed, OverworldNoises3d const& noises) {
    // 在三线性插值后的真实方块上做六邻接。只删完整观测到、四周为空气的小石块；
    // 接到区块边界或保护带的组件交给原版保留，不能把邻块中的桥墩判为悬空。
    std::array<float,25> patch{};
    bool any = false;
    for (int i = 0; i < 5; ++i) for (int j = 0; j < 5; ++j) {
        patch[i*5+j] = probeDensitySculpt(cfg, baseX/4+i, baseZ/4+j, seed, noises).shattered;
        any |= patch[i*5+j] > 0.12f;
    }
    if (!any) return;
    static auto* const air = Block::tryGetFromRegistry("minecraft:air").as_ptr();
    static auto* const stone = Block::tryGetFromRegistry("minecraft:stone").as_ptr();
    if (!air || !stone) return;
    int const lo = std::max(48, volume.bottom + 1), hi = std::min(255, volume.end - 2);
    if (lo >= hi) return;
    int const layers = hi - lo + 1;
    std::vector<uint8_t> visited(256 * layers);
    std::vector<int> component;
    std::array<bool,256> changed{};
    constexpr int steps[][3] = {{-1,0,0},{1,0,0},{0,-1,0},{0,1,0},{0,0,-1},{0,0,1}};
    for (int x = 1; x < 15; ++x) for (int z = 1; z < 15; ++z) {
        if (patch[((x+2)/4)*5+(z+2)/4] <= 0.12f) continue;
        for (int y = hi; y > lo; --y) {
            int const start = ((x*16+z)*layers) + y-lo;
            if (visited[start] || volume.at(x,y,z) != stone || volume.at(x,y-1,z) != air) continue;
            component.clear();
            component.push_back(start);
            visited[start] = 2; // 2：本次组件，1：已确定保留
            bool anchored = false;
            for (size_t i = 0; !anchored && component.size() <= 48 && i < component.size(); ++i) {
                int const n = component[i], c = n / layers, cy = lo + n % layers;
                for (auto const& dir : steps) {
                    int const xx = c/16+dir[0], yy = cy+dir[1], zz = c%16+dir[2];
                    if (xx < 0 || xx >= 16 || zz < 0 || zz >= 16 || yy < lo || yy > hi) { anchored=true; continue; }
                    auto* b = volume.at(xx,yy,zz);
                    if (b == air) continue;
                    if (b != stone) { anchored=true; continue; }
                    int const k = (xx*16+zz)*layers+yy-lo;
                    if (visited[k] == 1) { anchored=true; break; }
                    if (!visited[k]) { visited[k]=2; component.push_back(k); }
                }
            }
            for (int n : component) visited[n]=1;
            if (anchored || component.size() > 48) continue;
            // 岛的薄边可能与岛体仅对角邻接，即使小于清理阈值也不删。
            bool islandStone = false;
            for (int n : component) {
                int const c = n/layers, yy = lo+n%layers;
                if (isIslandStone(baseX+c/16, yy, baseZ+c%16, cfg, seed, noises)) {
                    islandStone = true; break;
                }
            }
            if (islandStone) continue;
            for (int n : component) {
                int const c = n/layers;
                volume.at(c/16,lo+n%layers,c%16)=air;
                changed[c]=true;
            }
        }
    }
    if (heights && heights->size() >= 256)
        for (int c = 0; c < 256; ++c) if (changed[c])
            (*heights)[(c%16)*16+c/16] = static_cast<short>(volume.top(c/16,c%16,air)+1);
}

} // namespace terra_reshape::worldgen
