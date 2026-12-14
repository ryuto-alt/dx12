#pragma once

// 旧 ecs/Components.h の 1358-1375 行を逐語で移したもの(docs/REFACTOR_MAP.md)。
#include "ecs/components/ComponentCommon.h"

namespace dx12e
{

// インスタンス群（静的メッシュ配置の圧縮表現。docs/SCENE_FORMAT_DESIGN.md §4.1 の 4-1）。
// 同じモデル・同じ材質の静的配置 N 個を 1 エンティティにまとめる。
//   ・このエンティティの MeshRenderer（モデル・材質・シェーダなど）と RigidBody / MeshCollider 等のテンプレートを、
//     N 個のインスタンス（グループ Transform からの相対 TRS）で共有する。エンティティ自身は描画も物理も 1 回ぶんは出ない。
//   ・描画は BuildDrawList がインスタンスごとの DrawItem（instanceIndex 付き）へ展開する＝本体 / 影 / TLAS / ピッキングは既存のまま。
//   ・インスタンスの実体は <シーン名>.inst/<guid>.jsonl（1 行 1 インスタンス）。シーン JSON には "instanceGroup":{"count":N} だけが出る。
//   ・実体はコピーオンライト（_set）。編集は新しい実体を作って差し替える（複製・Undo・Play スナップショットはポインタを共有）。
// ★このコンポーネントを 1 つも持たないシーンは、描画も確保も 1 バイトも変わらない。
// ★メッシュの頂点を書き換える機能（uvTiling の焼き込み・頂点色の焼き込み）は共有メッシュなのでグループでは使えない。
namespace instgroup { struct InstanceSet; }   // ecs/InstanceGroup.h
struct InstanceGroup
{
    // ---- ランタイム専有（非シリアライズ・meta 未登録）----
    std::shared_ptr<instgroup::InstanceSet> _set;

    // 実体のポインタが同じなら true（Inspector の Undo が「変わっていない」を正しく判定するため）
    bool operator==(const InstanceGroup& o) const { return _set.get() == o._set.get(); }
};

} // namespace dx12e
