#include "project/GitLfsLocks.h"

#include <algorithm>
#include <cctype>
#include <filesystem>

#pragma warning(push)
#pragma warning(disable: 4189 4456 4458 4267 4996)
#include <nlohmann/json.hpp>
#pragma warning(pop)

namespace dx12e::gitlocks
{

namespace
{
using json = nlohmann::json;
namespace fs = std::filesystem;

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

std::string StringOf(const json& j, const char* key)
{
    auto it = j.find(key);
    if (it == j.end()) return {};
    if (it->is_string()) return it->get<std::string>();
    if (it->is_number_integer()) return std::to_string(it->get<long long>());
    return {};
}

void ParseArray(const json& arr, bool mine, std::vector<LfsLock>& out)
{
    if (!arr.is_array()) return;
    for (const json& e : arr)
    {
        if (!e.is_object()) continue;
        LfsLock l;
        l.id       = StringOf(e, "id");
        l.path     = Slash(StringOf(e, "path"));
        l.lockedAt = StringOf(e, "locked_at");
        auto ow = e.find("owner");
        if (ow != e.end())
        {
            if (ow->is_string()) l.owner = ow->get<std::string>();
            else if (ow->is_object()) l.owner = StringOf(*ow, "name");
        }
        l.mine = mine;
        if (!l.path.empty()) out.push_back(std::move(l));
    }
}

std::string FirstLine(const std::string& s)
{
    size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return {};
    size_t e = s.find_first_of("\r\n", b);
    std::string line = s.substr(b, e == std::string::npos ? std::string::npos : e - b);
    if (line.size() > 160) line.resize(160);
    return line;
}
} // namespace

bool ParseLocksJson(const std::string& text, std::vector<LfsLock>& out)
{
    out.clear();
    json j = json::parse(text, nullptr, /*allow_exceptions=*/false);
    if (j.is_discarded()) return false;
    if (j.is_array()) { ParseArray(j, false, out); return true; }
    if (j.is_object())
    {
        // --verify の形。ours は自分のロック、theirs は他人のロック
        const bool hasKey = j.contains("ours") || j.contains("theirs");
        if (!hasKey) return false;
        if (j.contains("ours"))   ParseArray(j["ours"], true, out);
        if (j.contains("theirs")) ParseArray(j["theirs"], false, out);
        return true;
    }
    return false;
}

Availability ClassifyLocksFailure(const std::string& errText, std::string* reason)
{
    const std::string low = Lower(errText);
    auto has = [&](const char* s) { return low.find(s) != std::string::npos; };
    Availability a = Availability::Error;
    std::string r;
    if (has("is not a git command") || has("git-lfs: command not found") || has("'lfs' is not"))
    { a = Availability::NoLfs; r = "Git LFS が入っていません"; }
    else if (has("not supported") || has("does not support") || has("locking is disabled") || has("lock api")
             || has("lfs locking") || has("unsupported") || has("not implemented"))
    { a = Availability::Unsupported; r = "このサーバーはファイルロックに対応していません"; }
    else if (has("404") || has("not found"))
    {
        // 404 は「権限がない」（GitHub は権限のないリポジトリを 404 で返す）と「ロックの API が無い」の区別がつかない
        a = Availability::Unsupported; r = "ロックを使えません（権限がないか、サーバーが非対応）";
    }
    else if (has("does not appear to be a git repository") || has("no such remote") || has("no remote")
             || has("no configured push destination"))
    { a = Availability::NoRemote; r = "リモートが設定されていません"; }
    else if (has("not a git lfs repo") || has("not a git repository"))
    { a = Availability::NotLfsRepo; r = "このリポジトリは LFS を使っていません"; }
    else
    {
        r = FirstLine(errText);
        if (r.empty()) r = "ロックの一覧を取得できませんでした";
    }
    if (reason) *reason = r;
    return a;
}

std::string AvailabilityText(Availability a)
{
    switch (a)
    {
    case Availability::Available:   return {};
    case Availability::Unknown:     return "確認中です";
    case Availability::NoGit:       return "git が見つかりません";
    case Availability::NoLfs:       return "Git LFS が入っていません";
    case Availability::NotLfsRepo:  return "このリポジトリは LFS を使っていません";
    case Availability::NoRemote:    return "リモートが設定されていません";
    case Availability::Unsupported: return "ロックを使えません（権限がないか、サーバーが非対応）";
    case Availability::Error:       return "ロックの一覧を取得できませんでした";
    }
    return {};
}

std::vector<std::string> SelfNameCandidates(const std::string& remoteUrl, const std::vector<std::string>& configNames,
                                            const std::string& ghUser)
{
    std::vector<std::string> out;
    auto add = [&](std::string n)
    {
        const size_t b = n.find_first_not_of(" \t\r\n");
        if (b == std::string::npos) return;
        n = n.substr(b, n.find_last_not_of(" \t\r\n") - b + 1);
        if (n.empty()) return;
        for (const std::string& e : out) if (Lower(e) == Lower(n)) return;
        out.push_back(std::move(n));
    };
    // https://user@host/... （パスワード付きなら user:pass@ の user だけ）。ssh の "git@host" は共通の名前なので使わない。
    const size_t scheme = remoteUrl.find("://");
    if (scheme != std::string::npos)
    {
        const size_t hostStart = scheme + 3;
        const size_t slash = remoteUrl.find('/', hostStart);
        const std::string auth = remoteUrl.substr(hostStart, slash == std::string::npos ? std::string::npos : slash - hostStart);
        const size_t at = auth.rfind('@');
        if (at != std::string::npos)
        {
            std::string user = auth.substr(0, at);
            const size_t colon = user.find(':');
            if (colon != std::string::npos) user.resize(colon);
            if (Lower(user) != "git") add(user);
        }
    }
    for (const std::string& n : configNames) add(n);
    add(ghUser);
    return out;
}

bool MarkMine(std::vector<LfsLock>& locks, const std::vector<std::string>& selfNames)
{
    if (selfNames.empty()) return false;
    for (LfsLock& l : locks)
    {
        l.mine = false;
        for (const std::string& n : selfNames)
            if (!l.owner.empty() && Lower(l.owner) == Lower(n)) { l.mine = true; break; }
    }
    return true;
}

LocksResult QueryLocks(const std::string& workDir, const std::atomic<bool>* cancel)
{
    LocksResult res;
    if (!GitIntegration::IsGitAvailable()) { res.avail = Availability::NoGit; res.reason = AvailabilityText(res.avail); return res; }
    if (!GitIntegration::IsLfsAvailable()) { res.avail = Availability::NoLfs; res.reason = AvailabilityText(res.avail); return res; }
    if (!GitIntegration::GetLfsInfo(workDir).repoUsesLfs) { res.avail = Availability::NotLfsRepo; res.reason = AvailabilityText(res.avail); return res; }
    if (GitIntegration::RemoteUrl(workDir).empty()) { res.avail = Availability::NoRemote; res.reason = AvailabilityText(res.avail); return res; }

    GitRunOptions opt = GitIntegration::NetworkOptions(cancel);
    opt.timeoutMs = 30000;
    opt.optionalLocks = false;

    GitResult r = GitIntegration::RunGitArgs(workDir, { "lfs", "locks", "--verify", "--json" }, opt);
    bool verified = r.ok();
    if (!r.ok() && r.exitCode != kGitExitCancelled && r.exitCode != kGitExitTimeout)
    {
        std::string why;
        const Availability a = ClassifyLocksFailure(r.err.empty() ? r.output : r.err, &why);
        if (a == Availability::Error)
            r = GitIntegration::RunGitArgs(workDir, { "lfs", "locks", "--json" }, opt);   // 古い git-lfs は --verify が無い
        else { res.avail = a; res.reason = why; return res; }
    }
    if (!r.ok())
    {
        if (r.exitCode == kGitExitCancelled) { res.avail = Availability::Unknown; res.reason = "中止しました"; return res; }
        if (r.exitCode == kGitExitTimeout)   { res.avail = Availability::Error; res.reason = "時間切れでロックの一覧を取得できませんでした"; return res; }
        res.avail = ClassifyLocksFailure(r.err.empty() ? r.output : r.err, &res.reason);
        return res;
    }
    if (!ParseLocksJson(r.out, res.locks))
    {
        res.avail = Availability::Error;
        res.reason = "ロックの一覧を読めませんでした";
        return res;
    }
    res.avail = Availability::Available;
    res.verified = verified;
    if (verified) res.ownerKnown = true;
    else
    {
        // --verify が使えない古い git-lfs: 自分の名前と owner を比べて自分のロックを判定する。判定できなければ中立の表示にする
        GitRunOptions co = GitIntegration::NetworkOptions(cancel);
        co.timeoutMs = 15000;
        co.optionalLocks = false;
        std::vector<std::string> cfg;
        for (const char* key : { "lfs.username", "credential.username" })
        {
            GitResult c = GitIntegration::RunGitArgs(workDir, { "config", "--get", key }, co);
            if (c.ok()) cfg.push_back(c.out);
        }
        res.ownerKnown = MarkMine(res.locks, SelfNameCandidates(GitIntegration::RemoteUrl(workDir), cfg, GitIntegration::GitHubUserPeek()));
    }
    return res;
}

GitResult Lock(const std::string& workDir, const std::string& relPath, const std::atomic<bool>* cancel)
{
    GitRunOptions opt = GitIntegration::NetworkOptions(cancel);
    opt.timeoutMs = 60000;
    if (!gitparse::IsSafeGitArgument(relPath))
    {
        GitResult r; r.exitCode = kGitExitLaunchFailed; r.output = r.err = "パスが不正です"; return r;
    }
    return GitIntegration::RunGitArgs(workDir, { "lfs", "lock", "--", relPath }, opt);
}

GitResult Unlock(const std::string& workDir, const std::string& relPath, bool force, const std::atomic<bool>* cancel)
{
    GitRunOptions opt = GitIntegration::NetworkOptions(cancel);
    opt.timeoutMs = 60000;
    if (!gitparse::IsSafeGitArgument(relPath))
    {
        GitResult r; r.exitCode = kGitExitLaunchFailed; r.output = r.err = "パスが不正です"; return r;
    }
    std::vector<std::string> args = { "lfs", "unlock" };
    if (force) args.push_back("--force");
    args.push_back("--");
    args.push_back(relPath);
    return GitIntegration::RunGitArgs(workDir, args, opt);
}

std::string ToRepoRelative(const std::string& root, const std::string& path)
{
    std::string r = Slash(root);
    while (!r.empty() && r.back() == '/') r.pop_back();
    std::string p = Slash(path);
    const bool absolute = (p.size() >= 2 && p[1] == ':') || (!p.empty() && p[0] == '/');
    if (!absolute)
    {
        if (p.rfind("./", 0) == 0) p = p.substr(2);
        if (p == ".." || p.rfind("../", 0) == 0 || p.find("/../") != std::string::npos) return {};
        return p;
    }
    if (r.empty()) return {};
    const std::string lp = Lower(p), lr = Lower(r);
    if (lp.size() <= lr.size() + 1 || lp.compare(0, lr.size(), lr) != 0 || lp[lr.size()] != '/') return {};
    std::string rel = p.substr(r.size() + 1);
    if (rel == ".." || rel.rfind("../", 0) == 0 || rel.find("/../") != std::string::npos) return {};
    return rel;
}

const LfsLock* FindLock(const std::vector<LfsLock>& locks, const std::string& relPath)
{
    const std::string key = Lower(Slash(relPath));
    for (const LfsLock& l : locks)
        if (Lower(l.path) == key) return &l;
    return nullptr;
}

// ---- LockService ----

namespace
{
std::int64_t NowMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}
} // namespace

void LockService::SetRoot(const std::string& root)
{
    std::lock_guard<std::mutex> lk(m_mu);
    if (m_root == root) return;
    m_root = root;
    m_cache = LocksResult{};
    m_available.store(false);
    m_count.store(0);
    m_rootDirty = true;
    m_cancel.store(true);   // 古いルートの取得は捨てる
    ++m_generation;
    m_cv.notify_all();
}

void LockService::NoteVisible()
{
    const bool wasHidden = (NowMs() - m_visibleStamp.load()) > 5000;
    m_visibleStamp.store(NowMs());
    if (wasHidden) { m_refreshRequested.store(true); m_cv.notify_all(); }   // 見え始めたら 1 回取る
    EnsureThread();
}

void LockService::RequestRefresh()
{
    m_visibleStamp.store(NowMs());
    m_refreshRequested.store(true);
    EnsureThread();
    m_cv.notify_all();
}

void LockService::EnsureThread()
{
    if (m_thread.joinable()) return;
    std::lock_guard<std::mutex> lk(m_mu);
    if (m_thread.joinable() || m_stop.load()) return;
    m_thread = std::thread([this] { Loop(); });
}

LocksResult LockService::Peek() const
{
    std::lock_guard<std::mutex> lk(m_mu);
    return m_cache;
}

LockState LockService::StateFor(const std::string& relPath) const
{
    std::lock_guard<std::mutex> lk(m_mu);
    if (m_cache.avail != Availability::Available) return LockState::None;
    const LfsLock* l = FindLock(m_cache.locks, relPath);
    if (!l) return LockState::None;
    if (!m_cache.ownerKnown) return LockState::Locked;   // 自分か他人か分からない
    return l->mine ? LockState::Mine : LockState::Other;
}

std::string LockService::OtherOwnerOf(const std::string& relPath) const
{
    std::lock_guard<std::mutex> lk(m_mu);
    if (m_cache.avail != Availability::Available || !m_cache.ownerKnown) return {};
    const LfsLock* l = FindLock(m_cache.locks, relPath);
    if (!l || l->mine) return {};
    return l->owner.empty() ? std::string("他の人") : l->owner;
}

void LockService::Loop()
{
    std::int64_t lastFetch = 0;
    while (!m_stop.load())
    {
        {
            std::unique_lock<std::mutex> lk(m_mu);
            m_cv.wait_for(lk, std::chrono::seconds(1));
        }
        if (m_stop.load()) break;
        const std::int64_t now = NowMs();
        const bool visible = (now - m_visibleStamp.load()) <= 5000;
        if (!visible) continue;
        std::string root;
        bool dirty = false;
        {
            std::lock_guard<std::mutex> lk(m_mu);
            root = m_root;
            dirty = m_rootDirty;
            m_rootDirty = false;
        }
        if (root.empty()) continue;
        const bool due = (lastFetch == 0) || (now - lastFetch) >= std::int64_t(m_intervalSec.load()) * 1000;
        if (!(due || dirty || m_refreshRequested.exchange(false))) continue;
        m_cancel.store(false);
        m_busy.store(true);
        LocksResult r = QueryLocks(root, &m_cancel);
        lastFetch = NowMs();
        m_busy.store(false);
        std::lock_guard<std::mutex> lk(m_mu);
        if (m_root != root) continue;   // 取得中にプロジェクトが変わった
        if (r.avail == Availability::Unknown) continue;   // 中止
        m_cache = std::move(r);
        m_available.store(m_cache.avail == Availability::Available);
        m_count.store(int(m_cache.locks.size()));
        ++m_generation;
    }
}

void LockService::Shutdown()
{
    m_stop.store(true);
    m_cancel.store(true);
    m_cv.notify_all();
    if (m_thread.joinable()) m_thread.join();
}

} // namespace dx12e::gitlocks
