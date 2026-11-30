#pragma once

// ===== Undo 履歴の窓（W2-A4 / EC-05）=====
// 何をしたかを一覧で見て、ダブルクリックで任意の時点へまとめて戻る / 進む。
//   ・現在位置は選択行の左の指針（deco::NeedleBar。窓がフォーカス外なら NeedleDim）。redo 側の行は文字を 1 段落とす。
//   ・AI（MCP）の操作は雲のアイコン付きで、開くと中身（AiUndoEntry の内訳）が出る。同名の連続は「Transform ×12」にまとめ、開くと 1 件ずつ。
//   ・検索は ui::SearchField。選んだ行の詳細（束ねた中身の一覧）は下の帯。
//   ・Undo のスタックは直接触らない。読むのは UndoSystem::Entries だけ。動かすのは移動の要求だけで、毎フレーム 1 歩ずつ
//     既存の pendingUndo / pendingRedo（フレーム境界の経路）で進める（panels/UndoHistoryLogic.h）。
// 開閉は EditorContext::showUndoHistory（ToolWindows.h の行。Ctrl+Alt+Z / コマンド edit.history）。窓の中の状態（検索・開いている行）はこの TU が持つ。

namespace dx12e
{

class EditorContext;

// 毎フレーム 1 回（EditorLayer が呼ぶ）。Ctrl+Alt+Z の開閉もここで見る。showUndoHistory が false なら窓は出さない。
void RenderUndoHistoryPanel(EditorContext& ctx);

// テスト用: 窓の中の状態（検索語・開いている行・選択）を捨てる。
void ResetUndoHistoryPanelForTest();

// テスト用: 直近のフレームで窓が描いた行の数（検索・開閉で変わる。表の行 = まとめた行と開いた中身を含む）。0 = 窓が出ていない。
int UndoHistoryPanelRowCountForTest();

// テスト用: 直近のフレームで窓の描画にかかった時間（マイクロ秒）。
double UndoHistoryPanelLastRenderUsForTest();

} // namespace dx12e
