// FxSmokeDetail.hlsli - 近くで見る煙と土の細部。焼いた立体の表面を、煙と一緒に流れる丸い粒（8・4・2cm と 3・1.5cm）で削る。読む場所は曲げない。
//   使い方（FxVolume を呼んだ点で。見本は FxSmokePlume.hlsl）:
//     SdDetail d = SdRead(p, FxVolumeFlow(p, gTime.x), thin, カメラからの距離 m, 強さ);     // 濃さのある、手前の点だけ。離れると読み込み 0 回。強さ 0..1 は場所で変える（どこも同じ粒だと岩に見える）
//     s = SdCarve(s, d, 0.60, 古さ 0..1);                                  // 縁で切る前の濃さ。芯（0.75 より上）は変えない
//     色 = 地の色 × (太陽 × SdRelief(p, d, VlKeyDir(), 1.0) + 空 × SdCrevice(d) + ...)   // 粒の頭が明るく、溝が暗い
//   粒が見えるには、縁が締まっていて（SdCarve の後の smoothstep の幅 0.1 前後）、遮りが濃く（40〜60 /m）、表面の近くの 1 歩が SdStep 以下であること。
#ifndef UNO_FX_SMOKE_DETAIL_HLSLI
#define UNO_FX_SMOKE_DETAIL_HLSLI
#include "FxVolumeLight.hlsli"

// ---- 係数（調整はここだけ）----
static const float2 kSdFar = float2(3.0f, 10.0f), kSdNear = float2(2.3f, 4.2f);   // この間で消す（m）。粗い段（8〜2cm）/ 細かい段（3・1.5cm）
static const float  kSdFreq = 2.1f, kSdFreq2 = 5.7f;     // 1 m あたりの周回数。G は 1 周に 6・12・24 粒
static const float  kSdLife = 0.40f, kSdLife2 = 0.24f;   // 模様を作り直す周期（秒）。長いと渦で引き伸ばされ、短いと沸き立つ
static const float  kSdFast = 1.5f;                      // これより速い流れには付いて行かない（m/s。速い所は流れの差も大きく、模様が筋に伸びる）
static const float  kSdBump = 0.014f;                    // 光の側へずらして読む距離（m）

struct SdDetail { float h; float amt; float amt2; float3 o; float3 o2; float thin; };   // h = 粒の高さ 0..1（平均 0.5）, amt = 粗い段と細かい段の効き, o = 影で読み直す位置

float SdPick(float4 n, float thin) { return lerp(n.g, n.b, 0.6f * thin); }   // 濃い所は丸い粒、薄い所は細い筋
// 流れに乗る模様。寿命の終わりの 4 割だけ次の模様と混ぜる（ずっと 2 枚を混ぜると、粒がぼける）。o = いま主に見えている模様の読む位置
float SdFlow(float3 p, float3 vel, float freq, float life, float phase, float thin, out float3 o)
{
    const float c = gTime.x / life + phase, k = floor(c), a = c - k, w = smoothstep(0.6f, 1.0f, a);
    const float3 r0 = frac(k * float3(0.37f, 0.61f, 0.17f)), r1 = frac((k + 1.0f) * float3(0.37f, 0.61f, 0.17f));
    const float3 q0 = (p - vel * ((a - 0.3f) * life)) * freq + r0, q1 = (p - vel * ((a - 1.3f) * life)) * freq + r1;
    o = w < 0.5f ? q0 : q1;
    float n = w < 0.999f ? SdPick(RvNoise(q0, freq), thin) : 0.5f;
    [branch] if (w > 0.001f) n = 0.5f + ((n - 0.5f) * (1.0f - w) + (SdPick(RvNoise(q1, freq), thin) - 0.5f) * w) * rsqrt(w * w + (1.0f - w) * (1.0f - w));
    return n;
}
// thin = 薄さ 0..1（1 = ちぎれた縁や薄まった煙）, strength = 粒の強さ 0..1
SdDetail SdRead(float3 p, float3 vel, float thin, float dist, float strength)
{
    SdDetail d; d.h = 0.5f; d.thin = thin; d.o = d.o2 = 0.0f;
    d.amt = strength * (1.0f - 0.10f * thin) * (1.0f - smoothstep(kSdFar.x, kSdFar.y, dist)); d.amt2 = strength * (1.0f - smoothstep(kSdNear.x, kSdNear.y, dist));
    vel *= min(1.0f, kSdFast * rsqrt(max(dot(vel, vel), 1e-6f)));
    const float ph = 0.35f * sin(1.7f * p.x + 1.1f * p.y) + 0.35f * sin(1.3f * p.z - 1.9f * p.y);   // 全体が一斉に変わらないように
    float n = 0.0f;
    [branch] if (d.amt  > 0.01f) n += d.amt * (SdFlow(p, vel, kSdFreq, kSdLife, ph, thin, d.o) - 0.5f);
    [branch] if (d.amt2 > 0.01f) n += 0.5f * d.amt2 * (SdFlow(p.yzx, vel.yzx, kSdFreq2, kSdLife2, ph, thin, d.o2) - 0.5f);
    d.h = saturate(0.5f + n);
    return d;
}
// 表面を削る。depth = 削る深さ（s の単位）。芯は残す。old = 0（濃い塊。溝が深く、輪郭もでこぼこになる）..1（古く薄い煙。溝が裏まで抜けて縁の硬い穴になるのを防ぐ）
float SdCarve(float s, SdDetail d, float depth, float old)
{
    const float c = s - d.amt * (1.0f - d.h) * min(depth, lerp(1.8f, 1.55f, old) * max(s, 0.0f)) * (1.0f - smoothstep(0.35f, 0.75f, s));
    return max(c, lerp(0.05f, 0.14f, old) * s);   // 溝の底にも薄いもやを残す（細い溝では見えず、薄い煙が背景まで抜けるのだけを防ぐ）
}
// 流れの乱れに合わせた粒の強さ 0.3〜1（SdRead の strength に掛ける）。出たてはなめらかで、乱れるほど粒が増える。age = 出てからの秒、full = 乱れきる秒
float SdTurb(float age, float full) { return lerp(0.30f, 1.0f, smoothstep(-0.1f, 1.0f, age / full)); }
// 光の側の粒が高ければ陰、低ければ日なた。0.45〜1.45
float SdRelief(float3 p, SdDetail d, float3 dir, float amt)
{
    if (d.amt * amt < 0.01f) return 1.0f;
    float n = d.amt * (SdPick(RvNoise(d.o + dir * (2.0f * kSdBump * kSdFreq), kSdFreq), d.thin) - 0.5f);
    [branch] if (d.amt2 > 0.01f) n += 0.5f * d.amt2 * (SdPick(RvNoise(d.o2 + dir.yzx * (kSdBump * kSdFreq2), kSdFreq2), d.thin) - 0.5f);
    const float x = (2.6f + 1.6f * d.thin) * amt * (d.h - saturate(0.5f + n));
    return 1.0f + (x > 0.0f ? 0.45f : 0.55f) * x / (0.6f + abs(x));   // 折れ目なく 0.45〜1.45 に収める（切り捨てると、影が 2 階調に割れて岩に見える）
}
// 溝の暗さ（空の光に掛ける）。濃い煙は中で光が回るので、溝も真っ暗にはならない
float SdCrevice(SdDetail d) { return lerp(1.0f, lerp(0.55f, 1.12f, smoothstep(0.0f, 0.90f, d.h)), d.amt); }
// 表面の近くの 1 歩（m）
float SdStep(float dist) { return max(0.007f * dist, 0.008f); }
#endif
