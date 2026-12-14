#pragma once

// ===== プレイ記録パネル（D3。ツール > プレイ記録。docs/DEBUG_TOOLS_DESIGN.md §4）=====
// <プロジェクト>/.uno/playlogs/ のセッションを時系列で見る。
//   ・セッション一覧: 状態・ピン・エラー数・長さ。ピン / 確認中 / 解決 / 破棄（破棄は確認モーダル）。削除は PlayRecorder の SetSessionStatus
//     （saferm で playlogs の中だけ）を呼ぶだけ。解決は「未解決の署名が無く、しおりのある new でもない」セッションだけ。
//   ・タイムライン: レーン別マーカー（エラー・警告・ヒッチ・シーン・しおり・異常・一時停止）+ fps の折れ線。ホイールで拡大、ドラッグで移動、
//     ホバーでスクショのサムネイル（8 枚まで保持。窓を閉じる / セッションを替えると解放）。
//   ・イベント一覧（種別フィルタ・検索）/ エラーのまとめ（署名ごと・台帳の状態・無視）。
//   ・行を押す: Lua エラー → 外部エディタで該当行、エンティティ → 選択、しおり → スナップショット表示と「この位置からテストプレイ」。
//   ・Play 中の F8 / play.bookmark のメモ入力ポップアップ（Enter で確定、Esc でメモなし）。窓が閉じていても出る。
// 純ロジックは PlayLogModel.h（tests/playlog_panel_test.cpp）。

namespace dx12e
{

class EditorContext;
class Scene;
class GraphicsDevice;
class DescriptorHeap;

// 毎フレーム 1 回（EditorLayer が呼ぶ）。窓が閉じていてもメモ入力ポップアップは見る。
void RenderPlayLogPanel(EditorContext& ctx, Scene* scene);

// メインスレッド・フレーム先頭（cmdList が有効な間）に 1 回。サムネイルを GPU へ上げ、捨てた分の解放待ちを進める。
void PumpPlayLogShots(GraphicsDevice* device, DescriptorHeap* heap, void* cmdList);

// 終了時（ヒープを解放する前）。
void ShutdownPlayLogPanel();

// テスト / 確認用: 窓の状態を捨てる。
void ResetPlayLogPanelForTest();

} // namespace dx12e
