#pragma once
// プロファイラ窓（エディタ）が読む、直近フレームの計測値。Application::m_perfHistory（リング）から古い順に写したもの。
// Application はエディタから見えないので、EditorContext::perfHistory（std::function）越しに渡す。

#include "core/CpuScope.h"
#include "core/Types.h"

namespace dx12e
{

// GPU の内訳を人が読める 6 つの塊にまとめたときの並び（PerfViewFrame::gpu の添字）。
enum PerfGpuGroup : u32 { PgShadow, PgPrepass, PgLighting, PgMain, PgPost, PgUi, PerfGpuGroupCount };

struct PerfViewFrame
{
    f32 frameMs = 0.0f;                 // フレーム間隔（実 FPS の逆数）
    f32 workMs = 0.0f;                  // CPU の処理時間
    f32 gpuTotalMs = 0.0f;              // GPU の合計
    f32 gpu[PerfGpuGroupCount] = {};    // 影 / プリパス / ライティング・RT / メイン / ポスト / UI
    f32 cpuMs[CpuScopeCount] = {};      // CPU ブロック別
    u32 draws = 0;
};

} // namespace dx12e
