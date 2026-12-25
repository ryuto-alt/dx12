// FxRiftFloor.hlsl - 門の足元。中の世界の光が床へこぼれ、焦げた筋が門へ向かって走り、砂の筋が吸い込まれていく。深度から床の位置を戻して塗る。混ぜは alpha。
//   自作。格子 1 x 1。softDistance 0。p0, p1 は FxRift.hlsli（原点は門の中心）
//   p2 = 床の高さ m（ローカル）, 光の届く長さ m, 砂の筋の強さ, 焦げの濃さ 0..1
//   colorA = 中の世界の光, colorB = 焦げ, colorC = 縁のプラズマの照り返し
#include "FxRift.hlsli"
FxV2P VSMain(FxVIn i) { const float R = gP[2].y * 1.15f; return MgDecalVS(i, float3(-R, gP[2].x - 0.15f, -R), float3(R, gP[2].x + 0.3f, R)); }
float4 PSMain(FxV2P i) : SV_Target
{
    bool hit; const float3 wp = MgDecalPos(i, hit), p = FxToLocal(wp); if (!hit) discard;
    const float t = gTime.x, k = saturate(RfAxes().x / max(gP[0].x, 1e-3f)), flat01 = 1.0f - smoothstep(0.03f, 0.10f, abs(p.y - gP[2].x)), hitT = step(gP[0].z, t) * exp(-max(t - gP[0].z, 0.0f) * 5.0f);
    const float2 q = float2(p.x / (1.0f + 0.35f * abs(p.z)), p.z); const float r = length(float2(p.x * 0.85f, p.z)), a = atan2(p.z, p.x * 0.85f + 1e-6f), far = 1.0f - smoothstep(0.55f, 1.0f, r / gP[2].y);
    if (flat01 * far <= 0.0f) discard;
    const float2 dir = float2(cos(a), sin(a)); const float px = max(FxFloorPx(p.xz, wp) * 0.7f, 1e-4f);
    // こぼれた光: 門の幅の帯が手前と奥へ広がる
    const float spill = exp(-pow(q.x / (gP[0].x * 0.85f), 2.0f)) * exp(-abs(p.z) / (gP[2].y * 0.36f)) * k, n = MgFbm(p.xz * 1.7f + float2(0, t * 0.3f), 3, 2.2f);
    // 吸い込まれる筋: 角度の細かいノイズを、半径の向きへ流す（縞にならないよう、細い筋は画素より細くしない）
    const float an = 7.0f, s0 = FxNoise3(float3(dir * an * 0.13f + 0.2f, log(r + 0.25f) * 0.55f + t * 0.42f), 0.0f).b, s1 = FxNoise3(float3(dir * an * 0.36f, log(r + 0.25f) * 0.8f + t * 0.75f), saturate(px * 60.0f) * 2.0f).b;
    const float sand = smoothstep(0.55f, 0.88f, s0 * 0.55f + s1 * 0.55f) * gP[2].z * k * smoothstep(0.1f, 0.6f, r);
    // 焦げと、その中に残る赤い筋
    const float rad = MgFbm(dir * 3.4f + 7.0f, 3, 2.4f), sc = saturate(1.25f - length(float2(p.x / (gP[0].x * 0.95f), p.z / 0.55f)) * (0.75f + 0.75f * rad) + 0.35f * (n - 0.5f)), ember = smoothstep(0.62f, 0.82f, FxNoise3(float3(p.xz * 0.55f, 0.4f + t * 0.03f), 0.0f).b) * sc;
    float3 c = gColA.rgb * spill * (0.16f + 0.20f * n) * (0.80f + 2.2f * max(RfSurge(), 0.0f)) + (gColA.rgb * 0.5f + 0.1f) * sand * (1.0f + 1.6f * max(RfSurge(), 0.0f)) * (0.25f + 0.75f * exp(-r * 0.8f)) + gColC.rgb * (ember * 0.9f * k + exp(-abs(p.z) * 7.0f) * exp(-pow(p.x / 0.5f, 2.0f)) * (0.25f * smoothstep(0.02f, 0.45f, t) + 1.8f * hitT) * (0.5f + n));
    // 門が膨らむ拍に合わせて、縁の橙が床へ照り返し、足元の割れ目の中が光る。割れ目は太さのある等高線（画素より細くしない）
    const float su = max(RfSurge(), 0.0f), foot = exp(-length(float2(p.x / (gP[0].x * 1.25f), p.z / 0.75f)) * 0.9f), opened = smoothstep(0.0f, 0.25f, t - gP[0].z);
    const float cf = MgFbm(p.xz * 1.55f + float2(4.0f, 9.0f), 3, 2.3f), wc = FxNoise2(p.xz * 2.3f + 5.0f), hw = 0.004f + 0.017f * wc * foot, slope = 0.62f;   // slope = cf の 1 m あたりの変化のめやす
    const float cd = abs(cf - 0.5f) / slope, reach = smoothstep(0.30f, 0.52f, foot * opened + 0.22f * (wc - 0.5f)), crack = saturate((hw - cd) / max(px, 1e-4f) + 0.5f) * min(1.0f, 2.0f * hw / px) * reach, lip = exp(-max(cd - hw, 0.0f) / 0.045f) * reach;
    c += gColC.rgb * ((0.10f + 0.85f * su) * foot * (0.35f + 0.9f * n) * k + crack * (0.35f + 2.4f * su + 2.0f * hitT) + lip * (0.04f + 0.30f * su));
    return FxMix(c * flat01 * far, gColB.rgb, max(sc * gP[2].w * smoothstep(0.0f, 0.3f, k), 0.85f * crack) * flat01 * far);
}
