#pragma once
// ===========================================================================
// D5-1: Play 中の時間倍率とコマ送り（純ロジック。GPU / Application 不要でテストできる）。
//
//   時間倍率  … 0.1 / 0.25 / 0.5 / 1 / 2 / 4。Play 中のシミュレーション dt（Lua / 物理 / アニメ / パーティクル /
//               空間オーディオ）へ一貫して掛ける。実時間の dt（FPS 表示・ヒッチ計測・UI アニメ）には掛けない。
//   コマ送り  … 一時停止中（F1）に 1 フレームだけ進める。dt は固定の 1/60 秒（倍率は掛けない＝1 コマは常に同じ幅）。
//
// 既存との関係:
//   * MCP step_frames の決定論ステップ（GameClock::HasFixedDelta）中は倍率を掛けない（N*dt 秒が約束のため）。
//   * Lua の time.setScale / シーケンサーの timeScale トラックは「スクリプトに渡る dt」だけに掛かる別の倍率。
//     こちらの倍率は更に手前（Application::Update の dt）で掛かるので、最終的な Lua の dt は
//     「実 dt × 時間倍率 × time.setScale」になる（矛盾せず乗算で合成される）。
// ===========================================================================
#include "core/Types.h"
#include <cmath>

namespace dx12e::timectl
{

constexpr f32 kScales[]   = { 0.1f, 0.25f, 0.5f, 1.0f, 2.0f, 4.0f };
constexpr int kScaleCount = static_cast<int>(sizeof(kScales) / sizeof(kScales[0]));
constexpr f32 kStepDt     = 1.0f / 60.0f;   // コマ送り 1 回ぶんの dt（秒）

// 任意の値を最も近い段へ丸める（MCP / Lua から変な値が来ても UI の段に収める）。
inline f32 SnapScale(f32 s)
{
    if (!(s > 0.0f)) return kScales[0];   // 0 以下 / NaN は最小段（止めるのは一時停止の役目）
    int best = 0;
    f32 bestD = std::fabs(kScales[0] - s);
    for (int i = 1; i < kScaleCount; ++i)
    {
        const f32 d = std::fabs(kScales[i] - s);
        if (d < bestD) { best = i; bestD = d; }
    }
    return kScales[best];
}

inline int ScaleIndex(f32 s)
{
    for (int i = 0; i < kScaleCount; ++i)
        if (std::fabs(kScales[i] - s) < 1.0e-4f) return i;
    return -1;
}

// シミュレーションへ渡す dt。
//   fixedDtActive … MCP の決定論ステップ中（dt を触らない）
//   stepNow       … 一時停止中のコマ送りの 1 フレーム（kStepDt 固定）
inline f32 SimDt(f32 clockDt, f32 scale, bool fixedDtActive, bool stepNow)
{
    if (stepNow) return kStepDt;
    if (fixedDtActive) return clockDt;
    return clockDt * scale;
}

// 時間倍率を適用したときの n フレームぶんの進み（テスト・説明用）。
inline f32 SimulatedSeconds(f32 clockDt, f32 scale, int frames)
{
    return clockDt * scale * static_cast<f32>(frames < 0 ? 0 : frames);
}

} // namespace dx12e::timectl
