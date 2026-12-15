// ===========================================================================
// MCP: Git / GitHub の追加 method（M-1）。人が Git 窓・GitHub 窓・Git チーム窓でできることを AI にも開ける。
// ---------------------------------------------------------------------------
// ★操作の本体は src/project/（GitOps / GhClient / GitCheckpoint / GitLfsLocks / CommitSuggest / ConflictForecast / SceneDiff）にあり、
//   ここは「引数を検査して、ワーカー（McpGitStart = RunGitAsync）へ渡し、結果を JSON にする」だけの薄い層。
//   エディタの窓と同じ関数を呼ぶので、UI からやったのと結果が食い違わない。
// ★git / gh を起動する処理はすべてワーカー側。メインスレッドで同期実行するのは、軽いローカルの読み取り
//   （git_log / git_stash_list / git_checkpoint_list / git_lfs_status）だけ。
// ★GitHub への書き込み（gh_pr_create / gh_pr_merge / gh_pr_comment / gh_issue_* の書き込み / gh_run_rerun / gh_release_create）は
//   guarded（confirm_token が要る）。
// ===========================================================================
#include "core/ApplicationInternal.h"
#include "core/mcp/McpRegistrar.h"
#include "core/sub/ProjectState.h"
#include "core/mcp/McpGitCommon.h"
#include "core/sub/McpJobState.h"
#include "editor/EditorContext.h"

#include "project/CommitSuggest.h"
#include "project/ConflictForecast.h"
#include "project/GhClient.h"
#include "project/GitCheckpoint.h"
#include "project/GitLfsLocks.h"
#include "project/GitOps.h"
#include "project/SceneDiff.h"
#include "scene/SceneFormatV2.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <map>
#include <mutex>

namespace dx12e
{
using namespace appdetail;
using namespace mcpdata;

namespace
{
using json = nlohmann::json;
namespace fs = std::filesystem;

McpParam PS(const char* n, const char* desc, bool req = false) { return P(n, "string", req, nullptr, nullptr, nullptr, nullptr, desc); }
McpParam PB(const char* n, const char* desc) { return P(n, "bool", false, nullptr, nullptr, nullptr, nullptr, desc); }
McpParam PI(const char* n, const char* desc, const char* mn, const char* mx, const char* def, bool req = false)
{
    return P(n, "int", req, nullptr, mn, mx, def, desc);
}
McpParam PA(const char* n, const char* desc) { return P(n, "any", false, nullptr, nullptr, nullptr, nullptr, desc); }
McpParam PE(const char* n, const char* values, const char* def, const char* desc) { return P(n, "enum", false, values, nullptr, nullptr, def, desc); }

McpParam kDry()  { return PB("dryRun", "true: 実行せず、何が変わるか（wouldChange / sceneWouldReload）だけ返す。確認（confirm_token）は要らない"); }
McpParam kBg()   { return PB("background", "true: 待たずに {started, opId} を返す。進み具合と結果は git_op_status、止めるのは git_op_cancel"); }

GitResult Done(bool ok = true, const std::string& out = {})
{
    GitResult r;
    r.exitCode = ok ? 0 : 1;
    r.output   = out;
    return r;
}

// リポジトリ相対のパスとして安全か（絶対パス・.. ・ドライブ指定は断る）
bool SafeRel(const std::string& p)
{
    if (p.empty() || p.size() > 1024) return false;
    if (p[0] == '/' || p[0] == '\\' || p.find(':') != std::string::npos) return false;
    std::string s = p;
    std::replace(s.begin(), s.end(), '\\', '/');
    size_t pos = 0;
    while (pos <= s.size())
    {
        const size_t e = s.find('/', pos);
        const std::string seg = s.substr(pos, e == std::string::npos ? std::string::npos : e - pos);
        if (seg == "..") return false;
        if (e == std::string::npos) break;
        pos = e + 1;
    }
    return true;
}

// リリースに添付するフォルダ（assetDir）の検査。許可するのは「プロジェクトの中のフォルダ（プロジェクト自体は不可）」か
// 「ビルド設定の出力先の中」だけ。それ以外（任意の場所・ドライブ直下・ホームなど）は断る。正規化したパスを返す。
std::string RequireReleaseAssetDir(const std::string& assetDir, const std::string& projectRoot, const std::string& buildOutDir)
{
    auto fail = [&](const std::string& why) {
        McpError e(McpErr::InvalidParam, "assetDir is not allowed: " + assetDir + " (" + why + ")",
                   "assetDir はプロジェクトの中のフォルダか、ビルドの出力先の中のフォルダだけ。ビルドしてから、その出力フォルダを渡す");
        e.name = "E_INVALID_PARAM";
        throw e;
    };
    std::error_code ec;
    const fs::path p = fs::weakly_canonical(fs::path(PathResolver::Utf8ToWide(assetDir)), ec);
    if (ec || p.empty() || !p.is_absolute()) fail("絶対パスで渡す");
    if (!fs::is_directory(p, ec)) fail("フォルダが見つからない");
    auto lowerGeneric = [](const fs::path& x) {
        std::wstring s = x.generic_wstring();
        for (wchar_t& c : s) c = static_cast<wchar_t>(std::towlower(c));
        while (s.size() > 1 && s.back() == L'/') s.pop_back();
        return s;
    };
    const std::wstring target = lowerGeneric(p);
    auto strictlyInside = [&](const std::string& baseUtf8) {
        if (baseUtf8.empty()) return false;
        std::error_code e2;
        const fs::path b = fs::weakly_canonical(fs::path(PathResolver::Utf8ToWide(baseUtf8)), e2);
        if (e2 || b.empty()) return false;
        const std::wstring base = lowerGeneric(b);
        return target.size() > base.size() + 1 && target.compare(0, base.size(), base) == 0 && target[base.size()] == L'/';
    };
    if (!strictlyInside(projectRoot) && !strictlyInside(buildOutDir)) fail("プロジェクトの外、またはビルドの出力先の外");
    return PathResolver::WideToUtf8(p.wstring());
}

std::string NormRel(std::string p)
{
    std::replace(p.begin(), p.end(), '\\', '/');
    return p;
}

// 文字列か文字列の配列を読む。空なら空の配列。
std::vector<std::string> StrList(const json& params, const char* key, bool allowComma = false)
{
    std::vector<std::string> out;
    auto it = params.find(key);
    if (it == params.end() || it->is_null()) return out;
    auto add = [&](const std::string& s)
    {
        if (s.empty()) return;
        out.push_back(s);
    };
    if (it->is_string())
    {
        const std::string s = it->get<std::string>();
        if (allowComma)
        {
            size_t pos = 0;
            while (pos <= s.size())
            {
                const size_t c = s.find(',', pos);
                add(s.substr(pos, c == std::string::npos ? std::string::npos : c - pos));
                if (c == std::string::npos) break;
                pos = c + 1;
            }
        }
        else add(s);
    }
    else if (it->is_array())
    {
        for (const auto& v : *it)
            if (v.is_string()) add(v.get<std::string>());
    }
    else
        throw McpError(McpErr::InvalidParam, std::string(key) + " must be a string or an array of strings", std::string(key) + " は文字列、または文字列の配列で渡す");
    return out;
}

std::vector<std::string> RelPaths(const json& params, const char* key)
{
    std::vector<std::string> v = StrList(params, key);
    for (std::string& p : v)
    {
        if (!SafeRel(p))
            throw McpError(McpErr::InvalidParam, std::string(key) + ": not a project-relative path: " + p,
                           "プロジェクトのフォルダからの相対パスで渡す（絶対パス・.. は使えない）。パスは git_status の changedFiles にある");
        p = NormRel(p);
    }
    return v;
}

std::string RequireStr(const json& params, const char* key)
{
    const std::string s = params.value(key, std::string());
    if (s.empty())
    {
        McpError e(McpErr::InvalidParam, std::string("missing param '") + key + "'", std::string("'") + key + "' を渡す");
        e.name = "E_MISSING_PARAM";
        throw e;
    }
    return s;
}

void RequireSha(const std::string& sha)
{
    bool ok = sha.size() >= 4 && sha.size() <= 64;
    for (char c : sha) if (!std::isxdigit(static_cast<unsigned char>(c))) ok = false;
    if (!ok)
        throw McpError(McpErr::InvalidParam, "not a commit id: " + sha, "16 進数のコミット id（git_log の hash）を渡す");
}

int RequireNumber(const json& params, const char* key)
{
    const int n = params.value(key, 0);
    if (n <= 0)
    {
        McpError e(McpErr::InvalidParam, std::string("missing or invalid '") + key + "'", std::string("'") + key + "' に正の整数を渡す（gh_*_list の number）");
        e.name = "E_MISSING_PARAM";
        throw e;
    }
    return n;
}

// gh の呼び出しの上限（エンジン側。TS 側のタイムアウト 120 秒 / 180 秒より短くする）
constexpr int kGhReadTimeoutMs  = 100000;
constexpr int kGhWriteTimeoutMs = 160000;

// 対象リポジトリを決めない形（gh_account が自分で RepoView を呼ぶ用）
ghclient::CallOptions CoBase(const GitRunOptions& opt)
{
    ghclient::CallOptions co;
    co.cancel         = opt.cancel;
    co.onOutput       = opt.onOutput;
    co.readTimeoutMs  = kGhReadTimeoutMs;
    co.writeTimeoutMs = kGhWriteTimeoutMs;
    return co;
}

// プロジェクトの remote から対象 "owner/repo" を決める（GUI の GitHubPanel と同じ gh repo view）。
// 決められなければ構造化エラー（E_NO_REMOTE。未ログイン・gh 不在はそれぞれのコード）を投げる。ワーカーから呼ぶ。
std::string ResolveGhRepo(const std::string& root, const ghclient::CallOptions& base)
{
    static std::mutex mu;
    static std::map<std::string, std::pair<std::string, std::chrono::steady_clock::time_point>> cache;
    const auto now = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> lk(mu);
        const auto it = cache.find(root);
        if (it != cache.end() && now - it->second.second < std::chrono::seconds(60)) return it->second.first;
    }
    const auto rv = ghclient::RepoView(root, base);
    if (rv.ok && !rv.value.nameWithOwner.empty())
    {
        std::lock_guard<std::mutex> lk(mu);
        cache[root] = {rv.value.nameWithOwner, now};
        return rv.value.nameWithOwner;
    }
    McpError e(McpErr::NotFound, "gh");
    using K = ghparse::GhErrorKind;
    const bool passThrough = rv.kind == K::NotLoggedIn || rv.kind == K::NotInstalled || rv.kind == K::OldGh || rv.kind == K::Network;
    if (!(passThrough && ClassifyGhFailure(static_cast<int>(rv.kind), rv.error, "gh", e)))
        ClassifyGhFailure(static_cast<int>(K::NotGitHubRepo), rv.error, "gh", e);   // 決められない = E_NO_REMOTE
    throw e;
}

// 対象リポジトリを remote から解決して -R に固定した呼び出し設定。以後のすべての gh_* はこれを使う。
ghclient::CallOptions Co(const std::string& root, const GitRunOptions& opt)
{
    ghclient::CallOptions co = CoBase(opt);
    co.repo = ResolveGhRepo(root, co);
    return co;
}

std::string TruncLines(const std::string& s, int maxLines, bool* truncated = nullptr)
{
    int n = 0;
    size_t pos = 0;
    while (pos < s.size())
    {
        const size_t e = s.find('\n', pos);
        if (++n >= maxLines) { if (truncated) *truncated = (e != std::string::npos && e + 1 < s.size()); return s.substr(0, e == std::string::npos ? s.size() : e); }
        if (e == std::string::npos) break;
        pos = e + 1;
    }
    if (truncated) *truncated = false;
    return s;
}

std::string Clip(const std::string& s, size_t n) { return s.size() <= n ? s : s.substr(0, n) + "..."; }

const char* CheckName(ghparse::CheckState c)
{
    switch (c)
    {
    case ghparse::CheckState::Pending: return "pending";
    case ghparse::CheckState::Success: return "success";
    case ghparse::CheckState::Failure: return "failure";
    case ghparse::CheckState::Neutral: return "neutral";
    default: return "none";
    }
}

json PrJson(const ghparse::GhPr& p, bool detail)
{
    json j = {{"number", p.number}, {"title", p.title}, {"author", p.author}, {"state", p.state}, {"isDraft", p.isDraft},
              {"head", p.headRef}, {"base", p.baseRef}, {"reviewDecision", p.reviewDecision}, {"updatedAt", p.updatedAt}, {"url", p.url},
              {"ci", {{"overall", CheckName(p.ci.overall)}, {"success", p.ci.success}, {"failure", p.ci.failure}, {"pending", p.ci.pending}}}};
    if (!detail) return j;
    j["body"] = Clip(p.body, 4000);
    j["mergeable"] = p.mergeable;
    j["mergeStateStatus"] = p.mergeStateStatus;
    j["additions"] = p.additions;
    j["deletions"] = p.deletions;
    j["isCrossRepository"] = p.isCrossRepository;
    json files = json::array();
    for (size_t i = 0; i < p.files.size() && i < 100; ++i)
        files.push_back({{"path", p.files[i].path}, {"additions", p.files[i].additions}, {"deletions", p.files[i].deletions}});
    j["files"] = files;
    j["filesTotal"] = p.files.size();
    json checks = json::array();
    for (const auto& c : p.checks)
        checks.push_back({{"name", c.name}, {"workflow", c.workflow}, {"status", c.status}, {"conclusion", c.conclusion}, {"state", CheckName(c.state)}, {"url", c.url}});
    j["checks"] = checks;
    json reviews = json::array();
    for (const auto& r : p.reviews) reviews.push_back({{"author", r.author}, {"state", r.state}, {"body", Clip(r.body, 500)}});
    j["reviews"] = reviews;
    json comments = json::array();
    const size_t from = p.comments.size() > 20 ? p.comments.size() - 20 : 0;
    for (size_t i = from; i < p.comments.size(); ++i)
        comments.push_back({{"author", p.comments[i].author}, {"body", Clip(p.comments[i].body, 500)}, {"createdAt", p.comments[i].createdAt}});
    j["comments"] = comments;
    j["reviewRequests"] = p.reviewRequests;
    return j;
}

json IssueJson(const ghparse::GhIssue& i)
{
    return {{"number", i.number}, {"title", i.title}, {"author", i.author}, {"state", i.state}, {"labels", i.labels},
            {"assignees", i.assignees}, {"commentCount", i.commentCount}, {"updatedAt", i.updatedAt}, {"url", i.url}};
}

json RunJson(const ghparse::GhRun& r)
{
    return {{"runId", r.databaseId}, {"title", r.title}, {"workflow", r.workflow}, {"status", r.status}, {"conclusion", r.conclusion},
            {"state", CheckName(r.state)}, {"branch", r.branch}, {"sha", r.sha}, {"event", r.event}, {"attempt", r.attempt},
            {"createdAt", r.createdAt}, {"updatedAt", r.updatedAt}, {"url", r.url}};
}

json ReleaseJson(const ghparse::GhRelease& r)
{
    return {{"tag", r.tagName}, {"name", r.name}, {"isDraft", r.isDraft}, {"isPrerelease", r.isPrerelease}, {"isLatest", r.isLatest},
            {"publishedAt", r.publishedAt}, {"url", r.url}};
}

std::string HeadSha(const std::string& root, const std::string& rev = "HEAD")
{
    const GitResult h = GitIntegration::RunGitArgs(root, {"rev-parse", rev});
    if (!h.ok()) return {};
    std::string s = h.out;
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    return s;
}

json DiffNames(const std::string& root, const std::vector<std::string>& args, const GitRunOptions& opt)
{
    const GitResult r = GitIntegration::RunGitArgs(root, args, opt);
    return r.ok() ? NameStatusJson(gitops::ParseNameStatusZ(r.out)) : json::array();
}

void FillDry(json& d, const json& wouldChange, const std::string& sceneRel, const std::string& note = {})
{
    bool reload = false;
    for (const auto& e : wouldChange)
        if (PathTouchesScene(e.value("path", std::string()), sceneRel)) { reload = true; break; }
    d["dryRun"]           = true;
    d["executed"]         = false;
    d["wouldChange"]      = wouldChange;
    d["sceneWouldReload"] = reload;
    if (!note.empty()) d["note"] = note;
}

// シーン JSON を差分用に読む（無い側は空のシーン。V2 は展開）。
bool ParseSceneBlob(const gitops::BlobResult& b, json& out)
{
    if (!b.ok) { out = json::object(); out["entities"] = json::array(); return true; }
    std::string t = b.data;
    if (t.size() >= 3 && static_cast<unsigned char>(t[0]) == 0xEF && static_cast<unsigned char>(t[1]) == 0xBB && static_cast<unsigned char>(t[2]) == 0xBF) t.erase(0, 3);
    out = json::parse(t, nullptr, false);
    if (!out.is_object()) return false;
    if (scenefmt::IsV2(out)) scenefmt::InflateScene(out);
    scenefmt::NormalizeFloats(out);
    return true;
}

json StashJson(const gitops::StashEntry& s)
{
    return {{"sha", s.sha}, {"ref", s.ref}, {"message", s.userMessage}, {"time", s.time}, {"createdByEngine", s.uno}};
}

json CheckpointJson(const gitcheckpoint::Info& c)
{
    json j = {{"ref", c.ref}, {"commit", c.commit}, {"reason", c.reason}, {"time", c.time}, {"skippedCount", c.skippedCount}};
    return j;
}

} // namespace

// ---- 追加の Git / GitHub method ----
void McpRegistrar::RegisterGitOps(Application& app, McpContext& ctx)
{
    // ===================================================================
    // 履歴・差分・提案（読み取り）
    // ===================================================================
    {
        McpMeta m = GitM("git_log", "コミット履歴を新しい順に返す: {commits[{hash,shortHash,subject,author,time,parents,refs}], hasMore}。path を渡すとそのファイルの履歴。",
                         "git log history 履歴 コミット一覧 ログ", McpEffect::Read, 60000, false, false,
                         {PI("limit", "返す件数（既定 30）", "1", "200", "30"), PI("skip", "先頭から読み飛ばす件数（続きを読むとき）", "0", "100000", "0"),
                          PS("path", "このファイルの履歴だけ（プロジェクトからの相対パス）")});
        m.next = {{"git_diff", "コミットの中身を見る（rev に hash）"}, {"git_revert", "コミットを打ち消す"}};
        app.McpDefine("git_log", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
                const int limit = std::clamp(params.value("limit", 30), 1, 200);
                const int skip  = std::max(0, params.value("skip", 0));
                const std::string path = params.value("path", std::string());
                if (!path.empty() && !SafeRel(path))
                    throw McpError(McpErr::InvalidParam, "not a project-relative path: " + path, "プロジェクトからの相対パスで渡す");
                const gitops::LogPage page = gitops::ReadLog(root, skip, limit, NormRel(path));
                if (!page.ok)
                    throw GitError("E_GIT_FAILED", McpErr::Internal, "git log failed: " + page.error, "コミットがまだ無いリポジトリか、別の git がロックしている。git_status を確かめる", page.error);
                json commits = json::array();
                for (const auto& c : page.commits)
                {
                    json refs = json::array();
                    for (const auto& r : c.refs) refs.push_back(r.name);
                    commits.push_back({{"hash", c.hash}, {"shortHash", c.shortHash}, {"subject", c.subject}, {"author", c.authorName},
                                       {"time", c.time}, {"parents", c.parents}, {"refs", refs}});
                }
                resp["ok"] = true;
                resp["result"] = {{"commits", commits}, {"hasMore", page.hasMore}, {"skip", skip}};
            });
    }
    {
        McpMeta m = GitM("git_diff", "変更の中身を返す。path なし: 変更ファイル一覧 {files[{path,status}]}。path あり: シーンは意味差分（追加・削除・変更したエンティティと項目 = scene）、テキストは unified diff（text）、画像・その他はサイズだけ。"
                                     "既定は作業ツリーと HEAD の差。staged:true でステージ済みの差、rev でそのコミットが入れた差。",
                         "git diff 差分 変更 比較 シーン差分 scene diff", McpEffect::Read, 700000, true, false,
                         {PS("path", "このファイルの差分（プロジェクトからの相対パス）。省略で一覧"), PS("rev", "コミット id。そのコミットが入れた差（親との差）"),
                          PB("staged", "true: ステージ済みの差（git diff --cached）"), PI("maxLines", "テキスト差分の最大行数（既定 200）", "10", "2000", "200")});
        m.next = {{"git_commit_suggest", "差分からコミットメッセージの案を作る"}};
        app.McpDefine("git_diff", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
                const std::string path = NormRel(params.value("path", std::string()));
                const std::string rev  = params.value("rev", std::string());
                const bool staged      = params.value("staged", false);
                const int maxLines     = std::clamp(params.value("maxLines", 200), 10, 2000);
                if (!path.empty() && !SafeRel(path))
                    throw McpError(McpErr::InvalidParam, "not a project-relative path: " + path, "プロジェクトからの相対パスで渡す");
                if (!rev.empty()) RequireSha(rev);
                McpGitJobSpec s;
                s.method = method;
                s.label  = "MCP: 差分";
                s.task = [root, path, rev, staged, maxLines](json& d, const GitRunOptions& opt) -> GitResult
                {
                    const std::string leftRev  = rev.empty() ? "HEAD" : rev + "^";
                    const std::string rightRev = rev.empty() ? (staged ? ":" : "") : rev;
                    if (path.empty())
                    {
                        std::vector<std::string> args = rev.empty()
                            ? (staged ? std::vector<std::string>{"diff", "--name-status", "-z", "-M", "--cached"} : std::vector<std::string>{"diff", "--name-status", "-z", "-M", "HEAD"})
                            : std::vector<std::string>{"diff-tree", "--no-commit-id", "--name-status", "-z", "-r", "-M", "--root", rev};
                        json files = DiffNames(root, args, opt);
                        if (rev.empty() && !staged)
                        {
                            const GitStatusResult st = GitIntegration::QueryStatus(root, false, opt.cancel);
                            if (st.ok)
                                for (const auto& e : st.snap.entries)
                                    if (e.kind == gitparse::StatusKind::Untracked) files.push_back({{"path", e.path}, {"status", "A"}, {"untracked", true}});
                        }
                        d["files"] = files;
                        return Done();
                    }
                    const gitops::DiffKind kind = gitops::ClassifyDiffPath(path);
                    d["path"] = path;
                    if (kind == gitops::DiffKind::Scene)
                    {
                        const std::uint64_t cap = 64ull * 1024 * 1024;
                        const gitops::BlobResult a = gitops::ReadBlobAt(root, leftRev, path, cap, opt.cancel);
                        const gitops::BlobResult b = gitops::ReadBlobAt(root, rightRev, path, cap, opt.cancel);
                        json ja, jb;
                        if (!a.tooLarge && !b.tooLarge && ParseSceneBlob(a, ja) && ParseSceneBlob(b, jb))
                        {
                            const scenediff::DiffResult dr = scenediff::Diff(ja, jb);
                            d["kind"] = "scene";
                            d["scene"] = scenediff::ToJson(dr);
                            d["summary"] = {{"added", dr.added}, {"removed", dr.removed}, {"modified", dr.modified}, {"fieldChanges", dr.fieldChanges},
                                            {"orderChanged", dr.orderChanged}, {"empty", dr.Empty()}};
                            return Done();
                        }
                    }
                    if (kind == gitops::DiffKind::Image || kind == gitops::DiffKind::Other)
                    {
                        const gitops::BlobResult a = gitops::ReadBlobAt(root, leftRev, path, 0, opt.cancel);
                        const gitops::BlobResult b = gitops::ReadBlobAt(root, rightRev, path, 0, opt.cancel);
                        d["kind"]   = kind == gitops::DiffKind::Image ? "image" : "binary";
                        d["before"] = {{"exists", !a.missing}, {"size", a.size}};
                        d["after"]  = {{"exists", !b.missing}, {"size", b.size}};
                        return Done();
                    }
                    std::vector<std::string> args = {"diff", "--no-color", "-U3"};
                    if (rev.empty()) { if (staged) args.push_back("--cached"); else args.push_back("HEAD"); }
                    else { args.push_back(leftRev); args.push_back(rev); }
                    args.push_back("--");
                    args.push_back(path);
                    GitRunOptions o = opt;
                    o.optionalLocks = false;
                    const GitResult r = GitIntegration::RunGitArgs(root, args, o);
                    d["kind"] = "text";
                    bool trunc = false;
                    std::string text = r.out;
                    if (text.empty() && rev.empty() && !staged)
                    {
                        const gitops::BlobResult w = gitops::ReadBlobAt(root, "", path, 2 * 1024 * 1024, opt.cancel);
                        const gitops::BlobResult h = gitops::ReadBlobAt(root, "HEAD", path, 2 * 1024 * 1024, opt.cancel);
                        if (w.ok && h.missing) { d["newFile"] = true; text = "(new file)\n" + w.data; }
                    }
                    d["text"] = TruncLines(text, maxLines, &trunc);
                    d["truncated"] = trunc;
                    return r.ok() ? Done() : r;
                };
                app.McpGitStart(s, params, resp, deferred, isDeferred);
            });
    }
    {
        McpMeta m = GitM("git_commit_suggest", "今の変更（シーンは中身まで読む）から、コミットメッセージの案を作る: {message}。そのまま git_commit に渡すか、直して使う。",
                         "git commit message suggest コミットメッセージ 提案 案 要約", McpEffect::Read, 700000, true, false, {});
        m.next = {{"git_commit", "案を message に渡す（先に dryRun:true で確かめられる）"}};
        app.McpDefine("git_commit_suggest", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
                McpGitJobSpec s;
                s.method = method;
                s.label  = "MCP: コミットメッセージの案";
                s.task = [root](json& d, const GitRunOptions& opt) -> GitResult
                {
                    d["message"] = commitsuggest::Suggest(root, opt.cancel);
                    return Done();
                };
                app.McpGitStart(s, params, resp, deferred, isDeferred);
            });
    }
    {
        McpMeta m = GitM("git_conflict_forecast", "リモートの変更と自分の変更が重なっていて競合しそうなファイルを、取り込む前に予報する: {available, remoteRef, files[{path,level,detail}], summary}。通信はしない（最後の git_fetch までの状態で見る）。",
                         "git conflict forecast 競合 予報 予測 衝突", McpEffect::Read, 700000, true, false, {});
        m.next = {{"git_fetch", "最新を取ってから見直す"}, {"git_pull", "取り込む（先に dryRun:true）"}};
        app.McpDefine("git_conflict_forecast", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
                McpGitJobSpec s;
                s.method = method;
                s.label  = "MCP: 競合の予報";
                s.task = [root](json& d, const GitRunOptions& opt) -> GitResult
                {
                    const conflictforecast::Forecast f = conflictforecast::Run(root, opt.cancel);
                    json files = json::array();
                    for (const auto& x : f.files)
                        files.push_back({{"path", x.path}, {"level", x.level == conflictforecast::Level::Conflict ? "conflict" : "same-file"}, {"detail", x.detail}});
                    d["available"] = f.available;
                    d["reason"]    = f.reason;
                    d["remoteRef"] = f.remoteRef;
                    d["fetchedAt"] = f.fetchedAt;
                    d["conflictCount"] = f.ConflictCount();
                    d["sameFileCount"] = f.SameFileCount();
                    d["files"]     = files;
                    d["summary"]   = conflictforecast::SummaryText(f);
                    return Done();
                };
                app.McpGitStart(s, params, resp, deferred, isDeferred);
            });
    }

    // ===================================================================
    // ステージ・破棄
    // ===================================================================
    {
        McpMeta m = GitM("git_stage", "変更をステージする（git add）。paths 省略で全部。コミットの前に一部だけ選ぶときに使う（git_commit stagedOnly:true と組にする）。",
                         "git stage add ステージ 追加 index", McpEffect::WriteFile, 700000, true, false,
                         {PA("paths", "ステージするパス（プロジェクトからの相対。文字列か配列）。省略で全部")});
        m.next = {{"git_commit", "stagedOnly:true でステージ済みだけコミット"}};
        app.McpDefine("git_stage", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
                const std::vector<std::string> paths = RelPaths(params, "paths");
                McpGitJobSpec s;
                s.method = method;
                s.label  = "MCP: ステージ";
                s.task = [root, paths](json& d, const GitRunOptions& opt) -> GitResult
                {
                    std::vector<std::string> targets = paths;
                    if (targets.empty())
                    {
                        const GitStatusResult st = GitIntegration::QueryStatus(root, false, opt.cancel);
                        if (st.ok) for (const auto& e : st.snap.entries) targets.push_back(e.path);
                    }
                    if (targets.empty()) { d["staged"] = 0; return Done(true, "ステージする変更が無い"); }
                    d["staged"] = targets.size();
                    return gitops::Stage(root, targets, opt);
                };
                app.McpGitStart(s, params, resp, deferred, isDeferred);
            });
    }
    {
        McpMeta m = GitM("git_unstage", "ステージを外す（git restore --staged。作業ツリーの中身は変えない）。paths 省略で全部。",
                         "git unstage reset ステージ解除 外す", McpEffect::WriteFile, 700000, true, false,
                         {PA("paths", "外すパス（プロジェクトからの相対。文字列か配列）。省略で全部")});
        app.McpDefine("git_unstage", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
                const std::vector<std::string> paths = RelPaths(params, "paths");
                McpGitJobSpec s;
                s.method = method;
                s.label  = "MCP: ステージ解除";
                s.task = [root, paths](json& d, const GitRunOptions& opt) -> GitResult
                {
                    std::vector<std::string> targets = paths;
                    if (targets.empty())
                    {
                        const GitStatusResult st = GitIntegration::QueryStatus(root, false, opt.cancel);
                        if (st.ok) for (const auto& e : st.snap.entries) if (e.staged) targets.push_back(e.path);
                    }
                    if (targets.empty()) { d["unstaged"] = 0; return Done(true, "ステージ済みの変更が無い"); }
                    d["unstaged"] = targets.size();
                    return gitops::Unstage(root, targets, opt);
                };
                app.McpGitStart(s, params, resp, deferred, isDeferred);
            });
    }
    {
        McpMeta m = GitM("git_discard", "作業ツリーの変更を破棄する（元に戻す）。破棄する前の中身は <project>/.dx12/discarded/<日時>/ へ退避される（backupDir）。paths 省略は追跡中のファイルの変更すべて。未追跡ファイルの削除は includeUntracked:true のときだけ。",
                         "git discard 破棄 元に戻す revert checkout 変更を捨てる", McpEffect::Guarded, 700000, true, true,
                         {PA("paths", "破棄するパス（プロジェクトからの相対。文字列か配列）。省略で全部"), PB("includeUntracked", "true: 未追跡（新規）ファイルも消す"),
                          PB("allowLarge", "true: 退避が 1GB を超えても続ける"), kDry(), kBg()});
        m.next = {{"git_checkpoint_list", "破棄前に保存点から戻すこともできる"}};
        app.McpDefine("git_discard", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
                const std::vector<std::string> paths = RelPaths(params, "paths");
                const bool untracked = params.value("includeUntracked", false);
                const bool allowLarge = params.value("allowLarge", false);
                const bool dry = params.value("dryRun", false);
                const std::string sceneRel = SceneRelOf(app.m_editorCtx ? app.m_editorCtx->currentScenePath : std::string(), app.Sub<ProjectState>().projectInfo.rootDir);
                McpGitJobSpec s;
                s.method     = method;
                s.label      = "MCP: 変更の破棄";
                s.treeChange = true;
                s.task = [root, paths, untracked, allowLarge, dry, sceneRel](json& d, const GitRunOptions& opt) -> GitResult
                {
                    const GitStatusResult st = GitIntegration::QueryStatus(root, false, opt.cancel);
                    if (!st.ok) return Done(false, "git status failed: " + st.error);
                    std::vector<gitops::DiscardItem> items;
                    json would = json::array();
                    for (const auto& e : st.snap.entries)
                    {
                        if (e.kind == gitparse::StatusKind::Unmerged) continue;
                        const bool isUntracked = e.kind == gitparse::StatusKind::Untracked;
                        if (isUntracked && !untracked && paths.empty()) continue;
                        if (!paths.empty() && std::find(paths.begin(), paths.end(), e.path) == paths.end()) continue;
                        if (isUntracked && !untracked) continue;
                        items.push_back(gitops::DiscardItemFromEntry(e));
                        would.push_back({{"path", e.path}, {"status", std::string(1, e.uiStatus)}, {"untracked", isUntracked}});
                    }
                    if (dry)
                    {
                        FillDry(d, would, sceneRel, "実行すると、破棄前の中身を .dx12/discarded/ へ退避してから破棄する");
                        d["estimatedBackupBytes"] = gitops::EstimateDiscardBytes(root, items);
                        return Done();
                    }
                    if (items.empty()) { d["discarded"] = 0; return Done(true, "破棄する変更が無い"); }
                    std::string backup;
                    const GitResult r = gitops::Discard(root, items, &backup, opt, allowLarge);
                    d["discarded"] = items.size();
                    d["backupDir"] = backup;
                    if (r.exitCode == gitops::kGitExitNeedsConfirm)
                        SetTaskError(d, "E_INVALID_PARAM", McpErr::InvalidParam, "the backup is larger than 1 GB; set allowLarge:true to continue",
                                     "退避が 1GB を超える。続けるなら allowLarge:true を付けて撃ち直す", "大きい退避は確認が要る",
                                     {MakeMcpFix("git_discard", json{{"allowLarge", true}}, "大きい退避を承知で破棄する（確認トークンが要る）")});
                    return r;
                };
                app.McpGitStart(s, params, resp, deferred, isDeferred);
            });
    }

    // ===================================================================
    // 退避（stash）
    // ===================================================================
    {
        McpMeta m = GitM("git_stash_list", "一時退避（stash）の一覧を返す: {stashes[{sha,ref,message,time,createdByEngine}]}。sha で git_stash_apply / git_stash_drop に渡す。",
                         "git stash list 退避 一覧 スタッシュ", McpEffect::Read, 60000, false, false, {});
        app.McpDefine("git_stash_list", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
                json arr = json::array();
                for (const auto& st : gitops::StashList(root)) arr.push_back(StashJson(st));
                resp["ok"] = true;
                resp["result"] = {{"stashes", arr}};
            });
    }
    {
        McpMeta m = GitM("git_stash_push", "変更（未追跡を含む）を一時退避して作業ツリーをきれいにする。戻すのは git_stash_apply。ブランチ切り替えや pull の前の逃げ道。",
                         "git stash push 退避 一時保存 スタッシュ 保存", McpEffect::WriteFile, 700000, true, false,
                         {kBg()});
        m.next = {{"git_stash_apply", "退避した変更を戻す（sha は git_stash_list）"}};
        app.McpDefine("git_stash_push", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
                McpGitJobSpec s;
                s.method     = method;
                s.label      = "MCP: 変更の退避";
                s.treeChange = true;
                s.task = [root](json& d, const GitRunOptions& opt) -> GitResult
                {
                    std::string sha, msg;
                    const GitResult r = gitops::StashPush(root, GitIntegration::CurrentBranch(root), &sha, &msg, opt);
                    d["sha"] = sha;
                    d["message"] = msg;
                    return r;
                };
                app.McpGitStart(s, params, resp, deferred, isDeferred);
            });
    }
    {
        McpMeta m = GitM("git_stash_apply", "退避した変更を作業ツリーへ戻す。成功したらその退避を消す（dropAfter:false で残せる）。競合すると退避は残る。",
                         "git stash apply pop 退避を戻す スタッシュ 復元", McpEffect::Guarded, 700000, true, true,
                         {PS("sha", "退避の sha（git_stash_list）", true), PB("dropAfter", "成功したら退避を消す（既定 true）"), kDry(), kBg()});
        app.McpDefine("git_stash_apply", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
                const std::string sha = RequireStr(params, "sha");
                RequireSha(sha);
                const bool dropAfter = params.value("dropAfter", true);
                const bool dry = params.value("dryRun", false);
                const std::string sceneRel = SceneRelOf(app.m_editorCtx ? app.m_editorCtx->currentScenePath : std::string(), app.Sub<ProjectState>().projectInfo.rootDir);
                McpGitJobSpec s;
                s.method     = method;
                s.label      = "MCP: 退避を戻す";
                s.treeChange = true;
                s.task = [root, sha, dropAfter, dry, sceneRel](json& d, const GitRunOptions& opt) -> GitResult
                {
                    if (dry)
                    {
                        FillDry(d, DiffNames(root, {"diff", "--name-status", "-z", "-M", sha + "^1", sha}, opt), sceneRel);
                        return Done();
                    }
                    d["sha"] = sha;
                    return gitops::StashApply(root, sha, dropAfter, opt);
                };
                app.McpGitStart(s, params, resp, deferred, isDeferred);
            });
    }
    {
        McpMeta m = GitM("git_stash_drop", "退避を 1 件消す（戻せなくなる）。sha は git_stash_list。",
                         "git stash drop 退避を消す スタッシュ 削除", McpEffect::Guarded, 700000, true, false,
                         {PS("sha", "消す退避の sha", true)});
        app.McpDefine("git_stash_drop", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
                const std::string sha = RequireStr(params, "sha");
                RequireSha(sha);
                McpGitJobSpec s;
                s.method = method;
                s.label  = "MCP: 退避を消す";
                s.task = [root, sha](json& d, const GitRunOptions&) -> GitResult
                {
                    d["sha"] = sha;
                    return gitops::StashDrop(root, sha);
                };
                app.McpGitStart(s, params, resp, deferred, isDeferred);
            });
    }

    // ===================================================================
    // コミットへの操作・ブランチ
    // ===================================================================
    {
        McpMeta m = GitM("git_revert", "コミットを打ち消す新しいコミットを作る（git revert。履歴は書き換えない）。sha は git_log の hash。競合したら途中で止めず、取り消しを中止して元の状態へ戻す。",
                         "git revert 打ち消す 取り消し コミットを戻す", McpEffect::Guarded, 700000, true, true,
                         {PS("sha", "打ち消すコミットの id", true), kDry(), kBg()});
        app.McpDefine("git_revert", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
                const std::string sha = RequireStr(params, "sha");
                RequireSha(sha);
                const bool dry = params.value("dryRun", false);
                const std::string sceneRel = SceneRelOf(app.m_editorCtx ? app.m_editorCtx->currentScenePath : std::string(), app.Sub<ProjectState>().projectInfo.rootDir);
                McpGitJobSpec s;
                s.method     = method;
                s.label      = "MCP: コミットを打ち消す";
                s.treeChange = true;
                s.task = [root, sha, dry, sceneRel](json& d, const GitRunOptions& opt) -> GitResult
                {
                    if (dry)
                    {
                        FillDry(d, DiffNames(root, {"diff-tree", "--no-commit-id", "--name-status", "-z", "-r", "-M", "--root", sha}, opt), sceneRel,
                                "このコミットが変えたファイルが、逆の変更で元に戻る");
                        return Done();
                    }
                    GitIntegration::EnsureIdentity(root);
                    const GitResult p = GitIntegration::RunGitArgs(root, {"rev-list", "--parents", "-n", "1", sha}, opt);
                    size_t words = 0;
                    if (p.ok()) { bool in = false; for (char c : p.out) { const bool sp = std::isspace(static_cast<unsigned char>(c)) != 0; if (!sp && !in) ++words; in = !sp; } }
                    const bool isMerge = words > 2;
                    const GitResult r = gitops::RevertCommit(root, sha, isMerge, opt);
                    d["reverted"] = sha;
                    d["mergeInProgress"] = GitIntegration::GetRepoState(root) == GitRepoState::Reverting;
                    return r;
                };
                app.McpGitStart(s, params, resp, deferred, isDeferred);
            });
    }
    {
        McpMeta m = GitM("git_restore_file", "ファイルを指定コミットの中身へ戻す（作業ツリーとステージだけ変える。コミットはしない）。戻す前の中身は退避される。",
                         "git restore file ファイルを戻す 過去の版 チェックアウト 古い版", McpEffect::Guarded, 700000, true, true,
                         {PS("sha", "戻したい版のコミット id（git_log）", true), PS("path", "戻すファイル（プロジェクトからの相対）", true), kDry()});
        app.McpDefine("git_restore_file", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
                const std::string sha = RequireStr(params, "sha");
                const std::string path = NormRel(RequireStr(params, "path"));
                RequireSha(sha);
                if (!SafeRel(path) || !gitops::IsSafeFilePath(path))
                    throw McpError(McpErr::InvalidParam, "not a single project-relative file path: " + path,
                                   "戻せるのは 1 つのファイルだけ。空・\".\"・末尾が \"/\" のフォルダ・* ? [ を含む指定は断る（フォルダごと戻したいときは 1 ファイルずつ）");
                const bool dry = params.value("dryRun", false);
                const std::string sceneRel = SceneRelOf(app.m_editorCtx ? app.m_editorCtx->currentScenePath : std::string(), app.Sub<ProjectState>().projectInfo.rootDir);
                McpGitJobSpec s;
                s.method     = method;
                s.label      = "MCP: ファイルを過去の版へ";
                s.treeChange = true;
                s.task = [root, sha, path, dry, sceneRel](json& d, const GitRunOptions& opt) -> GitResult
                {
                    if (dry)
                    {
                        // その版のツリーにファイル（blob）としてあること
                        const GitResult e = GitIntegration::RunGitArgs(root, {"cat-file", "-t", sha + ":" + path}, opt);
                        std::string kind = e.out;
                        while (!kind.empty() && (kind.back() == '\n' || kind.back() == '\r' || kind.back() == ' ')) kind.pop_back();
                        if (!e.ok() || kind != "blob") return Done(false, "fatal: path '" + path + "' is not a file in '" + sha + "'");
                        // 実際に変わるファイル（その版と今の作業ツリーの差。差が無ければ空）
                        FillDry(d, DiffNames(root, {"diff", "--name-status", "-z", sha, "--", ":(literal)" + path}, opt), sceneRel,
                                "実行すると、戻す前の中身を .dx12/discarded/ へ退避してから、このファイルだけを戻す（wouldChange が空なら今と同じ中身）");
                        return Done();
                    }
                    d["path"] = path;
                    d["sha"] = sha;
                    return gitops::RestoreFileAt(root, sha, path, opt);
                };
                app.McpGitStart(s, params, resp, deferred, isDeferred);
            });
    }
    {
        McpMeta m = GitM("git_branch_create", "ブランチを作る（切り替えはしない。切り替えは git_checkout）。from 省略で今の HEAD から。",
                         "git branch create ブランチ作成 新しいブランチ", McpEffect::WriteFile, 700000, true, false,
                         {PS("name", "新しいブランチ名", true), PS("from", "作成元（コミット id かブランチ名）。省略で HEAD")});
        m.next = {{"git_checkout", "作ったブランチへ切り替える"}};
        app.McpDefine("git_branch_create", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
                const std::string name = RequireStr(params, "name");
                if (!GitIntegration::IsValidBranchName(name))
                    throw McpError(McpErr::InvalidParam, "invalid branch name: " + name, "空白や ~ ^ : ? * [ \\ .. は使えない");
                const std::string from = params.value("from", std::string("HEAD"));
                McpGitJobSpec s;
                s.method = method;
                s.label  = "MCP: ブランチ作成";
                s.task = [root, name, from](json& d, const GitRunOptions& opt) -> GitResult
                {
                    d["branch"] = name;
                    d["from"] = from;
                    // 切り替えはしない（gitops::CreateBranchAt は checkout -b なので使わない）。作るだけ
                    if (!gitparse::IsSafeGitArgument(from)) { GitResult f; f.exitCode = kGitExitLaunchFailed; f.output = f.err = "作成元の指定が正しくありません"; return f; }
                    return GitIntegration::RunGitArgs(root, {"branch", name, from}, opt);
                };
                app.McpGitStart(s, params, resp, deferred, isDeferred);
            });
    }
    {
        McpMeta m = GitM("git_branch_delete", "ブランチを消す。今いるブランチは消せない。マージされていないブランチは force:true が要る（コミットが孤立する）。",
                         "git branch delete ブランチ削除 消す", McpEffect::Guarded, 700000, true, false,
                         {PS("name", "消すブランチ名", true), PB("force", "true: マージされていなくても消す（git branch -D）")});
        app.McpDefine("git_branch_delete", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
                const std::string name = RequireStr(params, "name");
                if (!GitIntegration::IsValidBranchName(name))
                    throw McpError(McpErr::InvalidParam, "invalid branch name: " + name, "git_branches で名前を確かめる");
                const bool force = params.value("force", false);
                McpGitJobSpec s;
                s.method = method;
                s.label  = "MCP: ブランチ削除";
                s.task = [root, name, force](json& d, const GitRunOptions&) -> GitResult
                {
                    if (GitIntegration::CurrentBranch(root) == name)
                    {
                        SetTaskError(d, "E_INVALID_PARAM", McpErr::InvalidParam, "cannot delete the current branch: " + name,
                                     "別のブランチへ git_checkout してから消す", "今いるブランチは消せない",
                                     {MakeMcpFix("git_branches", json::object(), "切り替え先を選ぶ")});
                        return Done(false);
                    }
                    d["branch"] = name;
                    return GitIntegration::DeleteBranch(root, name, force);
                };
                app.McpGitStart(s, params, resp, deferred, isDeferred);
            });
    }

    // ===================================================================
    // シーンの競合
    // ===================================================================
    {
        McpMeta m = GitM("git_scene_conflicts", "マージ・pull で競合したシーンを、項目ごとに読む: {scenes[{scene, conflicts[{index,type,entity,component,field,base,ours,theirs}]}]}。解決は git_scene_resolve。",
                         "git scene conflicts シーン競合 マージ競合 コンフリクト", McpEffect::Read, 700000, true, false, {});
        m.next = {{"git_scene_resolve", "項目ごとに ours / theirs を選んで解決する"}};
        app.McpDefine("git_scene_conflicts", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
                McpGitJobSpec s;
                s.method = method;
                s.label  = "MCP: シーンの競合を読む";
                s.task = [root](json& d, const GitRunOptions&) -> GitResult
                {
                    json scenes = json::array();
                    for (const auto& f : gitops::ListSceneConflictFiles(root))
                    {
                        json cs = json::array();
                        int idx = 0;
                        for (const auto& c : f.conflicts)
                        {
                            json one = {{"index", idx++}, {"type", c.type}, {"entity", c.entityName}, {"component", c.component}, {"field", c.field}};
                            one["base"]   = c.hasBase ? c.base : json(nullptr);
                            one["ours"]   = c.hasOurs ? c.ours : json(nullptr);
                            one["theirs"] = c.hasTheirs ? c.theirs : json(nullptr);
                            cs.push_back(std::move(one));
                        }
                        scenes.push_back({{"scene", f.scene}, {"legacy", f.legacy}, {"conflicts", cs}});
                    }
                    d["scenes"] = scenes;
                    d["conflictedFiles"] = GitIntegration::ConflictedFiles(root);
                    return Done();
                };
                app.McpGitStart(s, params, resp, deferred, isDeferred);
            });
    }
    {
        McpMeta m = GitM("git_scene_resolve", "競合したシーンを解決する（書き込んで git add まで行う）。all:\"ours\"|\"theirs\" で全項目、または choices（git_scene_conflicts の conflicts と同じ並びの \"ours\"/\"theirs\" の配列）で項目ごと。解決後は git_commit でマージを完了する。",
                         "git scene resolve シーン競合 解決 ours theirs 自分の版 相手の版", McpEffect::Guarded, 700000, true, false,
                         {PS("scene", "競合しているシーン（git_scene_conflicts の scene）", true), PE("all", "ours|theirs", nullptr, "全項目をこちらの版に"),
                          PA("choices", "項目ごとの選択（\"ours\"/\"theirs\" の配列）")});
        m.next = {{"git_commit", "全部解決したらマージを完了する"}};
        app.McpDefine("git_scene_resolve", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
                const std::string scene = NormRel(RequireStr(params, "scene"));
                const std::string all = params.value("all", std::string());
                std::vector<std::string> choices = StrList(params, "choices");
                if (all.empty() && choices.empty())
                    throw McpError(McpErr::InvalidParam, "pass 'all' (ours|theirs) or 'choices'", "git_scene_conflicts で項目を読み、all か choices で選ぶ");
                if (!all.empty() && all != "ours" && all != "theirs")
                    throw McpError(McpErr::InvalidParam, "all must be ours or theirs", "all は \"ours\" か \"theirs\"", {"ours", "theirs"});
                McpGitJobSpec s;
                s.method     = method;
                s.label      = "MCP: シーンの競合を解決";
                s.treeChange = true;
                s.task = [root, scene, all, choices](json& d, const GitRunOptions& opt) -> GitResult
                {
                    for (const auto& f : gitops::ListSceneConflictFiles(root))
                    {
                        if (NormRel(f.scene) != scene) continue;
                        std::vector<bool> theirs(f.conflicts.size(), false);
                        if (!all.empty()) std::fill(theirs.begin(), theirs.end(), all == "theirs");
                        else
                        {
                            if (choices.size() != f.conflicts.size())
                            {
                                SetTaskError(d, "E_INVALID_PARAM", McpErr::InvalidParam,
                                             "choices has " + std::to_string(choices.size()) + " items but the scene has " + std::to_string(f.conflicts.size()) + " conflicts",
                                             "git_scene_conflicts の conflicts と同じ件数で渡すか、all を使う", "choices の件数が違う");
                                return Done(false);
                            }
                            for (size_t i = 0; i < choices.size(); ++i) theirs[i] = choices[i] == "theirs";
                        }
                        d["scene"] = scene;
                        d["resolved"] = f.conflicts.size();
                        return gitops::ResolveSceneConflicts(root, f, theirs, opt);
                    }
                    SetTaskError(d, "E_NOT_FOUND", McpErr::NotFound, "no scene conflict for: " + scene, "git_scene_conflicts で競合中のシーンを確かめる", "そのシーンは競合していない",
                                 {MakeMcpFix("git_scene_conflicts", json::object(), "競合中のシーンの一覧")});
                    return Done(false);
                };
                app.McpGitStart(s, params, resp, deferred, isDeferred);
            });
    }

    // ===================================================================
    // 保存点（checkpoint）
    // ===================================================================
    {
        McpMeta m = GitM("git_checkpoint_list", "保存点（checkpoint）の一覧: {checkpoints[{ref,commit,reason,time}]}。操作の前に自動で作られる。ref を渡すと、今の作業ツリーとの差（diff）も返す。",
                         "git checkpoint list 保存点 一覧 セーブポイント バックアップ", McpEffect::Read, 60000, false, false,
                         {PI("limit", "返す件数（既定 20）", "1", "200", "20"), PS("branch", "このブランチの保存点（既定は今のブランチ）"), PS("ref", "この保存点と今の作業ツリーの差も返す")});
        m.next = {{"git_checkpoint_restore", "保存点へ戻す（先に dryRun:true）"}};
        app.McpDefine("git_checkpoint_list", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
                const int limit = std::clamp(params.value("limit", 20), 1, 200);
                const std::string ref = params.value("ref", std::string());
                const auto list = gitcheckpoint::List(root, params.value("branch", std::string()), ref.empty() ? limit : 0);
                json arr = json::array();
                json result = json::object();
                for (const auto& c : list)
                {
                    if (!ref.empty() && c.ref != ref && c.commit != ref) continue;
                    arr.push_back(CheckpointJson(c));
                    if (!ref.empty())
                    {
                        json diff = json::array();
                        for (const auto& f : gitcheckpoint::DiffToWorkTree(root, c.commit))
                            diff.push_back({{"path", f.path}, {"status", std::string(1, f.status)}});
                        result["diff"] = diff;
                        result["diffNote"] = "M: 今と違う / D: 今は無い（戻すと復活する）/ A: 今にだけある";
                    }
                    if (arr.size() >= static_cast<size_t>(limit)) break;
                }
                result["checkpoints"] = arr;
                resp["ok"] = true;
                resp["result"] = std::move(result);
            });
    }
    {
        McpMeta m = GitM("git_checkpoint_create", "今の作業ツリーを保存点にする（ユーザーのブランチ・ステージ・作業ツリーには触れない）。破壊的な操作の前の保険。変更が無ければ作らない（unchanged:true）。",
                         "git checkpoint create 保存点 作成 セーブ 保険", McpEffect::WriteFile, 700000, true, false,
                         {PS("reason", "保存の理由（履歴に残る。既定 \"MCP: 手動の保存点\"）")});
        m.next = {{"git_checkpoint_restore", "後で戻す"}};
        app.McpDefine("git_checkpoint_create", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
                std::string reason = params.value("reason", std::string());
                if (reason.empty()) reason = "MCP: 手動の保存点";
                McpGitJobSpec s;
                s.method = method;
                s.label  = "MCP: 保存点を作る";
                s.task = [root, reason](json& d, const GitRunOptions& opt) -> GitResult
                {
                    gitcheckpoint::CreateOptions co;
                    co.cancel = opt.cancel;
                    const gitcheckpoint::CreateResult r = gitcheckpoint::Create(root, "MCP: " + reason, co);
                    d["created"] = r.created;
                    d["unchanged"] = r.unchanged;
                    d["commit"] = r.commit;
                    d["skippedLarge"] = r.skippedLarge;
                    d["skipped"] = r.skipped;
                    if (!r.warnings.empty()) d["warnings"] = r.warnings;
                    if (!r.pushLeakWarning.empty()) d["warning"] = r.pushLeakWarning;
                    if (!r.ok) return Done(false, r.error.empty() ? "checkpoint failed" : r.error);
                    return Done();
                };
                app.McpGitStart(s, params, resp, deferred, isDeferred);
            });
    }
    {
        McpMeta m = GitM("git_checkpoint_restore", "保存点の内容へ作業ツリーを戻す（paths で一部のファイルだけも可）。戻す直前の状態も保存点として残る＝戻した操作を取り消せる。",
                         "git checkpoint restore 保存点 復元 戻す ロールバック", McpEffect::Guarded, 700000, true, true,
                         {PS("ref", "保存点の ref か commit（git_checkpoint_list）", true), PA("paths", "一部だけ戻すパス（プロジェクトからの相対。文字列か配列）"), kDry(), kBg()});
        app.McpDefine("git_checkpoint_restore", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
                const std::string ref = RequireStr(params, "ref");
                const std::vector<std::string> paths = RelPaths(params, "paths");
                const bool dry = params.value("dryRun", false);
                const std::string sceneRel = SceneRelOf(app.m_editorCtx ? app.m_editorCtx->currentScenePath : std::string(), app.Sub<ProjectState>().projectInfo.rootDir);
                McpGitJobSpec s;
                s.method     = method;
                s.label      = "MCP: 保存点へ戻す";
                s.treeChange = true;
                s.task = [root, ref, paths, dry, sceneRel](json& d, const GitRunOptions& opt) -> GitResult
                {
                    std::string commit;
                    for (const auto& c : gitcheckpoint::List(root, "", 0))
                        if (c.ref == ref || c.commit == ref) { commit = c.commit; break; }
                    if (commit.empty())
                        for (const std::string& b : gitcheckpoint::ListBranches(root))
                        {
                            for (const auto& c : gitcheckpoint::List(root, b, 0))
                                if (c.ref == ref || c.commit == ref) { commit = c.commit; break; }
                            if (!commit.empty()) break;
                        }
                    if (commit.empty())
                    {
                        SetTaskError(d, "E_NOT_FOUND", McpErr::NotFound, "no such checkpoint: " + ref, "git_checkpoint_list で ref を確かめる", "その保存点は無い",
                                     {MakeMcpFix("git_checkpoint_list", json::object(), "保存点の一覧")});
                        return Done(false);
                    }
                    if (dry)
                    {
                        json would = json::array();
                        for (const auto& f : gitcheckpoint::DiffToWorkTree(root, commit))
                        {
                            if (!paths.empty() && std::find(paths.begin(), paths.end(), f.path) == paths.end()) continue;
                            would.push_back({{"path", f.path}, {"status", std::string(1, f.status)}});
                        }
                        FillDry(d, would, sceneRel, "status は M: 保存点の中身に戻る / D: 今は無い（復活する）/ A: 今にだけある（保存点に無いので消えない）");
                        return Done();
                    }
                    d["ref"] = ref;
                    d["commit"] = commit;
                    return gitcheckpoint::Restore(root, commit, paths, opt);
                };
                app.McpGitStart(s, params, resp, deferred, isDeferred);
            });
    }

    // ===================================================================
    // LFS
    // ===================================================================
    {
        McpMeta m = GitM("git_lfs_status", "Git LFS の状態: {installed, repoUsesLfs, hooksInstalled, trackedPatterns[]}。大きいファイル（E_LARGE_FILE）の対処の前に読む。",
                         "git lfs status large file 大きいファイル", McpEffect::Read, 60000, false, false, {});
        m.next = {{"git_lfs_track", "LFS で管理するパターンを足す"}};
        app.McpDefine("git_lfs_status", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
                const LfsInfo l = GitIntegration::GetLfsInfo(root);
                resp["ok"] = true;
                resp["result"] = {{"installed", l.installed}, {"repoUsesLfs", l.repoUsesLfs}, {"hooksInstalled", l.hooksInstalled}, {"trackedPatterns", l.trackedPatterns}};
            });
    }
    {
        McpMeta m = GitM("git_lfs_track", "Git LFS を有効にして、パターンを LFS 管理にする（.gitattributes へ追記。履歴は書き換えない）。patterns 省略で既定の対象（画像・モデル・音声など）。renormalize:true で今あるファイルも LFS へ載せ替える。",
                         "git lfs track 大きいファイル LFS 管理 gitattributes E_LARGE_FILE", McpEffect::WriteFile, 700000, true, false,
                         {PA("patterns", "パターン（\"*.png\" など。文字列か配列）。省略で既定"), PB("renormalize", "true: 既にあるファイルも LFS へ載せ替える")});
        app.McpDefine("git_lfs_track", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
                std::vector<std::string> patterns = StrList(params, "patterns");
                const bool renorm = params.value("renormalize", false);
                // .gitattributes は 1 行 1 パターン。改行・制御文字・空白・引用符を含むパターンは、別の属性を紛れ込ませられるので断る
                for (const std::string& pat : patterns)
                    if (!gitparse::IsSafeLfsPattern(pat))
                        throw McpError(McpErr::InvalidParam, "unsafe LFS pattern: " + pat,
                                       "パターンは \"*.png\" のような 1 語。改行・制御文字・空白・\" や # で始まるものは使えない");
                McpGitJobSpec s;
                s.method = method;
                s.label  = "MCP: LFS の設定";
                s.treeChange = renorm;   // renormalize は作業ツリーの中身（ステージ）を書き換える → 保存点・changedFiles・シーン再読込
                s.task = [root, patterns, renorm](json& d, const GitRunOptions& opt) -> GitResult
                {
                    std::vector<std::string> p = patterns;
                    if (p.empty()) p = gitparse::DefaultLfsPatterns();
                    d["patterns"] = p;
                    const GitResult r = GitIntegration::EnableLfs(root, p, renorm, opt);   // 取り消しと上限（600 秒）が効く
                    GitIntegration::InvalidateLfsCache();
                    return r;
                };
                app.McpGitStart(s, params, resp, deferred, isDeferred);
            });
    }
    {
        McpMeta m = GitM("git_lfs_locks", "LFS のファイルロックの一覧: {available, reason, locks[{path,owner,lockedAt,mine}]}。ロックを使っていないリポジトリは available:false。",
                         "git lfs locks ロック 排他 ファイルロック 誰が編集", McpEffect::Read, 700000, true, false, {});
        m.next = {{"git_lfs_lock", "自分でロックする"}};
        app.McpDefine("git_lfs_locks", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
                McpGitJobSpec s;
                s.method = method;
                s.label  = "MCP: ロックの一覧";
                s.network = true;
                s.task = [root](json& d, const GitRunOptions& opt) -> GitResult
                {
                    const gitlocks::LocksResult r = gitlocks::QueryLocks(root, opt.cancel);
                    json locks = json::array();
                    for (const auto& l : r.locks) locks.push_back({{"path", l.path}, {"owner", l.owner}, {"lockedAt", l.lockedAt}, {"mine", l.mine}});
                    d["available"] = r.avail == gitlocks::Availability::Available;
                    d["reason"] = r.reason.empty() ? gitlocks::AvailabilityText(r.avail) : r.reason;
                    d["locks"] = locks;
                    d["verified"] = r.verified;
                    return Done();
                };
                app.McpGitStart(s, params, resp, deferred, isDeferred);
            });
    }
    {
        McpMeta m = GitM("git_lfs_lock", "ファイルを LFS ロックする（他の人が同時に編集しないための予約）。他の人が持っているロックは取れない（E_LOCKED）。",
                         "git lfs lock ロックする 予約 排他", McpEffect::WriteFile, 700000, true, false,
                         {PS("path", "ロックするファイル（プロジェクトからの相対）", true)});
        app.McpDefine("git_lfs_lock", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
                const std::string path = NormRel(RequireStr(params, "path"));
                if (!SafeRel(path)) throw McpError(McpErr::InvalidParam, "not a project-relative path: " + path, "相対パスで渡す");
                McpGitJobSpec s;
                s.method  = method;
                s.label   = "MCP: ファイルをロック";
                s.network = true;
                s.task = [root, path](json& d, const GitRunOptions& opt) -> GitResult { d["path"] = path; return gitlocks::Lock(root, path, opt.cancel); };
                app.McpGitStart(s, params, resp, deferred, isDeferred);
            });
    }
    {
        McpMeta m = GitM("git_lfs_unlock", "LFS ロックを解除する。自分のロックだけ。他の人のロックを外す force:true は、持ち主に断ってから（人に確認する）。",
                         "git lfs unlock ロック解除 解放", McpEffect::Guarded, 700000, true, false,
                         {PS("path", "解除するファイル（プロジェクトからの相対）", true), PB("force", "true: 他の人のロックも外す（持ち主の作業を壊しうる）")});
        app.McpDefine("git_lfs_unlock", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
                const std::string path = NormRel(RequireStr(params, "path"));
                if (!SafeRel(path)) throw McpError(McpErr::InvalidParam, "not a project-relative path: " + path, "相対パスで渡す");
                const bool force = params.value("force", false);
                McpGitJobSpec s;
                s.method  = method;
                s.label   = "MCP: ロック解除";
                s.network = true;
                s.task = [root, path, force](json& d, const GitRunOptions& opt) -> GitResult { d["path"] = path; d["force"] = force; return gitlocks::Unlock(root, path, force, opt.cancel); };
                app.McpGitStart(s, params, resp, deferred, isDeferred);
            });
    }

    // ===================================================================
    // GitHub（gh）
    // ===================================================================
    {
        McpMeta m = GitM("gh_account", "GitHub CLI のログイン状態とこのリポジトリの情報: {loggedIn, accounts[{host,login,active}], repo{nameWithOwner,defaultBranch,visibility,url}}。未ログインは loggedIn:false（ログインは人が Git 窓で行う）。",
                         "gh account github ログイン 状態 リポジトリ情報 auth", McpEffect::Read, 120000, true, false, {});
        app.McpDefine("gh_account", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
                McpGitJobSpec s;
                s.method  = method;
                s.label   = "MCP: GitHub アカウント";
                s.network = true;
                s.task = [root](json& d, const GitRunOptions& opt) -> GitResult
                {
                    if (!ghclient::IsGhAvailable()) { d["_ghKind"] = static_cast<int>(ghparse::GhErrorKind::NotInstalled); return Done(false, "GitHub CLI (gh) is not installed"); }
                    const auto a = ghclient::AuthStatus(root);
                    json accounts = json::array();
                    if (a.ok)
                        for (const auto& x : a.value) accounts.push_back({{"host", x.host}, {"login", x.login}, {"active", x.active}, {"state", x.state}});
                    d["accounts"] = accounts;
                    d["loggedIn"] = a.ok && !a.value.empty();
                    if (!a.ok && a.kind != ghparse::GhErrorKind::NotLoggedIn) return FromGh(a, d);
                    if (d["loggedIn"].get<bool>())
                    {
                        const auto rv = ghclient::RepoView(root, CoBase(opt));
                        if (rv.ok)
                            d["repo"] = {{"nameWithOwner", rv.value.nameWithOwner}, {"defaultBranch", rv.value.defaultBranch}, {"visibility", rv.value.visibility},
                                         {"isPrivate", rv.value.isPrivate}, {"url", rv.value.url}, {"description", Clip(rv.value.description, 300)}};
                        else d["repoError"] = rv.error;
                    }
                    else
                        d["note"] = "未ログイン。人が Git 窓の「GitHub にログイン」を押す（AI はトークンを扱わない）";
                    return Done();
                };
                app.McpGitStart(s, params, resp, deferred, isDeferred);
            });
    }
    {
        McpMeta m = GitM("gh_pr_list", "プルリクエストの一覧: {prs[{number,title,author,state,isDraft,head,base,reviewDecision,ci,url}]}。",
                         "gh pr list プルリクエスト 一覧 PR pull request", McpEffect::Read, 120000, true, false,
                         {PE("filter", "mine|review|all", "\"all\"", "mine: 自分が作った / review: レビュー依頼されている / all: すべて"),
                          PE("state", "open|closed|merged|all", "\"open\"", "状態"), PI("limit", "最大件数", "1", "100", "30")});
        m.next = {{"gh_pr_view", "1 件の詳細（変更ファイル・CI・レビュー）"}};
        app.McpDefine("gh_pr_list", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
                const std::string f = params.value("filter", std::string("all"));
                const std::string st = params.value("state", std::string("open"));
                const int limit = std::clamp(params.value("limit", 30), 1, 100);
                McpGitJobSpec s;
                s.method  = method;
                s.label   = "MCP: PR の一覧";
                s.network = true;
                s.task = [root, f, st, limit](json& d, const GitRunOptions& opt) -> GitResult
                {
                    const ghclient::PrFilter pf = f == "mine" ? ghclient::PrFilter::Mine : f == "review" ? ghclient::PrFilter::ReviewRequested : ghclient::PrFilter::All;
                    const auto r = ghclient::PrList(root, pf, st, limit, Co(root, opt));
                    if (!r.ok) return FromGh(r, d);
                    json arr = json::array();
                    for (const auto& p : r.value) arr.push_back(PrJson(p, false));
                    d["prs"] = arr;
                    return Done();
                };
                app.McpGitStart(s, params, resp, deferred, isDeferred);
            });
    }
    {
        McpMeta m = GitM("gh_pr_view", "プルリクエスト 1 件の詳細: 本文・変更ファイル・CI のチェック・レビュー・コメント。",
                         "gh pr view プルリクエスト 詳細 レビュー CI チェック", McpEffect::Read, 120000, true, false,
                         {PI("number", "PR 番号（gh_pr_list）", "1", "999999", nullptr, true)});
        m.next = {{"gh_pr_checkout", "手元へ持ってくる"}, {"gh_pr_merge", "マージする（承認が要る）"}};
        app.McpDefine("gh_pr_view", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
                const int number = RequireNumber(params, "number");
                McpGitJobSpec s;
                s.method  = method;
                s.label   = "MCP: PR の詳細";
                s.network = true;
                s.task = [root, number](json& d, const GitRunOptions& opt) -> GitResult
                {
                    const auto r = ghclient::PrView(root, number, Co(root, opt));
                    if (!r.ok) return FromGh(r, d);
                    d["pr"] = PrJson(r.value, true);
                    return Done();
                };
                app.McpGitStart(s, params, resp, deferred, isDeferred);
            });
    }
    {
        McpMeta m = GitM("gh_pr_create", "今のブランチを push してプルリクエストを作る（外向き・公開される）。title / body 省略は、今のブランチのコミットから作った案を使う。dryRun:true で宛先（repo・base ← head）と案だけ確かめられる。",
                         "gh pr create プルリクエスト 作成 PR 出す", McpEffect::Guarded, 180000, true, true,
                         {PS("title", "PR の題（省略で案）"), PS("body", "本文（省略で案）"), PS("base", "取り込み先ブランチ（省略で既定ブランチ）"), PB("draft", "true: ドラフトで作る"),
                          PA("reviewers", "レビュワーの GitHub ユーザー名（文字列かカンマ区切り / 配列）"), kDry(), kBg()});
        m.next = {{"gh_pr_view", "作った PR を確かめる"}};
        app.McpDefine("gh_pr_create", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
                ghclient::PrCreateArgs a;
                a.title = params.value("title", std::string());
                a.body  = params.value("body", std::string());
                a.base  = params.value("base", std::string());
                a.draft = params.value("draft", false);
                std::string rv;
                for (const std::string& r : StrList(params, "reviewers", true)) { if (!rv.empty()) rv += ","; rv += r; }
                a.reviewers = rv;
                const bool dry = params.value("dryRun", false);
                McpGitJobSpec s;
                s.method  = method;
                s.label   = "MCP: PR 作成";
                s.network = true;
                s.task = [root, a, dry](json& d, const GitRunOptions& opt) mutable -> GitResult
                {
                    a.expectBranch = GitIntegration::CurrentBranch(root);
                    if (a.expectBranch.empty()) return Done(false, "fatal: HEAD is detached; there is no branch for a pull request");
                    const auto t = ghclient::PrResolveTarget(root, a.base, Co(root, opt));
                    if (!t.ok) return FromGh(t, d);
                    d["target"] = {{"repo", t.value.repo}, {"base", t.value.base}, {"head", t.value.head}, {"headRepo", t.value.headRepo}, {"fromFork", t.value.fork()}};
                    if (dry)
                    {
                        const auto dr = ghclient::PrDraftForCurrentBranch(root, a.base, Co(root, opt));
                        d["dryRun"] = true;
                        d["executed"] = false;
                        d["draft"] = dr.ok ? json{{"title", dr.value.title}, {"body", Clip(dr.value.body, 2000)}} : json(nullptr);
                        d["note"] = "実行すると、今のブランチを push してから PR を作る（公開される）";
                        return Done();
                    }
                    if (a.title.empty() || a.body.empty())
                    {
                        const auto dr = ghclient::PrDraftForCurrentBranch(root, a.base, Co(root, opt));
                        if (dr.ok) { if (a.title.empty()) a.title = dr.value.title; if (a.body.empty()) a.body = dr.value.body; }
                    }
                    if (a.title.empty()) return Done(false, "title is empty and no draft could be built");
                    const auto r = ghclient::PrCreate(root, a, Co(root, opt));
                    if (!r.ok) return FromGh(r, d);
                    d["url"] = r.value.url;
                    d["title"] = a.title;
                    return Done();
                };
                app.McpGitStart(s, params, resp, deferred, isDeferred);
            });
    }
    {
        McpMeta m = GitM("gh_pr_checkout", "プルリクエストのブランチを手元へ持ってきて切り替える（gh pr checkout。作業ツリーが変わる）。dryRun:true で変わるファイルを確かめられる。",
                         "gh pr checkout プルリクエスト チェックアウト 手元 試す", McpEffect::Guarded, 180000, true, true,
                         {PI("number", "PR 番号", "1", "999999", nullptr, true), kDry(), kBg()});
        app.McpDefine("gh_pr_checkout", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
                const int number = RequireNumber(params, "number");
                const bool dry = params.value("dryRun", false);
                const std::string sceneRel = SceneRelOf(app.m_editorCtx ? app.m_editorCtx->currentScenePath : std::string(), app.Sub<ProjectState>().projectInfo.rootDir);
                McpGitJobSpec s;
                s.method     = method;
                s.label      = "MCP: PR をチェックアウト";
                s.treeChange = true;
                s.network    = true;
                s.task = [root, number, dry, sceneRel](json& d, const GitRunOptions& opt) -> GitResult
                {
                    if (dry)
                    {
                        const auto r = ghclient::PrView(root, number, Co(root, opt));
                        if (!r.ok) return FromGh(r, d);
                        json would = json::array();
                        for (const auto& f : r.value.files) would.push_back({{"path", f.path}, {"status", "M"}});
                        FillDry(d, would, sceneRel, "PR が変えるファイル（ブランチを切り替えると現在との差になる）");
                        d["head"] = r.value.headRef;
                        return Done();
                    }
                    d["number"] = number;
                    const GitResult r = ghclient::PrCheckout(root, number, "", opt);
                    d["branch"] = GitIntegration::CurrentBranch(root);
                    return r;
                };
                app.McpGitStart(s, params, resp, deferred, isDeferred);
            });
    }
    {
        McpMeta m = GitM("gh_pr_merge", "プルリクエストをマージする（外向き・取り消せない）。CI が通っているか gh_pr_view で確かめてから。リモートのブランチは消さない。",
                         "gh pr merge プルリクエスト マージ 取り込む", McpEffect::Guarded, 180000, true, false,
                         {PI("number", "PR 番号", "1", "999999", nullptr, true), PE("method", "merge|squash|rebase", "\"merge\"", "マージの方法")});
        app.McpDefine("gh_pr_merge", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
                const int number = RequireNumber(params, "number");
                const std::string mm = params.value("method", std::string("merge"));
                McpGitJobSpec s;
                s.method  = method;
                s.label   = "MCP: PR をマージ";
                s.network = true;
                s.task = [root, number, mm](json& d, const GitRunOptions& opt) -> GitResult
                {
                    const auto r = ghclient::PrMerge(root, number, mm == "squash" ? ghclient::MergeMethod::Squash : mm == "rebase" ? ghclient::MergeMethod::Rebase : ghclient::MergeMethod::Merge, Co(root, opt));
                    if (!r.ok) return FromGh(r, d);
                    d["number"] = number;
                    d["merged"] = true;
                    d["detail"] = Clip(r.value, 500);
                    return Done();
                };
                app.McpGitStart(s, params, resp, deferred, isDeferred);
            });
    }
    {
        McpMeta m = GitM("gh_pr_comment", "プルリクエストへコメントを書く（公開される）。",
                         "gh pr comment コメント プルリクエスト 返信", McpEffect::Guarded, 180000, true, false,
                         {PI("number", "PR 番号", "1", "999999", nullptr, true), PS("body", "コメント本文", true)});
        app.McpDefine("gh_pr_comment", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
                const int number = RequireNumber(params, "number");
                const std::string body = RequireStr(params, "body");
                McpGitJobSpec s;
                s.method  = method;
                s.label   = "MCP: PR へコメント";
                s.network = true;
                s.task = [root, number, body](json& d, const GitRunOptions& opt) -> GitResult
                {
                    const auto r = ghclient::PrComment(root, number, body, Co(root, opt));
                    if (!r.ok) return FromGh(r, d);
                    d["url"] = r.value;
                    return Done();
                };
                app.McpGitStart(s, params, resp, deferred, isDeferred);
            });
    }
    {
        McpMeta m = GitM("gh_issue_list", "Issue の一覧: {issues[{number,title,author,state,labels,assignees,commentCount,url}]}。",
                         "gh issue list イシュー 課題 一覧 バグ報告", McpEffect::Read, 120000, true, false,
                         {PE("filter", "open|mine|closed|all", "\"open\"", "open: 開いている / mine: 自分に割り当て / closed / all"), PS("label", "このラベルだけ"), PI("limit", "最大件数", "1", "100", "30")});
        app.McpDefine("gh_issue_list", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
                const std::string f = params.value("filter", std::string("open"));
                const std::string label = params.value("label", std::string());
                const int limit = std::clamp(params.value("limit", 30), 1, 100);
                McpGitJobSpec s;
                s.method  = method;
                s.label   = "MCP: Issue の一覧";
                s.network = true;
                s.task = [root, f, label, limit](json& d, const GitRunOptions& opt) -> GitResult
                {
                    const ghclient::IssueFilter fl = f == "mine" ? ghclient::IssueFilter::Mine : f == "closed" ? ghclient::IssueFilter::Closed : f == "all" ? ghclient::IssueFilter::All : ghclient::IssueFilter::Open;
                    const auto r = ghclient::IssueList(root, fl, label, limit, Co(root, opt));
                    if (!r.ok) return FromGh(r, d);
                    json arr = json::array();
                    for (const auto& i : r.value) arr.push_back(IssueJson(i));
                    d["issues"] = arr;
                    return Done();
                };
                app.McpGitStart(s, params, resp, deferred, isDeferred);
            });
    }
    {
        McpMeta m = GitM("gh_issue_create", "GitHub の Issue を作る（公開される。外向きの操作で取り消せない）。",
                         "gh issue create イシュー 作成 課題 バグ報告 起票", McpEffect::Guarded, 180000, true, false,
                         {PS("title", "題", true), PS("body", "本文"), PA("labels", "ラベル（文字列かカンマ区切り / 配列）")});
        app.McpDefine("gh_issue_create", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
                const std::string title = RequireStr(params, "title");
                const std::string body = params.value("body", std::string());
                std::string labels;
                for (const std::string& l : StrList(params, "labels", true)) { if (!labels.empty()) labels += ","; labels += l; }
                McpGitJobSpec s;
                s.method  = method;
                s.label   = "MCP: Issue 作成";
                s.network = true;
                s.task = [root, title, body, labels](json& d, const GitRunOptions& opt) -> GitResult
                {
                    const auto r = ghclient::IssueCreate(root, title, body, labels, Co(root, opt));
                    if (!r.ok) return FromGh(r, d);
                    d["url"] = r.value;
                    return Done();
                };
                app.McpGitStart(s, params, resp, deferred, isDeferred);
            });
    }
    {
        McpMeta m = GitM("gh_issue_comment", "Issue へコメントを書く（公開される）。",
                         "gh issue comment イシュー コメント 返信", McpEffect::Guarded, 180000, true, false,
                         {PI("number", "Issue 番号", "1", "999999", nullptr, true), PS("body", "コメント本文", true)});
        app.McpDefine("gh_issue_comment", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
                const int number = RequireNumber(params, "number");
                const std::string body = RequireStr(params, "body");
                McpGitJobSpec s;
                s.method  = method;
                s.label   = "MCP: Issue へコメント";
                s.network = true;
                s.task = [root, number, body](json& d, const GitRunOptions& opt) -> GitResult
                {
                    const auto r = ghclient::IssueComment(root, number, body, Co(root, opt));
                    if (!r.ok) return FromGh(r, d);
                    d["url"] = r.value;
                    return Done();
                };
                app.McpGitStart(s, params, resp, deferred, isDeferred);
            });
    }
    {
        McpMeta m = GitM("gh_issue_close", "Issue を閉じる（comment を付けられる）。",
                         "gh issue close イシュー 閉じる クローズ 完了", McpEffect::Guarded, 180000, true, false,
                         {PI("number", "Issue 番号", "1", "999999", nullptr, true), PS("comment", "閉じるときのコメント")});
        app.McpDefine("gh_issue_close", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
                const int number = RequireNumber(params, "number");
                const std::string comment = params.value("comment", std::string());
                McpGitJobSpec s;
                s.method  = method;
                s.label   = "MCP: Issue を閉じる";
                s.network = true;
                s.task = [root, number, comment](json& d, const GitRunOptions& opt) -> GitResult
                {
                    const auto r = ghclient::IssueClose(root, number, comment, Co(root, opt));
                    if (!r.ok) return FromGh(r, d);
                    d["number"] = number;
                    d["closed"] = true;
                    return Done();
                };
                app.McpGitStart(s, params, resp, deferred, isDeferred);
            });
    }
    {
        McpMeta m = GitM("gh_run_list", "GitHub Actions の実行の一覧: {runs[{runId,workflow,status,conclusion,state,branch,sha,url}]}。失敗の原因は gh_run_log。",
                         "gh run list actions CI ワークフロー 実行 ビルド結果", McpEffect::Read, 120000, true, false,
                         {PS("branch", "このブランチだけ"), PI("limit", "最大件数", "1", "100", "20")});
        m.next = {{"gh_run_log", "失敗したジョブのログの末尾"}};
        app.McpDefine("gh_run_list", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
                const std::string branch = params.value("branch", std::string());
                const int limit = std::clamp(params.value("limit", 20), 1, 100);
                McpGitJobSpec s;
                s.method  = method;
                s.label   = "MCP: Actions の一覧";
                s.network = true;
                s.task = [root, branch, limit](json& d, const GitRunOptions& opt) -> GitResult
                {
                    const auto r = ghclient::RunList(root, branch, limit, Co(root, opt));
                    if (!r.ok) return FromGh(r, d);
                    json arr = json::array();
                    for (const auto& x : r.value) arr.push_back(RunJson(x));
                    d["runs"] = arr;
                    return Done();
                };
                app.McpGitStart(s, params, resp, deferred, isDeferred);
            });
    }
    {
        McpMeta m = GitM("gh_run_log", "実行のジョブ一覧と、失敗したジョブのログの末尾: {jobs[{name,status,conclusion}], logTail}。",
                         "gh run log actions ログ 失敗 CI 原因 エラー", McpEffect::Read, 120000, true, false,
                         {PI("runId", "run id（gh_run_list の runId）", "1", "9223372036854775807", nullptr, true), PI("lines", "ログの末尾の行数（既定 120）", "10", "500", "120")});
        app.McpDefine("gh_run_log", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
                const std::int64_t runId = params.value("runId", static_cast<std::int64_t>(0));
                if (runId <= 0) { McpError e(McpErr::InvalidParam, "missing or invalid 'runId'", "gh_run_list の runId を渡す"); e.name = "E_MISSING_PARAM"; throw e; }
                const int lines = std::clamp(params.value("lines", 120), 10, 500);
                McpGitJobSpec s;
                s.method  = method;
                s.label   = "MCP: Actions のログ";
                s.network = true;
                s.task = [root, runId, lines](json& d, const GitRunOptions& opt) -> GitResult
                {
                    const auto jobs = ghclient::RunJobs(root, runId, Co(root, opt));
                    if (!jobs.ok) return FromGh(jobs, d);
                    json arr = json::array();
                    for (const auto& j : jobs.value) arr.push_back({{"jobId", j.databaseId}, {"name", j.name}, {"status", j.status}, {"conclusion", j.conclusion}, {"state", CheckName(j.state)}});
                    d["jobs"] = arr;
                    const auto log = ghclient::RunFailedLogTail(root, runId, lines, Co(root, opt));
                    if (log.ok) d["logTail"] = log.value;
                    else d["logNote"] = log.error;
                    return Done();
                };
                app.McpGitStart(s, params, resp, deferred, isDeferred);
            });
    }
    {
        McpMeta m = GitM("gh_run_rerun", "Actions の実行をやり直す（failedOnly:true で失敗したジョブだけ）。GitHub 側で新しい実行が始まる。",
                         "gh run rerun actions やり直し 再実行 CI", McpEffect::Guarded, 180000, true, false,
                         {PI("runId", "run id", "1", "9223372036854775807", nullptr, true), PB("failedOnly", "true: 失敗したジョブだけ")});
        app.McpDefine("gh_run_rerun", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
                const std::int64_t runId = params.value("runId", static_cast<std::int64_t>(0));
                if (runId <= 0) { McpError e(McpErr::InvalidParam, "missing or invalid 'runId'", "gh_run_list の runId を渡す"); e.name = "E_MISSING_PARAM"; throw e; }
                const bool failedOnly = params.value("failedOnly", false);
                McpGitJobSpec s;
                s.method  = method;
                s.label   = "MCP: Actions をやり直す";
                s.network = true;
                s.task = [root, runId, failedOnly](json& d, const GitRunOptions& opt) -> GitResult
                {
                    const auto r = ghclient::RunRerun(root, runId, failedOnly, Co(root, opt));
                    if (!r.ok) return FromGh(r, d);
                    d["runId"] = runId;
                    d["rerun"] = true;
                    return Done();
                };
                app.McpGitStart(s, params, resp, deferred, isDeferred);
            });
    }
    {
        McpMeta m = GitM("gh_release_list", "リリースの一覧: {releases[{tag,name,isDraft,isPrerelease,isLatest,publishedAt,url}]}。",
                         "gh release list リリース 一覧 バージョン 配布", McpEffect::Read, 120000, true, false,
                         {PI("limit", "最大件数", "1", "100", "20")});
        app.McpDefine("gh_release_list", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
                const int limit = std::clamp(params.value("limit", 20), 1, 100);
                McpGitJobSpec s;
                s.method  = method;
                s.label   = "MCP: リリースの一覧";
                s.network = true;
                s.task = [root, limit](json& d, const GitRunOptions& opt) -> GitResult
                {
                    const auto r = ghclient::ReleaseList(root, limit, Co(root, opt));
                    if (!r.ok) return FromGh(r, d);
                    json arr = json::array();
                    for (const auto& x : r.value) arr.push_back(ReleaseJson(x));
                    d["releases"] = arr;
                    return Done();
                };
                app.McpGitStart(s, params, resp, deferred, isDeferred);
            });
    }
    {
        McpMeta m = GitM("gh_release_create", "リリースを作る（公開される。取り消せない）。draft:true なら下書き。タグは同名があれば作らない。対象のコミットはリモートに push 済みであること。assetDir を渡すとそのフォルダを zip にして添付する。",
                         "gh release create リリース 公開 タグ 配布 発行", McpEffect::Guarded, 180000, true, true,
                         {PS("tag", "タグ名（例 v1.2.0）", true), PS("title", "リリースの題（省略でタグ名）"), PS("notes", "リリースノート（省略で GitHub の自動生成）"),
                          PS("target", "対象のコミット（省略で今の HEAD）"), PB("draft", "true: 下書き（公開しない）"), PB("prerelease", "true: プレリリース"),
                          PS("assetDir", "zip にして添付するフォルダの絶対パス（プロジェクトの中か、ビルドの出力先の中だけ）。結果の assets に対象・ファイル数・合計サイズが載る"), kDry(), kBg()});
        app.McpDefine("gh_release_create", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
                ghclient::ReleaseCreateArgs a;
                a.tag        = RequireStr(params, "tag");
                a.title      = params.value("title", a.tag);
                a.notes      = params.value("notes", std::string());
                a.target     = params.value("target", std::string());
                a.draft      = params.value("draft", false);
                a.prerelease = params.value("prerelease", false);
                std::string assetDir = params.value("assetDir", std::string());
                // 添付できるのはプロジェクトの中か、ビルドの出力先の中だけ（任意の場所は断る）
                if (!assetDir.empty())
                    assetDir = RequireReleaseAssetDir(assetDir, app.Sub<ProjectState>().projectInfo.rootDir, app.m_editorCtx ? app.m_editorCtx->buildConfig.outputDir : std::string());
                const bool dry = params.value("dryRun", false);
                McpGitJobSpec s;
                s.method  = method;
                s.label   = "MCP: リリースを作る";
                s.network = true;
                s.task = [root, a, assetDir, dry](json& d, const GitRunOptions& opt) mutable -> GitResult
                {
                    // 添付するフォルダの対象・ファイル数・合計サイズ（承認の判断材料。実行結果にも載せる）
                    json assets = nullptr;
                    if (!assetDir.empty())
                    {
                        std::uint64_t bytes = 0; int files = 0;
                        std::error_code ec;
                        for (fs::recursive_directory_iterator it(fs::path(PathResolver::Utf8ToWide(assetDir)), fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec))
                        {
                            std::error_code e2;
                            if (!it->is_regular_file(e2)) continue;
                            ++files;
                            bytes += static_cast<std::uint64_t>(it->file_size(e2));
                        }
                        assets = {{"path", assetDir}, {"fileCount", files}, {"totalBytes", bytes}};
                        d["assets"] = assets;
                    }
                    if (dry)
                    {
                        d["dryRun"] = true;
                        d["executed"] = false;
                        d["tag"] = a.tag;
                        d["draft"] = a.draft;
                        d["note"] = "実行すると、タグ " + a.tag + " のリリースを作る（公開される・取り消せない）" +
                                    (assets.is_null() ? std::string() : "。assets のフォルダを zip にして添付する");
                        return Done();
                    }
                    const auto conflict = ghclient::ReleaseTagConflict(root, a.tag, Co(root, opt));
                    if (!conflict.ok) return FromGh(conflict, d);
                    if (!conflict.value.empty())
                    {
                        SetTaskError(d, "E_INVALID_PARAM", McpErr::InvalidParam, "release tag already exists: " + a.tag, "別のタグ名にする（gh_release_list で既存を確かめる）",
                                     conflict.value, {MakeMcpFix("gh_release_list", json::object(), "既存のリリースを確かめる")});
                        return Done(false);
                    }
                    if (a.target.empty())
                    {
                        const auto t = ghclient::ResolveReleaseTarget(root, Co(root, opt));
                        if (t.ok && !t.value.onRemote)
                        {
                            SetTaskError(d, "E_NON_FAST_FORWARD", McpErr::ModeConflict, "the release target commit is not on the remote yet",
                                         "git_push で送ってからリリースを作る", "リリースの対象コミットがリモートに無い",
                                         {MakeMcpFix("git_push", json::object(), "対象のコミットをリモートへ送る")});
                            return Done(false);
                        }
                        if (t.ok && t.value.dirty) d["warning"] = "未コミットの変更がある（リリースには含まれない）";
                    }
                    fs::path zip;
                    if (!assetDir.empty())
                    {
                        std::string safe = a.tag;
                        for (char& c : safe) if (!std::isalnum(static_cast<unsigned char>(c)) && c != '.' && c != '-' && c != '_') c = '_';
                        std::error_code ec;
                        zip = fs::temp_directory_path(ec) / ("uno_release_" + safe + ".zip");
                        const auto z = ghclient::BuildReleaseZip(assetDir, zip.string(), Co(root, opt));
                        if (!z.ok) return FromGh(z, d);
                        a.assetPath = zip.string();
                        d["assetBytes"] = z.value;
                    }
                    const auto r = ghclient::ReleaseCreate(root, a, Co(root, opt));
                    if (!zip.empty()) { std::error_code ec; fs::remove(zip, ec); }   // 自分が作った一時の zip 1 個だけ消す
                    if (!r.ok) return FromGh(r, d);
                    d["tag"] = a.tag;
                    d["url"] = r.value;
                    d["draft"] = a.draft;
                    return Done();
                };
                app.McpGitStart(s, params, resp, deferred, isDeferred);
            });
    }
}

} // namespace dx12e
