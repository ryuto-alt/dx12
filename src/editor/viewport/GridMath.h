#pragma once
// ===========================================================================
// ビューポートの床グリッド（W2-A5 / RM-W2B1）の純関数。GPU にも ImGui にも依存しない。
//   ・間隔の丸め（スナップに連動した細線の間隔・主線は 5 倍）
//   ・GG §5.6 のフェード（距離 / 段 / 地平線）の重み
//   ・平面（y = 一定）との交差
//   ・Pristine Grid（Ben Golus）の 1 軸ぶんの被覆率（シェーダ EditorGrid.hlsl と同じ式。試験の参照実装）
//   ・遮蔽の可視度
// シェーダの式を変えるときは、ここと editor_grid_math_test.cpp を同時に直すこと。
// ===========================================================================
#include <algorithm>
#include <cmath>

namespace dx12e::editorgrid
{

// ---- 間隔 ----
inline constexpr float kDefaultMinorM = 0.5f;    // 細線の既定の間隔（m。GG §5.6）
inline constexpr float kMinMinorM     = 0.05f;   // 細線の間隔の下限
inline constexpr float kMaxMinorM     = 10.0f;   // 同上限
inline constexpr float kMajorEvery    = 5.0f;    // 主線は細線の 5 本ごと（0.5m → 2.5m）

// 細線の間隔。snapLinked ならスナップの移動量を [0.05, 10] に丸めた値、そうでなければ既定の 0.5m。
// 0.001 刻みへ丸めて（0.25 は厳密に 0.25）、スナップを 0.1 + 0.2 のような値で入れたときの float の揺れを落とす。
inline float MinorSpacing(float snapTranslate, bool snapLinked)
{
    if (!snapLinked || !(snapTranslate > 0.0f)) return kDefaultMinorM;   // NaN / 0 / 負は既定へ
    const float c = std::clamp(snapTranslate, kMinMinorM, kMaxMinorM);
    return std::round(c * 1000.0f) / 1000.0f;
}
inline float MajorSpacing(float minorSpacing) { return minorSpacing * kMajorEvery; }

// ---- フェード（GG §5.6）----
struct FadeRange { float start; float end; };
inline constexpr FadeRange kMinorFadeM  { 9.0f, 24.0f };    // 細線
inline constexpr FadeRange kMajorFadeM  { 18.0f, 56.0f };   // 主線
inline constexpr FadeRange kOriginFadeM { 40.0f, 90.0f };   // 原点線
inline constexpr float kStepFadeLoPx = 7.0f;                // 画面上のセル幅がこれ未満の段は消す
inline constexpr float kStepFadeHiPx = 14.0f;               // これ以上で全開
inline constexpr float kHorizonFadeLo   = 0.02f;            // |dir.y| がこれ以下で 0
inline constexpr float kHorizonFadeSpan = 0.08f;            // そこから 0.08 かけて 1
inline constexpr float kMinAbsDirY      = 1e-4f;            // これ未満は床に当たらない（捨てる）
inline constexpr float kOcclusionEps    = 0.002f;           // 遮蔽の許容（線形の深度の 0.2%）

inline float Saturate(float x) { return x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x); }
inline float Smoothstep(float e0, float e1, float x)
{
    if (e1 == e0) return x < e0 ? 0.0f : 1.0f;
    const float t = Saturate((x - e0) / (e1 - e0));
    return t * t * (3.0f - 2.0f * t);
}

// 距離のフェード（1 = 全開、end 以遠で 0。start→end で smoothstep）。
inline float DistanceFade(float distM, FadeRange r) { return 1.0f - Smoothstep(r.start, r.end, distM); }
// 段のフェード。cellPx = 画面上のセル幅（= 1 / uvDeriv）。7px 未満で 0、14px 以上で 1。
inline float StepFade(float cellPx) { return Smoothstep(kStepFadeLoPx, kStepFadeHiPx, cellPx); }
// 地平線のフェード。absDirY = |視線の y 成分|（正規化済み）。
inline float HorizonFade(float absDirY) { return Saturate((absDirY - kHorizonFadeLo) / kHorizonFadeSpan); }

// ---- 平面 y = planeY との交差 ----
// 視線 origin + dir * t（dir は正規化済み）。|dir.y| < 1e-4 または t < 0 は false（床に当たらない）。
inline bool IntersectPlaneY(float originY, float dirY, float planeY, float& t)
{
    if (std::fabs(dirY) < kMinAbsDirY) return false;
    const float tt = (planeY - originY) / dirY;
    if (!(tt >= 0.0f)) return false;   // NaN も弾く
    t = tt;
    return true;
}

// ---- Pristine Grid の 1 軸ぶんの被覆率（0..1）----
// uv = セル数単位の座標、uvDeriv = 画面 1px あたりの uv の変化量、linePx = 線の幅（px で一定）。
// 手順: targetWidth = linePx * uvDeriv / drawWidth = clamp(targetWidth, uvDeriv, 0.5) / lineAA = 1.5 * uvDeriv /
//       smoothstep(drawWidth + lineAA, drawWidth - lineAA, gridUV) * saturate(targetWidth / drawWidth) /
//       lerp(…, targetWidth, saturate(2 * uvDeriv - 1))（セルが 2px 未満に詰まったら一様な塗りへ）。
inline float PristineAxis(float uv, float uvDeriv, float linePx)
{
    const float target = linePx * uvDeriv;
    const float drawW  = std::clamp(target, uvDeriv, 0.5f);
    const float lineAA = 1.5f * uvDeriv;
    const float f      = uv - std::floor(uv);
    const float gridUV = 1.0f - std::fabs(f * 2.0f - 1.0f);   // 0 = 線の上、1 = セルの中央
    // smoothstep(a, b, x) with a > b（HLSL と同じ。降順の引数でも (x - a) / (b - a) の式で通る）
    float g = Smoothstep(drawW + lineAA, drawW - lineAA, gridUV);
    g *= Saturate(target / drawW);
    const float k = Saturate(2.0f * uvDeriv - 1.0f);
    return Saturate(g + (target - g) * k);   // 式の上は 1 を超えうる（セルが 1px 未満）。段のフェードで消える領域だが、読む側が壊れないよう丸める
}
// 2 軸の合成（lerp(x, 1, y) = 和集合）。
inline float UnionAxes(float gx, float gy) { return gx + (1.0f - gx) * gy; }

// ---- 遮蔽 ----
// 視点からの線形の深度（グリッドの交点 gridZ と、シーンの深度 sceneZ）から可視度（0..1）を返す。
// 許容 = sceneZ の 0.2% + 1 画素ぶんの傾き（Gather の最小は隣の画素の深度を拾うため）。そこから softZ（1 画素ぶん）で 0 へ落とす。
inline float OcclusionVisibility(float gridZ, float sceneZ, float softZ)
{
    const float soft = softZ > 1e-6f ? softZ : 1e-6f;
    const float over = gridZ - (sceneZ * (1.0f + kOcclusionEps) + soft);
    return Saturate(1.0f - over / soft);
}

} // namespace dx12e::editorgrid
