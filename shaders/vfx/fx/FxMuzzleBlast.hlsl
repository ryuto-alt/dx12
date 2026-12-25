// FxMuzzleBlast.hlsl - 銃口の炎（2 コマの勝負）。1 コマ目は口元の小さな白い芯と横の噴き出し、2 コマ目は口元のすぐ先から燃え上がる黄白の炎（主役）、3 コマ目は赤い切れ端だけ。
//   自作。1 発ごとの形は種（gLook.z）で決まる。消えるときは口元から離れ、縁からちぎれて細くなる（薄くしない）
//   格子 [1,1], blend alpha, resolution half
//   p0 = x 前への長さ m, y ふくらんだ所の半径 m, z 横の噴き出しの長さ m, w 全力で噴いている秒
//   p1 = x ノイズの細かさ（1 長さあたりの周回数）, y ちぎれの強さ, z 光の濃さ, w くびれの強さ 0..1
//   p2 = x 発射の大きさ（0 = 1 と同じ。0.2 はほぼ不発、1.5 は大きい）
//   colA.rgb = 色の掛け算
#include "FxRealVolume.hlsli"

static float3 gOfs, gBend;
static float  gSize, gBall;   // 発射の大きさ, 火球の育ち 0..1
static float  gReach, gCool, gRoot, gBig;
static float4 gJet[3];    // xyz = 向き, w = 長さ m
static float  gFat[3];

void Setup()
{
    const float hold = max(gP[0].w, 0.01f), t = gTime.x;
    gOfs   = RvSeedOfs();
    gSize  = gP[2].x > 0.0f ? gP[2].x : lerp(0.75f, 1.30f, FxRand(6u, 5u)); gBall = smoothstep(0.0f, 0.013f, t) * smoothstep(0.12f, 0.50f, gSize);
    gBig   = lerp(0.90f, 1.12f, FxRand(1u, 5u)) * pow(gSize, 0.42f);
    gReach = lerp(0.70f, 1.0f, FxEaseOut(t / hold)) * gBig;
    gCool  = smoothstep(hold * 0.95f, max(gTime.z, hold * 1.1f), t);
    gRoot  = 0.10f * smoothstep(hold * 0.60f, hold, t) + 0.26f * smoothstep(hold, gTime.z, t);                      // 口元から離れていく
    const float ba = FxRand(2u, 6u) * FX_TAU;
    gBend  = float3(cos(ba), sin(ba), 0.0f) * lerp(0.03f, 0.13f, FxRand(3u, 6u));
    const float flip = FxRand(4u, 6u) > 0.5f ? 1.0f : -1.0f;                    // 大きく噴く側が、発射ごとに左右で入れ替わる
    const float base[3] = { 40.0f, 148.0f, 268.0f }, len[3] = { 1.0f, 0.80f, 0.68f };
    [unroll] for (uint k = 0u; k < 3u; ++k)
    {
        const float a = radians(base[k] + (FxRand(k, 11u) - 0.5f) * 40.0f), z = lerp(0.12f, 0.42f, FxRand(k, 12u));
        const float grow = lerp(0.62f, 1.0f, FxEaseOut(t / (hold * 0.7f))) * (1.0f + 0.35f * gCool);
        gJet[k] = float4(normalize(float3(cos(a) * flip, sin(a), z)), gP[0].z * len[k] * lerp(0.62f, 1.30f, FxRand(k, 13u)) * grow * (1.0f - 0.55f * smoothstep(hold * 0.5f, hold, t)) * saturate(0.5f + 0.5f * gSize));
        gFat[k] = lerp(0.75f, 1.35f, FxRand(k, 14u));
    }
    gRvStepBlur = 0.70f;
}
void RvBounds(out float3 lo, out float3 hi)
{
    Setup();
    const float r = gP[0].y * 3.1f + length(gBend.xy) * gP[0].x * 0.9f, L = gP[0].x * gReach * 1.30f;
    lo = float3(-r, -r, -0.05f); hi = float3(r, r, L);
    [unroll] for (uint k = 0u; k < 3u; ++k) { const float3 e = gJet[k].xyz * gJet[k].w * 1.12f; const float w = 0.46f * gJet[k].w; lo = min(lo, e - w); hi = max(hi, e + w); }
}
float RvSkip(float3 p)
{
    float d = length(p.xy) - gP[0].y * (0.75f + 2.35f * saturate(p.z / (0.35f * gP[0].x))) - length(gBend.xy) * gP[0].x * 0.9f * saturate(p.z / gP[0].x) * saturate(p.z / gP[0].x);
    [unroll] for (uint k = 0u; k < 3u; ++k) { const float L = gJet[k].w; d = min(d, length(p - gJet[k].xyz * clamp(dot(p, gJet[k].xyz), 0.0f, L * 1.12f)) - 0.44f * L); }
    return d * 0.8f;
}

RvSample RvField(float3 p, float3 rd)
{
    RvSample s = (RvSample)0;
    const float L = gP[0].x, f = gP[1].x, u = p.z / (L * gReach);
    const float push = 1.7f * gTime.x / max(gTime.z, 0.01f);
    // 前へ引き伸ばされた模様。ガスの流れに乗って前へ走る
    const float3 q = float3(p.xy, p.z * 0.52f - 0.34f * L * push) / L;
    const float3 w = RvNoise(q * f + gOfs, f / L).agb - 0.5f;
    const float  n0 = RvNoise((q + w * 0.16f) * (f * 1.8f) + gOfs.yzx, f * 1.8f / L).r - 0.5f;
    const float  n1 = RvNoise((q + w * 0.10f) * (f * 4.2f) + gOfs.zxy, f * 4.2f / L).r - 0.5f;
    const float  n = gP[1].y * (n0 + 0.60f * n1) * lerp(0.30f, 1.0f, smoothstep(0.10f, 0.85f, length(p.xy) / (gP[0].y * lerp(0.4f, 1.4f, saturate(u * 3.0f)))));     // 食われるのは縁から。芯に穴を開けない

    // 前への噴流: 細い口 → 小さなふくらみ → くびれ → 大きくふくらみ → 何本かの舌に裂ける
    float body = 0.0f, core = 0.0f, thread = 0.0f, thin = 1.0f;
    if (u > -0.05f && u < 1.35f)
    {
        const float cell = FxBell((u - 0.10f) / 0.075f), neck = gP[1].w * FxBell((u - 0.225f) / 0.055f);
        const float main_ = smoothstep(0.10f, 0.42f, u) * (1.0f - 0.80f * smoothstep(0.46f, 1.0f, u)) * lerp(0.30f, 1.0f, gBall);
        const float R = gP[0].y * (0.16f + 0.26f * cell + 0.84f * main_) * (1.0f - 0.45f * neck) * sqrt(gBig);
        const float2 c = p.xy - gBend.xy * (L * u * u) + w.xy * (0.55f * gP[0].y * smoothstep(0.15f, 0.8f, u));
        const float tear = smoothstep(0.10f, 0.55f, u);
        const float d = length(c) / R + 2.1f * n * tear + 0.5f * n + 2.0f * smoothstep(2.2f, 3.0f, length(c) / gP[0].y);   // 箱の外へ出る前に必ず消える
        body = (1.0f - smoothstep(0.30f, 1.10f, d)) * (1.0f - smoothstep(0.62f, 1.10f, u + 0.95f * n)) * smoothstep(-0.03f, 0.005f, u) * (1.0f - smoothstep(0.80f, 1.02f, u + 0.12f * n));
        body *= smoothstep(gRoot - 0.10f, gRoot + 0.10f, u + 0.5f * n + 0.10f * step(gRoot, 0.001f));
        // 口元と本体をつなぐ薄い炎。本体が離れても、消えるまで筋の根元に残る
        const float tr = gP[0].y * (0.16f + 1.35f * saturate(u)); thin = clamp(gP[0].y * 1.1f / tr, 1.0f, 6.0f);      // 細い所ほど濃くする（同じ濃さだと、薄すぎて透けて消える）
        thread = (1.0f - smoothstep(0.30f, 1.05f, length(c) / tr + 0.9f * n + 0.25f * w.x)) * smoothstep(-0.03f, 0.005f, u) * (1.0f - smoothstep(gRoot + 0.26f, gRoot + 0.50f, u)) * (1.0f - smoothstep(0.88f, 1.02f, gTime.x / max(gTime.z, 0.01f)));
        core = FxBell(length(c) / (gP[0].y * (0.12f + 0.30f * cell + 0.40f * main_))) * (1.0f - smoothstep(0.34f, 0.80f, u + 0.8f * n)) * (1.0f - 0.55f * neck) * smoothstep(-0.03f, 0.0f, u);
    }
    // 横の噴き出し: 1 本ずつ向き・長さ・太さが違う。先はちぎれて流れる
    float side = 0.0f;
    [unroll] for (uint k = 0u; k < 3u; ++k)
    {
        const float  len = gJet[k].w, a = dot(p, gJet[k].xyz), v = a / len;
        if (v < -0.05f || v > 1.15f) continue;
        const float  r = length(p - gJet[k].xyz * a) / len, wd = gFat[k] * (0.035f + 0.27f * saturate(v) * (1.22f - saturate(v)));
        if (r > 0.44f) continue;
        const float  m = gP[1].y * 1.25f * (RvNoise((p - gJet[k].xyz * (a * 0.72f + 0.30f * L * push)) / L * (f * 3.4f) + gOfs.yxz + float(k) * 0.23f, f * 3.4f / L).r - 0.5f);   // 模様も、噴く向きへ引き伸ばす（前向きの模様のままだと、皿を重ねた形に切れる）
        const float  e = r / wd + 2.0f * m * smoothstep(0.05f, 0.45f, v) + 2.0f * smoothstep(0.30f, 0.42f, r);
        const float  cut = smoothstep(0.0f, 0.22f, v - 1.25f * gCool + 0.10f + 0.5f * m);
        side = max(side, (1.0f - smoothstep(0.25f, 1.10f, e)) * (1.0f - smoothstep(0.58f, 1.05f, v + 0.8f * m)) * cut);
        core = max(core, 0.95f * FxBell(r / (0.022f + 0.07f * saturate(v))) * (1.0f - smoothstep(0.10f, 0.55f, v)) * step(0.0f, a));
    }
    core *= 1.0f - smoothstep(0.0f, 0.40f, gCool);
    // 冷えると縁から食われて細い切れ端になる
    const float shape = max(body, side);
    const float dens = max(smoothstep(0.03f + 0.52f * gCool, 0.26f + 0.60f * gCool, shape + 0.45f * n * gCool), 0.55f * thread);
    const float total = max(dens, core);
    if (total < 0.003f) return s;
    const float temp = max(saturate(0.10f + 0.50f * shape - 0.75f * n + 0.75f * core - 0.42f * gCool), thread * saturate(0.50f - 0.35f * n));
    s.glow  = gColA.rgb * RvFire(temp) * ((dens * lerp(0.30f, 1.0f, max(shape, 0.6f * thread)) * lerp(1.0f, thin, thread) + 1.9f * core) * gP[1].z / L);
    s.sigma = dens * 5.0f * lerp(1.0f, thin, thread) / L;                                                  // 炎も奥を隠す（明るい場面で背景が足されて薄まらない）
    return s;
}

FxV2P  VSMain(FxVIn i) { return RvBoxVS(i); }
float4 PSMain(FxV2P i) : SV_Target { return RvMarch(i, 64u); }
