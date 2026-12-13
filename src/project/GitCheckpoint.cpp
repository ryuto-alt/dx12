#include "project/GitCheckpoint.h"
#include "core/Logger.h"

#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <mutex>
#include <numeric>
#include <thread>

namespace fs = std::filesystem;

namespace dx12e::gitcheckpoint
{

namespace
{
using EnvList = std::vector<std::pair<std::string, std::string>>;

fs::path PathOf(const std::string& utf8)
{
    return fs::path(std::u8string(utf8.begin(), utf8.end()));
}
std::string Utf8Of(const fs::path& p)
{
    const std::u8string s = p.u8string();
    return std::string(s.begin(), s.end());
}

std::string Trim(const std::string& s)
{
    const size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return {};
    const size_t e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

std::int64_t NowSec()
{
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

bool IsHex(const std::string& s)
{
    if (s.size() < 7 || s.size() > 64) return false;
    return std::all_of(s.begin(), s.end(), [](char c) { return std::isxdigit(static_cast<unsigned char>(c)) != 0; });
}

GitRunOptions BaseOptions(const std::atomic<bool>* cancel, const EnvList& env = {})
{
    GitRunOptions o;
    o.timeoutMs = 600000;       // 大きいツリーの add -A でも途中で切れないよう 10 分
    o.cancel = cancel;
    o.optionalLocks = false;    // 本物のインデックスを書き換えない
    o.extraEnv = env;
    return o;
}

EnvList IdentityEnv(std::int64_t atSec = 0)
{
    EnvList e = {
        { "GIT_AUTHOR_NAME", "Uno Engine" },    { "GIT_AUTHOR_EMAIL", "checkpoint@uno.invalid" },
        { "GIT_COMMITTER_NAME", "Uno Engine" }, { "GIT_COMMITTER_EMAIL", "checkpoint@uno.invalid" },
    };
    if (atSec > 0)
    {
        const std::string d = std::to_string(atSec) + " +0000";
        e.push_back({ "GIT_AUTHOR_DATE", d });
        e.push_back({ "GIT_COMMITTER_DATE", d });
    }
    return e;
}

std::string RevParse(const std::string& root, const std::string& spec)
{
    GitRunOptions o = BaseOptions(nullptr);
    o.timeoutMs = 30000;
    GitResult r = GitIntegration::RunGitArgs(root, { "rev-parse", "--verify", "--quiet", spec }, o);
    return r.ok() ? Trim(r.out) : std::string();
}

// 一時インデックスのパスを作り、スコープを抜けたら消す
struct TempIndex
{
    fs::path path;
    explicit TempIndex(const std::string& gitDir)
    {
        static std::atomic<int> s_seq{0};
        path = PathOf(gitDir) / ("uno-checkpoint-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(++s_seq) + ".idx");
    }
    ~TempIndex()
    {
        std::error_code ec;
        fs::remove(path, ec);
        fs::remove(fs::path(path.native() + L".lock"), ec);
    }
};

// 今のブランチ名。コミットがまだ無いブランチ（unborn）でも取れる。detached は空。
std::string CurrentBranchName(const std::string& root)
{
    GitRunOptions o = BaseOptions(nullptr);
    o.timeoutMs = 30000;
    GitResult r = GitIntegration::RunGitArgs(root, { "symbolic-ref", "--quiet", "--short", "HEAD" }, o);
    return r.ok() ? Trim(r.out) : std::string();
}

std::string BranchOrCurrent(const std::string& root, const std::string& branch)
{
    return branch.empty() ? CurrentBranchName(root) : branch;
}
} // namespace

std::vector<bool> SelectKeep(const std::vector<std::int64_t>& times, std::int64_t now, const PruneConfig& cfg)
{
    std::vector<bool> keep(times.size(), false);
    if (times.empty()) return keep;
    std::vector<size_t> order(times.size());
    std::iota(order.begin(), order.end(), size_t(0));
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return times[a] > times[b]; });
    const std::int64_t limit = now - std::int64_t(std::max(cfg.maxDays, 0)) * 86400;
    const size_t maxCount = size_t(std::max(cfg.maxCount, 1));
    for (size_t rank = 0; rank < order.size(); ++rank)
    {
        const size_t i = order[rank];
        if (rank == 0) { keep[i] = true; continue; }     // いちばん新しいものは必ず残す
        if (rank < maxCount && times[i] >= limit) keep[i] = true;
    }
    return keep;
}

std::string RefForBranch(const std::string& branch)
{
    return "refs/uno/checkpoints/" + (branch.empty() ? std::string("_detached") : branch);
}

bool IsTooLarge(std::uint64_t bytes) { return bytes > kMaxFileBytes; }

CreateResult Create(const std::string& workDir, const std::string& reason, const CreateOptions& opt)
{
    static std::mutex s_mu;   // このプロセス内の保存点の作成を直列にする（ref の更新の競合を避ける）
    std::lock_guard<std::mutex> lk(s_mu);

    CreateResult res;
    const std::string gitDir = GitIntegration::GitDir(workDir);
    if (gitDir.empty()) { res.error = "Git のリポジトリではありません"; return res; }
    const std::string branch = CurrentBranchName(workDir);
    const std::string ref = RefForBranch(branch);

    TempIndex tmp(gitDir);
    std::error_code ec;
    const fs::path realIndex = PathOf(gitDir) / "index";
    if (fs::exists(realIndex, ec)) fs::copy_file(realIndex, tmp.path, fs::copy_options::overwrite_existing, ec);   // 無ければ空から（初回コミット前）
    const EnvList indexEnv = { { "GIT_INDEX_FILE", Utf8Of(tmp.path) } };

    // 100MB を超えるファイルを外す（状態から変更・未追跡のファイルだけを調べる）
    std::string pathspec;
    pathspec.append(".", 1); pathspec.push_back('\0');
    pathspec += ":(exclude,literal).dx12"; pathspec.push_back('\0');
    GitStatusResult st = GitIntegration::QueryStatus(workDir, /*optionalLocks=*/false, opt.cancel);
    if (st.ok)
    {
        for (const auto& e : st.snap.entries)
        {
            if (e.y == 'D') continue;
            std::error_code se;
            const std::uint64_t sz = fs::is_regular_file(PathOf(workDir) / PathOf(e.path), se)
                ? std::uint64_t(fs::file_size(PathOf(workDir) / PathOf(e.path), se)) : 0;
            if (!se && IsTooLarge(sz))
            {
                pathspec += ":(exclude,literal)" + e.path; pathspec.push_back('\0');
                ++res.skippedLarge;
            }
        }
    }

    GitRunOptions addOpt = BaseOptions(opt.cancel, indexEnv);
    addOpt.stdinData = pathspec;
    GitResult add = GitIntegration::RunGitArgs(workDir,
        { "add", "-A", "--ignore-errors", "--pathspec-from-file=-", "--pathspec-file-nul" }, addOpt);
    if (add.exitCode == kGitExitCancelled || add.exitCode == kGitExitTimeout || add.exitCode == kGitExitLaunchFailed)
    { res.error = add.output; return res; }

    GitResult wt = GitIntegration::RunGitArgs(workDir, { "write-tree" }, BaseOptions(opt.cancel, indexEnv));
    if (!wt.ok()) { res.error = "write-tree に失敗しました: " + Trim(wt.err); return res; }
    const std::string tree = Trim(wt.out);

    const std::string prev = RevParse(workDir, ref + "^{commit}");
    const std::string compareTree = RevParse(workDir, (prev.empty() ? std::string("HEAD") : ref) + "^{tree}");
    if (opt.skipIfUnchanged && !compareTree.empty() && compareTree == tree)
    {
        res.ok = true; res.unchanged = true; res.commit = prev;
        return res;
    }

    std::vector<std::string> args = { "-c", "commit.gpgsign=false", "commit-tree", tree };
    if (!prev.empty()) { args.push_back("-p"); args.push_back(prev); }
    args.push_back("-m"); args.push_back(reason.empty() ? std::string("保存点") : reason);
    GitResult ct = GitIntegration::RunGitArgs(workDir, args, BaseOptions(opt.cancel, IdentityEnv()));
    if (!ct.ok()) { res.error = "commit-tree に失敗しました: " + Trim(ct.err); return res; }
    const std::string commit = Trim(ct.out);

    std::vector<std::string> ur = { "update-ref", ref, commit };
    if (!prev.empty()) ur.push_back(prev);
    GitResult up = GitIntegration::RunGitArgs(workDir, ur, BaseOptions(opt.cancel));
    if (!up.ok()) { res.error = "update-ref に失敗しました: " + Trim(up.err); return res; }

    res.ok = true; res.created = true; res.commit = commit;
    if (opt.doPrune) Prune(workDir, branch, opt.prune, NowSec());
    return res;
}

std::vector<Info> List(const std::string& workDir, const std::string& branch, int limit)
{
    std::vector<Info> out;
    const std::string ref = RefForBranch(BranchOrCurrent(workDir, branch));
    std::vector<std::string> args = { "log", "--format=%H%x1f%T%x1f%ct%x1f%s" };
    if (limit > 0) args.push_back("-n" + std::to_string(limit));
    args.push_back(ref);
    args.push_back("--");
    GitRunOptions o = BaseOptions(nullptr);
    o.timeoutMs = 60000;
    GitResult r = GitIntegration::RunGitArgs(workDir, args, o);
    if (!r.ok()) return out;
    size_t pos = 0;
    while (pos < r.out.size())
    {
        size_t e = r.out.find('\n', pos);
        if (e == std::string::npos) e = r.out.size();
        std::string line = r.out.substr(pos, e - pos);
        pos = e + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::vector<std::string> f;
        size_t b = 0;
        while (true)
        {
            size_t u = line.find('\x1f', b);
            if (u == std::string::npos) { f.push_back(line.substr(b)); break; }
            f.push_back(line.substr(b, u - b));
            b = u + 1;
        }
        if (f.size() < 4) continue;
        Info i;
        i.commit = f[0]; i.tree = f[1];
        i.time = std::atoll(f[2].c_str());
        i.reason = f[3];
        out.push_back(std::move(i));
    }
    return out;
}

std::vector<std::string> ListBranches(const std::string& workDir)
{
    std::vector<std::string> out;
    GitRunOptions o = BaseOptions(nullptr);
    o.timeoutMs = 30000;
    GitResult r = GitIntegration::RunGitArgs(workDir, { "for-each-ref", "--format=%(refname)", "refs/uno/checkpoints/" }, o);
    if (!r.ok()) return out;
    const std::string prefix = "refs/uno/checkpoints/";
    size_t pos = 0;
    while (pos < r.out.size())
    {
        size_t e = r.out.find('\n', pos);
        if (e == std::string::npos) e = r.out.size();
        std::string line = Trim(r.out.substr(pos, e - pos));
        pos = e + 1;
        if (line.compare(0, prefix.size(), prefix) == 0) out.push_back(line.substr(prefix.size()));
    }
    return out;
}

std::vector<FileDiff> DiffToWorkTree(const std::string& workDir, const std::string& commit)
{
    std::vector<FileDiff> out;
    if (!IsHex(commit)) return out;
    GitRunOptions o = BaseOptions(nullptr);
    o.timeoutMs = 120000;
    GitResult r = GitIntegration::RunGitArgs(workDir, { "diff", "--name-status", "--no-renames", "-z", commit, "--" }, o);
    if (!r.ok()) return out;
    size_t pos = 0;
    while (pos < r.out.size())
    {
        size_t e1 = r.out.find('\0', pos);
        if (e1 == std::string::npos) break;
        const std::string st = r.out.substr(pos, e1 - pos);
        size_t e2 = r.out.find('\0', e1 + 1);
        if (e2 == std::string::npos) e2 = r.out.size();
        FileDiff d;
        d.path = r.out.substr(e1 + 1, e2 - e1 - 1);
        pos = e2 + 1;
        if (st.empty() || d.path.empty()) continue;
        // diff の向きは「保存点 → 今」。D = 今は無い（戻せる）/ A = 保存点には無い
        d.status = st[0] == 'D' ? 'D' : st[0] == 'A' ? 'A' : 'M';
        out.push_back(std::move(d));
    }
    return out;
}

GitResult Restore(const std::string& workDir, const std::string& commit, const std::vector<std::string>& paths,
                  const GitRunOptions& opt)
{
    GitResult fail;
    fail.exitCode = kGitExitLaunchFailed;
    if (!IsHex(commit)) { fail.output = fail.err = "保存点の指定が不正です"; return fail; }
    // 保存点の ref から辿れるコミットだけを受け付ける（任意のコミットを戻さない）
    GitRunOptions chk = BaseOptions(nullptr);
    chk.timeoutMs = 30000;
    GitResult c = GitIntegration::RunGitArgs(workDir,
        { "for-each-ref", "--contains", commit, "--format=%(refname)", "refs/uno/checkpoints/" }, chk);
    if (!c.ok() || Trim(c.out).empty()) { fail.output = fail.err = "指定のコミットは保存点ではありません"; return fail; }

    // 戻す前に、今の状態を保存点にする
    CreateOptions co;
    co.cancel = opt.cancel;
    CreateResult pre = Create(workDir, "復元の前", co);
    if (!pre.ok) { fail.output = fail.err = "復元の前の保存点を作れなかったため中止しました: " + pre.error; return fail; }

    std::string spec;
    if (paths.empty()) { spec.append(".", 1); spec.push_back('\0'); }
    else
        for (const std::string& p : paths)
        {
            if (p.empty() || p[0] == '/' || p.find("..") != std::string::npos) continue;
            spec += ":(literal)" + p; spec.push_back('\0');
        }
    if (spec.empty()) { fail.output = fail.err = "戻すファイルがありません"; return fail; }

    GitRunOptions ro = opt;
    ro.stdinData = spec;
    return GitIntegration::RunGitArgs(workDir,
        { "restore", "--source=" + commit, "--worktree", "--pathspec-from-file=-", "--pathspec-file-nul" }, ro);
}

int Prune(const std::string& workDir, const std::string& branch, const PruneConfig& cfg, std::int64_t now)
{
    const std::string br = BranchOrCurrent(workDir, branch);
    const std::string ref = RefForBranch(br);
    const std::vector<Info> list = List(workDir, br);   // 新しい順（チェーンの順）
    if (list.size() < 2) return 0;
    std::vector<std::int64_t> times;
    for (const Info& i : list) times.push_back(i.time);
    const std::vector<bool> keep = SelectKeep(times, now, cfg);
    size_t keepCount = 0;
    while (keepCount < keep.size() && keep[keepCount]) ++keepCount;   // チェーンは先頭から連続して残す
    if (keepCount == 0) keepCount = 1;
    const size_t dropped = list.size() - keepCount;
    if (dropped == 0 || dropped < size_t(std::max(cfg.minDrop, 1))) return 0;

    // 残すものだけで作り直す（古い方から。いちばん古い残りは親なしにする）
    std::string prev;
    for (size_t k = keepCount; k-- > 0;)
    {
        const Info& i = list[k];
        std::vector<std::string> args = { "-c", "commit.gpgsign=false", "commit-tree", i.tree };
        if (!prev.empty()) { args.push_back("-p"); args.push_back(prev); }
        args.push_back("-m"); args.push_back(i.reason);
        GitResult ct = GitIntegration::RunGitArgs(workDir, args, BaseOptions(nullptr, IdentityEnv(i.time)));
        if (!ct.ok()) return 0;
        prev = Trim(ct.out);
    }
    GitResult up = GitIntegration::RunGitArgs(workDir, { "update-ref", ref, prev, list.front().commit }, BaseOptions(nullptr));
    return up.ok() ? int(dropped) : 0;
}

void CreateBeforeOperation(const std::string& workDir, const std::string& label)
{
    if (workDir.empty() || !GitIntegration::IsRepo(workDir)) return;
    CreateResult r = Create(workDir, label + "の前");
    if (!r.ok) Logger::Warn("保存点を作れませんでした（{}）: {}", label, r.error);
    else if (r.created) Logger::Info("保存点を作りました（{}の前）: {}", label, r.commit.substr(0, 8));
}

// ---- 自動保存 ----

namespace
{
struct SchedState
{
    std::mutex   mu;
    std::string  root;
    std::chrono::steady_clock::time_point last{};
    std::thread  worker;
    std::atomic<bool> running{false};
};
SchedState& Sched() { static SchedState s; return s; }
} // namespace

void SchedulerTick(const std::string& root, bool allow, int intervalSec)
{
    SchedState& s = Sched();
    std::lock_guard<std::mutex> lk(s.mu);
    if (s.worker.joinable() && !s.running.load()) s.worker.join();
    if (root.empty()) { s.root.clear(); return; }
    const auto now = std::chrono::steady_clock::now();
    if (s.root != root) { s.root = root; s.last = now; return; }   // プロジェクトを開いてから間隔ぶん待つ
    if (!allow || s.running.load() || s.worker.joinable()) return;
    if (now - s.last < std::chrono::seconds(std::max(intervalSec, 60))) return;
    s.last = now;
    s.running.store(true);
    s.worker = std::thread([root, &s] {
        if (GitIntegration::IsGitAvailable() && GitIntegration::IsRepo(root))
        {
            CreateResult r = Create(root, "自動保存");
            if (!r.ok) Logger::Warn("自動の保存点を作れませんでした: {}", r.error);
            else if (r.created) Logger::Info("自動の保存点を作りました: {}", r.commit.substr(0, 8));
        }
        s.running.store(false);
    });
}

void SchedulerShutdown()
{
    SchedState& s = Sched();
    std::lock_guard<std::mutex> lk(s.mu);
    if (s.worker.joinable()) s.worker.join();
    s.root.clear();
}

} // namespace dx12e::gitcheckpoint
