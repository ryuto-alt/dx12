// FxSlashWarp.hlsl - 切った線に沿った空気のゆがみ。刃の外へ押し出された空気が、薄い三日月の形で背景をずらす。混ぜは distort。
//   自作。格子 96 x 6。弧の値は FxSlashInk と同じにする
//   p0 = 半径 m, 幅 m, 始まりの角度（度）, 振る角度（度）   p1 = 振り切る秒, 消えるまでの秒, 前後のつぶれ, 反り上がり m
//   p2 = ずらす量 m, 外へ広がる m, 色ずれ 0..0.4, 0
#include "FxMagic.hlsli"
FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid); const float t = gTime.x, head = max(MgHead((t + 0.006f) / max(gP[1].x, 1e-3f)), 0.02f), s = uv.x * head;
    const float prof = pow(max(sin(FX_PI * pow(uv.x, 1.35f)), 0.0f), 0.75f) * saturate(head * 1.5f), out_ = gP[2].y * FxEaseOut(t / max(gP[1].y, 1e-3f));
    const float rad = gP[0].x + (out_ + 0.10f) * prof - uv.y * (gP[0].y + out_ + 0.10f) * prof, a = radians(gP[0].z + gP[0].w * s);
    FxV2P o = FxEmit(float3(cos(a) * rad, (s - 0.5f) * gP[1].w, sin(a) * rad * gP[1].z), float3(cos(a), 0, sin(a)), uv, i.iid);
    o.a = float4(prof, s, 0, 0);
    return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float v = i.uv.y, k = 1.0f - smoothstep(0.15f, 1.0f, gTime.y), band = smoothstep(0.0f, 0.22f, v) * (1.0f - smoothstep(0.30f, 1.0f, v));
    const float n = FxNoise2(float2(i.a.y * 26.0f, v * 3.0f));
    const float2 dir = float2(dot(i.nrm, gCamRight.xyz), -dot(i.nrm, gCamUp.xyz));
    const float2 off = -dir * (gP[2].x * band * k * i.a.x * (0.6f + 0.8f * n) * gLook.w / (FxPxWorld(i.viewZ) * gScreen.y));
    return FxDistortRGB(off, smoothstep(0.0f, 0.12f, band * k * i.a.x), gP[2].z);
}
