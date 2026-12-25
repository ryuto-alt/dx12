// FxIcePuff.hlsl - 氷が砕けた瞬間の、白い粉の煙。一気に膨らみ、空気に止められて、床へ沈みながら薄れる。
//   自作。格子 [1,1], blend alpha, resolution half。原点が床の真ん中
//   p0 = x 広がりきった半径 m, y 高さ m, z 濃さ（1/m。膨らみきったとき）, w 膨らむ速さ（1/秒）
//   p1 = x 模様の細かさ（1 m あたり）, y 沈む速さ（1/秒）, z 残る長さ 秒, w 出所の高さ m
//   colA.rgb = 粉の色
#include "FxRealVolume.hlsli"
static float sR, sH, sK, sT;
void Setup() { sT = gTime.x; const float g = 1.0f - exp(-sT * gP[0].w); sR = gP[0].x * (0.22f + 0.78f * g) * (1.0f + 0.10f * sT); sH = gP[0].y * (0.35f + 0.65f * g) * lerp(1.0f, 0.45f, 1.0f - exp(-sT * gP[1].y)); const float r0 = gP[0].x / sR; sK = gP[0].z * min(r0 * r0, 6.0f) * smoothstep(gP[1].z, 0.12f * gP[1].z, sT) * smoothstep(0.0f, 0.02f, sT); }
void  RvBounds(out float3 lo, out float3 hi) { Setup(); gRvStepBlur = 0.4f; lo = float3(-sR, 0.0f, -sR) * 1.15f; hi = float3(sR * 1.15f, sH * 1.2f + gP[1].w * 0.6f, sR * 1.15f); }
float RvSkip(float3 p) { return 0.0f; }
RvSample RvField(float3 p, float3 rd)
{
    RvSample s = (RvSample)0; const float r = length(p.xz) / sR, yc = gP[1].w * 0.45f * exp(-sT * gP[1].y), y = (p.y - yc) / (p.y > yc ? sH : max(yc + 0.3f, 0.3f)); const float d = sqrt(r * r + y * y); if (d > 1.25f) return s;
    const float f = gP[1].x, z = gP[0].x / sR; const float3 q = float3(p.x * z, p.y * lerp(1.0f, z, 0.6f), p.z * z);       // 模様は塊と一緒に膨らむ
    const float4 a = RvNoise(q * f + RvSeedOfs() + float3(0, -0.10f * sT, 0), f * z), b = RvNoise(q * (f * 2.9f) + 0.31f + float3(0.05f, -0.16f, 0.0f) * sT, f * 2.9f * z);
    const float n = 0.60f * a.r + 0.40f * b.r, e = 1.0f - smoothstep(0.30f, 1.0f, d + 1.5f * (0.5f - n)); if (e < 0.004f) return s; const float rim = smoothstep(1.13f, 0.78f, d);   // 箱の面で切れないように
    s.sigma = sK * e * rim * (0.25f + 1.6f * smoothstep(0.35f, 0.70f, n));
    const float3 l = RvSmokeLit(gColA.rgb, 0.8f * e, saturate(0.35f + 0.45f * y + 1.2f * (n - 0.45f)), dot(rd, RvSunLocal()), p, 0.0f); s.scat = lerp(l, dot(l, float3(0.25f, 0.55f, 0.20f)) * float3(0.90f, 0.99f, 1.10f), 0.7f) + gColA.rgb * FxOwnLight(FxToWorld(p)) * (0.080f * (0.35f + 1.3f * n));
    return s;
}
FxV2P  VSMain(FxVIn i) { return RvBoxVS(i); }
float4 PSMain(FxV2P i) : SV_Target { Setup(); return RvMarch(i, 24u); }
