#pragma once

// 旧 ecs/Components.h の 1754-1766 行を逐語で移したもの(docs/REFACTOR_MAP.md)。
#include "ecs/components/ComponentCommon.h"

namespace dx12e
{

// 軌跡リボン（剣の残像/弾道/魔法の尾）。エンティティのワールド位置を毎フレーム記録し、
// ParticleSystem がカメラフェーシングの帯として描く。エディタでも常時プレビュー。
struct TrailRenderer
{
    bool emitting  = true;     // 位置を記録するか（OFF で尾が自然に消えていく）
    f32  width     = 0.25f;    // 帯の幅（ワールド）
    f32  life      = 0.5f;     // 各点の寿命（秒）＝帯の長さ
    DirectX::XMFLOAT3 color{0.4f, 0.8f, 1.0f};     // 先頭色
    DirectX::XMFLOAT3 colorEnd{0.1f, 0.2f, 1.0f};  // 尾の色
    f32  intensity = 2.0f;     // HDR 増幅（>1 でブルームに乗る）
    int  blend     = 0;        // 0=加算（エネルギー）, 1=前乗算アルファ（煙）
    f32  minDist   = 0.03f;    // この距離以上動いたら点を打つ
};

} // namespace dx12e
