#include "project/GitStatusService.h"
#include "core/Logger.h"

#include <Windows.h>

#include <algorithm>
#include <chrono>
#include <cwctype>
#include <filesystem>

namespace fs = std::filesystem;

namespace dx12e
{

namespace
{

using Clock = std::chrono::steady_clock;

std::wstring Utf8ToWide(const std::string& s)
{
    if (s.empty()) return std::wstring();
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), w.data(), len);
    return w;
}

std::wstring Lower(std::wstring s)
{
    for (wchar_t& c : s) c = static_cast<wchar_t>(std::towlower(c));
    return s;
}

bool StartsWith(const std::wstring& s, const wchar_t* prefix)
{
    const size_t n = wcslen(prefix);
    return s.size() >= n && s.compare(0, n, prefix) == 0;
}

bool EndsWith(const std::wstring& s, const wchar_t* suffix)
{
    const size_t n = wcslen(suffix);
    return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}

// 監視で拾った変更の種類
enum : unsigned
{
    kEvNone      = 0,
    kEvGit       = 1,   // .git の中の意味のある変化（HEAD / index / refs …）
    kEvRefs      = 2,   // ブランチ・タグ・remote の変化（ブランチ一覧の取り直しが要る）
    kEvConfig    = 4,   // .git/config の変化（remote の URL が変わったかも）
    kEvWorkTree  = 8,   // 作業ツリーのファイル
};

// .git（または git ディレクトリ）の中の相対パス（小文字・'\' 区切り）が意味のある変化か
unsigned ClassifyGitInternal(const std::wstring& rest)
{
    if (rest.empty()) return kEvGit;
    if (EndsWith(rest, L".lock")) return kEvNone;
    if (rest == L"head" || rest == L"index" || rest == L"merge_head" || rest == L"cherry_pick_head"
        || rest == L"revert_head" || rest == L"orig_head")
        return kEvGit;
    if (rest == L"packed-refs") return kEvGit | kEvRefs;
    if (rest == L"config")      return kEvGit | kEvConfig;
    if (StartsWith(rest, L"refs\\")) return kEvGit | kEvRefs;
    if (StartsWith(rest, L"rebase-merge") || StartsWith(rest, L"rebase-apply")) return kEvGit;
    return kEvNone;   // objects / logs / lfs / hooks など
}

// 作業ツリーの相対パス（小文字・'\' 区切り）のうち、無視してよい派生物
bool IsNoisyWorkTreePath(const std::wstring& rel)
{
    static const wchar_t* kPrefixes[] = {
        L".dx12\\", L".vs\\", L"assets\\.texcache\\", L"assets\\.thumbcache\\",
        L"assets\\.modelcache\\", L"assets\\scenes\\.autosave\\",
        L"build\\", L"out\\",   // ビルド出力（書き込みが続いて取り直しの嵐になる）
    };
    for (const wchar_t* p : kPrefixes)
        if (StartsWith(rel, p)) return true;
    if (EndsWith(rel, L".tmp")) return true;
    return false;
}

} // namespace

// ReadDirectoryChangesW の 1 本ぶん
struct GitStatusService::Watcher
{
    HANDLE                dir = INVALID_HANDLE_VALUE;
    HANDLE                ev  = nullptr;
    OVERLAPPED            ov{};
    std::vector<DWORD>    buf = std::vector<DWORD>(16384);   // 64KB（DWORD 境界）
    bool                  pending = false;
    bool                  gitDirOnly = false;   // true: 監視先自体が git ディレクトリ（全パスが git 内部）

    bool Start(const std::wstring& path, bool isGitDir)
    {
        Stop();
        gitDirOnly = isGitDir;
        dir = CreateFileW(path.c_str(), FILE_LIST_DIRECTORY,
                          FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                          OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
        if (dir == INVALID_HANDLE_VALUE) return false;
        ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!ev) { Stop(); return false; }
        return Issue();
    }

    bool Issue()
    {
        ZeroMemory(&ov, sizeof(ov));
        ov.hEvent = ev;
        ResetEvent(ev);
        const DWORD filter = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME
                           | FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE
                           | FILE_NOTIFY_CHANGE_CREATION;
        DWORD ignored = 0;
        pending = ReadDirectoryChangesW(dir, buf.data(), static_cast<DWORD>(buf.size() * sizeof(DWORD)),
                                        TRUE, filter, &ignored, &ov, nullptr) != FALSE;
        return pending;
    }

    void Stop()
    {
        if (dir != INVALID_HANDLE_VALUE)
        {
            if (pending) { CancelIoEx(dir, &ov); DWORD n = 0; GetOverlappedResult(dir, &ov, &n, TRUE); }
            CloseHandle(dir);
            dir = INVALID_HANDLE_VALUE;
        }
        if (ev) { CloseHandle(ev); ev = nullptr; }
        pending = false;
    }

    // 完了した通知を全部読んで種類を返す。ok=false は監視が壊れた（再開できなかった）こと。
    unsigned Poll(bool& ok)
    {
        ok = true;
        unsigned flags = kEvNone;
        while (pending)
        {
            DWORD bytes = 0;
            if (!GetOverlappedResult(dir, &ov, &bytes, FALSE))
            {
                if (GetLastError() == ERROR_IO_INCOMPLETE) break;
                pending = false; ok = false; break;   // 監視が失敗した
            }
            if (bytes == 0)
            {
                flags |= kEvGit | kEvRefs | kEvConfig | kEvWorkTree;   // バッファ溢れ: 何が変わったか分からない
            }
            else
            {
                const char* p = reinterpret_cast<const char*>(buf.data());
                for (;;)
                {
                    const auto* info = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(p);
                    std::wstring rel(info->FileName, info->FileNameLength / sizeof(wchar_t));
                    rel = Lower(std::move(rel));
                    if (gitDirOnly)
                    {
                        flags |= ClassifyGitInternal(rel);
                    }
                    else if (rel == L".git" || StartsWith(rel, L".git\\"))
                    {
                        flags |= ClassifyGitInternal(rel.size() > 5 ? rel.substr(5) : std::wstring());
                    }
                    else if (!IsNoisyWorkTreePath(rel))
                    {
                        flags |= kEvWorkTree;
                    }
                    if (info->NextEntryOffset == 0) break;
                    p += info->NextEntryOffset;
                }
            }
            if (!Issue()) { ok = false; break; }
        }
        return flags;
    }
};

GitStatusService::GitStatusService()
{
    m_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    m_thread = std::thread([this] { WorkerMain(); });
}

GitStatusService::~GitStatusService()
{
    Stop();
    if (m_wake) { CloseHandle(static_cast<HANDLE>(m_wake)); m_wake = nullptr; }
}

void GitStatusService::Stop()
{
    m_stop.store(true);
    if (m_wake) SetEvent(static_cast<HANDLE>(m_wake));
    if (m_thread.joinable()) m_thread.join();
}

void GitStatusService::SetRoot(const std::string& dir)
{
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        if (m_root == dir) return;
        m_root = dir;
        // 前のプロジェクトの状態は捨てる（次のスナップショットが届くまで、古い結果を別のプロジェクトに見せない）
        m_latest      = GitSnapshot{};
        m_hasLatest   = false;
        m_fresh       = false;
        m_fetchNotice = 0;
    }
    m_wantFull.store(true);
    SetEvent(static_cast<HANDLE>(m_wake));
}

void GitStatusService::SetActive(bool visible)
{
    if (m_active.exchange(visible) == visible) return;
    if (visible) m_wantFull.store(true);
    SetEvent(static_cast<HANDLE>(m_wake));
}

void GitStatusService::RequestRefresh(bool full)
{
    if (full) m_wantFull.store(true); else m_wantLight.store(true);
    SetEvent(static_cast<HANDLE>(m_wake));
}

void GitStatusService::SetBusy(bool busy)
{
    if (m_busy.exchange(busy) != busy && m_wake) SetEvent(static_cast<HANDLE>(m_wake));   // 待ちの時刻を計算し直させる
}

void GitStatusService::SetAutoFetch(bool enabled, int intervalSec)
{
    m_autoFetch.store(enabled);
    m_fetchIntervalSec.store((std::max)(30, intervalSec));
    if (m_wake) SetEvent(static_cast<HANDLE>(m_wake));
}

void GitStatusService::SetFetchAllowed(bool allowed)
{
    if (m_fetchAllowed.exchange(allowed) != allowed && m_wake) SetEvent(static_cast<HANDLE>(m_wake));
}

bool GitStatusService::TakeSnapshot(GitSnapshot& out)
{
    std::lock_guard<std::mutex> lk(m_mutex);
    if (!m_fresh) return false;
    out = m_latest;
    m_fresh = false;
    return true;
}

bool GitStatusService::PeekSnapshot(GitSnapshot& out) const
{
    std::lock_guard<std::mutex> lk(m_mutex);
    if (!m_hasLatest) return false;
    out = m_latest;
    return true;
}

bool GitStatusService::TakeFetchNotice(int& newCommits)
{
    std::lock_guard<std::mutex> lk(m_mutex);
    if (m_fetchNotice <= 0) return false;
    newCommits = m_fetchNotice;
    m_fetchNotice = 0;
    return true;
}

// ===========================================================================
// ワーカー
// ===========================================================================
void GitStatusService::Refresh(bool full, const std::string& root)
{
    GitSnapshot s;
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        if (m_hasLatest) s = m_latest;   // 軽い更新では全部取り直しの項目を持ち越す
    }

    // ---- 環境（最初の 1 回だけ）----
    if (!m_envChecked || m_envRecheck.exchange(false))
    {
        GitIntegration::InvalidateLfsCache();   // インストール直後の取り直し。ここで 1 回だけ git lfs version を起動する
        m_env = GitSnapshot{};
        m_env.gitAvailable = GitIntegration::IsGitAvailable();
        if (m_env.gitAvailable)
        {
            m_env.ghAvailable = GitIntegration::IsGhAvailable();
            m_env.lfsInstalled = GitIntegration::IsLfsAvailable();
        }
        m_env.envChecked = true;
        m_envChecked = true;
    }
    s.envChecked   = true;
    s.gitAvailable = m_env.gitAvailable;
    s.ghAvailable  = m_env.ghAvailable;
    s.lfsInstalled = m_env.lfsInstalled;
    s.full         = full;

    if (!s.gitAvailable || root.empty())
    {
        s.isRepo = false;
    }
    else
    {
        bool isRepo = s.isRepo;
        if (full || !isRepo)
        {
            // リポジトリでない間の軽い更新は、.git があるかを見るだけ（プロセスを起動しない）
            std::error_code ec;
            if (full || fs::exists(fs::path(Utf8ToWide(root)) / L".git", ec))
                isRepo = GitIntegration::IsRepo(root);
        }
        s.isRepo = isRepo;
        if (isRepo)
        {
            const GitStatusResult st = GitIntegration::QueryStatus(root, /*optionalLocks=*/false, &m_stop);
            if (st.ok)
            {
                s.statusError.clear();
                s.status    = st.snap;
                s.changes.clear();
                for (const auto& e : st.snap.entries)
                    s.changes.push_back({ e.path, e.uiStatus, e.staged });
                s.conflicts = st.snap.conflicts;
                s.branch    = st.snap.branch.head;
                s.detached  = st.snap.branch.detached;
                s.upstream  = st.snap.branch.upstream;
                if (st.snap.branch.hasAheadBehind) { s.ahead = st.snap.branch.ahead; s.behind = st.snap.branch.behind; }
                else                               { s.ahead = -1; s.behind = -1; }
            }
            else
            {
                s.statusError = st.error;
            }
            s.repoState = GitIntegration::GetRepoState(root);
            if (full)
            {
                s.remoteUrl  = GitIntegration::RemoteUrl(root);
                s.branchRefs = GitIntegration::ListBranchRefs(root);
                s.branches.clear();
                for (const auto& b : s.branchRefs) s.branches.push_back(b.name);
                s.lfs       = GitIntegration::GetLfsInfo(root);
            }
        }
        else
        {
            s = GitSnapshot{};
            s.envChecked = true; s.gitAvailable = m_env.gitAvailable;
            s.ghAvailable = m_env.ghAvailable; s.lfsInstalled = m_env.lfsInstalled;
            s.full = full;
        }
    }

    if (m_stop.load()) return;
    std::lock_guard<std::mutex> lk(m_mutex);
    if (m_root != root) return;   // 取得中にルートが変わった（古い結果は捨てる）
    s.revision = ++m_revision;
    m_latest   = std::move(s);
    m_hasLatest = true;
    m_fresh     = true;
}

void GitStatusService::DoAutoFetch(const std::string& root)
{
    int before = 0;
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        before = m_latest.behind < 0 ? 0 : m_latest.behind;
    }
    GitRunOptions opt = GitIntegration::NetworkOptions(&m_stop);
    opt.timeoutMs = 120000;
    // 背景のフェッチは、パスフレーズ・ホスト鍵の確認などの入力待ちで固まらせない（失敗にする）。
    // 利用者が決めた ssh のコマンド（環境変数 GIT_SSH_COMMAND → core.sshCommand）があればそれを使い、BatchMode だけ足す。
    {
        std::string ssh;
        char buf[2048] = {};
        const DWORD n = GetEnvironmentVariableA("GIT_SSH_COMMAND", buf, static_cast<DWORD>(sizeof(buf)));
        if (n > 0 && n < sizeof(buf)) ssh.assign(buf, n);
        if (ssh.empty())
        {
            const GitResult c = GitIntegration::RunGitArgs(root, { "config", "--get", "core.sshCommand" });
            if (c.ok()) ssh = c.out;
            while (!ssh.empty() && (ssh.back() == '\n' || ssh.back() == '\r' || ssh.back() == ' ')) ssh.pop_back();
        }
        if (ssh.empty()) ssh = "ssh";
        if (ssh.find("BatchMode") == std::string::npos) ssh += " -o BatchMode=yes";
        opt.extraEnv.emplace_back("GIT_SSH_COMMAND", ssh);
        opt.extraEnv.emplace_back("SSH_ASKPASS_REQUIRE", "never");
    }
    const GitResult r = GitIntegration::Fetch(root, opt);
    if (m_stop.load()) return;
    Refresh(/*full=*/true, root);
    if (!r.ok()) return;
    std::lock_guard<std::mutex> lk(m_mutex);
    const int after = m_latest.behind < 0 ? 0 : m_latest.behind;
    if (after > before) m_fetchNotice += after - before;
}

void GitStatusService::WorkerMain()
{
    constexpr long long kDebounceMs = 300;    // 最後の変化からこれだけ静かになったら取り直す
    constexpr long long kMaxWaitMs  = 2000;   // 変化が続いていても、最初の変化からこれだけ待ったら取り直す（ビルド中などで永久に延ばさない）
    Watcher rootW, gitW, commonW;
    std::string watchedRoot;
    bool watching = false;       // 監視を張った状態か
    bool watchOk  = false;       // 監視が動いているか（false なら定期確認に戻る）
    std::string gitWatchRoot;    // gitW / commonW を張った時のルート
    bool pendingEvent = false, pendingFull = false;
    Clock::time_point lastEvent{}, firstEvent{}, lastRunEnd = Clock::now(), lastFetch = Clock::now(), lastPoll = Clock::now();
    std::chrono::milliseconds lastRunDur{0};

    while (!m_stop.load())
    {
        // ---- 待つ ----
        HANDLE hs[4];
        DWORD n = 0;
        hs[n++] = static_cast<HANDLE>(m_wake);
        if (watching && rootW.ev)   hs[n++] = rootW.ev;
        if (watching && gitW.ev)    hs[n++] = gitW.ev;
        if (watching && commonW.ev) hs[n++] = commonW.ev;
        // 「次に何かする時刻」まで待つ（1 秒ごとに起きない）。監視のイベントと m_wake が起こしてくれるので、
        // 予定が無ければ無期限に待つ。
        DWORD timeout = INFINITE;
        if (m_active.load())
        {
            const auto now = Clock::now();
            auto lowerTo = [&](long long ms) {
                const DWORD d = static_cast<DWORD>((std::max<long long>)(10, (std::min<long long>)(ms, 3600000)));
                if (timeout == INFINITE || d < timeout) timeout = d;
            };
            std::string curRoot;
            {
                std::lock_guard<std::mutex> lk(m_mutex);
                curRoot = m_root;
            }
            if (!curRoot.empty())
            {
                if (!watching || watchedRoot != curRoot) timeout = 0;   // 監視を張る
                if (pendingEvent)
                {
                    const auto since = std::chrono::duration_cast<std::chrono::milliseconds>(now - lastEvent).count();
                    const auto total = std::chrono::duration_cast<std::chrono::milliseconds>(now - firstEvent).count();
                    lowerTo((std::min)(kDebounceMs - since, kMaxWaitMs - total));
                }
                if (watching && !watchOk)   // 監視が使えないときだけ 5 秒ごとの確認
                    lowerTo(5000 - std::chrono::duration_cast<std::chrono::milliseconds>(now - lastPoll).count());
                if (m_autoFetch.load() && m_fetchAllowed.load() && !m_busy.load())
                    lowerTo(static_cast<long long>(m_fetchIntervalSec.load()) * 1000
                            - std::chrono::duration_cast<std::chrono::milliseconds>(now - lastFetch).count());
            }
        }
        WaitForMultipleObjects(n, hs, FALSE, timeout);
        if (m_stop.load()) break;

        // ---- 窓が見えていない間は何もしない（監視も止める）----
        if (!m_active.load())
        {
            if (watching) { rootW.Stop(); gitW.Stop(); commonW.Stop(); watching = false; watchedRoot.clear(); gitWatchRoot.clear(); }
            pendingEvent = pendingFull = false;
            continue;
        }

        std::string root;
        {
            std::lock_guard<std::mutex> lk(m_mutex);
            root = m_root;
        }
        if (root.empty()) continue;

        // ---- 監視の開始 ----
        if (!watching || watchedRoot != root)
        {
            rootW.Stop(); gitW.Stop(); commonW.Stop(); gitWatchRoot.clear();
            watchOk = rootW.Start(Utf8ToWide(root), /*isGitDir=*/false);
            watching = true;
            watchedRoot = root;
            m_wantFull.store(true);
            lastFetch = Clock::now() - std::chrono::seconds(m_fetchIntervalSec.load()) + std::chrono::seconds(10);
        }

        // ---- 変化の取り込み ----
        bool ok = true;
        unsigned flags = rootW.Poll(ok);
        if (!ok) { watchOk = false; rootW.Stop(); }   // 壊れた監視は閉じる（シグナルのまま残ると待ちが空回りする）
        if (gitW.ev)
        {
            bool gok = true;
            flags |= gitW.Poll(gok);
            if (!gok) gitW.Stop();
        }
        if (commonW.ev)
        {
            bool cok = true;
            flags |= commonW.Poll(cok);
            if (!cok) commonW.Stop();
        }
        if (flags & kEvWorkTree) m_fsEvents.fetch_add(1);
        if (flags != kEvNone)
        {
            if (!pendingEvent) firstEvent = Clock::now();
            pendingEvent = true;
            lastEvent = Clock::now();
            if (flags & (kEvRefs | kEvConfig)) pendingFull = true;
        }

        // ---- 取り直しを起動するか ----
        bool doFull  = m_wantFull.exchange(false);
        bool doLight = m_wantLight.exchange(false);
        if (pendingEvent)
        {
            const auto now = Clock::now();
            const auto since = std::chrono::duration_cast<std::chrono::milliseconds>(now - lastEvent);
            const auto gap   = std::chrono::duration_cast<std::chrono::milliseconds>(now - lastRunEnd);
            // 300ms のまとめ待ち（変化が続いていても最初の変化から 2 秒で打ち切る）。
            // 直前の取得が重かった（巨大なツリー）ときは、その分だけ間を空けて負荷を抑える。
            const auto total = std::chrono::duration_cast<std::chrono::milliseconds>(now - firstEvent);
            if ((since.count() >= kDebounceMs || total.count() >= kMaxWaitMs) && gap >= lastRunDur)
            {
                doLight = true;
                if (pendingFull) doFull = true;
                pendingEvent = pendingFull = false;
            }
        }
        if (!watchOk)
        {
            const auto now = Clock::now();
            if (std::chrono::duration_cast<std::chrono::seconds>(now - lastPoll).count() >= 5)
            { doLight = true; lastPoll = now; }
        }

        if (doFull || doLight)
        {
            const auto t0 = Clock::now();
            Refresh(doFull, root);
            lastRunEnd = Clock::now();
            lastRunDur = std::chrono::duration_cast<std::chrono::milliseconds>(lastRunEnd - t0);
            lastPoll = lastRunEnd;

            // worktree のように git ディレクトリが作業フォルダの外にあるときは、そちらも監視する
            if (gitWatchRoot != root)
            {
                gitWatchRoot = root;
                const std::string gd = GitIntegration::GitDir(root);
                if (!gd.empty())
                {
                    std::error_code ec;
                    const fs::path rootP = fs::weakly_canonical(fs::path(Utf8ToWide(root)), ec);
                    const fs::path gitP  = fs::path(Utf8ToWide(gd));
                    const std::wstring a = Lower(rootP.wstring()), b = Lower(gitP.wstring());
                    const auto isInside = [&](const std::wstring& x) {
                        return x.size() > a.size() && x.compare(0, a.size(), a) == 0
                            && (x[a.size()] == L'\\' || x[a.size()] == L'/');
                    };
                    if (!isInside(b)) gitW.Start(gitP.wstring(), /*isGitDir=*/true);

                    // worktree は refs / packed-refs / config が本体の .git（共通ディレクトリ）にある。
                    // 別の窓やコマンドラインでのブランチ操作・フェッチを拾うため、そちらも監視する。
                    const std::string cd = GitIntegration::GitCommonDir(root);
                    if (!cd.empty())
                    {
                        const fs::path commonP = fs::path(Utf8ToWide(cd));
                        const std::wstring c = Lower(commonP.wstring());
                        if (c != b && !isInside(c)) commonW.Start(commonP.wstring(), /*isGitDir=*/true);
                    }
                }
            }
        }

        // ---- 自動フェッチ ----
        if (m_autoFetch.load() && m_fetchAllowed.load() && !m_busy.load() && !doFull && !doLight)
        {
            const auto now = Clock::now();
            if (std::chrono::duration_cast<std::chrono::seconds>(now - lastFetch).count() >= m_fetchIntervalSec.load())
            {
                lastFetch = now;
                bool hasRemote = false;
                {
                    std::lock_guard<std::mutex> lk(m_mutex);
                    hasRemote = m_hasLatest && m_latest.isRepo && !m_latest.remoteUrl.empty();
                }
                if (hasRemote)
                {
                    DoAutoFetch(root);
                    lastRunEnd = Clock::now();
                }
            }
        }
    }

    rootW.Stop();
    gitW.Stop();
    commonW.Stop();
}

} // namespace dx12e
