#pragma once

// 旧 terrain/SculptMesh.h の 32-52 行を逐語で移したもの(docs/REFACTOR_MAP.md)。元のヘッダはこれを include する。
#include "core/Types.h"

namespace dx12e
{

enum class SculptBrushType : int
{
    Draw    = 0,   // 法線方向に盛る（Inflate）。Shift で凹む
    Pull    = 1,   // 指定方向へ引っぱる
    Push    = 2,   // 指定方向の逆へ押し込む
    Smooth  = 3,   // ラプラシアン平滑化（隣接頂点の平均へ寄せる）
    Flatten = 4,   // 影響範囲の平均平面へ寄せる
    Pinch   = 5,   // ブラシ中心へ寄せる（稜線を立てる）
    Noise   = 6,   // fBm ノイズを法線方向へ足す（岩肌のざらつき）
    Grab    = 7,   // 掴んで引っぱる（フォールオフ付きの平行移動）
    Count   = 8,
};

enum class SculptPrimitive : int
{
    Box      = 0,
    Sphere   = 1,
    Plane    = 2,
    Cylinder = 3,
    Count    = 4,
};

} // namespace dx12e
