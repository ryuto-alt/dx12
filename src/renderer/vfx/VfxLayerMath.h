#pragma once
// ===========================================================================
// UnoFX の layers / lights の時刻と明るさ（純ロジック。GPU 不要。tests/vfx_layer_test.cpp）。
//   どれもエフェクトの時刻と種だけで決まる（実時計・フレーム番号・前フレームの値を使わない）。
// ===========================================================================
#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include "renderer/vfx/VfxAsset.h"
#include "renderer/vfx/VfxSpawnMath.h"

namespace dx12e::vfx
{

struct LayerTime
{
    bool  active = false;
    float t = 0.0f;          // start からの秒
    float t01 = 0.0f;        // t / duration（終わりが無いときは 0）
    float duration = 0.0f;   // 使った長さ（終わりが無いときは 0）
};

// エフェクトの時刻 fxTime（秒。loop でも折り返さない通しの時刻）での、start / duration を持つものの時刻。
//   loop:   duration > 0 はエフェクトの duration ごとに繰り返す（周の終わりをまたいでもよい）。duration 0 は start から先ずっと（t は巻き戻らず、t01 と duration は 0。継ぎ目で絵が飛ばない）。
//   !loop:  エフェクトの duration（> 0）が来たら何も出さない。duration 0 はそこまで。
inline LayerTime ResolveLayerTime(double fxTime, bool loop, float fxDuration, float start, float duration)
{
    LayerTime o;
    const double D = fxDuration;
    double local = fxTime - start;
    if (loop && duration > 0.0f)
    {
        if (D > 0.0 && local >= 0.0) local -= std::floor(local / D) * D;
        o.active = local >= 0.0 && local < duration;
        o.duration = duration;
    }
    else if (loop)
    {
        o.active = local >= 0.0;
    }
    else
    {
        o.active = local >= 0.0 && (D <= 0.0 || fxTime < D) && (duration <= 0.0f || local < duration);
        o.duration = duration > 0.0f ? duration : static_cast<float>(D > 0.0 ? std::max(D - start, 0.0) : 0.0);
    }
    if (!o.active) return o;
    o.t = static_cast<float>(local);
    if (o.duration > 0.0f) o.t01 = static_cast<float>(std::min(local / o.duration, 1.0));
    return o;
}

// events の時刻 at を、通しの時刻 fxTime までに通った回数（loop は 1 周に 1 回）。前のコマとの差が「このコマで起きた数」。
//   再生の前は fxTime に負の値を渡す（at = 0 の当たりも最初のコマで 1 回数える）。
inline i64 EventCount(double fxTime, bool loop, float fxDuration, float at)
{
    const double local = fxTime - static_cast<double>(at);
    if (local < 0.0) return 0;
    return loop && fxDuration > 0.0f ? static_cast<i64>(std::floor(local / static_cast<double>(fxDuration))) + 1 : 1;
}

// エンティティごとの見た目の種（gLook.z と光の揺れ）。エディタと vfx_place は、置くときに物ごとの seed を付けて保存する。
//   seed が既定（0）のものは、名前と最初に現れた位置（mm）で決める。どちらも、同じシーンを開き直せば同じ値になる。
inline u32 LookSeed(u32 seed, const std::string& name, const float pos[3])
{
    if (seed != 0u) return Pcg(seed);
    u32 h = Pcg(0x55F0F0u);
    for (char c : name) h = Pcg(h ^ static_cast<u8>(c));
    for (int k = 0; k < 3; ++k) h = Pcg(h ^ static_cast<u32>(static_cast<i64>(std::llround(static_cast<double>(pos[k]) * 1000.0))));
    return h;
}

// ---- 焼いた立体の重さの上限 ----
//   たくさん同時に出たとき、煙と土煙から、小さく見える順に歩幅を広げる。炎は最後まで残す（薄い膜を飛び越すと、輪と穴になる）。前のフレームや GPU の実測は使わず、カメラと時刻だけで決める（同じ時刻は同じ絵。ちらつかない）。
struct VolumeLoad
{
    u64   fx = 0;          // エフェクトの番号（同じエフェクトの立体は 1 つと数える）
    float cover = 0.0f;    // 画面に占める割合 0..1
    float heat = 0.0f;     // 1 = 炎や火の玉、0 = 煙と土煙
    float ramp = 1.0f;     // 出始めと終わりで 0 → 1 → 0（数が変わった瞬間に、ほかの絵が飛ばない）
};
constexpr float kVolumeBudgetMs = 6.0f;    // 1 フレームの立体の合計の目安（RTX 3060 Laptop、1080p、DLSS Quality での ms に直した値）
constexpr float kVolumeMinQuality = 0.25f, kVolumeMinTop = 0.45f, kVolumeMinFire = 0.68f;   // ここまでしか下げない（一番小さく見える煙 / 一番大きく見える煙 / 炎）
inline float VolumeCostMs(float cover) { return 3.6f * std::pow(std::clamp(cover, 0.0f, 1.0f), 1.2f); }   // 画面の割合 → 重さの見積もり（実測に合わせた）
inline float VolumeCostScale(float q) { return 0.35f + 0.65f * q; }                                       // 画質 q のときの重さ（q によらない分が 35%）
// 1 つずつの画質 0.25〜1。合計が上限に収まるとき、またはエフェクトが 1 つだけのときは、全部 1
inline std::vector<float> BudgetVolumes(const std::vector<VolumeLoad>& v, float budgetMs = kVolumeBudgetMs)
{
    std::vector<float> q(v.size(), 1.0f), ms(v.size()), rank(v.size());
    float total = 0.0f, biggest = 0.0f, top = 0.0f;
    for (size_t i = 0; i < v.size(); ++i) { ms[i] = VolumeCostMs(v[i].cover) * std::clamp(v[i].ramp, 0.0f, 1.0f); total += ms[i]; }
    for (size_t i = 0; i < v.size(); ++i)
    {
        float sum = 0.0f;
        for (size_t k = 0; k < v.size(); ++k) if (v[k].fx == v[i].fx) { sum += ms[k]; rank[i] = std::max(rank[i], v[k].cover); }
        biggest = std::max(biggest, sum); top = std::max(top, rank[i]);
    }
    const float limit = std::max(budgetMs, biggest);   // 一番重い 1 つの分は、いつでも認める
    if (total <= limit * 1.0001f || top <= 0.0f) return q;
    const auto fill = [&](float power)
    {
        float sum = 0.0f;
        for (size_t i = 0; i < v.size(); ++i)
        {
            const float r = rank[i] / top, h = std::clamp(v[i].heat, 0.0f, 1.0f), smoke = kVolumeMinQuality + (kVolumeMinTop - kVolumeMinQuality) * r;
            q[i] = std::max(std::pow(0.9f * (0.3f + 0.7f * r), std::max(power - 8.0f * h, 0.0f)), smoke + (kVolumeMinFire - smoke) * h);   // 8 = 煙が下限に着くところ
            sum += ms[i] * VolumeCostScale(q[i]);
        }
        return sum;
    };
    float lo = 0.0f, hi = 20.0f;   // 0 = 全部 1。大きいほど、小さく見えるものから先に下がる
    if (fill(hi) >= limit) return q;
    for (int k = 0; k < 24; ++k) { const float m = 0.5f * (lo + hi); (fill(m) > limit ? lo : hi) = m; }
    fill(hi);
    return q;
}

// 折れ線。点が無ければ 1、端の外は端の値
inline float SampleEnvelope(const std::vector<EnvPoint>& e, float x)
{
    if (e.empty()) return 1.0f;
    if (x <= e.front().x) return e.front().y;
    for (size_t i = 1; i < e.size(); ++i)
        if (x <= e[i].x)
        {
            const float w = e[i].x - e[i - 1].x;
            return w > 1.0e-6f ? e[i - 1].y + (e[i].y - e[i - 1].y) * ((x - e[i - 1].x) / w) : e[i].y;
        }
    return e.back().y;
}

// 光の立ち上がりの倍率（0 〜 1）。t = 折り返さない通しの秒から start を引いたもの。loop でも最初の 1 回だけ効く。rise 0 = 効かない
inline float LightRise(float rise, double t)
{
    if (rise <= 0.0f || t >= rise) return 1.0f;
    const float x = std::clamp(static_cast<float>(t / rise), 0.0f, 1.0f);
    return x * x * (3.0f - 2.0f * x);
}

// 炎の揺れの倍率（1 - amount 〜 1）。なめらかな値ノイズ 2 段
inline float Flicker(float amount, float speed, double t, u32 seed)
{
    if (amount <= 0.0f) return 1.0f;
    auto noise = [&](double x, u32 salt)
    {
        const double f = std::floor(x);
        const u32 i = static_cast<u32>(static_cast<i64>(f));
        float u = static_cast<float>(x - f);
        u = u * u * (3.0f - 2.0f * u);
        const float a = Hash01(seed, i, salt), b = Hash01(seed, i + 1u, salt);
        return a + (b - a) * u;
    };
    const double x = t * speed;
    return 1.0f - amount * std::clamp(0.68f * noise(x, 31u) + 0.32f * noise(x * 2.63, 57u), 0.0f, 1.0f);
}

} // namespace dx12e::vfx
