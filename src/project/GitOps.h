#pragma once

// Git 機能強化 段階 2 の操作の本体（ステージ・破棄・退避・履歴・差分の元データ・マージドライバ・シーンの競合の解決）。
// 窓のコードではなくここに置く＝MCP（2-G）からも同じ関数を呼べる。
//
// ★どれもプロセスを起動して待つ。メインスレッドから呼ばないこと（RunGitAsync のワーカー、または窓専用のワーカーから呼ぶ）。
// 作業ツリーを書き換えるもの（Discard / StashApply / RevertCommit / CreateBranchAt / RestoreFileAt / ResolveSceneConflicts）は、
// 呼び出し側が Play ガード・保存・シーンの読み直し（Application::RunGitAsync の treeChange=true）を通すこと。

#include "project/GitHistoryGraph.h"
#include "project/GitIntegration.h"
#include "project/GitOpsLogic.h"
#include "project/SceneMerge.h"

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace dx12e::gitops
{

// ---- ステージ ----
GitResult Stage(const std::string& root, const std::vector<std::string>& paths, const GitRunOptions& opt = GitIntegration::TreeChangeOptions());
GitResult Unstage(const std::string& root, const std::vector<std::string>& paths, const GitRunOptions& opt = GitIntegration::TreeChangeOptions());
// ステージ済みのものだけをコミットする（100MB 検査はステージ済みのファイルだけが対象）。
GitResult CommitStaged(const std::string& root, const std::string& message, const GitRunOptions& opt = GitIntegration::TreeChangeOptions());

// ---- 変更の破棄 ----
enum class DiscardKind { Tracked, Untracked, AddedToIndex };
struct DiscardItem
{
    std::string path;       // リポジトリ相対
    std::string origPath;   // リネーム元（あれば）
    DiscardKind kind = DiscardKind::Tracked;
};
DiscardItem DiscardItemFromEntry(const gitparse::GitStatusEntry& e);
// 破棄する前に、現在の中身を <root>/.dx12/discarded/<日時>/<相対パス> へ退避してから破棄する。直近 20 回分を残す。
// backupDir（任意）に退避先のフォルダ（絶対パス）を返す。退避に失敗したら何も破棄しない。
GitResult Discard(const std::string& root, const std::vector<DiscardItem>& items, std::string* backupDir = nullptr,
                  const GitRunOptions& opt = GitIntegration::TreeChangeOptions());

// ---- 一時退避（スタッシュ）----
GitResult StashPush(const std::string& root, const std::string& branch, std::string* outSha = nullptr, std::string* outMessage = nullptr,
                    const GitRunOptions& opt = GitIntegration::TreeChangeOptions());
std::vector<StashEntry> StashList(const std::string& root, const std::atomic<bool>* cancel = nullptr);
// sha で指定して apply し、成功したらその項目だけ drop する（pop は使わない）。
GitResult StashApply(const std::string& root, const std::string& sha, bool dropAfter = true,
                     const GitRunOptions& opt = GitIntegration::TreeChangeOptions());
GitResult StashDrop(const std::string& root, const std::string& sha);

// ---- 履歴 ----
struct LogPage
{
    bool ok = false;
    std::vector<githistory::GitCommit> commits;
    bool hasMore = false;     // count 件ぴったり取れた（続きがあるかもしれない）
    std::string error;
};
// skip 件目から count 件。path が空でなければそのファイルの履歴（--follow）。branchesOnly=false でもリモート・タグ込み。
LogPage ReadLog(const std::string& root, int skip, int count, const std::string& path = {}, const std::atomic<bool>* cancel = nullptr);
// コミットの変更ファイル（最初の親との差。ルートコミットは空との差）。
std::vector<NameStatus> CommitChanges(const std::string& root, const githistory::GitCommit& c, const std::atomic<bool>* cancel = nullptr);

// ---- ファイルの旧版 ----
struct BlobResult
{
    bool ok = false;           // data が有効
    bool missing = false;      // その版にファイルが無い
    bool tooLarge = false;     // maxBytes を超えるので読まなかった
    bool lfsPointer = false;   // LFS のポインタのまま（実体を取れなかった）
    std::uint64_t size = 0;    // 実体のバイト数（tooLarge のときも分かる範囲で）
    std::string data;
    std::string error;
};
// rev: "" = 作業ツリーのファイル、":" = インデックス（ステージ済みの版）、それ以外は "HEAD" やコミットの sha。
// LFS のポインタなら git lfs smudge で実体にする。
BlobResult ReadBlobAt(const std::string& root, const std::string& rev, const std::string& path, std::uint64_t maxBytes,
                      const std::atomic<bool>* cancel = nullptr);
// 作業ツリーと HEAD（または指定の rev）の間で変わった内容を取るための差分一覧（作業ツリー側・index 側の合算ではなく HEAD との差）
std::vector<NameStatus> DiffNameStatus(const std::string& root, const std::string& fromRev, const std::string& toRev, const std::atomic<bool>* cancel = nullptr);

// ---- コミットへの操作 ----
GitResult RevertCommit(const std::string& root, const std::string& sha, bool isMerge, const GitRunOptions& opt = GitIntegration::TreeChangeOptions());
GitResult CreateBranchAt(const std::string& root, const std::string& name, const std::string& sha, const GitRunOptions& opt = GitIntegration::TreeChangeOptions());
// このファイルをその版に戻す（作業ツリーとインデックスへ書くだけ。コミットはしない）。戻す前の中身は破棄と同じ退避へ入る。
GitResult RestoreFileAt(const std::string& root, const std::string& sha, const std::string& path, const GitRunOptions& opt = GitIntegration::TreeChangeOptions());

// ---- シーンのマージドライバ（2-E）----
struct SceneMergeState
{
    bool driverOk = false;       // merge.unoscene.driver が今の exe を指している
    bool attributesOk = false;   // .gitattributes に目的の行がそろっている
    bool userDisabled = false;   // ユーザーが無効にした（uno.scenemerge = off）
    bool enabled() const { return driverOk && attributesOk && !userDisabled; }
};
SceneMergeState QuerySceneMerge(const std::string& root, const std::string& exePath);
// 登録する（driver の設定 + .gitattributes）。exe の場所が変わっていたら書き直す。ユーザーが無効にしていたら force=true でない限り何もしない。
GitResult EnsureSceneMerge(const std::string& root, const std::string& exePath, bool force = false);
// 無効にする（ローカルの driver 設定を外し、自動登録をやめる印を付ける。.gitattributes は共有のファイルなので触らない）
GitResult DisableSceneMerge(const std::string& root);

// ---- シーンの競合の解決（2-E）----
struct SceneConflictFile
{
    std::string scene;        // プロジェクトからの相対パス
    std::string listPath;     // 一覧ファイルの絶対パス
    std::vector<scenemerge::SceneConflict> conflicts;
};
std::vector<SceneConflictFile> ListSceneConflictFiles(const std::string& root);
// takeTheirs[i] が true の項目は相手の値にする。書き込み → 一覧ファイルの削除 → git add。
GitResult ResolveSceneConflicts(const std::string& root, const SceneConflictFile& file, const std::vector<bool>& takeTheirs,
                                const GitRunOptions& opt = GitIntegration::TreeChangeOptions());

} // namespace dx12e::gitops
