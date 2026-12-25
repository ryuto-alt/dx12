// FxAirWave.hlsl - 広がる空気の壁（爆発や着弾の先に抜ける、球のゆがみ）。blend は distort。
//   格子: 64 x 32。原点が中心。
//   p0.x = 終わりの半径 m, p0.y = 始まりの半径 m, p0.z = ずらす量 m（その場所での実寸）, p0.w = 壁の厚み 0..1（既定 0.35）
//   p1.x = 色ずれ 0..0.4, p1.y = 1 なら上半分だけ（地面の爆発）
#include "FxCommon.hlsli"

FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid);
    const float3 d  = gP[1].y > 0.5f ? FxDome(uv) : FxSphere(uv);
    return FxEmit(d * lerp(gP[0].y, gP[0].x, FxEaseOut(gTime.y)), d, uv, i.iid);
}

float4 PSMain(FxV2P i) : SV_Target
{
    const float3 n = normalize(i.nrm);
    const float3 v = gCamPos.w > 0.5f ? -gCamFwd.xyz : normalize(gCamPos.xyz - i.wpos);
    const float  c = dot(n, v);
    if (c <= 0.0f) discard;   // 手前の面だけ（カメラが中に入ったら、壁は通り過ぎた）
    const float s = sqrt(saturate(1.0f - c * c));                       // 0 = 真ん中, 1 = 輪郭
    const float w = gP[0].w > 0.0f ? gP[0].w : 0.35f;
    const float wall = smoothstep(1.0f - w, 1.0f - w * 0.35f, s) * (1.0f - smoothstep(1.0f - w * 0.22f, 1.0f, s));
    const float fade = 1.0f - smoothstep(0.3f, 1.0f, gTime.y);
    const float2 dir = float2(dot(n, gCamRight.xyz), -dot(n, gCamUp.xyz)) / max(s, 1e-3f);
    const float2 off = -dir * (wall * fade * gP[0].z * gLook.w / (FxPxWorld(i.viewZ) * gScreen.y));
    return FxDistortRGB(off, smoothstep(0.0f, 0.15f, wall * fade), gP[1].x);
}
