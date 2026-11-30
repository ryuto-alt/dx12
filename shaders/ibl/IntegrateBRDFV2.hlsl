// IntegrateBRDFV2.hlsl - BRDF LUT v2（W2-C9 / MH-2）を数値積分（cs_6_0）。出力 64 x 66 RGBA16F。
//   本体 64 x 64（x = N.V、y = roughness。テクセル中心 (i + 0.5)/64）:
//     .r = A, .g = B（height-correlated Smith の split-sum。E_F = F0 A + F90 B）、.b = E_1 = A + B（F0 = 1 の方向アルベド。マルチスキャッタの補償の分母だけ）、
//     .a = シーンの方向アルベド E_sheen(N.V, 粗さ)（V1 の LUT の .b と同じ。V2 の .cso は V1 の LUT を読めないのでここへ載せた）
//   行 64（x = roughness）: .rg = A_avg, B_avg（解析近似 UnoV2AnalyticA / B の半球平均。光の側の E_F と同じ近似で正規化する）、.b = E_1 の半球平均
//   行 65: 予約（0）
// ★CPU の写し = src/renderer/ShadingV2Math.h の IntegrateAB / BuildLutV2（式と標本の取り方を揃えてある）。
// ★環境マップに依らない。IBLBaker は V1 の LUT と一緒に起動時に 1 回焼く（V2 を使うシーンがあるときだけ張る）。
// V1 の IntegrateBRDF.hlsl とは別ファイル（V1 の DXIL 不変）。シーンの積分だけ IntegrateSheen.hlsli を共有する。
#include "IBLCommon.hlsli"
#include "../forward/BrdfExt.hlsli"
#include "IntegrateSheen.hlsli"
// BrdfV2.hlsli の純関数だけを使う（PerFrame の cbuffer を読む関数は UNO_BRDFV2_MATH_ONLY で除外される）
#define UNO_SHADING_V2 1
#define UNO_BRDFV2_MATH_ONLY 1
#include "../forward/BrdfV2.hlsli"

RWTexture2D<float4> g_lut : register(u0);

// (A, B)：層別の格子（u1 = GGX の CDF の中点 x phi = 一様の中点）
float2 IntegrateABV2(float mu, float rough, uint nU, uint nPhi)
{
    const float alpha = rough * rough;
    const float a2 = alpha * alpha;
    const float vx = sqrt(max(0.0, 1.0 - mu * mu));
    float sa = 0.0, sb = 0.0;
    for (uint i = 0u; i < nU; ++i)
    {
        const float u1 = (float(i) + 0.5) / float(nU);
        const float ch = sqrt((1.0 - u1) / (1.0 + (a2 - 1.0) * u1));
        const float sh = sqrt(max(0.0, 1.0 - ch * ch));
        for (uint k = 0u; k < nPhi; ++k)
        {
            const float phi = 6.28318530718 * ((float(k) + 0.5) / float(nPhi));
            const float hx = sh * cos(phi);
            const float voh = vx * hx + mu * ch;
            const float lz = 2.0 * voh * ch - mu;
            if (lz <= 0.0 || voh <= 0.0) continue;
            const float w = 4.0 * UnoV2Vis(lz, mu, alpha) * lz * voh / max(ch, 1.0e-6);
            const float fc = pow(1.0 - saturate(voh), 5.0);
            sa += w * (1.0 - fc);
            sb += w * fc;
        }
    }
    return float2(sa, sb) / float(nU * nPhi);
}

[numthreads(8, 8, 1)]
void CSMainV2(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= 64u || dtid.y >= 66u)
        return;

    float4 outv = float4(0.0, 0.0, 0.0, 0.0);
    if (dtid.y < 64u)
    {
        const float mu = (float(dtid.x) + 0.5) / 64.0;
        const float r  = (float(dtid.y) + 0.5) / 64.0;
        const float2 ab = IntegrateABV2(mu, r, 1024u, 32u);
        outv = float4(ab, ab.x + ab.y, IntegrateSheenValue(max(mu, 1e-3), max(r, 0.07)));
    }
    else if (dtid.y == 64u)
    {
        const float r = (float(dtid.x) + 0.5) / 64.0;
        float a = 0.0, b = 0.0, e = 0.0;
        for (uint i = 0u; i < 256u; ++i)
        {
            const float mu = (float(i) + 0.5) / 256.0;
            const float w  = 2.0 * mu / 256.0;
            a += w * UnoV2AnalyticA(mu, r);
            b += w * UnoV2AnalyticB(mu, r);
        }
        for (uint j = 0u; j < 64u; ++j)
        {
            const float mu = (float(j) + 0.5) / 64.0;
            const float2 ab = IntegrateABV2(mu, r, 64u, 16u);   // E_1 の平均だけ（粗い標本で足りる）
            e += 2.0 * mu / 64.0 * (ab.x + ab.y);
        }
        outv = float4(a, b, e, 0.0);
    }
    g_lut[dtid.xy] = outv;
}
