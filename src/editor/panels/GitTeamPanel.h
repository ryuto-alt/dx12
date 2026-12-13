#pragma once

// Git チーム窓（段階 4: チーム開発と AI）: LFS のファイルロック / 保存点 / 競合の予報。
//
// ・操作の本体は project/GitLfsLocks・GitCheckpoint・ConflictForecast・CommitSuggest にある。この窓は表示と入力だけを持つ。
// ・git / git-lfs はすべて裏スレッドで起動する（メインスレッドでは一切起動しない）。
// ・作業ツリーを変える操作（保存点からの復元）は host.runTreeChange 経由で、Git 窓と同じ
//   Play ガード・シーン保存・読み直しの経路（Application::RunGitAsync の treeChange）に乗せる。
// ・ロック一覧・競合の予報は、Git 窓か GitHub 窓かこの窓が見えている間だけ、数分ごとに裏で取る（毎フレーム起動しない）。

#include "project/GitIntegration.h"
#include "project/GitLfsLocks.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

namespace dx12e
{

class EditorContext;

// Application が毎フレーム埋めて渡す（窓は Application を知らない）。
struct GitTeamHost
{
    std::string root;               // プロジェクトのフォルダ（空ならプロジェクト未選択）
    std::string currentScenePath;   // 開いているシーンの絶対パス（空なら無し）
    bool        gitBusy = false;    // Git 操作が走っている
    bool        playing = false;    // Play 中（保存点の復元は止める）
    bool        canAutoCheckpoint = false;   // 自動の保存点を取ってよい（エディタ編集中で、Git 操作が走っていない）
    std::uint64_t treeGeneration = 0;        // 作業ツリーを変える操作が終わるたびに増える。変わったら窓が取り直す
    bool        autoEnabled = true;          // 一定間隔の自動保存
    int         autoMinutes = 10;
    std::function<void(bool enabled, int minutes)> setAuto;   // 設定の保存
    // 作業ツリーを変える操作を RunGitAsync(treeChange=true) で実行する
    std::function<void(const std::string& label, std::function<GitResult(const GitRunOptions&)> task)> runTreeChange;
};

namespace GitTeamPanel
{
// 毎フレーム呼ぶ（窓が閉じていても。自動の保存点・結果の通知・プロジェクト切り替えの後始末のため）。描画は showGitTeam のときだけ。
void Render(EditorContext& ctx, const GitTeamHost& host);

// Git 窓・GitHub 窓が見えているフレームに呼ぶ（ロック一覧・予報を裏で取る合図）。軽い。
void NoteVisible();

// ステータスバー用: 競合の予報（調べ済みで、競合しそう / 同じファイルを相手も変更 があるときだけ true）。level: 1 注意 / 2 競合。
bool ForecastForBar(std::string& text, int& level);

// ---- ロック（アセットブラウザ・ヒエラルキー・保存/開く時の警告から）----
// 絶対パスのロック状態。ロックが使えない・キャッシュが無いときは None。
gitlocks::LockState LockStateOf(const std::string& absPath);
// 右クリックメニューの項目（ロックして編集 / ロックを解除 / 相手がロック中）。ロックが使えないときは何も出さない。
void DrawAssetLockMenu(EditorContext& ctx, const std::string& absPath);
// 開いているシーンのファイル用（ヒエラルキーの右クリックメニュー）
void DrawSceneLockMenu(EditorContext& ctx);
// 小さなロックの印（自分 = 緑 / 他人 = 赤）。ロックが無ければ何も描かない。pos は印の左上（画面座標）。
void DrawLockBadge(const std::string& absPath, float x, float y);
// 他人がロックしているファイルを開く・保存するときの警告（トースト）。止めはしない。verb は「開く」「保存」。
void WarnIfLockedByOther(EditorContext& ctx, const std::string& absPath, const char* verb);

// ---- Git 変更窓から ----
// コミットメッセージ欄の下に「提案」ボタン。msgBuf が空のときだけ押せる。結果は msgBuf が空のままなら入れる。
void DrawSuggestButton(EditorContext& ctx, const std::string& root, char* msgBuf, std::size_t msgCap, bool enabled);
// Git 窓の上部に出す 1〜2 行（競合の予報・ロック数）と Git チーム窓を開くリンク。何も無ければ何も出さない。
void DrawGitWindowSummary(EditorContext& ctx);

// 実行中の裏スレッドを止めて回収する（終了時）
void Shutdown();

} // namespace GitTeamPanel

} // namespace dx12e
