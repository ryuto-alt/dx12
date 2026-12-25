// FxCircle.hlsli - 召喚の魔法陣（FxCircleFloor / FxCircleRings / FxCirclePillar / FxCircleAsh）の共通部。線の描き方と時刻。自作（文字の形は FxSigil と同じ考え方で描き直した）。
//   4 つのレイヤーは同じ p0〜p1 を使う。start は 0 にそろえる
//     p0 = 半径 m, 床の陣を描き終わる秒, 発動の秒（柱が立つ）, 終わり始める秒（線が灰になり、輪が 1 点へ縮む）
//     p1 = 終わり切る秒, 線の太さの倍率, 陣が回る速さ（度/秒）, 縮む先の高さ m
#ifndef UNO_FX_CIRCLE_HLSLI
#define UNO_FX_CIRCLE_HLSLI
#include "FxMagic.hlsli"

float CcEnd()    { return saturate((gTime.x - gP[0].w) / max(gP[1].x - gP[0].w, 1e-3f)); }
float CcAge()    { return gTime.x - gP[0].z; }                                            // 発動からの秒
float CcHit()    { const float a = CcAge(); return a < 0.0f ? 0.0f : exp(-max(a - 0.033f, 0.0f) * 9.0f); }
// 出ている間の脈: 0.55 秒ごとに強く打って緩み、終わる直前に一度大きく膨らむ。0 = ふだん
float CcPulse()
{
    const float a = CcAge(); if (a < 0.0f) return 0.0f;
    const float left = gP[0].w - gTime.x, p = frac(a / 0.55f) * 0.55f;
    return exp(-p * 6.5f) * smoothstep(0.0f, 0.045f, p) * step(0.5f, a) * smoothstep(0.25f, 0.45f, left) * 0.8f + 1.5f * smoothstep(0.30f, 0.05f, left) * (1.0f - smoothstep(0.0f, 0.22f, -left));
}
float CcSeg(float2 p, float2 a, float2 b) { const float2 pa = p - a, ba = b - a; return length(pa - ba * saturate(dot(pa, ba) / max(dot(ba, ba), 1e-6f))); }
float CcRune(float2 p, uint id)          // -0.5..0.5 の升に、3〜4 画の角ばった文字。画は番号から選ぶ
{
    const float2 g[6] = { float2(-0.26f, 0.42f), float2(0.26f, 0.42f), float2(-0.26f, 0.0f), float2(0.26f, 0.0f), float2(-0.26f, -0.42f), float2(0.26f, -0.42f) };
    const uint h = FxPcg(id * 7919u + 13u); float d = CcSeg(p, float2(0.0f, 0.42f), float2(0.0f, (h & 1u) ? -0.42f : -0.16f));
    d = min(d, CcSeg(p, g[(h >> 1) % 6u], float2(0.0f, 0.16f)));
    d = min(d, CcSeg(p, g[(h >> 4) % 6u], g[(h >> 8) % 6u]));
    if (h & 4096u) d = min(d, abs(length(p - float2(0.0f, -0.02f)) - 0.15f));
    else           d = min(d, CcSeg(p, float2(0.0f, -0.16f), g[4u + ((h >> 13) & 1u)]));
    return d;
}
#endif
