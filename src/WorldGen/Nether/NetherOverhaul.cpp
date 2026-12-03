#include "WorldGen/Nether/NetherOverhaul.h"

#include "Config/Config.h"
#include "Core/HookResolver.h"
#include "Core/Noise/Noise.h"
#include "Core/Signatures.h"
#include "Core/WorldContext.h"
#include "mc/world/level/ChunkPos.h"
#include "mc/world/level/block/Block.h"
#include "mc/world/level/block/BlockVolume.h"
#include "mod/Global.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <vector>

namespace terra_reshape::worldgen {

namespace {

// Verified MSVC x64 ABI for NetherGenerator::$prepareHeights (0x1485A0BB0):
//   rcx = NetherGenerator* self
//   rdx = BlockVolume* box
//   r8  = ChunkPos const* chunkPos
//   r9  = std::vector<short>* ZXheights
//   arg4 ([rsp+28h]) = bool factorInBeardsAndShavers
using NetherPrepareHeightsFn = void (*)(
    void*               self,
    BlockVolume*        box,
    ChunkPos const*     chunkPos,
    std::vector<short>* zxHeights,
    bool                factorInBeardsAndShavers
);

core::DynamicHook     gNetherHook;
NetherPrepareHeightsFn gOrigNetherPrepare = nullptr;
std::atomic<uint64_t> gNetherChunks{0};
std::atomic<uint64_t> gNetherBlocks{0};

[[nodiscard]] inline uint64_t resolveNetherSeed(void const* self) noexcept {
    auto const& ctx = core::WorldContext::getInstance();
    if (auto b = ctx.find(self)) {
        return b->seed;
    }
    return ctx.latestSeed(core::DimensionKind::Nether);
}

// 同一列的连续采样区间共用端点，未参与塑形的高度段不求噪声。
struct VerticalNoise {
    double x, z, yScale;
    uint64_t seed;
    int start = -8;
    float lower = 0.0f, upper = 0.0f;

    float at(int y) {
        int const base = y - y % 4;
        if (base != start) {
            lower = base == start + 4 ? upper : noise::perlin3D(x, base / yScale, z, seed);
            upper = noise::perlin3D(x, (base + 4) / yScale, z, seed);
            start = base;
        }
        return noise::lerp(lower, upper, (y - base) * 0.25f);
    }
};

void netherPrepareDetour(
    void*               self,
    BlockVolume*        box,
    ChunkPos const*     chunkPos,
    std::vector<short>* zxHeights,
    bool                factorInBeardsAndShavers
) {
    gOrigNetherPrepare(self, box, chunkPos, zxHeights, factorInBeardsAndShavers);

    auto const config = ConfigManager::getInstance().snapshot();
    auto const& cfg = config->nether;
    if (!config->enabled || !cfg.enabled || !box || !chunkPos) {
        return;
    }

    auto&       span   = *box->mBlocks;
    uint const  width  = box->mWidth;
    uint const  height = box->mHeight;
    uint const  depth  = box->mDepth;
    size_t const total = static_cast<size_t>(width) * height * depth;
    if (width == 0 || height == 0 || depth == 0 || !span.mBegin || static_cast<size_t>(span.mEnd - span.mBegin) < total) {
        return;
    }

    static Block const* const airBlock        = Block::tryGetFromRegistry("minecraft:air").as_ptr();
    static Block const* const netherrackBlock = Block::tryGetFromRegistry("minecraft:netherrack").as_ptr();
    static Block const* const lavaBlock       = Block::tryGetFromRegistry("minecraft:lava").as_ptr();
    if (!airBlock || !netherrackBlock) {
        return;
    }

    uint64_t const seed     = resolveNetherSeed(self);
    int const      baseX    = chunkPos->x * 16;
    int const      baseZ    = chunkPos->z * 16;
    int const      floorY   = std::clamp(cfg.floorProtectY, 2, 24);
    int const      ceilingY = std::clamp(cfg.ceilingProtectY, 96, static_cast<int>(height) - 3);
    constexpr int  kLavaY   = 31;

    uint64_t const seedHall   = noise::deriveSeed(seed, 0x4E455401ull);
    uint64_t const seedPillar = noise::deriveSeed(seed, 0x4E455402ull);
    uint64_t const seedShelf  = noise::deriveSeed(seed, 0x4E455403ull);

    Block const** blocks = span.mBegin;
    uint64_t modified = 0;

    for (uint lx = 0; lx < width; ++lx) {
        int const wx = baseX + static_cast<int>(lx);
        for (uint lz = 0; lz < depth; ++lz) {
            int const wz = baseZ + static_cast<int>(lz);
            size_t const colBase = static_cast<size_t>(height) * (lz + static_cast<size_t>(lx) * depth);

            // 2D cathedral hall mask & towering volcanic pillar field.
            float const hall2D = noise::fbm2D(wx / 190.0, wz / 190.0, seedHall, 3, 2.0f, 0.5f);
            float const hallMask = noise::smoothstep(-0.05f, 0.45f, hall2D) * cfg.hallOpenness;

            float const pillar2D = noise::ridged2D(wx / 72.0, wz / 72.0, seedPillar, 3, 2.1f, 0.5f);
            float const pillarMask = noise::smoothstep(0.66f, 0.88f, pillar2D) * cfg.pillarStrength;

            float const shelf2D = noise::fbm2D(wx / 110.0, wz / 110.0, seedShelf, 2, 2.0f, 0.5f);

            if (hallMask <= 0.01f && pillarMask <= 0.01f) {
                continue;
            }

            VerticalNoise pillarNoise{wx / 22.0, wz / 22.0, 28.0, seedPillar ^ 0x1337u};
            VerticalNoise hallNoise{wx / 52.0, wz / 52.0, 30.0, seedHall ^ 0x9999u};
            for (int y = floorY; y < ceilingY; ++y) {
                Block const* cur = blocks[colBase + static_cast<size_t>(y)];
                if (!cur) {
                    continue;
                }

                // Vertical protection envelope near bedrock floor & ceiling.
                float const botFade = noise::smoothstep(static_cast<float>(floorY), static_cast<float>(floorY + 8), static_cast<float>(y));
                float const topFade = 1.0f - noise::smoothstep(static_cast<float>(ceilingY - 10), static_cast<float>(ceilingY), static_cast<float>(y));
                float const env     = botFade * topFade;
                if (env <= 0.02f) {
                    continue;
                }

                // 1. Towering volcanic pillars (solidify air into massive netherrack columns that taper smoothly).
                if (pillarMask > 0.04f && cur == airBlock) {
                    float const taper = 1.0f - 0.35f * std::sin(static_cast<float>(y - floorY) / static_cast<float>(ceilingY - floorY) * 3.14159265f);
                    float const warp3D = pillarNoise.at(y);
                    if (pillarMask * taper + warp3D * 0.14f > 0.22f) {
                        blocks[colBase + static_cast<size_t>(y)] = netherrackBlock;
                        ++modified;
                        continue;
                    }
                }

                // 2. Grand vaulted nether halls & deep lava canyons (carve solid netherrack in mid-band).
                if (hallMask > 0.04f && cur == netherrackBlock) {
                    // Focus hall opening between Y=24 and Y=108, keeping terraced ledges via shelf2D.
                    float const bandCenter = 66.0f + shelf2D * 18.0f;
                    float const bandDist   = std::abs(static_cast<float>(y) - bandCenter) / 42.0f;
                    float const bandMask   = 1.0f - noise::smoothstep(0.45f, 1.0f, bandDist);
                    if (bandMask > 0.05f) {
                        float const carve3D = hallNoise.at(y);
                        float const shore = noise::smoothstep(kLavaY - 5.0f, kLavaY + 7.0f, static_cast<float>(y));
                        if (hallMask * bandMask * env + carve3D * 0.18f > noise::lerp(0.34f, 0.18f, shore)) {
                            blocks[colBase + static_cast<size_t>(y)] = (y <= kLavaY && lavaBlock) ? lavaBlock : airBlock;
                            ++modified;
                        }
                    }
                }
            }
        }
    }

    // Recompute ZXheights (matches vanilla Nether::$prepareHeights height-under-ceiling scan).
    if (modified && zxHeights && zxHeights->size() >= static_cast<size_t>(width) * depth) {
        size_t idx = 0;
        for (uint lz = 0; lz < depth; ++lz) {
            for (uint lx = 0; lx < width; ++lx) {
                size_t const colBase     = static_cast<size_t>(height) * (lz + static_cast<size_t>(lx) * depth);
                bool         seenCeiling = true;
                short        foundY      = 0;
                for (int y = static_cast<int>(height) - 1; y >= 0; --y) {
                    Block const* b = blocks[colBase + static_cast<size_t>(y)];
                    if (seenCeiling) {
                        seenCeiling = (b != airBlock);
                    } else if (b != airBlock) {
                        foundY = static_cast<short>(y + 1);
                        break;
                    }
                }
                (*zxHeights)[idx++] = foundY;
            }
        }
    }

    gNetherChunks.fetch_add(1, std::memory_order_relaxed);
    if (modified > 0) {
        gNetherBlocks.fetch_add(modified, std::memory_order_relaxed);
    }
}

} // namespace

void registerNetherHooks() {
    auto const target = core::resolveBySignature(core::signatures::kNetherPrepareHeights);
    gNetherHook.install(
        target,
        reinterpret_cast<ll::memory::FuncPtr>(&netherPrepareDetour),
        reinterpret_cast<ll::memory::FuncPtr*>(&gOrigNetherPrepare),
        ll::memory::HookPriority::Normal
    );
}

void unregisterNetherHooks() {
    gNetherHook.uninstall();
    gOrigNetherPrepare = nullptr;
}

bool isNetherHookActive() noexcept { return gNetherHook.isInstalled(); }

NetherTelemetry getNetherTelemetry() noexcept {
    return NetherTelemetry{
        gNetherChunks.load(std::memory_order_relaxed),
        gNetherBlocks.load(std::memory_order_relaxed),
    };
}

} // namespace terra_reshape::worldgen
