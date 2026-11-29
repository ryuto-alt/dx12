#pragma once

// TAAU（エンジン内蔵の時間方向アップスケール）の純関数（ヘッダオンリー・GPU 非依存）。UpscalerMath.h は 58 TU から読まれる
// 重ヘッダなので、W2 の新しい純関数はここへ置く（EXEC_W2 BD-B0）。
//   この IF（BD-B0）で本体まで入れるのは PlanRenderSizes だけ。TaauMipBias / TaauReconstructWeight / RcasLimit は BD-B7 が足す。
// tests/upscaler_math_test.cpp で単体検証する。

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

} // namespace dx12e::upscale
