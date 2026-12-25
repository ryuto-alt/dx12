// FxShieldFloor.hlsl - シールドが床へ落とす光。触れている輪の荒れた光と、波が通るたびに床へ投げられる六角の影絵。深度から床の位置を戻して塗る。混ぜは alpha。
//   自作。格子 1 x 1。softDistance 0。p0〜p5 は FxShield.hlsli。colorA = 光, colorB = 触れた所の暗いなじみ, colorC = 芯
#include "FxShield.hlsli"
FxV2P VSMain(FxVIn i)
{
    const float R = gP[0].x * 2.6f;
    return MgDecalVS(i, float3(-R, gP[5].x - 0.2f, -R), float3(R, gP[5].x + 0.35f, R));
}
float4 PSMain(FxV2P i) : SV_Target
{
    bool hit; const float3 sw = MgDecalPos(i, hit), p = FxToLocal(sw); if (!hit) discard;
    const float t = gTime.x, R = gP[0].x, r = length(p.xz), rc = sqrt(max(R * R - gP[5].x * gP[5].x, 0.01f));   // 床と球が交わる輪の半径
    const float flat01 = 1.0f - smoothstep(0.03f, 0.10f, abs(p.y - gP[5].x)), far = 1.0f - smoothstep(1.2f, 2.5f, r / R);
    if (flat01 * far <= 0.0f) discard;
    const float3 d = normalize(p); const ShHex h = ShCell(d, gP[0].y); const float px = max(FxFloorPx(p.xz, sw) / max(length(p), 0.1f) * 0.7f * gP[0].y * 2.0f / SH_L, 1e-4f);
    const float4 wp = ShHits(d); const float land = t - ShLand(h.c, h.hash), pop = land > 0.0f ? exp(-land * 6.0f) : 0.0f, end = t - gP[0].w;
    const float live = end > 0.0f ? smoothstep(0.0f, 0.12f, MgFbm(p.xz * 2.2f + 3.0f, 3, 2.4f) + 0.1f - end * 3.2f) : smoothstep(0.05f, 0.25f, t);
    const float n = MgFbm(p.xz * 3.0f + float2(t * 0.35f, -t * 0.2f), 4, 2.4f), hw = (0.02f + 0.07f * MgFbm(p.xz * 1.1f + 9.0f, 3, 2.4f)) + 0.05f * px;
    const float ln = saturate((hw + 0.10f - h.d) / max(px * 1.5f, 0.12f)) * min(1.0f, 0.5f / px);                    // 光の影絵なので、線はぼける
    const float ring = exp(-abs(r - rc) / 0.10f) * (0.25f + 1.1f * n) + 0.35f * exp(-max(r - rc, 0.0f) / 0.45f) * step(rc, r) * (0.4f + 0.6f * n);
    const float ct = end + gP[3].y, crack = ct > 0.0f && end < 0.0f ? smoothstep(0.0f, 0.5f, ct * 13.0f - max(r - rc, 0.0f)) * (0.32f + 0.45f * exp(-ct * 6.0f)) : 0.0f;   // 床の網は、球の根元から外へ走る
    // 破裂の輪: 荒れた前の縁だけが白く細い
    const float2 sk = end > 0.0f ? MgShockRing(p.xz, rc + 0.35f * R + 2.9f * (1.0f - exp(-end * 5.5f)), 0.045f, FxFloorPx(p.xz, sw) * 0.7f, 2.0f) : 0.0f; const float front = sk.x * exp(-max(end, 0.0f) * 9.0f), burst = end > 0.0f ? 2.6f * sk.y * exp(-end * 7.0f) + 1.4f * exp(-end * 30.0f) * exp(-r / R) : 0.0f;
    float3 c = gColA.rgb * (ring * (0.40f + 0.30f * ShPulse()) + ln * (wp.x * 1.1f + pop * 0.5f + crack) * 0.8f + wp.x * 0.16f) * live + gColA.rgb * burst * (0.35f + 0.7f * n) * 0.9f + gColC.rgb * front * 0.85f;
    c += lerp(gColA.rgb, gP[4].rgb, 0.7f) * wp.y * 0.5f;
    return FxMix(c * flat01 * far, gColB.rgb, flat01 * far * live * 0.45f * exp(-abs(r - rc) / 0.16f));
}
