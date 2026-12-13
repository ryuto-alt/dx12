#include "project/GitCheckpoint.h"
#include "core/Logger.h"

#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <numeric>
#include <random>
#include <set>
#include <thread>

namespace fs = std::filesystem;

namespace dx12e::gitcheckpoint
{

namespace
{
using EnvList = std::vector<std::pair<std::string, std::string>>;
const char* const kRefRoot = "refs/uno/checkpoints/";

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

std::string Lower(std::string s)
{
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string Slash(std::string s)
{
    std::replace(s.begin(), s.end(), '\\', '/');
    return s;
}

std::int64_t NowSec()
{
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}
std::int64_t NowMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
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

EnvList IdentityEnv()
{
    return {
        { "GIT_AUTHOR_NAME", "Uno Engine" },    { "GIT_AUTHOR_EMAIL", "checkpoint@uno.invalid" },
        { "GIT_COMMITTER_NAME", "Uno Engine" }, { "GIT_COMMITTER_EMAIL", "checkpoint@uno.invalid" },
    };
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

// 全体の時間の上限。0 は上限なし。
struct Deadline
{
    bool on = false;
    std::chrono::steady_clock::time_point end{};
    explicit Deadline(int ms) { if (ms > 0) { on = true; end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms); } }
    bool Expired() const { return on && std::chrono::steady_clock::now() >= end; }
    int Clamp(int ms) const
    {
        if (!on) return ms;
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(end - std::chrono::steady_clock::now()).count();
        const int l = left < 1 ? 1 : (left > 2000000 ? 2000000 : int(left));
        return (std::min)(ms, l);
    }
};

bool Interrupted(const GitResult& r)
{
    return r.exitCode == kGitExitCancelled || r.exitCode == kGitExitTimeout || r.exitCode == kGitExitLaunchFailed;
}

std::string Split1f(const std::string& s, size_t& pos)
{
    const size_t e = s.find('\x1f', pos);
    std::string f = s.substr(pos, e == std::string::npos ? std::string::npos : e - pos);
    pos = e == std::string::npos ? s.size() : e + 1;
    return f;
}

std::string RandomHex(int n)
{
    static std::mutex mu;
    static std::mt19937_64 rng{ std::random_device{}() };
    std::lock_guard<std::mutex> lk(mu);
    static const char* d = "0123456789abcdef";
    std::string s;
    for (int i = 0; i < n; ++i) s.push_back(d[rng() & 15]);
    return s;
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

std::string WorktreeIdFromGitDir(const std::string& gitDir)
{
    std::string p = Lower(Slash(gitDir));
    while (!p.empty() && p.back() == '/') p.pop_back();
    std::uint32_t h = 2166136261u;
    for (unsigned char c : p) { h ^= c; h *= 16777619u; }
    static const char* d = "0123456789abcdef";
    std::string s(8, '0');
    for (int i = 7; i >= 0; --i) { s[size_t(i)] = d[h & 15]; h >>= 4; }
    return s;
}

std::string RefPrefix(const std::string& worktreeId, const std::string& branch)
{
    return std::string(kRefRoot) + worktreeId + "/" + (branch.empty() ? std::string("_detached") : branch) + "/";
}

std::string MakeRefName(const std::string& prefix, std::int64_t epochMs, const std::string& rnd)
{
    std::string ms = std::to_string(epochMs < 0 ? 0 : epochMs);
    if (ms.size() < 13) ms.insert(0, 13 - ms.size(), '0');
    return prefix + ms + "-" + rnd;
}

bool ParseRefName(const std::string& ref, std::string& worktreeId, std::string& branch, std::int64_t& epochMs)
{
    const std::string root = kRefRoot;
    if (ref.compare(0, root.size(), root) != 0) return false;
    const std::string rest = ref.substr(root.size());
    const size_t s1 = rest.find('/');
    if (s1 == std::string::npos || s1 == 0) return false;
    const size_t last = rest.rfind('/');
    if (last == s1) return false;          // ブランチの部分が無い
    const std::string leaf = rest.substr(last + 1);
    if (leaf.size() < 15 || leaf[13] != '-') return false;
    for (size_t i = 0; i < 13; ++i) if (!std::isdigit(static_cast<unsigned char>(leaf[i]))) return false;
    worktreeId = rest.substr(0, s1);
    branch = rest.substr(s1 + 1, last - s1 - 1);
    epochMs = std::atoll(leaf.substr(0, 13).c_str());
    return !branch.empty();
}

bool IsTooLarge(std::uint64_t bytes) { return bytes > kMaxFileBytes; }

std::string DetectPushLeak(const std::string& configOutput)
{
    size_t pos = 0;
    while (pos <= configOutput.size())
    {
        size_t e = configOutput.find('\n', pos);
        if (e == std::string::npos) e = configOutput.size();
        const std::string line = Trim(configOutput.substr(pos, e - pos));
        pos = e + 1;
        if (!line.empty())
        {
            const size_t sp = line.find_first_of(" \t");
            const std::string key = Lower(sp == std::string::npos ? line : line.substr(0, sp));
            const std::string val = Lower(sp == std::string::npos ? std::string() : Trim(line.substr(sp)));
            const bool isMirror = key.size() > 7 && key.compare(key.size() - 7, 7, ".mirror") == 0;
            const bool isPush = key.size() > 5 && key.compare(key.size() - 5, 5, ".push") == 0;
            if (isMirror && (val == "true" || val == "yes" || val == "on" || val == "1"))
                return "リモートの設定（" + line.substr(0, sp) + "）が mirror のため、push すると保存点（refs/uno/*）もリモートへ送られます";
            if (isPush && (val.find("refs/*") != std::string::npos || val.find("refs/uno") != std::string::npos
                           || val.find("*:*") != std::string::npos))
                return "リモートの push の設定（" + line + "）に refs/* が含まれるため、push すると保存点（refs/uno/*）もリモートへ送られます";
        }
        if (e >= configOutput.size()) break;
    }
    return {};
}

std::string PushLeakRisk(const std::string& workDir)
{
    GitRunOptions o = BaseOptions(nullptr);
    o.timeoutMs = 30000;
    GitResult r = GitIntegration::RunGitArgs(workDir, { "config", "--get-regexp", "^remote\\..*\\.(push|mirror)$" }, o);
    if (!r.ok()) return {};   // 該当なしは終了コード 1
    return DetectPushLeak(r.out);
}

int CleanStaleTempIndexes(const std::string& gitDir)
{
    if (gitDir.empty()) return 0;
    int removed = 0;
    std::error_code ec;
    const DWORD self = GetCurrentProcessId();
    for (fs::directory_iterator it(PathOf(gitDir), ec), end; !ec && it != end; it.increment(ec))
    {
        const std::string name = Utf8Of(it->path().filename());
        const std::string head = "uno-checkpoint-";
        if (name.compare(0, head.size(), head) != 0) continue;
        const size_t dash = name.find('-', head.size());
        if (dash == std::string::npos) continue;
        const DWORD pid = static_cast<DWORD>(std::strtoul(name.substr(head.size(), dash - head.size()).c_str(), nullptr, 10));
        if (pid == 0 || pid == self) continue;
        bool dead = false;
        HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!h) dead = GetLastError() == ERROR_INVALID_PARAMETER;   // 無いプロセス（権限が無いだけなら生きている扱い）
        else
        {
            DWORD code = 0;
            dead = GetExitCodeProcess(h, &code) && code != STILL_ACTIVE;
            CloseHandle(h);
        }
        if (!dead) continue;
        std::error_code rc;
        if (fs::remove(it->path(), rc)) ++removed;
    }
    return removed;
}

CreateResult Create(const std::string& workDir, const std::string& reason, const CreateOptions& opt)
{
    static std::mutex s_mu;   // このプロセス内の保存点の作成を直列にする
    std::lock_guard<std::mutex> lk(s_mu);

    CreateResult res;
    Deadline dl(opt.timeoutMs);
    // 1 回の git の起動。全体の上限を超えていれば起動せずに時間切れにする。
    auto run = [&](const std::vector<std::string>& args, GitRunOptions o) -> GitResult
    {
        if (dl.Expired()) { GitResult r; r.exitCode = kGitExitTimeout; r.output = r.err = "時間切れ"; return r; }
        o.timeoutMs = dl.Clamp(o.timeoutMs);
        return GitIntegration::RunGitArgs(workDir, args, o);
    };
    auto interrupted = [&](const GitResult& r) -> bool
    {
        if (!Interrupted(r)) return false;
        res.timedOut = r.exitCode == kGitExitTimeout;
        res.cancelled = r.exitCode == kGitExitCancelled;
        res.error = res.timedOut ? std::string("時間切れ") : (res.cancelled ? std::string("中止されました") : r.output);
        return true;
    };

    const std::string gitDir = GitIntegration::GitDir(workDir);
    if (gitDir.empty()) { res.error = "Git のリポジトリではありません"; return res; }
    CleanStaleTempIndexes(gitDir);   // 落ちたプロセスが残した一時インデックスを片づける
    res.pushLeakWarning = PushLeakRisk(workDir);

    const std::string branch = CurrentBranchName(workDir);
    const std::string prefix = RefPrefix(WorktreeIdFromGitDir(gitDir), branch);

    TempIndex tmp(gitDir);
    std::error_code ec;
    const fs::path realIndex = PathOf(gitDir) / "index";
    if (fs::exists(realIndex, ec)) fs::copy_file(realIndex, tmp.path, fs::copy_options::overwrite_existing, ec);   // 無ければ空から（初回コミット前）
    const EnvList indexEnv = { { "GIT_INDEX_FILE", Utf8Of(tmp.path) } };

    // 100MB を超えるファイルを外す（状態から変更・未追跡のファイルだけを調べる）。
    // LFS で管理しているファイルは、ポインタ化した後（小さい）が入るので外さない。
    std::string pathspec;
    pathspec.append(".", 1); pathspec.push_back('\0');
    pathspec += ":(exclude,literal).dx12"; pathspec.push_back('\0');
    GitStatusResult st = GitIntegration::QueryStatus(workDir, /*optionalLocks=*/false, opt.cancel);
    if (st.ok)
    {
        std::vector<std::string> big;
        for (const auto& e : st.snap.entries)
        {
            if (e.y == 'D') continue;
            std::error_code se;
            const fs::path p = PathOf(workDir) / PathOf(e.path);
            const std::uint64_t sz = fs::is_regular_file(p, se) ? std::uint64_t(fs::file_size(p, se)) : 0;
            if (!se && IsTooLarge(sz)) big.push_back(e.path);
        }
        std::set<std::string> lfsManaged;
        if (!big.empty() && GitIntegration::LfsFilterConfigured(workDir))
        {
            GitRunOptions co = BaseOptions(opt.cancel);
            co.timeoutMs = 30000;
            for (const std::string& b : big) { co.stdinData += b; co.stdinData.push_back('\0'); }
            GitResult ca = run({ "check-attr", "-z", "--stdin", "filter" }, co);
            if (ca.ok())
            {
                // 出力は "パス\0属性名\0値\0" の繰り返し
                size_t pos = 0;
                std::vector<std::string> tok;
                while (pos < ca.out.size())
                {
                    size_t e = ca.out.find('\0', pos);
                    if (e == std::string::npos) e = ca.out.size();
                    tok.push_back(ca.out.substr(pos, e - pos));
                    pos = e + 1;
                }
                for (size_t i = 0; i + 2 < tok.size(); i += 3)
                    if (tok[i + 2] == "lfs") lfsManaged.insert(tok[i]);
            }
        }
        for (const std::string& b : big)
        {
            if (lfsManaged.count(b)) continue;
            pathspec += ":(exclude,literal)" + b; pathspec.push_back('\0');
            res.skipped.push_back(b);
        }
        res.skippedLarge = int(res.skipped.size());
    }

    GitRunOptions addOpt = BaseOptions(opt.cancel, indexEnv);
    addOpt.stdinData = pathspec;
    GitResult add = run({ "add", "-A", "--ignore-errors", "--pathspec-from-file=-", "--pathspec-file-nul" }, addOpt);
    if (interrupted(add)) return res;
    if (add.exitCode != 0)
    {
        // --ignore-errors でも、読めないファイルなどがあれば非 0 で終わる。保存点は作るが、何が入らなかったかを知らせる
        // 除外した .dx12 が .gitignore にも載っていると、git add は「無視されているパスです」と非 0 で終わる（入らなくて正しい）。
        // これと CRLF 変換の通知・ヒントは「入らなかったファイル」ではないので、警告にしない（警告があると復元が中止される）。
        const std::string raw = Trim(add.err.empty() ? add.output : add.err);
        std::string kept;
        bool hadIgnoredNotice = false;
        size_t lp = 0;
        while (lp <= raw.size())
        {
            size_t le = raw.find('\n', lp);
            if (le == std::string::npos) le = raw.size();
            const std::string line = Trim(raw.substr(lp, le - lp));
            lp = le + 1;
            if (line.empty()) continue;
            if (line.rfind("The following paths are ignored", 0) == 0) { hadIgnoredNotice = true; continue; }
            if (line.rfind("hint:", 0) == 0 || line.rfind("warning: in the working copy", 0) == 0) continue;
            if (hadIgnoredNotice && (line == ".dx12" || line == ".dx12/")) continue;
            kept += (kept.empty() ? "" : "\n") + line;
        }
        res.warnings = kept;
        if (res.warnings.empty() && !hadIgnoredNotice && raw.empty())
            res.warnings = "add が終了コード " + std::to_string(add.exitCode) + " で終わりました";
    }

    GitResult wt = run({ "write-tree" }, BaseOptions(opt.cancel, indexEnv));
    if (interrupted(wt)) return res;
    if (!wt.ok()) { res.error = "write-tree に失敗しました: " + Trim(wt.err); return res; }
    const std::string tree = Trim(wt.out);

    // 前の保存点（無ければ HEAD）と同じ内容なら作らない
    const std::vector<Info> latest = List(workDir, branch, 1);
    const std::string prev = latest.empty() ? std::string() : latest.front().commit;
    const std::string compareTree = latest.empty() ? RevParse(workDir, "HEAD^{tree}") : latest.front().tree;
    if (opt.skipIfUnchanged && !compareTree.empty() && compareTree == tree)
    {
        res.ok = true; res.unchanged = true; res.commit = prev;
        return res;
    }

    // 件名 + 本文（入らなかったファイル）。親は付けない（鎖にしない）
    std::string msg = reason.empty() ? std::string("保存点") : reason;
    if (!res.skipped.empty())
    {
        msg += "\n\nuno-skipped-count: " + std::to_string(res.skipped.size()) + "\n";
        for (size_t i = 0; i < res.skipped.size() && i < 50; ++i) msg += "uno-skipped: " + res.skipped[i] + "\n";
    }
    GitRunOptions cto = BaseOptions(opt.cancel, IdentityEnv());
    cto.stdinData = msg;
    GitResult ct = run({ "-c", "commit.gpgsign=false", "commit-tree", tree, "-F", "-" }, cto);
    if (interrupted(ct)) return res;
    if (!ct.ok()) { res.error = "commit-tree に失敗しました: " + Trim(ct.err); return res; }
    const std::string commit = Trim(ct.out);

    // 新規作成: 旧値に全ゼロを渡す compare-and-swap（同じ名前の ref が既にあれば失敗する）
    const std::string zero(commit.size(), '0');
    std::string ref;
    for (int attempt = 0; attempt < 5; ++attempt)
    {
        ref = MakeRefName(prefix, NowMs(), RandomHex(5));
        GitResult up = run({ "update-ref", ref, commit, zero }, BaseOptions(opt.cancel));
        if (interrupted(up)) return res;
        if (up.ok()) { res.ok = true; res.created = true; res.commit = commit; return res; }
        res.error = "update-ref に失敗しました: " + Trim(up.err);
    }
    return res;
}

std::vector<Info> List(const std::string& workDir, const std::string& branch, int limit)
{
    std::vector<Info> out;
    const std::string gitDir = GitIntegration::GitDir(workDir);
    if (gitDir.empty()) return out;
    const std::string br = BranchOrCurrent(workDir, branch);
    const std::string prefix = RefPrefix(WorktreeIdFromGitDir(gitDir), br);
    GitRunOptions o = BaseOptions(nullptr);
    o.timeoutMs = 60000;
    GitResult r = GitIntegration::RunGitArgs(workDir,
        { "for-each-ref", "--sort=-refname",
          "--format=%(refname)%1f%(objectname)%1f%(tree)%1f%(committerdate:unix)%1f%(contents:subject)%1f%(contents:body)%1e",
          prefix }, o);
    if (!r.ok()) return out;
    size_t pos = 0;
    while (pos < r.out.size())
    {
        size_t e = r.out.find('\x1e', pos);
        if (e == std::string::npos) break;
        std::string rec = r.out.substr(pos, e - pos);
        pos = e + 1;
        while (!rec.empty() && (rec.front() == '\n' || rec.front() == '\r')) rec.erase(rec.begin());
        size_t p = 0;
        Info i;
        i.ref = Split1f(rec, p);
        i.commit = Split1f(rec, p);
        i.tree = Split1f(rec, p);
        i.time = std::atoll(Split1f(rec, p).c_str());
        i.reason = Split1f(rec, p);
        const std::string body = p < rec.size() ? rec.substr(p) : std::string();
        // 同じブランチ名の中のものだけ（"main" の一覧に "main/x" の保存点を混ぜない）
        if (i.ref.compare(0, prefix.size(), prefix) != 0 || i.ref.find('/', prefix.size()) != std::string::npos) continue;
        size_t bp = 0;
        while (bp < body.size())
        {
            size_t be = body.find('\n', bp);
            if (be == std::string::npos) be = body.size();
            const std::string line = Trim(body.substr(bp, be - bp));
            bp = be + 1;
            if (line.compare(0, 18, "uno-skipped-count:") == 0) i.skippedCount = std::atoi(Trim(line.substr(18)).c_str());
            else if (line.compare(0, 13, "uno-skipped: ") == 0) i.skipped.push_back(line.substr(13));
        }
        out.push_back(std::move(i));
        if (limit > 0 && int(out.size()) >= limit) break;
    }
    return out;
}

std::vector<std::string> ListBranches(const std::string& workDir)
{
    std::vector<std::string> out;
    const std::string gitDir = GitIntegration::GitDir(workDir);
    if (gitDir.empty()) return out;
    const std::string wt = WorktreeIdFromGitDir(gitDir);
    GitRunOptions o = BaseOptions(nullptr);
    o.timeoutMs = 30000;
    GitResult r = GitIntegration::RunGitArgs(workDir, { "for-each-ref", "--format=%(refname)", std::string(kRefRoot) + wt + "/" }, o);
    if (!r.ok()) return out;
    size_t pos = 0;
    while (pos < r.out.size())
    {
        size_t e = r.out.find('\n', pos);
        if (e == std::string::npos) e = r.out.size();
        const std::string line = Trim(r.out.substr(pos, e - pos));
        pos = e + 1;
        std::string w, b; std::int64_t ms = 0;
        if (ParseRefName(line, w, b, ms) && w == wt && std::find(out.begin(), out.end(), b) == out.end()) out.push_back(b);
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
        { "for-each-ref", "--contains", commit, "--format=%(refname)", kRefRoot }, chk);
    if (!c.ok() || Trim(c.out).empty()) { fail.output = fail.err = "指定のコミットは保存点ではありません"; return fail; }

    // 戻す前に、今の状態を保存点にする。add に失敗があれば（一部のファイルが保存点に入らないので）中止する
    CreateOptions co;
    co.cancel = opt.cancel;
    CreateResult pre = Create(workDir, "復元の前", co);
    if (!pre.ok) { fail.output = fail.err = "復元の前の保存点を作れなかったため中止しました: " + pre.error; return fail; }
    if (!pre.warnings.empty())
    {
        fail.output = fail.err = "復元の前の保存点に入らないファイルがあったため中止しました（戻すと失われるおそれがあります）: " + pre.warnings;
        return fail;
    }

    // 「復元の前」の保存点に入らなかったファイル（100MB 超）は戻さない（上書きすると、今の内容が失われる）
    std::set<std::string> excluded;
    for (const std::string& s : pre.skipped) excluded.insert(Lower(Slash(s)));
    std::vector<std::string> skippedUsed;

    // 戻す対象は「保存点にあるファイル」だけ（git restore は、source に無い追跡ファイルを作業ツリーから消すため、
    // "." をそのまま渡さずに、保存点のファイル一覧と突き合わせる）
    GitRunOptions lo = BaseOptions(opt.cancel);
    lo.timeoutMs = 120000;
    GitResult lt = GitIntegration::RunGitArgs(workDir, { "ls-tree", "-r", "-z", "--name-only", commit }, lo);
    if (!lt.ok()) { fail.output = fail.err = "保存点のファイル一覧を取れませんでした: " + Trim(lt.err); return fail; }
    std::vector<std::string> inTree;
    {
        size_t pos = 0;
        while (pos < lt.out.size())
        {
            size_t e = lt.out.find('\0', pos);
            if (e == std::string::npos) e = lt.out.size();
            if (e > pos) inTree.push_back(lt.out.substr(pos, e - pos));
            pos = e + 1;
        }
    }
    std::set<std::string> want;   // paths が空なら全部
    for (const std::string& p : paths) want.insert(Lower(Slash(p)));

    std::string spec;
    for (const std::string& f : inTree)
    {
        const std::string key = Lower(f);
        if (!paths.empty() && !want.count(key)) continue;
        if (excluded.count(key)) { skippedUsed.push_back(f); continue; }
        spec += ":(literal)" + f; spec.push_back('\0');
    }
    // 知らせる: 全部戻すときは今の大きいファイル（復元の前の保存点に入らなかったもの）すべて。選んだときは選んだもののうち該当するもの
    skippedUsed.clear();
    for (const std::string& s : pre.skipped)
        if (paths.empty() || want.count(Lower(Slash(s)))) skippedUsed.push_back(s);
    std::string note;
    if (!skippedUsed.empty())
    {
        note = "保存点に入らない大きいファイルは戻しません: ";
        for (size_t i = 0; i < skippedUsed.size() && i < 5; ++i) { if (i) note += "、"; note += skippedUsed[i]; }
        if (skippedUsed.size() > 5) note += " ほか " + std::to_string(skippedUsed.size() - 5) + " 件";
    }
    if (spec.empty()) { fail.output = fail.err = note.empty() ? std::string("戻すファイルがありません") : note; return fail; }

    GitRunOptions ro = opt;
    ro.stdinData = spec;
    GitResult r = GitIntegration::RunGitArgs(workDir,
        { "restore", "--source=" + commit, "--worktree", "--pathspec-from-file=-", "--pathspec-file-nul" }, ro);
    if (!note.empty()) r.output = note + (r.output.empty() ? std::string() : "\n" + r.output);
    return r;
}

int Prune(const std::string& workDir, const std::string& branch, const PruneConfig& cfg, std::int64_t now)
{
    const std::string br = BranchOrCurrent(workDir, branch);
    const std::vector<Info> list = List(workDir, br);   // 新しい順
    if (list.size() < 2) return 0;
    std::vector<std::int64_t> times;
    for (const Info& i : list) times.push_back(i.time);
    const std::vector<bool> keep = SelectKeep(times, now, cfg);
    std::string cmds;
    size_t dropped = 0;
    for (size_t i = 0; i < list.size(); ++i)
    {
        if (keep[i]) continue;
        cmds += "delete " + list[i].ref + " " + list[i].commit + "\n";   // 旧値を渡す（その間に動いていたら失敗＝何も消えない）
        ++dropped;
    }
    if (dropped == 0 || dropped < size_t(std::max(cfg.minDrop, 1))) return 0;
    GitRunOptions o = BaseOptions(nullptr);
    o.timeoutMs = 60000;
    o.stdinData = cmds;
    GitResult up = GitIntegration::RunGitArgs(workDir, { "update-ref", "--stdin" }, o);   // EOF でまとめて 1 つのトランザクション
    return up.ok() ? int(dropped) : 0;
}

BeforeOpResult CreateBeforeOperation(const std::string& workDir, const std::string& label,
                                     const std::atomic<bool>* cancel, int timeoutMs)
{
    if (workDir.empty() || !GitIntegration::IsRepo(workDir)) return BeforeOpResult::Skipped;
    CreateOptions co;
    co.cancel = cancel;
    co.timeoutMs = timeoutMs;
    CreateResult r = Create(workDir, label + "の前", co);
    if (!r.warnings.empty()) Logger::Warn("保存点に入らなかったファイルがあります（{}）: {}", label, r.warnings);
    if (!r.pushLeakWarning.empty()) Logger::Warn("保存点: {}", r.pushLeakWarning);
    if (r.timedOut) { Logger::Warn("保存点を作れませんでした（{}）: 時間切れ", label); return BeforeOpResult::TimedOut; }
    if (r.cancelled) { Logger::Warn("保存点を作れませんでした（{}）: 中止", label); return BeforeOpResult::Cancelled; }
    if (!r.ok) { Logger::Warn("保存点を作れませんでした（{}）: {}", label, r.error); return BeforeOpResult::Failed; }
    if (r.created) { Logger::Info("保存点を作りました（{}の前）: {}", label, r.commit.substr(0, 8)); return BeforeOpResult::Created; }
    return BeforeOpResult::Unchanged;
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
    std::atomic<bool> cancel{false};
    std::atomic<bool> leakLogged{false};   // ワーカーが s.mu を取らずに触れるよう atomic
};
SchedState& Sched() { static SchedState s; return s; }

// 動いている取得を止めて回収する（s.mu を持った状態で呼ぶ）
void StopWorker(SchedState& s)
{
    if (!s.worker.joinable()) return;
    s.cancel.store(true);
    s.worker.join();
    s.cancel.store(false);
    s.running.store(false);
}
} // namespace

void SchedulerTick(const std::string& root, bool allow, int intervalSec)
{
    SchedState& s = Sched();
    std::lock_guard<std::mutex> lk(s.mu);
    if (s.worker.joinable() && !s.running.load()) s.worker.join();
    if (root.empty() || s.root != root)
    {
        StopWorker(s);   // プロジェクトを閉じた・切り替えた: 前のプロジェクトの取得はキャンセルして回収する
        s.leakLogged.store(false);
    }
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
            const std::string leak = PushLeakRisk(root);
            if (!leak.empty())
            {
                if (!s.leakLogged.exchange(true)) Logger::Warn("自動の保存点を止めています: {}", leak);
            }
            else
            {
                CreateOptions co;
                co.cancel = &s.cancel;
                CreateResult r = Create(root, "自動保存", co);   // 作成は mutex の中、間引きはその外
                if (!r.ok) { if (!r.cancelled) Logger::Warn("自動の保存点を作れませんでした: {}", r.error); }
                else if (r.created)
                {
                    Logger::Info("自動の保存点を作りました: {}", r.commit.substr(0, 8));
                    if (!s.cancel.load()) Prune(root, std::string(), PruneConfig{}, NowSec());
                }
                if (!r.warnings.empty()) Logger::Warn("自動の保存点に入らなかったファイルがあります: {}", r.warnings);
            }
        }
        s.running.store(false);
    });
}

void SchedulerShutdown()
{
    SchedState& s = Sched();
    std::lock_guard<std::mutex> lk(s.mu);
    StopWorker(s);
    s.root.clear();
}

} // namespace dx12e::gitcheckpoint
