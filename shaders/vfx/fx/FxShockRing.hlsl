// FxShockRing.hlsl - 地面を広がる衝撃の輪（見本。レイヤーの書き方はこのファイルを真似る）。
//   格子: 96 x 6。p0.x = 終わりの半径 m, p0.y = 輪の幅 m, p0.z = 波打ちの高さ m
#include "FxCommon.hlsli"

FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid);
    const float  r  = gP[0].x * FxEaseOut(gTime.y) + (uv.y - 0.5f) * gP[0].y;
    const float  a  = uv.x * FX_TAU;
    float3 p = float3(cos(a) * max(r, 0.0f), 0.0f, sin(a) * max(r, 0.0f));
    p.y = 0.02f + gP[0].z * FxBell((uv.y - 0.6f) * 4.0f) * (1.0f - gTime.y);
    return FxEmit(p, float3(0, 1, 0), uv, i.iid);
}

float4 PSMain(FxV2P i) : SV_Target
{
    const float ang  = i.uv.x * FX_TAU;
    const float n    = FxFbm2(float2(cos(ang), sin(ang)) * 5.0f + gTime.x * 1.7f, 4);
    const float body = FxBell((i.uv.y - 0.62f) * 4.2f) * smoothstep(0.25f, 0.75f, n + 0.25f);
    const float edge = FxLine(i.uv.y - 0.78f, 0.03f);
    const float fade = 1.0f - smoothstep(0.35f, 1.0f, gTime.y);
    return FxAdd((gColA.rgb * body + gColB.rgb * edge) * fade * FxSoft(i));
}
