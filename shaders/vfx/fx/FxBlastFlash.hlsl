// FxBlastFlash.hlsl - 爆発・発砲の一瞬の閃光。中心から長さの違う光条が伸び、縁の無いにじみで消える板 1 枚（加算）。
//   格子 [1,1], blend add, order 100 以上でもよい
//   p0 = x 板の半分の大きさ m, y 光条の強さ 0..1（0 = 丸いにじみだけ）, z 芯の大きさ（板に対する割合）
//   colA.rgb = 芯の色, colB.rgb = 外側の色
#include "FxCommon.hlsli"

FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid);
    const float  R = gP[0].x * gLook.w * (0.75f + 0.35f * FxEaseOut(gTime.y));
    FxV2P o = (FxV2P)0;
    o.wpos  = FxToWorld(float3(0.0f, 0.0f, 0.0f)) + FxBillboard(uv, R, R);
    o.pos   = mul(float4(o.wpos, 1.0f), gViewProj);
    o.uv    = uv;
    o.viewZ = dot(o.wpos - gCamPos.xyz, gCamFwd.xyz);
    o.iid   = i.iid;
    return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float2 q = i.uv * 2.0f - 1.0f;
    const float  r = length(q);
    if (r >= 1.0f) discard;
    // 光条: 向きごとに長さが違う。角度ではなく向きのベクトルでノイズを引く（つなぎ目が出ない）
    const float2 d = q / max(r, 1e-4f);
    const float2 o = float2(FxRand(5u, 31u), FxRand(5u, 32u)) * 37.0f;
    const float  n = 0.62f * FxNoise2(d * 3.1f + o) + 0.38f * FxNoise2(d * 8.7f + o.yx);
    const float  ray = smoothstep(0.40f, 0.86f, n);
    const float  reach = lerp(1.0f, 0.42f + 1.25f * ray, gP[0].y);
    const float  edge = 1.0f - smoothstep(0.30f, 1.0f, r);                    // 板の端で必ず 0
    const float  core = exp(-r * r / max(gP[0].z * gP[0].z, 1e-4f));
    const float  halo = exp(-6.5f * r / reach);
    const float  fade = (1.0f - gTime.y) * (1.0f - gTime.y);
    return FxAdd((gColA.rgb * core + gColB.rgb * halo) * (edge * edge * fade * FxSoft(i)));
}
