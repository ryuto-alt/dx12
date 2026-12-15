// ColorShaper.hlsli — Combine-LUT の入力軸（シェーパー）。CombineLut.hlsl（焼く側）と PostProcess.hlsl（引く側）が共有する。
// ★式は src/renderer/ColorPipelineMath.h の ShaperToLinear / LinearToShaper / ShaperToLutCoord の写し（片方を直したら両方直す）。
// lin(u) = 0.18 * 2^((u - 0.5) * 22) - c, c = 0.18 * 2^-11（u = 0 がちょうど 0。上端 u = 1 は約 368.6）

#ifndef COLOR_SHAPER_HLSLI
#define COLOR_SHAPER_HLSLI

// ★LUT の一辺。C++ の color::kLutSize（ColorPipelineMath.h）/ CombineLutPass.cpp の kLutSize と同じにすること。
//   計画書は 32（256KB）だったが、32 では PBR Neutral などの肩の折れ目で ΔE2000 の平均が 0.3 を超えたので 48（864KB）にした。
#define COMBINE_LUT_SIZE 48

static const float kShaperMid   = 0.18;
static const float kShaperStops = 22.0;
static const float kShaperC     = 0.18 / 2048.0;

static float3 UnoShaperToLinear(float3 u)
{
    return kShaperMid * exp2((u - 0.5) * kShaperStops) - kShaperC;
}
static float3 UnoLinearToShaper(float3 x)
{
    return log2((max(x, 0.0) + kShaperC) / kShaperMid) / kShaperStops + 0.5;
}
// u（0..1）→ N 個の格子のテクスチャ座標（テクセルの中心を u = i/(N-1) に合わせる）
static float3 UnoShaperToCoord(float3 u, float n)
{
    return saturate(u) * ((n - 1.0) / n) + 0.5 / n;
}

#endif // COLOR_SHAPER_HLSLI
