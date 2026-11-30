#pragma once

// TAAU（エンジン内蔵の時間方向アップスケール）の純関数（ヘッダオンリー・GPU 非依存）。UpscalerMath.h は 58 TU から読まれる
// 重ヘッダなので、W2 の新しい純関数はここへ置く（EXEC_W2 BD-B0）。
//   この IF（BD-B0）で本体まで入れるのは PlanRenderSizes だけ。TaauMipBias / TaauReconstructWeight / RcasLimit は BD-B7 が足す。
// tests/upscaler_math_test.cpp で単体検証する。

#include "renderer/TaaSettings.h"
#include "renderer/UpscalerMath.h"

#include <algorithm>
#include <cmath>

namespace dx12e::upscale
{

struct RenderPlanIn
{
    u32   dispW = 1, dispH = 1;       // 表示矩形（ポスト後段の出力）
    Kind  kind = Kind::Taa;           // 実際に動く方式（DLSS が使えず縮退した後の値。Dlss は「今動く」ときだけ渡す）
    u32   dlssRenderW = 0, dlssRenderH = 0;   // kind == Dlss のとき、NGX が答えた内部解像度
    float renderScale = 1.0f;         // 空間レンダースケール（Taa / Off の経路。0.25..1.0 へ clamp）
    float taauScale = 0.67f;          // kind == Taau の内部解像度の比（0.33..1.0 へ clamp）
};

struct RenderPlanOut
{
    u32 renderW = 16, renderH = 16;   // 内部解像度（G-Buffer・深度・速度・SSAO/SSR/GI/RT/フォグ）
    u32 postW = 16,   postH = 16;     // ポスト解像度（uber・ブルーム・DoF …）
};

// Application::ComputeRenderSizes（ApplicationPipeline.cpp）と同じ結果を返す純関数（C が 10 日目に置き換える。RQ-C8）。
//   DLSS : ポスト = 表示（最小 16）、内部 = NGX の答え（最小 16）。空間スケールは使わない。
//   TAAU : ポスト = 表示（最小 16）、内部 = 表示 × taauScale（四捨五入・最小 16・表示を超えない）。
//   それ以外（Taa / 空間スケール）: 内部 = 表示 × renderScale（四捨五入・最小 16）、ポスト = 内部。
inline RenderPlanOut PlanRenderSizes(const RenderPlanIn& in)
{
    const u32 dw = (std::max)(in.dispW, 1u);
    const u32 dh = (std::max)(in.dispH, 1u);
    RenderPlanOut o;
    if (in.kind == Kind::Dlss)
    {
        o.postW = (std::max)(16u, dw);
        o.postH = (std::max)(16u, dh);
        o.renderW = (std::max)(16u, in.dlssRenderW);
        o.renderH = (std::max)(16u, in.dlssRenderH);
        return o;
    }
    if (in.kind == Kind::Taau)
    {
        const double s = std::clamp(static_cast<double>(in.taauScale), 0.33, 1.0);
        o.postW = (std::max)(16u, dw);
        o.postH = (std::max)(16u, dh);
        o.renderW = std::clamp(static_cast<u32>(std::lround(static_cast<double>(dw) * s)), 16u, o.postW);
        o.renderH = std::clamp(static_cast<u32>(std::lround(static_cast<double>(dh) * s)), 16u, o.postH);
        return o;
    }
    const float s = std::clamp(in.renderScale, 0.25f, 1.0f);
    o.renderW = (std::max)(16u, static_cast<u32>(std::lround(static_cast<double>(dw) * s)));
    o.renderH = (std::max)(16u, static_cast<u32>(std::lround(static_cast<double>(dh) * s)));
    o.postW = o.renderW;
    o.postH = o.renderH;
    return o;
}

// ---------------------------------------------------------------------------
// W2-BD-B2: TAA v2（shaders/post/TaaV2.hlsl）の純関数の CPU 参照。しきい値は TaaV2 の欄（CB で渡す）から来る。
//   tests/taa_v2_math_test.cpp が、HLSL と同じ式をここで検算する（シェーダを書き換えたらここも合わせる）。
// ---------------------------------------------------------------------------
inline constexpr float kStabilityLumaRel = 0.05f;   // 安定とみなす輝度の相対差（CB の stableLumaRel へ入れる。シェーダに直書きしない）
inline constexpr float kReactiveDenomMin = 0.05f;   // リアクティブの差分の分母の下限（CB の reactiveDenomMin へ入れる）

// Blackman-Harris の Gauss 近似（Karis 2014）。d2 = ジッタを打ち消した距離（px）の 2 乗。
inline float ReconstructWeight(float d2) { return std::exp(-2.29f * d2); }

// 差分方式のリアクティブ（ReactiveMask.hlsl）。maxAbsDiff = max_rgb(|post - pre|)、maxPost = max_rgb(post)。
inline float ReactiveFromDiff(float maxAbsDiff, float maxPost, const TaaV2& v)
{
    const float d = maxAbsDiff / (std::max)(maxPost, kReactiveDenomMin);
    const float r = std::clamp(d * v.reactiveScale, 0.0f, 1.0f);
    if (r < v.reactiveThreshold) return 0.0f;
    return (std::min)(r, v.reactiveMax);
}

// 遮蔽解除の判定: 期待の線形深度と前フレームの線形深度の相対差。
inline bool IsDisoccluded(float expectedZ, float prevZ, float relDepth)
{
    return std::fabs(expectedZ - prevZ) / (std::max)(expectedZ, 1e-6f) > relDepth;
}

// 安定度の更新。履歴の輝度と現在の輝度が相対 kStabilityLumaRel 未満で一致すれば +1/stableFrames、違えば半分。
inline float NextStability(float s, float lumaCur, float lumaHist, float stableFrames)
{
    const float rel = std::fabs(lumaCur - lumaHist) / (std::max)(lumaCur, 1e-3f);
    return rel < kStabilityLumaRel ? (std::min)(s + 1.0f / (std::max)(stableFrames, 1.0f), 1.0f) : s * 0.5f;
}

// 分散クリップの γ（安定した画素ほど締める）。
inline float StableGamma(float varianceGamma, float stableGammaMin, float s)
{
    return varianceGamma + (stableGammaMin - varianceGamma) * std::clamp(s, 0.0f, 1.0f);
}

// 履歴の比率。速い画素ほど fMin へ、リアクティブ分だけ減らす。遮蔽解除は 0。
inline float FeedbackV2(float fMax, float fMin, float velPx, float velFeedbackPx, float reactive, bool disoccluded)
{
    if (disoccluded) return 0.0f;
    const float t = std::clamp(velPx / (std::max)(velFeedbackPx, 1e-3f), 0.0f, 1.0f);
    return (fMax + (fMin - fMax) * t) * (1.0f - std::clamp(reactive, 0.0f, 1.0f));
}

// v2 の履歴（RGBA16F 2 枚 + prevZ R16F 2 枚）の VRAM（native のとき）。
inline u64 TaaV2HistoryBytes(u32 w, u32 h) { return u64(w) * h * (8u + 2u) * 2u; }

} // namespace dx12e::upscale
