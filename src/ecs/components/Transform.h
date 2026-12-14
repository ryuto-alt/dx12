#pragma once

// 旧 ecs/Components.h の 102-131 行を逐語で移したもの(docs/REFACTOR_MAP.md)。
#include "ecs/components/ComponentCommon.h"
#include <entt/entt.hpp>

namespace dx12e
{

struct Transform
{
    DirectX::XMFLOAT3 position = {0.0f, 0.0f, 0.0f};
    DirectX::XMFLOAT3 rotation = {0.0f, 0.0f, 0.0f};  // Euler degrees（エディタ表示用）
    DirectX::XMFLOAT3 scale    = {1.0f, 1.0f, 1.0f};
    DirectX::XMFLOAT4 quaternion = {0.0f, 0.0f, 0.0f, 1.0f}; // (x,y,z,w) 物理同期用
    bool useQuaternion = false; // true なら quaternion から行列を生成

    // 親子階層
    entt::entity parent = entt::null;

    // 兄弟内の並び順（ヒエラルキーの表示順。フェーズ 1b）。小さいほど上。既定 0 = 全員同じ = 従来どおり生成順（id 昇順）。
    // ★描画には使わない（純粋にエディタの並びのデータ）。シーン JSON には 0 以外のときだけ "siblingOrder" で書く（後方互換）。
    int siblingOrder = 0;

    DirectX::XMMATRIX GetWorldMatrix() const;  // ローカル行列（親は考慮しない）
};

// クォータニオン → Transform::rotation（Euler 度・YXZ = GetWorldMatrix と同じ規約）。
//
// ★なぜ要るか: シーン JSON は position / rotation / scale しか持たない
//   （quaternion / useQuaternion は保存されない実行時専有フィールド）。
//   MCP などで quaternion だけを書くと、保存時には**古い euler** が書かれて
//   開き直したときに姿勢が戻る＝無音のデータ損失になる。書いた側で euler も
//   揃えておけば、ファイル形式を変えずにこれが起きない。
//   ジンバルロック（pitch=±90°）では roll を 0 に寄せて yaw へ畳む（表現は変わるが姿勢は同じ）。
DirectX::XMFLOAT3 QuaternionToEulerDegrees(const DirectX::XMFLOAT4& q);

// 親階層を遡って合成したワールド行列を返す（描画/ギズモ/ピッキング用）
DirectX::XMMATRIX ComputeWorldMatrix(const entt::registry& reg, entt::entity e);

} // namespace dx12e
