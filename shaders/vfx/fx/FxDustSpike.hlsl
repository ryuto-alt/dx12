// FxDustSpike.hlsl - 弾が当たった瞬間の、針のような土の噴き。1 本ごとに細い帯が一気に伸び、先からほどけて粉になって落ちる。
//   自作。格子 [20,2], instances = 本数, blend alpha, resolution full
//   p0 = x 届く長さ m, y 根元の太さ m, z 伸び切る速さ（1/秒。大きいほど一瞬）, w 重力 m/s2（正の数）
//   p1 = x 主な向き x, y 主な向き y, z 主な向き z, w 主な向きへ集まる割合 0..1
//   p2 = x ほどける細かさ（1 m あたり）, y 消える秒
//   colB.rgb = 土の色（アルベド）
#include "FxCommon.hlsli"

FxV2P VSMain(FxVIn i)
{
    const uint id = i.iid;
    const float2 uv = FxGridUv(i.vid);
    const float a = (float(id) + FxRand(id, 1u)) * 2.39996f, sn = lerp(0.25f, 1.0f, sqrt(FxRand(id, 2u))), cs = sqrt(1.0f - sn * sn);
    float3 d = float3(cos(a) * cs, sn, sin(a) * cs);
    d = normalize(lerp(d, normalize(gP[1].xyz + 1e-4f), gP[1].w * FxRand(id, 3u)));
    const float t = gTime.x - 0.012f * FxRand(id, 4u);
    if (t <= 0.0f) return FxCull();
    const float L = gP[0].x * lerp(0.35f, 1.0f, pow(FxRand(id, 5u), 1.6f)), e = 1.0f - exp(-gP[0].z * t);
    const float tail = 1.0f - exp(-gP[0].z * max(t - 0.045f, 0.0f) * 0.8f);       // 後ろも追いかけて、根元から離れていく
    const float s = lerp(tail, e, uv.x) * L;
    const float3 p = d * s + float3(0.0f, -0.5f * gP[0].w * t * t * (0.4f + 0.6f * uv.x), 0.0f);
    FxV2P o = FxEmit(p, d, uv, id);
    const float wide = gP[0].y * lerp(0.35f, 3.0f, pow(FxRand(id, 6u), 2.0f)) * (0.45f + 0.75f * sin(FX_PI * saturate(0.15f + 0.75f * uv.x))) * (1.0f + 3.0f * t) * gLook.w;
    const float ww = max(wide, 1.6f * FxPxWorld(o.viewZ));
    o.wpos += FxRibbonSide(o.wpos, o.nrm) * ((uv.y * 2.0f - 1.0f) * ww);
    o.pos = mul(float4(o.wpos, 1.0f), gViewProj);
    o.a = float4(s, t, saturate(wide / ww), 0.0f);
    return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float v = i.uv.y * 2.0f - 1.0f, u = i.uv.x, sd = FxRand(i.iid, 7u) * 9.0f;
    const float k = saturate(i.a.y / max(gP[2].y, 1e-3f));
    const float2 q = float2(i.a.x * gP[2].x + sd, v * 0.9f + sd * 3.0f);
    const float n = 0.6f * FxNoise2(q) + 0.4f * FxNoise2(q * float2(2.7f, 1.9f) + 5.0f);
    const float body = pow(1.0f - abs(v), 0.7f) * smoothstep(0.0f, 0.35f, u) * smoothstep(1.05f, 0.45f, u + 0.7f * (n - 0.5f));
    // 先へ行くほど、帯ではなく土の粒の集まりになる（針の束に見せない）
    const float2 gq = float2(i.a.x * 58.0f, v * 7.0f) + sd * 5.0f;
    const float  gr = smoothstep(0.36f, 0.86f, 0.65f * FxNoise2(gq) + 0.35f * FxNoise2(gq * 2.3f + 3.0f)), tipk = smoothstep(0.12f, 0.75f, u);
    const float  mixn = lerp(1.0f, 0.10f + 1.9f * gr, tipk) * (0.55f + 0.9f * FxRand(i.iid, 9u));
    const float A = smoothstep(0.10f + 0.75f * k, 0.40f + 0.75f * k, body * (0.15f + 1.5f * n) * mixn) * i.a.z * (1.0f - smoothstep(0.7f, 1.0f, k));
    if (A < 0.003f) discard;
    const float3 lit = FxLit(gColB.rgb * ((0.7f + 0.6f * n) * lerp(1.0f, 0.62f, tipk * gr) * (0.65f + 0.6f * FxRand(i.iid, 8u))), normalize(float3(0.0f, 0.8f, 0.0f) + i.nrm * 0.2f - gCamFwd.xyz * 0.4f)) + gColB.rgb * FxOwnLight(i.wpos) * 0.2f;
    return FxAlpha(lit, A * FxSoft(i));
}
