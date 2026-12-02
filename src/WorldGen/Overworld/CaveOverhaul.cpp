#include "WorldGen/Overworld/CaveOverhaul.h"

#include "Config/Config.h"
#include "Core/HookResolver.h"
#include "Core/Noise/Noise.h"
#include "Core/Signatures.h"
#include "Core/WorldContext.h"
#include "WorldGen/Overworld/MacroTerrain.h"
#include "mc/world/level/ChunkPos.h"
#include "mc/world/level/levelgen/v1/ChunkLocalNoiseCache.h"
#include "mod/Global.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>

namespace terra_reshape::worldgen {

namespace {

// Verified MSVC x64 ABI for OverworldGeneratorMultinoise::_generateDensityCellsForChunk (0x1485E4A30):
//   rcx = OverworldGeneratorMultinoise const* self
//   rdx = float* outCells (MultidimensionalArray<float, 5, 5, 41>, 1025 floats, also returned in rax)
//   r8  = ChunkPos const* chunkPos
//   r9  = ChunkLocalNoiseCache const* noiseCache
//   arg4 ([rsp+28h]) = NoodleCavifier*
//   arg5 ([rsp+30h]) = OreVeinifier*
// Layout verified in IDA: index = (x * 5 + z) * 41 + yCell, x in [0..4], z in [0..4], yCell in [0..40].
// Cell step: 4 blocks horizontal, 8 blocks vertical, starting at Y = -64 (cellY=0 -> -64, cellY=40 -> 256+).
using GenDensityFn = float* (*)(
    void const*                 self,
    float*                      outCells,
    ChunkPos const*             chunkPos,
    ChunkLocalNoiseCache const* noiseCache,
    void*                       noodleCavifier,
    void*                       oreVeinifier
);

core::DynamicHook     gDensityHook;
GenDensityFn          gOrigGenDensity = nullptr;
std::atomic<uint64_t> gChunksProcessed{0};
std::atomic<uint64_t> gCellsCarved{0};

constexpr int kGridX  = 5;
constexpr int kGridZ  = 5;
constexpr int kGridY  = 41;
constexpr int kMinY   = -64;
constexpr int kStepXZ = 4;
constexpr int kStepY  = 8;

[[nodiscard]] inline uint64_t resolveSeed(void const* self) noexcept {
    auto const& ctx = core::WorldContext::getInstance();
    if (auto b = ctx.find(self)) {
        return b->seed;
    }
    return ctx.latestSeed(core::DimensionKind::Overworld);
}

float* generateDensityDetour(
    void const*                 self,
    float*                      outCells,
    ChunkPos const*             chunkPos,
    ChunkLocalNoiseCache const* noiseCache,
    void*                       noodleCavifier,
    void*                       oreVeinifier
) {
    float* result = gOrigGenDensity(self, outCells, chunkPos, noiseCache, noodleCavifier, oreVeinifier);

    auto const config = ConfigManager::getInstance().snapshot();
    auto const& cfg = config->caves;
    if (!config->enabled || !cfg.enabled || !result || !chunkPos) {
        return result;
    }

    uint64_t const seed          = resolveSeed(self);
    int const      baseBlockX    = chunkPos->x * 16;
    int const      baseBlockZ    = chunkPos->z * 16;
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
            float*    col     = result + (gx * kGridZ + gz) * kGridY;

            // Find column's actual highest solid density cell (respects MacroTerrain & ocean bed).
            int surfaceY = kMinY;
            for (int gy = kGridY - 1; gy >= 0; --gy) {
                if (col[gy] > 0.0f) {
                    surfaceY = kMinY + gy * kStepY;
                    break;
                }
            }

            // Skip oceans/low basins where there is no thick crust above bedrock floor.
            int const safeCeilingY = std::min(surfaceY - shellBlocks, 52);
            if (safeCeilingY <= bedrockFloorY + 8) {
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

    gChunksProcessed.fetch_add(1, std::memory_order_relaxed);
    if (carvedInChunk > 0) {
        gCellsCarved.fetch_add(carvedInChunk, std::memory_order_relaxed);
    }
    return result;
}

} // namespace

void registerOverworldCaveHooks() {
    auto const target = core::resolveBySignature(core::signatures::kOverworldGenerateDensityCellsInternal);
    gDensityHook.install(
        target,
        reinterpret_cast<ll::memory::FuncPtr>(&generateDensityDetour),
        reinterpret_cast<ll::memory::FuncPtr*>(&gOrigGenDensity),
        ll::memory::HookPriority::Normal
    );
}

void unregisterOverworldCaveHooks() {
    gDensityHook.uninstall();
    gOrigGenDensity = nullptr;
}

bool isOverworldCaveHookActive() noexcept { return gDensityHook.isInstalled(); }

CaveTelemetry getOverworldCaveTelemetry() noexcept {
    return CaveTelemetry{
        gChunksProcessed.load(std::memory_order_relaxed),
        gCellsCarved.load(std::memory_order_relaxed),
    };
}

} // namespace terra_reshape::worldgen
