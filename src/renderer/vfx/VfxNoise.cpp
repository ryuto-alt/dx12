#include "renderer/vfx/VfxNoise.h"

#include <algorithm>
#include <array>
#include <cmath>

#include "renderer/vfx/VfxSpawnMath.h"

namespace dx12e::vfx
{
namespace
{
using V3 = std::array<float, 3>;

// 周期 P の格子（P^3 個）の乱数の表。値ノイズは x だけ、Perlin は勾配、Worley は特徴点に使う
struct Lattice
{
    int P;
    std::vector<V3> v;
    Lattice(int p, u32 seed, bool gradient) : P(p), v(static_cast<size_t>(p) * p * p)
    {
        for (size_t i = 0; i < v.size(); ++i)
        {
            const u32 id = static_cast<u32>(i);
            V3 r{ Hash01(seed, id, 1), Hash01(seed, id, 2), Hash01(seed, id, 3) };
            if (gradient)
            {
                const float z = r[0] * 2.0f - 1.0f, a = r[1] * 6.2831853f, s = std::sqrt(std::max(0.0f, 1.0f - z * z));
                r = { s * std::cos(a), s * std::sin(a), z };
            }
            v[i] = r;
        }
    }
    const V3& at(int x, int y, int z) const
    {
        x = (x + P) % P; y = (y + P) % P; z = (z + P) % P;
        return v[(static_cast<size_t>(z) * P + y) * P + x];
    }
};

float Fade(float t) { return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f); }
float Lerp(float a, float b, float t) { return a + (b - a) * t; }

// p は 0..1 の位置
template <bool kGradient>
float Smooth(const Lattice& L, const V3& p)
{
    int i[3]; float f[3], u[3];
    for (int k = 0; k < 3; ++k) { const float x = p[k] * static_cast<float>(L.P); i[k] = static_cast<int>(x); f[k] = x - static_cast<float>(i[k]); u[k] = Fade(f[k]); }
    float c[8];
    for (int k = 0; k < 8; ++k)
    {
        const int dx = k & 1, dy = (k >> 1) & 1, dz = k >> 2;
        const V3& g = L.at(i[0] + dx, i[1] + dy, i[2] + dz);
        if constexpr (kGradient) c[k] = g[0] * (f[0] - static_cast<float>(dx)) + g[1] * (f[1] - static_cast<float>(dy)) + g[2] * (f[2] - static_cast<float>(dz));
        else c[k] = g[0];
    }
    return Lerp(Lerp(Lerp(c[0], c[1], u[0]), Lerp(c[2], c[3], u[0]), u[1]), Lerp(Lerp(c[4], c[5], u[0]), Lerp(c[6], c[7], u[0]), u[1]), u[2]);
}

// 1 = 特徴点の上、0 = 遠い
float Worley(const Lattice& L, const V3& p)
{
    int i[3]; float f[3];
    for (int k = 0; k < 3; ++k) { const float x = p[k] * static_cast<float>(L.P); i[k] = static_cast<int>(x); f[k] = x - static_cast<float>(i[k]); }
    float best = 4.0f;
    for (int dz = -1; dz <= 1; ++dz) for (int dy = -1; dy <= 1; ++dy) for (int dx = -1; dx <= 1; ++dx)
    {
        const V3& q = L.at(i[0] + dx, i[1] + dy, i[2] + dz);
        const float x = static_cast<float>(dx) + q[0] - f[0], y = static_cast<float>(dy) + q[1] - f[1], z = static_cast<float>(dz) + q[2] - f[2];
        best = std::min(best, x * x + y * y + z * z);
    }
    return 1.0f - std::min(std::sqrt(best), 1.0f);
}
} // namespace

std::vector<std::vector<u8>> GenerateFxNoise()
{
    constexpr int N = static_cast<int>(kFxNoiseRes);
    const Lattice per[4] = { {4, 101, true}, {8, 102, true}, {16, 103, true}, {32, 104, true} };
    const Lattice rid[4] = { {4, 201, true}, {8, 202, true}, {16, 203, true}, {32, 204, true} };
    const Lattice wr[3]  = { {4, 301, false}, {8, 302, false}, {16, 303, false} };
    const Lattice wg[3]  = { {6, 401, false}, {12, 402, false}, {24, 403, false} };
    const Lattice val[3] = { {4, 501, false}, {8, 502, false}, {16, 503, false} };

    const size_t count = static_cast<size_t>(N) * N * N;
    std::vector<std::array<float, 4>> raw(count);
    for (int z = 0; z < N; ++z) for (int y = 0; y < N; ++y) for (int x = 0; x < N; ++x)
    {
        const V3 p{ (static_cast<float>(x) + 0.5f) / N, (static_cast<float>(y) + 0.5f) / N, (static_cast<float>(z) + 0.5f) / N };
        float perlin = 0.0f, ridge = 0.0f, amp = 0.5f, prev = 1.0f;
        for (int o = 0; o < 4; ++o)
        {
            perlin += amp * Smooth<true>(per[o], p);
            float r = 1.0f - std::min(std::fabs(Smooth<true>(rid[o], p)) * 1.8f, 1.0f);
            r *= r;
            ridge += amp * r * prev;   // 前の段の尾根の上だけに細かい尾根を足す
            prev = r;
            amp *= 0.5f;
        }
        const float w1 = 0.625f * Worley(wr[0], p) + 0.25f * Worley(wr[1], p) + 0.125f * Worley(wr[2], p);
        const float p01 = std::clamp(perlin * 1.2f + 0.5f, 0.0f, 1.0f);
        const float w2 = 0.55f * Worley(wg[0], p) + 0.3f * Worley(wg[1], p) + 0.15f * Worley(wg[2], p);
        const float v = 0.57f * Smooth<false>(val[0], p) + 0.29f * Smooth<false>(val[1], p) + 0.14f * Smooth<false>(val[2], p);
        raw[(static_cast<size_t>(z) * N + y) * N + x] = { w1 + p01 * (1.0f - w1), w2, ridge, v };
    }
    // 下と上の 0.5% を端にして 0..1 へ広げ、平均が 0.5 になる指数 k を掛ける（使う側が、どのチャンネルも同じしきい値で扱えるように）
    std::array<float, 4> lo{}, hi{}, gamma{};
    std::vector<float> sorted(count);
    for (int c = 0; c < 4; ++c)
    {
        for (size_t i = 0; i < count; ++i) sorted[i] = raw[i][c];
        std::sort(sorted.begin(), sorted.end());
        lo[c] = sorted[count / 200]; hi[c] = sorted[count - 1 - count / 200];
        double k0 = 0.1, k1 = 8.0;   // 平均は k について単調に減る
        for (int it = 0; it < 24; ++it)
        {
            const double k = 0.5 * (k0 + k1);
            double sum = 0.0;
            for (size_t i = 0; i < count; i += 16) sum += std::pow(std::clamp((sorted[i] - lo[c]) / (hi[c] - lo[c]), 0.0f, 1.0f), k);
            (sum / static_cast<double>((count + 15) / 16) > 0.5 ? k0 : k1) = k;
        }
        gamma[c] = static_cast<float>(0.5 * (k0 + k1));
    }

    std::vector<std::vector<u8>> mips(kFxNoiseMips);
    mips[0].resize(count * 4);
    for (size_t i = 0; i < count; ++i)
        for (int c = 0; c < 4; ++c)
            mips[0][i * 4 + c] = static_cast<u8>(std::pow(std::clamp((raw[i][c] - lo[c]) / (hi[c] - lo[c]), 0.0f, 1.0f), gamma[c]) * 255.0f + 0.5f);
    for (u32 m = 1; m < kFxNoiseMips; ++m)
    {
        const u32 n = kFxNoiseRes >> m, s = n * 2;
        const std::vector<u8>& src = mips[m - 1];
        std::vector<u8>& dst = mips[m];
        dst.resize(static_cast<size_t>(n) * n * n * 4);
        for (u32 z = 0; z < n; ++z) for (u32 y = 0; y < n; ++y) for (u32 x = 0; x < n; ++x) for (u32 c = 0; c < 4; ++c)
        {
            u32 sum = 4;
            for (u32 k = 0; k < 8; ++k)
                sum += src[((static_cast<size_t>(z * 2 + (k >> 2)) * s + y * 2 + ((k >> 1) & 1u)) * s + x * 2 + (k & 1u)) * 4 + c];
            dst[((static_cast<size_t>(z) * n + y) * n + x) * 4 + c] = static_cast<u8>(sum / 8);
        }
    }
    return mips;
}
} // namespace dx12e::vfx
