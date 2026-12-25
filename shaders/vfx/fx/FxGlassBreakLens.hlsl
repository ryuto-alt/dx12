// FxGlassBreakLens.hlsl - 割れて落ちるガラスの、奥の景色の屈折。破片ごとに同じ向きへずれる。混ぜは distort。自作。格子と p0〜p2 は FxGlassBreak と同じ
#include "FxGlassBreak.hlsli"
float4 PSMain(FxV2P i) : SV_Target
{
    if (i.b.x > 0.5f || i.b.y > 0.5f) discard;
    const float3 n = normalize(i.nrm) * (dot(i.nrm, gCamFwd.xyz) > 0.0f ? -1.0f : 1.0f), g0 = FxDirToWorld(float3(0, 1, 0)); const float3 d = n - g0 * (dot(g0, gCamFwd.xyz) > 0.0f ? -1.0f : 1.0f);
    const float e = min(i.a.x, min(i.a.y, i.a.z)); const float2 tilt = float2(dot(d, gCamRight.xyz), -dot(d, gCamUp.xyz)) + (i.b.w - 0.5f) * 0.35f * saturate(i.b.z * 40.0f);
    return FxDistortRGB(tilt * (gP[2].z / (FxPxWorld(i.viewZ) * gScreen.y)), saturate(e / max(fwidth(e), 1e-4f)) * saturate(i.b.z * 40.0f), 0.12f);
}
