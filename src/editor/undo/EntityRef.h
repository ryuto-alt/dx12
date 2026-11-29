#pragma once

// Undo コマンドが持つエンティティの参照（W2-A1 の IF。K13）。
//
// ■ なぜ要るか
//   今のコマンドは entt::entity（レジストリが割り振る番号）をそのまま持つ。シーンを読み直す・
//   削除を Undo で復元するたびに番号が変わると、履歴の中の参照が別のエンティティを指す。
//   A3 が guid（シーン内で変わらない ID）を振り、Resolve で毎回引き直す。
// ■ この IF の時点
//   guid は 0 のまま。guid == 0 なら Resolve は hint をそのまま返す（挙動は 1 つも変わらない）。
//   変換演算子があるので、コマンド本体の reg.valid(m_entity) / reg.get<T>(m_entity) は書き換えずに済む。
//   （互換用。A3 でコマンドが Resolve を呼ぶようになったら消す）
// ■ 重いヘッダを増やさない: <entt/entity/fwd.hpp> だけを include する（entt::registry は前方宣言のみ）。
//   Resolve の本体は UndoSystem.cpp。

#include <type_traits>

#include <entt/entity/fwd.hpp>

#include "core/Types.h"

namespace entt { struct null_t; }   // entt/entity/entity.hpp（前方宣言だけ。比較の本体は UndoSystem.cpp）

namespace dx12e
{

struct EntityRef
{
    u64 guid = 0;   // 0 = まだ振っていない（A3 で EntityGuid から引く）
    // 最後に解決できた entt の番号。entt::null と同じ値（entt::null は entity.hpp にあり、ここでは読まない。
    // 同じ値であることは UndoSystem.cpp の static_assert が確かめる）。
    mutable entt::entity hint = static_cast<entt::entity>(0xFFFFFFFFu);

    EntityRef() = default;
    EntityRef(entt::entity e) : hint(e) {}   // 暗黙変換は意図的（既存のコマンドの呼び出しを書き換えない）

    // guid == 0 なら hint をそのまま返す。guid があれば reg から引き直して hint を更新する（A3 が本体を入れる）。
    entt::entity Resolve(entt::registry& reg) const;

    // m_group = entt::null; のような代入を既存のまま通す（entt::null_t は entity へ変換できる）
    template<typename N, typename = std::enable_if_t<std::is_convertible_v<N, entt::entity> && !std::is_same_v<std::decay_t<N>, EntityRef>>>
    EntityRef& operator=(const N& n) { hint = static_cast<entt::entity>(n); return *this; }
    EntityRef(const EntityRef&) = default;
    EntityRef& operator=(const EntityRef&) = default;

    operator entt::entity() const { return hint; }   // 互換。A3 で消す
};

// ref == entt::null / ref != entt::null（既存のコマンドの本体が書いている比較。entt 自前の比較は EntityRef を ID 型として
// 扱おうとして通らないので、非テンプレートで受ける。本体は UndoSystem.cpp）。
bool operator==(const EntityRef& a, const entt::null_t& n);
bool operator!=(const EntityRef& a, const entt::null_t& n);

} // namespace dx12e
