#pragma once
// ===== プロファイラ窓（UI v2 R3）=====
// 直近 240 フレームのフレーム時間（棒グラフ + 予算線 + 超過の色）、選んだフレームの GPU パス内訳、CPU ブロック表、
// 予算の円形ゲージ（予算内に収まったフレームの割合）。データは Application の perf リング（EditorContext::perfHistory）。
// 見本: identity/ui-v2/aplus/profiler.png。窓は ツール > プロファイラ（window.profiler）。

#include "core/PerfView.h"

namespace dx12e
{

class EditorContext;

// 毎フレーム 1 回（EditorLayer が呼ぶ）。ctx.showProfiler が false のときは何もしない。
void RenderProfilerPanel(EditorContext& ctx);

namespace profiler
{
// 純ロジック（テスト用）
struct Stats
{
    float avg = 0, p95 = 0, p99 = 0, worst = 0, low1Fps = 0;
    int   over = 0;        // 予算超過のフレーム数
    float within = 0;      // 予算内に収まった割合 0..1
    int   count = 0;
};
// frameMs の配列（0 以下は無視）から統計を出す。
Stats Compute(const float* frameMs, int n, float budgetMs);
} // namespace profiler

} // namespace dx12e
