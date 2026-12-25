// FxPebbles.hlsl - 床の小石と岩。輪の上でゆっくり浮いて回り、合図で弾かれて落ちる。1 点へ吸い込まれ続ける。または、噴き上げられて落ち、跳ねて止まる。混ぜは solid。
//   自作。格子 7 x 5 x 個数。p0〜p4 は FxPebbles.hlsli（床の影は FxPebbleShadow）
//   colorA = 石の色（反射率）, colorB = 光に照らされた面の色, colorC = 赤熱（角の割れ目だけ。出方 2）
#include "FxPebbles.hlsli"
FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid); const uint2 ij = uint2(uv * float2(gGrid.xy) + 0.5f);
    const uint vk = (ij.y == 0u || ij.y == gGrid.y) ? ij.y * 97u : (ij.x % gGrid.x) + ij.y * 97u;   // 継ぎ目と極は同じ点
    const PbRock r = PbMove(i.iid); if (!r.ok) return FxCull(); const uint id = r.id;
    float3 v = FxSphere(uv); v = sign(v) * pow(abs(v), 0.72f);
    v *= (float3(0.7f, 0.5f, 0.65f) + float3(0.5f, 0.45f, 0.5f) * float3(PbRand(id, 21u), PbRand(id, 22u), PbRand(id, 23u))) * (0.72f + 0.56f * PbRand(vk + id * 733u, 24u));
    const float3 lp = v; v = FxAround(v, normalize(float3(PbRand(id, 31u), PbRand(id, 32u), PbRand(id, 33u)) - 0.5f + 1e-3f), PbRand(id, 34u) * FX_TAU + r.spin);
    float3 off = v * (r.sz * 0.5f);
    if (r.pull > 0.0f) { const float3 to = normalize(gP[3].xyz - r.c + 1e-4f); const float k = smoothstep(0.25f, 0.95f, r.pull); off += to * (dot(off, to) * 3.2f * k) - (off - to * dot(off, to)) * (0.45f * k); }   // 吸い込まれる間際は、向きに沿って伸びる
    FxV2P o = FxEmit(r.c + off, v, uv, id);
    o.a = float4(PbRand(id, 41u), PbRand(vk, 43u + id), r.age, r.sz); o.b = float4(lp, PbRand(id, 42u));
    return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    float3 n = cross(ddx(i.wpos), ddy(i.wpos)); n *= rsqrt(max(dot(n, n), 1e-20f)); if (dot(n, MgToCam(i.wpos)) < 0.0f) n = -n;
    const float4 nz = FxNoise3(i.b.xyz * 0.42f + i.b.w, 0.0f);
    const float3 alb = gColA.rgb * (0.65f + 0.7f * i.a.x) * (0.75f + 0.5f * i.a.y) * (0.55f + 0.9f * nz.a);
    float3 c = FxLit(alb, n), own = 0.0f;
    [unroll] for (uint k = 0u; k < 2u; ++k)                                               // 自分の灯りは向きを見る（浮いた石の、光の側だけが明るい）
    {
        if (gOwnPos[k].w <= 0.0f) continue;
        const float3 l = gOwnPos[k].xyz - i.wpos; const float d = length(l), at = saturate(1.0f - d / gOwnPos[k].w);
        own += gOwnCol[k].rgb * (at * at * saturate(dot(n, l / max(d, 1e-3f)) * 0.8f + 0.2f) / FX_PI);
        const float3 vd = MgToCam(i.wpos); const float fr = pow(1.0f - saturate(dot(n, vd)), 2.0f); own += gOwnCol[k].rgb * (at * at * fr * 0.55f * saturate(dot(l / max(d, 1e-3f), n) + 0.55f));   // 灯りを背にしても、輪郭には光が回る
    }
    own *= 1.0f / (1.0f + dot(own, 0.45f));                                               // 光の柱のすぐそばでも、石の色が飛ばない
    c += gColB.rgb * (0.55f + 0.9f * nz.a) * own;
    if (gP[0].x > 1.5f) { const float rim = 1.0f - saturate(dot(n, MgToCam(i.wpos))); c += gColC.rgb * (gP[1].w * rim * rim * smoothstep(0.35f, 0.65f, nz.a) * exp(-i.a.z * (1.6f + 1.4f * i.a.x))); }   // 熱は縁の赤みだけ
    return FxSolid(c);
}
