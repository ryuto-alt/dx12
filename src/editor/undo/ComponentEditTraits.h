#pragma once

// 汎用コンポーネント編集コマンド（ComponentEditCommand<T>）の型ごとの特殊化（W2-A3）。
//
// ■ Transform
//   Transform::parent は entt の id。ComponentEditCommand<Transform> は値のコピーで持つので、Stop（id がずれる）や
//   削除の Undo の後に、Undo / Redo が死んだ（または別の）エンティティを parent へ書いてしまう。
//   Capture は registry を受け取らず guid を確定できないので、汎用コマンドでは安全に持てない。
//   → Transform の編集は TransformCommand（parent を EntityRef で持ち、適用のたびに引き直す）を使うこと。
//   ここでは ComponentEditCommand<Transform> を作るとコンパイルエラーになるようにして、
//   生の parent を履歴へ流す経路を塞ぐ（このヘッダを include した TU で有効。UndoSystem.h は K13 により変えない）。
//   InspectorCommon.h と UiEditorPanel.cpp が include する。Transform の編集コマンドを新設する .cpp も include すること。

#include "editor/UndoSystem.h"
#include "ecs/components/Transform.h"

namespace dx12e
{

template<>
struct UndoComponentTraits<Transform>
{
    using Stored = Transform;
    static Stored Capture(const Transform&) = delete;   // TransformCommand を使う（上の説明）
    static void   Apply(entt::registry&, entt::entity, Transform&, const Stored&) = delete;
};

} // namespace dx12e
