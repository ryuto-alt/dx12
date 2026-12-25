// FxFireDetail.hlsli - 近くで見る火の細部。焼いた温度（格子 4〜8cm）だけでは、火の表面がなめらかな膜に見えるので、熱さを細かく上下させ、煤の筋を足し、色の段を急にする。
//   場所は曲げない（曲げると大理石や液体の模様になる）。模様は FxVolume が最後に読んだ流れに乗せ、短い周期で作り直す。FxVolume を読んだすぐ後に呼ぶ。
//     float  h = (温度 - 光り始める温度) / (白くなる温度 - 光り始める温度);            // 0 = 光り始め, 1 = 白。0 より下と 1 より上もそのまま渡す
//     FdFire f = FdDetail(p, h, big, crack, カメラからの距離 m);                       // 火のある点だけ。f.dens を濃さに掛ける
//     float3 光 = FdColor(FdThin(f.heat, 濃さ), peak) * (1 - f.soot);
//     float3 照り返し = 地の色 × FdBounce(VlFire(L, p), 地の色) × 強さ;
#ifndef UNO_FX_FIRE_DETAIL_HLSLI
#define UNO_FX_FIRE_DETAIL_HLSLI
#include "FxVolumeLight.hlsli"

// ---- 係数（調整はここだけ）----
static const float2 kFdFine = float2(2.5f, 4.5f), kFdWide = float2(5.0f, 9.0f);   // この間で細部を消す（m）。x = 5・2.5cm の段, y = 12cm からの段と煤の筋。その先は読み込み 0 回
static const float kFdPeriod = 0.14f;                   // 模様を作り直す周期（秒）。長いと、渦に引き伸ばされて筋だらけになる
static const float kFdHeat = 0.62f;                     // 熱さの上下の幅
static const float kFdSoot = 0.94f;                     // 煤の筋が光を隠す割合

struct FdFire { float heat; float soot; float dens; };

// 流れに乗る模様 2 層を混ぜる。big で作り直す時をずらし、全体が一斉に脈打つのを防ぐ。平均 0.5
float4 FdFlow(float3 p, float freq, float3 vel, float2 ph, float2 k, float2 w, float3 ofs)
{
    const float4 a = RvNoise((p - vel * ((ph.x - 0.5f) * kFdPeriod)) * freq + ofs + k.x * float3(0.37f, 0.61f, 0.17f), freq);
    const float4 b = RvNoise((p - vel * ((ph.y - 0.5f) * kFdPeriod)) * freq + ofs + k.y * float3(0.53f, 0.29f, 0.71f), freq);
    return 0.5f + ((a - 0.5f) * w.x + (b - 0.5f) * w.y) * rsqrt(dot(w, w));   // 混ざる途中で薄くならないように、ばらつきの幅をそろえる
}

// heat = 上の h, big = 大きな模様 -1..1（無ければ 0）, crack = 塊の間の影の割れ目 0..1（big が低い所を冷やす。無ければ 0）, dist = カメラからの距離 m
FdFire FdDetail(float3 p, float heat, float big, float crack, float dist)
{
    FdFire f; f.heat = heat - crack * smoothstep(-0.05f, -0.60f, big); f.soot = 0.0f; f.dens = 1.0f;
    const float amt = 1.0f - smoothstep(kFdWide.x, kFdWide.y, dist), fine = 1.0f - smoothstep(kFdFine.x, kFdFine.y, dist);
    const float edge = smoothstep(-0.45f, 0.05f, f.heat) * (1.0f - 0.45f * smoothstep(0.60f, 1.20f, f.heat));   // 熱さの変わり目ほど強く、芯では弱く
    f.heat += (1.0f - amt) * edge * 0.10f;   // 細部が無いと平均の明るさが下がる分（明るさは指数なので）
    [branch] if (amt * edge < 0.01f) return f;
    const float3 vel = FxVolumeVel();
    const float  c = gTime.x / kFdPeriod + 0.8f * big, c2 = c + 0.5f;
    const float2 ph = float2(frac(c), frac(c2)), k = float2(floor(c), floor(c2)), w = 1.0f - abs(2.0f * ph - 1.0f);
    // 1 回の読み込みに、波長が半分ずつの 3 段が入っている: 12・6・3cm と 5・2.5cm
    const float4 a = FdFlow(p, 2.1f, vel, ph, k, w, 0.0f);
    float4 b = 0.5f;
    [branch] if (fine > 0.01f) b = lerp(0.5f, FdFlow(p, 5.0f, vel, ph, k, w, float3(0.31f, 0.77f, 0.13f)), fine);
    const float  n = 1.25f * (a.a - 0.5f) + 0.85f * (b.a - 0.5f) + 0.35f * (b.g - 0.5f);
    f.heat += amt * edge * kFdHeat * n;
    // 煤の筋: 熱さが中くらいの所だけ。太さと濃さは大きな模様と別の模様で変える（同じ太さの線をそろえない）
    const float mid = smoothstep(-0.30f, 0.10f, f.heat) * (1.0f - smoothstep(0.55f, 0.95f, f.heat));
    const float thin = saturate(0.5f - 0.45f * big + 0.9f * (a.r - 0.5f)), th = lerp(0.88f, 0.56f, thin), ridge = 0.68f * a.b + 0.32f * b.b;
    f.soot = amt * mid * kFdSoot * smoothstep(th, th + lerp(0.10f, 0.26f, thin), ridge) * (0.45f + 0.55f * thin);
    f.dens = 1.0f + 1.4f * f.soot;   // 筋は前にあって、奥の火も隠す
    return f;
}

// 熱さ → 光。黒体と同じく、明るさは熱さの指数で変わる（黒 → 暗い赤 → 濃い橙 → 黄 → 白）。青は一番熱い所だけに入れる（早く入れると、橙が茶色やクリーム色ににごる）。
// 段を急にするので、中間の橙は細い帯になる。peak = 一番明るい所（出力の明るさ。白飛びさせないなら 2〜3.5）
float3 FdColor(float heat, float peak)
{
    const float h = clamp(heat, -0.2f, 1.25f), s = lerp(h, smoothstep(0.12f, 0.88f, h), 0.55f * step(0.0f, h) * step(h, 1.0f));
    const float e = exp2(-4.6f + 8.8f * s), v = peak * (1.0f - exp(-e / peak)), x = saturate(s);
    return v * smoothstep(-0.02f, 0.14f, h) * float3(1.0f, 0.022f + 0.64f * pow(x, 1.9f), 0.0008f + 0.46f * min(peak / 3.6f, 1.0f) * pow(x, 6.0f));
}

// 薄い所の熱さを橙までに抑える。白く熱いのに薄い火は、後ろの黒煙が透けて灰色のにごりに見える。dens = その点の濃さ 0..1。FdColor の前に掛ける
float FdThin(float heat, float dens) { return min(heat, lerp(0.42f, 1.25f, smoothstep(0.10f, 0.65f, dens))); }

// 煙ごしの火は、青いほど遮られて赤くなる。T = 手前の煙を抜けて届く割合 0..1。光を積むときに、T と一緒に掛ける（掛けないと、煙ごしの白い火が灰色に見える）
float3 FdThrough(float T) { return float3(1.0f, sqrt(sqrt(T)), T); }

// 近くの火の照り返しの色と強さ。fire = VlFire / VlLight.fire。届く距離を短く、色は薄めに（すすや土が、飴色の厚紙に見えないように）
// 明るい地の色では強さを割り引く
float3 FdBounce(float fire, float3 alb) { return float3(1.0f, 0.37f, 0.12f) * (fire * fire / (max(fire, 0.0f) + 0.35f) * 0.16f / (0.10f + alb.r)); }
#endif
