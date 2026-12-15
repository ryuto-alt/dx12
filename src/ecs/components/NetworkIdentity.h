#pragma once

// 旧 ecs/Components.h の 1895-1912 行を逐語で移したもの(docs/REFACTOR_MAP.md)。
#include "ecs/components/ComponentCommon.h"

namespace dx12e
{

// --- NetworkIdentity: エンティティをマルチプレイ複製対象にする印 ---
// サーバー(ホスト)が netId を採番して全クライアントへ配る。entt::entity は
// プロセスローカル(バージョン込み・join毎に変わり得る)なのでネットワークには一切流さず、
// 代わりにこの netId を安定識別子として使う。
struct NetworkIdentity
{
    f32  interestRadius  = 0.0f;   // 0 = 常に関連（距離カリングなし）。★稼働中:
                                   //   NetworkSystem.cpp:435 の IsRelevant() が今まさに送信を間引いている
    bool serverAuthority = true;   // 予約（将来のクライアント権威エンティティ用）

    // ランタイム専有（非シリアライズ）
    u32  _netId        = 0;
    u16  _owner        = 0;        // 0 = サーバー/ホスト
    bool _isLocalOwner = false;
    // ★_netSpawned（実行時スポーン品の目印）は消した。書かれるだけで誰も読んでいなかった。
    //   Stop はシーンを Play 開始時の JSON から丸ごと作り直す（ApplicationScene.cpp の
    //   LoadFromString）ので、ランタイムスポーン品は目印なしで消える。
};

} // namespace dx12e
