#pragma once

#include "WorldGen/Decoration/BiomeRules.h"
#include "WorldGen/Decoration/Palette.h"

#include "Core/Noise/Noise.h"
#include "WorldGen/Overworld/MacroTerrain.h"
#include "WorldGen/Overworld/SurfaceEcology.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>

class LevelChunk;

namespace terra_reshape::worldgen::decoration {

inline constexpr int kSeaLevel      = 63;
inline constexpr int directions[][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}};

// 与群系边界无关的连续斑块。只在共享的四格采样网上求噪声，树木与林下层共用插值结果。
struct HabitatPatch {
    float glade{}, bloom{}, windfall{};
    float young{}, ancient{}, regrowth{}, decline{};
    float woodlandCover{}; // 周围真实林地占比，供林缘两侧共用
};

struct ColumnInfo {
    int              y      = 0;
    int              canopy = 0;
    bool             valid  = false; // 顶部为自然地面
    bool             liquid = false;
    bool             blocked = false;
    bool             shaded = false;
    bool             planted = false;
    bool             water = false;
    int              waterY{};
    float            dither{};
    ElevationBands   lines{};
    HabitatPatch     patch{};
    ProvinceClimate  climate{};
    std::string_view biome;
    Kind kind{Kind::Original};
    uint64_t         biomeHash = 0;
    LandformSurfaceProbe probe{};
};

enum class Seabed { Mudflat, Sand, Rock, Reef, Kelp, Basalt, Vent, Abyss, Trench };

// 两次装饰取到的列顶不同，水深始终从实测水面算起。
[[nodiscard]] bool isSeaColumn(ColumnInfo const& c);
[[nodiscard]] Seabed seabedAt(ColumnInfo const& c, int depth);

struct StrataColumn {
    std::array<Block const*, 12> rock{};
    std::array<uint16_t, 12> top{};
    int period{};
    double phase{}, wx{}, wz{};
    uint64_t seed{};
    Block const* lens{};

    Block const* at(int y) const {
        if (!period) return nullptr;
        if (lens && noise::perlin3D(wx / 40.0, y / 8.0, wz / 40.0, seed) > 0.55f) return lens;
        int const level = static_cast<int>(std::floor(y + phase));
        int const k = (level % period + period) % period;
        return rock[std::upper_bound(top.begin(), top.end(), k) - top.begin()];
    }
};

struct SurfaceSample {
    ProvinceClimate climate{};
    LandformSurfaceProbe probe{};
    HabitatPatch patch{};
};

using SurfaceSamples = std::array<SurfaceSample, 25>;

class TerrainColumns {
protected:
    TerrainColumns(::LevelChunk& chunk, uint64_t seed, OverworldNoises3d const* noises,
                   std::shared_ptr<Config const> const& config);

    ::LevelChunk&  mChunk;
    Palette const& mPal;
    uint64_t       mSeed;
    OverworldNoises3d const* mNoises;
    std::shared_ptr<Config const> mConfigPtr;
    Config const&  mConfig;
    int            mMinY;
    int            mMinX;
    int            mMinZ;
    int            mChunkX;
    int            mChunkZ;

    std::array<ColumnInfo, 18 * 18> mCols{};
    std::shared_ptr<SurfaceSamples const> mSurfaceSamples;

    [[nodiscard]] static int idx(int x, int z) { return (x + 1) * 18 + z + 1; }

    [[nodiscard]] ColumnInfo const& col(int x, int z) const {
        return mCols[idx(x, z)];
    }

    float sobelSlope(int x, int z) const {
        auto h = [&](int dx, int dz) { return static_cast<float>(col(x + dx, z + dz).y); };
        float const gx = (h(1,-1) + 2*h(1,0) + h(1,1) - h(-1,-1) - 2*h(-1,0) - h(-1,1)) / 8.0f;
        float const gz = (h(-1,1) + 2*h(0,1) + h(1,1) - h(-1,-1) - 2*h(0,-1) - h(1,-1)) / 8.0f;
        return std::hypot(gx, gz);
    }

    float curvature(int x, int z) const {
        return (4.0f * col(x, z).y - col(x-1, z).y - col(x+1, z).y - col(x, z-1).y - col(x, z+1).y) / 4.0f;
    }

    int lowestNeighbor(int x, int z) const {
        return std::min({col(x-1, z).y, col(x+1, z).y, col(x, z-1).y, col(x, z+1).y});
    }

    bool inRockCleft(int x, int z) const {
        int const y = col(x, z).y;
        auto wall = [&](int dx, int dz) {
            for (int step = 1; step <= 2; ++step) {
                int const nx = x + step * dx, nz = z + step * dz;
                if (nx < -1 || nx > 16 || nz < -1 || nz > 16) break;
                auto const& n = col(nx, nz);
                if (n.valid && n.y >= y + 2) return true;
            }
            return false;
        };
        return (wall(-1, 0) && wall(1, 0)) || (wall(0, -1) && wall(0, 1));
    }

    [[nodiscard]] float noiseAt(int x, int z, double scale, uint64_t salt) const {
        return noise::perlin2D((mMinX + x) / scale, (mMinZ + z) / scale, noise::deriveSeed(mSeed, salt));
    }

    [[nodiscard]] uint32_t hashAt(int x, int y, int z, uint64_t salt) const {
        return noise::rehash(noise::cellHash2D(mMinX + x, mMinZ + z, noise::deriveSeed(mSeed, salt)), static_cast<uint32_t>(y));
    }

    StrataColumn strataAt(int x, int z) const;
    float exposureAt(int x, int z) const;
    float snowLineAt(int x, int z) const;
    float rockLineAt(int x, int z) const;
    float treeLineAt(int x, int z) const;
    bool watersideAt(int x, int z) const;
    [[nodiscard]] static bool isSteepProvince(LandformSurfaceProbe const& probe);

    template <class ScanGround>
    void sampleColumns(ScanGround scanGround) {
        mSurfaceSamples = surfaceSamplesAt(mConfigPtr, mNoises, mSeed, mChunkX, mChunkZ);
        for (int x = 0; x < 16; ++x) {
            for (int z = 0; z < 16; ++z) {
                ColumnInfo& c = mCols[idx(x, z)];
                scanGround(x, z, c);
                sampleEnvironment(x, z, c);
            }
        }
    }

private:
    static std::shared_ptr<SurfaceSamples const> surfaceSamplesAt(
        std::shared_ptr<Config const> const& config, OverworldNoises3d const* noises, uint64_t seed, int chunkX, int chunkZ
    );
    void sampleEnvironment(int x, int z, ColumnInfo& c);
};

} // namespace terra_reshape::worldgen::decoration
