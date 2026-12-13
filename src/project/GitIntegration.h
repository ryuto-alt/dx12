#pragma once

#include "project/GitParse.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace dx12e
{

// プロジェクトフォルダに対する Git / GitHub(gh) 操作のラッパー。
// すべて外部 CLI（git / gh）を CreateProcessW で実行する。認証はユーザーの既存の git/gh 資格情報
// （Credential Manager 等）に委ねる。
//
// ★ここの関数はどれもプロセスを起動して待つ。エディタのメインスレッドから呼ばないこと
//   （ワーカー、または GitStatusService を使う）。ランチャーの Clone だけは既存のワーカーから呼ぶ。

// 子プロセスの実行オプション（GitIntegration::RunArgs へ渡す）。
struct GitRunOptions
{
    int                         timeoutMs = 60000;    // 0 = 無制限（ネットワーク系はキャンセル可能な形で使う）
    const std::atomic<bool>*    cancel    = nullptr;  // true になったらプロセスツリーごと止める
    std::function<void(std::string_view)> onOutput;   // 逐次の出力（進捗表示用）。ワーカースレッドから呼ばれる（呼び出しは直列化される）
    std::string                 stdinData;            // 標準入力へ渡す内容（例: commit -F - のメッセージ）
    bool                        optionalLocks = true; // false で GIT_OPTIONAL_LOCKS=0（監視用の status が index を書き換えない）
    std::vector<std::pair<std::string, std::string>> extraEnv;   // 子プロセスにだけ足す環境変数（名前, 値 の UTF-8）。同名の既存値は置き換える（例: GIT_INDEX_FILE / GIT_SSH_COMMAND）
};

// 100MB 以上 / 50MB 以上のファイル（CommitAll の検査結果）
struct GitLargeFile
{
    std::string   path;    // リポジトリ相対
    std::uint64_t size = 0;
};

struct GitResult
{
    int         exitCode = -1;   // -1 = 起動失敗, -2 = 時間切れ, -3 = キャンセル, -4 = 大きいファイルで中断（CommitAll）
    std::string output;          // stdout + stderr（到着順。UI の出力ログ用）
    std::string out;             // stdout だけ（porcelain の解析用）
    std::string err;             // stderr だけ
    std::vector<GitLargeFile> largeBlocked;   // CommitAll: LFS 対象外で 100MB 以上（あればコミットしない）
    std::vector<GitLargeFile> largeWarned;    // CommitAll: LFS 対象外で 50MB 以上 100MB 未満（警告だけ）
    bool        ok() const { return exitCode == 0; }
};

constexpr int kGitExitLaunchFailed = -1;
constexpr int kGitExitTimeout      = -2;
constexpr int kGitExitCancelled    = -3;
constexpr int kGitExitLargeFile    = -4;

// 変更ファイル1件（git status の1行）。VS の「変更」リスト表示用。
struct GitFileChange
{
    std::string path;     // リポジトリ相対パス（リネームは新名）。区切りは '/'。
    char        status;   // 表示用1文字: 'A'追加/未追跡 'M'変更 'D'削除 'R'リネーム 'U'競合
    bool        staged;   // index に乗っているか（今は表示用。コミットは add -A 一括）
};

// マージ・リベースなどの途中か（git ディレクトリの中の印で判定する。worktree でも効く）
enum class GitRepoState { None, Merging, Rebasing, CherryPicking, Reverting };

// Git LFS の状況
struct LfsInfo
{
    bool                     installed      = false;   // git lfs が使える
    bool                     repoUsesLfs    = false;   // .gitattributes に filter=lfs の行がある
    bool                     hooksInstalled = false;   // git lfs install（filter 設定）が済んでいる
    std::vector<std::string> trackedPatterns;          // LFS で管理しているパターン
};

struct GitStatusResult
{
    bool                          ok = false;
    gitparse::GitStatusSnapshot   snap;
    std::string                   error;   // 失敗時の出力
};

class GitIntegration
{
public:
    // ---- 環境 ----
    static bool IsGitAvailable();
    static bool IsGhAvailable();

    // git / git-lfs が未インストールの環境向け: winget があれば別コンソールで入れて終了を待つ。
    // winget が無ければ公式ダウンロードページをブラウザで開く。abortFlag はシャットダウン時の待機切り上げ用。
    static GitResult InstallGit(const std::atomic<bool>& abortFlag);
    static GitResult InstallGitLfs(const std::atomic<bool>& abortFlag);

    // workDir が git リポジトリ（作業ツリー）か
    static bool IsRepo(const std::string& workDir);

    // ---- プロセス層 ----
    // exe を引数の配列で workDir 実行する（コンソールウィンドウを出さない）。引数は QuoteWindowsArg で 1 本にする。
    static GitResult RunArgs(const std::string& exe, const std::vector<std::string>& args,
                             const std::string& workDir, const GitRunOptions& opt = {});
    static GitResult RunGitArgs(const std::string& workDir, const std::vector<std::string>& args,
                                const GitRunOptions& opt = {})
    { return RunArgs("git", args, workDir, opt); }
    static GitResult RunGhArgs(const std::string& workDir, const std::vector<std::string>& args,
                               const GitRunOptions& opt = {})
    { return RunArgs("gh", args, workDir, opt); }

    // ネットワークに出る操作の既定（時間制限なし。cancel で止める）
    static GitRunOptions NetworkOptions(const std::atomic<bool>* cancel = nullptr,
                                        std::function<void(std::string_view)> onOutput = {});
    // 作業ツリーを書き換える操作（checkout / merge / add -A / commit / stash など）の既定。
    // 大きいツリーでも途中で切れないよう 10 分まで待つ。エディタの窓からは cancel を渡して、時間制限なしで止められるようにする。
    static GitRunOptions TreeChangeOptions(const std::atomic<bool>* cancel = nullptr);

    // 実行ファイルの絶対パス（exe 隣 → PATH の順。カレントフォルダは探さない）。無ければ空。
    // name は "git" / "gh" / "winget" など（拡張子なし）。見つかった結果はキャッシュする。
    static std::string ResolveExecutable(const std::string& name);

    // ---- よく使う操作 ----
    static GitResult Init(const std::string& workDir, bool useLfs = false);   // git init + 既定ブランチ main
    static GitResult AddRemote(const std::string& workDir, const std::string& url);
    // add -A && commit -F -。LFS 対象外で 100MB 以上のファイルがあれば何も追加せず kGitExitLargeFile で返す。
    // skipLargeCheck=true は検査を省く（呼び出し側が対処済みのとき）。
    // 状態を取得できなかったとき（100MB の検査ができないとき）は、コミットを中止して理由を返す。
    static GitResult CommitAll(const std::string& workDir, const std::string& message,
                               bool skipLargeCheck = false,
                               const GitRunOptions& opt = TreeChangeOptions());
    // ステージされた変更が無い（commit しても「変更なし」になる）か
    static bool NothingStaged(const std::string& workDir);
    static GitResult Push(const std::string& workDir, bool setUpstream,
                          const GitRunOptions& opt = NetworkOptions());
    static GitResult Pull(const std::string& workDir, const GitRunOptions& opt = NetworkOptions());
    static GitResult Fetch(const std::string& workDir, const GitRunOptions& opt = NetworkOptions());
    static GitResult Status(const std::string& workDir);                     // git status --short --branch

    // git status --porcelain=v2 --branch -z --untracked-files=all を 1 回だけ起動して解析する
    static GitStatusResult QueryStatus(const std::string& workDir, bool optionalLocks = true,
                                       const std::atomic<bool>* cancel = nullptr);
    static std::vector<GitFileChange> ChangedFiles(const std::string& workDir);
    static std::string CurrentBranch(const std::string& workDir);            // detached / 未コミットは空
    static std::string RemoteUrl(const std::string& workDir);                // origin の URL（無ければ空）

    // ---- リポジトリの状態・マージコンフリクト ----
    // 実際の git ディレクトリ（worktree なら <本体>/.git/worktrees/<名前>）。取れなければ空。作業ツリーごとにキャッシュする。
    static std::string GitDir(const std::string& workDir);
    static GitRepoState GetRepoState(const std::string& workDir);
    // マージ中か（GetRepoState() == Merging）。解消後 commit するまで true のまま。
    static bool IsMergeInProgress(const std::string& workDir);
    static std::vector<std::string> ConflictedFiles(const std::string& workDir);
    static GitResult ResolveOurs(const std::string& workDir, const std::string& path,
                                 const GitRunOptions& opt = TreeChangeOptions());
    static GitResult ResolveTheirs(const std::string& workDir, const std::string& path,
                                   const GitRunOptions& opt = TreeChangeOptions());

    // ---- .git/index.lock ----
    // 時間切れ・キャンセルで git を止めた後に残ることがある。あればそのパス、無ければ空。
    static std::string IndexLockPath(const std::string& workDir);
    // index.lock を 1 ファイルだけ削除する（他の git が動いていないときだけ呼ぶこと）。成功したら true。
    static bool RemoveIndexLock(const std::string& workDir);
    // 共通の git ディレクトリ（worktree でも本体の .git）。GitDir と同じなら同じ値。取れなければ空。
    static std::string GitCommonDir(const std::string& workDir);
    // コンフリクト中のファイルを外部アプリで開く（VSCode があればそれ、無ければ既定アプリ）
    static void OpenConflictFile(const std::string& workDir, const std::string& relPath);

    // gh でリポジトリ作成してプッシュ（gh が必要）。private=true で非公開。
    static GitResult CreateGitHubRepo(const std::string& workDir, const std::string& repoName, bool isPrivate,
                                      const GitRunOptions& opt = NetworkOptions());

    // ---- GitHub ログイン（gh CLI） ----
    // gh の認証ユーザー名（未ログイン/未インストールなら空）。毎回 gh を起動する。
    static std::string GitHubUser();
    // 10 分（maxAgeSec）キャッシュした GitHubUser。MCP の git_status など、頻繁に呼ぶ所はこちら。
    static std::string GitHubUserCached(int maxAgeSec = 600);
    // 待たない版（メインスレッド用）。キャッシュがあれば（古くても）それを返し、無い・古いときは別スレッドで取り直す。未取得なら空。
    static std::string GitHubUserPeek(int maxAgeSec = 600);
    static void InvalidateGitHubUserCache();
    // 別コンソールで `gh auth login --web` を起動し、子プロセスの終了を待つ。
    // abortFlag が立ったら待機だけ切り上げる。成功したら output にログインユーザー名を入れて返す。
    static GitResult LoginAndWait(const std::atomic<bool>& abortFlag);

    // ---- クローン ----
    // url を destParentDir の直下に repo 名で clone する。outRepoDir に作業ツリーを返す。
    static GitResult Clone(const std::string& url, const std::string& destParentDir,
                           std::string& outRepoDir, const GitRunOptions& opt = NetworkOptions());
    static std::string RepoNameFromUrl(const std::string& url) { return gitparse::RepoNameFromUrl(url); }
    static std::string ToWebUrl(const std::string& remoteUrl)  { return gitparse::ToWebUrl(remoteUrl); }

    // ---- ブランチ ----
    // ローカルとリモート（origin）のブランチ名（重複なし）。どちらにあるかは ListBranchRefs で分かる。
    static std::vector<std::string> ListBranches(const std::string& workDir);
    static std::vector<gitparse::GitBranchRef> ListBranchRefs(const std::string& workDir);
    // マージ・件数の計算に渡す名前（リモートにしか無いブランチは "origin/名前"）。
    static std::string ResolveMergeRef(const std::string& workDir, const std::string& name);
    static GitResult CheckoutBranch(const std::string& workDir, const std::string& name,
                                    const GitRunOptions& opt = TreeChangeOptions());
    static GitResult CreateBranch(const std::string& workDir, const std::string& name,
                                  const GitRunOptions& opt = TreeChangeOptions());
    static GitResult RenameBranch(const std::string& workDir, const std::string& oldName, const std::string& newName);
    // force=false は -d（未マージなら git が拒否する＝安全側）、true は -D（強制）。
    static GitResult DeleteBranch(const std::string& workDir, const std::string& name, bool force);

    // ---- マージ ----
    // name を「今いるブランチ」へ取り込む。コンフリクトで止まった場合も ok()==false で返る。
    // name がリモートにしか無いブランチなら origin/name を取り込む。
    static GitResult Merge(const std::string& workDir, const std::string& name, bool noFastForward,
                           const GitRunOptions& opt = TreeChangeOptions());
    static GitResult AbortMerge(const std::string& workDir, const GitRunOptions& opt = TreeChangeOptions());
    // target を今いるブランチへ取り込むと何コミット入るか。取得できなければ -1。
    static int CommitsToMerge(const std::string& workDir, const std::string& target);

    static bool IsValidBranchName(const std::string& name) { return gitparse::IsValidBranchName(name); }

    // ---- .gitignore / Git LFS ----
    // 標準的な .gitignore を書き出す（既存なら足りない行だけ追記）
    static void WriteGitignore(const std::string& workDir);
    // .gitignore に行を足す（既に同じ行があれば何もしない）。成功したら true。
    static bool AppendGitignoreLines(const std::string& workDir, const std::vector<std::string>& lines);
    // git lfs が使えるか（1 回起動する）
    static bool IsLfsAvailable();
    static LfsInfo GetLfsInfo(const std::string& workDir);
    // `git lfs install --local` + .gitattributes へ patterns を追記。renormalize=true なら作業ツリーを
    // `add --renormalize .` で LFS に載せ直す（履歴は書き換えない）。patterns が空なら既定の対象。
    // opt: 取り消し・時間制限・進捗（既定は従来どおり。renormalize の add は時間制限 10 分）
    static GitResult EnableLfs(const std::string& workDir, const std::vector<std::string>& patterns,
                               bool renormalize, const GitRunOptions& opt = GitRunOptions{});
    // 追加・変更されるファイルのうち LFS 対象外で warnBytes 以上のものを返す（block / warn に分けて）
    // filter=lfs が付いていても、git の LFS フィルタが設定されていない（git lfs install 前）ときは
    // LFS で管理されているとは見なさない（ポインタにならず、実体がそのままコミットされるため）。
    // そのとき lfsFilterMissing が true になる。
    static void FindLargeFiles(const std::string& workDir, const gitparse::GitStatusSnapshot& snap,
                               std::vector<GitLargeFile>& blocked, std::vector<GitLargeFile>& warned,
                               bool* lfsFilterMissing = nullptr);
    // git の LFS フィルタ（filter.lfs.clean / process）が設定されているか
    static bool LfsFilterConfigured(const std::string& workDir);
    // git lfs が使えるかの結果を捨てる（インストール直後に呼ぶ。IsLfsAvailable は 1 回だけ実行して覚える）
    static void InvalidateLfsCache();

    // コミット用の author 情報（user.name / user.email）が解決できなければ、このリポジトリのローカル設定に既定値を書く。
    static void EnsureIdentity(const std::string& workDir);
};

} // namespace dx12e
