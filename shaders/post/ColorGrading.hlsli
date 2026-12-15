// ColorGrading.hlsli — Combine-LUT（W3-B4 / B5）の色の関数。CombineLut.hlsl が include する。
// ★式は src/renderer/ColorPipelineMath.h（CPU の基準）の写し。片方を直したら両方直すこと
//   （Tonemap.hlsli と PhotometricMath.h と同じ流儀。tests/color_pipeline_test.cpp と tests/tonemap_gpu_test.cpp が突き合わせる）。
// ★ACESFilm / TonemapAgX（ID 0 / 1）は PostProcess.hlsl の static 関数の写し（uber 側は 1 命令も変えないので、ここに複製した）。
//   PostProcess.hlsl の側を直したらここも直す（tonemap_gpu_test が ID 0 / 1 のずれを拾う）。
// 色の並び（1 格子点）: 白の補正 / 色温度（CB の 3x3）→ AP1 → ColorCorrect（Global × 領域）→ トーンマッパの入力空間 → トーンマップ
//   → 符号化（EncodeForDisplay）。出力は表示（符号化後）の値。

#ifndef COLOR_GRADING_HLSLI
#define COLOR_GRADING_HLSLI

#include "Tonemap.hlsli"
#include "ColorShaper.hlsli"

#define DRT_TABLE_SIZE   65

// ---- 色空間の行列（ColorPipelineMath.h と同じ値。mul(M, v) の列ベクトル規約）----
static const float3x3 kRec709ToAp1 = float3x3(
    0.613097402338, 0.339523146239, 0.047379451323,
    0.070193722514, 0.916353878972, 0.013452398515,
    0.020615592887, 0.109569772923, 0.869814634190);
static const float3x3 kAp1ToRec709 = float3x3(
     1.7050509927, -0.6217921207, -0.0832588720,
    -0.1302564175,  1.1408047366, -0.0105483191,
    -0.0240033568, -0.1289689761,  1.1529723329);
static const float3 kAp1Y = float3(0.2722287168, 0.6740817658, 0.0536895174);

// ---- ColorCorrect（UE と同じ式。AP1 上）----
static float3 UnoCcRegion(float3 c, float luma, float3 sat, float3 con, float3 gam, float3 gain, float3 off)
{
    c = max(luma + (c - luma) * sat, 0.0);                 // 彩度
    c = pow(max(c / 0.18, 1e-30), con) * 0.18;            // コントラスト（0.18 を軸。pow(0, 0) = NaN を避ける下限）
    c = pow(c, 1.0 / max(gam, 1e-4));                      // ガンマ
    return c * gain + off;                                  // ゲイン / オフセット
}

static float UnoSmoothstep(float e0, float e1, float x)
{
    if (e1 <= e0) return (x >= e1) ? 1.0 : 0.0;
    const float t = saturate((x - e0) / (e1 - e0));
    return t * t * (3.0 - 2.0 * t);
}

// ---- 従来のトーンマップ（ID 0 / 1 / 2 の写し。戻り値 = 表示(ガンマ)空間の値）----
static float3 UnoAcesFilm(float3 x)
{
    const float a = 2.51, b = 0.03, c = 2.43, d = 0.59, e = 0.14;
    return saturate((x * (a * x + b)) / (x * (c * x + d) + e));
}
static float3 UnoAgxContrast(float3 x)
{
    float3 x2 = x * x;
    float3 x4 = x2 * x2;
    return 15.5 * x4 * x2 - 40.14 * x4 * x + 31.96 * x4
         - 6.868 * x2 * x + 0.4298 * x2 + 0.1191 * x - 0.00232;
}
static float3 UnoTonemapAgxMinimal(float3 val)
{
    const float3x3 agxMat = float3x3(
        0.842479062253094,  0.0784335999999992, 0.0792237451477643,
        0.0423282422610123, 0.878468636469772,  0.0791661274605434,
        0.0423756549057051, 0.0784336,          0.879142973793104);
    const float3x3 agxMatInv = float3x3(
         1.19687900512017,   -0.0980208811401368, -0.0990297440797205,
        -0.0528968517574562,  1.15190312990417,   -0.0989611768448433,
        -0.0529716355144438, -0.0980434501171241,  1.15107367264116);
    const float minEv = -12.47393;
    const float maxEv = 4.026069;
    val = mul(agxMat, max(val, 0.0));
    val = clamp(log2(val), minEv, maxEv);
    val = (val - minEv) / (maxEv - minEv);
    val = UnoAgxContrast(val);
    val = mul(agxMatInv, val);
    return saturate(val);
}

// ---- AgX 完全版（ID 6）。ColorPipelineMath.h の AgxFullDisplayLinear の写し ----
// inset / outset の行列は tools/color/agx_matrices.py --cpp の出力（自作のパラメータ。第三者の値は使っていない）。
// 入力 = リニア Rec.709、出力 = 表示のリニア Rec.709（符号化の前）。
static float3 UnoAgxFullLinear(float3 c, int look)
{
    const float3x3 kIn = float3x3(
        0.547936717526, 0.335329836893, 0.116784846350,
        0.095569025523, 0.870879967020, 0.033538193911,
        0.031642215104, 0.115561982939, 0.852593543887);
    const float3x3 kOut = float3x3(
         1.739214520500, -0.669239491902, -0.070134018576,
        -0.148082477619,  1.235431086646, -0.087325691762,
        -0.066877123885, -0.152673210755,  1.219790355810);
    const float minEv = -12.47393;
    const float maxEv = 4.026069;
    float3 v = mul(kIn, max(c, 0.0));
    v = clamp(log2(max(v, 1e-10)), minEv, maxEv);
    v = (v - minEv) / (maxEv - minEv);
    v = UnoAgxContrast(v);
    if (look != 0)
    {
        // ASC CDL（slope / offset / power / saturation）。look 1 = Punchy / 2 = Golden
        float3 slope = float3(1.0, 1.0, 1.0);
        float  power = 1.35, sat = 1.4;
        if (look == 2) { slope = float3(1.0, 0.9, 0.5); power = 0.8; sat = 1.3; }
        v = pow(max(v * slope, 0.0), power);
        const float y = dot(v, float3(0.2126729, 0.7151522, 0.0721750));   // Rec.709 の輝度係数（ColorPipelineMath.h の Luma709）
        v = y + (v - y) * sat;
    }
    v = mul(kOut, max(v, 0.0));
    return pow(max(v, 0.0), 2.2);   // AgX の S 字の出力は 2.2 の見た目の空間 → リニアへ
}

// ---- 表示の符号化（LUT の最後の関数。PQ / scRGB の分岐は W 後半の PI-12 がここへ足す）----
// 0〜2 は pow(1/2.2)、3 以降は sRGB の OETF（Tonemap.hlsli の決まりと同じ）。
static float3 UnoEncodeForDisplay(float3 rgbDisplayLinear, int tm)
{
    if (tm <= 2) return pow(max(rgbDisplayLinear, 0.0), 1.0 / 2.2);
    return UnoLinearToSrgb(rgbDisplayLinear);
}

#endif // COLOR_GRADING_HLSLI
