#pragma once

// 旧 ecs/Components.h の 1286-1294 行を逐語で移したもの(docs/REFACTOR_MAP.md)。
#include "ecs/components/ComponentCommon.h"

namespace dx12e
{

// 仮想ジオメトリ（Nanite 風・.vgeo）。同じエンティティの MeshRenderer が .vgeo の「プロキシ」
// （数万〜25 万 tri の通常メッシュ）を持ち、TLAS・影・ピッキング・物理は無改造でそれを見る。
// シーン設定 virtualGeometry.enabled が ON のとき GPU カリングが走る（P2 時点は統計のみで描かない）。
// vgeoPath: assets 相対 or 絶対。空なら同じエンティティの MeshRenderer.modelPath を使う。
struct VirtualGeometry
{
    std::string vgeoPath;
    bool        enabled = true;   // false でこのインスタンスだけ VG から外す（プロキシのまま）
};

} // namespace dx12e
