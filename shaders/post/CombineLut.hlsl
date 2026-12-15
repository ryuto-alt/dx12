// CombineLut.hlsl — Combine-LUT（W3-B4 / B5）。32^3 RGBA16F の 3D テクスチャへ「白の補正 / 色温度 → ACEScg グレーディング →
// トーンマップ → 表示の符号化」を焼く compute。uber（PostProcess.hlsl）は露出を掛けた後のシーン色をシェーパーで写して 1 回引くだけ。
// ★式は ColorGrading.hlsli → src/renderer/ColorPipelineMath.h / ColorPipeline.h（CPU の基準）の写し。
// ルートシグネチャ: b0 = CombineLutCB（root CBV）/ t0 = Uno DRT の 65^3 の表（tonemapper=7 のとき。それ以外は 1^3 のダミー）/ u0 = 出力 / s0 = linear clamp。
#include "ColorGrading.hlsli"

// ★C++ の CombineLutCB（renderer/CombineLutParams.h）と同じ並び（432 バイト = 27 float4）
cbuffer CombineLutCB : register(b0)
{
    float4 wb0;          // 白の補正 / 色温度の 3x3（行ごと。xyz）
    float4 wb1;
    float4 wb2;
    int4   modes;        // x=tonemapper, y=gradeOn, z=agxLook, w=_
    float4 film0;        // slope, toe, shoulder, blackClip
    float4 film1;        // whiteClip, _, _, _
    float4 weights;      // shadowsMax, highlightsMin, highlightsMax, _
    float4 cc[20];       // [領域 * 5 + 項目] 領域: 0 Global / 1 Shadows / 2 Midtones / 3 Highlights、項目: 0 彩度 / 1 コントラスト / 2 ガンマ / 3 ゲイン / 4 オフセット
};

Texture3D<float4>   gDrt : register(t0);
RWTexture3D<float4> gLut : register(u0);
SamplerState        gSamp : register(s0);

static float3 CcCombine(int region, int item)
{
    // Global と領域の積（Offset だけ和）
    const float3 g = cc[0 * 5 + item].xyz;
    const float3 r = cc[region * 5 + item].xyz;
    return (item == 4) ? (g + r) : (g * r);
}

static float3 GradeAp1(float3 c)
{
    const float luma = dot(c, kAp1Y);
    const float ws = 1.0 - UnoSmoothstep(0.0, weights.x, luma);
    const float wh = UnoSmoothstep(weights.y, weights.z, luma);
    const float wm = 1.0 - ws - wh;
    const float3 s = UnoCcRegion(c, luma, CcCombine(1, 0), CcCombine(1, 1), CcCombine(1, 2), CcCombine(1, 3), CcCombine(1, 4));
    const float3 m = UnoCcRegion(c, luma, CcCombine(2, 0), CcCombine(2, 1), CcCombine(2, 2), CcCombine(2, 3), CcCombine(2, 4));
    const float3 h = UnoCcRegion(c, luma, CcCombine(3, 0), CcCombine(3, 1), CcCombine(3, 2), CcCombine(3, 3), CcCombine(3, 4));
    return s * ws + m * wm + h * wh;
}

// 1 格子点: 露出後のリニア Rec.709 → 表示（符号化後）の値
static float3 EvalPipeline(float3 sceneLin)
{
    const int tm = modes.x;
    float3 v = sceneLin;
    const bool gradeOn = (modes.y != 0);
    if (gradeOn)
    {
        v = float3(dot(wb0.xyz, v), dot(wb1.xyz, v), dot(wb2.xyz, v));   // 白の補正 / 色温度（リニア Rec.709）
    }
    float3 ap1 = float3(0, 0, 0);
    if (gradeOn || tm == 7)
    {
        ap1 = mul(kRec709ToAp1, v);
        if (gradeOn)
        {
            ap1 = GradeAp1(ap1);
            v = mul(kAp1ToRec709, ap1);
        }
    }

    if (tm == 7)
    {
        // Uno DRT: 入力は AP1 のリニアを同じシェーパーで符号化して 65^3 の表を引く。出力は表示のリニア Rec.709（nit / 100）
        const float3 uvw = UnoShaperToCoord(UnoLinearToShaper(max(ap1, 0.0)), (float)DRT_TABLE_SIZE);
        const float3 dispLin = gDrt.SampleLevel(gSamp, uvw, 0).rgb;
        return UnoEncodeForDisplay(dispLin, tm);
    }
    v = max(v, 0.0);
    if (tm == 0) return pow(UnoAcesFilm(v), 1.0 / 2.2);
    if (tm == 1) return UnoTonemapAgxMinimal(v);                 // S 字の出力は表示(ガンマ)空間のまま（従来の ID 1）
    if (tm == 2) return pow(v, 1.0 / 2.2);
    if (tm == 6) return UnoEncodeForDisplay(UnoAgxFullLinear(v, modes.z), tm);
    return UnoToneMapNew(tm, v, film0, film1.x);                 // 3 = UE Filmic / 4 = 線形 / 5 = PBR Neutral（sRGB の OETF 込み）
}

[numthreads(4, 4, 4)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    if (any(id >= (uint)COMBINE_LUT_SIZE)) return;
    const float3 u = float3(id) / (float)(COMBINE_LUT_SIZE - 1);
    const float3 lin = UnoShaperToLinear(u);
    gLut[id] = float4(EvalPipeline(lin), 1.0);
}
