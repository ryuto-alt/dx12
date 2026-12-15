#pragma once

// 旧 ecs/Components.h の 541-552 行を逐語で移したもの(docs/REFACTOR_MAP.md)。
#include "ecs/components/ComponentCommon.h"

namespace dx12e
{

struct GridPlane
{
    bool enabled = true;
};

// エディタ用グリッド床の一辺の長さ(m)。原点中心に ±kEditorGridSize/2(=10km) をカバーする。
// 以前は 500m で、遠くへ飛ぶとグリッドが「終わって」しまっていた。板を最初から
// 実用上無限のサイズにし、シェーダ(ForwardGrid.hlsl)側が「カメラの周りだけ」線を出す
// (フェード半径はカメラ高度に比例)＝どこまで飛んでも足元にグリッドがある。
// 板は2三角形・深度書き込み無し・線以外 alpha=0 なので、大きくしても描画コストは変わらない。
// spawn/save/load で必ず同じ値を使うこと。
inline constexpr f32 kEditorGridSize = 20000.0f;

} // namespace dx12e
