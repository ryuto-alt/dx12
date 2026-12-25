// FxRift.hlsli - 裂け目の門（FxRiftGate / FxRiftWarp / FxRiftFloor）の共通部。形と時刻。自作。
//   縦のひびが走る → 引き裂かれて開く → 荒れた縁のまま揺れる。ローカルの XY 平面（法線 Z）に立つ。原点は門の中心
//     p0 = 開いたときの横の半分 m, 縦の半分 m, 裂け始める秒, 開き終わる秒
//     p1 = 縁の荒れ（大きい歯の幅）m, 光の帯の太さ m, 閉じ始める秒（0 = 閉じない）, 閉じ終わる秒
#ifndef UNO_FX_RIFT_HLSLI
#define UNO_FX_RIFT_HLSLI
#include "FxMagic.hlsli"

float  RfClose() { return gP[1].z > 0.0f ? saturate((gTime.x - gP[1].z) / max(gP[1].w - gP[1].z, 1e-3f)) : 0.0f; }
float2 RfAxes()   // x = 横の半分, y = 縦の半分（m）
{
    const float t = gTime.x, T = gP[0].z, c = RfClose();
    // 溜め: 火花が 1 点灯り、少し裂けかけて閉じる（失敗）。それから上下へ一気に走る
    const float u = t / max(T, 1e-3f), fail = 0.34f * FxEaseOut(u / 0.16f) * (1.0f - 0.80f * smoothstep(0.20f, 0.34f, u)), up = max(fail, FxEaseOut((u - 0.44f) / 0.44f)), x = saturate((t - T) / max(gP[0].w - T, 1e-3f));
    // 2 コマで 6 割まで一気に裂け、行き過ぎて、戻る
    const float o = x <= 0.0f ? 0.0f : 1.0f - exp(-x * 9.0f) * cos(x * 10.0f);
    const float quake = 0.6f + 0.4f * sin(t * 61.0f) * step(T * 0.8f, t);
    return float2(max(gP[0].x * o * (1.0f - FxEaseIn(c)), 0.014f * smoothstep(0.0f, 0.1f, t) * quake * (1.0f - smoothstep(0.92f, 1.0f, c))), gP[0].y * up * (1.0f - pow(c, 7.0f)));
}
// 縁からのだいたいの距離 m（外が正）。左右で形が違うので、真ん中の近くだけ両方を混ぜる
// 開いている間の見せ場: 不ぞろいな拍（FxMagic の MgBeat）で、溜めてから一気に脈打つ。縁・床の光・吸われる小石が同じ時刻。0 = ふだん。強さと、膨らむ場所は拍ごとに違う
static const float RF_BEAT = 2.5f, RF_FIRST = 1.0f;                                                       // 最初の山 = 開き終わってから 1 秒後
float RfPulse(int k, float a) { if (k < 0) return 0.0f; const float p = a - MgBeatT(k, RF_BEAT); return MgBeatPow(k) * (p < 0.0f ? smoothstep(-0.10f, 0.0f, p) - 0.35f * FxBell((p + 0.26f) / 0.10f) : exp(-p * 3.6f)); }
float RfSurge() { const float a = gTime.x - gP[0].w - RF_FIRST; if (a < -0.6f) return 0.0f; const int k = int(floor(a / RF_BEAT + 0.5f)); return RfPulse(k - 1, a) + RfPulse(k, a) + RfPulse(k + 1, a); }
float RfSurgeAt(float2 p)   // 縁の場所ごと: 2 回目からは、片側だけが大きく膨らむ
{
    const float a = gTime.x - gP[0].w - RF_FIRST; if (a < -0.6f) return 0.0f; const int k0 = int(floor(a / RF_BEAT + 0.5f)); const float2 d = p * rsqrt(max(dot(p, p), 1e-4f)); float s = 0.0f;
    for (int k = k0 - 1; k <= k0 + 1; ++k) { const float h = FxHash2(int2(k, 837)) * FX_TAU; s += RfPulse(k, a) * (k == 0 ? 1.0f : 0.25f + 0.95f * smoothstep(-0.5f, 0.9f, dot(d, float2(cos(h), sin(h))))); }
    return s;
}
float RfSideX(float2 p, float2 ax, float sg)   // 横のずれ（縁の上下の端は見ない）
{
    const float t = gTime.x, sd = sg < 0.0f ? 3.7f : 11.3f, y = p.y / max(ax.y, 1e-3f), k = saturate(ax.x / max(gP[0].x, 1e-3f));
    // 斜めに裂けた大きい歯・細かい歯・毛羽。形はゆっくり変わり、細かい所ほど速く動く
    const float a = MgFbm(float2(p.y * 1.3f + sd, sd + t * 0.12f), 3, 2.8f) - 0.5f, f1 = frac(p.y * 2.3f + a * 1.7f + sd), f2 = frac(p.y * 5.7f - a * 2.3f + sd * 2.0f);
    const float s1 = f1 < 0.78f ? f1 / 0.78f : (1.0f - f1) / 0.22f, s2 = f2 < 0.7f ? f2 / 0.7f : (1.0f - f2) / 0.3f, b = MgFbm(float2(p.y * 9.0f - t * 1.1f, sd * 3.0f + t * 0.7f), 3, 2.4f) - 0.5f;
    const float body = pow(saturate(1.0f - pow(abs(y), 1.85f)), 0.85f), jag = 0.9f * a + 0.75f * (s1 * s1 - 0.33f) * (0.45f + a) + 0.42f * (s2 - 0.5f) * saturate(0.35f + 1.6f * b + a) + 0.30f * b, jl = clamp(jag, -0.55f, 0.62f), end = saturate((1.0f - abs(y)) * 5.0f);
    const float w = ax.x * body + gP[1].x * jl * end * k * (1.0f + 0.45f * RfSurge()) + (1.0f - k) * 0.05f * (a * 2.0f + b) * sg * end;
    const float lean = (0.13f * sin(y * 2.1f + 0.6f) + 0.05f * sin(y * 6.3f)) * ax.x * end;
    return ((p.x + lean) * sg - w) / (1.0f + 0.9f * abs(y) * ax.x / max(ax.y * max(body, 0.3f), 1e-3f));
}
float RfSide(float2 p, float2 ax, float sg) { return max(RfSideX(p, ax, sg), (abs(p.y) - ax.y) * 0.8f); }
// 縁の真ん中の線までの距離 m（閉じている間も、上から下まで途切れない）
float RfSeam(float2 p, float2 ax) { return abs(RfSide(p, ax, 1.0f) - RfSide(p, ax, -1.0f)) * 0.5f; }
float RfEdge(float2 p, float2 ax);
// 縁の横の位置 m（高さ y, 片側）。RfSide はそこからの横のずれなので、0 で測れば逆算できる
float RfEdgeX(float y, float2 ax, float sg)
{
    const float n = abs(y) / max(ax.y, 1e-3f), body = pow(saturate(1.0f - pow(n, 1.85f)), 0.85f), nm = 1.0f + 0.9f * n * ax.x / max(ax.y * max(body, 0.3f), 1e-3f);
    return -RfSideX(float2(0.0f, y), ax, sg) * nm * sg;
}
// 縁までの正確な距離 m。縁を細かい折れ線とみなし、近くの線分のうち一番近い物を取る（横だけで測ると横へ引き伸ばされ、飛び飛びに比べると四角い段になる）
float RfPoly(float2 p, float2 ax, float sg)
{
    const float h = 0.036f, u = p.y / h, k0 = floor(u); float best = 1e9f, xa = 0.0f; float2 a = 0.0f;
    [loop] for (int j = -4; j <= 5; ++j)
    {
        const float y = clamp((k0 + float(j)) * h, -ax.y, ax.y); const float2 b = float2(RfEdgeX(y, ax, sg), y);
        if (j > -4) { const float2 ba = b - a, pa = p - a, q = pa - ba * saturate(dot(pa, ba) / max(dot(ba, ba), 1e-9f)); best = min(best, dot(q, q)); if (j == 1) xa = lerp(a.x, b.x, u - k0); }
        a = b;
    }
    return ((p.x - xa) * sg > 0.0f ? 1.0f : -1.0f) * sqrt(best);
}
float RfDist(float2 p, float2 ax)
{
    const float far = RfEdge(p, ax), w = smoothstep(0.60f, 0.45f, abs(far)); if (w <= 0.0f) return far;
    float d = abs(p.x) > 0.45f ? RfPoly(p, ax, p.x < 0.0f ? -1.0f : 1.0f) : max(RfPoly(p, ax, -1.0f), RfPoly(p, ax, 1.0f));
    if (abs(p.y) > ax.y) d = abs(d);
    return lerp(far, d, w);
}
float RfEdge(float2 p, float2 ax)
{
    const float m = smoothstep(-0.10f, 0.10f, p.x);
    if (m <= 0.0f) return RfSide(p, ax, -1.0f);
    if (m >= 1.0f) return RfSide(p, ax, 1.0f);
    const float a = RfSide(p, ax, -1.0f), b = RfSide(p, ax, 1.0f);
    return ax.x > 0.25f ? lerp(a, b, m) : max(a, b);
}
#endif
