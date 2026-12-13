#pragma once

// Git 段階 2 の窓（差分 / 履歴 / シーンの競合）。docs/GIT_POWERUP_DESIGN.md 2-B / 2-C / 2-E。
//
// 窓のコードは「見せる・選ぶ」だけ。git の呼び出し・差分の計算・画像のデコードはワーカースレッドで行い、メインスレッドでは git を起動しない。
// 作業ツリーを書き換える操作（revert・ブランチ作成・ファイルを戻す・競合の解決）は Host::run（Application::RunGitAsync）へ渡す。
// → Play ガード・未保存シーンの保存・実行後のシーン読み直し（1-E）の経路に乗る。操作の本体は project/GitOps.h にある。

#include "editor/EditorContext.h"
#include "project/GitIntegration.h"
#include "project/GitOps.h"

#include <imgui.h>

#include <functional>
#include <string>

struct ID3D12GraphicsCommandList;

namespace dx12e
{
class GraphicsDevice;
class DescriptorHeap;
}

namespace dx12e::gitui
{

// Application が毎フレーム作って窓へ渡す橋渡し。
struct Host
{
    std::string root;      // プロジェクトのルート。空ならプロジェクト無し
    bool        busy = false;      // 別の Git 操作が実行中（作業ツリーを書き換えるボタンを無効にする）
    std::string webUrl;    // リモートの Web URL（無ければ空）。「GitHub で開く」に使う
    std::string currentBranch;
    std::uint64_t revision = 0;   // 変更一覧の版（ステージ・破棄・編集で変わる）。差分窓が作業ツリーの差分を取り直すのに使う
    // RunGitAsync への入口。label は Git 窓のバナーに出る名前。treeChange=true は保存・Play ガード・シーン読み直しを通す。
    std::function<void(const std::string& label, std::function<GitResult()> task, bool treeChange)> run;
    // ヒエラルキーでエンティティを選ぶ（guid は 16 進文字列）。開いているシーンに無ければ false。
    std::function<bool(const std::string& guidHex)> selectEntity;
};

// ---- 差分窓 ----
// leftRev / rightRev: "" = 作業ツリーのファイル / ":" = インデックス（ステージ済みの版） / "-" = 無い（追加・削除の片側）/ それ以外は HEAD やコミットの sha
struct DiffRequest
{
    std::string path;        // リポジトリ相対（新しい側）
    std::string oldPath;     // リネーム元（無ければ空＝path と同じ）
    std::string leftRev = "HEAD";
    std::string rightRev;
    std::string title;       // 窓の見出し（"作業ツリー" / "コミット abc1234" など）
    char        status = 'M';
};
void OpenDiff(EditorContext& ctx, const std::string& root, const DiffRequest& req);
void RenderGitDiffPanel(EditorContext& ctx, const Host& host);
// メインスレッド・フレーム先頭（cmdList が有効な間）に 1 回。デコード済みの画像を GPU へ上げ、古いものを解放する。
void PumpGitDiffImages(GraphicsDevice* device, DescriptorHeap* srvHeap, ID3D12GraphicsCommandList* cmdList);

// ---- 履歴窓 ----
// path が空ならリポジトリ全体。空でなければそのファイルの履歴（--follow）。
void OpenHistory(EditorContext& ctx, const std::string& root, const std::string& path);
void RenderGitHistoryPanel(EditorContext& ctx, const Host& host);
// 操作の後などに読み直す
void RefreshHistory();

// ---- シーンの競合を解決する窓 ----
void RenderGitSceneConflictPanel(EditorContext& ctx, const Host& host);
// 一覧を読み直す（窓が開いていれば）。競合の有無だけ知りたいときは CountSceneConflictFiles（同期・軽い）。
void RefreshSceneConflicts();
int  CountSceneConflictFiles(const std::string& root);

// ワーカーを止めて待つ（アプリ終了・プロジェクトを閉じるとき）。ShutdownGitPanels が下の 3 つをまとめて呼ぶ。
void ShutdownGitPanels();
void ShutdownGitDiff();
void ShutdownGitHistory();
void ShutdownGitConflicts();

// アセットブラウザの印の色（M / A / ? / D / R / U）
ImVec4 MarkColor(char mark);

// 切り替えボタン（選ばれている側が強調される）。ImGui のラジオボタンはこのテーマでは選択が見えないので、これを使う。
bool ToggleButton(const char* label, bool active);

} // namespace dx12e::gitui
