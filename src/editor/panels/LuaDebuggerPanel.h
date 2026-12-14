#pragma once

// ===== Lua デバッガの窓（D4）=====
// コアは scripting/debugger/LuaDebugger（UI を持たない）。この窓は表示と操作だけ。方式・約束は docs/LUA_DEBUGGER.md。
//   ・ソース表示（読み取り専用）: 行番号をクリックでブレークポイントの設定 / 解除、止まっている行は強調
//   ・コールスタック / ローカル / アップバリュー（self も含む）/ ウォッチ式 / ブレークポイント一覧
//   ・続行（F9）/ ステップオーバー（F10）/ ステップイン（Ctrl+F10）/ ステップアウト（Shift+F10）/ 一時停止
// キーは EditorCommandTable の debug.*（止まっている間だけ効く）。開閉は EditorContext::showLuaDebugger（ToolWindows.h の行 / メニュー ツール > Lua デバッガ）。
// 設定（ブレークポイント・ウォッチ・エラーで止まる）は プロジェクトの .uno/debugger.json に保存される（毎フレームこの関数が差分を保存する）。

namespace dx12e
{

class EditorContext;

// 毎フレーム 1 回（EditorLayer が呼ぶ。Lua が止まっている間のループからも呼ばれる）。showLuaDebugger が false なら窓は出さない。
void RenderLuaDebuggerPanel(EditorContext& ctx);

// テスト用: 窓の中の状態（表示中のファイル・展開・ウォッチ入力）を捨てる。
void ResetLuaDebuggerPanelForTest();

} // namespace dx12e
