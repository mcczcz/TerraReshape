#include "WorldGen/Overworld/CaveOverhaul.h"

#include "Config/Config.h"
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

// 密度列从下往上扫描；每组薄软岩之上堆叠一层较厚的硬岩。
struct RockLayers {
    int index = 0;
    float bottom = kMinY, softTop = kMinY, hardTop = kMinY;

    float erosionAt(float y, float hardThickness, uint64_t seed) noexcept {
        while (y >= hardTop) {
            uint32_t const layer = noise::cellHash2D(index++, 0, seed);
            bottom = hardTop;
            softTop = bottom + noise::lerp(14.0f, 19.0f, noise::hashToUnit(layer));
            hardTop = softTop + hardThickness * noise::lerp(0.85f, 1.55f, noise::hashToUnit(noise::rehash(layer, 1u)));
        }
        // 两侧各用三格过渡，软层中间至少余下八格，夹在采样点之间也能显出凹槽。
        return noise::smoothstep(0.0f, 3.0f, std::min(y - bottom, softTop - y));
    }
};

void sculptSurfaceColumn(
    float* column, int x, int z, int surfaceY, DensitySculptProbe const& probe, LandformConfig const& cfg, uint64_t seed
) noexcept {
    float const tower = noise::smoothstep(8.0f, 22.0f, probe.karstRise);
    float const strata = noise::smoothstep(0.06f, 0.48f, probe.strataWall);
    float const gorge = noise::smoothstep(0.06f, 0.58f, probe.gorgeWall);
    float const surf = probe.surfErosion;
    if (tower + strata + gorge + surf <= 0.001f) return;

    double along = 0.0, across = 0.0;
    if (tower > 0.0f) {
        double const c = std::cos(static_cast<double>(probe.karstAngle));
        double const s = std::sin(static_cast<double>(probe.karstAngle));
        along = (-x * s + z * c) / 74.0;
        across = (x * c + z * s) / 20.0;
    }
    RockLayers layers;
    float const hardThickness = std::clamp(cfg.plateauStep * 1.4f, 24.0f, 54.0f);
    // 大尺度起伏让不同崖壁露出不同层位，小尺度起伏让同一夹层沿崖面缓缓弯折。
    float const phase = strata > 0.0f
        ? 48.0f * noise::perlin2D(x / 900.0, z / 900.0, seed ^ 0xD305u)
          + 5.0f * noise::perlin2D(x / 130.0, z / 130.0, seed ^ 0xD301u)
        : 0.0f;
    float const neckEdge = 1.0f - noise::smoothstep(0.52f, 0.92f, probe.karstRise / std::max(1.0f, cfg.karstHeight * 128.0f));
    // 最高实心点和上方空气共同决定本列的地表零交叉，均不写入。
    int const reach = std::max(48, static_cast<int>(std::ceil(probe.karstRise)));
    int const firstY = std::max(64, surfaceY - (reach / kStepY) * kStepY);
    bool const inland = tower + strata + gorge > 0.0f;
    int const startY = surf > 0.0f ? 64 : firstY;
    int const lastY = inland ? surfaceY - kStepY : std::min(72, surfaceY - kStepY);
    for (int y = startY; y <= lastY; y += kStepY) {
        float& density = column[(y - kMinY) / kStepY];
        if (density <= 0.0f) continue;

        float const depth = static_cast<float>(surfaceY - y);
        float erosion = 0.0f;
        if (tower > 0.0f && depth < probe.karstRise) {
            float const height = 1.0f - depth / probe.karstRise;
            // 横向拉长的噪声零面穿过峰腰，两侧留作桥墩；峰肩只侵蚀外缘。
            float const vein = noise::perlin3D(along, y / 30.0, across, seed ^ 0xD302u);
            float const arch = 1.0f - noise::smoothstep(0.45f, 1.0f, std::hypot((height - 0.49f) / 0.36f, vein / 0.40f));
            float const neck = neckEdge * (1.0f - noise::smoothstep(0.06f, 0.23f, std::abs(height - 0.73f)));
            erosion = tower * std::max(arch, neck);
        }
        if (strata > 0.0f && depth <= 48.0f) {
            float const layer = layers.erosionAt(static_cast<float>(y) + phase, hardThickness, seed ^ 0xD306u);
            erosion = std::max(erosion, strata * layer);
        }
        if (surf > 0.0f && y >= 60 && y <= 74) {
            float const pocket = noise::perlin3D(x / 34.0, y / 24.0, z / 34.0, seed ^ 0xD303u);
            float const roof = y == 64 ? 1.0f : 0.65f;
            erosion = std::max(erosion, surf * noise::smoothstep(-0.38f, 0.22f, pocket) * roof);
        }
        if (gorge > 0.0f && depth <= 48.0f) {
            float const wobble = noise::perlin3D(x / 42.0, y / 24.0, z / 42.0, seed ^ 0xD304u);
            float const recess = noise::smoothstep(-0.32f, 0.26f, wobble);
            erosion = std::max(erosion, gorge * recess);
        }
        // 对正密度按比例削岩，同一条软岩带能切穿不同 factor 的岩壁。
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

            if (sculptNoises && surfaceY >= 72) {
                auto const probe = probeDensitySculpt(config, wx / kStepXZ, wz / kStepXZ, seed, *sculptNoises);
                sculptSurfaceColumn(col, wx, wz, surfaceY, probe, config->landforms, seed);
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
