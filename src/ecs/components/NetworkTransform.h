#pragma once

// 旧 ecs/Components.h の 1914-1934 行を逐語で移したもの(docs/REFACTOR_MAP.md)。
#include "ecs/components/ComponentCommon.h"

namespace dx12e
{

// --- NetworkTransform: Transform をスナップショット複製する設定 ---
// NetworkIdentity と併用する。サーバーは自分が権威を持つ全エンティティの位置/回転を
// 定期送信し、クライアントは受信スナップショットを補間してこのエンティティの
// Transform に書き込む。syncMode=1（オーナー予測）は自分が所有するエンティティを補間バッファに
// 積まず、NetworkSystem::RecordPredictedState → ReconcilePredictedEntity で
// サーバー確定位置と突き合わせ、ズレが snapDistance を超えたときだけ未処理入力を再適用する。
struct NetworkTransform
{
    int  syncMode       = 0;      // 0=補間(SimulatedProxy) / 1=オーナー予測(AutonomousProxy)
    // ★sendRate（エンティティ単位の送信 Hz）は消した。シーン JSON にも MCP にも出ていたが
    //   SendSnapshots はエンティティ単位のレート判定を持っておらず、送信間隔を決めているのは
    //   グローバル 1 本の NetworkConfig::snapshotRate だけ（NetworkSystem.cpp:129）。
    //   「20Hz に落としたのに帯域が変わらない」で悩む方が害が大きい。
    //   本当に要るなら interestRadius と同じくアキュムレータをエンティティ単位に持つ実装から。
    bool syncPosition   = true;
    bool syncRotation   = true;
    bool syncScale      = false;
    f32  interpDelayMs  = 100.0f; // 補間バッファの遅延（ジッター吸収）
    f32  snapDistance   = 5.0f;   // これ以上の誤差はテレポート扱い。★稼働中:
                                  //   NetworkSystem.cpp:563 の reconciliation 分岐がこれで判定する
};

} // namespace dx12e
