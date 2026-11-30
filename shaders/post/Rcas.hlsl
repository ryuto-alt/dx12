// Rcas.hlsl - TAAU の後の鮮鋭化（W2-BD-B7）。
//   AMD FidelityFX FSR 1 の RCAS（Robust Contrast Adaptive Sharpening。MIT。third_party/NOTICE 参照）を、
//   HDR のリニア値へ直接当てないよう「可逆のトーンマップ x / (1 + max(rgb))」の中で行う（MOD-PI-09）。
//   5 タップの十字 + ノイズの抑制。入力は TAAU の出力（履歴そのもの。履歴は鮮鋭化しない＝帰還させない）。
//   CPU 参照: src/renderer/TaauMath.h（RcasLobeChannel / RcasLobe / RcasResolve / RcasTonemapScale / RcasInverseScale）。
//   定数は CB から来る（con = exp2(-sharpness)、limit = RcasLimit()）。

cbuffer RcasCB : register(b0)
{
    float4 params;   // x = con（ローブの倍率）, y = limit（ローブの下限）, z = 0, w = 0
    uint4  size;     // xy = 出力の px サイズ
}

Texture2D<float4>   gIn  : register(t0);
RWTexture2D<float4> gOut : register(u0);

float3 LoadTm(int2 p)
{
    float3 c = max(gIn.Load(int3(clamp(p, int2(0, 0), int2(size.xy) - 1), 0)).rgb, 0.0);
    return c / (1.0 + max(c.r, max(c.g, c.b)));   // 0..1 へ（可逆）
}

[numthreads(8, 8, 1)]
void CSRcas(uint3 dtid : SV_DispatchThreadID)
{
    if (any(dtid.xy >= size.xy)) return;
    const int2 p = int2(dtid.xy);
    const float4 src = gIn.Load(int3(p, 0));
    const float3 b = LoadTm(p + int2(0, -1));
    const float3 d = LoadTm(p + int2(-1, 0));
    const float3 e = LoadTm(p);
    const float3 f = LoadTm(p + int2(1, 0));
    const float3 h = LoadTm(p + int2(0, 1));

    // ローブ（FSR1 と同じ。チャンネルごとに求めて最大を使う）
    const float3 mn4 = min(min(b, d), min(f, h));
    const float3 mx4 = max(max(b, d), max(f, h));
    const float3 hitMin = min(mn4, e) / (4.0 * max(mx4, 1e-6));
    const float3 hitMax = (1.0 - max(mx4, e)) / (4.0 * mn4 - 4.0);   // peakC = (1, -4)
    const float3 lobeC = max(-hitMin, hitMax);
    float lobe = max(-params.y, min(max(lobeC.r, max(lobeC.g, lobeC.b)), 0.0)) * params.x;

    // ノイズの抑制（FSR_RCAS_DENOISE）: 十字の平均が中心から離れているほど（孤立した点ほど）ローブを弱める
    const float bL = b.b * 0.5 + (b.r * 0.5 + b.g);
    const float dL = d.b * 0.5 + (d.r * 0.5 + d.g);
    const float eL = e.b * 0.5 + (e.r * 0.5 + e.g);
    const float fL = f.b * 0.5 + (f.r * 0.5 + f.g);
    const float hL = h.b * 0.5 + (h.r * 0.5 + h.g);
    float nz = 0.25 * (bL + dL + fL + hL) - eL;
    const float rng = max(max(max(bL, dL), max(eL, fL)), hL) - min(min(min(bL, dL), min(eL, fL)), hL);
    nz = saturate(abs(nz) / max(rng, 1e-6));
    nz = -0.5 * nz + 1.0;
    lobe *= nz;

    const float3 pix = (lobe * (b + d + f + h) + e) / (4.0 * lobe + 1.0);
    // 逆のトーンマップ
    const float m = min(max(pix.r, max(pix.g, pix.b)), 1.0 - 1.0 / 1024.0);
    gOut[p] = float4(max(pix / (1.0 - m), 0.0), src.a);
}
