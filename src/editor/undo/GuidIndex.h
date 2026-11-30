#pragma once

// guid → entt::entity の索引（W2-A3）。Undo コマンドの EntityRef::Resolve が使う。
//
// ■ 持ち方
//   レジストリの ctx() に 1 つ。初めて使うとき registry の on_construct / on_update / on_destroy<EntityGuid> に接続し、
//   その時点の全体で作る。以後は信号で更新する（エンティティの作成・削除・guid の付け替えで索引が古くならない）。
// ■ 作り直し（Rebuild）は 3 か所だけ
//   シーンの読み込みの完了 / Play の開始 / Stop の復元。呼ぶのは AppAccess::OnSceneEntitiesRebuilt。
//   1 万体で 2ms 以下（undo_guid_test が測る）。
// ■ 見つからないとき
//   guid を components へ直接書く経路（EntityGuid::value の代入。信号が出ない）で索引が遅れうるので、索引に無い guid は
//   最後に線形走査で確かめる（見つかれば索引へ入れる）。無い guid（消えたエンティティ）の問い合わせだけが O(N)。
// ■ 重いヘッダを増やさない: entt の前方宣言だけ。

#include <atomic>
#include <initializer_list>

#include <entt/entity/fwd.hpp>

#include "core/Types.h"

namespace dx12e
{

class UndoSystem;

// 生の entt::entity を持つ Undo コマンド（地形 / スカルプト / 植生）が、メンバーに 1 つ持つ印。
// 生きている間だけ数える。Stop で id を保てなかったとき、数が 0 でなければ履歴ごと捨てる（ClearUndoIfIdBound）。
// UndoCore.h（約 115 TU が読む重いヘッダ）の形を変えないため、仮想関数ではなくこの印で持つ。
class RawIdCommandTag
{
public:
    RawIdCommandTag() { Count().fetch_add(1); }
    RawIdCommandTag(const RawIdCommandTag&) { Count().fetch_add(1); }
    RawIdCommandTag& operator=(const RawIdCommandTag&) = default;
    ~RawIdCommandTag() { Count().fetch_sub(1); }
    static std::atomic<int>& Count() { static std::atomic<int> n{0}; return n; }
};

// Stop で entt の id を保てなかったとき: 生 id の印を持つコマンドが生きていれば履歴ごと捨てる。捨てたら true。
// extraNames: 印を持てない（凍結のファイルにある）生 id のコマンドの GetName（最上位の履歴だけを見る）。
bool ClearUndoIfIdBound(UndoSystem& undo, std::initializer_list<const char*> extraNames = {});

class GuidIndex
{
public:
    // 全体の作り直し（EntityGuid を持つ全エンティティから）。
    static void Rebuild(entt::registry& reg);

    // guid から引く。無ければ entt::null。0 は常に null。
    static entt::entity Find(entt::registry& reg, u64 guid);

    // 索引へ手で登録する（EntityGuid::value を直接書いた直後に呼ぶ）。
    static void Note(entt::registry& reg, u64 guid, entt::entity e);

    // 保存の対象（NameTag と Transform の両方を持つ）なら guid を確定させて返す。対象外・無効なら 0（振らない）。
    // core/SequencerBinding.cpp の EnsureEntityGuid と同じ作り（あちらは Core でテストに載らないので写し）。
    static u64 Ensure(entt::registry& reg, entt::entity e);

    // 索引の件数（テスト用）。
    static size_t Count(entt::registry& reg);
};

} // namespace dx12e
