// FxFireball.hlsl - 燃料の爆発の火の玉。地面の球 → 傘と柱に分かれて昇る → 冷えて黒い煙になり、ちぎれて消える。
//   元: GLSL Studies（Gökay Aydoğan, MIT）vfx_realistic/01_fuel_air_fireball_explosion
//       https://github.com/gokayfem/glsl-studies  ライセンス文: third_party/licenses/GLSL-Studies-MIT.txt
//   変えた点: 192 歩 + 影 3 回 → 32 歩 + 影 2 回、格子ノイズ → 3D テクスチャ、広がりを実際の爆発の速さに、消え方は薄くするだけでなく形を削る。
//   格子 [1,1], blend alpha, resolution half
//   p0 = x 大きさ m（1 単位。傘の半径がほぼこの値）, y 濃さ, z ノイズの細かさ（1 単位あたりの周回数）, w 凹凸の強さ
//   p1 = x 時刻の速さ, y 冷え始め（秒）, z 冷え切る（秒）, w 消え始め（秒。消え終わりは duration）
//   colA.rgb = 炎の色の掛け算, colB.rgb = 煙の地の色（アルベド）, colC.rgb = 足元の土ぼこりの色
#include "FxRealVolume.hlsli"

static float  gAge, gSpread, gHeight, gGone, gS;
static float3 gSun, gOfs;
static float  gHull = 0.0f;

void Setup()
{
    gS   = max(gP[0].x, 0.05f);
    gAge = gTime.x * gP[1].x;
    gSpread = 0.10f + 0.86f * (1.0f - exp(-6.5f * gAge)) + 0.075f * gAge;
    gHeight = 0.24f + 1.42f * (1.0f - exp(-1.55f * gAge)) + 0.24f * gAge;
    gGone   = smoothstep(gP[1].w, max(gTime.z * gP[1].x, gP[1].w + 0.1f), gAge);
    gSun = RvSunLocal();
    gOfs = RvSeedOfs();
}
void RvBounds(out float3 lo, out float3 hi)
{
    Setup();
    const float w = (1.55f * gSpread + 0.42f) * gS;
    lo = float3(-w, 0.0f, -w);
    hi = float3(w + 0.07f * gAge * gS, (gHeight + 1.12f * gSpread + 0.36f) * gS, w);
}
float SMin(float a, float b, float k) { const float h = saturate(0.5f + 0.5f * (b - a) / k); return lerp(b, a, h) - k * h * (1.0f - h); }

float Hull(float3 p)   // 1 単位の空間
{
    const float3 q = (p - float3(0.07f * gAge, gHeight, 0.0f)) / gSpread;
    float h = length(q * float3(0.83f, 1.16f, 1.0f)) - 0.99f;
    h = SMin(h, length(q - float3(-0.92f, -0.12f, 0.15f)) - 0.63f, 0.23f);
    h = SMin(h, length(q - float3(0.93f, -0.22f, -0.05f)) - 0.55f, 0.23f);
    h = SMin(h, length(q - float3(-0.21f, 0.45f, 0.03f)) - 0.60f, 0.24f);
    h = SMin(h, length(q - float3(0.44f, -0.22f, 0.57f)) - 0.56f, 0.16f);
    h = SMin(h, length(q - float3(-0.30f, -0.18f, -0.62f)) - 0.54f, 0.16f);
    h = lerp(length(q * float3(0.84f, 1.0f, 0.94f)) - 1.08f, h, smoothstep(0.15f, 0.8f, gAge));
    // 柱と、地面を転がる裾
    const float r = length(p.xz - float2(0.055f * p.y, 0.0f));
    const float thin = 1.0f - 0.40f * smoothstep(1.2f, 3.4f, gAge);
    const float sy = 2.7f * p.y;
    const float stem = length(float2(r, max(p.y - gHeight, 0.0f))) - (0.38f + 0.22f * exp(-sy * sy) + 0.16f * smoothstep(0.7f, 1.7f, p.y)) * gSpread * thin;
    float base = length(float2(r * 0.67f, p.y * 1.8f)) - 0.54f * gSpread * thin;
    const float skirt = length(float2(0.48f * (r - 1.17f * gSpread), p.y * 1.28f)) - 0.16f * gSpread;
    base = SMin(base, skirt + 0.21f * smoothstep(1.3f, 2.5f, gAge), 0.17f);
    return SMin(h * gSpread, SMin(base, stem, 0.14f), 0.22f);
}
float RvSkip(float3 p) { return (Hull(p / gS) - 0.36f + 0.50f * gGone) * 0.85f * gS; }

// 昇る芯に外側が巻き込まれる流れ（渦の輪）を逆にたどった座標
float3 Flow(float3 p)
{
    float3 q = (p - float3(0.07f * gAge, gHeight, 0.0f)) / gSpread;
    const float  r = length(q.xz);
    const float2 a = float2(r - 0.77f, q.y + 0.1f);
    const float  ang = (0.09f + 0.42f * min(gAge, 1.5f)) * exp(-1.65f * dot(a, a)) * smoothstep(0.0f, 0.55f, r);
    const float2 b = FxRot(a, -ang) - a;
    q.xz += q.xz * (b.x / max(r, 1e-3f));
    q.y  += b.y - 0.22f * gAge;
    q.y  += 0.30f * min(gAge, 1.0f) * (smoothstep(-1.7f, -0.1f, p.y - gHeight) - 1.0f);   // 上下のずれは途中で止める（伸ばし続けると水平の板に見える）
    return q;
}
// 影用。形と一番大きい塊だけ
float Coarse(float3 p)
{
    const float d = Hull(p);
    if (d > 0.36f) return 0.0f;
    const float n = RvNoise(Flow(p) * gP[0].z + gOfs, gP[0].z / gS).r - 0.5f;
    return smoothstep(-0.05f, 0.14f, 0.55f * gP[0].w * n - d - 0.06f - 0.45f * gGone);
}

RvSample RvField(float3 pl, float3 rd)
{
    RvSample s = (RvSample)0;
    const float3 p = pl / gS;
    const float  d = Hull(p);
    if (d > 0.40f) return s;

    const float  f0 = gP[0].z;
    float3 q = Flow(p);
    const float4 wn = RvNoise(q * f0 * 0.83f + gOfs.zxy, f0 / gS);
    const float3 w = wn.agb - 0.5f;
    q += w * 0.30f;
    const float n0 = RvNoise(q * f0 + gOfs, f0 / gS).r - 0.5f;
    const float n1 = RvNoise(q.zxy * (f0 * 2.7f) + gOfs.yzx, f0 * 2.7f / gS).r - 0.5f;
    const float4 nd = RvNoise(q.yzx * (f0 * 6.9f), f0 * 6.9f / gS);
    const float n2 = nd.g - 0.5f;
    const float f = n0 + 0.55f * n1 + 0.30f * n2;                       // 塊が盛り上がる所で大きい

    const float ground = 1.0f - smoothstep(0.06f, 0.44f, p.y);
    float depth = gP[0].w * (0.62f * f + 0.10f * w.y) * lerp(1.0f, 0.5f, ground) - d - 0.06f - 0.05f * ground;
    depth -= 0.42f * gGone;                                             // 消えるときは縁からちぎれる
    depth -= 0.55f * smoothstep(0.16f, 0.40f, d);                       // 箱と飛ばし先の手前で必ず消える
    const float cool = smoothstep(0.8f, 3.0f, gAge);                    // 冷えるほど縁がやわらかく、薄くなる
    const float dens = smoothstep(-0.03f - 0.03f * cool, 0.075f + 0.16f * cool + 0.38f * gGone, depth);
    if (dens < 0.002f) return s;

    // 熱: 塊のくぼみと芯が熱く、盛り上がった面から冷える
    const float crown = (p.y - gHeight) / gSpread;
    float heat = 0.31f + 1.1f * w.z + 0.55f * w.x - 1.65f * f + 1.24f * depth - 0.46f * crown - 0.11f * p.x;
    heat = lerp(0.10f + 0.6f * w.y - 0.9f * f, heat, smoothstep(-1.18f, -0.51f, crown));
    heat = max(heat, 1.68f - 1.99f * length(p * float3(1.0f, 0.86f, 1.0f)) / gSpread - f * 0.8f + 0.7f * w.z);
    heat += 0.24f * (1.0f - smoothstep(0.03f, 0.22f, gAge)) + 0.16f * (1.0f - smoothstep(0.28f, 1.25f, gAge));
    heat -= 1.75f * smoothstep(gP[1].y, gP[1].z, gAge);
    const float dust = ground * smoothstep(0.62f, 1.14f, length(p.xz) / max(gSpread, 0.4f)) * smoothstep(0.1f, 0.5f, gAge);
    heat -= 1.1f * dust;
    const float h = saturate(heat * 0.60f);                             // 白は芯だけ。塊の面は黄 → 橙 → 深い赤 → 煤

    s.sigma = dens * gP[0].y * (1.0f - 0.80f * dust) * (1.0f - 0.55f * cool) * pow(1.0f - gGone, 1.5f) / gS;
    s.emit  = gColA.rgb * RvFire(h) * (smoothstep(0.06f, 0.30f, h) * (1.0f - gGone));

    float tau = 0.0f;
    if (gSunDir.w > 0.5f) tau = 1.1f * Coarse(p + gSun * 0.12f) + 1.9f * Coarse(p + gSun * 0.36f);
    tau += 1.4f * max(depth, 0.0f);
    tau *= 1.25f;
    const float sky = (0.35f + 0.65f * saturate(0.55f + 0.45f * crown + 1.3f * f)) * exp(-1.2f * max(depth, 0.0f));
    // 燃えている間は煤で黒く、冷えるにつれて土ぼこりを巻いた灰色へ（明るい場面でも炎のまわりが白く薄まらない）
    const float soot = 1.0f - 0.72f * (1.0f - smoothstep(0.9f, 2.4f, gAge)) * (1.0f - dust);
    const float3 alb = lerp(gColB.rgb, gColC.rgb, dust) * ((0.85f + 0.5f * n1) * soot);
    const float own = exp(-1.6f * max(depth, 0.0f)) * (0.25f + 0.75f * saturate(0.45f - 0.75f * crown - 0.9f * f));   // 火の照り返しは下側とくぼみに
    s.scat = RvSmokeLit(alb, tau, sky, dot(rd, gSun), pl, own);
    // 隣の炎に照らされた煙の内側（熱と一緒に消える）
    const float lit = (1.0f - smoothstep(gP[1].y * 0.6f, gP[1].z, gAge)) * exp(-2.0f * abs(p.y - gHeight + 0.59f) - 0.4f * length(p.xz));
    const float gap = saturate(0.45f - 1.6f * f);                        // くぼみだけが照らされる
    s.emit += gColA.rgb * float3(0.42f, 0.075f, 0.009f) * (lit * gap * gap);
    return s;
}

FxV2P  VSMain(FxVIn i) { return RvBoxVS(i); }
float4 PSMain(FxV2P i) : SV_Target { return RvMarch(i, 32u); }
