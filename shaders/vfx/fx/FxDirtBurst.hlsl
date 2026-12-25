// FxDirtBurst.hlsl - 着弾の土煙。何本かの指が違う向きへ噴き上がり、根元は裾が広がり、もやになって流れて消える。
//   元: GLSL Studies（Gökay Aydoğan, MIT）vfx_realistic/07_artillery_dirt_geyser_impact
//       https://github.com/gokayfem/glsl-studies  ライセンス文: third_party/licenses/GLSL-Studies-MIT.txt
//   変えた点: 182 歩 + 影 4 回 → 36 歩 + 影 2 回、fbm → 3D テクスチャ、指の向きを置くたびに回す、噴き上がりを速く。
//   格子 [1,1], blend alpha, resolution half
//   p0 = x 大きさ m（1 単位。高さは約 4 倍）, y 濃さ, z ノイズの細かさ, w 流れる速さ（+X、単位/秒）
//   p1 = x 時刻の速さ, y 消え始め（秒）, z 根元の火の強さ, w 火が消える速さ（1/秒）
//   colA.rgb = 根元の火の色, colB.rgb = 土の色（明るい所）, colC.rgb = 土の色（濃い所）
#include "FxRealVolume.hlsli"

static float  gAge, gRise, gSpread, gGone, gS, gHeat, gLate;
static float2 gTurn;
static float3 gSun, gOfs;

void Setup()
{
    gS      = max(gP[0].x, 0.02f);
    gAge    = gTime.x * gP[1].x;
    gRise   = 0.10f + 0.90f * (1.0f - exp(-5.2f * gAge)) + 0.05f * gAge;
    gSpread = 0.16f + 0.84f * (1.0f - exp(-4.6f * gAge)) + 0.10f * gAge;
    gLate   = smoothstep(0.55f, 2.6f, gAge);
    gGone   = smoothstep(gP[1].y, max(gTime.z * gP[1].x, gP[1].y + 0.1f), gAge);
    gHeat   = gP[1].z * exp(-gP[1].w * gAge);
    const float a = FxRand(3u, 17u) * FX_TAU;
    gTurn   = float2(cos(a), sin(a));
    gSun = RvSunLocal();
    gOfs = RvSeedOfs();
}
void RvBounds(out float3 lo, out float3 hi)
{
    Setup();
    const float w = 2.75f * gSpread * gS, dx = gP[0].w * gAge * gAge * gS;
    lo = float3(-w + min(dx, 0.0f), 0.0f, -w);
    hi = float3(w + max(dx, 0.0f), 4.75f * gRise * gS, w);
}
float Jet(float3 q, float2 slope, float reach, float width)
{
    const float  h = max(q.y, 0.0f);
    const float  t = h / reach;
    const float2 c = slope * h * (1.0f + 0.22f * t);                       // 先ほど外へ倒れる（放物線）
    const float  w = width * (0.62f + 1.10f * t) * sqrt(saturate(1.12f - t)) + 0.05f;   // 中ほどで太り、先は細くとがる
    return (1.0f - length(q.xz - c) / w) * min(1.0f, w * 3.2f) - max(0.0f, t - 0.92f) * 2.6f;
}
float3 ToPlume(float3 pl)
{
    float3 q = pl / gS;
    q.x -= gP[0].w * gAge * gAge;
    q = q / float3(gSpread, gRise, gSpread);
    q.xz = float2(gTurn.x * q.x + gTurn.y * q.z, gTurn.x * q.z - gTurn.y * q.x);
    q.y  += gLate * 0.42f * smoothstep(0.28f, 2.0f, q.y);        // 上は重力で落ちてくる
    q.xz /= 1.0f + gLate * 0.25f;
    return q;
}
float Body(float3 q)
{
    float b = Jet(q, float2(0.07f, -0.04f), 4.3f, 0.50f);
    b = max(b, Jet(q, float2(-0.30f, 0.12f), 3.3f, 0.38f));
    b = max(b, Jet(q, float2(0.40f, 0.10f), 2.9f, 0.34f));
    b = max(b, Jet(q, float2(-0.78f, -0.21f), 2.2f, 0.26f));
    b = max(b, Jet(q, float2(0.92f, 0.18f), 1.8f, 0.27f));
    b = max(b, Jet(q, float2(0.28f, 0.66f), 2.3f, 0.30f));
    b = max(b, Jet(q, float2(-0.18f, -0.62f), 2.5f, 0.30f));
    const float skirt = 1.0f - length(float2((length(q.xz) - 0.85f) / 1.05f, (q.y - 0.10f) / 0.34f));
    const float veil  = 1.0f - length(float3(q.x * 0.52f, (q.y - 1.6f) * 0.52f, q.z * 0.52f));
    return max(max(b, 0.70f * skirt), veil - 0.75f + 0.62f * gLate);
}
float RvSkip(float3 p) { return (-Body(ToPlume(p)) - 1.05f + 1.6f * gGone) * 0.20f * min(gSpread, gRise) * gS; }

float Coarse(float3 pl)
{
    const float3 q = ToPlume(pl);
    const float  b = Body(q);
    if (b < -0.8f) return 0.0f;
    const float n = RvNoise(q * gP[0].z - float3(0.0f, frac(0.30f * gAge), 0.0f) + gOfs, gP[0].z / gS).r - 0.5f;
    return smoothstep(-0.12f, 0.55f, b + 1.5f * n - 1.4f * gGone);
}

RvSample RvField(float3 pl, float3 rd)
{
    RvSample s = (RvSample)0;
    float3 q = ToPlume(pl);
    if (Body(q) < -1.25f + 1.5f * gGone) return s;
    const float  f0 = gP[0].z;
    const float3 up = float3(0.0f, frac(0.30f * gAge), 0.0f);
    const float3 w = RvNoise(q * f0 * 0.71f - up + gOfs.yzx, f0 / gS).agb - 0.5f;
    q += w * (0.62f + 0.5f * gLate);
    const float  b = Body(q);
    if (b < -0.95f + 1.6f * gGone) return s;
    const float n0 = RvNoise(q * f0 - up + gOfs, f0 / gS).r - 0.5f;
    const float n1 = RvNoise(q.zxy * (f0 * 2.6f) + gOfs.zxy, f0 * 2.6f / gS).r - 0.5f;
    const float n2 = RvNoise(q.yzx * (f0 * 6.3f), f0 * 6.3f / gS).g - 0.5f;
    // 噴き上がる間は、着弾点から放射状に伸びる細い筋になる
    const float3 src = q + float3(0.0f, 0.30f, 0.0f);
    const float  ray = RvNoise(src * (1.35f / max(length(src), 0.05f)) + gOfs.xzy, 2.0f / gS).r - 0.5f;
    const float  shoot = 1.0f - smoothstep(0.35f, 1.30f, gAge);
    const float  f = b + lerp(1.45f, 0.75f, shoot) * n0 + 1.55f * shoot * ray + 0.80f * n1 + 0.42f * n2 - 1.7f * gGone;
    // 上の端と箱の横は、形の側で先に消えておく（箱が見えない）
    const float edge = (1.0f - smoothstep(4.0f, 4.7f, q.y)) * (1.0f - smoothstep(2.1f, 2.7f, length(q.xz)));
    const float dens = smoothstep(-0.12f, 0.45f, f) * edge * (1.0f - gGone);
    if (dens < 0.002f) return s;
    s.sigma = dens * gP[0].y / gS * lerp(1.0f, 0.55f, gLate);

    const float3 u = gSun * gS;
    float tau = 0.6f * dens;
    if (gSunDir.w > 0.5f) tau += gP[0].y * 0.30f * (0.45f * Coarse(pl + u * 0.22f) + 0.9f * Coarse(pl + u * 0.75f));
    const float  sky = 0.45f + 0.55f * saturate(0.75f - 0.7f * f + 0.25f * q.y);
    const float3 alb = lerp(gColB.rgb, gColC.rgb, saturate(0.55f * f + 0.25f - 0.25f * gLate)) * (1.0f + 0.35f * n1);
    s.scat = RvSmokeLit(alb, tau, sky, dot(rd, gSun), pl, 0.30f + 0.70f * saturate(0.8f - 0.35f * q.y - 0.5f * f));
    const float3 c = pl / gS - float3(0.0f, 0.31f, 0.0f);
    const float  hot = saturate(0.35f + 1.8f * n0 + 1.2f * w.y);
    s.emit = gColA.rgb * (gHeat * exp(-3.2f * dot(c, c)) * (0.25f + 2.2f * hot * hot));
    return s;
}

FxV2P  VSMain(FxVIn i) { return RvBoxVS(i); }
float4 PSMain(FxV2P i) : SV_Target { return RvMarch(i, 36u); }
