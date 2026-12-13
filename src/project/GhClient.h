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
    std::string error;          // 画面に出す短い理由（gh の stderr の要約）
    T           value{};
};

struct CallOptions
{
    const std::atomic<bool>*              cancel   = nullptr;
    std::function<void(std::string_view)> onOutput;     // 進捗（ワーカースレッドから呼ばれる）
};

// ---- 環境・アカウント（3-E）----
bool IsGhAvailable();
Result<std::vector<GhAccount>> AuthStatus(const std::string& workDir);
Result<GhRepo>                 RepoView(const std::string& workDir, const CallOptions& o = {});
// `gh auth switch`。host 既定は github.com
Result<std::string>            AuthSwitch(const std::string& workDir, const std::string& user, const std::string& host = "github.com");
// 別コンソールで `gh auth login --web` を起動して終了まで待つ（トークンはエンジンで扱わない）。
GitResult                      LoginInConsole(const std::atomic<bool>& abortFlag);

// ---- プルリクエスト（3-A）----
enum class PrFilter { Mine, ReviewRequested, All };
enum class MergeMethod { Merge, Squash, Rebase };
struct PrCreateArgs
{
    std::string title, body, base;          // base 空 = 既定ブランチ
    bool        draft = false;
    std::string reviewers;                  // カンマ区切り（空 = なし）
};
Result<std::vector<GhPr>> PrList(const std::string& workDir, PrFilter filter, const std::string& state = "open",
                                 int limit = 50, const CallOptions& o = {});
Result<GhPr>              PrView(const std::string& workDir, int number, const CallOptions& o = {});
// 今のブランチを push してから作る。成功時 value = 作った PR の URL。
Result<std::string>       PrCreate(const std::string& workDir, const PrCreateArgs& a, const CallOptions& o = {});
// 今のブランチと base の差のコミット題（古い順）から題と本文の初期値を作る。base 空なら既定ブランチ。
Result<PrDraft>           PrDraftForCurrentBranch(const std::string& workDir, const std::string& base, const CallOptions& o = {});
// `gh pr checkout`。作業ツリーを変えるので、呼び出し側は Play ガード・保存・シーン読み直しの経路（RunGitAsync の treeChange）を通す。
GitResult                 PrCheckout(const std::string& workDir, int number, const GitRunOptions& opt);
Result<std::string>       PrMerge(const std::string& workDir, int number, MergeMethod method, bool deleteBranch, const CallOptions& o = {});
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
// フォルダ内の全ファイルの一覧（相対パス・サイズ。区切りは '/'）。シンボリックリンクは辿らない。
std::vector<ReleaseFileEntry>  ListFolderFiles(const std::string& dir, const std::atomic<bool>* cancel = nullptr);
// dir を zipPath へ zip にする（tar.exe。SelectReleaseFiles と同じ除外）。value = zip のバイト数。
Result<std::uint64_t>          BuildReleaseZip(const std::string& dir, const std::string& zipPath, const CallOptions& o = {});
struct ReleaseCreateArgs
{
    std::string tag, title, notes, target;   // notes 空 = --generate-notes。target 空 = 既定ブランチ
    std::string assetPath;                   // zip（空なら資産なし）
    bool        draft = false, prerelease = false;
};
Result<std::string>            ReleaseCreate(const std::string& workDir, const ReleaseCreateArgs& a, const CallOptions& o = {});

// ---- 共通 ----
// 既定のブラウザで URL を開く（https のみ）。成功したら true。
bool OpenUrl(const std::string& url);

} // namespace dx12e::ghclient
