#pragma once
// SsilvbMath.h — SSILVB（可視性ビットマスクの画面空間ライティング。W3-C5 / LS-07）の純関数。ヘッダだけ（GPU も D3D も要らない）。
//
//   ★shaders/screenspace/SSILVB.hlsl の Lvb* 関数の CPU の写し。式を変えるときは両方を同時に直す（tests/ssilvb_math_test.cpp が性質を固定している）。
//   出典（式は論文から自作）:
//     Therrien, Levesque, Gilet 2023 "Screen Space Indirect Lighting with Visibility Bitmask"（arXiv 2301.11376）… 32 セクタのビットマスクと厚み
//     Jimenez, Wu, Pesce, Jarabo 2016 "Practical Real-Time Strategies for Accurate Indirect Occlusion" … スライス上のコサイン加重の解析積分
//     Cigolle et al. 2014 "A Survey of Efficient Representations for Independent Unit Vectors" … 八面体エンコード

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>

namespace dx12e::ssilvb
{
inline constexpr float kPi     = 3.14159265358979f;
inline constexpr float kHalfPi = 1.57079632679490f;
inline constexpr int   kSectors = 32;
// 品質プリセットごとの 1 画素のサンプル数（スライス数 x 1 スライスのサンプル数）
inline constexpr int   kSlicesEpic = 2,      kStepsEpic = 12;
inline constexpr int   kSlicesCinematic = 3, kStepsCinematic = 16;

// 遮蔽物の厚み（m）。視深度が大きいほど厚く見る（深度 1 画素の幅が広がるため）。0.1..0.8 に丸める。
inline float Thickness(float nearT, float scale, float viewZ)
{
    return std::clamp(nearT + scale * viewZ, 0.1f, 0.8f);
}

// ∫_0^h sin(t) cos(t - n) dt。スライスの中で、視線からの角 h までのコサイン加重の立体角（h >= 0 でも h < 0 でも正）。
inline float Arc(float h, float n)
{
    return 0.25f * (std::cos(n) + 2.0f * h * std::sin(n) - std::cos(2.0f * h - n));
}
// スライス全体（n - π/2 .. n + π/2）の積分 = cos n + n sin n。
inline float ArcTotal(float n) { return std::cos(n) + n * std::sin(n); }

// 角 theta（視線から測る。+ はスライスの正の向き）より手前（n - π/2 側）にある割合 0..1。セクタを「コサイン加重の立体角が等しい」区切りにする。
//   こうすると立ったビットの数 / 32 がそのまま AO と照り返しの重みになる（重みの表が要らない）。
inline float SectorCdf(float theta, float n)
{
    theta = std::clamp(theta, n - kHalfPi, n + kHalfPi);
    const float a0 = Arc(n - kHalfPi, n);
    const float a  = Arc(theta, n);
    return std::clamp((a0 + (theta < 0.0f ? -a : a)) / std::max(ArcTotal(n), 1e-6f), 0.0f, 1.0f);
}

// 割合の範囲 [f0, f1] → ビットマスク。jitter（0..1）で端を確率的に丸める（1 セクタより細い遮蔽の期待値が正しくなる）。
inline std::uint32_t RangeMask(float f0, float f1, float jitter)
{
    if (f1 < f0) std::swap(f0, f1);
    const int a = std::clamp(static_cast<int>(std::floor(f0 * kSectors + jitter)), 0, kSectors);
    const int b = std::clamp(static_cast<int>(std::floor(f1 * kSectors + jitter)), 0, kSectors);
    const int cnt = b - a;
    if (cnt <= 0) return 0u;
    const std::uint32_t ones = cnt >= 32 ? 0xFFFFFFFFu : ((1u << cnt) - 1u);
    return a >= 32 ? 0u : (ones << a);
}

struct Sector
{
    std::uint32_t occluded = 0u;
    // 範囲を足して、新しく立ったビットだけを返す。
    std::uint32_t Add(std::uint32_t range)
    {
        const std::uint32_t fresh = range & ~occluded;
        occluded |= range;
        return fresh;
    }
    float Visibility() const { return 1.0f - static_cast<float>(std::popcount(occluded)) / kSectors; }
};

// 八面体エンコード（-1..1）。
inline void OctEncode(const float v[3], float out[2])
{
    const float s = std::max(std::fabs(v[0]) + std::fabs(v[1]) + std::fabs(v[2]), 1e-8f);
    float x = v[0] / s, y = v[1] / s;
    if (v[2] < 0.0f)
    {
        const float ox = x, oy = y;
        x = (1.0f - std::fabs(oy)) * (ox >= 0.0f ? 1.0f : -1.0f);
        y = (1.0f - std::fabs(ox)) * (oy >= 0.0f ? 1.0f : -1.0f);
    }
    out[0] = x; out[1] = y;
}
inline void OctDecode(const float f[2], float out[3])
{
    float x = f[0], y = f[1];
    const float z = 1.0f - std::fabs(x) - std::fabs(y);
    const float t = std::clamp(-z, 0.0f, 1.0f);
    x += x >= 0.0f ? -t : t;
    y += y >= 0.0f ? -t : t;
    const float l = std::max(std::sqrt(x * x + y * y + z * z), 1e-8f);
    out[0] = x / l; out[1] = y / l; out[2] = z / l;
}

// コサイン加重の可視率 → 等しい可視率を持つ円錐の半角の cos（vis = sin^2 a）。t8 の A に入れる。
inline float ConeCos(float visibility) { return std::sqrt(std::clamp(1.0f - visibility, 0.0f, 1.0f)); }

// 時間蓄積の混ぜる割合。履歴が若い間は単純平均、育ったら 1 - feedback。
inline float TemporalAlpha(float historyFrames, float feedback)
{
    return std::max(1.0f / (std::max(historyFrames, 0.0f) + 1.0f), 1.0f - std::clamp(feedback, 0.0f, 0.98f));
}

// 今の大きさで数えたハーフの画素番号 q（連続値）→ 前フレームの大きさでの番号。1 軸ぶん。full / prevFull はフル解像度の幅か高さ。
// 大きさが同じなら q をそのまま返す（丸めも変わらない）。HLSL は LvbPrevPixel。
inline float PrevHalfPixel(float q, int full, int prevFull)
{
    return q + (q + 0.25f) * (static_cast<float>(prevFull - full) / static_cast<float>(full));
}
} // namespace dx12e::ssilvb
