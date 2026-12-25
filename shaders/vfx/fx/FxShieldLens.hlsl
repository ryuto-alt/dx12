// FxShieldLens.hlsl - シールド越しの景色の屈折。縁ほど強く曲がり、波が通る六角は板ごとにずれる。混ぜは distort。
//   自作。格子 64 x 40。p0〜p5 は FxShield.hlsli
#include "FxShield.hlsli"
FxV2P VSMain(FxVIn i)
{
    if (gTime.x > gP[0].w + 0.01f) return FxCull();
    const float2 uv = FxGridUv(i.vid); const float3 n = FxSphere(uv);
    return FxEmit(n * gP[0].x, n, uv, i.iid);
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float3 n = normalize(FxToLocal(i.wpos)), nw = normalize(i.nrm), v = MgToCam(i.wpos); const float mu = dot(nw, v);
    if (mu <= 0.0f) discard;                                                              // 手前の面だけ
    const ShHex h = ShCell(n, gP[0].y); const float4 hp = ShHits(n), hc = ShHits(h.c);
    const float on = smoothstep(0.0f, 0.10f, gTime.x - ShLand(h.c, h.hash)), s = sqrt(saturate(1.0f - mu * mu));
    const float2 rad = float2(dot(nw, gCamRight.xyz), -dot(nw, gCamUp.xyz));              // 画面での外向き（長さ = s）
    const float2 rnd = float2(h.hash - 0.5f, frac(h.hash * 57.31f) - 0.5f);
    const float edge = pow(s, 5.0f) * smoothstep(0.02f, 0.22f, mu), cell = saturate(hc.x + 0.5f * hc.z) + 0.25f * edge, br = ShCrackFront() > 0.0f ? saturate((ShCrackFront() - hp.w) * 2.0f) : 0.0f;
    const float2 off = rad * (0.16f + 1.1f * edge + 0.9f * hp.x + 2.0f * hp.y) + rnd * ((1.5f * cell + 0.8f * br) * smoothstep(0.04f, 0.30f, h.d));   // 六角の縁ではずらさない（線が段にならない）
    return FxDistortRGB(off * (gP[4].w * gLook.w / (FxPxWorld(i.viewZ) * gScreen.y)), on * smoothstep(0.0f, 0.12f, mu), 0.12f);
}
