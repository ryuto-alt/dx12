#pragma once

// Undo コマンドが持つエンティティの参照（W2-A1 の IF → W2-A3 で guid 参照にした。K13）。
//
// ■ なぜ要るか
//   コマンドが entt::entity（レジストリが割り振る番号）をそのまま持つと、シーンを読み直す・
//   削除を Undo で復元するたびに番号が変わって、履歴の中の参照が別のエンティティを指す。
//   EntityRef は guid（シーン内で変わらない ID）を正とし、番号は「最後に解決できた値」の手掛かり（hint）にすぎない。
// ■ 使い方
//   作る   … MakeRef(reg, e)。guid が無ければここで確定させる（Undo に積まれた時点で確定する）。
//   引く   … ref.Resolve(reg)。hint が生きていて guid が一致すればそれ、違えば GuidIndex で引き直して hint を更新。
//            見つからなければ entt::null。コマンドは null のとき何もしない（今の valid() ガードと同じ）。
//   生の entt::entity への暗黙変換は無い（Resolve を通さない使い方はコンパイルで弾く）。
// ■ guid == 0 の参照
//   保存の対象でないエンティティ（NameTag と Transform の両方が無い）には guid を振らない。その参照は hint だけで引く
//   （hint が生きていれば返す）。
// ■ 重いヘッダを増やさない: <entt/entity/fwd.hpp> だけを include する（entt::registry は前方宣言のみ）。
//   Resolve / MakeRef の本体は undo/GuidIndex.cpp。

#include <entt/entity/fwd.hpp>

#include "core/Types.h"

namespace dx12e
{

struct EntityRef
{
    u64 guid = 0;   // 0 = 振っていない（保存しない一時エンティティ。hint だけで引く）
    // 最後に解決できた entt の番号。entt::null と同じ値（entt::null は entity.hpp にあり、ここでは読まない。
    // 同じ値であることは GuidIndex.cpp の static_assert が確かめる）。
    mutable entt::entity hint = static_cast<entt::entity>(0xFFFFFFFFu);

    // 生きている実体を返す。無ければ entt::null。hint は解決できた値で更新する。
    entt::entity Resolve(entt::registry& reg) const;

    // guid も hint も持たない（解決しても必ず null）か。
    bool IsNull() const { return guid == 0 && hint == static_cast<entt::entity>(0xFFFFFFFFu); }
};

// guid を確定させて参照を作る（e が null / 無効なら guid 0 の空の参照）。保存しないエンティティには guid を振らない。
EntityRef MakeRef(entt::registry& reg, entt::entity e);
// 作り直したエンティティ e を「同じエンティティ」にする。want（コマンドが持っていた guid）と違えば付け替える
// （スナップショットが guid を持たなかった・Group / Folder の Redo のように新規生成で guid が無い、の両方を拾う）。
// 返すのは e への新しい参照（e が無効なら空）。want が 0 なら MakeRef と同じ。
EntityRef AdoptRef(entt::registry& reg, entt::entity e, u64 want);
// reg が無い文脈（コマンドの reg が nullptr のとき）は hint だけの参照。
EntityRef MakeRef(entt::registry* reg, entt::entity e);

} // namespace dx12e
