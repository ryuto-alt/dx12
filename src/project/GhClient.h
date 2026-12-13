#pragma once

// GitHub CLI (gh) の操作本体（窓を持たない。MCP からも呼べる形）。
//
// ★ここの関数はどれも gh / git を起動して待つ。エディタのメインスレッドから呼ばないこと（ワーカーから呼ぶ）。
//   GitIntegration のプロセス層（引数の配列・時間制限・キャンセル・Job Object・絶対パスで解決した gh）をそのまま使う。
//   出力は --json で受け取り、GhParse の純関数で解析する。書き込み系（作成・マージ・コメント・再実行・公開）は
//   呼び出し側（窓）が確認を済ませてから呼ぶ。

#include "project/GhParse.h"
#include "project/GitIntegration.h"

#include <atomic>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace dx12e::ghclient
{

using namespace ghparse;

template <class T>
struct Result
{
    bool        ok = false;
    GhErrorKind kind = GhErrorKind::None;
    std::string error;          // 画面に出す日本語の短い理由（分類できた失敗は案内文。できなければ「GitHub CLI のエラー: 要約」）
    std::string detail;         // gh の stderr の要約（そのまま）
    int         exitCode = 0;   // 失敗時の終了コード（kGitExitCancelled = 中止、kGitExitTimeout = 時間切れ）
    T           value{};
};

struct CallOptions
{
    const std::atomic<bool>*              cancel   = nullptr;
    std::function<void(std::string_view)> onOutput;     // 進捗（ワーカースレッドから呼ばれる）
    std::string                           repo;         // 対象 "owner/repo"。空でなければ gh に -R で必ず渡す
    int                                   readTimeoutMs  = 0;   // >0: 読み取りの上限をこの値以下に絞る（MCP 用。0 は従来どおり）
    int                                   writeTimeoutMs = 0;   // >0: 書き込みの上限（0 は時間制限なし = GUI の従来動作）
};

// ---- 環境・アカウント（3-E）----
bool IsGhAvailable();
Result<std::vector<GhAccount>> AuthStatus(const std::string& workDir);
Result<GhRepo>                 RepoView(const std::string& workDir, const CallOptions& o = {});
// `gh auth switch`。host 既定は github.com
Result<std::string>            AuthSwitch(const std::string& workDir, const std::string& user, const std::string& host = "github.com");
// 別コンソールで `gh auth login --web` を起動して終了まで待つ（トークンはエンジンで扱わない）。
// abortFlag が立つと gh とその子を Job Object ごと止めて kGitExitCancelled で返す。失敗時は終了コードを GitResult に入れる。
GitResult                      LoginInConsole(const std::atomic<bool>& abortFlag);
// 環境変数 GH_TOKEN / GITHUB_TOKEN があればその名前（gh はこれがあるとログインの操作より環境変数を優先する）。無ければ空。
std::string                    AuthTokenEnvName();

// ---- プルリクエスト（3-A）----
enum class PrFilter { Mine, ReviewRequested, All };
enum class MergeMethod { Merge, Squash, Rebase };
struct PrCreateArgs
{
    std::string title, body, base;          // base 空 = 既定ブランチ
    bool        draft = false;
    std::string reviewers;                  // カンマ区切り（空 = なし）
    std::string expectBranch;               // 画面に見せたブランチ。実行の直前に今のブランチと違えば作らない（空 = 確かめない）
};
// PR の宛先（push も作成もしない。フォームの「宛先: owner/repo（base ← head）」用）
struct PrTarget
{
    std::string repo;       // 取り込み先 owner/repo
    std::string base;       // 取り込み先ブランチ
    std::string branch;     // 今のブランチ
    std::string headRepo;   // push 先のリポジトリ
    std::string head;       // gh pr create --head に渡す値（fork なら owner:branch）
    std::string remote;     // push する remote の名前
    bool        fork() const { return !headRepo.empty() && headRepo != repo; }
};
struct PrCreated
{
    std::string url;
    PrTarget    target;
};
Result<PrTarget>          PrResolveTarget(const std::string& workDir, const std::string& base, const CallOptions& o = {});
Result<std::vector<GhPr>> PrList(const std::string& workDir, PrFilter filter, const std::string& state = "open",
                                 int limit = 50, const CallOptions& o = {});
Result<GhPr>              PrView(const std::string& workDir, int number, const CallOptions& o = {});
// 今のブランチを push してから作る。成功時 value = 作った PR の URL と、実際に使った宛先・ブランチ。
Result<PrCreated>         PrCreate(const std::string& workDir, const PrCreateArgs& a, const CallOptions& o = {});
// 今のブランチと base の差のコミット題（古い順）から題と本文の初期値を作る。base 空なら既定ブランチ。
Result<PrDraft>           PrDraftForCurrentBranch(const std::string& workDir, const std::string& base, const CallOptions& o = {});
// `gh pr checkout`。作業ツリーを変えるので、呼び出し側は Play ガード・保存・シーン読み直しの経路（RunGitAsync の treeChange）を通す。
GitResult                 PrCheckout(const std::string& workDir, int number, const std::string& repo, const GitRunOptions& opt);
// ★ --delete-branch は付けない（gh が手元のブランチを切り替える・消すため。作業ツリーが Play ガードなしで変わる）。
Result<std::string>       PrMerge(const std::string& workDir, int number, MergeMethod method, const CallOptions& o = {});
// リモートのブランチを消す（git push <remote> --delete）。repo（head のあるリポジトリ）に対応する remote を探して使う。
Result<std::string>       DeleteRemoteBranch(const std::string& workDir, const std::string& repo, const std::string& branch, const CallOptions& o = {});
// 未コミットの変更（追跡ファイル）があるか
Result<bool>              HasUncommittedChanges(const std::string& workDir, const CallOptions& o = {});
Result<std::string>       PrComment(const std::string& workDir, int number, const std::string& body, const CallOptions& o = {});

// ---- Issue（3-B）----
enum class IssueFilter { Open, Mine, Closed, All };
Result<std::vector<GhIssue>> IssueList(const std::string& workDir, IssueFilter filter, const std::string& label = {},
                                       int limit = 50, const CallOptions& o = {});
Result<GhIssue>              IssueView(const std::string& workDir, int number, const CallOptions& o = {});
Result<std::string>          IssueCreate(const std::string& workDir, const std::string& title, const std::string& body,
                                         const std::string& labels = {}, const CallOptions& o = {});
Result<std::string>          IssueComment(const std::string& workDir, int number, const std::string& body, const CallOptions& o = {});
Result<std::string>          IssueClose(const std::string& workDir, int number, const std::string& comment = {}, const CallOptions& o = {});

// ---- Actions（3-C）----
Result<std::vector<GhRun>> RunList(const std::string& workDir, const std::string& branch = {}, int limit = 20, const CallOptions& o = {});
Result<std::vector<GhJob>> RunJobs(const std::string& workDir, std::int64_t runId, const CallOptions& o = {});
// 失敗したジョブのログの末尾 maxLines 行
Result<std::string>        RunFailedLogTail(const std::string& workDir, std::int64_t runId, int maxLines = 200, const CallOptions& o = {});
Result<std::string>        RunRerun(const std::string& workDir, std::int64_t runId, bool failedOnly, const CallOptions& o = {});

// ---- リリース（3-D）----
Result<std::vector<GhRelease>> ReleaseList(const std::string& workDir, int limit = 30, const CallOptions& o = {});
// 同じタグが既にあるか（リリース・リモートのタグの両方を見る）。value = 既にある理由（空 = 無い）。
Result<std::string>            ReleaseTagConflict(const std::string& workDir, const std::string& tag, const CallOptions& o = {});
// リリースの対象コミット
struct ReleaseTarget
{
    std::string sha, shortSha, subject;
    bool        onRemote = false;    // リモート追跡ブランチに含まれる（git branch -r --contains）
    bool        dirty    = false;    // 未コミットの変更（追跡ファイル）がある
};
Result<ReleaseTarget>          ResolveReleaseTarget(const std::string& workDir, const CallOptions& o = {});
// 既にあるリリース 1 件（無ければ kind = NotFound）。公開の失敗・中止のあとの下書きの残り確認に使う。
Result<GhRelease>              ReleaseView(const std::string& workDir, const std::string& tag, const CallOptions& o = {});
// フォルダ内の全ファイルの一覧（相対パス・サイズ。区切りは '/'）。シンボリックリンク / ジャンクションは辿らず symlink = true の項目として返す。
std::vector<ReleaseFileEntry>  ListFolderFiles(const std::string& dir, const std::atomic<bool>* cancel = nullptr);
// dir を zipPath へ zip にする（tar.exe。SelectReleaseFiles と同じ除外）。value = zip のバイト数。
// literalExcludes = 追加で除外する相対パス（シンボリックリンクなど）。そのままの文字列として扱う。
Result<std::uint64_t>          BuildReleaseZip(const std::string& dir, const std::string& zipPath, const CallOptions& o = {},
                                               const std::vector<std::string>& literalExcludes = {});
// zip の実際の中身（tar -tvf）が plan と一致するか確かめる。一致で ok、違えば error に理由。
Result<std::uint64_t>          VerifyZip(const std::string& zipPath, const ReleasePlan& plan, const CallOptions& o = {});
struct ReleaseCreateArgs
{
    std::string tag, title, notes, target;   // notes 空 = --generate-notes。target 空 = 今のコミットの SHA（リモートに無ければ失敗）
    std::string assetPath;                   // zip（空なら資産なし）
    bool        draft = false, prerelease = false;
};
Result<std::string>            ReleaseCreate(const std::string& workDir, const ReleaseCreateArgs& a, const CallOptions& o = {});

// ---- 共通 ----
// 既定のブラウザで URL を開く（https のみ）。成功したら true。
bool OpenUrl(const std::string& url);

} // namespace dx12e::ghclient
