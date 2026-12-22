#include "WorldGen/Overworld/LandformShapes.h"

#include "WorldGen/Overworld/FeatureOutline.h"
#include <algorithm>
#include <cmath>

namespace terra_reshape::worldgen {

using namespace landform;

namespace {

[[nodiscard]] Subform pickSubform(
    Landform kind, SoftCell const& sub, std::optional<ProvinceClimate> const& climate, uint64_t worldSeed, double scale
) noexcept {
    float const roll = unit(sub.hash, 0xD10u);
    float const moraineChance = climate ? 0.65f * climate->cold : 0.30f;
    switch (kind) {
    case Landform::Karst:
        if (roll < (climate ? 0.24f + 0.24f * climate->wet : 0.24f)) return Subform::Sinkholes;
        break;
    case Landform::Alpine:
        if (unit(sub.hash, 0xB1u) < 0.12f) return roll < moraineChance ? Subform::Moraine : Subform::Ordinary;
        if (roll < (climate ? 0.60f * climate->cold : 0.20f)) return Subform::GlacialValley;
        break;
    case Landform::Plateau:
        if (roll < 0.05f) return Subform::Tepui;
        if (climate) {
            if (roll < 0.05f + 0.75f * climate->hotDry) return Subform::Badlands;
        } else if (roll < 0.45f && aridityAt(sub.px * scale, sub.pz * scale, worldSeed) >= 0.70f) {
            return Subform::Badlands;
        }
        break;
    case Landform::Hills:
        if (unit(sub.hash, 0xB1u) < 0.12f && roll < moraineChance) return Subform::Moraine;
        break;
    case Landform::Basin:
        if (roll < moraineChance) return Subform::Moraine;
        break;
    default:
        break;
    }
    return Subform::Ordinary;
}

// 共享抖动格点。天坑壁陡、底平，冰碛洼地间距更小、岸坡更缓。
[[nodiscard]] LandformShape shapePits(
    LandformTraits const& t, double x, double z, LandformConfig const& cfg, bool moraine
) noexcept {
    double const spacing = t.scale * (moraine ? 64.0 : 1.3 * std::clamp(cfg.karstSpacing, 32, 200));
    double const gx = x / spacing, gz = z / spacing;
    auto const cx = static_cast<int32_t>(std::floor(gx)), cz = static_cast<int32_t>(std::floor(gz));
    uint64_t const seed = salt(t.seed, moraine ? 0xD101u : 0xD102u);
    float depth = 0.0f, floorMask = 0.0f;
    for (int dx = -1; dx <= 1; ++dx) {
        for (int dz = -1; dz <= 1; ++dz) {
            uint32_t const h = noise::cellHash2D(cx + dx, cz + dz, seed);
            double const px = cx + dx + 0.2 + 0.6 * unit(h, 1u);
            double const pz = cz + dz + 0.2 + 0.6 * unit(h, 2u);
            float const radius = 0.23f + 0.22f * unit(h, 3u);
            float const d = outlineDistance(
                gx - px, gz - pz, radius * (moraine ? 1.30 : 1.10), radius * (moraine ? 0.74 : 0.90),
                h, moraine ? 0.31f : 0.46f
            );
            float const pit = 1.0f - noise::smootherstep(moraine ? 0.25f : 0.69f, 1.0f, d);
            depth = std::max(depth, pit * (0.65f + 0.35f * unit(h, 4u)));
            floorMask = std::max(floorMask, pit);
        }
    }
    LandformShape shape{};
    if (moraine) {
        shape = shapeBasin(t, x, z, cfg);
        shape.offsetDelta -= cfg.basinDepth * t.amplitude * 1.45f * depth;
    } else {
        shape.offsetDelta = -cfg.karstHeight * t.amplitude * depth;
        shape.sinkholeFloor = floorMask;
    }
    shape.flatten = std::max(shape.flatten, floorMask);
    return shape;
}

[[nodiscard]] LandformShape shapeGlacialValley(
    LandformTraits const& t, Uv local, LandformConfig const& cfg, LandformShape shape
) noexcept {
    double const u = local.u / t.scale, v = local.v / t.scale;
    // 谷头位于子区中心，向负 v 收成半圆冰斗，向正 v 延伸为宽底 U 谷。
    double const bend = noise::fbm2D(u / 440.0, v / 620.0, salt(t.seed, 0xD103u), 3);
    float const width = 100.0f + 62.0f * noise::smoothstep(0, 185, static_cast<float>(v));
    float const cross = static_cast<float>(std::abs((u + 85.0 * bend) / width));
    float const d = static_cast<float>(std::hypot(cross, std::min(0.0, v) / 112.0));
    float const valley = 1.0f - noise::smootherstep(0.38f, 1.05f, d);
    float const descent = noise::smoothstep(0.0f, 300.0f, static_cast<float>(v));
    float const amp = cfg.alpineHeight * t.amplitude;
    float const floor = std::min(shape.offsetDelta * 0.68f, amp * (0.44f - 0.20f * descent));
    float const levee = (1.0f - noise::smoothstep(0.035f, 0.19f, std::abs(d - 0.64f)))
                      * noise::smoothstep(-60.0f, 40.0f, static_cast<float>(v));
    shape.offsetDelta = noise::lerp(shape.offsetDelta, floor, valley) + amp * 0.075f * levee;
    shape.landmark *= 1.0f - valley;
    shape.rugged *= 1.0f - valley;
    shape.jagSignal *= 1.0f - valley;
    shape.flatten = noise::lerp(shape.flatten, 1.0f, valley);
    float const along = static_cast<float>(v);
    float const tongueEnd = 99.0f - 45.0f * cross * cross;
    float const outlet = along - tongueEnd;
    float const arc = (1.0f - noise::smoothstep(4.0f, 18.0f, std::abs(outlet)))
                    * (1.0f - noise::smoothstep(0.68f, 0.98f, cross));
    float const run = noise::smoothstep(-6.0f, 108.0f, outlet);
    float const spread = 0.18f + 0.72f * run;
    float const fan = noise::smoothstep(-12.0f, 8.0f, outlet) * (1.0f - noise::smoothstep(96.0f, 166.0f, outlet))
                    * (1.0f - noise::smoothstep(0.65f * spread, spread, cross));
    float const split = static_cast<float>(std::abs(std::sin(outlet / 32.0))) * spread * 0.54f;
    float const branch = 1.0f - noise::smoothstep(0.035f, 0.125f, std::abs(cross - split));
    shape.deposits.fan = fan;
    shape.deposits.braid = fan * branch;
    shape.moraine = std::max(levee, arc);
    shape.offsetDelta += amp * (0.085f * arc * noise::smoothstep(0.05f, 0.16f, cross)
                              + fan * (0.055f * (1.0f - run) - 0.037f * branch));
    shape.glacier = (1.0f - noise::smootherstep(0.28f, 0.63f, d)) * (1.0f - noise::smoothstep(-28.0f, 0.0f, outlet));
    if (shape.glacier > 0) {
        auto const ice = noise::worley2D(u / 63.0 + bend, v / 27.0, salt(t.seed, 0xD109u));
        float const crack = (1 - noise::smoothstep(0.02f, 0.20f, ice.edge())) * shape.glacier;
        shape.offsetDelta -= 0.045f * amp * crack;
        shape.crevasse = crack;
    }
    return shape;
}

[[nodiscard]] LandformShape shapeTepui(LandformTraits const& t, Uv local, uint32_t h) noexcept {
    double const edge = 1.0 + 0.10 * noise::fbm2D(local.u / 95.0, local.v / 95.0, salt(t.seed, 0xD104u), 2);
    float const r = static_cast<float>(std::hypot(local.u / 148.0, local.v / 112.0) / (edge * t.scale));
    float const top = 1.0f - noise::smootherstep(0.94f, 1.0f, r);
    LandformShape shape{};
    shape.offsetDelta = top * noise::lerp(80.0f, 120.0f, unit(h, 6u)) / 128.0f;
    shape.landmark = top;
    shape.flatten = top;
    shape.rugged = 4.0f * top * (1.0f - top);
    shape.tepuiRim = 1.0f - noise::smoothstep(0.035f, 0.18f, std::abs(r - 0.97f));
    return shape;
}

[[nodiscard]] LandformShape shapeBadlands(
    LandformTraits const& t, double x, double z, float horizontalScale, LandformConfig const& cfg
) noexcept {
    LandformShape shape = shapePlateau(t, x, z, cfg);
    double const scale = 230.0 * t.scale;
    float const main = 1.0f - noise::ridged2D(x / scale, z / scale, salt(t.seed, 0xD105u), 2);
    if (main >= 0.75f) return shape;

    // 从侵蚀前的台地高度估计坡度，每个差分跨越约 8 个世界方块。
    double const step = 8.0 / horizontalScale;
    float const dx = shapePlateau(t, x + step, z, cfg).offsetDelta - shape.offsetDelta;
    float const dz = shapePlateau(t, x, z + step, cfg).offsetDelta - shape.offsetDelta;
    float const slope = noise::smoothstep(0.08f, 0.8f, std::hypot(dx, dz) * (128.0f / 8.0f));
    float const branch = 1.0f - noise::ridged2D(x / (scale * 0.38), z / (scale * 0.38), salt(t.seed, 0xD106u), 3);
    float const channel = 1.0f - noise::smootherstep(0.04f, 0.30f, main);
    float const tributary = (1.0f - noise::smootherstep(0.40f, 0.75f, main))
                          * (1.0f - noise::smootherstep(0.06f, noise::lerp(0.20f, 0.38f, slope), branch));
    float const branchDepth = noise::lerp(0.35f, 0.90f, slope);
    float const cut = std::max(channel, branchDepth * tributary);
    shape.landmark *= 1.0f - cut;
    shape.offsetDelta -= cfg.plateauHeight * t.amplitude * cut;
    shape.gullyWall = 4.0f * std::max(channel * (1.0f - channel), branchDepth * tributary * (1.0f - tributary));
    return shape;
}

[[nodiscard]] LandformShape shapeRift(
    LandformCell const& cell, LandformTraits const& t, double x, double z, float presence, LandformConfig const& cfg
) noexcept {
    auto const [u, v] = rotate(cell.localX, cell.localZ, t.angle);
    float const width = 100.0f * t.scale;
    float const bend = 0.4f * width * noise::perlin2D(v / 510.0, 0.0, salt(t.seed, 0xD107u));
    float const side = static_cast<float>((u + bend) / width);
    float const fault = noise::perlin2D(v / (width * 3.2), side < 0.0f ? 3.7 : 8.3, salt(t.seed, 0xD10Au));
    float const r = std::abs(side) / (1.0f + 0.24f * fault);
    float const inner = noise::smootherstep(0.60f, 0.82f, r);
    float const outer = noise::smootherstep(1.02f, 1.28f, r);
    float const shoulder = 1.0f - noise::smootherstep(1.36f, 2.50f, r);
    float const floor = 1.0f - inner;
    LandformShape shape{};
    shape.offsetDelta = presence * t.amplitude * shoulder
                      * (-0.27f + 0.15f * inner + (0.22f + 0.08f * fault) * outer);
    shape.flatten = presence * floor;
    shape.rugged = presence * 4.0f * (inner * (1.0f - inner) + outer * (1.0f - outer));
    if (shoulder > 0) {
        auto const faults = noise::worley2D(u / (1.3 * width) + bend / width, v / (3.4 * width), salt(t.seed, 0xD10Bu));
        float const branch = shoulder * (1 - noise::smoothstep(0.02f, 0.19f, faults.edge()));
        shape.offsetDelta -= presence * t.amplitude * 0.10f * branch;
        shape.rugged = std::max(shape.rugged, presence * branch);
    }
    if (floor > 0.0f) {
        float const w = presence * floor;
        float const vent = noise::perlin2D(x / 46.0, z / 46.0, salt(t.seed, 0xD157));
        shape.deposits.spring = w * noise::smoothstep(0.32f, 0.55f, vent);
        shape.offsetDelta -= 0.026f * shape.deposits.spring;
        SoftVoronoi const sub = sampleSoftVoronoi(x, z, salt(t.seed, 0x5A8E), 450.0, 120.0);
        float basinWeight = 0.0f;
        for (size_t i = 0; i < sub.count; ++i) {
            if (unit(sub.cells[i].hash, 0xD108u) < 0.40f) basinWeight += sub.cells[i].weight;
        }
        if (basinWeight > 0.0f) shape.offsetDelta += w * basinWeight * shapeBasin(t, x, z, cfg).offsetDelta;
    }
    return shape;
}

LandformShape evaluateBaseLandform(
    LandformCell const&   cell,
    LandformTraits        traits,
    double                worldX,
    double                worldZ,
    float                 presence,
    uint64_t              worldSeed,
    float                 horizontalScale,
    LandformConfig const& cfg,
    OverworldNoises3d const* noises
) noexcept {
    Landform const kind = cell.kind;
    double const wx = cell.onBelt ? cell.localX : worldX;
    double const wz = cell.onBelt ? cell.localZ : worldZ;
    if (kind == Landform::Rift) {
        return shapeRift(cell, traits, wx, wz, presence, cfg);
    }
    if (kind == Landform::Volcano) {
        return evaluateVariant(kind, traits, wx, wz, presence, horizontalScale, cfg);
    }

    uint64_t const subSeed = salt(traits.seed, 0x5A8E);
    SoftVoronoi const subregions = sampleSoftVoronoi(worldX, worldZ, subSeed, 450.0, 120.0);
    uint32_t const variantCount = (kind == Landform::Alpine || kind == Landform::Hills) ? 3u : 2u;
    std::array<float, 3> variantWeights{};
    float companionWeight = 0.0f;
    float canyonWeight = 0.0f;
    float badlandsWeight = 0.0f;
    float dominantWeight = -1.0f;
    LandformShape out{};
    for (size_t i = 0; i < subregions.count; ++i) {
        SoftCell const& sub = subregions.cells[i];
        float const weight = sub.weight * presence;
        uint32_t const variant = (traits.variant + noise::rehash(sub.hash, 0xB2u)) % variantCount;
        auto climate = traits.climate;
        if (cell.onBelt && noises && (kind == Landform::Alpine || kind == Landform::Basin)) {
            climate = sampleProvinceClimate(*noises, worldSeed, sub.px * horizontalScale, sub.pz * horizontalScale);
        }
        Subform const form = pickSubform(kind, sub, climate, worldSeed, horizontalScale);
        if (weight > dominantWeight) {
            dominantWeight = weight;
            out.subform = form;
            out.variant = variant;
        }
        if (form != Subform::Ordinary) {
            LandformShape shape{};
            switch (form) {
            case Subform::Sinkholes:
            case Subform::Moraine:
                shape = shapePits(traits, wx, wz, cfg, form == Subform::Moraine);
                break;
            case Subform::GlacialValley:
            case Subform::Tepui: {
                Uv const local = rotate(subregions.x - sub.px, subregions.z - sub.pz, traits.angle);
                if (form == Subform::Tepui) {
                    shape = shapeTepui(traits, local, sub.hash);
                    out.tepuiTop += weight * shape.landmark;
                } else {
                    auto alpine = traits;
                    alpine.variant = variant;
                    auto base = evaluateVariant(kind, alpine, wx, wz, 1.0f, horizontalScale, cfg);
                    shape = shapeGlacialValley(alpine, local, cfg, base);
                }
                break;
            }
            case Subform::Badlands:
                badlandsWeight += weight;
                continue;
            case Subform::Ordinary:
                break;
            }
            out.landmark += weight * shape.landmark;
            out.offsetDelta += weight * shape.offsetDelta;
            out.flatten += weight * shape.flatten;
            out.rugged += weight * shape.rugged;
            out.jagSignal += weight * shape.jagSignal;
            out.glacier += weight * shape.glacier;
            out.crevasse += weight * shape.crevasse;
            out.sinkholeFloor += weight * shape.sinkholeFloor;
            out.tepuiRim += weight * shape.tepuiRim;
            out.moraine += weight * shape.moraine;
            out.deposits.add(shape.deposits, weight);
            if (form == Subform::Moraine) out.moraine += weight;
            continue;
        }
        if (unit(sub.hash, 0xB1u) < 0.12f) {
            if (kind == Landform::Alpine || kind == Landform::Hills) {
                companionWeight += weight;
                continue;
            }
            if (kind == Landform::Plateau) {
                canyonWeight += weight;
            }
        }
        // 汇总同一变体的子区，避免对同一形状反复求值。
        variantWeights[variant] += weight;
    }

    if (badlandsWeight > 0.0f) {
        auto const shape = shapeBadlands(traits, wx, wz, horizontalScale, cfg);
        out.landmark += badlandsWeight * shape.landmark;
        out.offsetDelta += badlandsWeight * shape.offsetDelta;
        out.flatten += badlandsWeight * shape.flatten;
        out.rugged += badlandsWeight * shape.rugged;
        out.badlands = badlandsWeight;
        out.gullyWall = badlandsWeight * shape.gullyWall;
    }
    auto const blend = [&out, kind](LandformShape const& shape) {
        out.deposits.add(shape.deposits, 1.0f);
        out.offsetDelta += shape.offsetDelta;
        out.landmark += shape.landmark;
        if (kind == Landform::Karst || kind == Landform::Butte) out.featureDelta += shape.featureDelta;
        else out.featureDelta = std::max(out.featureDelta, shape.featureDelta);
        out.rugged      += shape.rugged;
        out.flatten     += shape.flatten;
        out.jagSignal   += shape.jagSignal;
        out.talus       += shape.talus;
        out.foldDip     += shape.foldDip;
    };
    for (uint32_t variant = 0; variant < variantCount; ++variant) {
        if (variantWeights[variant] > 0.0f) {
            traits.variant = variant;
            blend(evaluateVariant(kind, traits, wx, wz, variantWeights[variant], horizontalScale, cfg));
        }
    }
    if (companionWeight > 0.0f) {
        traits.variant = 1u;
        if (kind == Landform::Alpine) {
            traits.scale *= 0.55f;
            auto valley = evaluateVariant(Landform::Basin, traits, wx, wz, companionWeight, horizontalScale, cfg);
            valley.landmark = 0.0f; // 伴生盆底不是高山主脊。
            blend(valley);
        } else {
            blend(evaluateVariant(Landform::Butte, traits, wx, wz, companionWeight, horizontalScale, cfg));
        }
    }
    if (canyonWeight > 0.0f) {
        float const field = std::abs(noise::fbm2D(wx / 380.0, wz / 380.0, salt(subSeed, 0xB3), 2));
        out.canyon = canyonWeight * (1.0f - noise::smootherstep(0.02f, 0.14f, field));
    }
    return out;
}

} // namespace

LandformShape evaluateLandform(
    LandformCell const& cell, double wx, double wz, float presence, uint64_t worldSeed,
    float horizontalScale, LandformConfig const& cfg, OverworldNoises3d const* noises
) noexcept {
    if (cell.kind == Landform::Vanilla || presence <= 0.0f) return {};
    auto traits = cell.traits;
    float const ampNoise = noise::fbm2D(wx / 700.0, wz / 700.0, salt(traits.seed, 0xA3), 2);
    traits.amplitude *= noise::lerp(0.55f, 1.35f, 0.5f + 0.5f * ampNoise);
    auto shape = evaluateBaseLandform(cell, traits, wx, wz, presence, worldSeed, horizontalScale, cfg, noises);

    // 仅保留宽、中尺度底纹。顺坡冲沟在各分区混合后的实际坡面上生成。
    double const scale = std::max(256.0 * traits.scale, 192.0 / horizontalScale);
    double const x = wx / scale, z = wz / scale;
    float const rough = std::min(shape.rugged, presence);
    float const broad = noise::perlin2D(x, z, salt(traits.seed, 0xA41u));
    float const mid = noise::perlin2D(x * 4.0, z * 4.0, salt(traits.seed, 0xA42u));
    // 取连续面内部，保留崖缘、盆缘、冰碛垄、孤峰和裂谷支断层。
    float const flat = noise::clamp01(shape.flatten / presence);
    float const gentle = 1 - noise::smoothstep(0.12f, 0.42f, rough / presence);
    switch (cell.kind) {
    case Landform::Hills: {
        float const wet = traits.climate ? traits.climate->wet : 0.5f;
        shape.levelGround = noise::smootherstep(0.07f, 0.40f, -broad + 0.15f * wet)
                          * (1 - noise::smoothstep(0, 0.05f, shape.featureDelta / presence))
                          * (1 - noise::clamp01(shape.moraine / presence));
        break;
    }
    case Landform::Plateau:
        shape.levelGround = noise::smootherstep(0.76f, 0.99f, shape.landmark / presence)
                          * (1 - noise::clamp01((shape.badlands + shape.canyon) / presence));
        break;
    case Landform::Alpine:
        shape.levelGround = noise::smoothstep(0.42f, 0.94f, flat)
                          * (1 - noise::clamp01((shape.glacier + shape.moraine) / presence));
        break;
    case Landform::Basin:
        shape.levelGround = cell.onBelt ? 1.0f : noise::smoothstep(0.16f, 0.48f, flat);
        break;
    case Landform::Karst:
        shape.levelGround = noise::smoothstep(0.04f, 0.34f, flat) * (1 - noise::clamp01(shape.sinkholeFloor / presence));
        break;
    case Landform::Rift: shape.levelGround = flat; break;
    default: break;
    }
    shape.levelGround *= gentle * std::min(1.0f, presence / cell.weight);
    float const relief = (1 - flat) * (1 - shape.levelGround);
    float const detail = presence * cell.detailGain * (2.5f * broad + 1.5f * mid);
    shape.offsetDelta += detail * relief * traits.amplitude / 128.0f;

    // 同一片中尺度噪声将坡脚打散为落石带，也让较平缓处的草丛聚成斑块。
    float const patch = noise::smoothstep(-0.28f, 0.28f, mid);
    shape.talus *= 0.3f + 0.7f * patch;
    shape.bare = std::min(presence, std::max(shape.talus, patch * (0.80f * presence + 0.20f * rough)));
    shape.scrub = (presence - shape.bare) * (1.0f - patch);
    return shape;
}

LandformShape transitionLandform(LandformSample const& sample, LandformConfig const& cfg) noexcept {
    LandformShape out{};
    out.deposits.fan = sample.foothillFan;
    out.offsetDelta = cfg.hillsAmplitude * 0.45f * sample.foothillFan;
    out.flatten = 0.85f * sample.foothillFan;
    out.talus = 0.32f * sample.foothillFan;
    out.moraine = sample.foothillMoraine;
    for (size_t i = 0; i < sample.count; ++i) {
        auto const& high = sample.cells[i];
        if (high.onBelt || high.weight <= 0) continue;
        bool const plateau = high.kind == Landform::Plateau;
        if (!plateau && high.kind != Landform::Alpine && high.kind != Landform::Folded) continue;
        for (size_t j = 0; j < sample.count; ++j) {
            auto const& low = sample.cells[j];
            if (low.onBelt || low.traits.seed == high.traits.seed) continue;
            // 平原扩展转走的权重仍按各自的低地中心塑形，跳过汇总用的虚拟格子。
            if (low.kind == Landform::Vanilla && low.plainTransfer > 0) continue;
            bool const lowland = low.kind == Landform::Vanilla || low.kind == Landform::Basin || low.kind == Landform::Hills;
            if (!lowland && !(plateau && (low.kind == Landform::Karst || low.kind == Landform::Butte))) continue;
            float const edge = 4.0f * high.weight * (low.weight + low.plainTransfer);
            if (edge <= 0.0001f) continue;
            double const dx = high.localX - low.localX, dz = high.localZ - low.localZ;
            double const length = std::hypot(dx, dz);
            double const along = (high.localX * dx + high.localZ * dz) / length - length * 0.5;
            double const across = (high.localZ * dx - high.localX * dz) / length;
            auto const seed = salt(high.traits.seed, low.traits.seed);
            float const run = noise::smoothstep(-0.40f, 0.65f, static_cast<float>(along) / std::max(16, cfg.blendWidth));
            double const slots = across / (230.0 * high.traits.scale)
                               + 0.52 * noise::perlin2D(across / 410.0, along / 300.0, seed);
            float const distance = static_cast<float>(std::abs(slots - std::round(slots)));
            if (plateau && low.kind == Landform::Karst) {
                // 台地崖脚被溶沟分割为低矮的石灰岩台阶。
                float const bench = noise::smoothstep(0.06f, 0.18f, distance) * (1.0f - run);
                out.offsetDelta += edge * cfg.plateauHeight * (0.25f * bench - 0.12f * (1.0f - bench));
                continue;
            }
            if (plateau) {
                // 干旱台缘沿沟间分水线残留方山，向荒漠一侧逐渐蚀成窄石柱。
                float const dry = low.traits.climate ? low.traits.climate->hotDry : aridityAt(low.localX, low.localZ, seed);
                float const apron = edge * noise::smoothstep(0.18f, 0.75f, dry);
                if (apron <= 0) continue;
                float const erosion = noise::perlin2D(across / 125, along / 85, salt(seed, 0xD201));
                float const remnant = noise::smoothstep(-0.10f, 0.20f, erosion);
                float const radius = noise::lerp(0.22f, 0.052f, run);
                float const pillar = 1 - noise::smootherstep(radius * 0.52f, radius, 0.5f - distance);
                float const wash = 1 - noise::smoothstep(0.025f, 0.13f, distance);
                out.offsetDelta += apron * cfg.plateauHeight * (0.92f * pillar * remnant - 0.14f * wash);
                out.talus += apron * remnant * 4 * pillar * (1 - pillar);
                out.deposits.wash += apron * wash;
                out.canyon += apron * wash * 0.32f * (1 - run);
                out.badlands += apron;
                continue;
            }
            float const width = noise::lerp(0.08f, 0.47f, run);
            float const fan = edge * (1.0f - noise::smoothstep(0.32f * width, width, distance));
            float const height = high.kind == Landform::Alpine ? cfg.alpineHeight : cfg.foldedHeight;
            // 支脊向低处变矮，谷口向外展宽。冲积扇两侧留下碎石和寒区冰碛。
            float const spur = edge * (1 - run) * noise::smoothstep(0.12f, 0.39f, distance);
            float const cold = high.traits.climate ? high.traits.climate->cold : 0.0f;
            out.offsetDelta += height * (0.13f * spur + fan * (0.13f - 0.11f * run));
            out.talus += 0.68f * spur + 0.30f * fan * (1 - run);
            out.moraine += cold * fan * noise::smoothstep(0.12f, 0.52f, distance / width);
            out.flatten += fan * (0.35f + 0.55f * run);
            out.deposits.fan += fan;
        }
    }
    return out;
}

} // namespace terra_reshape::worldgen
