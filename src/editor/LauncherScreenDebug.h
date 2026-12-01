// W2-A11: ランチャーの検証用フック（UI 自動テスト専用）。LauncherScreen.h の形（§2.3 の IF 表）を変えないため別ヘッダにした。
// 実装は LauncherScreen.cpp。画面の動作には影響しない。
#pragma once

#include <string>
#include <vector>

namespace dx12e {

// Graphite（GG §6.2）で直前のフレームに「描いたもの」の記録。UI テスト launcher_graphite が要素を 1 つずつ確かめる。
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

namespace launcherdebug {

LauncherGgAudit Audit();                                          // 直前に描き終えたフレームの記録
void SelectFirstRecent();                                         // 先頭の最近のプロジェクトを選ぶ（選択カードのトンボの検査用）
void SetNewsSeen(const std::string& version);                     // ニュースを最後に見た版（空 = 未読へ）。保存はしない
void SimulateDownload(bool on, double doneBytes, double totalBytes, double etaSec);   // クローンの行にダウンロードの数値を出す
double EnterClock();                                              // ランチャーを表示してからの経過秒（表示のたびに 0 へ戻る）

}  // namespace launcherdebug
}  // namespace dx12e
