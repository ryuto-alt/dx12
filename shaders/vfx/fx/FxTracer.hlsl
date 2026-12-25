// FxTracer.hlsl - 飛来の筋。着弾の直前の 2〜4 コマだけ、当たる所へまっすぐ伸びる細い光。頭が太く明るく、尾は細くほどける。混ぜは add。
//   自作。格子 1 x 1。duration = 飛んでいる秒
//   p0 = 出る所 xyz m（ローカル）, 太さの半分 m   p1 = 当たる所 xyz m（ローカル）, 筋の長さ（道のりに対する割合 0..1）
//   colorA = 主な色, colorC = 芯
#include "FxMagic.hlsli"
FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid); const float h = saturate(gTime.y * 1.15f + 0.10f), s = lerp(max(h - gP[1].w, 0.0f), h, uv.x), x = uv.y * 2.0f - 1.0f;
    const float3 a = FxToWorld(gP[0].xyz), b = FxToWorld(gP[1].xyz), c = lerp(a, b, s); const float2 th = FxThin(gP[0].w * gLook.w, max(dot(c - gCamPos.xyz, gCamFwd.xyz), 0.05f));
    FxV2P o = MgEmit(c + FxRibbonSide(c, b - a) * (x * th.x * 3.0f), uv, i.iid); o.a = float4(uv.x, x * 3.0f, th.y, 0); return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float s = i.a.x, w = 0.30f + 0.70f * s, d = i.a.y / w, k = s * s * smoothstep(1.0f, 0.96f, s) * i.a.z * smoothstep(0.3f, 1.2f, i.viewZ) * FxSoft(i);
    return FxAdd((gColA.rgb * (FxBell(d) * 1.3f + 0.10f * exp(-abs(i.a.y))) + gColC.rgb * FxBell(d * 1.9f) * s * 1.6f) * k);
}
