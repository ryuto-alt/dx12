#include "core/Updater.h"
#include "core/Version.h"
#include "core/Logger.h"
#include "core/SafeRemove.h"   // 再帰削除の最後の砦（ルート・ホームなどは消さない）
#include "core/UpdateLogic.h"
#include "core/UpdateWindow.h"
#include "core/ReleaseNotes.h"
#include "core/PathResolver.h"
#include "core/SplashScreen.h"
#include "core/UpdateApply.h"
#include "core/UpdateIntegrity.h"
#include "core/UpdateDelta.h"
#include "core/UpdateFetch.h"

#include <windows.h>
#include <winhttp.h>
#include <bcrypt.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <thread>
#include <deque>
#include <string>
#include <vector>
#include <fstream>
#include <filesystem>
#include <functional>
#include <cstdint>
#include <ctime>
#include <iterator>
#include <cstdlib>
#include <cwchar>
#include <cmath>
#include <algorithm>

#include <nlohmann/json.hpp>

// MSVC のみ運用（VS2022）。WinHTTP を自動リンク（CMake 変更不要）。進捗の窓は core/UpdateWindow（Direct2D）。
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "bcrypt.lib")

namespace fs = std::filesystem;
namespace uig = dx12e::updateintegrity;   // 純ロジック（robocopy 終了コード・sha256・Content-Length など）

namespace dx12e
{
namespace
{
// ---- 起動時ログの保留 ----
// RunStartupCheck は Logger::Init（Application::Initialize）より前に走るため、その間の Logger 呼び出しは捨てられていた。
// ここへ溜めておき、Logger 起動後に Updater::FlushPendingLog() で書き出す（以後は直接書く）。
// ★トークン・個人情報は書かない（版・タグ・HTTP の状態コード / WinHTTP エラー番号のみ）。
// ★更新確認は別スレッドでも動く（Updater::StartBackgroundCheck）。ログの保留はミューテックスで守る。
//   状態は終了時に破棄されない（new して放置）。バックグラウンドが終了処理と競合しないように。
struct PendingLog { int level; std::string msg; };
std::vector<PendingLog>& PendingLogs() { static auto* v = new std::vector<PendingLog>(); return *v; }
std::mutex& LogMutex() { static auto* m = new std::mutex(); return *m; }
std::atomic<bool> g_loggerReady{ false };
std::atomic<bool> g_stopping{ false };   // Updater::Shutdown が立てる。以後はログを出さず、通信も途中で止める
thread_local std::string g_netDiag;   // 直近のネットワーク失敗の要約（"fetch: http_status=403" 等）。スレッドごと

void ULogImpl(int level, const std::string& msg)
{
    if (g_stopping.load()) return;   // 終了処理中は Logger が閉じられているかもしれない
    {
        std::lock_guard<std::mutex> lk(LogMutex());
        if (!g_loggerReady.load())
        {
            PendingLogs().push_back({ level, msg });
            return;
        }
    }
    if (level >= 3) Logger::Warn("{}", msg); else Logger::Info("{}", msg);
}
template<typename... Args>
void ULogInfo(spdlog::format_string_t<Args...> fmt, Args&&... args)
{
    ULogImpl(2, fmt::format(fmt, std::forward<Args>(args)...));
}
template<typename... Args>
void ULogWarn(spdlog::format_string_t<Args...> fmt, Args&&... args)
{
    ULogImpl(3, fmt::format(fmt, std::forward<Args>(args)...));
}

std::wstring Widen(const std::string& s)
{
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), n);
    return w;
}

// ASCII 前提の wstring → string（タグ名や URL 等、非ASCII を含まないもの専用）。
std::string NarrowAscii(const std::wstring& s)
{
    std::string out;
    out.reserve(s.size());
    for (wchar_t c : s) out.push_back(static_cast<char>(c));
    return out;
}

// "key":"value" の value を取り出す簡易抽出（値にエスケープ無し前提＝tag/URL では十分）。
std::string JsonString(const std::string& json, const std::string& key, size_t from = 0)
{
    const std::string needle = "\"" + key + "\"";
    size_t k = json.find(needle, from);
    if (k == std::string::npos) return {};
    size_t colon = json.find(':', k + needle.size());
    if (colon == std::string::npos) return {};
    size_t q1 = json.find('"', colon + 1);
    if (q1 == std::string::npos) return {};
    size_t q2 = json.find('"', q1 + 1);
    if (q2 == std::string::npos) return {};
    return json.substr(q1 + 1, q2 - q1 - 1);
}

// 最初の .zip アセットの browser_download_url を返す。
std::string FirstZipAssetUrl(const std::string& json)
{
    size_t from = 0;
    const std::string key = "\"browser_download_url\"";
    for (;;)
    {
        size_t k = json.find(key, from);
        if (k == std::string::npos) return {};
        std::string url = JsonString(json, "browser_download_url", k);
        from = k + key.size();
        if (url.size() >= 4 && url.compare(url.size() - 4, 4, ".zip") == 0)
            return url;
    }
}

// api.github.com は未認証だと 60 req/hour/IP の共有レート制限があり、同一ネットワーク上の
// 他のツール（gh CLI・git・ブラウザ等）だけですぐ枯渇する。枯渇すると 403 が返り、このアプリの
// 更新チェックは（オフライン時と区別できず）黙って諦めていた＝「自動更新が起動しなくなる」の主因。
// github.com への通常の Web リクエストはこのレート制限を受けないため、まずこちらを優先して使う。

// releases/latest の 302 リダイレクト先パス（.../releases/tag/vX.Y.Z）からタグ名だけを読む。
// api.github.com を一切使わない。失敗時は空文字列を返す。
std::string FetchLatestTagViaRedirect(const std::string& owner, const std::string& repo)
{
    std::wstring path = L"/" + Widen(owner) + L"/" + Widen(repo) + L"/releases/latest";

    HINTERNET hSession = WinHttpOpen(L"DX12Engine-Updater/1.0",
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) { g_netDiag = "redirect: WinHttpOpen failed, winhttp_error=" + std::to_string(GetLastError()); return {}; }
    WinHttpSetTimeouts(hSession, 4000, 4000, 15000, 15000);

    std::string tag;
    HINTERNET hConnect = WinHttpConnect(hSession, L"github.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!hConnect) g_netDiag = "redirect: WinHttpConnect failed, winhttp_error=" + std::to_string(GetLastError());
    if (hConnect)
    {
        HINTERNET hReq = WinHttpOpenRequest(hConnect, L"GET", path.c_str(), nullptr,
            WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
        if (hReq)
        {
            // 自動リダイレクト追従を止めて、Location ヘッダーからタグだけを読む（本文は取得しない）。
            DWORD noRedirect = WINHTTP_DISABLE_REDIRECTS;
            WinHttpSetOption(hReq, WINHTTP_OPTION_DISABLE_FEATURE, &noRedirect, sizeof(noRedirect));

            BOOL ok = WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
            if (!ok) g_netDiag = "redirect: send failed, winhttp_error=" + std::to_string(GetLastError());
            if (ok)
            {
                ok = WinHttpReceiveResponse(hReq, nullptr);
                if (!ok) g_netDiag = "redirect: receive failed, winhttp_error=" + std::to_string(GetLastError());
            }

            if (ok)
            {
                DWORD status = 0, sz = sizeof(status);
                WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                    WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX);
                if (!(status >= 300 && status < 400)) g_netDiag = "redirect: unexpected http_status=" + std::to_string(status);

                if (status >= 300 && status < 400)
                {
                    wchar_t loc[2048] = {};
                    DWORD locSz = sizeof(loc);
                    if (WinHttpQueryHeaders(hReq, WINHTTP_QUERY_LOCATION,
                            WINHTTP_HEADER_NAME_BY_INDEX, loc, &locSz, WINHTTP_NO_HEADER_INDEX))
                    {
                        std::wstring locW(loc);
                        size_t slash = locW.find_last_of(L'/');
                        if (slash != std::wstring::npos && slash + 1 < locW.size())
                        {
                            std::wstring tagW = locW.substr(slash + 1);
                            tag = NarrowAscii(tagW);  // タグは ASCII 前提（vX.Y.Z）
                        }
                    }
                }
            }
            WinHttpCloseHandle(hReq);
        }
        WinHttpCloseHandle(hConnect);
    }
    WinHttpCloseHandle(hSession);
    return tag;
}

// URL が実在するか（最終的に 200 か）を HEAD で確認する。本体は取得しない。
// リダイレクト追従はデフォルト（有効）のまま＝ github.com → 署名付き Blob URL まで辿る。
bool UrlExists(const std::wstring& url)
{
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {};
    wchar_t path[4096] = {};
    uc.lpszHostName = host;  uc.dwHostNameLength = _countof(host);
    uc.lpszUrlPath  = path;  uc.dwUrlPathLength  = _countof(path);
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc)) { g_netDiag = "fetch: bad url"; return false; }

    HINTERNET hSession = WinHttpOpen(L"DX12Engine-Updater/1.0",
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) { g_netDiag = "fetch: WinHttpOpen failed, winhttp_error=" + std::to_string(GetLastError()); return false; }
    WinHttpSetTimeouts(hSession, 4000, 4000, 15000, 15000);

    bool exists = false;
    HINTERNET hConnect = WinHttpConnect(hSession, host, uc.nPort, 0);
    if (hConnect)
    {
        DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
        HINTERNET hReq = WinHttpOpenRequest(hConnect, L"HEAD", path, nullptr,
            WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
        if (hReq)
        {
            BOOL ok = WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
            if (ok) ok = WinHttpReceiveResponse(hReq, nullptr);
            if (ok)
            {
                DWORD status = 0, sz = sizeof(status);
                if (WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX))
                    exists = (status == 200);
            }
            WinHttpCloseHandle(hReq);
        }
        WinHttpCloseHandle(hConnect);
    }
    WinHttpCloseHandle(hSession);
    return exists;
}

// HTTPS GET（リダイレクト追従）。outFile 指定時はファイルへ、未指定時は outBytes へ。status 200 のみ成功。
// progress 指定時は受信バイト数/総バイト数を逐次コールバック（ダウンロードメーター用）。
// outReceived / outContentLength: 受信した総バイト数 / サーバーが案内した Content-Length（無ければ 0）。整合性の照合に使う。
bool HttpsFetch(const std::wstring& url, std::vector<char>* outBytes, const std::wstring* outFile,
                const std::function<void(uint64_t, uint64_t)>* progress = nullptr,
                uint64_t* outReceived = nullptr, uint64_t* outContentLength = nullptr,
                int* outStatus = nullptr, uint64_t maxBytes = 0)
{
    // outStatus: HTTP の状態コード（応答が来なかったときは 0、maxBytes を超えて中止したときは -1）。404 と通信失敗を区別するために使う。
    // maxBytes: 0 以外なら、これを超える応答は中止する（sha256 の本文など小さいもの用）。
    if (outReceived) *outReceived = 0;
    if (outContentLength) *outContentLength = 0;
    if (outStatus) *outStatus = 0;
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {};
    wchar_t path[4096] = {};
    uc.lpszHostName = host;  uc.dwHostNameLength = _countof(host);
    uc.lpszUrlPath  = path;  uc.dwUrlPathLength  = _countof(path);
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc)) return false;

    HINTERNET hSession = WinHttpOpen(L"DX12Engine-Updater/1.0",
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) return false;
    // 起動時の同期チェックなので名前解決/接続のタイムアウトは短めにして、
    // ネットワーク不調やプロキシ自動検出で起動が長く固まらないようにする。
    WinHttpSetTimeouts(hSession, 4000, 4000, 15000, 30000);

    bool good = false;
    HINTERNET hConnect = WinHttpConnect(hSession, host, uc.nPort, 0);
    if (hConnect)
    {
        DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
        HINTERNET hReq = WinHttpOpenRequest(hConnect, L"GET", path, nullptr,
            WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
        if (hReq)
        {
            const wchar_t* hdr = L"Accept: application/vnd.github+json\r\n";
            BOOL ok = WinHttpSendRequest(hReq, hdr, (DWORD)-1L,
                WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
            if (!ok) g_netDiag = "fetch: send failed, winhttp_error=" + std::to_string(GetLastError());
            if (ok)
            {
                ok = WinHttpReceiveResponse(hReq, nullptr);
                if (!ok) g_netDiag = "fetch: receive failed, winhttp_error=" + std::to_string(GetLastError());
            }

            DWORD status = 0, sz = sizeof(status);
            if (ok)
            {
                WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                    WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX);
                if (status != 200) g_netDiag = "fetch: http_status=" + std::to_string(status);
                if (outStatus) *outStatus = static_cast<int>(status);
            }

            if (ok && status == 200)
            {
                std::ofstream fout;
                bool fileOk = true;
                if (outFile)
                {
                    fout.open(*outFile, std::ios::binary | std::ios::trunc);
                    fileOk = fout.is_open();
                }
                if (fileOk)
                {
                    // 総バイト数（Content-Length）。チャンク転送等で不明なら 0。
                    // ★64 ビットで受ける（NUMBER フラグは DWORD = 4GB で切れる）。文字列で取って自分で読む。
                    uint64_t total = 0;
                    {
                        wchar_t clBuf[32] = {};
                        DWORD clSz = sizeof(clBuf);
                        if (WinHttpQueryHeaders(hReq, WINHTTP_QUERY_CONTENT_LENGTH,
                                WINHTTP_HEADER_NAME_BY_INDEX, clBuf, &clSz, WINHTTP_NO_HEADER_INDEX))
                            total = _wcstoui64(clBuf, nullptr, 10);
                    }
                    uint64_t done = 0;
                    if (outContentLength) *outContentLength = total;
                    if (progress && *progress) (*progress)(0, total);

                    good = true;
                    for (;;)
                    {
                        DWORD avail = 0;
                        if (!WinHttpQueryDataAvailable(hReq, &avail)) { good = false; break; }
                        if (avail == 0) break;
                        std::vector<char> buf(avail);
                        DWORD read = 0;
                        if (!WinHttpReadData(hReq, buf.data(), avail, &read)) { good = false; break; }
                        if (read == 0) break;
                        if (g_stopping.load()) { good = false; break; }   // 終了中: 速やかに止める
                        if (maxBytes != 0 && done + read > maxBytes) { good = false; if (outStatus) *outStatus = -1; break; }
                        if (outFile) fout.write(buf.data(), (std::streamsize)read);
                        else         outBytes->insert(outBytes->end(), buf.data(), buf.data() + read);
                        done += read;
                        if (outReceived) *outReceived = done;
                        if (progress && *progress) (*progress)(done, total);
                    }
                    if (outFile) fout.close();   // ここで確定させる（直後の SHA-256 計算・展開が読めるように）
                }
            }
            WinHttpCloseHandle(hReq);
        }
        WinHttpCloseHandle(hConnect);
    }
    WinHttpCloseHandle(hSession);
    return good;
}

// 隠しコンソールでコマンドを実行し、終了まで「UI のメッセージをポンプしながら」待つ。
// WaitForSingleObject(INFINITE) で待つと展開中に進捗窓が固まって「(応答なし)」になるため、
// MsgWaitForMultipleObjects + Pump で待受窓を生かしたまま待つ。code に終了コードを返す。
bool RunHiddenPumped(const std::wstring& cmdLine, const std::function<void()>& pump, DWORD& code)
{
    code = 1;
    std::vector<wchar_t> buf(cmdLine.begin(), cmdLine.end());
    buf.push_back(L'\0');

    STARTUPINFOW si{}; si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE,
        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
        return false;

    for (;;)
    {
        // 33ms ごとに起きて進捗窓のメッセージを処理・描き直す（回る弧の動きと応答性を維持）。
        DWORD w = MsgWaitForMultipleObjects(1, &pi.hProcess, FALSE, 33, QS_ALLINPUT);
        if (pump) pump();
        if (w == WAIT_OBJECT_0) break;   // 子プロセス終了
    }

    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return true;
}

// zip を展開する。tar.exe(bsdtar, Windows 10 1803+ 標準) を最優先＝大量の小ファイル
// (assets 数千個)でも数秒で済む。Expand-Archive は同条件で分単位かつ
// UI を固めるため、tar が無い/失敗した時だけのフォールバックに降格。
bool ExtractZip(const fs::path& zip, const fs::path& dest, const std::function<void()>& pump = nullptr)
{
    // 1) tar.exe（フルパス指定。PATH 上の別 tar=MSYS 等を避ける）
    wchar_t sysDir[MAX_PATH] = {};
    if (GetSystemDirectoryW(sysDir, MAX_PATH) > 0)
    {
        fs::path tarExe = fs::path(sysDir) / L"tar.exe";
        std::error_code ec;
        if (fs::exists(tarExe, ec))
        {
            std::wstring cmd = L"\"" + tarExe.wstring() + L"\" -xf \"" + zip.wstring() +
                               L"\" -C \"" + dest.wstring() + L"\"";
            DWORD code = 1;
            if (RunHiddenPumped(cmd, pump, code) && code == 0)
                return true;
        }
    }

    // 2) フォールバック: PowerShell Expand-Archive（低速だが tar 不在環境向け）
    std::wstring cmd = L"powershell.exe -NoProfile -ExecutionPolicy Bypass -Command "
        L"\"Expand-Archive -Force -LiteralPath '" + zip.wstring() +
        L"' -DestinationPath '" + dest.wstring() + L"'\"";
    DWORD code = 1;
    return RunHiddenPumped(cmd, pump, code) && code == 0;
}

// 展開先から DX12Engine.exe があるディレクトリを探す（ルート → 直下サブフォルダ）。
fs::path FindEngineDir(const fs::path& extractDir)
{
    std::error_code ec;
    if (fs::exists(extractDir / "DX12Engine.exe", ec)) return extractDir;
    for (auto& e : fs::directory_iterator(extractDir, ec))
    {
        if (e.is_directory(ec) && fs::exists(e.path() / "DX12Engine.exe", ec))
            return e.path();
    }
    return {};
}

// 「最後に適用を試みたリリースタグ」を記録するファイル。exe の場所に依存せず必ず書ける
// %LOCALAPPDATA%\DX12Engine\ に置く（exe が書込不可フォルダにあっても無限ループ防止が効くように）。
fs::path UpdateStatePath()
{
    char* base = nullptr;
    size_t len = 0;
    if (_dupenv_s(&base, &len, "LOCALAPPDATA") != 0 || !base) return {};
    fs::path dir = fs::path(base) / "DX12Engine";
    free(base);
    std::error_code ec;
    fs::create_directories(dir, ec);
    return dir / "last_update.txt";
}

// 「この版を飛ばす」で記録した版。もっと新しい版が出るまで案内しない（判定は updatelogic::ShouldPromptUpdate）。
fs::path SkippedStatePath()
{
    fs::path p = UpdateStatePath();
    if (p.empty()) return {};
    return p.parent_path() / "skipped_update.txt";
}

std::string ReadSkippedTag()
{
    fs::path p = SkippedStatePath();
    if (p.empty()) return {};
    std::ifstream f(p);
    if (!f) return {};
    std::string s;
    std::getline(f, s);
    while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ')) s.pop_back();
    return s;
}

void WriteSkippedTag(const std::string& tag)
{
    fs::path p = SkippedStatePath();
    if (p.empty()) return;
    std::ofstream f(p, std::ios::trunc);
    if (f) f << tag;
}

// "v2.1.0" → "2.1.0"
std::string StripV(const std::string& tag)
{
    return (!tag.empty() && (tag[0] == 'v' || tag[0] == 'V')) ? tag.substr(1) : tag;
}

// リリース JSON（GitHub API）から本文（Markdown）を取り出す。無ければ空。
std::string BodyFromReleaseJson(const std::string& json)
{
    if (json.empty()) return {};
    const nlohmann::json j = nlohmann::json::parse(json, nullptr, /*allow_exceptions=*/false);
    if (j.is_discarded() || !j.is_object()) return {};
    const auto it = j.find("body");
    return (it != j.end() && it->is_string()) ? it->get<std::string>() : std::string();
}

std::string ReadLastUpdateTag()
{
    fs::path p = UpdateStatePath();
    if (p.empty()) return {};
    std::ifstream f(p);
    if (!f) return {};
    std::string s;
    std::getline(f, s);
    while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ')) s.pop_back();
    return s;
}

void WriteLastUpdateTag(const std::string& tag)
{
    fs::path p = UpdateStatePath();
    if (p.empty()) return;
    std::ofstream f(p, std::ios::trunc);
    if (f) f << tag;
}

// 更新の結果ファイル（バッチが書き、次回起動時に読む）。last_update.txt と同じフォルダ。
fs::path UpdateResultPath()
{
    fs::path p = UpdateStatePath();
    return p.empty() ? fs::path() : p.parent_path() / "update_result.txt";
}

// 更新の適用中を示す目印（バッチを起動する直前に本体が書き、バッチが再起動の前に消す）。
fs::path ApplyingMarkerPath()
{
    fs::path p = UpdateStatePath();
    return p.empty() ? fs::path() : p.parent_path() / "update_applying.txt";
}

// SHA-256（小文字 16 進 64 桁）。失敗したら空。
std::string Sha256OfFile(const fs::path& path)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) return {};
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE h = nullptr;
    std::string out;
    if (BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0)) &&
        BCRYPT_SUCCESS(BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0)))
    {
        std::vector<char> buf(1 << 20);
        bool ok = true;
        while (f)
        {
            f.read(buf.data(), static_cast<std::streamsize>(buf.size()));
            const std::streamsize n = f.gcount();
            if (n <= 0) break;
            if (!BCRYPT_SUCCESS(BCryptHashData(h, reinterpret_cast<PUCHAR>(buf.data()), static_cast<ULONG>(n), 0))) { ok = false; break; }
        }
        UCHAR digest[32] = {};
        if (ok && BCRYPT_SUCCESS(BCryptFinishHash(h, digest, sizeof(digest), 0)))
        {
            static const char* hex = "0123456789abcdef";
            for (UCHAR b : digest) { out += hex[b >> 4]; out += hex[b & 15]; }
        }
    }
    if (h) BCryptDestroyHash(h);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    return out;
}

// リリースに添付された <zip名>.sha256 または SHA256SUMS から、zip の期待値を取る。無ければ空（古いリリースには無い）。
// ★「無い」と「取れなかった」を区別する: 404 だけが「添付されていない」（NotProvided）。通信の失敗・404 以外のエラー・
//   大きすぎる応答は、検証情報が本当に無いのか分からないので、呼び出し側が更新を中止する（照合の素通りを許さない）。
// ★この照合は破損の検知であって、真正性の保証ではない（UpdateIntegrity.h / docs/UPDATE_INTEGRITY.md）。
uig::ShaLookup FetchExpectedSha256(const std::string& zipUrl)
{
    const size_t slash = zipUrl.find_last_of('/');
    if (slash == std::string::npos) return {};
    const std::string dir = zipUrl.substr(0, slash + 1);
    const std::string name = zipUrl.substr(slash + 1);
    std::vector<uig::ShaAttempt> attempts;
    for (const std::string& candidate : { zipUrl + ".sha256", dir + "SHA256SUMS" })
    {
        std::vector<char> body;
        int status = 0;
        const bool ok = HttpsFetch(Widen(candidate), &body, nullptr, nullptr, nullptr, nullptr, &status, 65536);
        uig::ShaAttempt a;
        if (ok && status == 200) { a.outcome = uig::FetchOutcome::Ok; a.body.assign(body.begin(), body.end()); }
        else if (status == 404) a.outcome = uig::FetchOutcome::NotFound;
        else if (status == -1)  a.outcome = uig::FetchOutcome::TooLarge;
        else                    a.outcome = uig::FetchOutcome::Failed;
        ULogInfo("Updater: sha256 candidate {} → status={} outcome={}", candidate, status, static_cast<int>(a.outcome));
        attempts.push_back(std::move(a));
        if (attempts.back().outcome != uig::FetchOutcome::NotFound && attempts.back().outcome != uig::FetchOutcome::Ok) break;
        if (attempts.back().outcome == uig::FetchOutcome::Ok && !uig::ParseSha256Text(attempts.back().body, name).empty()) break;
    }
    return uig::ResolveSha256(attempts, name);
}

bool RequireSha256()
{
    // 将来は true にして sha256 を必須にできる（既存のリリース v3.0.1 などには sha256 が無いので、今は警告して続ける）。
    constexpr bool kRequireSha256 = false;
    wchar_t buf[8] = {};
    if (GetEnvironmentVariableW(L"DX12E_UPDATE_REQUIRE_SHA256", buf, 8) > 0 && buf[0] == L'1') return true;
    return kRequireSha256;
}

// 本体終了を待って新ファイルを上書きし再起動する更新バッチを生成・起動する。
//   上書きの前に、置き換わる旧ファイルを <install>\.update_backup\<旧版>\ へ退避してある（失敗したらここで中止）。
//   robocopy が 8 以上で終われば、バッチが退避から戻して update_result.txt に rolled_back を書く。
bool LaunchUpdaterBatch(const fs::path& srcDir, const fs::path& installDir, const fs::path& tmpRoot,
                        const std::string& tag, const std::vector<std::string>& unchanged, std::string& err)
{
    const DWORD pid = GetCurrentProcessId();

    // unchanged: 手元と内容が同じで触らないファイル（srcDir には無い）。退避・上書きの対象にしない＝速く、ウイルス対策の再検査も増やさない。
    updateapply::Plan plan = updateapply::MakePlan(srcDir, installDir, unchanged);
    ULogInfo("Updater: plan: new={} replaced={} added={} unchanged(skipped)={} obsolete={} (old manifest: {})",
             plan.newFiles.size(), plan.replaced.size(), plan.added.size(), unchanged.size(), plan.obsolete.size(),
             plan.hadOldManifest ? "yes" : "no — 新版で消えたファイルの削除は今回は行いません");

    // 退避と上書きに要る空き容量（退避する旧ファイル + 増える分 + 余裕）。足りなければ何も始めない。
    if (!updateapply::CheckDiskSpace(plan, installDir, err)) return false;

    const fs::path backupDir = installDir / updateapply::kBackupDirName / kEngineVersion;
    if (!updateapply::CreateBackup(plan, installDir, backupDir, err))
    {
        err = "更新前のファイルを退避できませんでした（" + err + "）。インストール先に書き込めるか確認してください。";
        return false;
    }

    const fs::path manifestNew = tmpRoot / "manifest.new";
    if (!updateapply::WriteTextFile(manifestNew, updateapply::BuildManifestText(plan), err)) return false;

    updateapply::BatchParams bp;
    bp.pid = pid;
    bp.srcDir = srcDir;
    bp.installDir = installDir;
    bp.backupDir = backupDir;
    bp.tmpRoot = tmpRoot;
    bp.resultFile = UpdateResultPath();
    bp.newManifestFile = manifestNew;
    bp.tag = tag;
    bp.fromVersion = kEngineVersion;
    bp.restartExe = installDir / "DX12Engine.exe";
    bp.plan = &plan;
    if (bp.resultFile.empty()) { err = "更新の結果ファイルの場所を決められません。"; return false; }
    bp.applyingFile = ApplyingMarkerPath();

    wchar_t tmpW[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, tmpW);
    const fs::path bat = fs::path(tmpW) / (L"dx12_apply_update_" + std::to_wstring(pid) + L".cmd");
    if (!updateapply::WriteTextFile(bat, updateapply::BuildBatch(bp), err)) return false;

    // cmd /c は外側の引用符を 1 組はがす。パスに & ( ) % などがあっても 1 つの名前として扱われるよう二重に囲む。
    std::wstring cmd = L"cmd.exe /c \"\"" + bat.wstring() + L"\"\"";
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(L'\0');

    // 適用中の目印。バッチを起動する直前に書く（更新中に起動し直されて、つかまれたファイルで失敗するのを防ぐ）。バッチが再起動の前に消す。
    if (!bp.applyingFile.empty())
    {
        std::string werr;
        updateapply::WriteTextFile(bp.applyingFile,
            updateapply::BuildApplyingMarkerText(tag, static_cast<long long>(std::time(nullptr))), werr);
    }

    // CREATE_NO_WINDOW のみ（DETACHED_PROCESS との併用は MSDN 上は無効な組み合わせで
    // 環境次第で再起動に失敗し得る）。隠しコンソールで batch を実行し、本体終了後も生き残る。
    STARTUPINFOW si{}; si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE,
        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
    {
        err = "更新を適用するプログラムを起動できませんでした。";
        if (!bp.applyingFile.empty()) { std::error_code rec; fs::remove(bp.applyingFile, rec); }
        return false;
    }
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return true;
}

// ---------------------------------------------------------------------------
// 新しい版の取得（差分 → zip 全体の並列取得 → 1 本の取得 の順に縮退）。PresentOffer と --update-fetch-test が使う。
//   差分: リリースに <zip名から .zip を除いた名前>.manifest.txt（各ファイルの sha256・サイズ）があり、その sha256 が SHA256SUMS と合うとき、
//         手元と違うファイルだけを zip から Range で取る。1 つでも合わなければ全体へ戻る。→ docs/UPDATE_INTEGRITY.md
//   全体: Range 対応なら 4MB ずつ 6 本の接続で取り、途中からの再開に対応する。対応しなければ従来の 1 本。
// ---------------------------------------------------------------------------
struct AcquireCtx
{
    std::string tag;
    std::string assetUrl;
    fs::path    installDir;
    fs::path    extractDir;     // 空であること。成功したらここが srcDir（差分）か、その下（全体）
    fs::path    cacheDir;       // 途中からの再開と、取った zip の置き場（成功したら消す）
    int         connections = 6;
    bool        allowDelta = true;
    std::function<void(uint64_t, uint64_t)>  onProgress;       // 受信量・総量。呼び出し側のスレッドから呼ぶ
    std::function<void()>                    onDownloadStart;  // ダウンロードの段に入る（速度計をやり直す）
    std::function<void(const std::string&)>  onNote;           // ダウンロードの説明の 1 行
    std::function<void()>                    onVerifying;
    std::function<void()>                    onExtracting;
    std::function<void()>                    pump;
};

struct AcquireResult
{
    bool                     ok = false;
    std::string              error;           // 利用者向けの理由（askRetry へ）
    fs::path                 srcDir;
    std::vector<std::string> unchanged;
    bool                     usedDelta = false;
    std::string              deltaFallbackReason;   // 差分を使えなかった理由（使ったなら空）
    uint64_t                 networkBytes = 0;
    uint64_t                 fullZipBytes = 0;
    double                   seconds = 0.0;
};

bool DeltaDisabled()
{
    wchar_t b[8] = {};
    return GetEnvironmentVariableW(L"DX12E_UPDATE_NO_DELTA", b, 8) > 0 && b[0] == L'1';
}

std::string FormatMB(uint64_t bytes)
{
    char buf[48];
    std::snprintf(buf, sizeof(buf), "%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
    return buf;
}

std::string ZipNameOf(const std::string& url)
{
    const size_t s = url.find_last_of('/');
    return s == std::string::npos ? url : url.substr(s + 1);
}

// 差分で取る。使えない・失敗したら false と理由（extractDir は呼び出し側が片づける）。
bool TryDeltaAcquire(AcquireCtx& c, const updatefetch::Remote& remote, const updatefetch::Options& fo, AcquireResult& R, std::string& why)
{
    namespace ud = updatedelta;
    const std::string zipName = ZipNameOf(c.assetUrl);
    if (zipName.size() < 5 || zipName.compare(zipName.size() - 4, 4, ".zip") != 0) { why = "zip の名前が規約外"; return false; }
    const std::string manifestUrl = c.assetUrl.substr(0, c.assetUrl.size() - 4) + ".manifest.txt";

    std::vector<char> body;
    int status = 0;
    const bool got = HttpsFetch(Widen(manifestUrl), &body, nullptr, nullptr, nullptr, nullptr, &status, 8u << 20);
    if (!got || status != 200)
    {
        why = status == 404 ? "このリリースにはファイル一覧が付いていません（古いリリース）" : "ファイル一覧を取得できませんでした（status=" + std::to_string(status) + "）";
        return false;
    }
    // 一覧自体を SHA256SUMS（または <名前>.sha256）と照合する。無い・合わないときは差分を使わない（全体は従来どおり）。
    const uig::ShaLookup lookup = FetchExpectedSha256(manifestUrl);
    if (lookup.status != uig::ShaFetch::Found) { why = "ファイル一覧の sha256 が公開されていません"; return false; }
    if (uig::CompareDigest(lookup.hex, ud::Sha256Hex(body.data(), body.size())) != uig::DigestCheck::Match) { why = "ファイル一覧の sha256 が合いません"; return false; }

    ud::Manifest m;
    std::string perr;
    if (!ud::ParseManifest(std::string(body.begin(), body.end()), m, perr)) { why = "ファイル一覧を読めません（" + perr + "）"; return false; }
    if (m.zipName != zipName || m.zipSize != remote.size) { why = "ファイル一覧と zip の大きさが合いません"; return false; }
    bool hasExe = false;
    for (const auto& f : m.files) if (f.path == "DX12Engine.exe") hasExe = true;
    if (!hasExe) { why = "ファイル一覧に DX12Engine.exe がありません"; return false; }

    // 手元と比べる（大きさが違えばハッシュを取らない。同じ大きさだけ sha256 を取る）
    if (c.onNote) c.onNote("手元のファイルと比べて、変わった所だけを取得します。");
    if (c.pump) c.pump();
    const ud::DiffResult diff = ud::DiffAgainstInstall(m, c.installDir);
    if (c.pump) c.pump();

    const updatefetch::DeltaPlan plan = updatefetch::PlanDelta(remote, diff.need);
    if (!plan.ok) { why = "zip の構造を読めません（" + plan.err + "）"; return false; }
    if (plan.fetchBytes * 10 > remote.size * 7) { why = "変わったファイルが多いので全体を取得します"; return false; }
    ULogInfo("Updater: delta: {} files changed / {} same, fetch {} of {} (zip)", diff.need.size(), diff.same.size(),
             FormatMB(plan.fetchBytes), FormatMB(remote.size));

    if (c.onNote)
        c.onNote("変わったファイルだけ（" + std::to_string(diff.need.size()) + " 個・" + FormatMB(plan.fetchBytes) + "）を取得しています。全体は " +
                 FormatMB(remote.size) + " です。");
    if (c.onDownloadStart) c.onDownloadStart();
    const updatefetch::DeltaResult dr = updatefetch::FetchDeltaFiles(remote, plan, diff.need, c.extractDir, fo);
    if (!dr.ok) { why = "差分の取得に失敗しました（" + dr.err + "）"; return false; }

    // 最後の確認: 取ったファイルがそろっていて、大きさが一覧どおりか（中身は 1 つずつ sha256 で確認済み）
    if (c.onVerifying) c.onVerifying();
    std::error_code ec;
    for (const ud::FileEntry& f : diff.need)
    {
        const fs::path p = c.extractDir / fs::path(std::u8string(f.path.begin(), f.path.end()));
        if (!fs::is_regular_file(p, ec) || fs::file_size(p, ec) != f.size) { why = "取得したファイルがそろいません: " + f.path; return false; }
    }
    R.ok = true;
    R.usedDelta = true;
    R.srcDir = c.extractDir;
    R.unchanged = diff.same;
    R.networkBytes = dr.downloadedBytes;
    R.fullZipBytes = remote.size;
    return true;
}

AcquireResult AcquireNewVersion(AcquireCtx& c)
{
    AcquireResult R;
    const auto t0 = std::chrono::steady_clock::now();
    auto finish = [&](AcquireResult& r) -> AcquireResult& {
        r.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        return r;
    };
    std::error_code ec;
    fs::create_directories(c.extractDir, ec);
    fs::create_directories(c.cacheDir, ec);

    updatefetch::Options fo;
    fo.connections = c.connections;
    fo.log = [](const std::string& s) { ULogImpl(2, "Updater: " + s); };
    fo.cancelled = [] { return g_stopping.load(); };
    fo.progress = c.onProgress;

    updatefetch::Remote remote;
    const bool haveRemote = updatefetch::PrepareRemote(Widen(c.assetUrl), remote, fo) && remote.rangeOk && remote.size > 0;
    if (!haveRemote) ULogInfo("Updater: Range 取得は使えません（status={}）。1 本の接続で取得します。", remote.status);

    // 1) 差分
    if (haveRemote && c.allowDelta && !DeltaDisabled())
    {
        std::string why;
        if (TryDeltaAcquire(c, remote, fo, R, why))
        {
            ULogInfo("Updater: delta update ready: network {} (zip {})", FormatMB(R.networkBytes), FormatMB(R.fullZipBytes));
            return finish(R);
        }
        R.deltaFallbackReason = why;
        ULogInfo("Updater: 差分更新は使いません: {}", why);
        saferm::RemoveAll(c.extractDir, ec);
        fs::create_directories(c.extractDir, ec);
    }
    else R.deltaFallbackReason = haveRemote ? "差分更新は無効" : "Range 非対応";

    // 2) zip 全体
    const fs::path zip = c.cacheDir / "update.zip";
    uint64_t received = 0, contentLength = 0;
    if (c.onNote) c.onNote("新しいバージョンのファイルを取得しています。");
    if (c.onDownloadStart) c.onDownloadStart();
    bool downloaded = false;
    if (haveRemote)
    {
        const std::string key = c.assetUrl + "|" + std::to_string(remote.size);
        const updatefetch::DownloadResult dr = updatefetch::DownloadParallel(remote, zip, key, fo);
        if (dr.ok) { downloaded = true; received = contentLength = remote.size; }
        else if (!dr.rangeUnsupported)
        {
            R.error = dr.cancelled ? "中止しました。" :
                "ダウンロードに失敗しました。ネットワークの接続を確認して、もう一度お試しください（取得済みの分は続きから再開します）。"
                "プロキシやセキュリティソフトが GitHub への接続を止めている場合もあります。";
            ULogWarn("Updater: parallel download failed: {}", dr.err);
            return finish(R);
        }
    }
    if (!downloaded)
    {
        std::wstring zipW = zip.wstring();
        ULogInfo("Updater: downloading {} ...", c.assetUrl);
        std::function<void(uint64_t, uint64_t)> prog = c.onProgress;
        if (!HttpsFetch(Widen(c.assetUrl), nullptr, &zipW, &prog, &received, &contentLength) || !fs::exists(zip, ec))
        {
            R.error = "ダウンロードに失敗しました。ネットワークの接続を確認して、もう一度お試しください。"
                      "プロキシやセキュリティソフトが GitHub への接続を止めている場合もあります。";
            return finish(R);
        }
    }
    R.networkBytes = received;
    R.fullZipBytes = received;

    // 整合性: 受信バイト数と Content-Length、リリースに <zip>.sha256 / SHA256SUMS があれば SHA-256 も照合する（展開の前）。
    if (c.onVerifying) c.onVerifying();
    {
        const uig::LengthCheck lenCheck = uig::CheckContentLength(received, contentLength);
        const uig::ShaLookup lookup = FetchExpectedSha256(c.assetUrl);
        const std::string actual = lookup.status == uig::ShaFetch::Found ? Sha256OfFile(zip) : std::string();
        const uig::DigestCheck digCheck = lookup.status == uig::ShaFetch::Found ? uig::CompareDigest(lookup.hex, actual)
                                                                                : uig::DigestCheck::NotProvided;
        uig::IntegrityPolicy pol;
        pol.requireSha256 = RequireSha256();
        const uig::IntegrityVerdict verdict = uig::DecideIntegrityFull(lenCheck, lookup.status, digCheck, pol);
        ULogInfo("Updater: integrity: received={} content_length={} sha256={}", received, contentLength,
                 lookup.status == uig::ShaFetch::Found ? (digCheck == uig::DigestCheck::Match ? "match" : "MISMATCH")
                 : lookup.status == uig::ShaFetch::NotProvided ? "(none published)" : "(could not fetch)");
        if (!verdict.proceed)
        {
            fs::remove(zip, ec);   // 壊れた zip を次の試行の続きにしない
            R.error = verdict.reason;
            return finish(R);
        }
        if (verdict.warn) ULogWarn("Updater: {}", verdict.reason);
    }

    // 展開（時間が読めないので回る弧）
    if (c.onExtracting) c.onExtracting();
    if (!ExtractZip(zip, c.extractDir, c.pump))
    {
        R.error = "ダウンロードしたファイルの展開に失敗しました。ディスクの空き容量を確認して、もう一度お試しください。";
        fs::remove(zip, ec);
        return finish(R);
    }
    fs::remove(zip, ec);   // 展開できたので zip は要らない
    const fs::path srcDir = FindEngineDir(c.extractDir);
    if (srcDir.empty())
    {
        R.error = "ダウンロードした更新の中に DX12Engine.exe が見つかりませんでした。しばらくしてから、もう一度お試しください。";
        return finish(R);
    }
    // 手元と同じ内容のファイルは外す（上書き・退避・再検査をしない）
    R.unchanged = updatedelta::PruneUnchanged(srcDir, c.installDir);
    R.ok = true;
    R.srcDir = srcDir;
    return finish(R);
}

// 再開用の置き場（%LOCALAPPDATA%\DX12Engine\update_cache\<tag>）。ほかの版の置き場は消す。
fs::path UpdateCacheDirFor(const std::string& tag)
{
    const fs::path st = UpdateStatePath();
    if (st.empty()) return {};
    const fs::path root = st.parent_path() / "update_cache";
    std::error_code ec;
    fs::create_directories(root, ec);
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
    {
        if (it->path().filename().string() != tag) saferm::RemoveAll(it->path(), ec, root);
    }
    return root / tag;
}

// ---- 更新確認（ネットワーク）の結果。別スレッドが書き、メインスレッドが読む ----
struct Offer
{
    std::string tag;
    std::string assetUrl;
    std::string bodyMd;
    bool        retryingStuck = false;
    fs::path    installDir;
};

enum BgState : int { kIdle = 0, kRunning = 1, kNoUpdate = 2, kOfferReady = 3 };

struct BgData
{
    std::atomic<int>  state{ kIdle };
    std::mutex        mutex;
    Offer             offer;                                    // kOfferReady のとき有効
    std::deque<std::pair<bool, std::string>> notices;           // (isWarn, 文言) トーストで出す物
    bool              offerNoticeQueued = false;
};
BgData& Bg() { static auto* d = new BgData(); return *d; }
std::thread* g_worker = nullptr;            // 更新確認スレッド（Updater::Shutdown が join / detach する）
std::atomic<bool> g_workerDone{ false };
std::string g_updatedTo;                    // 前回の更新が成功し、いま新しい版で動いているなら、その版（StartBackgroundCheck が書く）

// 更新確認（ネットワークだけ。窓は出さない）。新しい版があって案内するなら true。
bool CheckForOffer(Offer& offer)
{
    std::error_code ec;

    // exe のあるディレクトリ。配布レイアウト（exe 隣に assets/）でのみ自動更新する。
    wchar_t exePathW[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exePathW, MAX_PATH);
    fs::path installDir = fs::path(exePathW).parent_path();
    if (!fs::exists(installDir / "assets", ec))
        return false;  // 開発ビルド等。何もしない。

    // 1) 最新タグを取得。api.github.com はレート制限の共有枯渇で無言で使えなくなることがあるため、
    //    まず github.com の releases/latest リダイレクトで確認する（レート制限を受けない）。
    //    それが失敗した場合のみ REST API にフォールバックする。
    ULogInfo("Updater: startup check. current={} repo={}/{}", kEngineVersion, kUpdateRepoOwner, kUpdateRepoName);
    g_netDiag.clear();
    std::string tag = FetchLatestTagViaRedirect(kUpdateRepoOwner, kUpdateRepoName);
    if (!tag.empty()) ULogInfo("Updater: latest tag (releases/latest redirect) = {}", tag);
    std::string latestJson;  // フォールバック時のみ埋まる（後段のアセット探索でも再利用する）

    if (tag.empty())
    {
        ULogInfo("Updater: redirect check failed ({}). falling back to REST API.", g_netDiag.empty() ? "no redirect/tag" : g_netDiag);
        g_netDiag.clear();
        std::wstring apiUrl = L"https://api.github.com/repos/" +
            Widen(kUpdateRepoOwner) + L"/" + Widen(kUpdateRepoName) + L"/releases/latest";
        std::vector<char> body;
        if (!HttpsFetch(apiUrl, &body, nullptr) || body.empty())
        {
            ULogInfo("Updater: no release info (offline / none / private / rate-limited). skip. detail={}", g_netDiag.empty() ? "empty body" : g_netDiag);
            return false;
        }
        latestJson.assign(body.begin(), body.end());
        tag = JsonString(latestJson, "tag_name");
        if (tag.empty())
        {
            ULogInfo("Updater: latest release has no tag_name. skip.");
            return false;
        }
    }
    if (!updatelogic::IsNewerRelease(tag, kEngineVersion))
    {
        ULogInfo("Updater: decision=no update (current={}, latest={}; not newer or unparsable).", kEngineVersion, tag);
        return false;
    }

    ULogInfo("Updater: decision=newer release available (current={}, latest={}).", kEngineVersion, tag);

    // このタグへの適用を既に一度試みたのに、まだ古い版で動いている
    // = リリース zip 内の exe が版を据え置き（公開時の版上げ忘れ等）か、上書き処理の失敗
    //   （ファイルロック等でコピーしきれなかった）の可能性がある。
    // 「毎回絶対に確認・通知してほしい」という要求のため、ここで黙ってスキップはしない。
    // 下の確認ダイアログにその旨を追記した上で、再試行するかどうかは毎回ユーザーに委ねる。
    bool retryingStuckUpdate = (ReadLastUpdateTag() == tag);
    if (retryingStuckUpdate)
    {
        ULogWarn("Updater: 更新 {} を適用済みのはずですが、実行中の版が {} のままです。"
                     "通知は継続し、再試行するかユーザーに確認します。", tag, kEngineVersion);
    }

    // ダウンロード URL を解決。まず命名規約（installer/build.ps1 が必ずこの名前で zip を作る）
    //    に沿った直リンクを試す。github.com の署名付きダウンロードなので api.github.com 不要。
    //    命名が規約から外れた古い/手動リリースでは 404 になるので、その時だけ REST API で
    //    アセット一覧を引く（latestJson が未取得ならここで初めて取得する）。
    std::wstring directUrl = L"https://github.com/" + Widen(kUpdateRepoOwner) + L"/" +
        Widen(kUpdateRepoName) + L"/releases/download/" + Widen(tag) + L"/dx12-engine-" + Widen(tag) + L".zip";
    std::string assetUrl;
    if (UrlExists(directUrl))
    {
        assetUrl = NarrowAscii(directUrl);  // タグ・パスは ASCII 前提
    }
    else
    {
        if (latestJson.empty())
        {
            std::wstring tagApiUrl = L"https://api.github.com/repos/" +
                Widen(kUpdateRepoOwner) + L"/" + Widen(kUpdateRepoName) + L"/releases/tags/" + Widen(tag);
            std::vector<char> body;
            if (HttpsFetch(tagApiUrl, &body, nullptr) && !body.empty())
                latestJson.assign(body.begin(), body.end());
        }
        assetUrl = FirstZipAssetUrl(latestJson);
    }
    if (assetUrl.empty())
    {
        ULogWarn("Updater: リリース {} に .zip がないためスキップします。", tag);
        return false;
    }

    // この版は「飛ばす」と記録済みなら、もっと新しい版が出るまで案内しない。
    if (!updatelogic::ShouldPromptUpdate(tag, ReadSkippedTag()))
    {
        ULogInfo("Updater: {} は「この版を飛ばす」で記録済みのため案内しません。", tag);
        return false;
    }

    // 2) リリース本文（Markdown）を取得して、案内の窓に出す。取れなくても案内は出す（本文なしで）。
    //    api.github.com はレート制限があるので、ここだけの任意の取得（失敗しても更新自体は続ける）。
    std::string bodyMd = BodyFromReleaseJson(latestJson);
    if (bodyMd.empty())
    {
        std::wstring tagApiUrl = L"https://api.github.com/repos/" +
            Widen(kUpdateRepoOwner) + L"/" + Widen(kUpdateRepoName) + L"/releases/tags/" + Widen(tag);
        std::vector<char> body;
        if (HttpsFetch(tagApiUrl, &body, nullptr) && !body.empty())
            bodyMd = BodyFromReleaseJson(std::string(body.begin(), body.end()));
    }

    offer.tag = tag;
    offer.assetUrl = assetUrl;
    offer.bodyMd = bodyMd;
    offer.retryingStuck = retryingStuckUpdate;
    offer.installDir = installDir;
    return true;
}

// 案内の窓 → ダウンロード → 照合 → 展開 → 退避 → 適用バッチの起動。メインスレッドで呼ぶ。
// true なら本体は即終了すること（バッチが上書き→再起動する）。
bool PresentOffer(const Offer& offer)
{
    std::error_code ec;
    const std::string& tag = offer.tag;
    const std::string& assetUrl = offer.assetUrl;
    const std::string& bodyMd = offer.bodyMd;
    const bool retryingStuckUpdate = offer.retryingStuck;
    const fs::path& installDir = offer.installDir;

    // 3) 案内（起動画面と同じ Direct2D の窓。作れなければ旧来の MessageBox に縮退）
    //    更新の案内・ダウンロード中は起動音を鳴らさない（起動音は起動の演出。待ちの間ループし続けていた）
    SplashScreen::StopSound();
    const std::wstring logoPath = (installDir / "assets" / "editor" / "icons" / "logo.png").wstring();
    updateui::UpdateWindow win;
    const bool haveUi = win.Create(logoPath);
    updateui::Choice choice = updateui::Choice::Later;
    if (haveUi)
    {
        choice = win.Prompt(kEngineVersion, StripV(tag), bodyMd, !bodyMd.empty(), retryingStuckUpdate);
    }
    else
    {
        std::wstring msg =
            L"新しいバージョン " + Widen(tag) + L" が公開されています（現在 " + Widen(kEngineVersion) + L"）。\n\n";
        if (retryingStuckUpdate)
            msg += L"※前回この更新の適用を試みましたが反映されていませんでした（ファイルが使用中で上書きに失敗した可能性があります）。\n\n";
        msg += L"今すぐダウンロードして更新しますか？\n（更新後にエンジンが自動で再起動します）";
        choice = MessageBoxW(nullptr, msg.c_str(), L"Uno Engine アップデート", MB_YESNO | MB_ICONINFORMATION | MB_TOPMOST) == IDYES
                     ? updateui::Choice::UpdateNow : updateui::Choice::Later;
    }
    if (choice == updateui::Choice::SkipVersion)
    {
        WriteSkippedTag(tag);
        ULogInfo("Updater: user skipped version {} (will ask again only for a newer version).", tag);
        win.Destroy();
        return false;
    }
    if (choice != updateui::Choice::UpdateNow)
    {
        ULogInfo("Updater: user postponed update to {}.", tag);
        win.Destroy();
        return false;
    }

    // 4) ダウンロード → 展開 → 適用。失敗は窓の中で理由を出し、「もう一度」「このまま起動」を選ばせる。
    wchar_t tmpW[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, tmpW);
    // PID 付き（同時に 2 つ起動していても、互いの一時フォルダ・バッチを消さない）
    const fs::path tmpRoot = fs::path(tmpW) / (L"dx12_update_" + std::to_wstring(GetCurrentProcessId()));

    // 失敗の通知。戻り値 true = もう一度やる。
    auto askRetry = [&](const char* detail) -> bool
    {
        ULogWarn("Updater: {}", detail);
        if (haveUi) return win.ShowError("更新できませんでした", detail) == updateui::Choice::Retry;
        MessageBoxW(nullptr, (Widen(detail) + L"\n通常起動します。").c_str(), L"Uno Engine アップデート", MB_OK | MB_ICONWARNING | MB_TOPMOST);
        return false;
    };

    for (;;)
    {
        saferm::RemoveAll(tmpRoot, ec);
        fs::create_directories(tmpRoot, ec);
        const fs::path extract = tmpRoot / "extract";
        fs::create_directories(extract, ec);

        // 取得（差分 → 全体の並列 → 1 本）。速度と残り時間は直近 3 秒の受信量から見積もる。
        updatelogic::RateTracker rate(3.0);
        LARGE_INTEGER qf, q0;
        QueryPerformanceFrequency(&qf);
        QueryPerformanceCounter(&q0);
        AcquireCtx ac;
        ac.tag = tag;
        ac.assetUrl = assetUrl;
        ac.installDir = installDir;
        ac.extractDir = extract;
        ac.cacheDir = UpdateCacheDirFor(tag);
        if (ac.cacheDir.empty()) ac.cacheDir = tmpRoot / "cache";
        ac.onProgress = [&](uint64_t done, uint64_t total)
        {
            LARGE_INTEGER q;
            QueryPerformanceCounter(&q);
            rate.Add(static_cast<double>(q.QuadPart - q0.QuadPart) / static_cast<double>(qf.QuadPart), done);
            if (haveUi) win.SetDownloading(done, total, rate.BytesPerSec(), rate.EtaSeconds(done, total));
        };
        ac.onDownloadStart = [&]
        {
            rate = updatelogic::RateTracker(3.0);
            QueryPerformanceCounter(&q0);
            if (haveUi) win.SetDownloading(0, 0, 0.0, -1.0);
        };
        ac.onNote = [&](const std::string& s) { if (haveUi) win.SetDownloadNote(s); };
        ac.onVerifying = [&] { if (haveUi) win.SetVerifying(); };
        ac.onExtracting = [&] { if (haveUi) win.SetExtracting(); };
        ac.pump = [&] { if (haveUi) win.Pump(); };
        if (haveUi) win.SetDownloading(0, 0, 0.0, -1.0);
        const AcquireResult got = AcquireNewVersion(ac);
        if (!got.ok)
        {
            if (askRetry(got.error.empty() ? "更新ファイルを取得できませんでした。もう一度お試しください。" : got.error.c_str())) continue;
            win.Destroy();
            return false;
        }
        ULogInfo("Updater: acquired via {}: network {} / zip {} in {:.1f}s", got.usedDelta ? "delta" : "full zip",
                 FormatMB(got.networkBytes), FormatMB(got.fullZipBytes), got.seconds);
        const fs::path srcDir = got.srcDir;
        std::error_code rmEc;
        saferm::RemoveAll(ac.cacheDir, rmEc);   // 取得できたので、再開用の途中のファイルは要らない
        if (haveUi) win.SetExtracting();        // 置き換えの準備（旧版の退避・計画）

        // 更新が自分で管理する場所（.update_backup / .update_manifest.txt）を新版の zip が持っていたら拒否する
        // （上書きして退避や manifest を汚す・消すことを防ぐ）。
        {
            const std::vector<std::string> forbidden = updateapply::FindForbiddenPaths(srcDir);
            if (!forbidden.empty())
            {
                ULogWarn("Updater: update contains reserved path '{}' (+{} more). refusing.", forbidden.front(), forbidden.size() - 1);
                if (askRetry("ダウンロードした更新に、更新が管理する場所（.update_backup / .update_manifest.txt）を指すファイルが含まれていたため中止しました。"
                             "公式のリリースではない可能性があります。")) continue;
                win.Destroy();
                return false;
            }
        }

        // 適用: 更新バッチを起動して本体を終了（バッチが上書き→再起動する）。
        // 適用を試みる前にタグを記録 → もし更新後も版が上がらなければ、次回起動時に
        // 上の ReadLastUpdateTag ガードが働き、案内に「前回反映されなかった」旨が付く。
        WriteLastUpdateTag(tag);
        std::string applyErr;
        if (!LaunchUpdaterBatch(srcDir, installDir, tmpRoot, tag, got.unchanged, applyErr))
        {
            const std::string msg = (applyErr.empty() ? std::string("更新を適用するプログラムを起動できませんでした。") : applyErr) +
                                    "もう一度お試しください。";
            if (askRetry(msg.c_str())) continue;
            win.Destroy();
            return false;
        }
        if (haveUi)
        {
            win.SetApplying();
            // 「適用して再起動します」を一瞬でも見せる（0.5 秒。窓は動き続ける）
            const ULONGLONG until = GetTickCount64() + 500;
            while (GetTickCount64() < until) { win.Pump(); Sleep(16); }
        }
        break;
    }

    win.Destroy();
    ULogInfo("Updater: applying update to {}. exiting for restart.", tag);
    return true;  // 呼び出し側（main）は即終了する
}
} // namespace

bool Updater::IsApplyingUpdate()
{
    const fs::path mp = ApplyingMarkerPath();
    std::error_code ec;
    if (mp.empty() || !fs::is_regular_file(mp, ec)) return false;
    std::string text;
    {
        std::ifstream f(mp, std::ios::binary);
        if (f) text.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    }
    if (updateapply::IsApplyingMarkerFresh(text, static_cast<long long>(std::time(nullptr)), 5 * 60)) return true;
    fs::remove(mp, ec);   // 5 分より古い目印は、バッチが途中で死んだ残り。消して通常どおり起動する
    return false;
}

void Updater::FlushPendingLog()
{
    std::vector<PendingLog> pending;
    {
        std::lock_guard<std::mutex> lk(LogMutex());
        pending.swap(PendingLogs());
        g_loggerReady = true;
    }
    for (const auto& e : pending)
    {
        if (e.level >= 3) Logger::Warn("{}", e.msg); else Logger::Info("{}", e.msg);
    }
}

void Updater::StartBackgroundCheck()
{
    BgData& bg = Bg();
    int expected = kIdle;
    if (!bg.state.compare_exchange_strong(expected, kRunning)) return;   // 二重起動しない

    // 前回の更新の結果（失敗して戻したなら、次回起動時に知らせる）。
    {
        const fs::path rp = UpdateResultPath();
        std::error_code ec;
        if (!rp.empty() && fs::is_regular_file(rp, ec))
        {
            std::ifstream f(rp, std::ios::binary);
            const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            f.close();
            const uig::UpdateResult r = uig::ParseUpdateResult(text);
            const std::string msg = uig::UpdateResultMessage(r);
            ULogInfo("Updater: previous update result: status={} tag={} from={} copy_exit={}", static_cast<int>(r.status), r.tag, r.fromVersion, r.copyExit);
            // 前回が rollback_failed（戻す途中でも失敗）で、まだ同じ版なら、新しい更新を始めない（壊れた上へ重ねない）。
            // 結果ファイルは残す（版が変わるまで、起動のたびに知らせる）。
            // 更新に成功して、いま新しい版で動いている（tag == 今の版）。スプラッシュの文言と起動後の通知（1 回）に使う。
            if (r.status == uig::UpdateResult::Status::Ok && !r.tag.empty() && StripV(r.tag) == kEngineVersion)
            {
                g_updatedTo = kEngineVersion;
                const std::string from = r.fromVersion.empty() ? std::string() : "v" + r.fromVersion + " から ";
                std::lock_guard<std::mutex> lk(bg.mutex);
                bg.notices.emplace_back(false, from + "v" + g_updatedTo + " に更新しました。更新内容は「ヘルプ > 更新内容を表示」から見られます。");
            }
            const bool block = uig::ShouldBlockUpdate(r, kEngineVersion);
            if (!msg.empty())
            {
                const std::string shown = block ? msg + "（このため、自動更新は行いません）" : msg;
                ULogWarn("Updater: {}", shown);
                std::lock_guard<std::mutex> lk(bg.mutex);
                bg.notices.emplace_back(true, shown);
            }
            if (block)
            {
                bg.state.store(kNoUpdate);
                return;   // 更新確認も始めない
            }
            fs::remove(rp, ec);   // 知らせたら消す（毎回出さない）
        }
    }

    // ★ネットワークは別スレッドで行う（遅い回線でエディタの起動を止めない）。状態は new して放置＝終了処理と競合しない。
    try
    {
        // join できるように保持する（Updater::Shutdown が 2 秒だけ待つ）。状態は new して放置＝終了処理と競合しない。
        g_worker = new std::thread([]
        {
            BgData& d = Bg();
            Offer offer;
            bool found = false;
            try { found = CheckForOffer(offer); }
            catch (const std::exception& e) { ULogWarn("Updater: check failed: {}", e.what()); }
            catch (...) { ULogWarn("Updater: check failed (unknown exception)"); }
            if (found && !g_stopping.load())
            {
                std::lock_guard<std::mutex> lk(d.mutex);
                d.offer = std::move(offer);
                d.state.store(kOfferReady);
            }
            else
            {
                d.state.store(kNoUpdate);
            }
            g_workerDone.store(true);
        });
    }
    catch (...)
    {
        ULogWarn("Updater: could not start the background check thread.");
        bg.state.store(kNoUpdate);
    }
}

bool Updater::PresentOfferIfReady()
{
    BgData& bg = Bg();
    if (bg.state.load() != kOfferReady) return false;
    Offer offer;
    {
        std::lock_guard<std::mutex> lk(bg.mutex);
        offer = bg.offer;
        bg.offerNoticeQueued = true;   // もうダイアログで案内するので、あとからトーストは出さない
    }
    bg.state.store(kNoUpdate);
    return PresentOffer(offer);
}

std::string Updater::JustUpdatedVersion()
{
    return g_updatedTo;
}

int Updater::RunFetchTest(const std::wstring& zipUrl, const std::wstring& installDir, const std::wstring& stageDir,
                          int connections, bool allowDelta)
{
    std::error_code ec;
    const fs::path stage(stageDir);
    saferm::RemoveAll(stage / "extract", ec, stage);
    fs::create_directories(stage, ec);
    AcquireCtx c;
    c.tag = "fetchtest";
    c.assetUrl = NarrowAscii(zipUrl);
    c.installDir = fs::path(installDir);
    c.extractDir = stage / "extract";
    c.cacheDir = stage / "cache";
    c.connections = connections > 0 ? connections : 1;
    c.allowDelta = allowDelta;
    const AcquireResult r = AcquireNewVersion(c);
    nlohmann::json j;
    j["ok"] = r.ok;
    j["usedDelta"] = r.usedDelta;
    j["error"] = r.error;
    j["deltaFallbackReason"] = r.deltaFallbackReason;
    j["networkBytes"] = r.networkBytes;
    j["fullZipBytes"] = r.fullZipBytes;
    j["seconds"] = r.seconds;
    j["connections"] = c.connections;
    j["unchangedFiles"] = r.unchanged.size();
    j["srcDir"] = updateapply::PathToUtf8(r.srcDir);
    std::ofstream f(fs::path(stageDir + L".result.json"), std::ios::binary | std::ios::trunc);
    f << j.dump(2);
    return r.ok ? 0 : 1;
}

bool Updater::OfferPending()
{
    return Bg().state.load() == kOfferReady;
}

void Updater::Shutdown()
{
    g_stopping.store(true);
    std::thread* t = g_worker;
    if (!t) return;
    g_worker = nullptr;
    const ULONGLONG until = GetTickCount64() + 2000;
    while (!g_workerDone.load() && GetTickCount64() < until) Sleep(10);
    if (g_workerDone.load()) t->join();
    else t->detach();   // 通信が長引いている。プロセスの終了は止めない
    // t は解放しない（detach したスレッドが後から触る可能性があるため。終了直前なので漏れは問題にならない）
}

bool Updater::TakeNotice(std::string& message, bool& isWarning)
{
    BgData& bg = Bg();
    std::lock_guard<std::mutex> lk(bg.mutex);
    if (bg.notices.empty() && !bg.offerNoticeQueued && bg.state.load() == kOfferReady)
    {
        bg.offerNoticeQueued = true;
        bg.notices.emplace_back(false, "新しい版 " + bg.offer.tag + " が公開されています。保存して作業が一段落すると、更新の案内を出します。");
    }
    if (bg.notices.empty()) return false;
    isWarning = bg.notices.front().first;
    message = std::move(bg.notices.front().second);
    bg.notices.pop_front();
    return true;
}

// ---------------------------------------------------------------------------
// 更新の流れの見本（--demo-update[=error]）。ネットワーク・ファイルには一切触れない。
// ---------------------------------------------------------------------------
bool Updater::RunDemo(bool fail)
{
    namespace fs = std::filesystem;
    // 見本の「次の版」= 今の版のパッチを 1 つ上げたもの。本文は今の版のリリースノートを使う
    // （本物の案内も GitHub の本文 = 同じデータから書き出した Markdown を出すので、見え方が同じになる）。
    int v[3] = {0, 0, 0};
    relnotes::ParseVersion(kEngineVersion, v);
    const std::string nextVer = std::to_string(v[0]) + "." + std::to_string(v[1]) + "." + std::to_string(v[2] + 1);
    std::string bodyMd;
    const auto& all = relnotes::All();
    if (const relnotes::Release* r = relnotes::Find(all, kEngineVersion))
        bodyMd = relnotes::ToMarkdown(*r, kEngineName);

    SplashScreen::StopSound();   // 本物と同じく、案内からは無音
    const std::wstring logoPath = Widen(PathResolver::AssetsDir() + "editor/icons/logo.png");
    updateui::UpdateWindow win;
    if (!win.Create(logoPath))
    {
        ULogWarn("Updater(demo): 更新の窓を作れませんでした。");
        return false;
    }
    ULogInfo("Updater(demo): 更新の流れの見本を表示します（実際の更新は行いません）。");

    const updateui::Choice choice = win.Prompt(kEngineVersion, nextVer, bodyMd, !bodyMd.empty(), false);
    if (choice != updateui::Choice::UpdateNow)
    {
        ULogInfo("Updater(demo): 「{}」が選ばれました。通常どおり起動します。",
                     choice == updateui::Choice::SkipVersion ? "この版を飛ばす" : "後で");
        win.Destroy();
        return false;
    }

    // 見本のダウンロード: 実際の配布 zip と同じくらいの大きさを、回線速度が少し揺れる体で約 7 秒かけて進める。
    const uint64_t total = 49397031ull;
    bool failedOnce = false;
    for (;;)
    {
        updatelogic::RateTracker rate(3.0);
        win.SetDownloading(0, 0, 0.0, -1.0);
        const ULONGLONG t0 = GetTickCount64();
        uint64_t done = 0;
        bool aborted = false;
        while (done < total)
        {
            const double t = static_cast<double>(GetTickCount64() - t0) / 1000.0;
            const double bps = 6.5e6 * (1.0 + 0.25 * std::sin(t * 2.3));   // 約 6.5 MB/s を中心に揺らす
            done = (std::min)(total, done + static_cast<uint64_t>(bps * 0.016));
            rate.Add(t, done);
            win.SetDownloading(done, total, rate.BytesPerSec(), rate.EtaSeconds(done, total));
            if (fail && !failedOnce && done > total * 6 / 10) { aborted = true; break; }
            Sleep(16);
        }
        if (aborted)
        {
            failedOnce = true;
            const updateui::Choice c = win.ShowError("更新できませんでした",
                "ダウンロードに失敗しました。ネットワークの接続を確認して、もう一度お試しください。"
                "（これは見本の失敗です。「もう一度」で続きを見られます）");
            if (c == updateui::Choice::Retry) continue;
            win.Destroy();
            return false;
        }
        break;
    }

    win.SetExtracting();
    for (ULONGLONG until = GetTickCount64() + 1600; GetTickCount64() < until; ) { win.Pump(); Sleep(16); }
    win.SetApplying();
    for (ULONGLONG until = GetTickCount64() + 1200; GetTickCount64() < until; ) { win.Pump(); Sleep(16); }
    win.Destroy();
    ULogInfo("Updater(demo): 見本の更新が終わりました（ファイルは変えていません）。");
    return true;
}
} // namespace dx12e
