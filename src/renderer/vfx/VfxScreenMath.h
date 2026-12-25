#pragma once
// ===========================================================================
// UnoFX の画面の反応（.uvfx の screen[]）の強さ（純ロジック。GPU 不要。tests/vfx_layer_test.cpp）。
//   エフェクトの時刻・種・カメラとの距離だけで決まる（実時計や前のコマを使わない）。
// ===========================================================================
#include <algorithm>
#include <cmath>

#include "renderer/vfx/VfxAsset.h"
#include "renderer/vfx/VfxLayerMath.h"
#include "renderer/vfx/VfxScreenState.h"

namespace dx12e::vfx
{

inline constexpr float kShakeHeight  = 0.016f;   // amount 1 の揺れ幅（画面の高さに対する割合。1080p で 17 px）
inline constexpr float kShakeRoll    = 0.011f;   // amount 1 の傾き（ラジアン。約 0.6 度）
inline constexpr float kShakeMax     = 0.06f;    // 重なったときの揺れ幅の上限
inline constexpr float kMinTimeScale = 0.02f;    // 完全には止めない

// カメラとの距離で弱める（radius で 0。radius 0 = 弱めない）
inline float ScreenFalloff(float dist, float radius)
{
    if (radius <= 0.0f) return 1.0f;
    const float x = std::clamp(1.0f - dist / radius, 0.0f, 1.0f);
    return x * x * (3.0f - 2.0f * x);
}

// 揺れの波 -1..1（向きが 1 秒に speed 回変わる。最初のコマから動く）
inline float ShakeWave(float t, float speed, u32 seed, u32 axis)
{
    const float x = t * speed, f = std::floor(x);
    const u32 i = static_cast<u32>(static_cast<i64>(f));
    float u = x - f;
    u = u * u * (3.0f - 2.0f * u);
    // 向きは 1 回ごとに反対へ（同じ側に続けて寄ると、揺れでなく「ずれ」に見える）。大きさだけが乱数
    const auto peak = [&](u32 k)
    {
        const float mag = 0.55f + 0.45f * Hash01(seed, k, 101u + axis);
        return ((k + (Hash01(seed, 0u, 211u + axis) > 0.5f ? 1u : 0u)) & 1u) ? -mag : mag;
    };
    const float a = peak(i), b = peak(i + 1u);
    return a + (b - a) * u;
}

// 揺れている間の拡大（uv を縮める率 0..1）。傾けてずらした画面の四隅が、元の絵の中に収まる大きさ。aspect = 幅 / 高さ
inline float ShakeZoom(const ScreenState& s, float aspect)
{
    const float move = std::max(s.shakeRoom, std::max(std::fabs(s.shake[0]), std::fabs(s.shake[1])));
    const float roll = std::max(s.rollRoom, std::fabs(s.roll));
    if (move <= 0.0f && roll <= 0.0f) return 1.0f;
    const float sn = std::sin(roll);
    return std::max(0.5f, std::min((0.5f - move) / (0.5f + 0.5f * aspect * sn), (0.5f * aspect - move) / (0.5f * aspect + 0.5f * sn)));
}

// 1 つ分を足す。atten = 距離の弱まり（timeScale には掛けない）, center = 画面の中の位置（front = false ならカメラの後ろ）, amountAll = fx:setScreenAmount（timeScale には掛けない）
inline void AddScreen(ScreenState& s, const ScreenDesc& d, const LayerTime& t, float atten, const float center[2], bool front, u32 seed, float amountAll)
{
    if (!t.active) return;
    if (d.type == ScreenType::TimeScale)   // 止まり方はカメラの位置で変えない。envelope が無ければ duration の間ずっと効き、終わりで戻る
    {
        const float raw = d.amount * (d.envelope.empty() ? 1.0f : SampleEnvelope(d.envelope, t.t01));
        s.timeScale = std::min(s.timeScale, std::max(kMinTimeScale, 1.0f - std::clamp(raw, 0.0f, 1.0f)));
        return;
    }
    if (atten <= 0.0f) return;
    const float fade = 1.0f - t.t01;
    const float env = d.envelope.empty() ? fade * fade * (3.0f - 2.0f * fade) : SampleEnvelope(d.envelope, t.t01);
    const float a = d.amount * env * atten * amountAll;
    if (a <= 1.0e-4f) return;
    const float a01 = std::min(a, 1.0f);
    const auto useCenter = [&]
    {
        if (a <= s.centerWeight) return;
        s.centerWeight = a;
        s.center[0] = front ? std::clamp(center[0], -0.5f, 1.5f) : 0.5f;
        s.center[1] = front ? std::clamp(center[1], -0.5f, 1.5f) : 0.5f;
    };
    switch (d.type)
    {
    case ScreenType::Shake:
    {
        const float r = std::clamp(t.t / 0.08f, 0.0f, 1.0f), in = r * r * (3.0f - 2.0f * r);   // 出だしは、その瞬間に要る分だけ（ShakeZoom が見る）
        s.shakeRoom = std::min(s.shakeRoom + a * kShakeHeight * in, kShakeMax);
        s.rollRoom  = std::min(s.rollRoom + a * kShakeRoll * in, kShakeMax);
        s.shake[0] = std::clamp(s.shake[0] + a * kShakeHeight * ShakeWave(t.t, d.speed, seed, 0u), -kShakeMax, kShakeMax);
        s.shake[1] = std::clamp(s.shake[1] + a * kShakeHeight * ShakeWave(t.t, d.speed * 1.13f, seed, 1u), -kShakeMax, kShakeMax);
        s.roll     = std::clamp(s.roll + a * kShakeRoll * ShakeWave(t.t, d.speed * 0.71f, seed, 2u), -kShakeMax, kShakeMax);
        break;
    }
    case ScreenType::Flash:
        for (int k = 0; k < 3; ++k) s.flash[k] = s.flash[k] * (1.0f - a01) + d.color[k] * a01;
        s.flashKeep *= 1.0f - a01;
        break;
    case ScreenType::Darken:     s.dark = 1.0f - (1.0f - s.dark) * (1.0f - a01); break;
    case ScreenType::RadialBlur: s.blur = std::min(1.0f, s.blur + a01); useCenter(); break;
    case ScreenType::Chroma:     s.chroma = std::min(1.0f, s.chroma + a01); useCenter(); break;
    default: break;
    }
}

} // namespace dx12e::vfx
