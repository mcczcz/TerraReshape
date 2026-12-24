#include "WorldGen/Overworld/MacroTerrainInternal.h"

#include "WorldGen/Overworld/Hydrology.h"
#include "Core/Noise/Noise.h"
#include <algorithm>
#include <cmath>

namespace terra_reshape::worldgen {

using namespace macro;

namespace {

float riverCoastGate(Config const& config, float offset) noexcept {
    return config.overworld.canyonDepth > 0.0f ? noise::smootherstep(-0.62f, -0.55f, offset) : 0.0f;
}

// 坡向与汇流都取下切前的完整地面，避免河网反向影响自己的选线。
float baseHeightAt(std::shared_ptr<Config const> const& config, OverworldNoises3d const& noises,
                   int qx, int qz, uint64_t seed) noexcept {
    struct Slot { int x{}, z{}; float y{}; bool valid{}; };
    struct Cache {
        std::shared_ptr<Config const> config;
        OverworldNoises3d const* noises{};
        uint64_t seed{};
        std::array<Slot, 64 * 64> slots{};
    };
    thread_local Cache cache;
    if (cache.config != config || cache.noises != &noises || cache.seed != seed) {
        cache.config = config;
        cache.noises = &noises;
        cache.seed = seed;
        cache.slots.fill({});
    }
    auto& slot = cache.slots[((static_cast<unsigned>(qx) & 63u) << 6) | (static_cast<unsigned>(qz) & 63u)];
    if (!slot.valid || slot.x != qx || slot.z != qz) {
        int const x = qx * 4, z = qz * 4;
        float const v = vanillaOffsetAt(noises, x, z);
        auto const base = terrainBeforeRivers(*config, x, z, seed, v, 0.0f, 0.0f, &noises);
        slot = {qx, qz, offsetToY(base.reshapedOffset), true};
    }
    return slot.y;
}

float gullyHeight(int x, int z, float sx, float sz, uint64_t seed) noexcept {
    float const steep = noise::smootherstep(0.30f, 0.85f, std::hypot(sx, sz));
    if (steep <= 0.0f) return 0.0f;
    float height = 0.0f, amplitude = 9.0f, wavelength = 96.0f;
    for (int i = 0; i < 3; ++i) {
        auto const g = noise::gullies2D(static_cast<double>(x) / wavelength, static_cast<double>(z) / wavelength,
                                        sx, sz, noise::deriveSeed(seed, i));
        height += amplitude * g.value;
        sx += 0.5f * amplitude * g.dx / wavelength;
        sz += 0.5f * amplitude * g.dz / wavelength;
        amplitude *= 0.45f;
        wavelength *= 0.5f;
    }
    return steep * height;
}

} // namespace

MacroTerrainEval drainageTerrain(Config const& config, OverworldNoises3d const& noises, int x, int z, uint64_t seed) noexcept {
    float const offset = vanillaOffsetAt(noises, x, z);
    return terrainBeforeRivers(config, x, z, seed, offset, 0.0f, 0.0f, &noises);
}

float drainageSurfaceY(Config const& config, OverworldNoises3d const& noises, int x, int z, uint64_t seed) noexcept {
    return offsetToY(drainageTerrain(config, noises, x, z, seed).reshapedOffset);
}

MacroTerrainEval evaluateOverworldMacro(
    std::shared_ptr<Config const> const& config, int x, int z, uint64_t seed,
    float vanillaOffset, float vanillaFactor, float vanillaJag, OverworldNoises3d const* noises
) noexcept {
    float coverage = 0.0f;
    auto out = terrainBeforeRivers(*config, x, z, seed, vanillaOffset, vanillaFactor, vanillaJag, noises, &coverage);
    if (!noises || !config->enabled || !config->overworld.enabled) return out;
    float const coastGate = riverCoastGate(*config, vanillaOffset);
    float const baseY = offsetToY(out.reshapedOffset);
    float surfaceY = baseY;
    if (coverage > 0.0f) {
        int const qx = x >> 2, qz = z >> 2;
        auto const height = [&](int dx, int dz) { return baseHeightAt(config, *noises, qx + dx, qz + dz, seed); };
        float const sx = (height(2, 0) - height(-2, 0)) / 16.0f;
        float const sz = (height(0, 2) - height(0, -2)) / 16.0f;
        surfaceY += coverage * gullyHeight(x, z, sx, sz, noise::deriveSeed(seed, 0xA45u));
    }
    RiverColumn river{surfaceY, 0};
    if (coastGate > 0) {
        river = carveRiverNetwork(config, *noises, x, z, seed, surfaceY, coastGate);
        surfaceY = river.surfaceY;
        out.gates.riverKeep = 1 - river.center;
        out.biome.river = river.influence;
        out.biome.oxbow = river.oxbow;
        out.biome.terrace = river.terrace;
        out.biome.river = std::max(out.biome.river, river.channel);
    }
    // 河床和湖盆共用河口。只收紧两侧堤岸，给入湖支流和溢流口留出缺口。
    auto const lake = lakeAt(config, *noises, x, z, seed);
    if (lake.level) {
        out.biome.lakeShore = lake.nearShore;
        if (lake.nearShore) out.biome.lakeKind = lake.kind;
        int const level = lake.waterLevel(lake.channelLevel);
        if (lake.wet()) out.biome.waterY = static_cast<float>(level);
        // 在低缓湖岸留出向外抬升的缓坡，陡崖、高峰和河口不抹平。
        float const shore = lake.level + 2.0f;
        float const rise = std::max(0.0f, surfaceY - shore);
        float const shelf = noise::smoothstep(4, 16, rise);
        float const outer = noise::smoothstep(1, 1.18f, lake.distance);
        float const target = lake.interior || lake.channelLevel ? lake.bottomAt(level)
            : shore + rise * noise::lerp(0.18f * outer, 1, shelf);
        surfaceY = noise::lerp(surfaceY, target, lake.bank);
        out.gates.lakeKeep = 1 - lake.bank;
    }
    if (surfaceY != baseY) out.reshapedOffset = yToOffset(surfaceY);
    float const keep = std::min(out.gates.riverKeep, 1 - river.terrace) * out.gates.lakeKeep;
    if (keep < 1) {
        out.reshapedJag *= keep;
        out.reshapedFactor = noise::lerp(std::max(out.reshapedFactor, 640.0f), out.reshapedFactor, keep);
        out.sculpt.shattered *= keep;
        out.sculpt.spires *= keep;
        out.sculpt.cuestaArch *= keep;
        out.sculpt.seaArch *= keep;
        out.sculpt.karstRise *= keep;
        out.sculpt.strataWall *= keep;
        out.sculpt.surfErosion *= keep;
        out.sculpt.gorgeWall *= keep;
        out.sculpt.warpWall *= keep;
        out.sculpt.plain *= keep;
        out.sculpt.faultFloor *= keep;
        out.sculpt.sinkholeFloor *= keep;
    }
    return out;
}

} // namespace terra_reshape::worldgen
