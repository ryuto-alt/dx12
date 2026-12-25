// FxShieldGlass.hlsl - 飛ぶ板と破片の、奥の景色の屈折。1 枚ごとに同じ向きへずれるので、厚いガラスに見える。混ぜは distort。
//   自作。格子は FxShieldPlates と同じ。p0〜p5 は FxShield.hlsli
#define SH_GLASS
#include "FxShieldPlates.hlsli"
float4 PSMain(FxV2P i) : SV_Target
{
    const float3 v = MgToCam(i.wpos), n = normalize(i.nrm) * (dot(i.nrm, v) < 0.0f ? -1.0f : 1.0f);
    const float2 tilt = float2(dot(n, gCamRight.xyz), -dot(n, gCamUp.xyz)) + (i.b.z - 0.5f) * 0.4f;
    const float e = min(i.a.x, min(i.a.y, i.a.z)), k = i.a.w * ShGone(i, e) * (1.0f - smoothstep(0.45f, 0.85f, i.b.x));
    return FxDistortRGB(tilt * (1.7f * gP[4].w * gLook.w / (FxPxWorld(i.viewZ) * gScreen.y)), saturate(e / max(fwidth(e), 1e-4f)) * k, 0.15f);
}
