#pragma once
// VFX の「反応マスク」への被覆の書き込み口（EXEC_W2 K8。W2-BD-B0 の IF）。
//   BD-B2 が TAA / TAAU の反応マスクの生成から呼び、本体（粒子の被覆を R8 へ足す描画）は D3 が入れる。
//   本体が入るまでは何も描かず false を返す（呼ぶ側は false なら被覆なしとして続ける）。
#include "renderer/RenderStageHooks.h"

namespace dx12e::vfx
{
// r8Rtv: 反応マスク（R8）の RTV。reactiveScale: TaaV2::reactiveScale。描いたら true。
bool DrawReactiveCoverage(StageCtx& ctx, D3D12_CPU_DESCRIPTOR_HANDLE r8Rtv, float reactiveScale);
}
