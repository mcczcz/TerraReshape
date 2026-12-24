#include "PreviewNoise.h"
#include "Core/Noise/Noise.h"
#include "WorldGen/Overworld/MacroTerrain.h"
#include <windows.h>
#include <bcrypt.h>
#include <array>
#include <bit>
#include <cmath>
#include <numeric>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace terra_reshape::noise;

// BDS 0x1485D6300 构造 XoroshiroPositionalRandomFactory；两个 next 值是每个命名噪声的公共起点。
struct Random {
    uint64_t lo, hi;

    uint64_t next() {
        uint64_t const value = std::rotl(lo + hi, 17) + lo;
        hi ^= lo;
        lo = std::rotl(lo, 49) ^ hi ^ (hi << 21);
        hi = std::rotl(hi, 28);
        return value;
    }

    Random fork() { return {next(), next()}; }

    static Random world(uint64_t seed) {
        uint64_t const s = seed ^ 0x6a09e667f3bcc909ULL;
        return Random{splitMix64(s - 0x9e3779b97f4a7c15ULL), splitMix64(s)}.fork();
    }

    Random named(std::string name) const {
        // 位置随机工厂将资源名的 MD5 按两个大端整数读入，用作噪声种子。
        uint64_t words[2];
        if (BCryptHash(BCRYPT_MD5_ALG_HANDLE, nullptr, 0, reinterpret_cast<PUCHAR>(name.data()),
                       static_cast<ULONG>(name.size()), reinterpret_cast<PUCHAR>(words), sizeof words) < 0)
            throw std::runtime_error("Cannot derive noise seed for " + name);
        return {lo ^ _byteswap_uint64(words[0]), hi ^ _byteswap_uint64(words[1])};
    }

    unsigned bounded(unsigned n) {
        uint64_t v;
        do v = uint64_t(uint32_t(next())) * n;
        while (uint32_t(v) < -n % n);
        return unsigned(v >> 32);
    }
};

struct Perlin {
    float x0, y0, z0;
    std::array<uint8_t, 256> perm;

    Perlin(Random& random, bool legacy) {
        auto shift = [&] {
            return legacy ? float(random.next() >> 40) * 0x1p-16f : float(double(random.next() >> 11) * 0x1p-45);
        };
        x0 = shift();
        y0 = shift();
        z0 = shift();
        std::iota(perm.begin(), perm.end(), 0);
        for (unsigned i = 0; i < 256; ++i) std::swap(perm[i], perm[i + random.bounded(256 - i)]);
    }

    float at(float x, float y, float z, float yStep = 0) const {
        x += x0;
        y += y0;
        z += z0;
        int const ix = int(std::floor(x)), iy = int(std::floor(y)), iz = int(std::floor(z));
        x -= ix;
        y -= iy;
        z -= iz;
        auto fade = [](float t) { return t*t*t * (t * (t*6 - 15) + 10); };
        float const u = fade(x), v = fade(y), w = fade(z);
        if (yStep > 0) y -= std::floor(y / yStep) * yStep;
        auto p = [&](int i) { return perm[i & 255]; };
        auto row = [&](int dy, int dz) {
            auto dot = [&](int dx) {
                int const h = p(p(p(ix + dx) + iy + dy) + iz + dz) & 15;
                float const a = h < 8 ? x - dx : y - dy;
                float const b = h < 4 ? y - dy : h == 12 || h == 14 ? x - dx : z - dz;
                return (h & 1 ? -a : a) + (h & 2 ? -b : b);
            };
            return lerp(dot(0), dot(1), u);
        };
        return lerp(lerp(row(0,0), row(1,0), v), lerp(row(0,1), row(1,1), v), w);
    }
};

// 0x1485948C0 的两组倍频和 0x147519110 的第二组坐标缩放。
struct Normal {
    struct Octave {
        Perlin field;
        float frequency, weight;
    };
    std::vector<Octave> octaves;
    float scale;

    Normal(Random random, int first, std::initializer_list<float> amplitudes) {
        int const n = int(amplitudes.size());
        int last = n - 1;
        while (!amplitudes.begin()[last]) --last;
        scale = (1.0f / 6) / (0.1f * (1 + 1.0f / (last + 1)));
        for (float multiplier : {1.0f, 1.0181268f}) {
            auto const factory = random.fork();
            for (int i = 0; i < n; ++i) {
                float const amp = amplitudes.begin()[i];
                if (!amp) continue;
                auto rng = factory.named("octave_" + std::to_string(first + i));
                float const weight = amp * (1 << (n - 1 - i)) / ((1 << n) - 1);
                octaves.push_back({Perlin(rng, false), std::ldexp(multiplier, first + i), weight});
            }
        }
    }

    float operator()(float x, float y, float z) const {
        float sum = 0;
        for (auto const& o : octaves)
            sum += o.weight * o.field.at(x * o.frequency, y * o.frequency, z * o.frequency);
        return sum * scale;
    }
};

// 将 TerrainShaper 的几层样条直接在当前气候点求值，省去逐列创建样条树。
struct Knot { float x, y, slope = 0; };

float spline(float x, std::initializer_list<Knot> keys) {
    Knot a = *keys.begin();
    if (x < a.x) return a.y + a.slope * (x - a.x);
    for (auto k = keys.begin() + 1; k != keys.end(); ++k) {
        if (x < k->x) {
            float const h = k->x - a.x, t = (x - a.x) / h, dy = k->y - a.y;
            return lerp(a.y, k->y, t) + t * (1 - t) * lerp(a.slope*h - dy, dy - k->slope*h, t);
        }
        a = *k;
    }
    return a.y + a.slope * (x - a.x);
}

float mountain(float r, float strength, bool high) {
    auto height = [=](float t) {
        float const y = (t + 1.17f) * 0.46082947f * (1 - (1 - strength) * 0.5f) - (1 - strength) * 0.5f;
        return std::max(t < -0.7f ? -0.2222f : 0.0f, y);
    };
    float const lo = height(-1), hi = height(1);
    float const zero = (1 - strength) / (1 + strength) / 0.46082947f - 1.17f;
    if (zero > -0.65f && zero < 1) {
        float const start = (height(-0.75f) - lo) * 4, end = (hi - height(zero)) / (1 - zero);
        return spline(r, {{-1,lo,start}, {-0.75f,height(-0.75f)}, {-0.65f,height(-0.65f)},
                          {zero-0.01f,height(zero)-0.01f}, {zero,height(zero),end}, {1,hi,end}});
    }
    float const slope = (hi - lo) * 0.5f;
    return high ? spline(r, {{-1,std::max(0.2f,lo)}, {0,lerp(lo,hi,0.5f),slope}, {1,hi,slope}})
                : spline(r, {{-1,lo,slope}, {1,hi,slope}});
}

float erosionOffset(float e, float r, float base, float hill, float mid, float peak, float tail,
                    float low, bool plateau, bool high) {
    auto ridge = [r](float a, float b, float c, float d, float f, float minSlope = 0) {
        float const start = std::max(0.5f * (b-a), minSlope);
        float const center = 5 * (c-b);
        return spline(r, {{-1,a,start}, {-0.4f,b,std::min(start,center)}, {0,c,center},
                          {0.4f,d,2*(d-c)}, {1,f,0.7f*(f-d)}});
    };
    float const a = ridge(base - 0.15f, 0.5f*peak, 0.5f*peak, 0.5f*peak, 0.6f*peak, 0.5f);
    float const b = ridge(base, tail*peak, hill*peak, 0.5f*peak, 0.6f*peak);
    float const c = ridge(base, tail, tail, hill, mid);
    float const shelf = spline(r, {{-1,base}, {-0.4f,c}, {0,mid+0.07f}});
    float const end = ridge(-0.02f, low, low, hill, mid);
    if (e >= 0.2f) {
        if (plateau) return spline(e, {{0.2f,c},{0.4f,c},{0.45f,shelf},{0.55f,shelf},{0.58f,c},{0.7f,end}});
        return spline(e, {{0.2f,c},{0.7f,end}});
    }
    return spline(e, {{-0.85f,mountain(r,lerp(0.6f,1.5f,peak),high)},
                      {-0.7f,mountain(r,lerp(0.6f,1.0f,peak),high)}, {-0.4f,mountain(r,peak,high)},
                      {-0.35f,a}, {-0.1f,b}, {0.2f,c}});
}

float offsetAt(float c, float e, float r) {
    // buildOverworld 0x148470050。大陆度在海岸外时不需要山脊样条。
    constexpr float global = -0.50375f;
    if (c <= -0.18f) return global + spline(c, {{-1.1f,0.044f},{-1.02f,-0.2222f},{-0.51f,-0.2222f},
                                                {-0.44f,-0.12f},{-0.18f,-0.12f}});
    float const beach = erosionOffset(e,r,-0.15f,0,0,0.1f,0,-0.03f,false,false);
    float const lowlands = erosionOffset(e,r,-0.1f,0.03f,0.1f,0.1f,0.01f,-0.03f,false,false);
    float const inland = erosionOffset(e,r,-0.1f,0.03f,0.1f,0.7f,0.01f,-0.03f,true,true);
    float const highlands = erosionOffset(e,r,-0.05f,0.03f,0.1f,1,0.01f,0.01f,true,true);
    return global + spline(c, {{-0.18f,-0.12f},{-0.16f,beach},{-0.15f,beach},{-0.1f,lowlands},
                               {0.25f,inland},{1,highlands}});
}

float factorAt(float c, float e, float r, float w) {
    auto erosion = [=](float base, bool alpine) {
        float const normal = spline(w, {{-0.2f,6.3f},{0.2f,base}});
        float const valley = spline(w, {{-0.05f,6.3f},{0.05f,2.67f}});
        float const ridge = spline(w, {{-0.05f,2.67f},{0.05f,6.3f}});
        if (e <= 0.03f)
            return spline(e, {{-0.6f,normal},{-0.5f,valley},{-0.35f,normal},{-0.25f,normal},{-0.1f,ridge},{0.03f,normal}});
        if (alpine) {
            float const steep = spline(w, {{0,base},{0.1f,0.625f}});
            float const peaks = spline(r, {{-0.9f,base},{-0.69f,steep}});
            return spline(e, {{0.03f,normal},{0.35f,base},{0.45f,peaks},{0.55f,peaks},{0.62f,base}});
        }
        float const a = spline(r, {{-0.7f,normal},{-0.15f,1.37f}});
        float const b = spline(r, {{0.45f,normal},{0.7f,1.56f}});
        return spline(e, {{0.03f,normal},{0.05f,b},{0.4f,b},{0.45f,a},{0.55f,a},{0.58f,normal}});
    };
    return 128 * spline(c, {{-0.19f,3.95f},{-0.15f,erosion(6.25f,true)},{-0.1f,erosion(5.47f,true)},
                            {0.03f,erosion(5.08f,true)},{0.06f,erosion(4.69f,false)}});
}
} // namespace

struct OverworldNoises3d::Fields {
    Normal temperature, humidity, continental, erosion, weirdness, shift, jagged;
    std::vector<Perlin> terrain;

    explicit Fields(Random factory)
    : temperature(factory.named("minecraft:temperature"), -10, {1.5f,0,1,0,0,0}),
      humidity(factory.named("minecraft:vegetation"), -8, {1,1,0,0,0,0}),
      continental(factory.named("minecraft:continentalness"), -9, {1,1,2,2,2,1,1,1,1}),
      erosion(factory.named("minecraft:erosion"), -9, {1,1,0,1,1}),
      weirdness(factory.named("minecraft:ridge"), -7, {1,2,1,0,0,0}),
      shift(factory.named("minecraft:offset"), -3, {1,1,1,0}),
      jagged(factory.named("minecraft:jagged"), -16, {1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1}) {
        auto random = factory.named("minecraft:terrain");
        terrain.reserve(40);
        for (int i = 0; i < 40; ++i) terrain.emplace_back(random, true);
    }
};

OverworldNoises3d::OverworldNoises3d(uint64_t seed) : fields(std::make_unique<Fields>(Random::world(seed))) {}
OverworldNoises3d::~OverworldNoises3d() = default;

OverworldNoises3d::Values OverworldNoises3d::sample(int x, int z) const noexcept {
    int const qx = x >> 2, qz = z >> 2;
    struct Entry { int x, z; OverworldNoises3d const* owner; Values value; };
    thread_local std::vector<Entry> cache(131072);
    auto& slot = cache[(unsigned(qx) + 1543u * unsigned(qz)) % cache.size()];
    if (slot.owner == this && slot.x == qx && slot.z == qz) return slot.value;

    auto const& n = *fields;
    float const sx = qx + 4 * n.shift(qx, 0, qz), sz = qz + 4 * n.shift(qz, qx, 0);
    float const c = n.continental(sx,0,sz), e = n.erosion(sx,0,sz), w = n.weirdness(sx,0,sz);
    float const r = -3 * (std::abs(std::abs(w) - 2.0f/3) - 1.0f/3);
    float const offset = offsetAt(c,e,r), factor = factorAt(c,e,r,w);
    float strength = 0;
    if (c > -0.11f && e < -0.375f && r > 0.2f) {
        float const ridge = spline(w, {{-0.01f,0.63f},{0.01f,0.3f}});
        auto jaggedness = [&](float peak, float shoulder) {
            float const a = spline(r, {{0.2f,0},{0.45f,shoulder*ridge},{1,ridge}});
            float const b = spline(r, {{0.2f,0},{0.45f,0},{1,peak*ridge}});
            return spline(e, {{-1,a},{-0.78f,b},{-0.5775f,b},{-0.375f,0}});
        };
        strength = spline(c, {{-0.11f,0},{0.03f,jaggedness(0.5f,0)},{0.65f,jaggedness(1,1)}});
    }
    float const j = strength > 0 ? n.jagged(qx * 6000.0f, 0, qz * 6000.0f) : 0;
    slot = {qx,qz,this,{offset,factor,strength * (j > 0 ? j : 0.5f*j),
                         n.temperature(sx,0,sz), n.humidity(sx,0,sz), c,e}};
    return slot.value;
}

float OverworldNoises3d::blended(int qx, int cy, int qz) const noexcept {
    // LegacyBlendedNoise，选择场 8 层，两侧各 16 层。所有列使用绝对网格坐标。
    auto sum = [&](int start, int count, float xz, float y) {
        float total = 0, f = 1;
        for (int i = 0; i < count; ++i, f *= 0.5f)
            total += fields->terrain[start+i].at(qx*(xz*f), cy*(y*f), qz*(xz*f), y*f) / f;
        return total;
    };
    float const t = clamp01(0.5f + sum(32,8,8.55515f,4.277575f) * 0.05f);
    float const a = t < 1 ? sum(0,16,684.412f,684.412f) : 0;
    float const b = t > 0 ? sum(16,16,684.412f,684.412f) : 0;
    return lerp(a,b,t) / 512;
}

namespace terra_reshape::worldgen {
static float quantize(float x) { return std::trunc(x * 10000) * 0.0001f; }

float vanillaOffsetAt(OverworldNoises3d const& input, int x, int z) noexcept {
    return quantize(input.sample(x,z).offset);
}

ProvinceClimate sampleProvinceClimate(OverworldNoises3d const& input, uint64_t, double x, double z) noexcept {
    auto const v = input.sample(int(std::floor(x)), int(std::floor(z)));
    float const t = quantize(v.temperature), h = quantize(v.humidity), c = quantize(v.continentalness), e = quantize(v.erosion);
    return {smoothstep(0.05f,0.55f,t) * (1 - smoothstep(-0.45f,0.05f,h)), 1 - smoothstep(-0.55f,0.05f,t),
            smoothstep(0,0.45f,h), smoothstep(-0.11f,0.3f,c) * (1 - smoothstep(-0.5f,0.2f,e)),
            1 - smoothstep(-0.2f,-0.08f,c), smoothstep(0.08f,0.42f,t)};
}

PlainBiome nativePlainAt(OverworldNoises3d const& input, int x, int z, uint64_t seed) noexcept {
    // 离线没有群系注册表，按低地和气候估计平原锚点。
    float const offset = vanillaOffsetAt(input,x,z);
    if (offset < -0.46f || offset > -0.20f) return PlainBiome::None;
    auto const climate = sampleProvinceClimate(input,seed,x,z);
    if (climate.inlandRelief > 0.55f || climate.wet > 0.70f || climate.hotDry > 0.70f) return PlainBiome::None;
    return climate.cold > 0.70f ? PlainBiome::Snow : PlainBiome::Grass;
}
} // namespace terra_reshape::worldgen
