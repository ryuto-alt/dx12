// FxFallMist.hlsl - 滝つぼから湧く霧。落ち口の線で白く沸き、外へ広がりながら昇って薄れる。
//   自作。格子 [1,1], blend alpha, resolution half。原点が滝つぼの真ん中
//   p0 = x 落ち口の線の半分の長さ m, y 霧の高さ m, z 外へ広がる半径 m, w 濃さ（1/m）
//   p1 = x 昇る速さ m/秒, y 外へ流れる速さ m/秒, z 模様の細かさ（1 m あたりの周回数）, w 沸き立つ根元の濃さの倍率
//   colA.rgb = 霧の色
#include "FxRealVolume.hlsli"
void  RvBounds(out float3 lo, out float3 hi) { gRvStepBlur = 0.5f; const float R = gP[0].z; lo = float3(-gP[0].x - R, 0.0f, -R * 0.8f); hi = float3(gP[0].x + R, gP[0].y, R * 1.2f); }
float RvSkip(float3 p) { return 0.0f; }
RvSample RvField(float3 p, float3 rd)
{
    RvSample s = (RvSample)0; const float3 q = float3(max(abs(p.x) - gP[0].x * 0.8f, 0.0f) * sign(p.x), p.y, p.z); const float r = length(q.xz), y = p.y / gP[0].y, R = r / gP[0].z;
    const float2 d = q.xz / max(r, 0.15f); const float f = gP[1].z, t = gTime.w;
    // 外へ転がりながら昇る 2 段の模様（行き過ぎた模様は、もう 1 枚と混ぜて戻す）
    float n = 0.0f; [unroll] for (uint k = 0u; k < 2u; ++k) { const float c = t / 2.6f + 0.5f * k, a = frac(c); const float3 o = float3(d.x * gP[1].y, gP[1].x, d.y * gP[1].y) * (a * 2.6f) + floor(c) * float3(1.7f, 0.9f, 2.3f) + 5.0f * k; const float4 x = RvNoise((p - o) * f + RvSeedOfs(), f), z = RvNoise((p - o * 1.2f) * (f * 2.7f), f * 2.7f); n += (0.58f * x.r + 0.42f * z.r) * (1.0f - abs(2.0f * a - 1.0f)); }
    const float env = (1.0f - smoothstep(0.35f, 1.0f, R + 0.5f * (n - 0.5f))) * (1.0f - smoothstep(0.25f, 1.0f, y + 0.35f * R + 0.6f * (n - 0.5f))), base = exp(-p.y / 0.35f) * exp(-R * R * 5.0f);
    const float dn = env * smoothstep(0.47f, 0.72f, n + 0.22f * base + 0.05f * (1.0f - y)) + 0.25f * base * env; if (dn < 0.002f) return s;
    s.sigma = dn * gP[0].w * (1.0f + gP[1].w * base);
    const float3 lit = RvSmokeLit(gColA.rgb, 0.9f * dn, 0.45f + 0.45f * y + 1.1f * (n - 0.5f), dot(rd, RvSunLocal()), p, 0.0f);
    s.scat = lerp(lit, dot(lit, float3(0.25f, 0.55f, 0.20f)) * float3(0.92f, 0.98f, 1.10f), 0.75f) + gColA.rgb * FxOwnLight(FxToWorld(p)) * 0.2f;
    return s;
}
FxV2P  VSMain(FxVIn i) { return RvBoxVS(i); }
float4 PSMain(FxV2P i) : SV_Target { return RvMarch(i, 30u); }
