#include "project/GitIntegration.h"
#include "core/VirtualGuard.h"   // 仮想入力モード中は ShellExecute / ダイアログを実行しない
#include "core/Logger.h"
#include "core/AtomicFile.h"

#include <Windows.h>
#include <shellapi.h>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace dx12e
{

namespace
{

std::wstring Utf8ToWide(std::string_view s)
{
    if (s.empty()) return std::wstring();
    int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), len);
    return w;
}

std::string WideToUtf8(const std::wstring& w)
{
    if (w.empty()) return std::string();
    int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), len, nullptr, nullptr);
    return s;
}

std::string Trim(std::string s)
{
    const size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return std::string();
    const size_t e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

fs::path PathUtf8(const std::string& s) { return fs::path(Utf8ToWide(s)); }

bool EqualsNoCase(const std::wstring& a, const wchar_t* b)
{
    return _wcsicmp(a.c_str(), b) == 0;
}

// 子プロセス用の環境ブロック。親の環境に、子にだけ効かせる値を上書きして足す。
std::vector<wchar_t> BuildChildEnvironment(bool optionalLocks,
                                           const std::vector<std::pair<std::string, std::string>>& extra = {})
{
    std::vector<std::wstring> names = {
        L"GIT_TERMINAL_PROMPT", L"GCM_INTERACTIVE", L"LC_ALL", L"GIT_OPTIONAL_LOCKS",
        // gh の対象リポジトリ・ホストを環境変数で差し替えさせない（-R で固定した対象とずれる。GUI も MCP も同じ）
        L"GH_REPO", L"GH_HOST"
    };
    std::vector<std::wstring> extraEntries;
    for (const auto& kv : extra)
    {
        names.push_back(Utf8ToWide(kv.first));
        extraEntries.push_back(Utf8ToWide(kv.first) + L"=" + Utf8ToWide(kv.second));
    }
    std::vector<wchar_t> block;
    LPWCH env = GetEnvironmentStringsW();
    if (env)
    {
        for (const wchar_t* p = env; *p;)
        {
            const size_t len = wcslen(p);
            std::wstring entry(p, len);
            // "=C:=..." のような先頭 '=' の特殊エントリがあるので、名前は 2 文字目以降の '=' までで見る
            const size_t eq = entry.find(L'=', 1);
            bool drop = false;
            if (eq != std::wstring::npos)
            {
                const std::wstring name = entry.substr(0, eq);
                for (const std::wstring& k : names)
                    if (EqualsNoCase(name, k.c_str())) { drop = true; break; }
            }
            if (!drop) { block.insert(block.end(), entry.begin(), entry.end()); block.push_back(L'\0'); }
            p += len + 1;
        }
        FreeEnvironmentStringsW(env);
    }
    auto add = [&](const wchar_t* kv) {
        const size_t n = wcslen(kv);
        block.insert(block.end(), kv, kv + n);
        block.push_back(L'\0');
    };
    add(L"GIT_TERMINAL_PROMPT=0");   // git 自身のプロンプト抑止（固まらず即失敗にする）
    add(L"GCM_INTERACTIVE=Never");   // Git Credential Manager の GUI 抑止
    add(L"LC_ALL=C");                // メッセージを英語に固定（ClassifyPushError などの判定のため）
    if (!optionalLocks) add(L"GIT_OPTIONAL_LOCKS=0");
    for (const std::wstring& e : extraEntries) add(e.c_str());
    block.push_back(L'\0');
    return block;
}

// 作業ツリーごとの git ディレクトリのキャッシュ
std::mutex                          g_gitDirMutex;
std::map<std::string, std::string>  g_gitDirCache;

// 共通の git ディレクトリ（worktree でも本体の .git）のキャッシュ
std::map<std::string, std::string>  g_gitCommonDirCache;

// 解決済みの実行ファイル（名前 → 絶対パス）
std::mutex                          g_exeMutex;
std::map<std::string, std::string>  g_exeCache;

// git lfs が使えるか（-1 = 未確認）。メインスレッドとワーカーの両方から呼ばれる
std::atomic<int>                    g_lfsAvailable{-1};

bool IsExistingFile(const std::string& utf8Path)
{
    const DWORD a = GetFileAttributesW(Utf8ToWide(utf8Path).c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

// gh のユーザー名キャッシュ
std::mutex                              g_ghUserMutex;
std::string                             g_ghUserCache;
std::chrono::steady_clock::time_point   g_ghUserTime{};
bool                                    g_ghUserValid = false;

} // namespace

// ===========================================================================
// プロセス層
// ===========================================================================
GitRunOptions GitIntegration::NetworkOptions(const std::atomic<bool>* cancel,
                                             std::function<void(std::string_view)> onOutput)
{
    GitRunOptions o;
    o.timeoutMs = 0;
    o.cancel    = cancel;
    o.onOutput  = std::move(onOutput);
    return o;
}

GitRunOptions GitIntegration::TreeChangeOptions(const std::atomic<bool>* cancel)
{
    GitRunOptions o;
    o.timeoutMs = 10 * 60 * 1000;
    o.cancel    = cancel;
    return o;
}

std::string GitIntegration::ResolveExecutable(const std::string& name)
{
    if (name.empty()) return std::string();
    {
        std::lock_guard<std::mutex> lk(g_exeMutex);
        auto it = g_exeCache.find(name);
        if (it != g_exeCache.end() && IsExistingFile(it->second)) return it->second;
    }

    // カレントフォルダは探さない（プロジェクトの中に置かれた git.exe を実行しないため）。
    // 探す順: exe 隣（同梱の gh.exe など）→ PATH。
    std::vector<std::string> dirs;
    wchar_t exeBuf[MAX_PATH] = {};
    if (GetModuleFileNameW(nullptr, exeBuf, MAX_PATH))
        dirs.push_back(WideToUtf8(fs::path(exeBuf).parent_path().wstring()));
    const DWORD n = GetEnvironmentVariableW(L"PATH", nullptr, 0);
    if (n > 0)
    {
        std::wstring pathW(n, L'\0');
        const DWORD got = GetEnvironmentVariableW(L"PATH", pathW.data(), n);
        pathW.resize(got);
        for (std::string& d : gitparse::SplitSearchPath(WideToUtf8(pathW))) dirs.push_back(std::move(d));
    }

    const bool hasExt = name.size() > 4 && _stricmp(name.c_str() + name.size() - 4, ".exe") == 0;
    const std::string file = hasExt ? name : name + ".exe";
    for (const std::string& d : dirs)
    {
        std::string full = d;
        if (full.back() != '\\' && full.back() != '/') full += '\\';
        full += file;
        if (!IsExistingFile(full)) continue;
        std::lock_guard<std::mutex> lk(g_exeMutex);
        g_exeCache[name] = full;
        return full;
    }
    return std::string();
}

GitResult GitIntegration::RunArgs(const std::string& exe, const std::vector<std::string>& args,
                                  const std::string& workDir, const GitRunOptions& opt)
{
    GitResult result;

    // 実行ファイルは絶対パスに解決してから起動する（CreateProcess にパス検索を任せると、カレントフォルダの exe を拾う）
    std::string exePath = exe;
    if (exe.find_first_of("/\\") == std::string::npos)
    {
        exePath = ResolveExecutable(exe);
        if (exePath.empty())
        {
            result.exitCode = kGitExitLaunchFailed;
            result.output   = exe + " が見つかりません（PATH を確認してください）";
            result.err      = result.output;
            return result;
        }
    }
    std::vector<std::string> fullArgs;
    if (exe == "git") { fullArgs.push_back("-c"); fullArgs.push_back("core.quotepath=false"); }   // 日本語のパスを \343\203... にしない
    fullArgs.insert(fullArgs.end(), args.begin(), args.end());

    SECURITY_ATTRIBUTES sa{};
    sa.nLength        = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE outR = nullptr, outW = nullptr, errR = nullptr, errW = nullptr, inR = nullptr, inW = nullptr;
    auto closeAll = [&]() {
        for (HANDLE* h : { &outR, &outW, &errR, &errW, &inR, &inW })
            if (*h) { CloseHandle(*h); *h = nullptr; }
    };
    if (!CreatePipe(&outR, &outW, &sa, 0) || !CreatePipe(&errR, &errW, &sa, 0) || !CreatePipe(&inR, &inW, &sa, 0))
    {
        closeAll();
        result.output = "パイプを作成できませんでした";
        result.err    = result.output;
        return result;
    }
    // 親側のハンドルは継承させない
    SetHandleInformation(outR, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(errR, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(inW,  HANDLE_FLAG_INHERIT, 0);

    const std::wstring wExePath = Utf8ToWide(exePath);
    std::wstring wCmd = Utf8ToWide(gitparse::BuildCommandLine(exePath, fullArgs));
    std::vector<wchar_t> cmdBuf(wCmd.begin(), wCmd.end());
    cmdBuf.push_back(L'\0');
    std::wstring wWorkDir = Utf8ToWide(workDir);
    std::vector<wchar_t> env = BuildChildEnvironment(opt.optionalLocks, opt.extraEnv);

    // 継承させるハンドルを 3 本だけに絞る。別スレッドで同時に作ったパイプが子に漏れると、
    // 子が生きている間そのパイプの EOF が来ず、別の呼び出しが固まる。
    SIZE_T attrSize = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attrSize);
    std::vector<char> attrBuf(attrSize);
    auto* attrList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrBuf.data());
    HANDLE inheritList[3] = { inR, outW, errW };
    const bool attrOk = InitializeProcThreadAttributeList(attrList, 1, 0, &attrSize)
        && UpdateProcThreadAttribute(attrList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                     inheritList, sizeof(inheritList), nullptr, nullptr);

    STARTUPINFOEXW si{};
    si.StartupInfo.cb         = attrOk ? sizeof(STARTUPINFOEXW) : sizeof(STARTUPINFOW);
    si.StartupInfo.dwFlags    = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput  = inR;
    si.StartupInfo.hStdOutput = outW;
    si.StartupInfo.hStdError  = errW;
    si.lpAttributeList        = attrOk ? attrList : nullptr;

    PROCESS_INFORMATION pi{};
    const DWORD flags = CREATE_NO_WINDOW | CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT
                      | (attrOk ? EXTENDED_STARTUPINFO_PRESENT : 0);
    const BOOL created = CreateProcessW(
        wExePath.c_str(), cmdBuf.data(), nullptr, nullptr, TRUE, flags, env.data(),
        wWorkDir.empty() ? nullptr : wWorkDir.c_str(),
        &si.StartupInfo, &pi);
    if (attrOk) DeleteProcThreadAttributeList(attrList);

    // 子に渡した側は親では使わない（閉じないと読み側が EOF を検出できない）
    CloseHandle(outW); outW = nullptr;
    CloseHandle(errW); errW = nullptr;
    CloseHandle(inR);  inR  = nullptr;

    if (!created)
    {
        closeAll();
        result.exitCode = kGitExitLaunchFailed;
        result.output   = "起動できませんでした: " + exe;
        result.err      = result.output;
        return result;
    }

    // Job Object に入れてから再開する。時間切れ・キャンセルのとき孫プロセス（git-remote-https 等）ごと終了できる。
    // JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE: エディタが落ちても、子孫が残り続けないようにする。
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (job)
    {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim{};
        lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &lim, sizeof(lim)))
            Logger::Warn("Git: ジョブの設定に失敗しました（子プロセスを道連れに終了できない場合があります）: エラー {}", GetLastError());
        if (!AssignProcessToJobObject(job, pi.hProcess))
        {
            Logger::Warn("Git: 子プロセスをジョブへ割り当てられませんでした（時間切れのとき孫プロセスが残る場合があります）: エラー {}",
                         GetLastError());
            CloseHandle(job);
            job = nullptr;
        }
    }
    else
    {
        Logger::Warn("Git: ジョブを作成できませんでした: エラー {}", GetLastError());
    }
    ResumeThread(pi.hThread);

    // stdout / stderr を別スレッドで並行して読む（片方が詰まって子が止まるのを避ける）
    std::mutex mu;                      // result.output と onOutput の直列化
    std::atomic<bool> outDone{false}, errDone{false};
    auto readLoop = [&](HANDLE h, std::string& sink, std::atomic<bool>& done) {
        char buf[8192];
        DWORD n = 0;
        while (ReadFile(h, buf, sizeof(buf), &n, nullptr) && n > 0)
        {
            sink.append(buf, n);
            std::lock_guard<std::mutex> lk(mu);
            result.output.append(buf, n);
            if (opt.onOutput) opt.onOutput(std::string_view(buf, n));
        }
        done.store(true);
    };
    std::thread tOut(readLoop, outR, std::ref(result.out), std::ref(outDone));
    std::thread tErr(readLoop, errR, std::ref(result.err), std::ref(errDone));
    std::thread tIn;
    std::atomic<bool> inDone{true};
    if (!opt.stdinData.empty())
    {
        inDone.store(false);
        tIn = std::thread([&] {
            const char* p = opt.stdinData.data();
            size_t left = opt.stdinData.size();
            while (left > 0)
            {
                DWORD wrote = 0;
                if (!WriteFile(inW, p, static_cast<DWORD>((std::min)(left, size_t(1) << 20)), &wrote, nullptr) || wrote == 0)
                    break;
                p += wrote; left -= wrote;
            }
            CloseHandle(inW);
            inW = nullptr;
            inDone.store(true);
        });
    }
    else
    {
        CloseHandle(inW);
        inW = nullptr;
    }

    // 終了・時間切れ・キャンセルを待つ
    int status = 0;   // 0=正常終了 / kGitExitTimeout / kGitExitCancelled
    const auto start = std::chrono::steady_clock::now();
    for (;;)
    {
        if (WaitForSingleObject(pi.hProcess, 30) == WAIT_OBJECT_0) break;
        if (opt.cancel && opt.cancel->load()) { status = kGitExitCancelled; break; }
        if (opt.timeoutMs > 0)
        {
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - start).count();
            if (ms >= opt.timeoutMs) { status = kGitExitTimeout; break; }
        }
    }
    if (status != 0)
    {
        if (job) TerminateJobObject(job, 1);
        else     TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 5000);
    }

    // 読み側が EOF になるのを待つ。子孫がパイプを握ったまま生きていても、一定時間で切り上げる。
    const auto drainStart = std::chrono::steady_clock::now();
    bool drainTimedOut = false;
    while (!(outDone.load() && errDone.load()))
    {
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - drainStart).count();
        if (ms >= 3000) { drainTimedOut = true; break; }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    if (drainTimedOut)
    {
        // 本体が終わっても孫がパイプを握っている。先にプロセスツリーごと止めて（握り手を消して）から読み取りを中断する。
        if (job) TerminateJobObject(job, 1);
        else     TerminateProcess(pi.hProcess, 1);
    }
    // 読み取りスレッドが終わるまで、完了していなければ中断を繰り返す（中断が ReadFile の外に当たった取りこぼしを拾う）
    while (!(outDone.load() && errDone.load() && inDone.load()))
    {
        if (!outDone.load()) CancelSynchronousIo(tOut.native_handle());
        if (!errDone.load()) CancelSynchronousIo(tErr.native_handle());
        if (!inDone.load() && tIn.joinable()) CancelSynchronousIo(tIn.native_handle());
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    tOut.join();
    tErr.join();
    if (tIn.joinable()) tIn.join();

    if (status == 0)
    {
        DWORD code = 0;
        GetExitCodeProcess(pi.hProcess, &code);
        result.exitCode = static_cast<int>(code);
    }
    else
    {
        result.exitCode = status;
        const std::string note = (status == kGitExitTimeout)
            ? "時間切れのため中断しました（" + std::to_string(opt.timeoutMs / 1000) + " 秒）"
            : "キャンセルしました";
        result.output += (result.output.empty() || result.output.back() == '\n' ? "" : "\n") + note + "\n";
        result.err    += note + "\n";
    }

    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    if (job) CloseHandle(job);
    closeAll();
    return result;
}

// ===========================================================================
// 環境
// ===========================================================================
bool GitIntegration::IsGitAvailable()
{
    GitRunOptions o; o.timeoutMs = 10000;
    return RunArgs("git", { "--version" }, "", o).ok();
}

bool GitIntegration::IsGhAvailable()
{
    GitRunOptions o; o.timeoutMs = 10000;
    return RunArgs("gh", { "--version" }, "", o).ok();
}

bool GitIntegration::IsLfsAvailable()
{
    // 全部取り直しのたびに git lfs version を起動しない。結果は覚えておき、インストール直後だけ InvalidateLfsCache で捨てる。
    const int known = g_lfsAvailable.load();
    if (known >= 0) return known == 1;
    GitRunOptions o; o.timeoutMs = 10000;
    const bool ok = RunArgs("git", { "lfs", "version" }, "", o).ok();
    g_lfsAvailable.store(ok ? 1 : 0);
    return ok;
}

void GitIntegration::InvalidateLfsCache()
{
    g_lfsAvailable.store(-1);
}

namespace
{

// winget でパッケージを別コンソールにインストールして終了を待つ（gh ログインと同じ流儀）。
GitResult InstallWithWinget(const char* packageId, const char* displayName, const char* downloadPage,
                            const std::atomic<bool>& abortFlag)
{
    GitResult result;
    GitRunOptions o; o.timeoutMs = 10000;
    if (GitIntegration::RunArgs("winget", { "--version" }, "", o).ok())
    {
        // winget は絶対パスで起動する（カレントフォルダの winget.exe を実行しない）
        const std::string wingetPath = GitIntegration::ResolveExecutable("winget");
        const std::wstring wExe = Utf8ToWide(wingetPath);
        std::wstring wCmd = Utf8ToWide(gitparse::BuildCommandLine(wingetPath, {
            "install", "--id", packageId, "-e", "--source", "winget",
            "--accept-package-agreements", "--accept-source-agreements" }));
        std::vector<wchar_t> buf(wCmd.begin(), wCmd.end());
        buf.push_back(L'\0');

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        BOOL ok = (wingetPath.empty() || dx12e::guard::Blocked("winget install（別コンソール）")) ? FALSE
                : CreateProcessW(wExe.c_str(), buf.data(), nullptr, nullptr, FALSE,
                                 CREATE_NEW_CONSOLE, nullptr, nullptr, &si, &pi);
        if (!ok)
        {
            result.exitCode = -1;
            result.output   = "winget の起動に失敗しました。手動でダウンロードページを開きます。";
            dx12e::guard::ShellExecuteGuarded(nullptr, "open", downloadPage, nullptr, nullptr, SW_SHOWNORMAL);
            return result;
        }

        DWORD code = 1;
        for (;;)
        {
            DWORD wr = WaitForSingleObject(pi.hProcess, 500);
            if (wr == WAIT_OBJECT_0) { GetExitCodeProcess(pi.hProcess, &code); break; }
            if (abortFlag.load()) break;   // シャットダウン中: 子は残しても無害
        }
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);

        result.exitCode = static_cast<int>(code);
        if (code == 0)
        {
            result.output = std::string(displayName) + " をインストールしました。このパネルを開き直すと反映されます"
                            "（反映されなければ一度エディタを再起動してください。PATH の再読み込みのためです）。";
        }
        else
        {
            result.output = "winget でのインストールに失敗しました（コード " + std::to_string(static_cast<int>(code)) +
                            "）。手動でダウンロードページを開きます。";
            dx12e::guard::ShellExecuteGuarded(nullptr, "open", downloadPage, nullptr, nullptr, SW_SHOWNORMAL);
        }
        return result;
    }

    // winget が無い環境: 公式ダウンロードページを開いて手動インストールしてもらう
    dx12e::guard::ShellExecuteGuarded(nullptr, "open", downloadPage, nullptr, nullptr, SW_SHOWNORMAL);
    result.exitCode = 0;
    result.output = "winget が見つからなかったため、ブラウザで公式ダウンロードページを開きました。"
                    "インストーラーを実行してから、このパネルを開き直してください。";
    return result;
}

} // namespace

GitResult GitIntegration::InstallGit(const std::atomic<bool>& abortFlag)
{
    return InstallWithWinget("Git.Git", "Git", "https://git-scm.com/download/win", abortFlag);
}

GitResult GitIntegration::InstallGitLfs(const std::atomic<bool>& abortFlag)
{
    return InstallWithWinget("GitHub.GitLFS", "Git LFS", "https://git-lfs.com/", abortFlag);
}

bool GitIntegration::IsRepo(const std::string& workDir)
{
    if (workDir.empty()) return false;
    std::error_code ec;
    if (fs::exists(PathUtf8(workDir) / L".git", ec)) return true;
    // サブフォルダから開いた場合に備えて git にも確認
    auto r = RunGitArgs(workDir, { "rev-parse", "--is-inside-work-tree" });
    return r.ok() && r.out.find("true") != std::string::npos;
}

// ===========================================================================
// よく使う操作
// ===========================================================================
GitResult GitIntegration::Init(const std::string& workDir, bool useLfs)
{
    auto r = RunGitArgs(workDir, { "init", "-b", "main" });
    if (!r.ok())
    {
        // 古い git は -b 非対応 → 通常 init 後にブランチ名変更
        r = RunGitArgs(workDir, { "init" });
        if (r.ok())
            RunGitArgs(workDir, { "checkout", "-b", "main" });
    }
    WriteGitignore(workDir);
    EnsureIdentity(workDir);   // 初回コミットで identity 未設定で詰まないよう、作成時に補っておく
    if (r.ok() && useLfs && IsLfsAvailable())
    {
        const GitResult lfs = EnableLfs(workDir, {}, /*renormalize=*/false);
        r.output += lfs.output;
    }
    return r;
}

GitResult GitIntegration::AddRemote(const std::string& workDir, const std::string& url)
{
    if (!gitparse::IsSafeGitArgument(url))
    {
        GitResult bad; bad.exitCode = 1; bad.output = bad.err = "URL として使えない文字列です: " + url;
        return bad;
    }
    // 既存 origin があれば set-url、無ければ add
    const auto existing = RemoteUrl(workDir);
    if (existing.empty())
        return RunGitArgs(workDir, { "remote", "add", "origin", url });
    return RunGitArgs(workDir, { "remote", "set-url", "origin", url });
}

bool GitIntegration::NothingStaged(const std::string& workDir)
{
    return RunGitArgs(workDir, { "diff", "--cached", "--quiet" }).ok();
}

GitResult GitIntegration::CommitAll(const std::string& workDir, const std::string& message, bool skipLargeCheck,
                                    const GitRunOptions& baseOpt)
{
    // commit が "Author identity unknown" で落ちないよう、未設定なら identity を補う。
    EnsureIdentity(workDir);
    // `add -A` の直前に無視リストを最新化する（後から足した除外が永久に効かないのを防ぐ）。
    WriteGitignore(workDir);

    std::vector<GitLargeFile> warned;
    if (!skipLargeCheck)
    {
        // 追加・変更されるファイルを調べ、LFS 対象外の 100MB 以上があれば何も追加せずに止める。
        // （GitHub は 100MB 超のコミットを push で拒否する。コミットしてしまうと履歴から外すのが大変）
        const GitStatusResult st = QueryStatus(workDir, /*optionalLocks=*/true, baseOpt.cancel);
        if (!st.ok)
        {
            // 検査できないまま進めると、100MB 超のファイルを素通りさせる。止める側に倒す。
            GitResult r;
            r.exitCode = 1;
            r.output = "状態を取得できなかったため、大きいファイルの検査ができません。コミットを中止しました。\n" + st.error;
            if (!r.output.empty() && r.output.back() != '\n') r.output += '\n';
            r.err = r.output;
            return r;
        }
        std::vector<GitLargeFile> blocked;
        bool lfsMissing = false;
        FindLargeFiles(workDir, st.snap, blocked, warned, &lfsMissing);
        if (!blocked.empty())
        {
            GitResult r;
            r.exitCode     = kGitExitLargeFile;
            r.largeBlocked = std::move(blocked);
            r.largeWarned  = std::move(warned);
            r.output = "100MB 以上のファイルがあるため、コミットを中止しました（GitHub は 100MB を超えるファイルを受け付けません）:\n";
            for (const auto& f : r.largeBlocked)
                r.output += "  " + f.path + "（" + std::to_string(f.size / (1024 * 1024)) + " MB）\n";
            if (lfsMissing)
                r.output += "このリポジトリは LFS で管理する設定ですが、git の LFS が有効になっていません（git lfs install が必要です）。\n";
            r.output += "Git LFS で管理するか、.gitignore に追加してください。\n";
            r.err = r.output;
            return r;
        }
    }

    auto add = RunGitArgs(workDir, { "add", "-A" }, baseOpt);
    if (!add.ok()) return add;

    // メッセージは標準入力で渡す（複数行・" ・\ がそのまま通る）
    GitRunOptions opt = baseOpt;
    opt.stdinData = message;
    auto commit = RunGitArgs(workDir, { "commit", "-F", "-" }, opt);
    commit.output       = add.output + commit.output;
    commit.largeWarned  = std::move(warned);
    return commit;
}

GitResult GitIntegration::Push(const std::string& workDir, bool setUpstream, const GitRunOptions& opt)
{
    std::string branch = CurrentBranch(workDir);
    if (branch.empty()) branch = "main";
    // setUpstream=true（エディタの push はすべてこれ）は、origin と今のブランチ名を明示して送る。remote.*.push や mirror の設定に任せると
    // refs/*（保存点 refs/uno/* など）まで送られうるが、明示した refspec は設定より優先される。
    // false は upstream の設定に従う素の `git push`（upstream が無ければ失敗する。テスト用で、エディタからは使わない）。
    std::vector<std::string> args = { "push" };
    if (opt.onOutput) args.push_back("--progress");
    if (setUpstream)
    {
        args.push_back("-u");
        args.push_back("--");
        args.push_back("origin");
        args.push_back(branch);
    }
    return RunGitArgs(workDir, args, opt);
}

GitResult GitIntegration::Pull(const std::string& workDir, const GitRunOptions& opt)
{
    // --no-rebase --no-edit: ユーザーの pull.rebase 設定で挙動が変わらないように、またエディタを開かせないように明示する
    std::vector<std::string> args = { "pull", "--no-rebase", "--no-edit", "--prune" };
    if (opt.onOutput) args.push_back("--progress");
    return RunGitArgs(workDir, args, opt);
}

GitResult GitIntegration::Fetch(const std::string& workDir, const GitRunOptions& opt)
{
    std::vector<std::string> args = { "fetch", "--all", "--prune" };
    if (opt.onOutput) args.push_back("--progress");
    return RunGitArgs(workDir, args, opt);
}

GitResult GitIntegration::Status(const std::string& workDir)
{
    return RunGitArgs(workDir, { "status", "--short", "--branch" });
}

GitStatusResult GitIntegration::QueryStatus(const std::string& workDir, bool optionalLocks,
                                            const std::atomic<bool>* cancel)
{
    GitStatusResult res;
    GitRunOptions opt;
    opt.optionalLocks = optionalLocks;
    opt.cancel        = cancel;
    // untracked が巨大なリポジトリでも 60 秒で諦める（固まったまま二度と更新されなくなるのを避ける）
    const GitResult r = RunGitArgs(workDir,
        { "status", "--porcelain=v2", "--branch", "-z", "--untracked-files=all" }, opt);
    if (!r.ok())
    {
        res.error = r.output;
        return res;
    }
    res.ok   = true;
    res.snap = gitparse::ParseStatusV2(r.out);
    return res;
}

std::vector<GitFileChange> GitIntegration::ChangedFiles(const std::string& workDir)
{
    std::vector<GitFileChange> out;
    const GitStatusResult st = QueryStatus(workDir);
    if (!st.ok) return out;
    for (const auto& e : st.snap.entries)
        out.push_back({ e.path, e.uiStatus, e.staged });
    return out;
}

std::string GitIntegration::CurrentBranch(const std::string& workDir)
{
    auto r = RunGitArgs(workDir, { "rev-parse", "--abbrev-ref", "HEAD" });
    if (!r.ok()) return "";
    std::string b = Trim(r.out);
    if (b == "HEAD") return "";  // コミットがまだ無い・detached
    return b;
}

std::string GitIntegration::RemoteUrl(const std::string& workDir)
{
    auto r = RunGitArgs(workDir, { "remote", "get-url", "origin" });
    if (!r.ok()) return "";
    return Trim(r.out);
}

// ===========================================================================
// リポジトリの状態・コンフリクト
// ===========================================================================
std::string GitIntegration::GitDir(const std::string& workDir)
{
    if (workDir.empty()) return std::string();
    {
        std::lock_guard<std::mutex> lk(g_gitDirMutex);
        auto it = g_gitDirCache.find(workDir);
        if (it != g_gitDirCache.end()) return it->second;
    }
    auto r = RunGitArgs(workDir, { "rev-parse", "--absolute-git-dir" });
    if (!r.ok())
        r = RunGitArgs(workDir, { "rev-parse", "--git-dir" });
    if (!r.ok()) return std::string();

    fs::path p = PathUtf8(Trim(r.out));
    if (p.is_relative()) p = PathUtf8(workDir) / p;
    std::error_code ec;
    p = fs::weakly_canonical(p, ec);
    const std::string dir = WideToUtf8(p.wstring());
    if (dir.empty()) return std::string();
    std::lock_guard<std::mutex> lk(g_gitDirMutex);
    g_gitDirCache[workDir] = dir;
    return dir;
}

GitRepoState GitIntegration::GetRepoState(const std::string& workDir)
{
    const std::string gd = GitDir(workDir);
    if (gd.empty()) return GitRepoState::None;
    const fs::path d = PathUtf8(gd);
    std::error_code ec;
    if (fs::exists(d / L"rebase-merge", ec) || fs::exists(d / L"rebase-apply", ec)) return GitRepoState::Rebasing;
    if (fs::exists(d / L"MERGE_HEAD", ec))        return GitRepoState::Merging;
    if (fs::exists(d / L"CHERRY_PICK_HEAD", ec))  return GitRepoState::CherryPicking;
    if (fs::exists(d / L"REVERT_HEAD", ec))       return GitRepoState::Reverting;
    return GitRepoState::None;
}

bool GitIntegration::IsMergeInProgress(const std::string& workDir)
{
    return GetRepoState(workDir) == GitRepoState::Merging;
}

std::vector<std::string> GitIntegration::ConflictedFiles(const std::string& workDir)
{
    const GitStatusResult st = QueryStatus(workDir);
    return st.ok ? st.snap.conflicts : std::vector<std::string>();
}

GitResult GitIntegration::ResolveOurs(const std::string& workDir, const std::string& path, const GitRunOptions& opt)
{
    // checkout --ours は削除系コンフリクト(DU/UD/DD)では対象が片側に無く失敗しうる。
    auto r = RunGitArgs(workDir, { "checkout", "--ours", "--", path }, opt);
    if (!r.ok()) return r;
    auto add = RunGitArgs(workDir, { "add", "--", path }, opt);
    add.output = r.output + add.output;
    return add;
}

GitResult GitIntegration::ResolveTheirs(const std::string& workDir, const std::string& path, const GitRunOptions& opt)
{
    auto r = RunGitArgs(workDir, { "checkout", "--theirs", "--", path }, opt);
    if (!r.ok()) return r;
    auto add = RunGitArgs(workDir, { "add", "--", path }, opt);
    add.output = r.output + add.output;
    return add;
}

std::string GitIntegration::IndexLockPath(const std::string& workDir)
{
    const std::string gd = GitDir(workDir);
    if (gd.empty()) return std::string();
    const fs::path p = PathUtf8(gd) / L"index.lock";
    std::error_code ec;
    return fs::exists(p, ec) ? WideToUtf8(p.wstring()) : std::string();
}

bool GitIntegration::RemoveIndexLock(const std::string& workDir)
{
    const std::string lock = IndexLockPath(workDir);
    if (lock.empty()) return false;
    std::error_code ec;
    const bool removed = fs::remove(PathUtf8(lock), ec);   // 1 ファイルだけ（再帰削除ではない）
    return removed && !ec;
}

std::string GitIntegration::GitCommonDir(const std::string& workDir)
{
    if (workDir.empty()) return std::string();
    {
        std::lock_guard<std::mutex> lk(g_gitDirMutex);
        auto it = g_gitCommonDirCache.find(workDir);
        if (it != g_gitCommonDirCache.end()) return it->second;
    }
    const auto r = RunGitArgs(workDir, { "rev-parse", "--git-common-dir" });
    if (!r.ok()) return std::string();
    fs::path p = PathUtf8(Trim(r.out));
    if (p.is_relative()) p = PathUtf8(workDir) / p;
    std::error_code ec;
    p = fs::weakly_canonical(p, ec);
    const std::string dir = WideToUtf8(p.wstring());
    if (dir.empty()) return std::string();
    std::lock_guard<std::mutex> lk(g_gitDirMutex);
    g_gitCommonDirCache[workDir] = dir;
    return dir;
}

void GitIntegration::OpenConflictFile(const std::string& workDir, const std::string& relPath)
{
    std::error_code ec;
    fs::path full = fs::absolute(PathUtf8(workDir) / PathUtf8(relPath), ec);
    std::string fullStr = full.string();
    // VSCode があればそれで開く（コンフリクトマーカーの色分け/マージエディタが効く）。
    HINSTANCE h = dx12e::guard::ShellExecuteGuarded(nullptr, "open", "code", ("\"" + fullStr + "\"").c_str(),
                                workDir.c_str(), SW_SHOWNORMAL);
    if ((INT_PTR)h <= 32)   // code が PATH に無い等で起動失敗 → 既定アプリで開く
        dx12e::guard::ShellExecuteGuarded(nullptr, "open", fullStr.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

GitResult GitIntegration::CreateGitHubRepo(const std::string& workDir, const std::string& repoName,
                                           bool isPrivate, const GitRunOptions& opt)
{
    if (!gitparse::IsSafeGitArgument(repoName))
    {
        GitResult bad; bad.exitCode = 1; bad.output = bad.err = "リポジトリ名として使えない文字列です: " + repoName;
        return bad;
    }
    // gh repo create <name> --source=. --push --private/--public
    std::vector<std::string> args = { "repo", "create", repoName, "--source=.", "--remote=origin", "--push",
                                      isPrivate ? "--private" : "--public" };
    return RunGhArgs(workDir, args, opt);
}

std::string GitIntegration::GitHubUser()
{
    GitRunOptions o; o.timeoutMs = 20000;
    auto r = RunGhArgs("", { "api", "user", "--jq", ".login" }, o);
    std::string user = r.ok() ? Trim(r.out) : std::string();
    {
        std::lock_guard<std::mutex> lk(g_ghUserMutex);
        g_ghUserCache = user;
        g_ghUserTime  = std::chrono::steady_clock::now();
        g_ghUserValid = true;
    }
    return user;
}

std::string GitIntegration::GitHubUserCached(int maxAgeSec)
{
    {
        std::lock_guard<std::mutex> lk(g_ghUserMutex);
        if (g_ghUserValid)
        {
            const auto age = std::chrono::duration_cast<std::chrono::seconds>(
                                 std::chrono::steady_clock::now() - g_ghUserTime).count();
            if (age < maxAgeSec) return g_ghUserCache;
        }
    }
    return GitHubUser();
}

std::string GitIntegration::GitHubUserPeek(int maxAgeSec)
{
    bool needFetch = true;
    std::string value;
    {
        std::lock_guard<std::mutex> lk(g_ghUserMutex);
        if (g_ghUserValid)
        {
            value = g_ghUserCache;
            const auto age = std::chrono::duration_cast<std::chrono::seconds>(
                                 std::chrono::steady_clock::now() - g_ghUserTime).count();
            needFetch = age >= maxAgeSec;
        }
    }
    if (needFetch)
    {
        // gh を起動する（ネットワーク込みで数秒かかりうる）ので、呼び出し元（メインスレッド）は待たず別スレッドで取る。
        static std::atomic<bool> s_fetching{false};
        bool expected = false;
        if (s_fetching.compare_exchange_strong(expected, true))
            std::thread([] { GitHubUser(); s_fetching.store(false); }).detach();
    }
    return value;
}

void GitIntegration::InvalidateGitHubUserCache()
{
    std::lock_guard<std::mutex> lk(g_ghUserMutex);
    g_ghUserValid = false;
}

GitResult GitIntegration::LoginAndWait(const std::atomic<bool>& abortFlag)
{
    // gh auth login --web は gh 自身がブラウザ承認をポーリングして待ち、終わったらプロセスが終了する。
    // なので「子プロセスの終了をそのまま待つ」だけでイベント駆動の完了検知になる。
    // gh は絶対パスに解決して起動する（カレントフォルダの gh.exe を実行しない）
    GitResult result;
    const std::string ghPath = ResolveExecutable("gh");
    if (ghPath.empty())
    {
        result.exitCode = -1;
        result.output   = "gh が見つかりません（GitHub CLI をインストールしてください）";
        return result;
    }
    const std::wstring wGh = Utf8ToWide(ghPath);
    std::wstring wCmd = Utf8ToWide(gitparse::BuildCommandLine(ghPath, { "auth", "login", "--hostname", "github.com", "--git-protocol", "https", "--web" }));
    std::vector<wchar_t> buf(wCmd.begin(), wCmd.end());
    buf.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    // 中止で確実に止められるよう、一時停止で起動して Job Object に入れてから再開する
    BOOL ok = dx12e::guard::Blocked("gh auth login（別コンソール）") ? FALSE
            : CreateProcessW(wGh.c_str(), buf.data(), nullptr, nullptr, FALSE,
                             CREATE_NEW_CONSOLE | CREATE_SUSPENDED, nullptr, nullptr, &si, &pi);
    if (!ok)
    {
        result.exitCode = -1;
        result.output   = "ログイン画面の起動に失敗しました";
        return result;
    }
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (job) AssignProcessToJobObject(job, pi.hProcess);   // 失敗しても（ネストの制約など）プロセス単体で止める
    ResumeThread(pi.hThread);

    DWORD code = 1;
    bool cancelled = false;
    for (;;)
    {
        DWORD wr = WaitForSingleObject(pi.hProcess, 500);
        if (wr == WAIT_OBJECT_0) { GetExitCodeProcess(pi.hProcess, &code); break; }
        if (abortFlag.load())   // 中止: gh とその子を止める
        {
            if (job) TerminateJobObject(job, 1); else TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, 3000);
            cancelled = true;
            break;
        }
    }
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    if (job) CloseHandle(job);
    if (cancelled)
    {
        result.exitCode = kGitExitCancelled;
        result.output   = "中止しました";
        return result;
    }

    if (code == 0)
    {
        GitRunOptions o; o.timeoutMs = 20000;
        RunGhArgs("", { "auth", "setup-git" }, o);   // git の資格情報ヘルパも gh に統一（失敗しても致命的ではない）
        result.exitCode = 0;
        result.output   = GitHubUser();
    }
    else
    {
        result.exitCode = code != 0 ? static_cast<int>(code) : 1;
        result.err      = "gh auth login が終了コード " + std::to_string(result.exitCode) + " で終わりました";
        result.output   = result.err;
    }
    return result;
}

GitResult GitIntegration::Clone(const std::string& url, const std::string& destParentDir,
                                std::string& outRepoDir, const GitRunOptions& opt)
{
    std::string repoName = gitparse::RepoNameFromUrl(url);
    if (repoName.empty() || !gitparse::IsSafeGitArgument(url))
    {
        GitResult r; r.exitCode = -1; r.output = r.err = "URL からリポジトリ名を取得できませんでした"; return r;
    }
    // 日本語パスを壊さないよう、UTF-8 の文字列をそのまま連結して渡す
    std::string targetUtf8 = destParentDir;
    if (!targetUtf8.empty() && targetUtf8.back() != '\\' && targetUtf8.back() != '/') targetUtf8 += '\\';
    targetUtf8 += repoName;
    outRepoDir = targetUtf8;

    std::vector<std::string> args = { "clone" };
    if (opt.onOutput) args.push_back("--progress");
    args.push_back("--");
    args.push_back(url);
    args.push_back(targetUtf8);
    return RunGitArgs(destParentDir, args, opt);
}

// ===========================================================================
// ブランチ・マージ
// ===========================================================================
std::vector<gitparse::GitBranchRef> GitIntegration::ListBranchRefs(const std::string& workDir)
{
    // ローカルブランチだけでなく origin のリモート追跡ブランチも見る（pull しても新しいブランチが
    // ローカルには作られないため、ローカルだけ見ていると一生選択肢に出てこない）。
    // 完全名（refs/heads/... / refs/remotes/origin/...）で受けると、"feature/x" と "origin/x" の取り違えが起きない。
    const auto r = RunGitArgs(workDir, { "for-each-ref", "--format=%(refname)", "refs/heads", "refs/remotes/origin" });
    if (!r.ok()) return {};
    return gitparse::ParseBranchRefs(r.out);
}

std::vector<std::string> GitIntegration::ListBranches(const std::string& workDir)
{
    std::vector<std::string> branches;
    for (const auto& b : ListBranchRefs(workDir)) branches.push_back(b.name);
    return branches;
}

std::string GitIntegration::ResolveMergeRef(const std::string& workDir, const std::string& name)
{
    return gitparse::MergeRefFor(ListBranchRefs(workDir), name);
}

namespace
{
GitResult BadArgument(const std::string& what, const std::string& value)
{
    GitResult r;
    r.exitCode = 1;
    r.output = r.err = what + "として使えない文字列です: " + value;
    return r;
}
} // namespace

GitResult GitIntegration::CheckoutBranch(const std::string& workDir, const std::string& name, const GitRunOptions& opt)
{
    if (!gitparse::IsSafeGitArgument(name)) return BadArgument("ブランチ名", name);
    // 末尾の -- で「パスではなくブランチ」と明示する（同名のファイルがあっても取り違えない）。
    // ローカルに無くリモートにだけあるブランチは、git が追跡ブランチを作って切り替える。
    return RunGitArgs(workDir, { "checkout", name, "--" }, opt);
}

GitResult GitIntegration::CreateBranch(const std::string& workDir, const std::string& name, const GitRunOptions& opt)
{
    if (!gitparse::IsValidBranchName(name)) return BadArgument("ブランチ名", name);
    return RunGitArgs(workDir, { "checkout", "-b", name }, opt);
}

GitResult GitIntegration::RenameBranch(const std::string& workDir,
                                       const std::string& oldName, const std::string& newName)
{
    if (!gitparse::IsValidBranchName(newName))
    {
        GitResult bad;
        bad.exitCode = 1;
        bad.output   = "ブランチ名として使えない文字が含まれています: " + newName;
        bad.err      = bad.output;
        return bad;
    }
    if (!gitparse::IsSafeGitArgument(oldName)) return BadArgument("ブランチ名", oldName);
    // 既に同名がある場合は git が拒否する（-M で潰さないのは事故防止のため）。
    return RunGitArgs(workDir, { "branch", "-m", oldName, newName });
}

GitResult GitIntegration::Merge(const std::string& workDir, const std::string& name, bool noFastForward,
                                const GitRunOptions& opt)
{
    if (!gitparse::IsSafeGitArgument(name)) return BadArgument("ブランチ名", name);
    std::vector<std::string> args = { "merge" };
    if (noFastForward) args.push_back("--no-ff");
    // --no-edit: エディタを開かせない（コンソールを持たない子プロセスなので、要求されると固まる）
    args.push_back("--no-edit");
    // リモートにしか無いブランチはローカル名では解決できない（または別の物を指す）ので origin/名前で渡す
    args.push_back(ResolveMergeRef(workDir, name));
    return RunGitArgs(workDir, args, opt);
}

GitResult GitIntegration::AbortMerge(const std::string& workDir, const GitRunOptions& opt)
{
    return RunGitArgs(workDir, { "merge", "--abort" }, opt);
}

int GitIntegration::CommitsToMerge(const std::string& workDir, const std::string& targetName)
{
    if (!gitparse::IsSafeGitArgument(targetName)) return -1;
    const std::string target = ResolveMergeRef(workDir, targetName);
    const GitResult r = RunGitArgs(workDir, { "rev-list", "--count", "HEAD.." + target });
    if (!r.ok()) return -1;
    size_t b = r.out.find_first_of("0123456789");
    if (b == std::string::npos) return -1;
    size_t e = r.out.find_first_not_of("0123456789", b);
    try { return std::stoi(r.out.substr(b, e == std::string::npos ? e : e - b)); }
    catch (...) { return -1; }
}

GitResult GitIntegration::DeleteBranch(const std::string& workDir, const std::string& name, bool force)
{
    if (!gitparse::IsSafeGitArgument(name)) return BadArgument("ブランチ名", name);
    // -d は未マージのブランチを git 自身が拒否する（＝作業が消えない安全側）。
    return RunGitArgs(workDir, { "branch", force ? "-D" : "-d", name });
}

void GitIntegration::EnsureIdentity(const std::string& workDir)
{
    if (workDir.empty()) return;

    // 実効値(local→global→system)が空かどうかを見る。出力が空なら未設定。
    auto isSet = [&](const char* key) -> bool {
        auto r = RunGitArgs(workDir, { "config", key });
        return r.out.find_first_not_of(" \t\r\n") != std::string::npos;
    };
    const bool haveName  = isSet("user.name");
    const bool haveEmail = isSet("user.email");
    if (haveName && haveEmail) return;   // 既に設定済み（global 等）→ 触らない

    // gh のログインユーザーから推定。取れなければ汎用の noreply に倒す。
    std::string login = GitHubUserPeek();   // 例: "ryuto-alt"（未ログイン・未取得なら空。gh は待たない）
    std::string name  = login.empty() ? std::string("Uno Engine User") : login;
    std::string email = login.empty()
        ? std::string("dx12-engine@users.noreply.github.com")
        : login + "@users.noreply.github.com";

    // global は汚さず、このリポジトリの local 設定だけ書く。
    if (!haveName)  RunGitArgs(workDir, { "config", "user.name",  name });
    if (!haveEmail) RunGitArgs(workDir, { "config", "user.email", email });
    Logger::Info("Git: set local identity for {} ({} <{}>)", workDir, name, email);
}

// ===========================================================================
// .gitignore / Git LFS
// ===========================================================================
void GitIntegration::WriteGitignore(const std::string& workDir)
{
    // 無視すべきもの。★assets/.texcache と .thumbcache は「元アセットから再生成できる
    // 派生物」で、しかもテクスチャを触るたびに新しい .dds が増える。これを除外しないと
    // 圧縮済みテクスチャとサムネイルが丸ごとリポジトリ履歴に積み上がる。
    static const char* kEntries[] = {
        "build/", "out/", "*.user", "imgui.ini", ".vs/", "*.tmp",
        "assets/.texcache/",    // BC 圧縮済み .dds（TextureLoader が生成）
        "assets/.thumbcache/",  // モデル/マテリアルのサムネイル
        "assets/.modelcache/",  // 解析済みモデル・LOD（ModelSceneCache が生成）
        "assets/scenes/.autosave/",   // 自動保存（本体を保存すれば用済み）
        ".mcp.json",            // MCP の接続設定は各自の環境依存
        ".uno/",                // プレイ記録（.uno/playlogs）・デバッガの設定。各自の環境の産物（docs/DEBUG_TOOLS_DESIGN.md §2）
        ".dx12/",               // エディタのユーザー領域（セーブ・バックアップ・ランチャーのサムネイル）。各自の環境の産物
    };

    fs::path path = PathUtf8(workDir) / L".gitignore";
    std::error_code ec;

    if (!fs::exists(path, ec))
    {
        std::string text = "# Uno Engine project\n";
        for (const char* e : kEntries) text += std::string(e) + "\n";
        const auto wr = atomicfile::WriteFile(path, text);
        if (!wr) { Logger::Warn(".gitignore の書き出しに失敗しました: {}", wr.error); return; }
        Logger::Info("Wrote .gitignore to {}", workDir);
        return;
    }

    // 既存の .gitignore は壊さず、足りない行だけ追記する。
    std::string existing;
    {
        std::ifstream ifs(path, std::ios::binary);
        if (!ifs) return;
        existing.assign(std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>());
    }
    std::vector<std::string> wanted;
    for (const char* e : kEntries) wanted.emplace_back(e);
    if (gitparse::MergeGitattributes(existing, wanted) == existing) return;   // 足りない行が無い

    // 追記の境目が分かるよう、見出しの行も一緒に足す（既にあれば足されない）
    wanted.insert(wanted.begin(), "# Uno Engine (追記)");
    const std::string withHeader = gitparse::MergeGitattributes(existing, wanted);
    const auto wr = atomicfile::WriteFile(path, withHeader);
    if (!wr) { Logger::Warn(".gitignore への追記に失敗しました: {}", wr.error); return; }
    Logger::Info("Appended entries to .gitignore in {}", workDir);
}

bool GitIntegration::AppendGitignoreLines(const std::string& workDir, const std::vector<std::string>& lines)
{
    const fs::path path = PathUtf8(workDir) / L".gitignore";
    std::string existing;
    {
        std::ifstream ifs(path, std::ios::binary);
        if (ifs) existing.assign(std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>());
    }
    const std::string merged = gitparse::MergeGitattributes(existing, lines);
    if (merged == existing) return true;
    const auto wr = atomicfile::WriteFile(path, merged);
    if (!wr) { Logger::Warn(".gitignore への追記に失敗しました: {}", wr.error); return false; }
    return true;
}

LfsInfo GitIntegration::GetLfsInfo(const std::string& workDir)
{
    LfsInfo info;
    info.installed = IsLfsAvailable();

    std::string attrs;
    {
        std::ifstream ifs(PathUtf8(workDir) / L".gitattributes", std::ios::binary);
        if (ifs) attrs.assign(std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>());
    }
    info.trackedPatterns = gitparse::ParseLfsPatterns(attrs);
    info.repoUsesLfs     = !info.trackedPatterns.empty();

    if (info.installed)
        info.hooksInstalled = LfsFilterConfigured(workDir);
    return info;
}

bool GitIntegration::LfsFilterConfigured(const std::string& workDir)
{
    // clean（作業ツリー → ポインタ）か process（長時間動くフィルタ）のどちらかがあれば、コミット時にポインタになる
    for (const char* key : { "filter.lfs.clean", "filter.lfs.process" })
    {
        const auto r = RunGitArgs(workDir, { "config", "--get", key });
        if (r.ok() && gitparse::ConfigValueIsSet(r.out)) return true;
    }
    return false;
}

GitResult GitIntegration::EnableLfs(const std::string& workDir, const std::vector<std::string>& patterns,
                                    bool renormalize, const GitRunOptions& opt)
{
    GitResult result;
    GitRunOptions short1 = opt;
    if (short1.timeoutMs == 0 || short1.timeoutMs > 120000) short1.timeoutMs = 120000;   // install は短い
    auto inst = RunGitArgs(workDir, { "lfs", "install", "--local" }, short1);
    result.output = inst.output;
    if (!inst.ok())
    {
        result.exitCode = inst.exitCode;
        result.err = inst.err;
        result.output += "Git LFS を有効にできませんでした。git-lfs がインストールされているか確認してください。\n";
        return result;
    }

    const std::vector<std::string>& pats = patterns.empty() ? gitparse::DefaultLfsPatterns() : patterns;
    std::vector<std::string> lines;
    for (const std::string& p : pats) lines.push_back(gitparse::LfsAttributeLine(p));

    const fs::path path = PathUtf8(workDir) / L".gitattributes";
    std::string existing;
    {
        std::ifstream ifs(path, std::ios::binary);
        if (ifs) existing.assign(std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>());
    }
    const std::string merged = gitparse::MergeGitattributes(existing, lines);
    if (merged != existing)
    {
        const auto wr = atomicfile::WriteFile(path, merged);
        if (!wr)
        {
            result.exitCode = 1;
            result.err = ".gitattributes を書き出せませんでした: " + wr.error;
            result.output += result.err + "\n";
            return result;
        }
        result.output += ".gitattributes に LFS の対象を追記しました。\n";
    }

    if (renormalize)
    {
        GitRunOptions o = opt;
        if (o.timeoutMs == 0) o.timeoutMs = 600000;
        auto n = RunGitArgs(workDir, { "add", "--renormalize", "." }, o);
        result.output += n.output;
        if (!n.ok())
        {
            result.exitCode = n.exitCode;
            result.err = n.err;
            return result;
        }
    }
    result.exitCode = 0;
    return result;
}

void GitIntegration::FindLargeFiles(const std::string& workDir, const gitparse::GitStatusSnapshot& snap,
                                    std::vector<GitLargeFile>& blocked, std::vector<GitLargeFile>& warned,
                               bool* lfsFilterMissing)
{
    blocked.clear();
    warned.clear();
    if (lfsFilterMissing) *lfsFilterMissing = false;

    std::vector<GitLargeFile> candidates;
    for (const auto& e : snap.entries)
    {
        if (e.kind == gitparse::StatusKind::Unmerged || e.uiStatus == 'D') continue;
        std::error_code ec;
        const fs::path full = PathUtf8(workDir) / PathUtf8(e.path);
        if (!fs::is_regular_file(full, ec)) continue;
        const std::uintmax_t sz = fs::file_size(full, ec);
        if (ec) continue;
        if (gitparse::ClassifyFileSize(sz) == gitparse::SizeVerdict::Ok) continue;
        candidates.push_back({ e.path, static_cast<std::uint64_t>(sz) });
    }
    if (candidates.empty()) return;

    // LFS で管理されるファイルは対象外（ポインタだけがコミットされる）。git に属性を聞く。
    GitRunOptions o;
    for (const auto& c : candidates) { o.stdinData += c.path; o.stdinData.push_back('\0'); }
    const GitResult attr = RunGitArgs(workDir, { "check-attr", "-z", "--stdin", "filter" }, o);
    std::vector<std::string> lfsPaths;
    if (attr.ok()) lfsPaths = gitparse::ParseCheckAttrLfsPaths(attr.out);
    // 属性が filter=lfs でも、git 側のフィルタが無い（git lfs install 前）と実体がそのままコミットされる。
    // その場合は LFS で管理されているとは見なさず、止める側に倒す。
    if (!lfsPaths.empty() && !LfsFilterConfigured(workDir))
    {
        lfsPaths.clear();
        if (lfsFilterMissing) *lfsFilterMissing = true;
    }

    for (const auto& c : candidates)
    {
        if (std::find(lfsPaths.begin(), lfsPaths.end(), c.path) != lfsPaths.end()) continue;
        if (gitparse::ClassifyFileSize(c.size) == gitparse::SizeVerdict::Block) blocked.push_back(c);
        else warned.push_back(c);
    }
}

} // namespace dx12e
