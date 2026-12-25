// FxRiftWarp.hlsl - 門のまわりの景色の曲がり。縁へ向かってレンズのように引き込まれ、わずかにねじれる。裂けた瞬間は外へ強く波打つ。混ぜは distort。
//   自作。格子 1 x 1。p0, p1 は FxRift.hlsli
//   p2 = ずらす量 m, 届く幅 m, 裂けた瞬間の強さ（倍 - 1）, 色ずれ 0..0.4
#include "FxRift.hlsli"
FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid), p = (uv * 2.0f - 1.0f) * (gP[0].xy + gP[2].y * 1.6f);
    FxV2P o = FxEmit(float3(p, 0.0f), float3(0, 0, 1), uv, i.iid);
    o.a.xy = p;
    return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float2 p = i.a.xy, ax = RfAxes(); const float t = gTime.x, k = saturate(ax.x / max(gP[0].x, 1e-3f));
    const float2 e = p / max(ax * float2(1.0f, 0.95f), 0.05f), n = normalize(p / max(ax * ax, 0.02f) + 1e-5f);     // 楕円の外向き
    const float r = length(e), d = max((r - 1.0f) / max(length(n / max(ax, 0.05f)), 1e-3f), 0.0f);
    const float lens = exp(-d / (gP[2].y * 0.30f)) * (0.75f + 0.9f * RfSurge()), age = max(t - gP[0].z, 0.0f), wave = step(gP[0].z, t) * exp(-age * 4.0f) * FxBell((d - age * 4.0f) / 0.13f);
    const float win = smoothstep(0.0f, 0.4f, 1.0f - max(abs(i.uv.x * 2.0f - 1.0f), abs(i.uv.y * 2.0f - 1.0f)));
    const float2 wob = float2(FxNoise2(p * 2.6f + float2(0, -t * 1.3f)), FxNoise2(p * 2.6f + float2(9.0f, t * 1.1f))) - 0.5f;
    const float2 l = n * (lens * (0.35f + 0.65f * k) - gP[2].z * wave) + float2(-n.y, n.x) * lens * 0.45f * k + wob * lens * 0.5f;       // 門に近い景色ほど外の絵を引き込む
    const float3 rx = FxDirToWorld(float3(1, 0, 0)), ry = FxDirToWorld(float3(0, 1, 0));
    const float2 off = float2(dot(rx, gCamRight.xyz), -dot(rx, gCamUp.xyz)) * l.x + float2(dot(ry, gCamRight.xyz), -dot(ry, gCamUp.xyz)) * l.y;
    return FxDistortRGB(off * (gP[2].x / (FxPxWorld(i.viewZ) * gScreen.y)), win * saturate((lens + wave) * 4.0f) * smoothstep(0.0f, 0.15f, t), gP[2].w);
}
