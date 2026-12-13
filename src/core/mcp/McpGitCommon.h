#pragma once
// ===========================================================================
// MCP の Git / GitHub method 共通の部品（ApplicationMcpGit.cpp と ApplicationMcpGitOps.cpp が include する）
// ---------------------------------------------------------------------------
// ・失敗の分類（M-2）: git / gh の出力から E_DIRTY_TREE / E_NON_FAST_FORWARD / E_LARGE_FILE / E_AUTH / E_NO_REMOTE / E_NOT_REPO /
//   E_GIT_TIMEOUT / E_GIT_BUSY / E_LOCKED / E_GH_NOT_LOGGED_IN / E_GH_OLD を決め、「そのまま撃ち直せる」fix を付ける。
// ・作業ツリーを変える操作の前後の差（changedFiles）の計算（M-3）。
// ★git / gh を起動する関数はワーカー（RunGitAsync）から呼ぶこと。メインスレッドでは呼ばない。
// ===========================================================================
#include "core/ApplicationInternal.h"
#include "core/mcp/McpManifestBuild.h"

#include "project/GhParse.h"
#include "project/GitIntegration.h"
#include "project/GitOps.h"
#include "project/GitParse.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <string>
#include <vector>

namespace dx12e
{
namespace appdetail
{

// ---- エラーの組み立て ----

// 「人に頼む」fix（editor_notify でエディタの右下にトーストを出す）。AI 自身が撃てない復旧（ログイン・初期化）に使う。
inline McpFix GitAskHumanFix(const std::string& message, const std::string& why)
{
    return MakeMcpFix("editor_notify", nlohmann::json{{"message", message}, {"level", "warn"}}, why);
}

inline McpError GitError(const char* name, int code, const std::string& message, const std::string& hint,
                         const std::string& cause, std::vector<McpFix> fix = {}, nlohmann::json details = nullptr)
{
    McpError e(code, message, hint);
    e.name    = name;
    e.cause   = cause;
    e.fix     = std::move(fix);
    e.details = std::move(details);
    return e;
}

inline std::string GitLower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

inline bool GitContains(const std::string& lowerText, const char* needleLower)
{
    return lowerText.find(needleLower) != std::string::npos;
}

// プロジェクトのルート（= git の作業ツリー）。開いていない・git が無い・リポジトリでないときは構造化エラー。
inline std::string RequireRepoRoot(const std::string& rootDir)
{
    if (rootDir.empty())
        throw McpError(McpErr::NotFound, "no project is open",
                       "先にプロジェクトを開くこと（dx12_get_mode でエディタの状態を確認できる）");
    if (!GitIntegration::IsGitAvailable())
        throw McpError(McpErr::Internal, "git command not found",
                       "PATH に git が無い。エディタの Git 窓の「Git をインストール」から入れられる");
    if (!GitIntegration::IsRepo(rootDir))
        throw GitError("E_NOT_REPO", McpErr::NotFound, "project folder is not a git repository: " + rootDir,
                       "エディタの Git 窓で「Git リポジトリを初期化」してから使うこと（人に頼む）",
                       "プロジェクトのフォルダに .git が無い。初期化は人がエディタの Git 窓で行う",
                       {GitAskHumanFix("Git 窓の「Git リポジトリを初期化」を押してください（AI が Git を使えません）", "初期化は人に頼む")});
    return rootDir;
}

// git が失敗したときの原因を分類する。分類できたら out を埋めて true。分類しない失敗（マージの競合など）は false＝結果としてそのまま返す。
// method は fix の撃ち直し先を決めるのに使う。
inline bool ClassifyGitFailure(const GitResult& r, const std::string& method, McpError& out)
{
    using nlohmann::json;
    if (r.ok()) return false;

    if (r.exitCode == kGitExitTimeout)
    {
        out = GitError("E_GIT_TIMEOUT", McpErr::ModeConflict, method + ": git did not finish in time and was stopped",
                       "git_status で状態を確かめてから撃ち直すこと（.git/index.lock が残っていれば人が Git 窓で解除する）",
                       "git の時間制限（ローカル操作は 10 分）を超えたのでプロセスを止めた",
                       {MakeMcpFix("git_status", json::object(), "途中で止まった可能性がある。まず状態を確かめる")});
        return true;
    }
    if (r.exitCode == kGitExitCancelled)
    {
        out = GitError("E_CANCELLED", McpErr::Cancelled, method + ": cancelled",
                       "キャンセルされた。git_status で状態を確かめること", "git_op_cancel か Git 窓のキャンセルで止まった",
                       {MakeMcpFix("git_status", json::object(), "途中で止まっているので状態を確かめる")});
        return true;
    }
    if (r.exitCode == kGitExitLargeFile)
    {
        json files = json::array();
        for (const GitLargeFile& f : r.largeBlocked) files.push_back({{"path", f.path}, {"size", f.size}});
        out = GitError("E_LARGE_FILE", McpErr::ModeConflict, "files of 100 MB or more are not managed by Git LFS",
                       "git_lfs_track で LFS に載せるか、.gitignore に追加してから撃ち直すこと",
                       "GitHub は 100MB を超えるファイルを直接は受け付けない。LFS 対象外のまま commit すると push できなくなる",
                       {MakeMcpFix("git_lfs_track", json{{"renormalize", true}}, "大きいファイルを LFS で管理する（既定の対象拡張子。履歴は書き換えない）"),
                        MakeMcpFix("git_status", json::object(), "details.files の大きいファイルを確認する")},
                       json{{"files", files}});
        return true;
    }
    if (r.exitCode == kGitExitLaunchFailed)
    {
        // 起動に失敗したときは出力が空。出力があるのは、操作の側が「実行前の確認で中止した」理由（例: 復元の前の保存点を作れなかった）
        if (!r.output.empty())
        {
            out = GitError("E_GIT_FAILED", McpErr::Internal, method + ": " + r.output, "output の理由を読むこと（git_status で状態を確かめる）",
                           "操作は実行前の確認で中止された（作業ツリーは変わっていない）",
                           {MakeMcpFix("git_status", json::object(), "状態を確かめる")});
            return true;
        }
        out = McpError(McpErr::Internal, method + ": could not start git", "git が PATH にあるか確認すること");
        return true;
    }

    const std::string t = GitLower(r.output);
    if (GitContains(t, "not a git repository"))
    {
        out = GitError("E_NOT_REPO", McpErr::NotFound, "not a git repository", "エディタの Git 窓で初期化してから使うこと（人に頼む）",
                       "作業ツリーが git リポジトリでない",
                       {GitAskHumanFix("Git 窓の「Git リポジトリを初期化」を押してください", "初期化は人に頼む")});
        return true;
    }
    if (GitContains(t, "index.lock") || GitContains(t, "another git process"))
    {
        out = GitError("E_GIT_BUSY", McpErr::ModeConflict, "another git process is running (index.lock exists)",
                       "別の git が終わるのを待つ。残骸の index.lock は人が Git 窓で解除する",
                       "同じリポジトリを別の git プロセスが使っている、または前の操作の index.lock が残っている",
                       {MakeMcpFix("git_op_status", json::object(), "実行中の操作を確かめる")});
        return true;
    }
    if (GitContains(t, "would be overwritten") || GitContains(t, "commit your changes or stash")
        || GitContains(t, "you have unstaged changes") || GitContains(t, "your local changes"))
    {
        out = GitError("E_DIRTY_TREE", McpErr::ModeConflict, method + ": the working tree has uncommitted changes that would be overwritten",
                       "先に git_stash_push で退避するか git_commit でコミットしてから撃ち直すこと",
                       "未コミットの変更が、この操作で上書きされる",
                       {MakeMcpFix("git_stash_push", json::object(), "変更を退避する（git_stash_apply で戻せる）"),
                        MakeMcpFix("git_commit", json{{"message", "WIP: <変更の要約>"}}, "または message を書き換えてコミットする（git_commit_suggest で案を作れる）")});
        return true;
    }
    if (GitContains(t, "non-fast-forward") || GitContains(t, "fetch first") || GitContains(t, "tip of your current branch is behind")
        || (GitContains(t, "[rejected]") && GitContains(t, "failed to push")))
    {
        out = GitError("E_NON_FAST_FORWARD", McpErr::ModeConflict, method + ": the remote has commits that are not in the local branch",
                       "先に git_pull で取り込んでから撃ち直すこと（force push はしない）",
                       "リモートが先に進んでいる（先行されている）",
                       {MakeMcpFix("git_pull", json::object(), "リモートの変更を取り込む"),
                        MakeMcpFix("git_push", json::object(), "取り込んだ後に撃ち直す")});
        return true;
    }
    if (GitContains(t, "authentication failed") || GitContains(t, "could not read username") || GitContains(t, "permission denied")
        || GitContains(t, "terminal prompts disabled") || GitContains(t, "invalid credentials") || GitContains(t, "http 401")
        || GitContains(t, "remote: invalid username or password") || GitContains(t, "requested url returned error: 403"))
    {
        out = GitError("E_AUTH", McpErr::ModeConflict, method + ": authentication failed",
                       "人に GitHub へのログインを頼むこと（エディタの Git 窓の「GitHub にログイン」）。AI は資格情報を扱わない",
                       "認証できない（未ログイン・権限なし・トークン期限切れ）",
                       {GitAskHumanFix("Git 窓の「GitHub にログイン」を押してください（push / fetch が認証で止まっています）", "ログインは人に頼む")});
        return true;
    }
    if (GitContains(t, "no configured push destination") || GitContains(t, "no such remote") || GitContains(t, "does not appear to be a git repository")
        || GitContains(t, "could not read from remote") || GitContains(t, "no remote repository specified")
        || GitContains(t, "no tracking information") || GitContains(t, "has no upstream"))
    {
        out = GitError("E_NO_REMOTE", McpErr::NotFound, method + ": no usable remote (origin) is configured",
                       "人にリモートの設定を頼むこと（エディタの Git 窓で GitHub リポジトリを作成するか URL を設定する）",
                       "origin が無い、または追跡先（upstream）が決まっていない",
                       {GitAskHumanFix("Git 窓で GitHub リポジトリを作成するか、リモート URL を設定してください", "リモートの設定は人に頼む"),
                        MakeMcpFix("git_status", json::object(), "remoteUrl / upstream を確かめる")});
        return true;
    }
    if (GitContains(t, "large files detected") || GitContains(t, "file size limit") || GitContains(t, "exceeds github's file size limit"))
    {
        out = GitError("E_LARGE_FILE", McpErr::ModeConflict, method + ": GitHub rejected a file of 100 MB or more",
                       "git_lfs_track で LFS に載せてから撃ち直すこと（既にコミット済みなら履歴の書き換えが要る＝人に相談）",
                       "GitHub は 100MB を超えるファイルを受け付けない",
                       {MakeMcpFix("git_lfs_track", json::object(), "LFS を有効にして対象を管理する")});
        return true;
    }
    if (GitContains(t, "is locked by") || GitContains(t, "already locked") || GitContains(t, "locked by"))
    {
        out = GitError("E_LOCKED", McpErr::ModeConflict, method + ": the file is locked by someone else",
                       "他の人のロックは奪わない。git_lfs_locks で持ち主を確かめ、人に解除を頼むこと",
                       "LFS のロックを他の人が持っている",
                       {MakeMcpFix("git_lfs_locks", json::object(), "ロックの一覧と持ち主を確かめる")});
        return true;
    }
    return false;
}

// gh の失敗（GhErrorKind）を分類する。分類できたら true。
inline bool ClassifyGhFailure(int kind, const std::string& error, const std::string& method, McpError& out)
{
    using nlohmann::json;
    using ghparse::GhErrorKind;
    const GhErrorKind k = static_cast<GhErrorKind>(kind);
    switch (k)
    {
    case GhErrorKind::NotLoggedIn:
        out = GitError("E_GH_NOT_LOGGED_IN", McpErr::ModeConflict, method + ": GitHub CLI is not logged in",
                       "人に gh のログインを頼むこと（エディタの Git 窓の「GitHub にログイン」）。AI はトークンを扱わない",
                       error.empty() ? "gh が未ログイン" : error,
                       {GitAskHumanFix("Git 窓の「GitHub にログイン」を押してください（gh が未ログインです）", "ログインは人に頼む"),
                        MakeMcpFix("gh_account", json::object(), "ログイン後に状態を確かめる")});
        return true;
    case GhErrorKind::NotInstalled:
    case GhErrorKind::OldGh:
        out = GitError("E_GH_OLD", McpErr::Unsupported, method + ": GitHub CLI (gh) is missing or too old",
                       "人に gh のインストール / 更新を頼むこと（winget install GitHub.cli / winget upgrade GitHub.cli）",
                       error.empty() ? "gh が無い、または必要な機能が無い古い版" : error,
                       {GitAskHumanFix("GitHub CLI (gh) を入れる / 更新してください（winget install GitHub.cli）", "インストールは人に頼む")});
        return true;
    case GhErrorKind::NotGitHubRepo:
    case GhErrorKind::NoDefaultRepo:
        out = GitError("E_NO_REMOTE", McpErr::NotFound, method + ": the repository has no GitHub remote (or gh has no default repository)",
                       "人にリモートの設定を頼むこと（Git 窓で GitHub リポジトリを作成する）。gh repo set-default が要ることもある",
                       error.empty() ? "GitHub のリモートが無い" : error,
                       {GitAskHumanFix("Git 窓で GitHub リポジトリを作成するか、リモートを設定してください", "リモートの設定は人に頼む"),
                        MakeMcpFix("git_status", json::object(), "remoteUrl を確かめる")});
        return true;
    default:
        return false;
    }
}

// ---- 作業ツリーの前後の差（M-3 changedFiles）----

struct McpTreeSnap
{
    std::string                head;   // HEAD の SHA（取れなければ空）
    std::map<std::string, char> st;    // 変更ファイル（リポジトリ相対）→ 表示用 1 文字
};

inline McpTreeSnap TakeTreeSnap(const std::string& root)
{
    McpTreeSnap s;
    GitRunOptions o;
    o.timeoutMs = 60000;
    o.optionalLocks = false;
    const GitResult h = GitIntegration::RunGitArgs(root, {"rev-parse", "HEAD"}, o);
    if (h.ok())
    {
        s.head = h.out;
        while (!s.head.empty() && (s.head.back() == '\n' || s.head.back() == '\r' || s.head.back() == ' ')) s.head.pop_back();
    }
    const GitStatusResult st = GitIntegration::QueryStatus(root, /*optionalLocks=*/false);
    if (st.ok)
        for (const auto& e : st.snap.entries) s.st[e.path] = e.uiStatus;
    return s;
}

inline nlohmann::json ChangedFilesBetween(const std::string& root, const McpTreeSnap& before, const McpTreeSnap& after)
{
    std::map<std::string, char> ch;
    if (!before.head.empty() && !after.head.empty() && before.head != after.head)
        for (const gitops::NameStatus& n : gitops::DiffNameStatus(root, before.head, after.head)) ch[n.path] = n.status;
    for (const auto& kv : after.st)
    {
        const auto it = before.st.find(kv.first);
        if (it == before.st.end() || it->second != kv.second) ch[kv.first] = kv.second;
    }
    for (const auto& kv : before.st)
        if (after.st.find(kv.first) == after.st.end()) ch.emplace(kv.first, 'M');   // 変更が無くなった（破棄・取り込みで一致した）
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& kv : ch) arr.push_back({{"path", kv.first}, {"status", std::string(1, kv.second)}});
    return arr;
}

inline nlohmann::json NameStatusJson(const std::vector<gitops::NameStatus>& v)
{
    nlohmann::json arr = nlohmann::json::array();
    for (const gitops::NameStatus& n : v) arr.push_back({{"path", n.path}, {"status", std::string(1, n.status)}});
    return arr;
}

// 変わるファイルに、開いているシーン（本体 or 分割保存の .parts）が含まれるか。sceneRel はプロジェクトからの相対（'/' 区切り・空なら false）。
inline bool PathTouchesScene(const std::string& path, std::string sceneRel)
{
    if (sceneRel.empty()) return false;
    std::replace(sceneRel.begin(), sceneRel.end(), '\\', '/');
    auto endsWith = [](const std::string& a, const std::string& b) { return a.size() >= b.size() && a.compare(a.size() - b.size(), b.size(), b) == 0; };
    if (endsWith(path, sceneRel)) return true;
    std::string stem = sceneRel;
    const size_t dot = stem.rfind('.');
    if (dot != std::string::npos) stem.erase(dot);
    return path.find(stem + ".parts/") != std::string::npos;
}

// ---- ワーカーからメインへ「この失敗は構造化エラーで返したい」を渡す（data["_mcpError"]）----
inline void SetTaskError(nlohmann::json& d, const char* name, int code, const std::string& message, const std::string& hint,
                         const std::string& cause = {}, const std::vector<McpFix>& fix = {}, const nlohmann::json& details = nullptr)
{
    nlohmann::json fx = nlohmann::json::array();
    for (const McpFix& f : fix)
    {
        nlohmann::json a = nlohmann::json::parse(f.argsJson, nullptr, false);
        if (a.is_discarded()) a = nlohmann::json::object();
        fx.push_back({{"tool", f.tool}, {"args", a}, {"why", f.why}});
    }
    d["_mcpError"] = {{"name", name}, {"code", code}, {"message", message}, {"hint", hint}, {"cause", cause}, {"fix", fx}, {"details", details}};
}

inline McpError TaskErrorToMcp(const nlohmann::json& e)
{
    McpError err(e.value("code", static_cast<int>(McpErr::Internal)), e.value("message", std::string()), e.value("hint", std::string()));
    err.name  = e.value("name", std::string());
    err.cause = e.value("cause", std::string());
    if (e.contains("fix") && e["fix"].is_array())
        for (const auto& f : e["fix"])
            err.fix.push_back(MakeMcpFix(f.value("tool", std::string()), f.contains("args") ? f["args"] : nlohmann::json::object(), f.value("why", std::string())));
    if (e.contains("details") && !e["details"].is_null()) err.details = e["details"];
    return err;
}

// ghclient::Result<T> を GitResult へ（失敗の分類のために kind を data["_ghKind"] へ残す）。
template <class R>
inline GitResult FromGh(const R& r, nlohmann::json& d)
{
    GitResult g;
    if (r.ok) { g.exitCode = 0; return g; }
    g.exitCode = r.exitCode == 0 ? 1 : r.exitCode;
    g.output   = r.error.empty() ? r.detail : r.error;
    d["_ghKind"] = static_cast<int>(r.kind);
    d["_ghDetail"] = r.detail;
    return g;
}

// Git / GitHub method の McpMeta を作る（カテゴリ git・別名 dx12_<name>）。dry=true は dryRun をハンドラ自身が処理する（native）。
inline McpMeta GitM(const char* name, const char* summary, const char* keywords, McpEffect effect, int timeoutMs,
                    bool deferred, bool dry, std::vector<McpParam> params)
{
    const std::string alias = std::string("dx12_") + name;
    return mcpdata::M(summary, keywords, "git", "", "", effect, "any", timeoutMs, effect == McpEffect::Read, deferred,
                      dry ? "native" : "none", alias.c_str(), std::move(params));
}

// 開いているシーンのプロジェクトからの相対パス（dryRun の sceneWouldReload 用。'/' 区切り）。
inline std::string SceneRelOf(std::string scenePath, std::string root)
{
    std::replace(scenePath.begin(), scenePath.end(), '\\', '/');
    std::replace(root.begin(), root.end(), '\\', '/');
    if (!root.empty() && root.back() != '/') root += '/';
    auto lower = [](std::string v) { for (char& c : v) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c))); return v; };
    if (!root.empty() && lower(scenePath).rfind(lower(root), 0) == 0) scenePath.erase(0, root.size());
    return scenePath;
}

// 一部の method は GitResult の失敗をエラーにしないで「結果」として返す（マージの競合など）。それ以外のために共通の結果の形を作る。
inline void PutResultCore(nlohmann::json& result, const GitResult& r)
{
    result["succeeded"] = r.ok();
    result["exitCode"]  = r.exitCode;
    result["output"]    = r.output;
}

} // namespace appdetail
} // namespace dx12e
