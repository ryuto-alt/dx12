// FxWeldArc.hlsl - 溶接の青白い芯。小さく白く焼き付いた点と、細かく震える光のにじみ。明るさは不規則に揺れるが、暗く落ちきらない（1 秒に 3 回を超える点滅にしない）。
//   自作。格子 [1,1], blend add
//   p0 = 芯の半径 m, にじみの半径 m, 明るさ, 揺れの深さ 0..0.3   p1 = 筋の数の目安, 筋の強さ
//   colA.rgb = 芯の色, colB.rgb = にじみの色
#include "FxMagic.hlsli"
// 台に半分埋まって直線で切れないように、手前へ出して同じ大きさに見せる
FxV2P VSMain(FxVIn i) { const float2 uv = FxGridUv(i.vid); const float3 w = FxToWorld(0.0f); const float R = gP[0].y * gLook.w, dist = length(gCamPos.xyz - w), up = min(R * 1.2f, 0.6f * dist), k = gCamPos.w > 0.5f ? 1.0f : 1.0f - up / max(dist, 1e-3f); FxV2P o = MgEmit(w + MgToCam(w) * up + FxBillboard(uv, R * k, R * k), uv, i.iid); return o; }
float4 PSMain(FxV2P i) : SV_Target
{
    const float2 q = (i.uv * 2.0f - 1.0f) * gP[0].y; const float d = length(q), t = gTime.w, px = length(ddx(q)), r0 = max(gP[0].x, 0.8f * px), an = atan2(q.y, q.x);
    const float f = 1.0f - gP[0].w * (0.5f + 0.5f * FxNoise2(float2(t * 9.0f, 3.0f)) * FxNoise2(float2(t * 31.0f, 7.0f)) * 2.0f - 0.25f);
    const float ray = pow(FxNoise2(float2(an * gP[1].x / FX_TAU * 2.0f + floor(t * 24.0f) * 7.1f, 2.0f)) * 0.6f + 0.4f * FxNoise2(float2(cos(an) * 3.0f + t * 6.0f, sin(an) * 3.0f)), 5.0f) * gP[1].y;
    const float edge = smoothstep(1.0f, 0.3f, d / gP[0].y), core = exp(-d * d / (r0 * r0)) * min(1.0f, gP[0].x / r0 * 1.2f);
    return FxAdd((gColA.rgb * core + gColB.rgb * edge * edge * (0.030f / (1.0f + d * d / (r0 * r0 * 14.0f)) + 0.05f * ray / (1.0f + d * d / (r0 * r0 * 30.0f)))) * (gP[0].z * f * FxSoft(i)));
}
