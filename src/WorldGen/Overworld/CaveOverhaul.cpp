#include "WorldGen/Overworld/CaveOverhaul.h"

#include "Config/Config.h"
#include "WorldGen/Overworld/VolumeLandforms.h"
#include "ll/api/memory/Hook.h"
#include "Core/Noise/Noise.h"
#include "Core/WorldContext.h"
#include "WorldGen/Overworld/MacroTerrain.h"
#include "mc/world/level/ChunkPos.h"
#include "mc/world/level/levelgen/v1/ChunkLocalNoiseCache.h"
#include "mc/world/level/levelgen/v1/OverworldGeneratorMultinoise.h"
#include "mod/Global.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>

namespace terra_reshape::worldgen {

KarstArchColumn KarstArchColumn::sample(int x, int z, DensitySculptProbe const& probe, float karstHeight) noexcept {
    KarstArchColumn arch{};
    arch.rise = probe.karstRise;
    arch.tower = noise::smoothstep(8.0f, 22.0f, arch.rise);
    if (arch.tower > 0) {
        double const c = std::cos(static_cast<double>(probe.karstAngle));
        double const s = std::sin(static_cast<double>(probe.karstAngle));
        arch.along = (-x * s + z * c) / 74.0;
        arch.across = (x * c + z * s) / 20.0;
        arch.neckEdge = 1.0f - noise::smoothstep(0.52f, 0.92f, arch.rise / std::max(1.0f, karstHeight * 128.0f));
    }
    return arch;
}

float KarstArchColumn::erosionAt(int y, float depth, uint64_t seed) const noexcept {
    if (tower <= 0 || depth >= rise) return 0;
    float const height = 1.0f - depth / rise;
    // 横向噪声零面穿过峰腰，两侧留作桥墩；峰肩只侵蚀外缘。
    float const vein = noise::perlin3D(along, y / 30.0, across, seed ^ 0xD302u);
    float const arch = 1.0f - noise::smoothstep(0.45f, 1.0f, std::hypot((height - 0.49f) / 0.36f, vein / 0.40f));
    float const neck = neckEdge * (1.0f - noise::smoothstep(0.06f, 0.23f, std::abs(height - 0.73f)));
    return tower * std::max(arch, neck);
}

std::optional<BreachSite> BreachSite::sample(
    std::shared_ptr<Config const> const& config, int wx, int wz, uint64_t seed, OverworldNoises3d const& noises
) noexcept {
    auto const& caves = config->caves;
    if (!config->landforms.enabled || !config->overworld.enabled || !caves.enabled || caves.cavernStrength <= 0
        || !isOverworldMacroHookActive() || !isOverworldCaveHookActive()) return {};
    // 厅室完整落在自己的 128 格网格中，所有生成阶段从同一中心判断地貌和标高。
    int const cx = wx >> 7, cz = wz >> 7;
    auto const h = noise::cellHash2D(cx, cz, seed ^ 0xCAFE106u);
    int const x = cx * 128 + 44 + 4 * static_cast<int>(noise::rehash(h, 1) % 11);
    int const z = cz * 128 + 44 + 4 * static_cast<int>(noise::rehash(h, 2) % 11);
    if (std::abs((wx & ~15) + 8 - x) > 48 || std::abs((wz & ~15) + 8 - z) > 48) return {};
    auto const probe = probeDensitySculpt(config, x / 4, z / 4, seed, noises);
    bool const karst = probe.sinkholeFloor > 0.34f;
    bool const fault = probe.faultFloor > 0.25f;
    auto const t = probeBiomeTerrain(config, x / 4, z / 4, seed, noises);
    // 不在山口路面、天然桥面和已经掏空的塌陷厅上再开侧洞或竖井。
    if (t.pass > 0.35f || t.wonder == NaturalWonder::StoneBridge || t.wonder == NaturalWonder::Collapse) return {};
    float const rim = 128.0f * (1.0f + t.offset);
    if (config->overworld.volumetricTerrain && !karst && !fault && rim > 94 && rim < 244
        && (t.mountain + t.plateau + probe.cuestaArch + probe.shattered > 0.45f)
        && !t.waterY && t.river < 0.18f && noise::hashToUnit(h) < 0.26f * std::min(1.0f, caves.cavernStrength / 0.35f)) {
        // 从同一固定厅室向八个方向找下坡，侧洞唇一直切到坡外，而不是开成山顶天坑。
        int ex = 0, ez = 0;
        float outlet = rim;
        constexpr int dirs[][2] = {{32,0},{-32,0},{0,32},{0,-32},{24,24},{24,-24},{-24,24},{-24,-24}};
        for (auto const& d : dirs) {
            auto const foot = probeBiomeTerrain(config, (x+d[0])/4, (z+d[1])/4, seed, noises);
            float const y = 128 * (1 + foot.offset);
            if (y < outlet && y > 66 && !foot.waterY && foot.river < 0.18f) { ex=d[0]; ez=d[1]; outlet=y; }
        }
        if (rim - outlet >= 22) {
            float const hallY = std::min(rim - 27, outlet + 2);
            return BreachSite{x, z, rim, hallY, 17, 11, 9, false, float(ex), float(ez), outlet + 5};
        }
    }
    float const chance = karst ? 0.80f : fault ? 0.52f : probe.plain > 0.75f ? 1.0f / 256.0f : 0.0f;
    if (noise::hashToUnit(h) >= chance * std::min(1.0f, caves.cavernStrength / 0.35f)) return {};
    if (rim < 60 || t.waterY > 0 || t.river > 0.18f || (!karst && !fault && rim > 96)) return {};
    float const height = 15.0f + 5.0f * noise::hashToUnit(noise::rehash(h, 3));
    float const floor = static_cast<float>(std::clamp(caves.bedrockFloorY, -60, 0));
    float const hallY = std::max(floor + height + 9, rim - 50 - 16 * noise::hashToUnit(noise::rehash(h, 4)));
    float const radius = 26.0f + 9.0f * noise::hashToUnit(noise::rehash(h, 5));
    float const mouth = 13.0f + 5.0f * noise::hashToUnit(noise::rehash(h, 6));
    bool const wet = static_cast<int>(noise::rehash(h, 7) % 100)
                   < std::clamp(config->decoration.waterfallChance, 0, 100) * (karst ? 4 : 1);
    return BreachSite{x, z, rim, hallY, radius, height, mouth, wet};
}

float BreachSite::hallDistance(int wx, int y, int wz) const noexcept {
    float const dx = (wx - x) / hallRadius, dz = (wz - z) / (0.84f * hallRadius);
    float const dy = (y - hallY) / hallHeight;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

float BreachSite::opening(int wx, int y, int wz) const noexcept {
    float const hall = 1.0f - noise::smoothstep(0.88f, 1.10f, hallDistance(wx, y, wz));
    if (exitX || exitZ) {
        float const dx = static_cast<float>(wx - x), dz = static_cast<float>(wz - z);
        float const u = noise::clamp01((dx * exitX + dz * exitZ) / (exitX * exitX + exitZ * exitZ));
        float const axisY = noise::lerp(hallY, exitY, u);
        float const d = std::hypot(std::hypot(dx - u * exitX, dz - u * exitZ) / mouth, (y - axisY) / (mouth + 2));
        return std::max(hall, 1 - noise::smoothstep(0.76f, 1.18f, d));
    }
    if (y < hallY) return hall;
    float const radius = noise::lerp(7.0f, mouth, noise::smoothstep(hallY + hallHeight, rimY, static_cast<float>(y)));
    // 漏斗偏向一侧展开，东侧岩壁下方直接连到大厅，给瀑布留出连续落差。
    float const d = std::hypot(wx - x + radius - 7.0f, (wz - z) * 1.12f);
    return std::max(hall, 1.0f - noise::smoothstep(radius - 2, radius + 2, d));
}

namespace {

using DensityGrid = Util::MultidimensionalArray<float, 5, 5, 41>;
bool                  gDensityHookActive = false;
std::atomic<uint64_t> gChunksProcessed{0};
std::atomic<uint64_t> gCellsCarved{0};

constexpr int kGridX  = 5;
constexpr int kGridZ  = 5;
constexpr int kGridY  = 41;
constexpr int kMinY   = -64;
constexpr int kStepXZ = 4;
constexpr int kStepY  = 8;

// 四个邻点均用世界坐标取样。按水平位移在相邻地形高度间插值，区块边缘也能借到另一侧的峰体。
struct WallProfile {
    float east, west, south, north;
    float nx, nz, steep;

    float displacedHeight(float blocks) const noexcept {
        float const dx = nx * blocks, dz = nz * blocks;
        return (std::abs(dx) * (dx > 0 ? east : west) + std::abs(dz) * (dz > 0 ? south : north)) / 16.0f;
    }
};

WallProfile sampleWall(std::shared_ptr<Config const> const& config, int x, int z, uint64_t seed,
                       OverworldNoises3d const& noises) noexcept {
    auto height = [&](int dx, int dz) {
        return 128.0f * probeBiomeTerrain(config, x / 4 + dx, z / 4 + dz, seed, noises).offset;
    };
    float const center = height(0, 0);
    WallProfile w{height(4, 0) - center, height(-4, 0) - center, height(0, 4) - center, height(0, -4) - center};
    float const dx = w.east - w.west, dz = w.south - w.north;
    float const length = std::hypot(dx, dz);
    if (length > 0) {
        w.nx = dx / length;
        w.nz = dz / length;
        w.steep = noise::smoothstep(4, 22, length);
    }
    return w;
}

void sculptSurfaceColumn(
    float* column, int x, int z, int surfaceY, DensitySculptProbe const& probe,
    std::shared_ptr<Config const> const& config, uint64_t seed, OverworldNoises3d const& noises
) noexcept {
    auto const karst = KarstArchColumn::sample(x, z, probe, config->landforms.karstHeight);
    float const warp = noise::smoothstep(0.04f, 0.52f, probe.warpWall);
    float const strata = noise::smoothstep(0.06f, 0.48f, probe.strataWall);
    float const gorge = noise::smoothstep(0.06f, 0.58f, probe.gorgeWall) * (1.0f - strata);
    float const surf = probe.surfErosion;
    if (karst.tower + strata + gorge + surf + warp <= 0.001f) return;

    WallProfile const wall = warp + strata > 0 ? sampleWall(config, x, z, seed, noises) : WallProfile{};
    int const top = (surfaceY - kMinY) / kStepY;
    float const gradient = top + 1 < kGridY ? (column[top] - column[top + 1]) / kStepY : 0.0f;
    float const period = std::clamp(config->landforms.plateauStep * 1.65f, 34.0f, 55.0f);
    double dip = 0;
    float support = 0;
    if (strata > 0) {
        // 平面倾角叠加区域褶曲；同一软层跨过分区和区块仍可沿崖追踪。
        double const angle = 6.283185307 * noise::hashToUnit(static_cast<uint32_t>(seed));
        dip = 0.105 * (x * std::cos(angle) + z * std::sin(angle))
            + 18.0 * noise::perlin2D(x / 410.0, z / 410.0, seed ^ 0xD305u);
        support = noise::smoothstep(0.18f, 0.48f, noise::perlin2D(x / 33.0, z / 33.0, seed ^ 0xD306u));
    }
    int const reach = std::max(64, static_cast<int>(std::ceil(karst.rise / kStepY)) * kStepY);
    int const firstY = surf > 0 ? 56 : std::max(56, surfaceY - reach);
    int const lastY = std::min(kMinY + (kGridY - 1) * kStepY, surfaceY + 40);
    float const ledgePhase = warp * wall.steep > 0
        ? 2.5f * noise::perlin2D(x / 90.0, z / 90.0, seed ^ 0xD309u) : 0.0f;
    for (int y = firstY; y <= lastY; y += kStepY) {
        float& density = column[(y - kMinY) / kStepY];
        float const depth = static_cast<float>(surfaceY - y);
        float const band = 1.0f - noise::smoothstep(32, 64, std::abs(depth));
        float offset = 0;
        float erosion = karst.erosionAt(y, depth, seed);
        if (warp * wall.steep * band > 0) {
            float const fold = noise::fbm3D(x / 68.0, y / 22.0, z / 68.0, seed ^ 0xD308u, 3);
            float const shift = std::clamp(10.0f * std::sin(y / 10.0f + 3.0f * fold) + 15.0f * fold, -15.0f, 15.0f);
            offset += warp * shift;
            float const ledge = std::sin(y * 6.2831853f / 13.0f + ledgePhase);
            float const pit = noise::fbm3D(x / 20.0, y / 8.0, z / 20.0, seed ^ 0xD30Au, 2);
            offset += warp * (6.0f * noise::smoothstep(0.55f, 0.95f, ledge) + 6.0f * pit);
        }
        if (strata > 0 && band > 0) {
            float const layer = static_cast<float>(std::cos((y - dip) * 6.283185307 / period));
            float const soft = noise::smoothstep(-0.48f, 0.35f, layer);
            offset += strata * (6.0f * (1 - soft) - 14.0f * soft * (1 - support));
            if (depth >= 8) erosion = std::max(erosion, strata * soft * (1 - support) * band);
        }
        density += gradient * band * wall.steep * std::clamp(wall.displacedHeight(offset), -40.0f, 40.0f);
        if (density <= 0) continue;
        if (surf > 0 && y <= 72 && depth >= 8) {
            float const pocket = noise::perlin3D(x / 34.0, y / 24.0, z / 34.0, seed ^ 0xD303u);
            erosion = std::max(erosion, surf * noise::smoothstep(-0.38f, 0.22f, pocket) * (y == 72 ? 0.65f : 1.0f));
        }
        if (gorge > 0 && depth >= 8 && depth <= 48) {
            float const wobble = noise::perlin3D(x / 42.0, y / 24.0, z / 42.0, seed ^ 0xD304u);
            erosion = std::max(erosion, gorge * noise::smoothstep(-0.32f, 0.26f, wobble));
        }
        density = noise::lerp(density, -std::max(8.0f, density), erosion);
    }
}

LL_TYPE_INSTANCE_HOOK(
    DensityHook,
    ll::memory::HookPriority::Normal,
    OverworldGeneratorMultinoise,
    &OverworldGeneratorMultinoise::_generateDensityCellsForChunk,
    DensityGrid,
    ChunkPos const&             chunkPos,
    ChunkLocalNoiseCache const& noiseCache,
    NoodleCavifier*             noodleCavifier,
    OreVeinifier*               oreVeinifier
) {
    auto result = origin(chunkPos, noiseCache, noodleCavifier, oreVeinifier);

    auto const config = ConfigManager::getInstance().snapshot();
    auto const& cfg = config->caves;
    bool const sculptEnabled = config->overworld.enabled && (config->landforms.enabled || config->coast.enabled)
                            && isOverworldMacroHookActive();
    if (!config->enabled || (!cfg.enabled && !sculptEnabled)) {
        return result;
    }

    auto const& ctx = core::WorldContext::getInstance();
    auto const binding = ctx.find(this);
    uint64_t const seed = binding ? binding->seed : ctx.latestSeed(core::DimensionKind::Overworld);
    auto const* sculptNoises = sculptEnabled && binding ? binding->noises : nullptr;
    int const      baseBlockX    = chunkPos.x * 16;
    int const      baseBlockZ    = chunkPos.z * 16;
    int const      shellBlocks   = std::clamp(cfg.surfaceShellBlocks, 4, 64);
    int const      bedrockFloorY = std::clamp(cfg.bedrockFloorY, -60, 0);

    uint64_t const seedCavern  = noise::deriveSeed(seed, 0xCAFE101ull);
    uint64_t const seedCRegion = noise::deriveSeed(seed, 0xCAFE102ull);
    uint64_t const seedFissure = noise::deriveSeed(seed, 0xCAFE103ull);
    uint64_t const seedFMask   = noise::deriveSeed(seed, 0xCAFE104ull);
    uint64_t const seedPillar  = noise::deriveSeed(seed, 0xCAFE105ull);

    uint64_t carvedInChunk = 0;
    bool const newTerrain = sculptNoises && !chunkPosNeedsBlending(chunkPos);
    auto const breach = newTerrain
        ? BreachSite::sample(config, baseBlockX, baseBlockZ, seed, *sculptNoises) : std::nullopt;

    for (int gx = 0; gx < kGridX; ++gx) {
        int const wx = baseBlockX + gx * kStepXZ;
        for (int gz = 0; gz < kGridZ; ++gz) {
            int const wz      = baseBlockZ + gz * kStepXZ;
            float*    col     = result.data() + (gx * kGridZ + gz) * kGridY;

            // Find column's actual highest solid density cell (respects MacroTerrain & ocean bed).
            int surfaceY = kMinY;
            for (int gy = kGridY - 1; gy >= 0; --gy) {
                if (col[gy] > 0.0f) {
                    surfaceY = kMinY + gy * kStepY;
                    break;
                }
            }

            if (sculptNoises && surfaceY >= 40) {
                auto const probe = probeDensitySculpt(config, wx / kStepXZ, wz / kStepXZ, seed, *sculptNoises);
                if (surfaceY >= 56) sculptSurfaceColumn(col, wx, wz, surfaceY, probe, config, seed, *sculptNoises);
                if (newTerrain && config->overworld.volumetricTerrain)
                    sculptVolumeLandforms(col, wx, wz, surfaceY, probe, config, seed, *sculptNoises);
            }

            if (breach) {
                for (int gy = 0; gy < kGridY; ++gy) {
                    int const y = kMinY + gy * kStepY;
                    if (col[gy] <= 0 || y <= bedrockFloorY || y < breach->hallY - 1.1f * breach->hallHeight) continue;
                    float const opening = breach->opening(wx, y, wz);
                    col[gy] = noise::lerp(col[gy], -std::max(8.0f, col[gy]), opening);
                    if (col[gy] <= 0) ++carvedInChunk;
                }
            }

            // Skip oceans/low basins where there is no thick crust above bedrock floor.
            int const safeCeilingY = std::min(surfaceY - shellBlocks, 52);
            if (!cfg.enabled || safeCeilingY <= bedrockFloorY + 8) {
                continue;
            }

            // Regional cavern province gate so giant halls form distinct underground chambers.
            float const regionRaw  = noise::fbm2D(wx / 320.0, wz / 320.0, seedCRegion, 3, 2.0f, 0.5f);
            float const regionMask = noise::smoothstep(-0.10f, 0.45f, regionRaw);

            // Deep tectonic fissure ribbons (2D winding cracks stretching vertically through deepslate).
            float const fissureLine =
                1.0f - noise::smoothstep(0.0f, 0.085f, std::abs(noise::fbm2D(wx / 240.0, wz / 240.0, seedFissure, 3)));
            float const fissureZone = noise::smoothstep(0.05f, 0.50f, noise::fbm2D(wx / 520.0, wz / 520.0, seedFMask, 2));
            float const fissureMask = fissureLine * fissureZone;

            if (regionMask <= 1e-3f && fissureMask <= 1e-3f) {
                continue;
            }

            for (int gy = 0; gy < kGridY; ++gy) {
                int const y = kMinY + gy * kStepY;
                if (y <= bedrockFloorY || y >= safeCeilingY) {
                    continue;
                }

                // Only carve existing solid rock (never touch already-air cells or weaken ocean floor).
                float const origDensity = col[gy];
                if (origDensity <= 0.0f) {
                    continue;
                }

                // Smooth vertical fade near bedrock floor and below surface shell.
                float const floorFade   = noise::smoothstep(static_cast<float>(bedrockFloorY), static_cast<float>(bedrockFloorY + 14), static_cast<float>(y));
                float const ceilingFade = 1.0f - noise::smoothstep(static_cast<float>(safeCeilingY - 16), static_cast<float>(safeCeilingY), static_cast<float>(y));
                float const vertGate    = floorFade * ceilingFade;
                if (vertGate <= 1e-3f) {
                    continue;
                }

                float carve = 0.0f;

                // 1. Grand cathedral caverns (anisotropic 3D FBM: wide chambers, vaulted ceilings, organic pillars).
                if (regionMask > 1e-3f && cfg.cavernStrength > 0.0f) {
                    float const cav3D = noise::fbm3D(wx / 96.0, y / 44.0, wz / 96.0, seedCavern, 3, 2.05f, 0.5f);
                    float const hall  = noise::smoothstep(0.18f, 0.62f, cav3D);
                    if (hall > 0.0f) {
                        // Natural rock pillars inside huge caverns so halls feel structural.
                        float const pillarNoise = noise::perlin2D(wx / 26.0, wz / 26.0, seedPillar);
                        float const pillarKeep  = 1.0f - 0.85f * noise::smoothstep(0.56f, 0.76f, pillarNoise);
                        carve += hall * pillarKeep * regionMask * cfg.cavernStrength * 42.0f;
                    }
                }

                // 2. Deep tectonic fissures (tall narrow chasms in deep underground, Y < 20).
                if (fissureMask > 1e-3f && cfg.fissureStrength > 0.0f && y < 24) {
                    float const depthBias = 1.0f - noise::smoothstep(-20.0f, 24.0f, static_cast<float>(y));
                    float const wobble    = noise::perlin3D(wx / 48.0, y / 36.0, wz / 48.0, seedFissure ^ 0x55AAu);
                    float const crack     = noise::smoothstep(-0.15f, 0.45f, fissureMask + wobble * 0.28f);
                    carve += crack * depthBias * cfg.fissureStrength * 48.0f;
                }

                if (carve > 0.0f) {
                    float const nextDensity = origDensity - carve * vertGate;
                    if (nextDensity < origDensity) {
                        col[gy] = std::max(nextDensity, -32.0f);
                        if (nextDensity <= 0.0f) {
                            ++carvedInChunk;
                        }
                    }
                }
            }
        }
    }

    if (cfg.enabled) gChunksProcessed.fetch_add(1, std::memory_order_relaxed);
    if (carvedInChunk > 0) {
        gCellsCarved.fetch_add(carvedInChunk, std::memory_order_relaxed);
    }
    return result;
}

} // namespace

void registerOverworldCaveHooks() {
    if (!gDensityHookActive) gDensityHookActive = DensityHook::hook() == 0;
}

void unregisterOverworldCaveHooks() {
    if (gDensityHookActive && DensityHook::unhook()) gDensityHookActive = false;
}

bool isOverworldCaveHookActive() noexcept { return gDensityHookActive; }

CaveTelemetry getOverworldCaveTelemetry() noexcept {
    return CaveTelemetry{
        gChunksProcessed.load(std::memory_order_relaxed),
        gCellsCarved.load(std::memory_order_relaxed),
    };
}

} // namespace terra_reshape::worldgen
