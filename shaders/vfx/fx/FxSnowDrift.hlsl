// FxSnowDrift.hlsl - 地吹雪。床すれすれを流れる雪の筋と、風のむらで流れて来る白い幕。
//   自作。格子 [1,1], blend alpha, resolution half
//   p0 = 半分の幅 x m, 幕の高さ m（床から）, 半分の幅 z m, 床の高さ y m   p1 = 風 x m/秒, 地吹雪の厚み m, 風 z m/秒, 地吹雪の濃さ（1/m）
//   p2 = x 幕の濃さ（1/m）, y 幕の大きさ m
//   colA.rgb = 雪の色
#include "FxRealVolume.hlsli"
static float3 gSky;
void  RvBounds(out float3 lo, out float3 hi) { gRvStepBlur = 0.6f; lo = float3(-gP[0].x, gP[0].w, -gP[0].z); hi = float3(gP[0].x, gP[0].w + gP[0].y, gP[0].z); }
float RvSkip(float3 p) { return 0.0f; }
RvSample RvField(float3 p, float3 rd)
{
    RvSample s = (RvSample)0; const float y = p.y - gP[0].w; const float2 e2 = abs(p.xz) / gP[0].xz; const float e = smoothstep(1.0f, 0.55f, max(e2.x, e2.y)); if (e <= 0.0f) return s;
    const float2 W = gP[1].xz, d = W * rsqrt(max(dot(W, W), 1e-4f)); const float2 q = float2(dot(p.xz, d), dot(p.xz, float2(-d.y, d.x))); const float sp = length(W), t = gTime.w;
    // 風の向きに長く伸びた筋。蛇のようにうねって走る
    const float side = q.y + 0.22f * sin(q.x * 0.9f - t * sp * 0.55f) + 0.09f * sin(q.x * 2.3f - t * sp * 1.1f + q.y * 2.0f);
    const float4 n = RvNoise(float3(q.x * 0.11f - frac(t * sp * 0.11f), y * 0.5f, side * 0.62f), 0.5f), m = RvNoise(float3(q.x * 0.30f - frac(t * sp * 0.34f), y * 1.1f, side * 1.5f) + 0.37f, 1.2f);
    const float st = smoothstep(0.46f, 0.80f, 0.6f * n.r + 0.4f * m.a), low = exp(-y / (gP[1].y * (0.35f + 1.1f * n.g)));
    const float4 v = RvNoise(float3((q.x - t * sp * 0.8f) / (gP[2].y * 4.0f), y / (gP[2].y * 4.0f) + 0.13f * q.x / gP[2].y * 0.3f, q.y / (gP[2].y * 4.0f)) + 0.61f, 0.12f);
    s.sigma = e * (gP[1].w * low * (0.08f + st) + gP[2].x * smoothstep(0.40f, 0.72f, v.a) * smoothstep(gP[0].y, 0.4f * gP[0].y, y));
    s.scat = gColA.rgb * (lerp((0.80f * gRvSkyUp + 0.2f * gRvSkyDn), dot((0.80f * gRvSkyUp + 0.2f * gRvSkyDn), float3(0.25f, 0.55f, 0.20f)) * float3(0.92f, 0.98f, 1.10f), 0.75f) + 0.20f * gSunCol.rgb * RvPhase(dot(rd, RvSunLocal())) + 0.20f * FxOwnLight(FxToWorld(p)));
    return s;
}
FxV2P  VSMain(FxVIn i) { return RvBoxVS(i); }
float4 PSMain(FxV2P i) : SV_Target { return RvMarch(i, 18u); }
