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

// 遮蔽解除の判定（TaaV2.hlsl の IsDisoccluded と同じ式）: 期待の線形深度を、履歴の位置の 3x3 の前フレーム線形深度の [最小, 最大] と比べる。
// 奥へ外れた = 手前の物が退いた。手前へ外れた画素は、動いているとき（velPx >= 0.02）だけ捨てる。
inline bool IsDisoccluded(float expectedZ, float zMin, float zMax, float relDepth, float velPx)
{
    return expectedZ > zMax * (1.0f + relDepth) || (expectedZ < zMin * (1.0f - relDepth) && velPx >= 0.02f);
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
inline u64 TaaV2HistoryBytes(u32 w, u32 h) { return u64(w) * h * (8u + 2u) * 2u; }   // TAAU のときは (w, h) に表示解像度を渡す

// ---------------------------------------------------------------------------
// W2-BD-B7: TAAU（TaaV2.hlsl の TAAU 版）と RCAS（Rcas.hlsl）の CPU 参照。
//   シェーダを書き換えたらここも合わせる（tests/taau_math_test.cpp が検算する）。
// ---------------------------------------------------------------------------

// ミップバイアス（TAAU のフレーム）= log2(内部 / 表示) + mipBiasOffset（TaaV2::mipBiasOffset。既定 -0.5）。
//   DLSS の TextureMipBias は log2(r/d) - 1.0。差は (-1.0) - mipBiasOffset で、既定ならどの比でもちょうど 0.5 段（TAAU が甘い側）。
//   理由: 自前の TAAU は DLSS ほど高周波を履歴で抑えられない。値は flicker の指標で決め直す。
inline float TaauMipBias(u32 renderW, u32 outW, float mipBiasOffset = -0.5f)
{
    if (renderW == 0 || outW == 0) return 0.0f;
    return static_cast<float>(std::log2(static_cast<double>(renderW) / static_cast<double>(outW))) + mipBiasOffset;
}

// TAAU の再構成の核の距離の倍率（TaaV2.hlsl の TAAU_KS と同じ値）。設計の式は w = exp(-2.29 d²)（d = 内部 px）だが、内部 0.67 倍では
// その核が広くて表示解像度で眠くなる。taa_torture_fx の FLIP（tools/bench/taau_eval.mjs）で 1.0 / 1.5 / 2.0 を比べ、1.5 を採った
// （thin_wire の領域の FLIP が 1.0 に対して約 15% 良い。2.0 は 1.5 と同等で時間方向のノイズが増えるので採らない）。
inline constexpr float kTaauKernelScale = 1.5f;
// TAAU の再構成の重み。d2 = ジッタを打ち消した距離（内部 px）の 2 乗。
inline float TaauReconstructWeight(float d2) { return ReconstructWeight(d2 * kTaauKernelScale * kTaauKernelScale); }
// d = 0.5（内部 px。画素の端）での重み。混ぜる比率の基準（W_ref）。
inline float TaauWeightRef() { return TaauReconstructWeight(0.25f); }

// 出力画素 o（0 始まり）の中心を、内部の画素座標（左上の角が 0。画素 i の中心は i + 0.5）へ写す。
inline float TaauOutputToInput(u32 o, u32 renderDim, u32 outDim)
{
    return (static_cast<float>(o) + 0.5f) * (static_cast<float>(renderDim) / static_cast<float>((std::max)(outDim, 1u)));
}

struct TaauTap { int dx, dy; float w; };   // 3x3 の中心画素からの差と、再構成の重み（正規化前）
struct TaauGather
{
    int   i0x = 0, i0y = 0;     // 中心の内部画素（ジッタを打ち消した位置が出力の中心に最も近い画素）
    TaauTap taps[9];
    float wSum = 0.0f;          // 9 タップの重みの合計
    float wCenter = 0.0f;       // 中心画素の重み
};
// 1 画素ぶんの 3x3 の再構成（TaaV2.hlsl の TAAU 版と同じ式）。
//   qx, qy = TaauOutputToInput の結果（内部 px・角が 0）、jx, jy = ジッタ（内部 px。内容は +x / +y の向きへずれる）。
//   画素 i の本当の位置は i + 0.5 - jitter。中心は floor(q + jitter)（その位置が q に最も近い画素）。
inline TaauGather TaauGatherWeights(float qx, float qy, float jx, float jy)
{
    TaauGather g;
    g.i0x = static_cast<int>(std::floor(qx + jx));
    g.i0y = static_cast<int>(std::floor(qy + jy));
    int n = 0;
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x)
        {
            const float dx = (static_cast<float>(g.i0x + x) + 0.5f - jx) - qx;
            const float dy = (static_cast<float>(g.i0y + y) + 0.5f - jy) - qy;
            const float w = TaauReconstructWeight(dx * dx + dy * dy);
            g.taps[n++] = TaauTap{ x, y, w };
            g.wSum += w;
            if (x == 0 && y == 0) g.wCenter = w;
        }
    return g;
}
// 正規化した重み（合計 1）。シェーダは Σ(c·w) / Σw で同じことをしている。
inline float TaauNormalizedWeight(const TaauGather& g, int tap) { return g.wSum > 0.0f ? g.taps[tap].w / g.wSum : 0.0f; }
// 混ぜる比率 α = (1 - feedback) * saturate(W_center / W_ref)。近くに今のサンプルが無い画素ほど遅く蓄積する。履歴が無効 / 遮蔽解除は 1。
inline float TaauAlpha(float feedback, float wCenter, bool historyValid)
{
    if (!historyValid) return 1.0f;
    return (1.0f - feedback) * std::clamp(wCenter / TaauWeightRef(), 0.0f, 1.0f);
}

// RCAS（FidelityFX FSR1 の FsrRcas。MIT）。
inline constexpr float kRcasLimit = 0.25f - (1.0f / 16.0f);   // ローブの下限（FSR_RCAS_LIMIT）
inline float RcasLimit() { return kRcasLimit; }
// 鮮鋭化の強さ（stops。0 = 最も強い）→ ローブの倍率 exp2(-sharpness)。
inline float RcasConstant(float sharpnessStops) { return std::exp2(-(std::max)(sharpnessStops, 0.0f)); }
// 可逆のトーンマップ（HDR のリニアへ直接鮮鋭化を当てない）。x / (1 + max(rgb)) とその逆 x / (1 - max(rgb'))。
inline float RcasTonemapScale(float maxRgb) { return 1.0f / (1.0f + (std::max)(maxRgb, 0.0f)); }
inline float RcasInverseScale(float maxRgbMapped) { return 1.0f / (std::max)(1.0f - maxRgbMapped, 1.0f / 1024.0f); }
// 1 チャンネルのローブ（FSR1 と同じ。b/d/f/h = 上・左・右・下、e = 中心。0..1 に写した値）。戻り値は 0 以下。
inline float RcasLobeChannel(float b, float d, float e, float f, float h)
{
    const float mn4 = (std::min)((std::min)(b, d), (std::min)(f, h));
    const float mx4 = (std::max)((std::max)(b, d), (std::max)(f, h));
    const float hitMin = (std::min)(mn4, e) / (4.0f * (std::max)(mx4, 1e-6f));
    const float hitMax = (1.0f - (std::max)(mx4, e)) / (4.0f * mn4 - 4.0f);   // peakC = (1, -4)
    return (std::max)(-hitMin, hitMax);
}
// 最終のローブ（3 チャンネルの最大を 0 以下へ、下限 -RcasLimit、× con）。
inline float RcasLobe(float lobeR, float lobeG, float lobeB, float con)
{
    return (std::max)(-RcasLimit(), (std::min)((std::max)((std::max)(lobeR, lobeG), lobeB), 0.0f)) * con;
}
// 出力 = (lobe * (b + d + f + h) + e) / (4 lobe + 1)
inline float RcasResolve(float lobe, float b, float d, float e, float f, float h)
{
    return (lobe * (b + d + f + h) + e) / (4.0f * lobe + 1.0f);
}

} // namespace dx12e::upscale
