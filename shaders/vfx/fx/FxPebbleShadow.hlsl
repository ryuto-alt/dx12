// FxPebbleShadow.hlsl - 小石と岩が床に落とす接触の影。床に近いほど濃く小さく、浮くと薄く広がる。混ぜは alpha。
//   自作。格子 1 x 1 x 個数（FxPebbles と同じ数・start・duration・p0〜p4）。colorA.a = 濃さ 0..1
#include "FxPebbles.hlsli"
FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid); const PbRock r = PbMove(i.iid); if (!r.ok) return FxCull();
    const float h = max(r.c.y - gP[0].w - r.sz * 0.22f, 0.0f), w = r.sz * 0.72f + 0.16f * h, k = gColA.a * exp(-h * 3.2f) * smoothstep(0.02f, 0.06f, r.sz); if (k < 0.02f) return FxCull();
    const float2 q = uv * 2.0f - 1.0f; FxV2P o = FxEmit(float3(r.c.x + q.x * w, gP[0].w + 0.004f, r.c.z + q.y * w), float3(0, 1, 0), uv, i.iid);
    o.a = float4(q, k, r.sz / max(w, 1e-3f)); return o;
}
float4 PSMain(FxV2P i) : SV_Target { const float r = length(i.a.xy); return FxMix(0.0f, 0.0015f, i.a.z * (1.0f - smoothstep(0.15f, 1.0f, r))); }
