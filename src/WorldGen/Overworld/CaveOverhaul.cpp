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

struct Passage {
    float centerY;
    float halfHeight;
    float lateral;

    float opening(float y) const noexcept {
        float const dy = (y - centerY) / halfHeight;
        return 1.0f - noise::smoothstep(0.45f, 1.65f, lateral * lateral + dy * dy);
    }
};

// 沿扭曲后的沃罗诺伊边界开洞，边界在交点自然分叉。宽度、标高只需每列采样一次。
Passage samplePassage(int x, int z, uint64_t seed, float level, double spacing, float strength, float region) {
    auto const [u, v] = noise::domainWarp2D(x, z, seed, 1.0 / 64.0, 27.0);
    auto const cells = noise::worley2D(u / spacing, v / spacing, seed);
    float const distance = cells.edge() * static_cast<float>(spacing * 0.5);
    float const rise = noise::perlin2D(u / 96.0, v / 96.0, seed ^ 0x51u);
    float const swell = noise::perlin2D(u / 47.0, v / 47.0, seed ^ 0x52u);
    float const hall = noise::smoothstep(0.32f, 0.62f, swell + 0.22f * region + 0.30f * strength);
    float const size = std::sqrt(strength / 0.35f);
    float const width = size * (5.5f + 2.0f * swell + 11.0f * hall);
    float const height = (6.0f + 3.0f * size + 7.0f * hall);
    return {level + 20.0f * rise, height, distance / width};
}

struct CaveNetwork {
    Passage upper, lower;
    float shaft;

    float opening(float y) const noexcept {
        float const passage = std::max(upper.opening(y), lower.opening(y));
        return y >= lower.centerY && y <= upper.centerY ? std::max(passage, shaft) : passage;
    }
};

CaveNetwork sampleNetwork(int x, int z, uint64_t seed, float strength, float region) {
    auto const upper = samplePassage(x, z, seed, 20.0f, 176.0, strength, region);
    auto const lower = samplePassage(x, z, seed ^ 0x78u, -25.0f, 148.0, strength, region);
    // 只在两条通道上下交叠的地方贯通，避免孤立竖井。
    float const overlap = std::max(upper.lateral, lower.lateral);
    float const radius = 0.40f + 0.55f * strength + 0.35f * region;
    float const shaft = 1.0f - noise::smoothstep(radius - 0.25f, radius + 0.25f, overlap);
    return {upper, lower, shaft};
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
    uint64_t const seedNetwork = noise::deriveSeed(seed, 0xCAFE107ull);
    float const networkStrength = std::clamp(cfg.networkStrength, 0.0f, 1.0f);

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

            std::optional<CaveNetwork> network;
            if (networkStrength > 0.0f) {
                network = sampleNetwork(wx, wz, seedNetwork, networkStrength, regionMask);
                if (std::min(network->upper.lateral, network->lower.lateral) > 1.3f) network.reset();
            }
            if (regionMask <= 1e-3f && fissureMask <= 1e-3f && !network) {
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

                // 按原岩密度塑形，让深层通道也能挖通。与已有洞穴取并集，不叠加扩大交界。
                if (network) {
                    float const opening = network->opening(static_cast<float>(y));
                    carve = std::max(carve, opening * (origDensity + std::max(8.0f, origDensity)));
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
