#pragma once

// GitHub 窓（段階 3: プルリクエスト / Issue / Actions / リリース / アカウント）。
//
// ・gh の呼び出しは project/GhClient（操作の本体）を裏スレッドで実行する。この窓は表示と入力だけを持つ。
// ・作業ツリーを変える操作（PR のチェックアウト）は host.runTreeChange 経由で、Git 窓と同じ
//   Play ガード・シーン保存・読み直しの経路（Application::RunGitAsync の treeChange）に乗せる。
// ・メインスレッドでは git / gh を一切起動しない。

#include "project/GitIntegration.h"

#include <cstdint>
#include <functional>
#include <string>

namespace dx12e
{

class EditorContext;

// Application が毎フレーム埋めて渡す（窓は Application を知らない）。
struct GitHubHost
{
    std::string root;               // プロジェクトのフォルダ（空ならプロジェクト未選択）
    std::string engineVersion;      // エンジンの版（不具合の報告に入れる）
    std::string gpuName;
    std::string sceneName;
    std::string projectName;
    std::string projectVersion;     // リリースのタグの提案に使う
    std::string buildOutputDir;     // 直近のビルドの出力フォルダ（リリースの初期値。空なら未入力）
    bool        gitBusy = false;    // Git 操作が走っている（GitHub への書き込みは出せない）
    std::uint64_t treeGeneration = 0;   // 作業ツリーを変える操作（チェックアウトなど）が終わるたびに増える。変わったら窓が環境・一覧を取り直す
    // 作業ツリーを変える gh/git 操作を RunGitAsync(treeChange=true) で実行する。task へはネットワーク用の設定が渡る。
    std::function<void(const std::string& label, std::function<GitResult(const GitRunOptions&)> task)> runTreeChange;
    // エディタのシーン画面を撮ってクリップボードへ入れる（次のフレーム境界で実行。完了はトースト）。
    std::function<void()> captureScreenshotToClipboard;
};

namespace GitHubPanel
{
// 窓の開閉に関係なく毎フレーム呼ぶ。閉じていても、書き込みの結果の通知・プロジェクトの切り替えの後始末は行う。
// 描画するのは showGitHub が true のときだけ。
void Render(EditorContext& ctx, const GitHubHost& host);

// GitHub への書き込み（PR・Issue・リリースなど）が実行中か。Application が Git 窓の
// ブランチ切り替え・push・pull・コミットを止める判断に使う（同時に走らせない）。メインスレッドから呼ぶ。
bool WriteBusy();

// 今のブランチの（開いている）PR の CI の状態。ステータスバー用。PR 一覧を取得済みで、該当の PR があり CI の結果があるときだけ true。
// level: 0 成功 / 1 実行中 / 2 失敗。メインスレッドから呼ぶ。
bool CiForBranch(const std::string& branch, std::string& text, int& level);

// BGRA8（行は上から）をクリップボードへ画像として入れる。成功したら true。メインスレッドから呼ぶ。
bool CopyBgraToClipboard(const unsigned char* bgra, unsigned width, unsigned height);

// 実行中の裏スレッドを止めて回収する（終了時）
void Shutdown();

} // namespace GitHubPanel

} // namespace dx12e
