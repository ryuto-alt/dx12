// FxCircleAsh.hlsl - 終わりに、描かれた線から舞い上がる灰。床の輪と星の線の上から出て、ひらひら回りながら渦を巻いて昇り、赤い縁から消える。混ぜは alpha。
//   自作。格子 1 x 1 x 個数。p0, p1 は FxCircle.hlsli   p2 = 大きさ 最小 m, 最大 m, 昇る速さ m/秒, 寿命 秒
//   colorA = 燃える縁, colorB = 灰の色（反射率）, colorC = 使わない
#include "FxCircle.hlsli"
FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid); const uint id = i.iid; const float r0 = FxRand(id, 1u), r1 = FxRand(id, 2u), r2 = FxRand(id, 3u), a = r0 * FX_TAU;
    static const float k[6] = { 0.985f, 0.94f, 0.855f, 0.77f, 0.335f, 0.25f }; float rr = k[min(uint(pow(r1, 1.4f) * 6.0f), 5u)]; float2 c = float2(cos(a), sin(a)) * rr;
    if (r2 > 0.55f) { const uint s = uint(r1 * 6.999f); const float a0 = float(s * 3u % 7u) * FX_TAU / 7.0f, a1 = float((s + 1u) * 3u % 7u) * FX_TAU / 7.0f; c = lerp(float2(cos(a0), sin(a0)), float2(cos(a1), sin(a1)), r0) * 0.755f; rr = length(c); }
    const float t0 = gP[0].w + (gP[1].x - gP[0].w) * saturate((1.0f - rr) * 0.30f + 0.42f * FxRand(id, 4u)), L = gP[2].w * (0.5f + 0.7f * FxRand(id, 5u)), age = gTime.x - t0, x = age / L;
    if (age < 0.0f || x >= 1.0f) return FxCull();
    const float el = age * age / (age + 0.16f), up = gP[2].z * (0.4f + 0.9f * FxRand(id, 6u)) * el; c = FxRot(c * (1.0f - 0.22f * x), el * (0.5f + 0.5f * r2)) * gP[0].x;
    const float3 p = float3(c.x + 0.10f * el * sin(age * 5.0f + r0 * 30.0f), 0.02f + up, c.y + 0.10f * el * cos(age * 4.3f + r1 * 30.0f));
    const float big = FxRand(id, 7u), sz = lerp(gP[2].x, gP[2].y, big * big * big) * smoothstep(0.0f, 0.08f, age) * (1.0f - 0.6f * x) * gLook.w, sp = age * (2.0f + 5.0f * r1) + r0 * 20.0f;
    const float3 ax = FxAround(float3(1, 0, 0), normalize(float3(r1 - 0.5f, r2, r0 - 0.5f) + 1e-3f), sp), ay = normalize(cross(ax, normalize(float3(r2 - 0.5f, 0.7f, r1 - 0.4f)))); const float3 w = FxToWorld(p); const float2 q = uv * 2.0f - 1.0f;
    FxV2P o = MgEmit(w + (ax * q.x + ay * q.y * (0.35f + 0.5f * r2)) * sz, uv, id); o.nrm = cross(ax, ay); o.a = float4(q, x, r1); return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float2 q = i.a.xy; const float n = FxNoise2(q * 2.6f + i.a.w * 90.0f), f = 1.0f - length(q) * (0.75f + 0.6f * n) - 0.75f * i.a.z * n, px = max(fwidth(f), 1e-3f), a = saturate(f / px + 0.5f);
    const float edge = (1.0f - smoothstep(0.0f, 0.30f, f)) * exp(-i.a.z * 0.9f), glow = exp(-i.a.z * 5.0f);
    return FxMix(gColA.rgb * float3(1.0f, 0.62f, 0.7f) * (edge * 2.2f + glow * 0.5f) * a * FxSoft(i), FxLit(gColB.rgb, normalize(i.nrm)) + FxOwnLight(i.wpos) * gColB.rgb * 0.15f, a * 0.92f * FxSoft(i));
}
