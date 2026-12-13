#pragma once

// GitHub CLI (gh) の出力の解析と、画面の外で決められる純ロジック（プロセスを起動しない・Win32 に依存しない）。
// 単体テストは tests/gh_parse_test.cpp。gh の呼び出し本体は GhClient.{h,cpp}、窓は editor/panels/GitHubPanel.{h,cpp}。
//
// gh の出力は必ず `--json` で受け取り、ここで解析する（人向けの表示は解析しない）。
// 壊れた JSON・空の出力・型の違う項目でも落ちない（解析できなければ false と理由を返す）。

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace dx12e::ghparse
{

// ---- チェック（CI）----
enum class CheckState { None, Pending, Success, Failure, Neutral };

struct GhCheck
{
    std::string name;        // ジョブ名 / コンテキスト名
    std::string workflow;    // ワークフロー名（CheckRun のみ）
    std::string status;      // COMPLETED / IN_PROGRESS / QUEUED（StatusContext は state）
    std::string conclusion;  // SUCCESS / FAILURE ...（未完了は空）
    std::string url;
    CheckState  state = CheckState::None;
};

struct GhChecksSummary
{
    int success = 0, failure = 0, pending = 0, neutral = 0;
    CheckState overall = CheckState::None;   // 1 件でも失敗 → Failure / 未完了 → Pending / 全部成功 → Success / 0 件 → None
};

CheckState ClassifyCheck(std::string_view status, std::string_view conclusion);
GhChecksSummary SummarizeChecks(const std::vector<GhCheck>& checks);

// ---- プルリクエスト ----
struct GhReview
{
    std::string author, state, body, submittedAt;   // state: APPROVED / CHANGES_REQUESTED / COMMENTED / DISMISSED
};
struct GhComment
{
    std::string author, body, createdAt;
};
struct GhPrFile
{
    std::string path;
    int additions = 0, deletions = 0;
};

struct GhPr
{
    int         number = 0;
    std::string title, body, author, headRef, baseRef, state, reviewDecision, updatedAt, url;
    std::string mergeable, mergeStateStatus;     // 詳細のみ
    bool        isDraft = false;
    bool        isCrossRepository = false;       // head が fork のブランチ
    int         additions = 0, deletions = 0;    // 詳細のみ
    std::vector<GhCheck>   checks;
    GhChecksSummary        ci;
    std::vector<GhReview>  reviews;
    std::vector<GhComment> comments;
    std::vector<GhPrFile>  files;
    std::vector<std::string> reviewRequests;     // 詳細のみ
};

// 一覧（--json number,title,author,headRefName,baseRefName,isDraft,reviewDecision,statusCheckRollup,updatedAt,url,state）
bool ParsePrList(std::string_view json, std::vector<GhPr>& out, std::string* err = nullptr);
// 詳細（上に加えて body,reviews,comments,files,additions,deletions,mergeable,mergeStateStatus）
bool ParsePrView(std::string_view json, GhPr& out, std::string* err = nullptr);

// ---- Issue ----
struct GhIssue
{
    int         number = 0;
    std::string title, body, author, state, updatedAt, url;
    std::vector<std::string> labels, assignees;
    int         commentCount = 0;
    std::vector<GhComment> comments;             // 詳細のみ
};
bool ParseIssueList(std::string_view json, std::vector<GhIssue>& out, std::string* err = nullptr);
bool ParseIssueView(std::string_view json, GhIssue& out, std::string* err = nullptr);

// ---- Actions ----
struct GhRun
{
    std::int64_t databaseId = 0;
    std::string  title, workflow, status, conclusion, branch, sha, event, createdAt, startedAt, updatedAt, url;
    int          attempt = 1;
    CheckState   state = CheckState::None;        // status/conclusion から
};
bool ParseRunList(std::string_view json, std::vector<GhRun>& out, std::string* err = nullptr);

struct GhJob
{
    std::int64_t databaseId = 0;
    std::string  name, status, conclusion, url;
    CheckState   state = CheckState::None;
};
// gh run view <id> --json jobs
bool ParseRunJobs(std::string_view json, std::vector<GhJob>& out, std::string* err = nullptr);

// ---- リリース ----
struct GhRelease
{
    std::string tagName, name, publishedAt, createdAt, url;
    bool isDraft = false, isPrerelease = false, isLatest = false;
};
bool ParseReleaseList(std::string_view json, std::vector<GhRelease>& out, std::string* err = nullptr);
// gh release view <tag> --json tagName,name,isDraft,isPrerelease,url（1 件）
bool ParseReleaseView(std::string_view json, GhRelease& out, std::string* err = nullptr);

// ---- アカウントとリポジトリ ----
struct GhAccount
{
    std::string host, login, scopes, gitProtocol, state;   // state: success / error
    bool        active = false;
};
// gh auth status --json hosts
bool ParseAuthStatus(std::string_view json, std::vector<GhAccount>& out, std::string* err = nullptr);

struct GhRepo
{
    std::string nameWithOwner, description, defaultBranch, url, homepageUrl, visibility;
    bool        isPrivate = false;
};
bool ParseRepoView(std::string_view json, GhRepo& out, std::string* err = nullptr);

// ---- gh の失敗の分類（画面に出す理由と導線を決める）----
enum class GhErrorKind
{
    None,
    NotInstalled,      // gh が無い
    NotLoggedIn,       // ログインしていない
    NotGitHubRepo,     // リモートが GitHub ではない / リモートが無い
    Network,           // 通信できない
    NotFound,          // 対象（PR・Issue・リリースなど）が無い
    OldGh,             // gh が古い（unknown flag / unknown field）
    NoDefaultRepo,     // gh の既定のリポジトリが決まっていない（gh repo set-default）
    Other,
};
// exitCode は GitResult と同じ（-1 = 起動失敗）。text は stderr（無ければ出力全体）。
GhErrorKind ClassifyGhError(int exitCode, std::string_view text);
const char* GhErrorHint(GhErrorKind kind);      // 窓に出す短い標準語の説明

// ---- 表示の補助 ----
// ISO 8601（UTC の Z 付き "2026-11-29T21:02:51Z"）→ 1970 年からの秒。解析できなければ -1。
std::int64_t ParseIso8601Utc(std::string_view s);
// 所要時間の表示（"3分12秒" / "45秒" / "1時間5分"）。負・不明は "-"。
std::string FormatDuration(std::int64_t seconds);
// 「何分前」の表示。now/then は UNIX 秒。
std::string FormatAgo(std::int64_t nowSec, std::int64_t thenSec);
// 実行の所要時間（started → updated）。未完了なら now まで。
std::int64_t RunDurationSec(const GhRun& r, std::int64_t nowSec);
const char* ReviewDecisionLabel(std::string_view decision);   // APPROVED → "承認済み" など。空は ""
const char* ReviewStateLabel(std::string_view state);         // レビュー 1 件の状態（APPROVED / CHANGES_REQUESTED / COMMENTED / DISMISSED / PENDING）
// 書き込み・読み取りの gh に付ける -R <owner/repo>。repo が空なら args のまま。
std::vector<std::string> WithRepoArg(std::vector<std::string> args, std::string_view repo);
// ---- リポジトリと remote ----
struct GitRemote { std::string name, url; };
std::vector<GitRemote> ParseRemoteV(std::string_view gitRemoteV);          // git remote -v の出力（push 側の URL を優先）
std::string RepoFromRemoteUrl(std::string_view url);                       // "owner/repo"（GitHub 以外は空）
// nameWithOwner（大文字小文字は区別しない）に対応する remote 名。無ければ空。
std::string FindRemoteForRepo(const std::vector<GitRemote>& remotes, std::string_view nameWithOwner);
// gh pr create --head に渡す値。head が base と同じリポジトリならブランチ名、fork なら "owner:branch"。
std::string BuildHeadArg(std::string_view baseRepo, std::string_view headRepo, std::string_view branch);
// 現在のコミットがリモート追跡ブランチに含まれるか（git branch -r --contains の出力が空でないか）
bool IsCommitOnRemote(std::string_view branchContainsOutput);
const char* PrStateLabel(const GhPr& pr);                    // 下書き / オープン / マージ済み / クローズ
// ログの末尾 maxLines 行だけを返す（UTF-8 の途中で切らない）。ANSI のエスケープは取り除く。
std::string TailLog(std::string_view log, int maxLines);

// ---- 作成の下書き ----
// プルリクエストの題と本文の初期値（コミットの題の一覧から作る。subjects は古い順）。
struct PrDraft { std::string title, body; };
PrDraft BuildPrDraft(std::string_view branch, const std::vector<std::string>& subjects, int maxItems = 30);

// ---- 不具合の報告 ----
struct BugReportEnv
{
    std::string engineVersion, gpu, os, sceneName;
};
std::string BuildBugReportBody(const BugReportEnv& env);
// URL に入れる文字列（UTF-8）のパーセントエンコード（RFC 3986 の非予約文字以外）。
std::string PercentEncode(std::string_view s);
// <repoWebUrl>/issues/new?title=&body=&labels=。URL が maxLen を超えるときは本文を UTF-8 の境界で切って注記を付ける。
std::string BuildNewIssueUrl(std::string_view repoWebUrl, std::string_view title, std::string_view body,
                             std::string_view labels = {}, size_t maxLen = 7000);
// ブラウザへ渡してよい URL か（https のみ。空白・制御文字を含まない）
bool IsSafeWebUrl(std::string_view url);

// ---- リリース ----
struct ReleaseFileEntry
{
    std::string   relPath;     // 出力フォルダ相対（区切りは / か \）
    std::uint64_t size = 0;
    bool          symlink = false;   // シンボリックリンク / ジャンクション（zip には入れない）
};
struct ReleaseExcluded
{
    std::string relPath;
    std::string reason;        // 画面に出す理由（秘密情報らしいものは「秘密情報らしい（パターン）」）
    bool        secret = false;
};
struct ReleasePlan
{
    std::vector<std::string>   included;      // zip に入れるもの（relPath）
    std::vector<std::uint64_t> includedSizes; // included と同じ順のサイズ
    std::vector<std::string>   excluded;      // 除外したもの
    std::vector<ReleaseExcluded> excludedDetail;   // excluded と同じ順で理由つき
    std::vector<std::string>   tooLarge;      // 1 ファイルが GitHub の上限（2GB 未満）を超えるもの
    std::uint64_t              totalBytes = 0;   // included の合計（圧縮前）
};
// 秘密情報らしいパスか（フォルダ名も含め、どれかの要素が .env* / *.pem / *.key / *.pfx / *.p12 / id_rsa* / id_ed25519* /
// *token* / *secret* / *credential* / .npmrc / .netrc に合えば該当。大文字小文字は区別しない）。該当しなければ空、
// 該当すれば理由（「秘密情報らしい（<パターン>）」）。tar の除外（ReleaseExcludePatterns）と同じ表。
std::string SecretReason(std::string_view relPath);
// 出力フォルダがプロジェクトのルートそのもの、またはその親（祖先）か（ソースや .git を含み得るので警告する）
bool IsRootOrAncestor(std::string_view folder, std::string_view projectRoot);
// tar -tvf の出力 1 件
struct TarEntry { std::string name; std::uint64_t size = 0; bool isDir = false; };
std::vector<TarEntry> ParseTarVerbose(std::string_view text);
// zip の中身（tar -tvf）が plan と一致するか。一致なら空、違えば理由。名前は ASCII のものだけ個別に突き合わせ
// （tar の出力は日本語名がコードページ依存）、全体はファイル数と合計サイズで比べる。秘密情報らしい名前が入っていても不一致。
std::string CompareZipWithPlan(const std::vector<TarEntry>& entries, const ReleasePlan& plan);
// zip に入れるファイルを選ぶ。デバッグ情報（.pdb/.ilk/.exp/.obj/.lib の中間物）・ログ・.git・OS の雑ファイルを除く。
// extraExcludeExt: 追加で除く拡張子（".pdb" の形。小文字）。
ReleasePlan SelectReleaseFiles(const std::vector<ReleaseFileEntry>& files, const std::vector<std::string>& extraExcludeExt = {});
// tar の --exclude に渡す同じ規則のパターン（SelectReleaseFiles と同じ表から作る。ファイル一覧を tar へ渡すと日本語名が文字化けし得るため、除外で絞る）。
std::vector<std::string> ReleaseExcludePatterns(const std::vector<std::string>& extraExcludeExt = {});
constexpr std::uint64_t kGhAssetLimitBytes = 2ull * 1024 * 1024 * 1024;   // 1 ファイル 2GB 未満

enum class TagCheck { Ok, Empty, BadChars, BadForm };
TagCheck ValidateTag(std::string_view tag);
// プロジェクトの版（"1.2.3" / "v1.2.3"）から提案する。existing に同じものがあれば末尾の数字を上げる。
std::string SuggestTag(std::string_view projectVersion, const std::vector<std::string>& existingTags);
// zip のファイル名（"<プロジェクト名>-<タグ>-win64.zip"。使えない文字は _）
std::string ReleaseZipName(std::string_view projectName, std::string_view tag);

} // namespace dx12e::ghparse
