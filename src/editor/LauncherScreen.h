#pragma once

// ===========================================================================
// プロジェクトランチャー（起動後のプロジェクト選択・作成画面）
// ---------------------------------------------------------------------------
// UE5 のプロジェクトブラウザ風: 左に縦ナビ / 中央にカードのギャラリー / 右に選択中の詳細パネル。
// 世界観はダーク + ネオングロー（起動画面と統一: アクセント #2F8CFF・ガラス風カード・ゆるやかな動き）。
//   最近      … サムネイル付きカード・検索・ピン留め・存在しないパスの警告・右に詳細
//   新規      … テンプレートのギャラリー + プレビュー + アプリ内フォーム（作成先をその場で検証）
//   開く      … .dx12proj / フォルダのパスを入れて開く（OS のダイアログは「参照」だけ）
//   Git       … URL から非同期クローン
//   ニュース  … 更新内容・バージョン・学習リンク
//
// 描画はすべて ImGui（ImDrawList）。純ロジック（検証・並び・検索・サムネイル・テンプレ表・補間）は
// project/LauncherLogic.h と project/LauncherMotion.h に分けてあり、tests/launcher_logic_test.cpp が検査する。
// 設計と手順: docs/LAUNCHER.md
// ===========================================================================

#include "project/ProjectManager.h"

#include <functional>
#include <string>
#include <vector>

struct ImRect;   // imgui_internal.h（戻り値の宣言だけなので前方宣言で足りる。呼ぶ側が imgui_internal.h を include する）

namespace dx12e
{

// 画像（PNG）を GPU へ上げたもの。id は ImTextureID（=ImU64）。0 = 読み込めなかった（呼び出し側はフォールバックを描く）。
struct LauncherImage
{
    unsigned long long id = 0;
    int w = 0, h = 0;
};

// 画面が Application から受け取る道具。
struct LauncherHost
{
    HWND        hwnd = nullptr;
    unsigned long long logo = 0;            // ロゴ（assets/editor/icons/logo.png）
    std::string assetsDir;                  // エディタ組み込みの assets/（末尾 '/'）
    // 画像ファイル（絶対パス・UTF-8）を読んで GPU へ上げる。同じファイルは呼び出し側でキャッシュする
    // （更新日時が変わったら別物として読み直す）。失敗は id=0。★ImGui のフレーム中に呼ばれる。
    std::function<LauncherImage(const std::string& absPath)> loadImage;
};

// W2-A11: Graphite（GG §6.2）で直前のフレームに「描いたもの」の記録。UI テスト launcher_graphite が要素を 1 つずつ確かめる。
// 旧テーマでは graphite=false のまま（何も記録しない）。
struct LauncherGgAudit
{
    bool graphite = false;
    std::vector<std::string> headings;       // 本体の見出し（番号なし）
    std::vector<std::string> figNos;         // プロジェクトのカードの表題欄の図番 UN-x.y.z
    std::vector<std::string> createdTexts;   // カードの「UN-x.y.z で作成」
    std::string primaryLabel;                // 詳細の主ボタンの文字（「開く  Enter」）
    int  progressBars = 0;                   // ProgressBar を描いた数（0 でなければならない。進捗は数値だけ）
    std::string downloadText;                // ダウンロード / クローンの数値の文言
    int  unreadMarks = 0;                    // 未読の印の数
    std::string unreadText;                  // 未読の印の文言（「● 未読」）
    bool unreadIsAccent = false;             // 未読の印が accent（黄）で描かれた
    int  selectedCards = 0;                  // 選択カード（最近）の数
    int  selectedTrimMarks = 0;              // 選択カードのトンボの隅の数（4。予算 06）
};

// 検証・自動テスト用の内部状態の覗き窓（UI 自動テストとレポート用。画面の動作には影響しない）。
struct LauncherDebugState
{
    LauncherGgAudit gg;            // W2-A11
    int  tab = 0;                  // 0=最近 1=新規 2=開く 3=Git 4=ニュース
    int  templateIndex = 0;
    int  recentCount = 0;
    int  visibleRecentCount = 0;
    int  selectedRecent = -1;      // 表示中の一覧での添字（-1 = なし）
    bool animations = true;
    bool formHasError = false;
    bool formHasWarn = false;
    std::string formName;
    std::string formLocation;
    std::string formFirstIssueCode;
    std::string searchText;
    bool visible = false;          // 直前のフレームで描画された（ランチャーが表示中）
    int  renderedFrames = 0;       // Render が呼ばれた累計回数
};

class LauncherScreen
{
public:
    // 1 フレーム分の描画。OpenExisting / CreateNew / Skip のとき outInfo を埋めて返す。
    static LauncherAction Render(ProjectInfo& outInfo, const LauncherHost& host);

    // W2-A1（K2 / RQ-A2）: 起動画面のロゴの矩形。スクリーン座標の物理 px（EditorChrome::LogoRectScreen() と同じ形）。
    // 起動画面 → エディタのタイトルバーの引き渡し（BA-7 / A12）の出発点。BD は描画のファイルを触らず、この 1 関数だけを読む。
    // W2-A11: Graphite は画素版マーク 16px（論理 px × DPI。ナビの左上）。旧テーマは従来のロゴ（左ナビの上端・42px）の位置。
    // ImGui の文脈があれば、ランチャーを描いていないときも同じ矩形を返す。
    static ImRect LogoRectScreen();

    // ---- 検証 / UI 自動テスト用 ----
    static LauncherDebugState Debug();
    static void DebugSetTab(int tab);                                 // 0..4
    static void DebugSetForm(const std::string& name, const std::string& location);   // 新規フォームへ入力（検証は次フレームで走る）
    static void DebugSelectTemplate(int index);
    static void DebugSetSearch(const std::string& text);
    static void DebugSetAnimations(bool on);                          // 保存はしない（画面の状態だけ）
    static void DebugReloadRecents();
    static void DebugRequestOpen(const std::string& projectPathOrFolder);   // 次のフレームでそのプロジェクトを開く（UI 自動テスト用）
    static void DebugSelectFirstRecent();                             // W2-A11: 先頭の最近のプロジェクトを選ぶ（選択カードのトンボの検査用）
    static void DebugSetNewsSeen(const std::string& version);         // W2-A11: ニュースを最後に見た版（空 = 未読へ）。保存はしない
    static void DebugSimulateDownload(bool on, double doneBytes, double totalBytes, double etaSec);   // W2-A11: クローンの行にダウンロードの数値を出す
    static double DebugEnterClock();                                  // W2-A11: ランチャーを表示してからの経過秒（表示のたびに 0 へ戻る）
};

} // namespace dx12e
