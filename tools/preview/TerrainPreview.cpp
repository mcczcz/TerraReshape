#include "Config/ConfigSerialization.h"
#include "Core/Noise/Noise.h"
#include "WorldGen/Overworld/Hydrology.h"
#include "WorldGen/Overworld/MacroTerrain.h"
#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <vector>

// 离线目标只提供种子。游戏目标从基岩版读取这两项输入。
struct OverworldNoises3d {
    uint64_t seed;
};

namespace terra_reshape::worldgen {

float vanillaOffsetAt(OverworldNoises3d const& input, int x, int z) noexcept {
    float const continent = noise::fbm2D(x / 3500.0, z / 3500.0, noise::deriveSeed(input.seed, 1), 3);
    float const hills = noise::fbm2D(x / 550.0, z / 550.0, noise::deriveSeed(input.seed, 2), 3);
    return -0.34f + 0.60f * continent + 0.15f * hills;
}

ProvinceClimate sampleProvinceClimate(OverworldNoises3d const& input, uint64_t seed, double x, double z) noexcept {
    float const temperature = noise::fbm2D(x / 2400.0, z / 2400.0, noise::deriveSeed(seed, 3), 2);
    float const humidity = noise::fbm2D(x / 1600.0, z / 1600.0, noise::deriveSeed(seed, 4), 2);
    float const wet = noise::smoothstep(-0.12f, 0.32f, humidity);
    return {noise::smoothstep(-0.05f, 0.35f, temperature) * (1.0f - wet),
            1.0f - noise::smoothstep(-0.35f, 0.05f, temperature), wet,
            noise::smoothstep(-0.12f, 0.32f, noise::perlin2D(x / 2400.0, z / 2400.0, noise::deriveSeed(seed, 5))),
            1.0f - noise::smoothstep(-0.56f, -0.49f, vanillaOffsetAt(input, static_cast<int>(x), static_cast<int>(z)))};
}

PlainBiome nativePlainAt(OverworldNoises3d const& input, int x, int z, uint64_t seed) noexcept {
    // 离线预览没有 BDS 群系源，只近似低地分布。游戏生成时直接读取原版群系 ID。
    auto const offset = vanillaOffsetAt(input, x, z);
    if (offset < -0.46f || offset > -0.20f) return PlainBiome::None;
    auto const climate = sampleProvinceClimate(input, seed, x, z);
    if (climate.inlandRelief > 0.55f || climate.wet > 0.70f || climate.hotDry > 0.70f) return PlainBiome::None;
    return climate.cold > 0.70f ? PlainBiome::Snow : PlainBiome::Grass;
}

} // namespace terra_reshape::worldgen

namespace {

using namespace terra_reshape;
namespace fs = std::filesystem;

struct Sample {
    float height;
    float bare;
    float scrub;
    float talus;
    bool reshapedInland;
};

struct Color {
    float r, g, b;
};

Color mix(Color a, Color b, float weight) {
    float const t = noise::clamp01(weight);
    return {noise::lerp(a.r, b.r, t), noise::lerp(a.g, b.g, t), noise::lerp(a.b, b.b, t)};
}

uint32_t pixel(Color color, float light = 1.0f) {
    auto const channel = [light](float v) { return static_cast<uint32_t>(std::clamp(v * light, 0.0f, 255.0f)); };
    return 0xff000000u | (channel(color.r) << 16) | (channel(color.g) << 8) | channel(color.b);
}

Color elevationColor(float height) {
    if (height < 63.0f) return mix({53, 98, 132}, {125, 179, 188}, (height - 20.0f) / 43.0f);
    if (height < 110.0f) return mix({146, 177, 136}, {194, 188, 144}, (height - 63.0f) / 47.0f);
    return mix({194, 188, 144}, {235, 228, 216}, (height - 110.0f) / 110.0f);
}

void savePng(fs::path const& path, int size, std::vector<uint32_t>& pixels) {
    // Windows GDI+ 内置 PNG 编码器。
    constexpr CLSID png = {0x557cf406, 0x1a04, 0x11d3, {0x9a, 0x73, 0x00, 0x00, 0xf8, 0x1e, 0xf3, 0x2e}};
    Gdiplus::Bitmap image(size, size, size * 4, PixelFormat32bppRGB, reinterpret_cast<BYTE*>(pixels.data()));
    if (image.Save(path.c_str(), &png) != Gdiplus::Ok) throw std::runtime_error("Cannot write PNG");
}

void render(std::shared_ptr<Config const> const& config, fs::path const& output, uint64_t seed, int cx, int cz, int size, int step) {
    OverworldNoises3d const inputs{seed};
    std::vector<Sample> samples(size * size);
    int inland = 0, plains = 0;
    constexpr std::array gateNames{"inlandMask", "reliefGate", "nonVanilla", "presence", "profileStrength", "targetBlend",
                                   "viewCoverage", "summitAnchor", "canyonKeep", "coastKeep", "lakeKeep", "riverCenterKeep"};
    std::array<double, gateNames.size()> sums{}, landSums{};
    int landCount = 0;
    for (int row = 0; row < size; ++row) {
        for (int col = 0; col < size; ++col) {
            int const x = cx + (col - size / 2) * step;
            int const z = cz + (row - size / 2) * step;
            float const base = worldgen::vanillaOffsetAt(inputs, x, z);
            auto const macro = worldgen::evaluateOverworldMacro(config, x, z, seed, base, 448.0f, 0.0f, &inputs);
            worldgen::LandformSurfaceProbe surface{};
            if (config->decoration.enabled) surface = worldgen::probeLandformSurface(*config, x, z, seed, base, &inputs);
            if (macro.reliefGate >= 0.99f) {
                ++inland;
                plains += worldgen::dominantLandform(macro.landforms) == worldgen::Landform::Vanilla;
            }
            bool const land = macro.inlandMask > 0 && worldgen::dominantLandform(macro.landforms) != worldgen::Landform::Vanilla;
            landCount += land;
            auto const& g = macro.gates;
            std::array const gates{macro.inlandMask, macro.reliefGate, g.nonVanilla, g.presence, g.profile, g.blend,
                                   g.view, g.summit, g.canyonKeep, g.coastKeep, g.lakeKeep, g.riverKeep};
            for (size_t i = 0; i < gates.size(); ++i) {
                sums[i] += gates[i];
                if (land) landSums[i] += gates[i];
            }
            samples[row * size + col] = {128.0f * (1.0f + macro.reshapedOffset), surface.bare, surface.scrub, surface.talus, land};
        }
    }

    std::vector<uint32_t> terrain(size * size), cover(size * size);
    constexpr std::array thresholds{0.1f, 0.3f, 0.6f, 1.0f, 2.0f};
    std::array<int, thresholds.size() + 1> slopeCounts{};
    for (int z = 0; z < size; ++z) {
        for (int x = 0; x < size; ++x) {
            int const left = std::max(0, x - 1), right = std::min(size - 1, x + 1);
            int const top = std::max(0, z - 1), bottom = std::min(size - 1, z + 1);
            int const i = z * size + x;
            auto const& p = samples[i];
            float const dx = (samples[z * size + right].height - samples[z * size + left].height) / ((right - left) * step);
            float const dz = (samples[bottom * size + x].height - samples[top * size + x].height) / ((bottom - top) * step);
            float const slope = std::hypot(dx, dz);
            ++slopeCounts[std::upper_bound(thresholds.begin(), thresholds.end(), slope) - thresholds.begin()];
            float const sun = (0.55f * dx + 0.55f * dz + 0.63f) / std::sqrt(1.0f + dx * dx + dz * dz);
            terrain[i] = pixel(elevationColor(p.height), 0.62f + 0.60f * std::max(0.0f, sun));
            Color color = mix({115, 119, 117}, {54, 151, 74}, p.scrub);
            color = mix(color, {227, 195, 135}, p.bare);
            cover[i] = pixel(mix(color, {187, 78, 43}, p.talus));
        }
    }
    fs::create_directories(output);
    savePng(output / "terrain.png", size, terrain);
    savePng(output / "surface.png", size, cover);
    // 仅检查完整圆盘。中心每约 32 格抽一个，邻点使用全部已导出的像素。
    int checks = 0, hits = 0;
    int const radius = 160 / step, stride = std::max(1, 32 / step);
    int const margin = (160 + step - 1) / step;
    for (int z = margin; z < size - margin; z += stride) for (int x = margin; x < size - margin; x += stride) {
        auto const& center = samples[z * size + x];
        if (!center.reshapedInland) continue;
        ++checks;
        bool hit = false;
        for (int dz = -radius; dz <= radius && !hit; ++dz) {
            int const rx = static_cast<int>(std::sqrt(160 * 160 - dz * dz * step * step)) / step;
            for (int dx = -rx; dx <= rx; ++dx) {
                if (std::abs(samples[(z + dz) * size + x + dx].height - center.height) >= 40) { hit = true; break; }
            }
        }
        hits += hit;
    }
    using Json = nlohmann::ordered_json;
    Json stats{{"seed", seed}, {"center", {cx, cz}}, {"step", step}, {"samples", samples.size()},
               {"nonVanillaInlandSamples", landCount}, {"relief160", {{"tested", checks}, {"passed", hits},
                   {"passPercent", checks ? Json(100.0 * hits / checks) : Json(nullptr)}}}};
    for (size_t i = 0; i < gateNames.size(); ++i) {
        stats["meanGates"]["all"][gateNames[i]] = sums[i] / samples.size();
        stats["meanGates"]["nonVanillaInland"][gateNames[i]] = landCount ? Json(landSums[i] / landCount) : Json(nullptr);
    }
    auto const extrema = std::minmax_element(samples.begin(), samples.end(),
        [](auto const& a, auto const& b) { return a.height < b.height; });
    stats["heightY"] = {{"min", extrema.first->height}, {"max", extrema.second->height}};
    std::ofstream report(output / "stats.json");
    if (!(report << stats.dump(2) << '\n')) throw std::runtime_error("Cannot write stats.json");
    std::cout << stats.dump(2) << '\n';
    constexpr std::array labels{"[0, 0.1)", "[0.1, 0.3)", "[0.3, 0.6)", "[0.6, 1.0)", "[1.0, 2.0)", "[2.0, inf)"};
    std::cout << "Surface slope (blocks per block)\n";
    for (size_t i = 0; i < slopeCounts.size(); ++i) {
        double const share = static_cast<double>(slopeCounts[i]) / samples.size();
        std::cout << labels[i] << "  " << std::string(static_cast<size_t>(std::lround(50 * share)), '#')
                  << "  " << slopeCounts[i] << " (" << 100 * share << "%)\n";
    }
    if (inland) std::cout << "Vanilla-dominant inland samples: " << plains << "/" << inland
                          << " (" << 100.0 * plains / inland << "%)\n";
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc != 8) {
        std::cerr << "Usage: terrain-preview CONFIG OUTPUT SEED CENTER_X CENTER_Z SIZE STEP\n";
        return 1;
    }
    Gdiplus::GdiplusStartupInput startup;
    ULONG_PTR token{};
    if (Gdiplus::GdiplusStartup(&token, &startup, nullptr) != Gdiplus::Ok) return 1;
    int result = 0;
    try {
        std::ifstream input{fs::path(argv[1])};
        if (!input) throw std::runtime_error("Cannot open config");
        auto const json = nlohmann::json::parse(input, nullptr, true, true);
        if (!json.is_object()) throw std::runtime_error("Expected a JSONC config object");
        int const size = std::stoi(argv[6]), step = std::stoi(argv[7]);
        int const cx = std::stoi(argv[4]), cz = std::stoi(argv[5]);
        if (size < 2 || size > 2048 || step < 1 || step > 128
            || cx < -30000000 || cx > 30000000 || cz < -30000000 || cz > 30000000)
            throw std::runtime_error("Preview dimensions or coordinates out of range");
        render(std::make_shared<Config const>(json.get<Config>()), argv[2],
               static_cast<uint64_t>(std::stoll(argv[3])), cx, cz, size, step);
    } catch (std::exception const& error) {
        std::cerr << error.what() << '\n';
        result = 1;
    }
    Gdiplus::GdiplusShutdown(token);
    return result;
}
