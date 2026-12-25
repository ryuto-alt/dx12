#pragma once
// ===========================================================================
// UnoFX の半解像度の描画の純ロジック（W2-D3 / VFX-07）。D3D に依存しない（tests/vfx_lowres_math_test.cpp が直接 include する）。
//   shaders/vfx/VfxLowRes.hlsl と式を一対一で対応させること（片方だけ直すと縁が破綻する）。
//   * 半解像度の RT は (0,0,0,1) でクリアし、色 ONE / INV_SRC_ALPHA、α ZERO / INV_SRC_ALPHA で混ぜる。
//     RGB = 前乗算の色 C、A = 透過率の積 T。シーンへは scene * T + C。
//   * 合成は nearest-depth: 2x2 の近傍の最小深度がすべて zfull * 0.05 以内ならバイリニア、そうでなければ最も近い 1 テクセル。
// ===========================================================================
#include <algorithm>
#include <cmath>

#include "core/Types.h"
#include "renderer/vfx/VfxTypes.h"

namespace dx12e::vfx::lowres
{

inline constexpr float kDepthEdgeRatio = 0.05f;   // 深度の段差の判定（zfull に対する割合）
inline constexpr float kAutoMinEndSize = 0.4f;    // auto で半解像度にする終わりの大きさ（m）
inline constexpr float kCoverageMax    = 0.9f;    // 反応マスクの上限（FSR の推奨。KB anti-aliasing-temporal §7）

// 半解像度の RT の一辺（切り上げ。奇数でも全解像度の全画素を覆う）
inline u32 HalfDim(u32 full) { return std::max(1u, (full + 1u) / 2u); }

// 透視 / 正射の線形ビュー深度（標準 Z。透視は d = A + B / z、正射は d = A * z + B。A = proj._33, B = proj._43）
inline float LinearDepth(float ndcDepth, float A, float B, bool ortho)
{
    if (ortho) return std::fabs(A) > 1e-12f ? (ndcDepth - B) / A : 0.0f;
    const float den = ndcDepth - A;
    return std::fabs(den) > 1e-8f ? B / den : 1e30f;
}

// ---- auto の判定 ----
struct HalfResInput
{
    Resolution resolution = Resolution::Auto;
    bool  alphaBlend = false;    // blend == alpha
    float endSize = 0.0f;        // 終わりの大きさ（m）
    bool  qualityHalfRes = false;   // 品質プリセットの vfx.halfRes
    bool  haveDepth = true;      // 深度があるビュー（無ければ合成できない）
    bool  lowResAvailable = true;   // 半解像度の RT を作れている
};
inline bool ResolveHalfRes(const HalfResInput& in)
{
    if (!in.haveDepth || !in.lowResAvailable) return false;
    switch (in.resolution)
    {
    case Resolution::Full: return false;
    case Resolution::Half: return true;
    default: break;
    }
    return in.qualityHalfRes && in.alphaBlend && in.endSize >= kAutoMinEndSize;
}

// ---- nearest-depth ----
struct DepthPick
{
    bool bilinear = true;   // true: 4 テクセルのバイリニア
    int  index = 0;         // false のとき使う 1 テクセル（0..3。左上, 右上, 左下, 右下）
    bool edge = false;      // 段差の画素（= !bilinear）。vfx_stats.lowResEdgePct の分子
};
// zLow[4]: 2x2 の近傍の最小の線形深度。zFull: 全解像度の線形深度
inline DepthPick PickNearestDepth(float zFull, const float zLow[4])
{
    DepthPick p;
    const float tol = std::fabs(zFull) * kDepthEdgeRatio;
    float best = 1e38f;
    for (int i = 0; i < 4; ++i)
    {
        const float d = std::fabs(zLow[i] - zFull);
        if (d > tol) p.bilinear = false;
        if (d < best) { best = d; p.index = i; }   // 同点は先の添字（決定論）
    }
    p.edge = !p.bilinear;
    return p;
}

// ---- layers の合成の重み（VfxLowRes.hlsl の SmoothWeights と同じ式）----
// 深度の近い半解像度のテクセルほど重くした 3x3。1 列おきのテクセルの重みの合計が必ず 1/2 ずつになるので、2x2 画素で受け持つレイマーチのずらし（FxRealVolume.hlsli）を完全に打ち消す。描いた物より奥（zFar 超）の面は、どれも同じ絵になるので同じ深さとみなす
// （地平線に近い床のように、隣の画素との深度の差が大きい面で、1 テクセル選びの格子模様が出ない）。fx, fy = 真ん中（一番近い）テクセルの中心からの距離（-0.5..0.5）
// tMax = 9 テクセルの透過率の最大。どれも奥が透けていなければ、奥の物の深さは色に関係ないので見ない（炎に隠れた柱の縁が、線になって見えない）
inline float DepthMatters(float tMax) { return std::clamp((tMax - 0.02f) * 8.0f, 0.0f, 1.0f); }
inline void SmoothWeights(float zFull, const float zLow[9], float zFar, float fx, float fy, float w[9], float tMax = 1.0f)
{
    const float zf = std::min(zFull, zFar), tol = std::max(zf * kDepthEdgeRatio, 1e-4f);
    const float bx[3] = { 0.25f - 0.5f * fx, 0.5f, 0.25f + 0.5f * fx }, by[3] = { 0.25f - 0.5f * fy, 0.5f, 0.25f + 0.5f * fy };
    float sum = 0.0f;
    for (int i = 0; i < 9; ++i)
    {
        const float d = (std::min(zLow[i], zFar) - zf) / tol, d2 = d * d * DepthMatters(tMax);
        w[i] = bx[i % 3] * by[i / 3] / (1.0f + d2 * d2);
        sum += w[i];
    }
    for (int i = 0; i < 9; ++i) w[i] /= sum;
}

// ---- 合成 ----
struct Premul { float r = 0, g = 0, b = 0, t = 1; };   // 前乗算の色と透過率
// 半解像度の RT への 1 層の描画（ONE / INV_SRC_ALPHA、α は ZERO / INV_SRC_ALPHA）。srcRgb は前乗算の色、srcA は不透明度（additive は 0）
inline Premul BlendLayerIntoLowRes(const Premul& dst, const float srcRgb[3], float srcA)
{
    Premul o;
    o.r = srcRgb[0] + dst.r * (1.0f - srcA);
    o.g = srcRgb[1] + dst.g * (1.0f - srcA);
    o.b = srcRgb[2] + dst.b * (1.0f - srcA);
    o.t = dst.t * (1.0f - srcA);
    return o;
}
// シーンへの合成: scene * T + C
inline void CompositeOntoScene(const float scene[3], const Premul& low, float out[3])
{
    out[0] = scene[0] * low.t + low.r;
    out[1] = scene[1] * low.t + low.g;
    out[2] = scene[2] * low.t + low.b;
}
// 全解像度で 1 層ずつ混ぜる参照（VfxDraw と同じ ONE / INV_SRC_ALPHA）
inline void BlendLayerFull(float scene[3], const float srcRgb[3], float srcA)
{
    for (int i = 0; i < 3; ++i) scene[i] = srcRgb[i] + scene[i] * (1.0f - srcA);
}

// ---- 反応マスクの被覆 ----
inline float Luma(float r, float g, float b) { return 0.2126f * r + 0.7152f * g + 0.0722f * b; }
// α 粒子: min(α * scale, 0.9)。加算の粒子: min(luma(rgb) * scale, 0.9)
inline float CoverageValue(bool alphaBlend, float alpha, float r, float g, float b, float scale)
{
    const float v = alphaBlend ? alpha * scale : Luma(r, g, b) * scale;
    return std::min(std::max(v, 0.0f), kCoverageMax);
}
// 半解像度の組: 1 - T（アップサンプルしたもの）を scale 倍して同じ上限
inline float CoverageFromTransmittance(float t, float scale) { return std::min(std::max((1.0f - t) * scale, 0.0f), kCoverageMax); }

// ---- 粒子の速度（画面。velocity RT と同じ規約: (curNdc - prevNdc) * (0.5, -0.5)）----
struct Vec2 { float x = 0, y = 0; };
// cur / prev は ndc（xy）。呼び出し側が project(pos) と project_prev(pos - vel * dtPrev) を渡す
inline Vec2 ScreenVelocity(Vec2 curNdc, Vec2 prevNdc)
{
    return Vec2{ (curNdc.x - prevNdc.x) * 0.5f, (curNdc.y - prevNdc.y) * -0.5f };
}
// 速度を書く画素か（不透明度が alphaMin を超える）
inline bool WritesVelocity(float alpha, float alphaMin) { return alpha > alphaMin; }

} // namespace dx12e::vfx::lowres
