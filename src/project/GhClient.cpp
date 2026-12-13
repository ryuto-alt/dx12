#include "project/GhClient.h"
#include "core/VirtualGuard.h"   // 仮想入力モード中は ShellExecute を実行しない

#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <filesystem>

namespace dx12e::ghclient
{
namespace fs = std::filesystem;
namespace
{

std::wstring ToWide(const std::string& s)
{
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}
std::string ToUtf8(const std::wstring& w)
{
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::string Trim(std::string s)
{
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ' || s.back() == '\t')) s.pop_back();
    size_t b = 0;
    while (b < s.size() && (s[b] == '\n' || s[b] == '\r' || s[b] == ' ' || s[b] == '\t')) ++b;
    return s.substr(b);
}

// 画面に出す理由（stderr の先頭 300 文字ほど。UTF-8 の途中で切らない）
std::string Summarize(const GitResult& r)
{
    std::string t = Trim(!r.err.empty() ? r.err : r.output);
    if (r.exitCode == kGitExitTimeout)   return "時間切れです";
    if (r.exitCode == kGitExitCancelled) return "中止しました";
    if (t.size() > 300)
    {
        size_t k = 300;
        while (k > 0 && (static_cast<unsigned char>(t[k]) & 0xC0) == 0x80) --k;
        t = t.substr(0, k) + "...";
    }
    return t;
}

template <class T>
Result<T> Fail(const GitResult& r)
{
    Result<T> res;
    res.ok       = false;
    res.detail   = Summarize(r);
    res.exitCode = r.exitCode;
    res.kind     = ClassifyGhError(r.exitCode, !r.err.empty() ? r.err : r.output);
    if (res.kind == GhErrorKind::None) res.kind = GhErrorKind::Other;
    if (r.exitCode == kGitExitTimeout || r.exitCode == kGitExitCancelled) { res.error = res.detail; res.kind = GhErrorKind::Other; }
    else if (res.kind == GhErrorKind::Other) res.error = "GitHub CLI のエラー: " + res.detail;
    else res.error = GhErrorHint(res.kind);
    return res;
}
template <class T>
Result<T> FailMsg(const std::string& msg, GhErrorKind kind = GhErrorKind::Other)
{
    Result<T> res;
    res.ok = false; res.error = msg; res.kind = kind;
    return res;
}

GitRunOptions ReadOpt(const CallOptions& o, int timeoutMs = 45000)
{
    GitRunOptions g;
    g.timeoutMs = (o.readTimeoutMs > 0 && o.readTimeoutMs < timeoutMs) ? o.readTimeoutMs : timeoutMs;
    g.cancel    = o.cancel;
    g.onOutput  = o.onOutput;
    return g;
}
GitRunOptions WriteOpt(const CallOptions& o, const std::string& stdinData = {})
{
    GitRunOptions g;
    g.timeoutMs = o.writeTimeoutMs > 0 ? o.writeTimeoutMs : 0;   // 書き込み系は既定で時間制限なし（キャンセルで止める）。MCP は上限を渡す
    g.cancel    = o.cancel;
    g.onOutput  = o.onOutput;
    g.stdinData = stdinData;
    return g;
}

// 出力の最後の https の行（gh は作成した URL を最後に出す）
std::string LastUrl(const std::string& out)
{
    std::string last;
    size_t pos = 0;
    while (pos < out.size())
    {
        size_t e = out.find('\n', pos);
        if (e == std::string::npos) e = out.size();
        std::string line = Trim(out.substr(pos, e - pos));
        if (line.compare(0, 8, "https://") == 0) last = line;
        pos = e + 1;
    }
    return last;
}

const char* kPrFields   = "number,title,author,headRefName,baseRefName,isDraft,reviewDecision,statusCheckRollup,updatedAt,url,state,isCrossRepository";
const char* kPrViewFields = "number,title,body,author,headRefName,baseRefName,isDraft,isCrossRepository,reviewDecision,statusCheckRollup,updatedAt,url,state,"
                            "reviews,comments,files,additions,deletions,mergeable,mergeStateStatus,reviewRequests";
const char* kIssueFields = "number,title,author,labels,assignees,state,updatedAt,url,comments";
const char* kIssueViewFields = "number,title,body,author,labels,assignees,state,updatedAt,url,comments";
const char* kRunFields  = "databaseId,displayTitle,workflowName,status,conclusion,headBranch,headSha,event,createdAt,startedAt,updatedAt,url,attempt";
const char* kRelFields  = "tagName,name,isDraft,isPrerelease,isLatest,publishedAt,createdAt";

// 読み取りの共通形: gh <args> を実行し、parse で解析する
template <class T, class Parse>
Result<T> ReadJson(const std::string& workDir, const std::vector<std::string>& args, const CallOptions& o, Parse parse, bool useRepo = true)
{
    const GitResult r = GitIntegration::RunGhArgs(workDir, useRepo ? WithRepoArg(args, o.repo) : args, ReadOpt(o));
    if (!r.ok()) return Fail<T>(r);
    Result<T> res;
    std::string perr;
    if (!parse(r.out, res.value, &perr)) return FailMsg<T>("GitHub の応答を読めませんでした（" + perr + "）");
    res.ok = true;
    return res;
}

// 書き込みの共通形: 成功したら出力の最後の URL（無ければ出力の要約）を返す
Result<std::string> WriteUrl(const std::string& workDir, const std::vector<std::string>& args, const CallOptions& o,
                             const std::string& stdinData = {})
{
    const GitResult r = GitIntegration::RunGhArgs(workDir, WithRepoArg(args, o.repo), WriteOpt(o, stdinData));
    if (!r.ok()) return Fail<std::string>(r);
    Result<std::string> res;
    res.ok = true;
    res.value = LastUrl(r.out);
    if (res.value.empty()) res.value = LastUrl(r.err);
    if (res.value.empty()) res.value = Trim(r.out);
    return res;
}

// シンボリックリンク / ジャンクション（std::filesystem が junction を directory と報告する場合があるので、リパースタグを直接見る）。
// OneDrive のオンデマンドなど、リンクではないリパースポイントは対象外。
bool IsLinkReparsePoint(const fs::path& p)
{
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(p.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    FindClose(h);
    if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
    return fd.dwReserved0 == IO_REPARSE_TAG_SYMLINK || fd.dwReserved0 == IO_REPARSE_TAG_MOUNT_POINT;
}

} // namespace

// ---------------------------------------------------------------- 環境・アカウント
bool IsGhAvailable() { return !GitIntegration::ResolveExecutable("gh").empty(); }

Result<std::vector<GhAccount>> AuthStatus(const std::string& workDir)
{
    CallOptions o;
    GitRunOptions g = ReadOpt(o, 20000);
    const GitResult r = GitIntegration::RunGhArgs(workDir, { "auth", "status", "--json", "hosts" }, g);
    Result<std::vector<GhAccount>> res;
    if (!r.out.empty() && ParseAuthStatus(r.out, res.value, nullptr))
    {
        res.ok = true;
        if (res.value.empty()) { res.kind = GhErrorKind::NotLoggedIn; res.error = GhErrorHint(res.kind); }
        return res;
    }
    // --json を知らない古い gh: gh api user でログイン名だけ取る
    if (ClassifyGhError(r.exitCode, !r.err.empty() ? r.err : r.output) == GhErrorKind::OldGh)
    {
        const GitResult u = GitIntegration::RunGhArgs(workDir, { "api", "user", "--jq", ".login" }, ReadOpt(o, 20000));
        const std::string login = Trim(u.out);
        if (u.ok() && !login.empty())
        {
            GhAccount a;
            a.host = "github.com"; a.login = login; a.state = "success"; a.active = true;
            res.value.push_back(std::move(a));
            res.ok = true;
            return res;
        }
        if (!u.ok()) return Fail<std::vector<GhAccount>>(u);
    }
    // 未ログインで非 0 のとき
    Result<std::vector<GhAccount>> f = Fail<std::vector<GhAccount>>(r);
    if (f.kind == GhErrorKind::Other && r.exitCode > 0) { f.kind = GhErrorKind::NotLoggedIn; f.error = GhErrorHint(f.kind); }
    return f;
}

Result<GhRepo> RepoView(const std::string& workDir, const CallOptions& o)
{
    std::vector<std::string> args = { "repo", "view" };
    if (!o.repo.empty()) args.push_back(o.repo);   // repo view は -R ではなく位置引数で対象を取る
    args.push_back("--json"); args.push_back("nameWithOwner,description,visibility,isPrivate,defaultBranchRef,url,homepageUrl");
    return ReadJson<GhRepo>(workDir, args, o,
        [](std::string_view s, GhRepo& v, std::string* e) { return ParseRepoView(s, v, e); }, false);
}

Result<std::string> AuthSwitch(const std::string& workDir, const std::string& user, const std::string& host)
{
    if (!gitparse::IsSafeGitArgument(user) || !gitparse::IsSafeGitArgument(host))
        return FailMsg<std::string>("アカウント名が正しくありません");
    CallOptions o;
    const GitResult r = GitIntegration::RunGhArgs(workDir, { "auth", "switch", "--hostname", host, "--user", user }, ReadOpt(o, 30000));
    if (!r.ok()) return Fail<std::string>(r);
    GitIntegration::InvalidateGitHubUserCache();
    Result<std::string> res; res.ok = true; res.value = user;
    return res;
}

GitResult LoginInConsole(const std::atomic<bool>& abortFlag)
{
    GitResult r = GitIntegration::LoginAndWait(abortFlag);
    GitIntegration::InvalidateGitHubUserCache();
    return r;
}

std::string AuthTokenEnvName()
{
    for (const wchar_t* n : { L"GH_TOKEN", L"GITHUB_TOKEN" })
        if (GetEnvironmentVariableW(n, nullptr, 0) > 0) return ToUtf8(n);
    return {};
}

// ---------------------------------------------------------------- プルリクエスト
Result<std::vector<GhPr>> PrList(const std::string& workDir, PrFilter filter, const std::string& state, int limit, const CallOptions& o)
{
    std::vector<std::string> args = { "pr", "list", "--state", state.empty() ? "open" : state, "--limit", std::to_string(limit), "--json", kPrFields };
    if (filter == PrFilter::Mine)            { args.push_back("--author"); args.push_back("@me"); }
    if (filter == PrFilter::ReviewRequested) { args.push_back("--search"); args.push_back("review-requested:@me"); }
    return ReadJson<std::vector<GhPr>>(workDir, args, o,
        [](std::string_view s, std::vector<GhPr>& v, std::string* e) { return ParsePrList(s, v, e); });
}

Result<GhPr> PrView(const std::string& workDir, int number, const CallOptions& o)
{
    return ReadJson<GhPr>(workDir, { "pr", "view", std::to_string(number), "--json", kPrViewFields }, o,
        [](std::string_view s, GhPr& v, std::string* e) { return ParsePrView(s, v, e); });
}

Result<PrDraft> PrDraftForCurrentBranch(const std::string& workDir, const std::string& baseIn, const CallOptions& o)
{
    std::string base = baseIn;
    if (base.empty())
    {
        Result<GhRepo> repo = RepoView(workDir, o);
        if (!repo.ok) return FailMsg<PrDraft>(repo.error, repo.kind);
        base = repo.value.defaultBranch;
    }
    const std::string branch = GitIntegration::CurrentBranch(workDir);
    if (branch.empty()) return FailMsg<PrDraft>("ブランチを切り替えてから作成してください（detached HEAD です）");
    if (!gitparse::IsSafeGitArgument(base)) return FailMsg<PrDraft>("ブランチ名が正しくありません");

    // origin/<base> があればそれと比べる（ローカルの base が古くても正しい差になる）
    std::string range = "origin/" + base + "..HEAD";
    GitResult r = GitIntegration::RunGitArgs(workDir, { "log", range, "--format=%s", "--reverse", "--max-count=200" }, ReadOpt(o, 20000));
    if (!r.ok())
    {
        range = base + "..HEAD";
        r = GitIntegration::RunGitArgs(workDir, { "log", range, "--format=%s", "--reverse", "--max-count=200" }, ReadOpt(o, 20000));
    }
    std::vector<std::string> subjects;
    if (r.ok())
    {
        size_t pos = 0;
        while (pos < r.out.size())
        {
            size_t e = r.out.find('\n', pos);
            if (e == std::string::npos) e = r.out.size();
            std::string line = Trim(r.out.substr(pos, e - pos));
            if (!line.empty()) subjects.push_back(std::move(line));
            pos = e + 1;
        }
    }
    Result<PrDraft> res;
    res.ok = true;
    res.value = BuildPrDraft(branch, subjects);
    return res;
}

// git config の値（無ければ空）
static std::string GitConfig(const std::string& workDir, const std::string& key)
{
    const GitResult r = GitIntegration::RunGitArgs(workDir, { "config", "--get", key }, ReadOpt(CallOptions{}, 10000));
    return r.ok() ? Trim(r.out) : std::string();
}

Result<PrTarget> PrResolveTarget(const std::string& workDir, const std::string& baseIn, const CallOptions& o)
{
    PrTarget t;
    t.branch = GitIntegration::CurrentBranch(workDir);
    if (t.branch.empty()) return FailMsg<PrTarget>("detached HEAD のためプルリクエストを作れません");
    Result<GhRepo> repo = RepoView(workDir, o);
    if (!repo.ok) return FailMsg<PrTarget>(repo.error, repo.kind);
    t.repo = repo.value.nameWithOwner;
    t.base = baseIn.empty() ? repo.value.defaultBranch : baseIn;
    if (!gitparse::IsSafeGitArgument(t.base) || !gitparse::IsSafeGitArgument(t.branch))
        return FailMsg<PrTarget>("ブランチ名が正しくありません");

    const GitResult rv = GitIntegration::RunGitArgs(workDir, { "remote", "-v" }, ReadOpt(o, 10000));
    if (!rv.ok()) return Fail<PrTarget>(rv);
    const std::vector<GitRemote> remotes = ParseRemoteV(rv.out);

    // push 先: ブランチ個別 > remote.pushDefault > ブランチの追跡元 > 取り込み先のリポジトリに対応する remote
    auto known = [&](const std::string& n) { return !n.empty() && n != "." && std::any_of(remotes.begin(), remotes.end(), [&](const GitRemote& r) { return r.name == n; }); };
    std::string remote = GitConfig(workDir, "branch." + t.branch + ".pushRemote");
    if (!known(remote)) remote = GitConfig(workDir, "remote.pushDefault");
    if (!known(remote)) remote = GitConfig(workDir, "branch." + t.branch + ".remote");
    if (!known(remote)) remote = FindRemoteForRepo(remotes, t.repo);
    if (!known(remote))
        return FailMsg<PrTarget>("宛先のリポジトリ（" + t.repo + "）に対応する remote が見つかりません");
    t.remote = remote;
    for (const GitRemote& r : remotes) if (r.name == remote) t.headRepo = RepoFromRemoteUrl(r.url);
    if (t.headRepo.empty()) return FailMsg<PrTarget>("push 先の remote（" + remote + "）が GitHub ではありません");
    t.head = BuildHeadArg(t.repo, t.headRepo, t.branch);
    if (!t.fork() && t.branch == t.base) return FailMsg<PrTarget>("今のブランチが取り込み先と同じです");
    return Result<PrTarget>{ true, GhErrorKind::None, {}, {}, 0, t };
}

Result<PrCreated> PrCreate(const std::string& workDir, const PrCreateArgs& a, const CallOptions& o)
{
    if (a.title.empty()) return FailMsg<PrCreated>("タイトルを入力してください");
    Result<PrTarget> tr = PrResolveTarget(workDir, a.base, o);   // 実行の直前にブランチ・宛先を取り直す
    if (!tr.ok) return FailMsg<PrCreated>(tr.error, tr.kind);
    const PrTarget& t = tr.value;
    if (!a.expectBranch.empty() && a.expectBranch != t.branch)
        return FailMsg<PrCreated>("ブランチが「" + a.expectBranch + "」から「" + t.branch + "」に変わっています。もう一度開いてください");

    // 未プッシュなら先にプッシュする（既にあれば "Everything up-to-date" で何も起きない）
    GitRunOptions net = GitIntegration::NetworkOptions(o.cancel, o.onOutput);
    const GitResult push = GitIntegration::RunGitArgs(workDir, { "push", "-u", t.remote, "HEAD" }, net);
    if (!push.ok())
    {
        Result<PrCreated> f = FailMsg<PrCreated>("プッシュに失敗しました: " + Fail<std::string>(push).error);
        f.exitCode = push.exitCode;
        return f;
    }

    CallOptions o2 = o;
    o2.repo = t.repo;
    std::vector<std::string> args = { "pr", "create", "--title", a.title, "--body-file", "-", "--base", t.base, "--head", t.head };
    if (a.draft) args.push_back("--draft");
    if (!a.reviewers.empty()) { args.push_back("--reviewer"); args.push_back(a.reviewers); }
    Result<std::string> w = WriteUrl(workDir, args, o2, a.body);
    if (!w.ok)
    {
        Result<PrCreated> f = FailMsg<PrCreated>(w.error, w.kind);
        f.detail = w.detail; f.exitCode = w.exitCode;
        return f;
    }
    Result<PrCreated> res;
    res.ok = true;
    res.value.url = w.value;
    res.value.target = t;
    return res;
}

GitResult PrCheckout(const std::string& workDir, int number, const std::string& repo, const GitRunOptions& opt)
{
    return GitIntegration::RunGhArgs(workDir, WithRepoArg({ "pr", "checkout", std::to_string(number) }, repo), opt);
}

Result<std::string> PrMerge(const std::string& workDir, int number, MergeMethod method, const CallOptions& o)
{
    std::vector<std::string> args = { "pr", "merge", std::to_string(number),
        method == MergeMethod::Squash ? "--squash" : method == MergeMethod::Rebase ? "--rebase" : "--merge" };
    const GitResult r = GitIntegration::RunGhArgs(workDir, WithRepoArg(args, o.repo), WriteOpt(o));
    if (!r.ok()) return Fail<std::string>(r);
    Result<std::string> res; res.ok = true; res.value = Trim(r.out + r.err);
    return res;
}

Result<std::string> DeleteRemoteBranch(const std::string& workDir, const std::string& repo, const std::string& branch, const CallOptions& o)
{
    if (branch.empty() || !gitparse::IsSafeGitArgument(branch)) return FailMsg<std::string>("ブランチ名が正しくありません");
    const GitResult rv = GitIntegration::RunGitArgs(workDir, { "remote", "-v" }, ReadOpt(o, 10000));
    if (!rv.ok()) return Fail<std::string>(rv);
    const std::string remote = FindRemoteForRepo(ParseRemoteV(rv.out), repo);
    if (remote.empty()) return FailMsg<std::string>("リポジトリ（" + repo + "）に対応する remote が見つかりません");
    const GitResult r = GitIntegration::RunGitArgs(workDir, { "push", remote, "--delete", branch }, GitIntegration::NetworkOptions(o.cancel, o.onOutput));
    if (!r.ok()) return Fail<std::string>(r);
    Result<std::string> res; res.ok = true; res.value = remote + "/" + branch;
    return res;
}

Result<bool> HasUncommittedChanges(const std::string& workDir, const CallOptions& o)
{
    const GitResult r = GitIntegration::RunGitArgs(workDir, { "status", "--porcelain", "--untracked-files=no" }, ReadOpt(o, 20000));
    if (!r.ok()) return Fail<bool>(r);
    Result<bool> res; res.ok = true; res.value = !Trim(r.out).empty();
    return res;
}

Result<std::string> PrComment(const std::string& workDir, int number, const std::string& body, const CallOptions& o)
{
    if (Trim(body).empty()) return FailMsg<std::string>("コメントを入力してください");
    return WriteUrl(workDir, { "pr", "comment", std::to_string(number), "--body-file", "-" }, o, body);
}

// ---------------------------------------------------------------- Issue
Result<std::vector<GhIssue>> IssueList(const std::string& workDir, IssueFilter filter, const std::string& label, int limit, const CallOptions& o)
{
    const char* state = filter == IssueFilter::Closed ? "closed" : filter == IssueFilter::All ? "all" : "open";
    std::vector<std::string> args = { "issue", "list", "--state", state, "--limit", std::to_string(limit), "--json", kIssueFields };
    if (filter == IssueFilter::Mine) { args.push_back("--assignee"); args.push_back("@me"); }
    if (!label.empty() && gitparse::IsSafeGitArgument(label)) { args.push_back("--label"); args.push_back(label); }
    return ReadJson<std::vector<GhIssue>>(workDir, args, o,
        [](std::string_view s, std::vector<GhIssue>& v, std::string* e) { return ParseIssueList(s, v, e); });
}

Result<GhIssue> IssueView(const std::string& workDir, int number, const CallOptions& o)
{
    return ReadJson<GhIssue>(workDir, { "issue", "view", std::to_string(number), "--json", kIssueViewFields }, o,
        [](std::string_view s, GhIssue& v, std::string* e) { return ParseIssueView(s, v, e); });
}

Result<std::string> IssueCreate(const std::string& workDir, const std::string& title, const std::string& body,
                                const std::string& labels, const CallOptions& o)
{
    if (Trim(title).empty()) return FailMsg<std::string>("タイトルを入力してください");
    std::vector<std::string> args = { "issue", "create", "--title", title, "--body-file", "-" };
    if (!labels.empty()) { args.push_back("--label"); args.push_back(labels); }
    return WriteUrl(workDir, args, o, body);
}

Result<std::string> IssueComment(const std::string& workDir, int number, const std::string& body, const CallOptions& o)
{
    if (Trim(body).empty()) return FailMsg<std::string>("コメントを入力してください");
    return WriteUrl(workDir, { "issue", "comment", std::to_string(number), "--body-file", "-" }, o, body);
}

Result<std::string> IssueClose(const std::string& workDir, int number, const std::string& comment, const CallOptions& o)
{
    std::vector<std::string> args = { "issue", "close", std::to_string(number) };
    if (!Trim(comment).empty()) { args.push_back("--comment"); args.push_back(comment); }
    const GitResult r = GitIntegration::RunGhArgs(workDir, WithRepoArg(args, o.repo), WriteOpt(o));
    if (!r.ok()) return Fail<std::string>(r);
    Result<std::string> res; res.ok = true; res.value = Trim(r.out + r.err);
    return res;
}

// ---------------------------------------------------------------- Actions
Result<std::vector<GhRun>> RunList(const std::string& workDir, const std::string& branch, int limit, const CallOptions& o)
{
    std::vector<std::string> args = { "run", "list", "--limit", std::to_string(limit), "--json", kRunFields };
    if (!branch.empty() && gitparse::IsSafeGitArgument(branch)) { args.push_back("--branch"); args.push_back(branch); }
    return ReadJson<std::vector<GhRun>>(workDir, args, o,
        [](std::string_view s, std::vector<GhRun>& v, std::string* e) { return ParseRunList(s, v, e); });
}

Result<std::vector<GhJob>> RunJobs(const std::string& workDir, std::int64_t runId, const CallOptions& o)
{
    return ReadJson<std::vector<GhJob>>(workDir, { "run", "view", std::to_string(runId), "--json", "jobs" }, o,
        [](std::string_view s, std::vector<GhJob>& v, std::string* e) { return ParseRunJobs(s, v, e); });
}

Result<std::string> RunFailedLogTail(const std::string& workDir, std::int64_t runId, int maxLines, const CallOptions& o)
{
    const GitResult r = GitIntegration::RunGhArgs(workDir, WithRepoArg({ "run", "view", std::to_string(runId), "--log-failed" }, o.repo), ReadOpt(o, 120000));
    if (!r.ok()) return Fail<std::string>(r);
    Result<std::string> res; res.ok = true; res.value = TailLog(r.out, maxLines);
    return res;
}

Result<std::string> RunRerun(const std::string& workDir, std::int64_t runId, bool failedOnly, const CallOptions& o)
{
    std::vector<std::string> args = { "run", "rerun", std::to_string(runId) };
    if (failedOnly) args.push_back("--failed");
    const GitResult r = GitIntegration::RunGhArgs(workDir, WithRepoArg(args, o.repo), WriteOpt(o));
    if (!r.ok()) return Fail<std::string>(r);
    Result<std::string> res; res.ok = true; res.value = Trim(r.out + r.err);
    return res;
}

// ---------------------------------------------------------------- リリース
Result<std::vector<GhRelease>> ReleaseList(const std::string& workDir, int limit, const CallOptions& o)
{
    return ReadJson<std::vector<GhRelease>>(workDir, { "release", "list", "--limit", std::to_string(limit), "--json", kRelFields }, o,
        [](std::string_view s, std::vector<GhRelease>& v, std::string* e) { return ParseReleaseList(s, v, e); });
}

Result<std::string> ReleaseTagConflict(const std::string& workDir, const std::string& tag, const CallOptions& o)
{
    if (ValidateTag(tag) != TagCheck::Ok) return FailMsg<std::string>("タグの形式が正しくありません");
    Result<std::string> res;
    res.ok = true;

    const GitResult rel = GitIntegration::RunGhArgs(workDir, WithRepoArg({ "release", "view", tag, "--json", "tagName" }, o.repo), ReadOpt(o));
    if (rel.ok()) { res.value = "同じタグのリリースが既にあります"; return res; }
    const GhErrorKind k = ClassifyGhError(rel.exitCode, !rel.err.empty() ? rel.err : rel.output);
    if (k != GhErrorKind::NotFound) return Fail<std::string>(rel);   // 「無い」以外の失敗は確認できなかったので止める

    const GitResult loc = GitIntegration::RunGitArgs(workDir, { "tag", "-l", tag }, ReadOpt(o, 15000));
    if (loc.ok() && !Trim(loc.out).empty()) { res.value = "同じタグがこのプロジェクトに既にあります"; return res; }
    std::string remoteName = "origin";
    if (!o.repo.empty())
    {
        const GitResult rv = GitIntegration::RunGitArgs(workDir, { "remote", "-v" }, ReadOpt(o, 10000));
        const std::string f = rv.ok() ? FindRemoteForRepo(ParseRemoteV(rv.out), o.repo) : std::string();
        if (!f.empty()) remoteName = f;
    }
    const GitResult rem = GitIntegration::RunGitArgs(workDir, { "ls-remote", "--tags", remoteName, "refs/tags/" + tag }, ReadOpt(o));
    if (rem.ok() && !Trim(rem.out).empty()) { res.value = "同じタグがリモートに既にあります"; return res; }
    return res;
}

std::vector<ReleaseFileEntry> ListFolderFiles(const std::string& dir, const std::atomic<bool>* cancel)
{
    std::vector<ReleaseFileEntry> out;
    std::error_code ec;
    const fs::path root = fs::path(ToWide(dir));
    if (!fs::is_directory(root, ec)) return out;
    for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec))
    {
        if (cancel && cancel->load()) break;
        std::error_code e2;
        const fs::file_type ft = it->symlink_status(e2).type();
        if (ft == fs::file_type::symlink || ft == fs::file_type::junction || IsLinkReparsePoint(it->path()))
        {
            // 辿らない。zip にも入れない（プレビューと tar の結果を一致させるため、項目として残して除外理由を出す）
            ReleaseFileEntry f;
            // relative() はリンクを解決して別の場所を指してしまうので、文字列の上だけで相対にする
            f.relPath = ToUtf8(it->path().lexically_relative(root).generic_wstring());
            f.symlink = true;
            out.push_back(std::move(f));
            it.disable_recursion_pending();
            continue;
        }
        if (!it->is_regular_file(e2)) continue;
        ReleaseFileEntry f;
        f.relPath = ToUtf8(fs::relative(it->path(), root, e2).generic_wstring());
        f.size    = static_cast<std::uint64_t>(it->file_size(e2));
        out.push_back(std::move(f));
    }
    return out;
}

// tar.exe（bsdtar。Windows 標準）。システムフォルダのものをフルパスで使う（PATH 上の別の tar を避ける）。
static std::string TarExe()
{
    std::string tar = "tar";
    wchar_t sysDir[MAX_PATH] = {};
    if (GetSystemDirectoryW(sysDir, MAX_PATH) > 0)
    {
        std::error_code ec;
        const fs::path p = fs::path(sysDir) / L"tar.exe";
        if (fs::exists(p, ec)) tar = ToUtf8(p.wstring());
    }
    return tar;
}

// グロブの特殊文字を [ ] で包んでそのままの文字列として扱う
static std::string GlobEscape(const std::string& s)
{
    std::string r;
    for (char c : s)
    {
        if (c == '*' || c == '?' || c == '[' || c == ']' || c == '\\') { r.push_back('['); r.push_back(c); r.push_back(']'); }
        else r.push_back(c);
    }
    return r;
}

Result<ReleaseTarget> ResolveReleaseTarget(const std::string& workDir, const CallOptions& o)
{
    ReleaseTarget t;
    const GitResult sha = GitIntegration::RunGitArgs(workDir, { "rev-parse", "HEAD" }, ReadOpt(o, 15000));
    if (!sha.ok()) return Fail<ReleaseTarget>(sha);
    t.sha = Trim(sha.out);
    if (t.sha.empty() || !gitparse::IsSafeGitArgument(t.sha)) return FailMsg<ReleaseTarget>("今のコミットを取得できませんでした");
    const GitResult lg = GitIntegration::RunGitArgs(workDir, { "log", "-1", "--format=%h%x09%s" }, ReadOpt(o, 15000));
    if (lg.ok())
    {
        const std::string line = Trim(lg.out);
        const size_t tab = line.find('\t');
        t.shortSha = tab == std::string::npos ? line : line.substr(0, tab);
        t.subject  = tab == std::string::npos ? std::string() : line.substr(tab + 1);
    }
    if (t.shortSha.empty()) t.shortSha = t.sha.substr(0, 7);
    const GitResult rc = GitIntegration::RunGitArgs(workDir, { "branch", "-r", "--contains", t.sha }, ReadOpt(o, 20000));
    t.onRemote = rc.ok() && IsCommitOnRemote(rc.out);
    const Result<bool> d = HasUncommittedChanges(workDir, o);
    t.dirty = d.ok && d.value;
    Result<ReleaseTarget> res; res.ok = true; res.value = std::move(t);
    return res;
}

Result<GhRelease> ReleaseView(const std::string& workDir, const std::string& tag, const CallOptions& o)
{
    if (ValidateTag(tag) != TagCheck::Ok) return FailMsg<GhRelease>("タグの形式が正しくありません");
    return ReadJson<GhRelease>(workDir, { "release", "view", tag, "--json", "tagName,name,isDraft,isPrerelease,url,publishedAt,createdAt" }, o,
        [](std::string_view s, GhRelease& v, std::string* e) { return ParseReleaseView(s, v, e); });
}

Result<std::uint64_t> VerifyZip(const std::string& zipPath, const ReleasePlan& plan, const CallOptions& o)
{
    GitRunOptions g;
    g.timeoutMs = 120000;
    g.cancel    = o.cancel;
    const GitResult r = GitIntegration::RunArgs(TarExe(), { "-tvf", zipPath }, std::string(), g);
    if (!r.ok()) return Fail<std::uint64_t>(r);
    const std::string diff = CompareZipWithPlan(ParseTarVerbose(r.out), plan);
    if (!diff.empty()) return FailMsg<std::uint64_t>("zip の中身がプレビューと違うため公開を止めました（" + diff + "）");
    Result<std::uint64_t> res; res.ok = true; res.value = plan.totalBytes;
    return res;
}

Result<std::uint64_t> BuildReleaseZip(const std::string& dir, const std::string& zipPath, const CallOptions& o,
                                      const std::vector<std::string>& literalExcludes)
{
    std::error_code ec;
    const fs::path root = fs::path(ToWide(dir));
    if (!fs::is_directory(root, ec)) return FailMsg<std::uint64_t>("出力フォルダが見つかりません");
    const fs::path zip = fs::path(ToWide(zipPath));
    if (zip.has_parent_path()) fs::create_directories(zip.parent_path(), ec);
    fs::remove(zip, ec);

    const std::string tar = TarExe();

    std::vector<std::string> args = { "-a", "-c", "-f", zipPath };
    for (const std::string& pat : ReleaseExcludePatterns()) args.push_back("--exclude=" + pat);
    for (const std::string& lit : literalExcludes) args.push_back("--exclude=" + GlobEscape(lit));
    args.push_back("-C"); args.push_back(dir);
    // 直下の項目を 1 つずつ渡す（"." だと zip の中が "./" 始まりになる。日本語名は CreateProcessW の UTF-16 で正しく渡る）
    size_t n = 0;
    for (const fs::directory_entry& e : fs::directory_iterator(root, fs::directory_options::skip_permission_denied, ec))
    {
        std::string name = ToUtf8(e.path().filename().wstring());
        if (name.empty()) continue;
        if (name[0] == '-') name = "./" + name;
        args.push_back(std::move(name));
        ++n;
    }
    if (n == 0) return FailMsg<std::uint64_t>("出力フォルダが空です");

    GitRunOptions g;
    g.timeoutMs = 0;
    g.cancel    = o.cancel;
    const GitResult r = GitIntegration::RunArgs(tar, args, dir, g);
    if (!r.ok())
    {
        fs::remove(zip, ec);
        return Fail<std::uint64_t>(r);
    }
    Result<std::uint64_t> res;
    res.value = static_cast<std::uint64_t>(fs::file_size(zip, ec));
    if (ec || res.value == 0) { fs::remove(zip, ec); return FailMsg<std::uint64_t>("zip を作れませんでした"); }
    if (res.value >= kGhAssetLimitBytes)
    {
        fs::remove(zip, ec);
        return FailMsg<std::uint64_t>("zip が 2GB を超えました（GitHub の 1 ファイルの上限です）。サイズの大きいファイルを減らしてください");
    }
    res.ok = true;
    return res;
}

Result<std::string> ReleaseCreate(const std::string& workDir, const ReleaseCreateArgs& a, const CallOptions& o)
{
    if (ValidateTag(a.tag) != TagCheck::Ok) return FailMsg<std::string>("タグの形式が正しくありません");
    std::vector<std::string> args = { "release", "create", a.tag };
    if (!a.assetPath.empty())
    {
        if (a.assetPath.find('#') != std::string::npos) return FailMsg<std::string>("zip のパスに # は使えません");
        args.push_back(a.assetPath);
    }
    args.push_back("--title"); args.push_back(a.title.empty() ? a.tag : a.title);
    if (a.notes.empty()) args.push_back("--generate-notes");
    else { args.push_back("--notes-file"); args.push_back("-"); }
    if (a.draft)      args.push_back("--draft");
    if (a.prerelease) args.push_back("--prerelease");
    // 対象は既定で今のコミットの SHA（ブランチ名だと公開時点の先頭が使われ、見せたものとずれる）。リモートに無ければ作れない。
    std::string target = a.target;
    if (target.empty())
    {
        Result<ReleaseTarget> t = ResolveReleaseTarget(workDir, o);
        if (!t.ok) return FailMsg<std::string>(t.error, t.kind);
        if (!t.value.onRemote) return FailMsg<std::string>("今のコミットがリモートにありません。先に push してください");
        target = t.value.sha;
    }
    if (!gitparse::IsSafeGitArgument(target)) return FailMsg<std::string>("対象のコミットの名前が正しくありません");
    args.push_back("--target"); args.push_back(target);
    return WriteUrl(workDir, args, o, a.notes);
}

// ---------------------------------------------------------------- 共通
bool OpenUrl(const std::string& url)
{
    if (!IsSafeWebUrl(url)) return false;
    if (dx12e::guard::Blocked("ブラウザを開く（GitHub）")) return false;   // 仮想入力モード中は人の画面にブラウザを出さない
    const std::wstring w = ToWide(url);
    return reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", w.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > 32;
}

} // namespace dx12e::ghclient
