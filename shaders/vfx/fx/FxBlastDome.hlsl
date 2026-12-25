// FxBlastDome.hlsl - 爆風の先に一瞬できる白い霧のドーム（湿った空気の凝結）。縁が濃く、横に筋が流れる。
//   元: GLSL Studies（Gökay Aydoğan, MIT）vfx_realistic/03_c4_shockwave_condensation_dome
//       https://github.com/gokayfem/glsl-studies  ライセンス文: third_party/licenses/GLSL-Studies-MIT.txt
//   変えた点: レイマーチ → ドームの面 1 枚（縁の濃さは視線との角度で出す）、0.3 秒前後の一瞬に。
//   格子 [48,16], blend alpha
//   p0 = x 終わりの半径 m, y 高さの比, z 濃さ
//   colA.rgb = 霧の地の色
#include "FxCommon.hlsli"

FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid);
    const float3 n = FxDome(uv);
    const float  r = gP[0].x * (0.12f + 0.88f * (1.0f - exp(-3.2f * gTime.y)) / (1.0f - exp(-3.2f)));
    FxV2P o = FxEmit(n * r * float3(1.0f, gP[0].y, 1.0f), n / float3(1.0f, max(gP[0].y, 0.1f), 1.0f), uv, i.iid);
    o.a.xyz = n;
    return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float3 n = normalize(i.a.xyz);
    const float  s0 = FxNoise3(float3(n.x * 0.7f, n.y * 2.6f - gTime.x * 0.25f, n.z * 0.7f) + 0.31f, 0.0f).a;
    const float  s1 = FxNoise3(float3(n.x * 1.9f, n.y * 6.5f, n.z * 1.9f), 0.0f).g;
    const float  rim = 0.10f + 0.90f * FxFresnel(i.nrm, i.wpos, 2.6f);
    const float  streak = smoothstep(0.28f, 0.78f, 0.62f * s0 + 0.38f * s1);
    const float  fade = smoothstep(0.0f, 0.10f, gTime.y) * pow(saturate(1.0f - gTime.y), 1.4f);
    const float  foot = smoothstep(0.0f, 0.10f, n.y);
    const float3 nw = normalize(i.nrm);
    const float3 lit = gColA.rgb * (gAmb.rgb + gSunCol.rgb * (gSunDir.w * (0.45f + 0.35f * dot(nw, gSunDir.xyz)) / FX_PI));
    return FxMix(0.0f, lit, gP[0].z * rim * lerp(0.35f, 1.0f, streak) * fade * lerp(0.4f, 1.0f, foot) * FxSoft(i));
}
