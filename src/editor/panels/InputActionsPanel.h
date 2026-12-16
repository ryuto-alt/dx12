#pragma once
// ===========================================================================
// 入力アクション（エンジン設定窓の「入力アクション」節）。
//   ・アクション名ごとに割り当て（キー / マウス / パッドのボタン / パッドの軸の方向）の一覧、追加・削除。
//   ・軸アクション（actions.bindAxis）は読み取り専用で一覧に出す（定義はスクリプトか MCP input_actions）。
//   ・変更したらその場で保存する（input_bindings.json。コールバックは Application::SaveActionBindings）。
//   ・ImGui だけに依存する。寸法は ui::Px、色は Graphite のトークン。
// ===========================================================================
#include <functional>

namespace dx12e
{
class ActionMap;
namespace editor
{

// 節の中身を描く（見出しは呼び出し側）。変更を保存したフレームだけ true。
bool DrawInputActionsEditor(ActionMap& map, const std::function<void()>& save);

} // namespace editor
} // namespace dx12e
