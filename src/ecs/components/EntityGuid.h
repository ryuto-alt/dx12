#pragma once

// 旧 ecs/Components.h の 38-55 行を逐語で移したもの(docs/REFACTOR_MAP.md)。
#include "ecs/components/ComponentCommon.h"

namespace dx12e
{

// エンティティの安定 ID。
//
// なぜ要るか: シーン JSON の親子は長らく「entities 配列のインデックス」で書かれていた。
// その index は entt のプール順（＝挿入順の逆を reverse したもの）に依存するので、
// 2 人が別々の場所にエンティティを足すと、git は行単位でどちらも通してしまい、
// **コンフリクトを一切出さずに以降の全 parent がズレて階層が壊れる**。
// 位置に依存しない参照が要る、というのがこの型の存在理由。
//
// 値は保存時に未設定のエンティティへ自動で振る（既存シーンは開いて保存すれば付く）。
// 0 は「未設定」の番兵。複製・プレハブ展開・貼り付けでは必ず振り直す
// （同じ guid のエンティティが 2 体できると参照先が曖昧になるため）。
//
// 64bit にしたのは JSON が短く済み、衝突が実用上あり得ないため
// （数百万エンティティでも誕生日衝突の確率は 1e-7 未満）。
struct EntityGuid
{
    uint64_t value = 0;
};

} // namespace dx12e
