// FxHeatHaze.hlsl - 火や熱い物の上でゆらぐ空気（かげろう）。blend は distort。
//   格子: 1 x 1（カメラを向く縦の板）。原点が下の端の真ん中。
//   p0.x = 幅 m, p0.y = 高さ m, p0.z = ずらす量 m（その場所での実寸）, p0.w = 昇る速さ m/s（既定 0.9）
//   p1.x = 揺らぎの大きさ m（既定 0.35）
#include "FxCommon.hlsli"

FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid);
    FxV2P o = FxEmit(0.0f, float3(0, 1, 0), uv, i.iid);
    const float3 up = FxDirToWorld(float3(0, 1, 0));
    o.wpos += gCamRight.xyz * ((uv.x - 0.5f) * gP[0].x * gLook.w) + up * ((1.0f - uv.y) * gP[0].y);
    o.pos   = mul(float4(o.wpos, 1.0f), gViewProj);
    o.viewZ = dot(o.wpos - gCamPos.xyz, gCamFwd.xyz);
    return o;
}

float4 PSMain(FxV2P i) : SV_Target
{
    const float  size = gP[1].x > 0.0f ? gP[1].x : 0.35f, speed = gP[0].w > 0.0f ? gP[0].w : 0.9f;
    const float2 m = float2((i.uv.x - 0.5f) * gP[0].x, (1.0f - i.uv.y) * gP[0].y);
    // 縦に伸びたなめらかなノイズが昇る（3D ノイズの 1 周 = 揺らぎ 8 つ）
    const float3 q = float3(m.x, (m.y - gTime.x * speed) * 0.55f, gTime.x * 0.18f) / (size * 8.0f) + gLook.z;
    const float2 n = float2(FxNoise3(q, 0.0f).a, FxNoise3(q * 1.07f + 0.37f, 0.0f).a) - 0.5f;
    const float  h = 1.0f - i.uv.y;
    const float  mask = (1.0f - smoothstep(0.45f, 1.0f, abs(i.uv.x * 2.0f - 1.0f))) * smoothstep(0.0f, 0.12f, h) * (1.0f - smoothstep(0.45f, 1.0f, h));
    return FxDistort(n * float2(2.0f, 1.2f) * mask * gP[0].z * gLook.w / (FxPxWorld(i.viewZ) * gScreen.y), smoothstep(0.0f, 0.2f, mask));
}
