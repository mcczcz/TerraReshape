#include "WorldGen/Decoration/SurfacePainter.h"

#include "WorldGen/Decoration/TerrainColumns.h"

#include "WorldGen/Overworld/CaveOverhaul.h"
#include "WorldGen/Overworld/Hydrology.h"
#include "WorldGen/Overworld/TerrainVolume.h"
#include "mc/world/level/ChunkBlockPos.h"
#include "mc/world/level/biome/Biome.h"
#include "mc/world/level/chunk/LevelChunk.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <optional>

namespace terra_reshape::worldgen::decoration {

namespace {

class SurfacePainter : private TerrainColumns {
public:
    SurfacePainter(LevelChunk& chunk, TerrainVolume const& volume, core::GeneratorBinding binding,
                   std::shared_ptr<Config const> const& config, bool paintRiverBars)
    : TerrainColumns(chunk, binding.seed, binding.noises, config), mVolume(volume) {
        auto const& caves = config->caves;
        if (caves.enabled && caves.geology && caves.scenery && config->overworld.enabled
            && (config->landforms.enabled || config->coast.enabled) && mNoises
            && isOverworldMacroHookActive() && isOverworldCaveHookActive()) {
            for (int i = 0; i < 5; ++i) {
                for (int j = 0; j < 5; ++j) {
                    auto& sample = mGeology[i][j];
                    sample = GeologicCaves::sample(config, mMinX + 4 * i, mMinZ + 4 * j, binding.seed, *mNoises);
                    mCaveTop = std::max(mCaveTop, static_cast<int>(std::ceil(sample.top)) + 8);
                }
            }
        }
        if (paintRiverBars && mNoises) {
            for (int i = 0; i < 5; ++i)
                for (int j = 0; j < 5; ++j)
                    mPointBars[i][j] = riverStageAt(config, *mNoises, mMinX + 4 * i, mMinZ + 4 * j, mSeed).pointBar;
        }
    }

    void run() {
        if (!mPal.air) return;
        sampleColumns([&](int x, int z, ColumnInfo& c) {
            c.canopy = mVolume.top(x, z, mPal.air);
            c.y = c.canopy;
            if (c.y < mVolume.bottom) return;
            auto const* top = &blockAt(x, c.y, z);
            c.water = top == mPal.water || top->getTypeName() == "minecraft:flowing_water";
            c.waterY = c.y;
            c.liquid = c.water || top == mPal.lava;
            while (c.y > mVolume.bottom && (isSnowLayer(x, c.y, z) ||
                   (c.water && (mVolume.at(x, c.y, z) == mPal.water || mVolume.at(x, c.y, z) == mPal.flowing)))) --c.y;
            c.valid = mPal.ground.contains(blockAt(x, c.y, z));
        });
        // 边界及其锚点覆盖局部网格 [-1, 4]。每个网格点只取一次塑形高度。
        std::array<std::array<std::optional<float>, 6>, 6> heights{};
        auto shapedY = [&](int x, int z) {
            int const qx = x >> 2, qz = z >> 2;
            float const fx = (x & 3) * 0.25f, fz = (z & 3) * 0.25f;
            auto at = [&](int i, int j) {
                auto& h = heights[i + 1][j + 1];
                if (!h) {
                    auto const t = probeBiomeTerrain(mConfigPtr, mChunkX * 4 + i, mChunkZ * 4 + j, mSeed, *mNoises);
                    h = 128.0f * (1.0f + t.offset);
                }
                return *h;
            };
            auto row = [&](int j) {
                float const left = at(qx, j);
                return fx == 0 ? left : noise::lerp(left, at(qx + 1, j), fx);
            };
            float const first = row(qz);
            return fz == 0 ? first : noise::lerp(first, row(qz + 1), fz);
        };
        // 以边界上的实测高度为锚点，边界两侧共用世界坐标下的塑形高差。
        for (int x = -1; x <= 16; ++x) {
            for (int z = -1; z <= 16; ++z) {
                int const cx = std::clamp(x, 0, 15), cz = std::clamp(z, 0, 15);
                if (cx == x && cz == z) continue;
                auto& edge = mCols[idx(x, z)];
                edge = col(cx, cz);
                if (mNoises) edge.y += static_cast<int>(std::lround(shapedY(x, z) - shapedY(cx, cz)));
            }
        }
        carveExposedCliffs();
        for (int x = 0; x < 16; ++x)
            for (int z = 0; z < 16; ++z) decorateColumn(x, z);
    }

private:
    TerrainVolume const& mVolume;
    std::array<std::array<GeologicCaves, 5>, 5> mGeology{};
    int mCaveTop = 52;
    std::array<std::array<float, 5>, 5> mPointBars{};
    Block const& blockAt(int x, int y, int z) const { return *mVolume.at(x, y, z); }
    bool isSnowLayer(int x, int y, int z) const {
        return mPal.snowLayers[0] && &blockAt(x, y, z).getBlockType() == &mPal.snowLayers[0]->getBlockType();
    }
    void set(int x, int y, int z, Block const& block) { mVolume.at(x, y, z) = &block; }

    void carveExposedCliffs() {
        for (int x = 0; x < 16; ++x) {
            for (int z = 0; z < 16; ++z) {
                auto const& c = col(x, z);
                if (!c.valid || c.liquid) continue;
                int low = c.y;
                for (auto const& d : directions) {
                    auto const& neighbor = col(x + d[0], z + d[1]);
                    low = std::min(low, neighbor.water ? neighbor.waterY : neighbor.y);
                }
                if (c.y - low < 4) continue;
                double const wx = mMinX + x, wz = mMinZ + z;
                float const jointThreshold = 0.45f - 0.24f * c.probe.fracturedRock;
                float const minThreshold = std::min(0.45f, jointThreshold);
                float const maxThreshold = std::max(0.45f, jointThreshold);
                for (int y = std::max(mVolume.bottom, low + 1); y < c.y - 1; ++y) {
                    if (!mPal.rock.contains(blockAt(x, y, z))) continue;
                    // 细节噪声最多贡献 0.5，达不到最低剥蚀阈值时省去第二次采样。
                    float const coarse = noise::perlin3D(wx / 6.0, y / 3.0, wz / 6.0, mSeed);
                    if (coarse + 0.5f <= minThreshold) continue;
                    float const n = coarse + 0.5f * noise::perlin3D(wx / 2.5, y / 1.5, wz / 2.5, mSeed ^ 1);
                    if (n <= minThreshold) continue;
                    if (n > maxThreshold) {
                        set(x, y, z, *mPal.air);
                        continue;
                    }
                    // 只有落在节理能改变结果的区间内，才需要求岩面的节理相位。
                    float const joint = c.probe.fracturedRock * noise::smoothstep(0.50f, 0.90f,
                        static_cast<float>(std::cos(y * 0.74 + wx * 0.18 + wz * 0.11)));
                    if (n > 0.45f - 0.24f * joint) set(x, y, z, *mPal.air);
                }
            }
        }
    }

    void paint(int x, int y, int z, int depth, Block const* block, std::initializer_list<BlockSet const*> allowed) {
        if (!block) return;
        for (int yy = y; yy > y - depth && yy >= mVolume.bottom; --yy) {
            if (std::ranges::any_of(allowed, [&](BlockSet const* set) { return set->contains(blockAt(x, yy, z)); }))
                mVolume.at(x, yy, z) = block;
        }
    }

    void paintStrata(int x, int z, int top, int bottom) {
        auto const strata = strataAt(x, z);
        for (int yy = top; yy >= bottom; --yy) {
            auto const& current = blockAt(x, yy, z);
            if (!mPal.rock.contains(current) && !mPal.soil.contains(current) && !mPal.sand.contains(current)) continue;
            if (auto layer = strata.at(yy)) set(x, yy, z, *layer);
        }
    }

    void paintSeabed(int x, int z, float slope, float patch) {
        auto const& c = col(x, z);
        auto const& p = mPal;
        int const y = c.y, depth = c.waterY - y;
        auto const habitat = seabedAt(c, depth);
        float const grain = noiseAt(x, z, 6.5, 0xD3C0u);
        auto const* cap = p.gravel;
        auto const* stem = p.stone;
        int rise = 0;
        switch (habitat) {
        case Seabed::Mudflat:
            cap = slope > 0.9f ? p.gravel : patch + grain * 0.3f > 0 ? p.mud : p.clay;
            break;
        case Seabed::Sand: {
            // 缓坡沙波与水流方向一致，凹槽中的细粒沉积保留为黏土。
            float const ripple = std::sin((mMinX + x) * 0.49 + (mMinZ + z) * 0.24 + 5 * c.dither);
            cap = slope > 1.25f ? p.stone : slope > 0.65f ? p.gravel
                : patch < -0.19f && ripple < -0.3f ? p.clay : p.duneSand;
            stem = cap;
            if (depth >= 3 && depth < 17 && slope < 0.45f && ripple + grain > 0.91f) rise = 1;
            break;
        }
        case Seabed::Rock: case Seabed::Kelp:
            cap = slope < 0.55f && patch < 0.03f ? p.gravel : grain > 0.10f ? p.andesite : p.stone;
            if (grain > 0.28f && patch > 0 && slope < 1.2f) rise = 1 + int(4 * (grain - 0.28f));
            stem = p.andesite;
            break;
        case Seabed::Reef: {
            // 连续的石灰质礁座上长出颜色成片的珊瑚团，簇间保留沙沟。
            auto const cells = noise::worley2D((mMinX + x) / 9.0, (mMinZ + z) / 9.0, mSeed ^ 0xD3C1u);
            float const colony = 0.37f - cells.f1 + 0.34f * patch + 0.18f * grain;
            cap = colony < -0.12f ? p.duneSand : p.calcite;
            if (depth >= 2 && colony > 0 && slope < 1.4f && !p.corals.empty()) {
                auto const hue = noiseAt(x, z, 13, 0xD3C2u) + 0.18f * grain;
                cap = pickFrom(p.corals, static_cast<uint32_t>((hue + 2) * 6));
                stem = p.calcite;
                rise = 1 + int(colony * 8);
            }
            break;
        }
        case Seabed::Basalt: case Seabed::Vent: {
            cap = patch > 0 ? p.basalt : p.blackstone;
            if (habitat == Seabed::Vent && patch > 0.06f) {
                auto const cells = noise::worley2D((mMinX + x) / 15.0, (mMinZ + z) / 15.0, mSeed ^ 0xD3C3u);
                float const chimney = 1 - noise::smoothstep(0.02f, 0.21f, cells.f1 + 0.09f * grain);
                rise = int(8 * chimney);
                stem = p.basalt;
                if (chimney > 0.86f || (chimney > 0 && grain < -0.27f)) cap = p.magma;
            }
            break;
        }
        case Seabed::Abyss: case Seabed::Trench:
            cap = slope > 0.9f || (habitat == Seabed::Trench && patch > 0.08f) ? p.deepslate
                : patch + 0.32f * grain < 0.04f ? p.clay : p.gravel;
            break;
        default: return;
        }
        // 珊瑚和烟囱只替换连续的静水，顶端留一格水；重力方块留在原海床或有支撑的沙脊上。
        rise = std::min(rise, depth - 1);
        if (rise > 0 && stem && cap) {
            paint(x, y, z, 2, stem, {&p.ground});
            for (int dy = 1; dy <= rise && &blockAt(x, y + dy, z) == p.water; ++dy)
                set(x, y + dy, z, dy == rise || (habitat == Seabed::Reef && dy == rise - 1) ? *cap : *stem);
        } else {
            paint(x, y, z, 2, cap, {&p.ground});
        }
    }

    bool paintCoast(int x, int z, float slope, float patch) {
        auto const& c = col(x, z);
        auto const& m = c.probe.marine;
        auto const& p = mPal;
        int const y = c.y;
        if (c.liquid || p.frozen.contains(blockAt(x, y, z))) return false;
        auto const* cap = p.stone;
        if (m.table > 0.40f && y >= kSeaLevel) {
            if (slope < 0.85f && y > 70) {
                paint(x, y - 1, z, 3, p.dirt, {&p.ground});
                cap = p.grassBlock;
            } else {
                cap = y < 67 && slope < 0.75f ? p.gravel : (y + int(patch * 8)) % 9 < 3 ? p.calcite : p.sandstone;
                paint(x, y, z, std::max(2, y - lowestNeighbor(x, z)), cap, {&p.ground});
                return true;
            }
        } else if (m.cay > 0.35f && y >= kSeaLevel) {
            paint(x, y - 2, z, 3, p.sandstone, {&p.ground});
            cap = p.duneSand;
        } else if (m.skerries > 0.38f && y >= kSeaLevel) {
            cap = slope < 0.65f && y > 68 && patch < -0.13f ? p.moss : patch > 0 ? p.andesite : p.stone;
        } else if (y < kSeaLevel - 1 || y > kSeaLevel + 6) {
            return false;
        } else if (m.tidal > 0.30f) {
            float const vein = noiseAt(x, z, 11, 0xD3C4u);
            cap = y >= 65 && patch > 0.04f ? p.grassBlock : vein > 0.16f ? p.duneSand : patch > 0 ? p.mud : p.clay;
        } else if (m.surf > 0.32f || c.kind == Kind::RockyShore) {
            cap = slope < 0.55f && patch > 0.12f ? p.gravel : patch < -0.17f ? p.cobble : p.andesite;
        } else if ((c.probe.cove > 0.35f || c.probe.duneCoast > 0.3f) && slope < 1.1f && y <= 66) {
            cap = y <= 64 && patch + 0.45f * c.dither > 0.14f ? p.gravel : p.duneSand;
        } else return false;
        bool const pool = (m.tidal > 0.3f || m.surf > 0.32f || m.skerries > 0.38f)
                       && y <= 65 && slope < 0.55f && lowestNeighbor(x, z) >= y
                       && noiseAt(x, z, 9, 0xD3C5u) < -0.23f;
        if (pool && p.water && y > mVolume.bottom && p.ground.contains(blockAt(x, y - 1, z))) {
            set(x, y, z, *p.water);
        } else {
            paint(x, y, z, cap == p.grassBlock ? 1 : 2, cap, {&p.ground});
        }
        return true;
    }

    bool paintBiomeSurface(int x, int z, float slope, float patch) {
        auto const& c = col(x, z);
        auto const y = c.y;
        auto const& p = mPal;
        Block const* cap = nullptr;
        bool pool = false;
        auto const& sediment = c.probe.deposits;
        if (!c.liquid && mConfig.decoration.volcanicSurface && c.probe.crater < 0.1f
            && sediment.ash > 0.46f + 0.40f * patch && sediment.lavaFlow < 0.24f
            && (c.kind == Kind::VolcanicFoothills || c.kind == Kind::LavaField || c.kind == Kind::Original)) {
            auto const* ash = slope < 1.2f && patch > -0.13f && p.ash ? p.ash : p.tuff;
            paint(x, y, z, 2, ash, {&p.soil, &p.rock, &p.sand});
            return true;
        }
        bool const alpine = c.kind == Kind::AlpineMeadow || c.kind == Kind::AlpineScree
                         || c.kind == Kind::AlpineCrags || c.kind == Kind::Treeline;
        if (alpine && !c.liquid && slope < 1.5f && y + 1 < mVolume.end && blockAt(x, y + 1, z).isAir()) {
            // 阴坡凹地先积雪；接近雪线先出现残雪斑，越过雪线后才连片增厚。
            float const drift = y - snowLineAt(x, z) - 15 * patch - 3 * exposureAt(x, z);
            if (drift > -4) {
                int const layer = std::clamp(static_cast<int>((drift + 4) / 3), 0, 6);
                if (auto* snow = p.snowLayers[layer]) set(x, y + 1, z, *snow);
            }
        }
        switch (c.kind) {
        case Kind::AlpineMeadow:
            cap = y > rockLineAt(x, z) + 12 * patch && slope > 0.55f ? p.gravel : p.grassBlock;
            pool = !c.liquid && y < snowLineAt(x, z) - 16 && (c.probe.deposits.braid > 0.25f
                || (slope < 0.4f && std::abs(noiseAt(x, z, 70, 0xD395u)) < 0.018f));
            break;
        case Kind::Treeline:
            cap = slope > 2 ? p.andesite : c.patch.glade > 0.35f || y >= treeLineAt(x, z) + 8 * patch ? p.grassBlock
                : patch > 0 ? p.podzol : p.coarseDirt;
            break;
        case Kind::AlpineScree:
            if (!c.liquid && curvature(x, z) < -0.3f && patch < -0.08f && y < snowLineAt(x, z)) cap = p.moss;
            break; // 其余位置保留行为包的碎石渐变。
        case Kind::AlpineCrags:
            cap = (y + static_cast<int>(patch * 9)) % 11 < 2 ? p.calcite : p.stone;
            if (!c.liquid && curvature(x, z) < -0.6f && lowestNeighbor(x, z) >= y && y >= snowLineAt(x, z))
                cap = p.snow;
            break;
        case Kind::Glacier: {
            // 沿冰谷已有的下切带露出蓝冰，冰舌低处的封闭洼地接住融水。
            bool const crack = c.probe.crevasse > 0.20f || (curvature(x, z) < -0.5f && patch < 0);
            cap = crack || patch < -0.23f ? p.blueIce : p.packedIce;
            pool = y < snowLineAt(x, z) && (crack || patch < -0.32f)
                && y > mVolume.bottom && p.ground.contains(blockAt(x, y - 1, z));
            if (!c.liquid && !crack && patch > -0.05f && p.snowLayers[1] && y + 1 < mVolume.end && blockAt(x, y + 1, z).isAir())
                set(x, y + 1, z, *p.snowLayers[1]);
            break;
        }
        case Kind::Alpine:
            if (c.probe.glacier > 0.06f && c.probe.glacier < 0.24f && slope < 1.2f) {
                cap = patch > 0.1f ? p.cobble : p.gravel;
                pool = patch < -0.28f;
                break;
            }
            return false;
        case Kind::CirqueTarn:
            cap = c.water ? (patch < 0 ? p.clay : p.gravel)
                : slope < 0.9f && watersideAt(x, z) && patch < 0.12f ? p.moss : p.gravel;
            break;
        case Kind::FoldedVale: case Kind::Floodplain:
            cap = c.water ? p.clay : p.grassBlock;
            if (!c.water) paint(x, y - 1, z, 2, patch > 0 ? p.duneSand : p.clay, {&p.soil, &p.rock});
            break;
        case Kind::DrumlinPasture: cap = p.grassBlock; pool = patch < -0.4f; break;
        case Kind::BrokenHills:
            cap = slope > 1.2f ? p.andesite : (patch < 0.1f && c.probe.meadow < 0.5f ? p.coarseDirt : p.grassBlock);
            break;
        case Kind::Tepui: cap = patch > 0.05f ? p.grassBlock : p.moss; pool = patch < -0.30f; break;
        case Kind::BadlandsGully:
            if (!c.liquid && sediment.wash > 0.18f) {
                cap = slope < 0.8f && patch < -0.14f ? p.coarseDirt : patch < 0 ? p.gravel : p.redSand;
            } else if (mConfig.decoration.strataBands && c.probe.talus > 0.12f && slope > 1) {
                paintStrata(x, z, y, std::max(mVolume.bottom, lowestNeighbor(x, z) + 1));
            }
            break;
        case Kind::Butte: return true;
        case Kind::DolineMeadow:
            cap = slope > 2 ? p.stone : patch < -0.12f ? p.clay : p.moss;
            pool = patch < -0.26f; break;
        case Kind::StoneForest:
            cap = inRockCleft(x, z) && !c.liquid ? p.coarseDirt
                : slope > 1.2f || patch > 0.17f ? p.stone : patch < 0 ? p.grassBlock : p.coarseDirt;
            break;
        case Kind::SaltFlat: {
            auto const cells = noise::worley2D((mMinX + x) / 7.0, (mMinZ + z) / 7.0, mSeed);
            cap = cells.edge() < 0.1f ? p.smoothSandstone : p.calcite;
            if (!c.water && !watersideAt(x, z) && sediment.playa < 0.25f && patch > 0.12f) cap = p.coarseDirt;
            pool = patch < -0.38f;
            break;
        }
        case Kind::MoraineLakes: cap = c.water || slope > 1.0f ? (patch < 0 ? p.gravel : p.cobble) : p.grassBlock; break;
        case Kind::Caldera:
            if (mConfig.decoration.volcanicSurface && !c.liquid) {
                if (c.probe.crater > 0.55f && lowestNeighbor(x,z) >= y && p.lava)
                    set(x,y,z,*p.lava);
                else if (c.probe.crater > 0.4f && patch > 0.18f && slope < 1.2f && p.magma)
                    set(x, y, z, *p.magma);
            }
            return true;
        case Kind::VolcanicFoothills:
            cap = c.probe.deposits.lavaFlow > 0.26f ? p.basalt : p.grassBlock;
            if (cap == p.grassBlock) paint(x, y - 1, z, 4, p.dirt, {&p.rock, &p.soil});
            break;
        case Kind::LavaField: {
            auto const seam = noiseAt(x, z, 52.0, 0xD391u);
            auto const flow = std::sin((mMinX + x) * 0.24 + 6 * seam + (mMinZ + z) * 0.08);
            cap = flow > 0.95 ? p.magma : flow < -0.2 ? p.blackstone : p.basalt;
            if (mConfig.decoration.volcanicSurface && !c.liquid && flow < -0.55 && patch > 0.24f
                && sediment.lavaFlow < 0.24f && slope < 0.8f) cap = p.coarseDirt;
            // 浅层熔岩管沿同一条曲线穿过区块；局部薄顶塌开成天窗。
            if (mConfig.caves.enabled && std::abs(seam) < 0.055f && y > mVolume.bottom + 8) {
                int const roof = patch < -0.23f ? 0 : 3;
                for (int dy = 6; dy >= roof; --dy)
                    if (p.ground.contains(blockAt(x, y - dy, z))) set(x, y - dy, z, *p.air);
                if (roof == 0) return true;
            }
            break;
        }
        case Kind::InselbergSavanna: cap = slope > 1 ? (patch < 0 ? p.granite : p.smoothStone) : p.grassBlock; break;
        case Kind::RiftLake:
            cap = c.water && patch < -0.32f ? p.magma : slope > 1.2f ? p.stone
                : !c.water && watersideAt(x, z) && patch < 0.1f ? p.grassBlock : patch > 0 ? p.duneSand : p.coarseDirt;
            if (cap == p.magma && c.water && p.bubbleDown) {
                for (int by = y + 1; by <= c.waterY && &blockAt(x, by, z) == p.water; ++by)
                    set(x, by, z, *p.bubbleDown);
            }
            pool = patch < -0.35f; break;
        case Kind::SeaCliffs: cap = slope < 1.2f ? p.grassBlock : (patch < -.18f ? p.calcite : p.tuff); break;
        case Kind::Fjord:
            // 寒带针叶林的狼需要草地或雪面，保留岩岸上方的缓坡林间空地。
            cap = slope > 1.2f ? p.stone : c.water || y < 66 ? p.gravel
                : slope < 0.8f && (patch > 0.08f || c.patch.glade > 0.3f) ? p.grassBlock : p.podzol;
            break;
        case Kind::DuneCoast:
            // 近海低平地连续铺沙，背风丘间才出现洼地和砂土。
            cap = patch < -0.26f && y >= 66 ? p.coarseDirt : p.duneSand;
            pool = y >= 66 && y < 70 && patch < -.35f;
            break;
        case Kind::SaltMarsh: case Kind::OxbowWetland: cap = c.water ? p.clay : patch > 0.1f ? p.grassBlock : p.mud; break;
        case Kind::RockyShore: cap = patch < 0 ? p.stone : p.andesite; pool = y < 67 && patch < -0.12f; break;
        case Kind::Atoll: {
            int const depth = c.waterY - y;
            cap = p.duneSand;
            if (!c.water || depth > 12) break;
            // 浅滩顺着沙脊露出水面，珊瑚群落顶部至少留一格水。
            if (depth <= 2 && slope < 0.7f && patch < -0.18f && p.duneSand) {
                if (&blockAt(x, y + 1, z) == p.water) set(x, y + 1, z, *p.duneSand);
            } else if (depth >= 2 && patch > 0.10f) {
                auto const* coral = pickFrom(p.corals, hashAt(x, y, z, 0xD392u));
                if (!coral) break;
                cap = coral;
                int const rise = std::min(depth - 1, static_cast<int>((patch - 0.10f) * 8));
                for (int i = 1; i <= rise && &blockAt(x, y + i, z) == p.water; ++i) set(x, y + i, z, *coral);
            }
            break;
        }
        case Kind::VolcanicIsle:
            cap = y < 69 ? (y <= 65 && patch > .30f ? p.obsidian : patch < -.1f ? p.basalt
                    : !c.water && slope < 0.6f && y <= 66 ? p.duneSand : p.gravel)
                : y > 92 ? (patch < 0 ? p.tuff : p.basalt) : p.grassBlock;
            break;
        case Kind::AbyssalTrench:
            cap = slope > 1.2f ? p.deepslate : patch < 0 ? p.clay : p.gravel;

            break;
        default: return false;
        }
        if (pool && !c.liquid && lowestNeighbor(x, z) >= y && mPal.water && slope < 0.8f) {
            set(x, y, z, *p.water);
        } else if (cap) {
            paint(x, y, z, 1, cap, {&p.ground});
        }
        return true;
    }

    void decorateCavernFloor(int x, int z, int surfaceY) {
        auto const& p = mPal;
        if (!mConfig.caves.enabled || !p.water || !p.clay) return;
        auto const& c = col(x, z);
        if (c.probe.weights[static_cast<size_t>(Landform::Karst)] < 0.25f) return;
        int const lo = std::max(mVolume.bottom + 2, mConfig.caves.bedrockFloorY + 1);
        int const hi = std::min({surfaceY - 24, 51, mVolume.end - 2});
        float const channel = noiseAt(x, z, 48, 0xD39Bu);
        auto const cluster = noiseAt(x, z, 12, 0xD39Cu);
        for (int y = lo; y <= hi; ++y) {
            if (!p.rock.contains(blockAt(x, y, z))) continue;
            bool const floor = blockAt(x, y + 1, z).isAir();
            if (!floor && !blockAt(x, y - 1, z).isAir()) continue;
            int const airY = floor ? y + 1 : y - 1;
            auto const& biome = mChunk.getBiome({static_cast<uchar>(x),
                ::ChunkLocalHeight{static_cast<short>(airY - mMinY)}, static_cast<uchar>(z)});
            if (customBiome(biome.mHash->getString()) != Kind::KarstCavern) continue;
            uint32_t const roll = hashAt(x, y, z, 0xD39Du);
            if (floor && std::abs(channel) < 0.08f && p.rock.contains(blockAt(x, y - 1, z))) {
                bool const dam = (y + static_cast<int>(cluster * 12)) % 7 == 0;
                set(x, y - 1, z, *p.clay);
                set(x, y, z, dam && p.calcite ? *p.calcite : *p.water);
            } else if (floor && std::abs(channel) < 0.14f && p.moss && mConfig.decoration.lowlandGrassChance > 0) {
                set(x, y, z, *p.moss);
                if (roll % 4 == 0 && p.lichen) set(x, airY, z, *p.lichen);
            } else if (cluster > 0.24f && p.dripstone) {
                int const step = floor ? 1 : -1;
                int const length = 1 + static_cast<int>((cluster - 0.24f) * 13);
                int placed = 0;
                for (int i = 1; i <= length; ++i) {
                    int const tip = y + step * i;
                    if (tip <= mVolume.bottom || tip >= mVolume.end || !blockAt(x, tip, z).isAir()) break;
                    set(x, tip, z, *p.dripstone);
                    ++placed;
                }
                y += placed;
            } else if (!floor && roll % 41 == 0 && p.berryVine) {
                set(x, airY, z, *p.berryVine);
            } else if (floor && roll % 29 == 0 && p.lichen) {
                set(x, airY, z, *p.lichen);
            }
        }
    }

    void placeDripstone(int x, int z, int base, int step, int length) {
        auto const& parts = mPal.pointedDripstone[step < 0];
        if (length == 0 || std::ranges::find(parts, nullptr) != parts.end()) return;
        if (mPal.dripstone) set(x, base, z, *mPal.dripstone);
        for (int i = 1; i <= length; ++i) {
            int const left = length - i;
            int const part = left < 2 ? left : i == 1 ? 3 : 2;
            set(x, base + step * i, z, *parts[part]);
        }
    }

    void decorateMossGrotto(int x, int z, int floor, int roof, float patch, uint32_t roll) {
        auto const& p = mPal;
        if (patch > -0.12f && p.moss) {
            set(x, floor, z, *p.moss);
            auto const* plant = roll % 31 == 0 ? p.floweringAzalea : roll % 13 == 0 ? p.fern
                              : roll % 3 == 0 ? p.mossCarpet : nullptr;
            if (plant) set(x, floor + 1, z, *plant);
        }
        auto const hanging = noise::rehash(roll, 1);
        if (hanging % 53 == 0 && p.sporeBlossom) {
            set(x, roof - 1, z, *p.sporeBlossom);
        } else if (hanging % (patch > 0.12f ? 5 : 22) == 0 && p.berryVine) {
            int const length = p.caveVine ? std::min(roof - floor - 5, 1 + static_cast<int>((hanging >> 8) % 7)) : 1;
            for (int i = 1; i < length; ++i) set(x, roof - i, z, *p.caveVine);
            set(x, roof - length, z, *p.berryVine);
        }
    }

    CaveLayer layerAt(int x, int y, int z) const {
        int const i = x / 4, j = z / 4;
        float const fx = (x % 4) * 0.25f, fz = (z % 4) * 0.25f;
        CaveLayer result = CaveLayer::Count;
        float strongest = 0.36f;
        // 插值开挖权重，不能把相邻列缺失的洞层当成标高为零的洞。
        for (size_t k = 0; k < static_cast<size_t>(CaveLayer::Count); ++k) {
            auto at = [&](int dx, int dz) {
                return mGeology[i + dx][j + dz].layers[k].opening(static_cast<float>(y));
            };
            float const weight = noise::lerp(noise::lerp(at(0, 0), at(1, 0), fx),
                                              noise::lerp(at(0, 1), at(1, 1), fx), fz);
            if (weight > strongest) {
                strongest = weight;
                result = static_cast<CaveLayer>(k);
            }
        }
        return result;
    }

    void paintCaveLayer(int x, int z, int floor, int roof, CaveLayer layer, float patch) {
        auto const& p = mPal;
        Block const* base = nullptr;
        Block const* cap = nullptr;
        switch (layer) {
        case CaveLayer::PillarHall: {
            base = patch < 0 ? p.tuff : p.calcite;
            cap = patch > 0.12f ? p.dripstone : p.calcite;
            int const length = std::min((roof - floor - 4) / 2, int(2 + 12 * std::abs(patch)));
            if (patch > 0.12f) placeDripstone(x, z, roof, -1, length);
            if (patch < -0.17f) placeDripstone(x, z, floor, 1, length);
            break;
        }
        case CaveLayer::HangingGarden: {
            auto const roll = hashAt(x, floor, z, 0xCAFE411u);
            decorateMossGrotto(x, z, floor, roof, patch + 0.12f, roll);
            if (p.moss && p.caveVine && p.berryVine && roof - floor > 15 && patch > 0.09f) {
                cap = p.moss;
                int const drop = std::min(roof - floor - 6, 4 + int(19 * patch) + int(roll % 4));
                for (int i = 1; i < drop; ++i) set(x, roof - i, z, *p.caveVine);
                set(x, roof - drop, z, *p.berryVine);
            }
            break;
        }
        case CaveLayer::RiftBridge:
            base = patch > 0 ? p.basalt : p.andesite;
            cap = patch < -0.18f ? p.blackstone : p.tuff;
            break;
        case CaveLayer::DeepGallery: {
            float const seam = noiseAt(x, z, 21, 0xCAFE412u) + patch * 0.36f;
            base = seam > 0.43f ? p.amethyst : seam > 0.28f ? p.calcite : p.deepslate;
            cap = seam > 0.35f ? p.calcite : p.tuff;
            if (seam > 0.48f && p.amethyst && roof - floor > 10) {
                int const height = std::min(5, 1 + int((seam - 0.48f) * 17));
                for (int i = 1; i <= height; ++i) set(x, floor + i, z, *p.amethyst);
            }
            break;
        }
        case CaveLayer::Mouth: case CaveLayer::Ramp:
            base = patch > -0.08f ? p.calcite : p.andesite;
            cap = layer == CaveLayer::Mouth ? p.moss : p.tuff;
            if (p.lichen && hashAt(x, floor, z, 0xCAFE413u) % 7 == 0) set(x, floor + 1, z, *p.lichen);
            break;
        case CaveLayer::KarstStream:
        case CaveLayer::SinkholeHall:
            cap = patch > 0.18f ? p.dripstone : p.calcite;
            base = patch < -0.16f ? p.moss : p.calcite;
            if (layer == CaveLayer::KarstStream && p.clay && p.water && floor > mVolume.bottom
                && std::abs(noiseAt(x, z, 48, 0xD39Bu)) < 0.065f && p.rock.contains(blockAt(x, floor - 1, z))) {
                set(x, floor - 1, z, *p.clay);
                base = p.water;
            }
            break;
        case CaveLayer::MagmaChamber:
        case CaveLayer::LavaTube:
            cap = patch > 0.15f ? p.blackstone : p.basalt;
            base = patch < (layer == CaveLayer::MagmaChamber ? -0.06f : -0.32f) ? p.magma : p.basalt;
            break;
        case CaveLayer::IceTunnel:
        case CaveLayer::IceCrack:
            base = patch < -0.23f ? p.blueIce : p.packedIce;
            cap = patch > 0.12f ? p.blueIce : p.packedIce;
            break;
        case CaveLayer::Fault:
            base = patch < 0 ? p.tuff : p.andesite;
            cap = patch > 0.18f ? p.calcite : p.tuff;
            break;
        case CaveLayer::Sandstone:
            cap = patch > 0.20f ? p.smoothSandstone : p.sandstone;
            base = col(x, z).probe.badlands > 0.20f ? p.redSandstone : p.sandstone;
            break;
        case CaveLayer::SeaCave:
            base = patch < 0 ? p.clay : p.andesite;
            cap = patch > 0 ? p.tuff : p.calcite;
            break;
        case CaveLayer::LowerShelf:
        case CaveLayer::UpperShelf: {
            auto const strata = strataAt(x, z);
            base = strata.at(floor);
            cap = strata.at(roof);
            break;
        }
        case CaveLayer::Count: return;
        }
        if (base) set(x, floor, z, *base);
        if (cap) set(x, roof, z, *cap);
    }

    void decorateCaveSpan(int x, int z, int floor, int roof) {
        auto const& p = mPal;
        int const mid = floor + (roof - floor) / 2;
        auto const layer = mConfig.caves.geology ? layerAt(x, mid, z) : CaveLayer::Count;
        if (roof > 52 && layer == CaveLayer::Count) return;
        auto const& biome = mChunk.getBiome({static_cast<uchar>(x),
            ::ChunkLocalHeight{static_cast<short>(mid - mMinY)}, static_cast<uchar>(z)});
        std::string_view const name = biome.mHash->getString();
        auto const kind = customBiome(name);
        if (kind == Kind::SunlitHall || name.ends_with("deep_dark")) return;

        double const wx = mMinX + x, wz = mMinZ + z;
        auto const roll = hashAt(x, floor, z, 0xCAFE211u);
        float const patch = noise::perlin3D(wx / 9.0, mid / 18.0, wz / 9.0, mSeed ^ 0xCAFE212u);
        if (layer != CaveLayer::Count) {
            paintCaveLayer(x, z, floor, roof, layer, patch);
            return;
        }
        float const moisture = noise::perlin3D(wx / 48.0, mid / 36.0, wz / 48.0, mSeed ^ 0xCAFE213u)
                             + 0.25f * col(x, z).climate.wet;
        bool const mineral = kind == Kind::KarstCavern || name.ends_with("dripstone_caves");
        if (!mineral && (name.ends_with("lush_caves") || moisture > (mid < 0 ? 0.42f : 0.23f))) {
            decorateMossGrotto(x, z, floor, roof, patch, roll);
            return;
        }

        int const height = roof - floor - 1;
        // 仅在高厅内生成贯通石柱。按世界坐标定位柱心，两端向岩面扩展成宽柱脚。
        if (height >= 14 && height <= 34 && p.dripstone && p.calcite) {
            auto const cells = noise::worley2D(wx / 38.0, wz / 38.0, mSeed ^ 0xCAFE214u);
            float const distance = cells.f1 * 38.0f + patch;
            if (distance < 4.5f) {
                for (int y = floor + 1; y < roof; ++y) {
                    float const flare = 1.0f - noise::smoothstep(0, 6, static_cast<float>(std::min(y-floor, roof-y)));
                    if (distance < 1.8f + 2.7f * flare)
                        set(x, y, z, *(flare > 0.6f || patch > 0.22f ? p.calcite : p.dripstone));
                }
                return;
            }
        }

        // 上下两侧合计保留至少三格净空，尖端不会在狭窄通道里相接。
        if (patch > (mineral ? 0.06f : 0.24f)) {
            int const growth = 1 + static_cast<int>(patch * 9);
            int const down = std::min((height - 3) / 2, static_cast<int>(roll % (growth + 1)));
            int const up = std::min(height - 3 - down, static_cast<int>((roll >> 8) % growth));
            placeDripstone(x, z, roof, -1, down);
            placeDripstone(x, z, floor, 1, up);
        } else {
            if (mid < 0 && patch < -0.18f && p.tuff && p.calcite) {
                set(x, floor, z, *(patch < -0.36f ? p.calcite : p.tuff));
            }
            if (p.lichen && roll % (patch < -0.16f ? 7 : 61) == 0) set(x, floor + 1, z, *p.lichen);
        }
    }

    void decorateCaveScenery(int x, int z, int surfaceY) {
        auto const& cfg = mConfig.caves;
        if (!cfg.enabled || !cfg.scenery) return;
        int const lo = std::max(mVolume.bottom, std::clamp(cfg.bedrockFloorY, -60, 0) + 1);
        int const hi = std::min({mVolume.end - 1, surfaceY - std::clamp(cfg.surfaceShellBlocks, 4, 64), mCaveTop});
        // 只取两端为自然岩石的连续空气段，跳过水体、矿脉和已有装饰。
        for (int y = lo + 1; y < hi; ++y) {
            if (mVolume.at(x, y, z) != mPal.air) continue;
            int const floor = y - 1;
            while (y < hi && mVolume.at(x, y, z) == mPal.air) ++y;
            if (y - floor >= 6 && mPal.rock.contains(blockAt(x, floor, z)) && mPal.rock.contains(blockAt(x, y, z)))
                decorateCaveSpan(x, z, floor, y);
        }
    }

    void decorateColumn(int x, int z) {
        auto const& dcfg = mConfig.decoration;
        ColumnInfo const& c = mCols[idx(x, z)];
        if (!c.valid) {
            return;
        }
        int const y      = c.y;
        int const minNeighbor = lowestNeighbor(x, z);
        int const drop = y - minNeighbor;
        float const slope = sobelSlope(x, z);
        float const k = curvature(x, z);
        float const altitude = y + 6.0f * c.dither;

        auto const& ground   = blockAt(x, y, z);
        bool const  isSnow   = mPal.snow && &ground.getBlockType() == &mPal.snow->getBlockType();
        bool const  isSoil   = mPal.soil.contains(ground) && !isSnow;
        bool const  isSand   = mPal.sand.contains(ground);
        auto const& probe    = c.probe;
        bool const  dry      = isDryBiome(c.biome);
        auto const& sediment = probe.deposits;
        float const patch = noiseAt(x, z, 22.0, 0xD304u);
        decorateCavernFloor(x, z, y);
        decorateCaveScenery(x, z, y);
        // 坡道切出地表时同一条方解石带延伸至洞唇。
        if (mConfig.caves.expeditions && !c.liquid && y >= 62 && y < 112
            && mGeology[x / 4][z / 4].surfaceEntry && layerAt(x, y + 6, z) == CaveLayer::Mouth) {
            paint(x, y, z, 2, patch < -0.07f ? mPal.moss : mPal.calcite, {&mPal.ground});
            return;
        }
        if (mConfig.overworld.enabled) {
            if (mConfig.ocean.enabled && isSeaColumn(c)) {
                paintSeabed(x, z, slope, patch);
                return;
            }
            if ((mConfig.coast.enabled || mConfig.ocean.enabled) && paintCoast(x, z, slope, patch)) return;
        }
        if (paintBiomeSurface(x, z, slope, patch)) return;
        if (c.liquid) {
            if (c.water && (c.canopy > kSeaLevel || c.biome.find("river") != c.biome.npos)) {
                auto const* bed = (slope > 1.5f || patch > 0.09f) ? mPal.gravel
                    : (c.climate.wet > 0.5f ? mPal.mud : mPal.dirt);
                paint(x, y, z, 2, bed, {&mPal.soil, &mPal.rock, &mPal.sand});
            }
            return;
        }
        int const i = x / 4, j = z / 4;
        float const fx = (x % 4) * 0.25f, fz = (z % 4) * 0.25f;
        float const bar = noise::lerp(noise::lerp(mPointBars[i][j], mPointBars[i + 1][j], fx),
                                      noise::lerp(mPointBars[i][j + 1], mPointBars[i + 1][j + 1], fx), fz);
        if (bar > 0.32f && slope <= 2 && !isSnow) {
            paint(x, y, z, 2, patch > 0.04f ? mPal.gravel : mPal.duneSand, {&mPal.soil, &mPal.rock, &mPal.sand});
            return;
        }
        if (sediment.spring > 0.22f || sediment.braid > 0.36f) {
            bool const spring = sediment.spring > 0.22f;
            bool const wet = spring ? sediment.spring > 0.67f : sediment.braid > 0.51f;
            if (wet && mPal.water && minNeighbor >= y
                && y > mVolume.bottom && mPal.ground.contains(blockAt(x, y - 1, z))) {
                set(x, y, z, *mPal.water);
            } else {
                auto const* material = spring ? (patch > 0.02f ? mPal.calcite : mPal.mud) : mPal.gravel;
                paint(x, y, z, 2, material, {&mPal.soil, &mPal.rock, &mPal.sand});
                float const joint = noiseAt(x, z, 4.5, 0xD359u);
                if (spring && !wet && joint > 0.28f && mPal.basalt && slope <= 2) {
                    int const height = 1 + static_cast<int>((joint - 0.28f) * 8);
                    for (int dy = 1; dy <= height && y + dy < mVolume.end && blockAt(x, y + dy, z).isAir(); ++dy)
                        set(x, y + dy, z, *mPal.basalt);
                }
            }
            return;
        }
        if (probe.shorePlatform > 0.40f && altitude < kSeaLevel + 9) {
            paint(x, y, z, 2, patch > 0.18f ? mPal.gravel : mPal.andesite, {&mPal.soil, &mPal.rock, &mPal.sand});
            return;
        }
        if (probe.duneCoast > 0.25f && altitude < kSeaLevel + 12 && slope <= 2 && !isSnow) {
            paint(x, y, z, 2, mPal.duneSand, {&mPal.soil, &mPal.rock, &mPal.sand});
            return;
        }

        if (probe.cove > 0.4f && altitude >= kSeaLevel - 1 && altitude <= kSeaLevel + 4 && slope <= 2 && !isSnow) {
            auto const* sediment = noiseAt(x, z, 32.0, 0xDEC1020u) > 0.12f ? mPal.gravel : mPal.duneSand;
            paint(x, y, z, 2, sediment, {&mPal.soil, &mPal.rock, &mPal.sand});
            return;
        }
        if (probe.glacier > 0.32f && y >= snowLineAt(x, z) && mPal.packedIce) {
            bool const core = probe.glacier > 0.65f && noiseAt(x, z, 21.0, 0xDEC1010u) > -0.1f;
            paint(x, y, z, core ? 3 : 2, core && mPal.blueIce ? mPal.blueIce : mPal.packedIce,
                  {&mPal.soil, &mPal.rock, &mPal.sand, &mPal.frozen});
            return;
        }
        if (slope <= 2 && !isSnow && watersideAt(x, z)) {
            auto const* bed = slope >= 2 ? (patch > 0.12f ? mPal.cobble : mPal.gravel)
                            : (patch > 0.16f ? mPal.clay : (c.climate.wet > 0.55f ? mPal.mud : mPal.duneSand));
            paint(x, y, z, 2, bed, {&mPal.soil, &mPal.rock, &mPal.sand});
            return;
        }
        // 湿林空地只在四面有岸、底部完整的浅洼积水。
        if (dcfg.tarnChance > 0 && c.patch.glade > 0.84f && c.climate.wet > 0.52f
            && containsAny(c.biome, {"forest", "birch", "taiga", "jungle"})
            && isSoil && y < snowLineAt(x, z) - 12 && patch < -0.22f && minNeighbor >= y && mPal.water
            && x > 0 && x < 15 && z > 0 && z < 15 && y > mVolume.bottom
            && mPal.ground.contains(blockAt(x, y - 1, z))
            && std::ranges::all_of(directions, [&](auto const& d) {
                auto const& side = blockAt(x + d[0], y, z + d[1]);
                return mPal.ground.contains(side) || &side == mPal.water;
            })) {
            set(x, y, z, *mPal.water);
            return;
        }
        if (sediment.playa > 0.32f || sediment.wash > 0.30f) {
            auto const* bed = sediment.wash > 0.30f ? mPal.gravel : (patch < -0.10f ? mPal.clay : mPal.saltCrust);
            paint(x, y, z, 2, bed, {&mPal.soil, &mPal.rock, &mPal.sand});
            return;
        }
        if (sediment.fan > 0.34f && slope <= 2 && patch > -0.12f) {
            paint(x, y, z, 2, patch > 0.18f ? mPal.gravel : mPal.coarseDirt, {&mPal.soil, &mPal.rock, &mPal.sand});
            return;
        }
        if (dcfg.strataBands && probe.badlands > 0.45f && !mPal.strataDry.empty()) {
            paintStrata(x, z, y, std::clamp(minNeighbor + 1, std::max(mVolume.bottom, y - 40), y));
            return;
        }

        // 1. 火山：锥体铺玄武岩、黑石、凝灰岩，火口中心积熔岩湖，火口内壁为岩浆块。
        if (dcfg.volcanicSurface && probe.volcanic > 0.3f) {
            if (probe.crater > 0.55f && mPal.lava && minNeighbor >= y) {
                set(x, y, z, *mPal.lava);
                return;
            }
            if (probe.crater > 0.3f && mPal.magma) {
                paint(x, y, z, 1, mPal.magma, {&mPal.soil, &mPal.rock, &mPal.sand});
                return;
            }
            float const n = noiseAt(x, z, 9.0, 0xDEC0005ull);
            if (sediment.lavaFlow > 0.34f) {
                auto const* flow = hashAt(x, y, z, 0xD346u) % 103 == 0 ? mPal.magma : (n > 0.12f ? mPal.obsidian : mPal.basalt);
                paint(x, y, z, 2, flow, {&mPal.soil, &mPal.rock, &mPal.sand});
                return;
            }
            if (slope <= 1 && probe.volcanic < 0.87f && patch > -0.18f) {
                paint(x, y, z, 2, patch > 0.03f && mPal.ash ? mPal.ash : mPal.gravel, {&mPal.soil, &mPal.rock, &mPal.sand});
                return;
            }
            if (probe.volcanic >= 0.5f || n > 0.0f) {
                paint(x, y, z, 3, pickFrom(mPal.volcanic, static_cast<uint32_t>((n + 1.0f) * 2.0f)), {&mPal.soil, &mPal.rock, &mPal.sand});
                return;
            }
        }

        float const snowY = snowLineAt(x, z);
        float const rockY = rockLineAt(x, z);
        bool const reshaped = probe.nonVanilla > 0.5f;
        bool const folded = probe.dominant == Landform::Folded && probe.foldRidge > 0.27f;
        if (dcfg.strataBands && (folded || (drop + c.dither * 1.8f >= 4.5f && (reshaped || isRockyBiome(c.biome))))) {
            paintStrata(x, z, y, std::clamp(minNeighbor + 1, std::max(mVolume.bottom, y - 40), y));
            return;
        }
        if (y >= snowY - 4.0f) {
            float const wind = slope + 2.0f * exposureAt(x, z) + 2.5f * patch;
            bool const drift = k < -1.2f;
            if (wind >= 3.0f && !drift) {
                auto rock = patch < -0.12f ? mPal.packedIce : (patch > 0.14f ? mPal.calcite : mPal.stone);
                paint(x, y, z, 2, rock, {&mPal.soil, &mPal.rock, &mPal.frozen});
                if (y + 1 < mVolume.end && isSnowLayer(x, y + 1, z)) set(x, y + 1, z, *mPal.air);
            } else if (y + 1 < mVolume.end && (blockAt(x, y + 1, z).isAir() || isSnowLayer(x, y + 1, z))) {
                int const layers = std::clamp(1 + static_cast<int>((y - snowY + 4.0f) * 0.55f - wind), 1, 7);
                if (isSnow && y < snowY + 9.0f) set(x, y, z, *mPal.stone);
                if (auto snow = mPal.snowLayers[std::min(7, layers + (drift ? 2 : 0)) - 1]) set(x, y + 1, z, *snow);
            }
            return;
        }
        // 3. 海崖顶上的沙滩群系：沙子换成草皮与泥土，陡处直接露岩。
        if (isSand && altitude >= kSeaLevel + 6 && c.biome.find("beach") != std::string_view::npos) {
            if (slope >= 3) {
                paint(x, y, z, 3, mPal.stone, {&mPal.sand});
            } else {
                paint(x, y, z, 1, mPal.grassBlock, {&mPal.sand});
                paint(x, y - 1, z, 2, mPal.dirt, {&mPal.sand});
            }
            return;
        }


        if (probe.dominant == Landform::Karst && (slope >= 2 || patch > 0.12f)) {
            auto const* block = slope <= 1 ? mPal.moss : (patch > 0.0f ? mPal.calcite : mPal.diorite);
            paint(x, y, z, 2, block, {&mPal.soil, &mPal.rock});
            return;
        }
        if (probe.dominant == Landform::Basin && slope <= 1 && isSoil && c.climate.hotDry < 0.4f) {
            auto const* bed = patch > 0.18f ? mPal.clay : mPal.mud;
            paint(x, y, z, 2, bed, {&mPal.soil});
            return;
        }
        if (probe.dominant == Landform::Plateau && isSoil && slope <= 2 && std::abs(patch) > 0.15f) {
            paint(x, y, z, 1, patch > 0.0f ? mPal.coarseDirt : mPal.podzol, {&mPal.soil});
            return;
        }
        float const rock = noise::smoothstep(0.55f, 1.8f, slope) * (std::clamp(dcfg.hillsideRockChance, 0, 100) / 14.0f)
                         + 0.8f * noise::smoothstep(rockY - 24.0f, rockY + 8.0f, altitude)
                         + 0.35f * noise::clamp01(k / 2.0f) - 0.30f * noise::clamp01(-k / 2.0f)
                         + 0.5f * probe.bare - 0.35f * c.climate.wet + 0.45f * probe.talus
                         + 0.22f * noiseAt(x, z, 28.0, 0xD380u) + 0.10f * noiseAt(x, z, 7.0, 0xD381u);
        float const jitter = (hashAt(x, y, z, 0xD382u) & 255u) / 255.0f - 0.5f;
        int const tier = std::clamp(static_cast<int>(std::floor(rock * 6.0f + 0.6f * jitter)), 0, 6);
        std::array temperate{mPal.grassBlock, mPal.grassBlock, patch < 0 ? mPal.moss : mPal.coarseDirt,
                             mPal.coarseDirt, mPal.gravel, patch < 0 ? mPal.andesite : mPal.tuff, mPal.stone};
        std::array arid{mPal.grassBlock, mPal.coarseDirt, mPal.coarseDirt, mPal.redSand, mPal.hardenedClay,
                        mPal.terracotta, mPal.redSandstone};
        std::array cold{patch < 0 ? mPal.podzol : mPal.grassBlock, mPal.coarseDirt, mPal.gravel, mPal.tuff,
                        mPal.calcite, mPal.stone, mPal.stone};
        auto const& materials = dry || c.climate.hotDry > 0.6f ? arid : c.climate.cold > 0.6f ? cold : temperate;
        auto const* cap = materials[tier];
        if (k < -1.2f) {
            float const gravel = std::clamp(dcfg.screeChance, 0, 100) / 100.0f;
            cap = c.climate.wet + patch > gravel ? mPal.moss : mPal.gravel;
        }
        int const soil = tier <= 1 ? std::max(2, 4 - static_cast<int>(2 * slope)) : tier <= 3 ? 2 : 1;
        paint(x, y, z, 1, cap, {&mPal.soil, &mPal.rock, &mPal.sand});
        if (tier >= 5) {
            paint(x, y - 1, z, 3, materials[tier], {&mPal.soil});
        } else {
            auto const* subsoil = tier <= 1 || cap == mPal.moss || cap == mPal.grassBlock ? mPal.dirt : cap;
            paint(x, y - 1, z, soil - 1, subsoil, {&mPal.soil, &mPal.rock, &mPal.sand});
        }
    }
};

} // namespace

void paintSurface(
    LevelChunk& chunk, TerrainVolume const& volume, core::GeneratorBinding binding,
    std::shared_ptr<Config const> const& config, bool paintRiverBars
) {
    SurfacePainter(chunk, volume, binding, config, paintRiverBars).run();
}

} // namespace terra_reshape::worldgen::decoration
