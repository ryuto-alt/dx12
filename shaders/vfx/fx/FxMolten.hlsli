// FxMolten.hlsli - 溶けた金属のレイヤーが共に使う拍と色（自作）。
//   注ぐ筋の太い塊が落ちる時刻 = 王冠のしぶきが立つ時刻 = 溜まりの波と火花が強まる時刻。どのレイヤーも同じ時刻だけから計算する
#ifndef UNO_FX_MOLTEN_HLSLI
#define UNO_FX_MOLTEN_HLSLI
#include "FxCommon.hlsli"
static const float MO_BEAT = 0.80f;                                          // 平均の間隔（秒）。間隔は 0.46〜1.14 秒でばらつく（1 秒に 3 回を超えない）
float MoH(int k, int s)  { return FxHash2(int2(k, s * 37 + 5)); }
float MoHit(int k)       { return (float(k) + 0.42f * MoH(k, 1)) * MO_BEAT; }  // k 番目の塊が落ちる時刻
float MoPow(int k)       { return lerp(0.50f, 1.0f, MoH(k, 2)); }              // その強さ
int   MoLast(float t)    { const int k = int(floor(t / MO_BEAT)); return MoHit(k) > t ? k - 1 : k; }
float MoPulse(float t)   // 落ちた直後 1 → 次までに 0
{
    const int k = MoLast(t); const float a = t - MoHit(k), b = t - MoHit(k - 1);
    return max(MoPow(k) * smoothstep(0.0f, 0.03f, a) * exp(-a * 4.5f), MoPow(k - 1) * exp(-b * 4.5f));
}
// 熱さ h → 温度。0 = 1100K（黒い殻）, 0.5 = 1550K, 0.8 = 1820K, 1.1 = 2090K（注いだばかり）
// 明るさは 放射率 x 黒体（可視光は exp(-24950 / T) で急に落ちる）。段の差は 0.72 倍に縮めて、膜の下の赤まで 1 枚に収める。白は塗らず、明るさでトーンマップに作らせる
static const float MO_BARE = 0.30f, MO_SKIN = 0.80f;                         // 地金（鏡）と酸化膜の放射率
float3 MoGlow(float h, float emis)
{
    const float T = 1100.0f + 900.0f * max(h, 0.0f), ev = 36000.0f * (1.0f / 1800.0f - 1.0f / T) * 0.72f, w = saturate((T - 1200.0f) / 1300.0f);
    return float3(1.0f, lerp(0.075f, 0.43f, w), 0.115f * w * w * w + 0.012f * w) * (17.0f * emis * exp2(ev));
}
#endif
