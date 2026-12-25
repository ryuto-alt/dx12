// FxDustRing.hlsl - 爆風で床の埃が巻き上がり、低い輪になって走る（立体）。輪は前へ転がり、通り過ぎた所からちぎれて薄くなる。
//   自作。格子 [1,1], blend alpha, resolution half
//   p0 = x 終わりの半径 m, y 始まりの半径 m, z 高さの終わり m, w 濃さ（1/m）
//   p1 = x 広がる速さ（大きいほど先に走り切る）, y ノイズの細かさ（1 m あたりの周回数）, z 消え始め 0..1（duration に対して）, w 向きによる濃さのむら 0..1
//   colB.rgb = 埃の色（アルベド）
#include "FxRealVolume.hlsli"

static float  gR, gH, gW, gFade;
static float3 gSun, gOfs;
void Setup()
{
    const float e = (1.0f - exp(-gP[1].x * gTime.y)) / (1.0f - exp(-gP[1].x));
    gR = lerp(gP[0].y, gP[0].x, e);
    gH = gP[0].z * (0.22f + 0.78f * sqrt(saturate(gTime.y * 1.6f)));
    gW = gH * (0.9f + 1.5f * e);
    gFade = smoothstep(gP[1].z, 1.0f, gTime.y);
    gSun = RvSunLocal(); gOfs = RvSeedOfs();
    gRvStepBlur = 0.9f;
}
void RvBounds(out float3 lo, out float3 hi)
{
    Setup();
    const float w = gR + gW * 1.25f;
    lo = float3(-w, 0.0f, -w); hi = float3(w, gH * 1.35f, w);
}
float Shape(float3 p, out float2 q)   // 1 = 輪の中心, 0 = 縁
{
    const float r = length(p.xz);
    // 向きごとに進み方と高さが違う（まん丸の輪にしない）
    const float2 d = p.xz / max(r, 1e-3f);
    const float4 lob = FxNoise3(float3(d * 0.42f, 0.55f) + gOfs, 0.0f), fin = FxNoise3(float3(d * 1.15f, 0.15f) + gOfs.zxy, 0.0f);
    const float  k = (lob.a - 0.5f) * 1.5f + (fin.a - 0.5f) * 0.8f;
    q = float2(r - gR * (1.0f + 0.20f * k) + 0.10f * gR, (p.y - gH * 0.36f) / (0.80f + 0.75f * saturate(0.35f + k)));
    const float w = q.x < 0.0f ? gW * 1.25f : gW * 0.8f;                           // 内側は長く裾を引く
    return 1.0f - length(float2(q.x / w, q.y / (gH * 0.78f)));
}
float RvSkip(float3 p) { float2 q; return -(Shape(p, q) + 0.12f) * gH * 0.7f; }
RvSample RvField(float3 p, float3 rd)
{
    RvSample s = (RvSample)0;
    float2 q;
    const float sh = Shape(p, q);
    if (sh < -0.12f) return s;
    const float  r = max(length(p.xz), 1e-3f);
    const float2 d = p.xz / r;
    // 輪と一緒に外へ動く座標 + 前へ転がる回転
    const float  roll = 2.4f * (gR - gP[0].y) / max(gH, 0.1f) * 0.35f;
    const float2 c = FxRot(q, -roll * exp(-2.0f * max(1.0f - sh, 0.0f)));
    const float3 m = float3(d.x * (c.x + 0.55f * gR + 1.0f), c.y, d.y * (c.x + 0.55f * gR + 1.0f));
    const float  f = gP[1].y;
    const float3 w = RvNoise(m * f * 0.6f + gOfs, f * 0.6f).agb - 0.5f;
    const float  n0 = RvNoise((m + w * 0.5f) * f + gOfs.yzx, f).r, n1 = RvNoise((m + w * 0.3f).zxy * f * 3.1f + gOfs.zxy, f * 3.1f).g;
    const float  n = 0.66f * n0 + 0.34f * n1;
    const float  dirn = FxNoise3(float3(d * 0.31f, 0.2f) + gOfs, 0.0f).a;                      // 向きごとに濃い所と切れ目
    const float  cov = lerp(1.0f, smoothstep(0.30f, 0.66f, dirn), gP[1].w);
    const float  e = sh * 0.95f + 1.9f * (n - 0.52f) - 0.12f - 0.75f * gFade - 0.42f * (1.0f - cov);
    const float  dens = smoothstep(0.0f, 0.42f, e) * smoothstep(-0.12f, 0.08f, sh);
    if (dens < 0.003f) return s;
    s.sigma = dens * gP[0].w * (1.0f - 0.65f * gTime.y) * smoothstep(0.0f, 0.02f, gTime.x);
    const float tau = 1.6f * dens * saturate(1.0f - p.y / gH) + 1.2f * saturate(n - 0.45f);
    s.scat = RvSmokeLit(gColB.rgb * (0.8f + 0.5f * n1), tau, saturate(0.35f + 0.8f * p.y / gH), dot(rd, gSun), p, 0.35f + 0.65f * saturate(0.5f - q.x / gW));
    return s;
}
FxV2P  VSMain(FxVIn i) { return RvBoxVS(i); }
float4 PSMain(FxV2P i) : SV_Target { return RvMarch(i, 32u); }
