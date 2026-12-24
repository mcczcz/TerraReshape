#include "Config/ConfigSerialization.h"
#include "Config/ConfigValidation.h"
#include "Core/Noise/Noise.h"
#include "PreviewMap.h"
#include "Report.h"
#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <numeric>
#include <vector>

namespace {
using namespace preview;
using namespace terra_reshape::worldgen;
namespace fs = std::filesystem;
using Json = nlohmann::ordered_json;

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


Color elevationColor(int height) {
    if (height < 63) return mix({20,55,95},{95,177,190}, (height+24)/87.0f);
    if (height < 100) return mix({105,154,102},{176,189,119}, (height-63)/37.0f);
    if (height < 160) return mix({176,189,119},{174,138,105}, (height-100)/60.0f);
    return mix({174,138,105},{249,247,240}, (height-160)/75.0f);
}

void savePng(fs::path const& path, int width, int height, std::vector<uint32_t>& pixels) {
    constexpr CLSID png = {0x557cf406, 0x1a04, 0x11d3, {0x9a, 0x73, 0x00, 0x00, 0xf8, 0x1e, 0xf3, 0x2e}};
    Gdiplus::Bitmap image(width, height, width*4, PixelFormat32bppRGB, reinterpret_cast<BYTE*>(pixels.data()));
    if (image.Save(path.c_str(), &png) != Gdiplus::Ok)
        throw std::runtime_error("Cannot write " + path.filename().string());
}

constexpr std::array<uint32_t,kLandformCount> landColors{
    0xe0dbbf,0x95bd73,0xdba55a,0x947abc,0x238977,0x94ced4,0xc57357,0x685b8a,0xa7323a,0xe38832,0x503642};
constexpr std::array<uint32_t,kCoastStyleCount> coastColors{
    0xe9e5dc,0x855a47,0x6f8ea8,0x276594,0x197877,0xc14532,0x41c8b4,0x2a2855,0xeec776,0xd68b47,0x9b85c1,
    0x849d62,0x823b62,0xffefa1,0x516c79,0x50a25c};
constexpr std::array<uint32_t,size_t(Water::Count)> waterColors{0xeae6db,0x224e87,0x009ec7,0x087865,0x7850a1};
constexpr std::array waterNames{"dry","seaLevel","river","lake","backwater"};
constexpr std::array lakeNames{"none","cirque","dammed","rift","crater","basin","karst","salt"};
constexpr std::array thresholds{0.1f,0.3f,0.6f,1.0f,2.0f};
constexpr std::array labels{"[0, 0.1)", "[0.1, 0.3)", "[0.3, 0.6)", "[0.6, 1.0)", "[1.0, 2.0)", "[2.0, inf)"};
constexpr std::array<uint32_t,6> slopeColors{0xe9f1dc,0xaac996,0x589578,0xe4ba5b,0xd67543,0x943547};

size_t slopeBin(float s) { return std::upper_bound(thresholds.begin(), thresholds.end(), s) - thresholds.begin(); }

void renderMaps(Map& map, Area area, fs::path const& output) {
    int const n = area.size;
    auto& samples = map.samples;
    std::vector<uint32_t> pixels(n*n);
    auto relief = [&](bool original) {
        for (int row = 0; row < n; ++row) for (int col = 0; col < n; ++col) {
            int const i = row*n+col;
            auto& p = samples[i];
            auto height = [&](int k) { return original ? samples[k].original : samples[k].ground; };
            int const l = std::max(0,col-1), r = std::min(n-1,col+1);
            int const t = std::max(0,row-1), b = std::min(n-1,row+1);
            float const dx = float(height(row*n+r)-height(row*n+l)) / ((r-l)*area.step);
            float const dz = float(height(b*n+col)-height(t*n+col)) / ((b-t)*area.step);
            if (!original) p.slope = std::hypot(dx,dz);
            float const sun = (0.55f*dx + 0.55f*dz + 0.63f) / std::sqrt(1+dx*dx+dz*dz);
            int const depth = original ? std::max(0,62-p.original) : p.depth;
            if (depth)
                pixels[i] = pixel(mix({97,192,198},{21,61,110},depth/36.0f),0.88f+0.18f*std::max(0.0f,sun));
            else
                pixels[i] = pixel(elevationColor(std::max(63,height(i))),0.60f+0.63f*std::max(0.0f,sun));
        }
        savePng(output / (original ? "vanilla.png" : "terrain.png"),n,n,pixels);
    };
    relief(true);
    relief(false);
    auto layer = [&](char const* file, auto color) {
        std::transform(samples.begin(),samples.end(),pixels.begin(),[&](Sample const& p) { return 0xff000000u | color(p); });
        savePng(output/file,n,n,pixels);
    };
    layer("elevation.png", [](auto& p) { return pixel(elevationColor(p.ground)); });
    layer("delta.png", [](auto& p) {
        return pixel(mix({245,242,229},p.delta() > 0 ? Color{181,56,34} : Color{43,92,167},std::abs(p.delta())/64.0f));
    });
    layer("landforms.png", [](auto& p) { return landColors[size_t(p.landform)]; });
    layer("coast.png", [](auto& p) { return coastColors[size_t(p.coast)]; });
    layer("water.png", [](auto& p) { return waterColors[size_t(p.water)]; });
    layer("depth.png", [](auto& p) {
        return p.depth ? pixel(mix({97,192,198},{21,61,110},p.depth/36.0f)) : waterColors[0];
    });
    layer("rivers.png", [](auto& p) { return pixel(mix({243,239,224},{0,94,133},p.river)); });
    layer("slope.png", [](auto& p) { return slopeColors[slopeBin(p.slope)]; });
    layer("surface.png", [](auto& p) {
        Color color = mix({115,119,117},{54,151,74},p.scrub);
        color = mix(color,{227,195,135},p.bare);
        return pixel(mix(color,{187,78,43},p.talus));
    });
    pixels.resize(n*levels);
    auto section = [&](Section const& slice, bool east) {
        for (int i = 0; i < n; ++i) {
            auto const& p = samples[east ? n/2*n+i : i*n+n/2];
            for (int y = bottom; y <= top; ++y) {
                bool const solid = slice[i][y-bottom];
                uint32_t color = solid ? 0x725a46 : 0xf1f4ed;
                if (solid && y == p.ground) color = 0x31925c;
                if (y > p.ground && y <= p.ground+p.depth) color = 0x259dbd;
                if (y == p.original) color = 0xe7502b;
                else if (y % 32 == 0) color = ((color & 0xfefefe) >> 1) + ((color & 0xfcfcfc) >> 2) + ((color & 0xf8f8f8) >> 3);
                pixels[(top-y)*n+i] = 0xff000000u | color;
            }
        }
        savePng(output/(east ? "section-x.png" : "section-z.png"),n,levels,pixels);
    };
    section(map.east,true);
    section(map.south,false);
}

Json distribution(std::vector<float>& v) {
    if (v.empty()) return nullptr;
    std::sort(v.begin(),v.end());
    auto percentile = [&](size_t q) { return v[((v.size()-1)*q + 50)/100]; };
    return {{"min",v.front()},{"p05",percentile(5)},{"p50",percentile(50)},{"p95",percentile(95)},
            {"max",v.back()},{"mean",std::accumulate(v.begin(),v.end(),0.0)/v.size()}};
}

Json report(Map const& map, Area area, uint64_t seed) {
    int const size = area.size, step = area.step;
    auto const& samples = map.samples;
    int landCount = 0, inland = 0, plains = 0;
    std::array<double,gateNames.size()> sums{},landSums{};
    std::array<int,kLandformCount> land{};
    std::array<int,kCoastStyleCount> coast{};
    std::array<int,waterNames.size()> water{};
    std::array<int,lakeNames.size()> lakes{};
    std::array<int,labels.size()> slopes{};
    std::array<int,3> change{};
    std::array<int,levels / 32> bands{};
    double totalChange = 0;
    for (auto const& p : samples) {
        landCount += p.reshapedInland();
        if (p.gates[1] >= 0.99f) {
            ++inland;
            plains += p.landform == Landform::Vanilla;
        }
        for (size_t i = 0; i < gateNames.size(); ++i) {
            sums[i] += p.gates[i];
            if (p.reshapedInland()) landSums[i] += p.gates[i];
        }
        ++land[size_t(p.landform)];
        ++coast[size_t(p.coast)];
        ++water[size_t(p.water)];
        if (p.water == Water::Lake) ++lakes[size_t(p.lake)];
        ++slopes[slopeBin(p.slope)];
        ++change[p.delta() < 0 ? 0 : p.delta() == 0 ? 1 : 2];
        ++bands[std::clamp((p.ground-bottom)/32,0,int(bands.size())-1)];
        totalChange += std::abs(p.delta());
    }

    // 仅检查完整圆盘。中心每约 32 格抽一个，邻点使用全部已导出的像素。
    int checks = 0, hits = 0;
    int const radius = 160 / step, stride = std::max(1, 32 / step);
    int const margin = (160 + step - 1) / step;
    for (int z = margin; z < size - margin; z += stride) for (int x = margin; x < size - margin; x += stride) {
        auto const& center = samples[z * size + x];
        if (!center.reshapedInland()) continue;
        ++checks;
        bool hit = false;
        for (int dz = -radius; dz <= radius && !hit; ++dz) {
            int const rx = static_cast<int>(std::sqrt(160 * 160 - dz * dz * step * step)) / step;
            for (int dx = -rx; dx <= rx; ++dx) {
                if (std::abs(samples[(z + dz) * size + x + dx].ground - center.ground) >= 40) { hit = true; break; }
            }
        }
        hits += hit;
    }
    Json stats{{"seed",seed},{"signedSeed",std::to_string(int64_t(seed))},{"center",{area.cx,area.cz}},
               {"size",size},{"step",step},{"samples",samples.size()},{"topY",top},{"levels",levels},
               {"firstXZ",{area.x(0),area.z(0)}},{"lastXZ",{area.x(size-1),area.z(size-1)}},
               {"model","Offline estimate: quart grid, blended density, surface sculpt and planned water"},
               {"limitations","Approximate vanilla splines, noise, plains and sea fill. No caves, aquifers, chunk blending, detached-stone cleanup or block decoration."},
               {"nonVanillaInlandSamples",landCount},{"relief160",{{"tested",checks},{"passed",hits},
               {"passPercent",checks ? Json(100.0*hits/checks) : Json(nullptr)}}}};
    for (size_t i = 0; i < gateNames.size(); ++i) {
        stats["meanGates"]["all"][gateNames[i]] = sums[i] / samples.size();
        stats["meanGates"]["nonVanillaInland"][gateNames[i]] = landCount ? Json(landSums[i] / landCount) : Json(nullptr);
    }
    std::vector<float> values;
    values.reserve(samples.size());
    auto summarize = [&](char const* key, auto value, bool onlyWet = false) {
        values.clear();
        for (auto const& p : samples) if (!onlyWet || p.depth) values.push_back(float(value(p)));
        stats[key] = distribution(values);
    };
    summarize("heightY",[](auto& p){ return p.ground; });
    summarize("vanillaY",[](auto& p){ return p.original; });
    summarize("deltaY",[](auto& p){ return p.delta(); });
    summarize("slope",[](auto& p){ return p.slope; });
    summarize("waterDepth",[](auto& p){ return p.depth; },true);
    summarize("waterY",[](auto& p){ return p.ground+p.depth; },true);
    auto share = [&](int count) { return Json{{"count",count},{"percent",100.0*count/samples.size()}}; };
    stats["meanAbsoluteDelta"] = totalChange/samples.size();
    stats["change"] = {{"lower",share(change[0])},{"same",share(change[1])},{"higher",share(change[2])}};
    stats["vanillaDominantInland"] = {{"count",plains},{"total",inland}};
    for (size_t i = 0; i < land.size(); ++i) stats["landforms"][landformName(Landform(i))] = share(land[i]);
    for (size_t i = 0; i < coast.size(); ++i) stats["coast"][coastStyleName(CoastStyle(i))] = share(coast[i]);
    for (size_t i = 0; i < water.size(); ++i) stats["water"][waterNames[i]] = share(water[i]);
    for (size_t i = 1; i < lakes.size(); ++i) stats["lakeKinds"][lakeNames[i]] = share(lakes[i]);
    for (size_t i = 0; i < slopes.size(); ++i) stats["slopeBins"][labels[i]] = share(slopes[i]);
    for (int i = 0; i < int(bands.size()); ++i) stats["heightBands"].push_back({{"fromY",bottom+32*i},{"toY",bottom+32*i+31},
                                                              {"count",bands[i]},{"percent",100.0*bands[i]/samples.size()}});
    auto location = [&](auto less) {
        auto const it = std::max_element(samples.begin(),samples.end(),less);
        int const i = int(it-samples.begin());
        return Json{{"x",area.x(i%size)},{"z",area.z(i/size)},{"groundY",it->ground},{"deltaY",it->delta()}};
    };
    stats["highest"] = location([](auto& a,auto& b){ return a.ground < b.ground; });
    stats["lowest"] = location([](auto& a,auto& b){ return a.ground > b.ground; });
    stats["largestChange"] = location([](auto& a,auto& b){ return std::abs(a.delta()) < std::abs(b.delta()); });
    return stats;
}

void render(std::shared_ptr<Config const> const& config, fs::path const& output, uint64_t seed, int cx, int cz, int size, int step) {
    fs::create_directories(output);
    Area const area{cx,cz,size,step};
    auto map = generate(config,area,seed);
    renderMaps(map,area,output);
    auto const stats = report(map,area,seed);
    std::ofstream page(output/"index.html",std::ios::binary);
    Json const palette{{"landforms",landColors},{"coast",coastColors},{"water",waterColors},{"slopeBins",slopeColors}};
    page << reportPage << "show(" << stats.dump() << "," << palette.dump() << ",'";
    // 每个探针的地表、原版高度、水深各占 9 位，水体类型 3 位。按行编码，避免大图生成巨型 JS 数组。
    constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string row;
    row.reserve(size*5);
    for (auto const& p : map.samples) {
        unsigned const bits = unsigned(p.ground-bottom) | (unsigned(p.original-bottom) << 9)
                            | (unsigned(p.depth) << 18) | (unsigned(p.water) << 27);
        for (int shift = 24; shift >= 0; shift -= 6) row += alphabet[(bits >> shift) & 63];
        if (row.size() == size_t(size)*5) {
            page << row;
            row.clear();
        }
    }
    if (!(page << "');</script></html>\n")) throw std::runtime_error("Cannot write index.html");
    std::ofstream file(output/"stats.json");
    if (!(file << stats.dump(2) << '\n')) throw std::runtime_error("Cannot write stats.json");
    std::cout << "Estimated solid Y " << stats["heightY"] << "\nMean absolute change " << stats["meanAbsoluteDelta"]
              << "\nRelief (160 blocks) " << stats["relief160"] << "\nWater " << stats["water"]
              << "\nSurface slope (blocks per block)\n";
    for (auto const* label : labels) std::cout << label << " " << stats["slopeBins"][label] << '\n';
    std::cout << "Vanilla-dominant inland samples " << stats["vanillaDominantInland"]
              << "\nMean gates " << stats["meanGates"] << '\n';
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
        auto config = json.get<Config>();
        terra_reshape::normalizeConfig(config, [](auto key, auto before, auto after) {
            std::cerr << key << " " << before << " -> " << after << '\n';
        });
        render(std::make_shared<Config const>(config), argv[2],
               static_cast<uint64_t>(std::stoll(argv[3])), cx, cz, size, step);
    } catch (std::exception const& error) {
        std::cerr << error.what() << '\n';
        result = 1;
    }
    Gdiplus::GdiplusShutdown(token);
    return result;
}
