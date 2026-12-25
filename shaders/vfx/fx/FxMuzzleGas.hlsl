// FxMuzzleGas.hlsl - 発射のあとに漂うガス。前へ伸びる 1 本の筋になって急に遅くなり、巻きながらふくらんで、斜めに崩れ、縁からちぎれて消える。形は発射ごとに違う。
//   自作。同じ .uvfx の灯り（FxOwnLight）で照らされるので、次の発射の光で内側まで明るくなる
//   格子 [1,1], blend alpha, resolution half
//   p0 = x 前へ進む距離 m, y 始まりの半径 m, z 終わりの半径 m, w 昇る速さ m/s
//   p1 = x ノイズの細かさ（半径 1 つあたりの周回数）, y ちぎれの強さ, z 濃さ, w 自分の灯りの受け方
//   colB.rgb = ガスの地の色
#include "FxRealVolume.hlsli"

#define MG_N 7
static float3 gOfs, gC[MG_N];
static float  gR[MG_N], gX, gMean;

void Setup()
{
    const float t = gTime.x; gX = saturate(gTime.y);
    const float go = 1.0f - exp(-t * 7.0f), grow = 1.0f - exp(-t * 3.6f), side = FxRand(1u, 41u) > 0.5f ? 1.0f : -1.0f;
    gOfs = RvSeedOfs();
    const float rise = gP[0].w * t * (0.35f + 0.65f * grow), D = gP[0].x;
    // 前へ伸びる 1 本の筋。小さな塊を、間隔・太さ・曲がりをばらして軸に沿って並べる。前ほど速く上がるので、筋は斜めに崩れる。口元の横の 1 つは、出ない発射もある
    const float r = lerp(gP[0].y, gP[0].z, grow), ba = FxRand(2u, 41u) * FX_TAU, bend = lerp(0.05f, 0.22f, FxRand(3u, 41u)), len = lerp(0.80f, 1.35f, FxRand(4u, 41u));
    [unroll] for (uint k = 0u; k < MG_N; ++k)
    {
        const float f = (float(k) + 0.75f * FxRand(k, 42u)) / float(MG_N - 1), big = lerp(0.42f, 0.95f, FxRand(k, 43u)); const float2 w = float2(FxRand(k, 44u), FxRand(k, 45u)) - 0.5f;
        gC[k] = float3((float2(cos(ba), 0.5f * sin(ba)) * (bend * f * f) + w * (0.10f + 0.22f * f)) * D * go, 0.05f + D * len * f * go); gC[k].y += rise * lerp(0.55f, 1.5f, FxRand(k, 46u));
        gR[k] = r * big * lerp(0.55f, 1.0f, saturate(f * 2.0f)) * lerp(1.0f, 0.70f, smoothstep(0.7f, 1.1f, f));
    }
    if (FxRand(5u, 41u) < 0.55f) { gC[0] = float3(side * D * 0.30f * go, rise + 0.08f * go, 0.04f + D * 0.12f * go); gR[0] = r * 0.55f; }
    gMean = r; gRvStepBlur = 0.5f;
}
void RvBounds(out float3 lo, out float3 hi)
{
    Setup();
    lo = 1e9f; hi = -1e9f;
    [unroll] for (uint k = 0u; k < MG_N; ++k) { lo = min(lo, gC[k] - gR[k] * 1.25f); hi = max(hi, gC[k] + gR[k] * 1.25f); }
}
float Blob(float3 p)
{
    float m = 0.0f;
    [unroll] for (uint k = 0u; k < MG_N; ++k) { const float3 d = (p - gC[k]) / gR[k]; m = 1.0f - (1.0f - m) * (1.0f - saturate(1.15f - dot(d, d) * 0.92f)); }
    return m;
}
float RvSkip(float3 p)
{
    float d = 1e9f;
    [unroll] for (uint k = 0u; k < MG_N; ++k) d = min(d, length(p - gC[k]) - gR[k] * 1.2f);
    return d * 0.9f;
}
float Dens(float3 p, bool fine)
{
    const float b = Blob(p); if (b <= 0.0f) return 0.0f;
    // 輪に巻く流れ: 前の塊の芯のまわりで、外側が後ろへ、内側が前へ
    const float3 c = p - gC[3]; const float rr = length(c.xy), roll = 1.5f * (1.0f - exp(-gTime.x * 3.0f)) * exp(-dot(c, c) / (gR[3] * gR[3]) * 1.2f);
    float3 q = p; q.z += (rr - 0.45f * gR[3]) * roll; q.xy *= 1.0f + 0.35f * roll * c.z / gR[3];
    const float f = gP[1].x / gMean; q = float3(q.x, q.y - gP[0].w * gTime.x * 0.8f, q.z - gP[0].x * (1.0f - exp(-gTime.x * 7.0f)) * 0.75f); q.z *= 0.55f;   // 模様も前へ引き伸ばす
    const float4 a = RvNoise(q * f * 0.55f + gOfs, f * 0.55f);
    float n = (a.r - 0.5f) * 1.25f;
    if (fine) n += (RvNoise((q + (a.agb - 0.5f) * 0.20f * gMean) * f * 1.5f + gOfs.yzx, f * 1.5f).g - 0.5f) * 0.80f;
    const float th = lerp(0.12f, 1.02f, gX * gX * (1.6f - 0.6f * gX));           // 縁からちぎれる
    return smoothstep(th, th + 0.36f, b + gP[1].y * n);
}
RvSample RvField(float3 p, float3 rd)
{
    RvSample s = (RvSample)0;
    const float d = Dens(p, true);
    if (d < 0.004f) return s;
    const float3 lp = gOwnPos[0].w > 0.0f ? FxToLocal(gOwnPos[0].xyz) : float3(0, 0, 0.2f), tl = normalize(lp - p + 1e-4f);
    const float  sh = exp(-2.4f * Dens(p + tl * gMean * 0.34f, false)), sun = Dens(p + RvSunLocal() * gMean * 0.40f, false);
    s.sigma = d * gP[1].z * smoothstep(0.0f, 0.05f, gTime.x) / max(gMean / 0.25f, 0.3f);
    const float3 sky = RvSmokeLit(gColB.rgb, 1.8f * sun, 0.35f + 0.6f * saturate(0.5f + (p.y - gC[3].y) / gMean), dot(rd, RvSunLocal()), p, 0.0f);
    s.scat  = lerp(dot(sky, float3(0.30f, 0.55f, 0.15f)), sky, 0.45f)                  // 夜の青い空の色に染まりきらない灰色
            + gColB.rgb * FxOwnLight(FxToWorld(p)) * (gP[1].w * sh * RvPhase(dot(rd, -tl)));
    return s;
}

FxV2P  VSMain(FxVIn i) { return RvBoxVS(i); }
float4 PSMain(FxV2P i) : SV_Target { return RvMarch(i, 26u); }
