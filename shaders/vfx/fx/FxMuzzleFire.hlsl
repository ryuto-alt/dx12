// FxMuzzleFire.hlsl - 銃口の炎。口元は細く鋭い白い芯、+Z へ伸びる噴流、消炎器の 4 つの穴から左右上下がほぼ対称の噴き出し。冷えて赤く縮み、煙に変わる。
//   元: GLSL Studies（Gökay Aydoğan, MIT）vfx_realistic/02_muzzle_flash_supersonic_blast
//       https://github.com/gokayfem/glsl-studies  ライセンス文: third_party/licenses/GLSL-Studies-MIT.txt
//   変えた点: 銃と背景は移さない、64 歩 → 28 歩、穴の並び → 斜め 4 方向の噴き出し、0.15 秒の閃光に縮めた。
//   格子 [1,1], blend alpha, resolution half
//   p0 = x 長さ m, y 太さ m（ふくらんだ所の半径）, z 横の噴き出しの強さ 0..1, w 横の噴き出しの長さ m
//   p1 = x ノイズの細かさ（1 長さあたりの周回数）, y ちぎれの強さ, z 光の濃さ, w 全力で噴いている秒数（そのあと冷える）
//   colA.rgb = 色の掛け算, colB.rgb = 冷えたあとの煙の地の色
#include "FxRealVolume.hlsli"

static float3 gOfs;
static float  gReach, gCool, gRoot, gSide;

void Setup()
{
    const float hold = max(gP[1].w, 0.01f);
    gOfs   = RvSeedOfs();
    gReach = lerp(0.72f, 1.0f, FxEaseOut(gTime.x / hold)) * (0.90f + 0.20f * FxRand(1u, 5u));
    gCool  = smoothstep(hold * 0.75f, max(gTime.z, hold * 1.1f), gTime.x);          // 0 = 噴いている, 1 = 冷え切った
    gRoot  = smoothstep(hold * 0.95f, hold * 1.9f, gTime.x);                       // 口元から途切れる
    gSide  = gP[0].z * (1.0f - smoothstep(hold * 0.9f, hold * 2.0f, gTime.x));
    gRvStepBlur = 0.55f;
}
void RvBounds(out float3 lo, out float3 hi)
{
    Setup();
    const float r = max(gP[0].y * 1.7f, gP[0].w * 0.92f);
    lo = float3(-r, -r, -0.08f * gP[0].x);
    hi = float3(r, r, 1.25f * gP[0].x);
}
// 噴流の筒と、口元の横の噴き出しの範囲だけを刻む
float RvSkip(float3 p)
{
    const float jet  = length(p.xy) - gP[0].y * (0.45f + 1.2f * saturate(p.z / (0.35f * gP[0].x)));
    const float side = p.z - 0.62f * gP[0].w;
    return min(jet, max(side, length(p.xy) - gP[0].w * 1.3f)) * 0.8f;
}

RvSample RvField(float3 p, float3 rd)
{
    RvSample s = (RvSample)0;
    const float L = gP[0].x, x = p.z / L, f = gP[1].x, R = gP[0].y / L;
    const float push = 0.9f * gTime.x / max(gTime.z, 0.01f);
    // 噴き出しに引かれた模様（+Z に長い。口元ほど引き伸ばす）
    const float3 q = float3(p.xy, p.z * 0.42f - 0.40f * L * push) / L;
    const float3 w = RvNoise(q * f + gOfs, f / L).agb - 0.5f;
    const float  n0 = RvNoise((q + w * 0.14f) * (f * 1.9f) + gOfs.yzx, f * 1.9f / L).r - 0.5f;
    const float  n1 = RvNoise((q + w * 0.09f) * (f * 4.4f) + gOfs.zxy, f * 4.4f / L).r - 0.5f;
    const float  n = gP[1].y * (n0 + 0.55f * n1);

    // 前への噴流: 針の先のような根元 → 半分の所でふくらむ → 先は舌になってほどける
    float body = 0.0f, core = 0.0f;
    if (x > -0.03f)
    {
        const float u = x / gReach;
        const float wide = R * (0.10f + 0.90f * smoothstep(0.03f, 0.55f, u)) * (1.0f - 0.55f * smoothstep(0.60f, 1.10f, u));
        const float2 c = p.xy / L + w.xy * (0.30f * R * smoothstep(0.10f, 0.6f, u));
        const float grow = smoothstep(0.05f, 0.50f, u);
        const float d = length(c) / wide + 1.9f * n * grow;
        body = (1.0f - smoothstep(0.20f, 1.15f, d)) * (1.0f - smoothstep(0.55f, 1.12f, u + 0.75f * n)) * smoothstep(-0.03f, 0.005f, x);
        // 白い芯。口で一番細く明るく、長さの 6 割で消える槍
        const float cw = R * (0.070f + 0.26f * smoothstep(0.0f, 0.40f, u)) ;
        core = FxBell(length(c) / cw) * (1.0f - smoothstep(0.18f, 0.66f, u + 0.45f * n)) * smoothstep(-0.03f, 0.0f, x);
    }
    // 横の噴き出し: xy の 4 象限で折り返すので、どこから見ても左右と上下がほぼそろう。ちぎれ方だけがノイズで変わる
    float side = 0.0f;
    if (gSide > 0.01f)
    {
        const float  len = gP[0].w * gReach;
        const float3 m = float3(abs(p.xy), p.z - 0.02f * L);
        const float3 dir = normalize(float3(0.62f, 0.78f, 0.36f));
        const float  a = dot(m, dir), v = saturate(a / len);
        const float  e = length(m - dir * clamp(a, 0.0f, len)) / (len * (0.045f + 0.30f * v * (1.25f - v))) + 1.7f * n * smoothstep(0.10f, 0.55f, v);
        side = gSide * (1.0f - smoothstep(0.10f, 1.10f, e)) * (1.0f - smoothstep(0.50f, 1.05f, v + 0.65f * n));
        core += 0.8f * gSide * FxBell(length(m - dir * a) / (0.030f * len + 0.05f * a)) * (1.0f - smoothstep(0.05f, 0.45f, v)) * step(0.0f, a);
    }
    core *= 1.0f - smoothstep(0.0f, 0.45f, gCool);
    // 冷えると口元から途切れ、縁から縮み、赤くなって煙に変わる
    body *= 1.0f - gRoot * (1.0f - smoothstep(0.15f, 0.55f, x));
    const float shape = max(body, side);
    const float dens = smoothstep(0.02f + 0.36f * gCool, 0.34f + 0.42f * gCool, shape + 0.25f * n * gCool);
    const float total = max(dens, core);
    if (total < 0.003f) return s;
    const float temp = saturate(0.10f + 0.58f * shape - 0.42f * n + 0.70f * core - 0.62f * gCool);
    s.glow  = gColA.rgb * RvFire(temp) * ((dens * lerp(0.35f, 1.0f, shape) + 1.6f * core) * gP[1].z / L) * (1.0f - smoothstep(0.55f, 1.0f, gCool));
    const float smoke = dens * smoothstep(0.15f, 0.7f, gCool) * (1.0f - smoothstep(0.85f, 1.0f, gCool));
    s.sigma = (dens * 5.0f + smoke * 4.0f) / L;                           // 炎も奥を隠す（明るい場面で背景が足されて桃色に薄まらない）
    s.scat  = RvSmokeLit(gColB.rgb, 0.6f * shape, 0.8f, dot(rd, RvSunLocal()), p, 0.35f) * smoothstep(0.35f, 0.8f, gCool);
    return s;
}

FxV2P  VSMain(FxVIn i) { return RvBoxVS(i); }
float4 PSMain(FxV2P i) : SV_Target { return RvMarch(i, 28u); }
