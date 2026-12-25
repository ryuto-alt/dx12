// FxBeamWarp.hlsl - 光線のまわりの空気のゆがみ。柱の両わきで、流れに乗って揺れるかげろう。撃った瞬間だけ強い。混ぜは distort。
//   自作。格子 64 x 4。+Z へ伸びる
//   p0 = 長さ m, 半径 m, ずらす量 m, 流れの速さ m/秒   p1 = 先端が届くまでの秒, 終わり始める秒, 消える秒, 撃った瞬間の強さ（倍 - 1）
//   p2 = 色ずれ 0..0.4, 0, 0, 0
#include "FxMagic.hlsli"
FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid); const float x = uv.y * 2.0f - 1.0f, z = uv.x * gP[0].x * saturate((gTime.x + 0.004f) / max(gP[1].x, 1e-3f));
    const float3 c = FxToWorld(float3(0, 0, z)), sd = FxRibbonSide(c, FxDirToWorld(float3(0, 0, 1)));
    FxV2P o = MgEmit(c + sd * (x * gP[0].y * gLook.w * (1.0f + 0.7f * exp(-gTime.x * 9.0f))), float2(uv.x, x), i.iid);
    o.nrm = sd; o.a.x = z;
    return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float t = gTime.x, x = i.uv.y, z = i.a.x, w = saturate(1.0f - x * x);
    const float k = (1.0f - smoothstep(gP[1].y, gP[1].z, t)) * (1.0f + gP[1].w * exp(-t * 9.0f)) * smoothstep(0.0f, 0.4f, z) * smoothstep(0.0f, 0.5f, gP[0].x - z);
    const float2 n = float2(FxNoise2(float2(z * 1.7f - t * gP[0].w, x * 2.2f)), FxNoise2(float2(z * 3.9f - t * gP[0].w * 1.6f, x * 4.0f + 7.0f))) - 0.5f;
    const float2 dir = float2(dot(i.nrm, gCamRight.xyz), -dot(i.nrm, gCamUp.xyz));
    const float2 off = (dir * (sign(x) * 0.35f * w + n.x * 1.3f + n.y * 0.7f) + float2(-dir.y, dir.x) * n.y * 0.6f) * (gP[0].z * k * w * gLook.w / (FxPxWorld(i.viewZ) * gScreen.y));
    return FxDistortRGB(off, smoothstep(0.0f, 0.5f, w) * saturate(k * 2.0f), gP[2].x);
}
