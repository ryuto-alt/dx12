// FxBulletTracer.hlsl - 曳光弾。銃口から +Z へ真っすぐ飛ぶ、白い芯と赤橙のにじみの短い筋。速さ x 露光の長さだけ伸び、手前の空気に細い跡を 1〜2 コマ残す。
//   自作。格子 [16,1], blend add
//   p0 = 速さ m/s, 届く距離 m（ここで消える）, 太さ m, 露光 秒（筋の長さ = 速さ x 露光）
//   p1 = 見え始める距離 m（銃口の炎の先）, 落ちる量 m（届く距離での）, 0, 0
//   colorA = にじみ, colorC = 芯
#include "FxCommon.hlsli"
float3 At(float s) { const float u = s / max(gP[0].y, 0.1f); return float3(0, -gP[1].y * u * u, s); }
FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid); const float head = gP[0].x * gTime.x + gP[1].x, tail = max(head - gP[0].x * gP[0].w, gP[1].x);
    if (tail >= gP[0].y || gP[0].x <= 0.0f) return FxCull();
    const float s = lerp(tail, min(head, gP[0].y), uv.x); const float3 p = FxToWorld(At(s)), d = normalize(FxToWorld(At(s + 0.05f)) - p), side = FxRibbonSide(p, d);
    const float z = dot(p - gCamPos.xyz, gCamFwd.xyz); if (z < 0.05f) return FxCull();
    const float2 th = FxThin(gP[0].z * gLook.w, z);
    FxV2P o = FxEmit(0.0f, float3(0, 1, 0), uv, i.iid); o.wpos = p + side * ((uv.y * 2.0f - 1.0f) * th.x * 7.0f); o.pos = mul(float4(o.wpos, 1.0f), gViewProj); o.viewZ = dot(o.wpos - gCamPos.xyz, gCamFwd.xyz);
    o.a = float4((uv.y * 2.0f - 1.0f) * 7.0f, th.y, 0, 0); return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float along = smoothstep(0.0f, 0.55f, i.uv.x) * smoothstep(1.0f, 0.97f, i.uv.x), core = FxBell(i.a.x), halo = exp(-abs(i.a.x) * 0.95f) * saturate(1.0f - abs(i.a.x) / 7.0f);
    return FxAdd((gColC.rgb * core + gColA.rgb * halo * 0.28f) * (along * i.a.y * FxSoft(i)));
}
