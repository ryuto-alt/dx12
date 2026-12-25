// FxPebbles.hlsli - 小石の動き（FxPebbles = 石そのもの, FxPebbleShadow = 床の接触の影 が共に使う）。自作。
//   p0 = 出方（0 = 浮いて弾ける, 1 = 吸い込まれ続ける, 2 = 噴き上げられて落ち、跳ねて止まる）, 湧く輪の半径 m, 輪の幅の割合 0..1（1 = 円盤）, 床の高さ m（ローカル）
//   p1 = 大きさ 最小 m, 最大 m, 浮く高さ m / 吸い込む先の高さのばらつき m, 回る速さ（度/秒） / 出方 2: 角の赤熱の強さ
//   p2 = 出方 0: 浮き始める秒, 浮き切る秒, 弾ける秒, 弾ける速さ m/秒 / 出方 1: 1 回の秒 最小, 最大, 軸のまわりを回る角度（度）, 始まる秒
//        出方 2: 横の速さ m/秒, 上への速さ 最小, 最大, 重力 m/秒^2
//   p3 = 出方 1: 吸い込む先 xyz（ローカル）, w = 種（石と影で同じ数にする）   p4 = 出方 1: 脈の始まる秒, 脈の周期 秒（不ぞろいな拍。FxMagic の MgBeatT。0 = なし。多くの石が脈に合わせて吸われる）
#ifndef UNO_FX_PEBBLES_HLSLI
#define UNO_FX_PEBBLES_HLSLI
#include "FxMagic.hlsli"
struct PbRock { bool ok; uint id; float3 c; float sz, spin, age, pull; };
// 種を足し込むだけの乱数。FxRand はレイヤーごとに違う数になるので、石と影で場所がずれる
float PbRand(uint id, uint salt) { return float(FxPcg(FxPcg(id + salt * 0x9E3779B9u) ^ (uint(gP[3].w) * 7919u + 17u)) >> 8) * (1.0f / 16777216.0f); }
float PbBounce(float vy, float g, float t, out float slide)
{
    const float e = 0.32f, T0 = 2.0f * vy / g, T1 = T0 * e, T2 = T1 * e;
    slide = min(t, T0) + 0.50f * clamp(t - T0, 0.0f, T1) + 0.22f * clamp(t - T0 - T1, 0.0f, T2);
    if (t < T0) return vy * t - 0.5f * g * t * t;
    t -= T0; vy *= e; if (t < T1) return vy * t - 0.5f * g * t * t;
    t -= T1; vy *= e; return t < T2 ? vy * t - 0.5f * g * t * t : 0.0f;
}
PbRock PbMove(uint id0)
{
    PbRock o = (PbRock)0; uint id = id0; const float t = gTime.x, fl = gP[0].w; const bool suck = gP[0].x > 0.5f && gP[0].x < 1.5f, blast = gP[0].x > 1.5f; float T = t, x = 0.0f, L = 1.0f;
    if (suck)
    {
        L = lerp(gP[2].x, gP[2].y, PbRand(id0, 1u)); float s = (t - gP[2].w) / L - PbRand(id0, 2u);
        if (gP[4].y > 0.0f && PbRand(id0, 51u) < 0.65f) { const float a = t - gP[4].x; int k = int(floor(a / gP[4].y)); if (MgBeatT(k, gP[4].y) <= a) ++k; if (MgBeatT(k, gP[4].y) <= a) ++k; if (MgBeatT(k - 1, gP[4].y) > a) --k; const float b0 = MgBeatT(k - 1, gP[4].y); L = MgBeatT(k, gP[4].y) - b0; s = float(k) + (a - b0) / L - 0.10f * PbRand(id0, 2u); }   // 脈の山で吸い切られる
        if (s < 0.0f) return o;
        id = id0 + 1031u * uint(floor(s)); x = frac(s); T = x * L;
    }
    const float r0 = PbRand(id, 3u), r1 = PbRand(id, 4u), big = PbRand(id, 5u), sz0 = lerp(gP[1].x, gP[1].y, big * big * big), a0 = blast ? (lerp(r0, 0.20f + 0.60f * r0, big * big) - 0.25f) * FX_TAU : r0 * FX_TAU, rad = gP[0].y * lerp(1.0f, lerp(sqrt(r1), 1.0f, blast || suck ? 0.0f : big * big), gP[0].z);   // 大きい岩は外側に置き、柱の正面（-Z 側）をふさがない
    float3 c = float3(cos(a0) * rad, fl + sz0 * 0.22f, sin(a0) * rad); float sz = sz0, spin = 0.0f, age = 0.0f, pull = 0.0f;
    if (blast)
    {
        const float vh = gP[2].x * lerp(0.25f + 0.75f * sqrt(PbRand(id, 6u)), 0.80f, big * big), vy = lerp(gP[2].y, gP[2].z, PbRand(id, 7u)) * (1.0f - 0.35f * big); float sl; const float y = PbBounce(max(vy, 0.1f), max(gP[2].w, 0.1f), t, sl);
        c += float3(cos(a0), 0, sin(a0)) * (vh * sl); c.y += y; spin = sl * (3.0f + 11.0f * PbRand(id, 8u)) * (1.0f - 0.6f * big); age = t;
        sz *= smoothstep(0.0f, 0.03f, t + 0.02f) * (1.0f - smoothstep(0.80f, 1.0f, gTime.y + 0.12f * r1));
    }
    else if (suck)
    {
        const float lift = smoothstep(0.12f, 1.0f, x); pull = pow(x, gP[4].y > 0.0f ? 4.0f : 2.6f); const float sw = radians(gP[2].z) * pull;
        c.xz = FxRot(c.xz, sw); c.xz += (FxNoise2(float2(T * 9.0f, float(id0))) - 0.5f) * 0.02f * step(x, 0.3f);     // 初めは床で震える
        const float3 to = gP[3].xyz + float3((PbRand(id, 6u) - 0.5f) * 0.7f, (PbRand(id, 7u) - 0.5f) * gP[1].z, 0.0f);
        c = lerp(c, to, pull); c.y += lift * lift * 0.35f * (1.0f - pull) * r1; spin = pull * 14.0f;
        sz *= smoothstep(0.0f, 0.10f, x) * (1.0f - smoothstep(0.88f, 0.99f, x));
    }
    else
    {
        const float st = gP[2].x + 0.45f * r1 * (gP[2].y - gP[2].x), up = smoothstep(0.0f, 1.0f, saturate((min(t, gP[2].z) - st) / max(gP[2].y - st, 1e-3f))); age = max(t - gP[2].z, 0.0f);
        const float H = gP[1].z * (0.25f + 0.75f * PbRand(id, 8u)) * (1.0f - 0.5f * big), hov = up * (H + 0.05f * sin(t * 2.1f + r0 * 40.0f)); c.xz = FxRot(c.xz, radians(gP[1].w) * up * max(min(t, gP[2].z) - st, 0.0f));
        spin = up * (min(t, gP[2].z) - st) * (0.6f + 2.0f * r1) + age * 7.0f * exp(-age * 1.5f) * up;
        const float v = gP[2].w * (0.35f + 0.9f * PbRand(id, 9u)) * up, dr = (1.0f - exp(-1.3f * age)) / 1.3f, y = hov + v * 0.75f * dr - 4.9f * age * age;
        c.xz += normalize(c.xz + 1e-4f) * v * min(dr, 0.55f + 0.25f * r1); c.y += y > 0.0f ? y : 0.10f * up * abs(sin(age * 9.0f)) * exp(-age * 3.0f);
        sz *= smoothstep(gP[2].x - 0.3f, gP[2].x, t) * (1.0f - smoothstep(0.86f, 1.0f, gTime.y + 0.1f * r1));
    }
    o.ok = sz > 1e-4f; o.id = id; o.c = c; o.sz = sz; o.spin = spin; o.age = age; o.pull = pull;
    return o;
}
#endif
