#include "core/SplashScreen.h"

#include <Windows.h>
#include <ShlObj.h>
#include <dwmapi.h>
#include <algorithm>
// gdiplus ヘッダは min/max マクロ前提で書かれており、NOMINMAX 環境ではそのままだと
// コンパイルできない。std::min/max を Gdiplus 名前空間へ引き込むのが定石の回避策。
namespace Gdiplus { using std::min; using std::max; }
#include <objidl.h>     // gdiplus が必要とする IStream 等
#include <gdiplus.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/DpiScale.h"
#include "core/Logger.h"
#include "core/SplashAudio.h"
#include "core/SplashCommon.h"
#include "core/SplashInfoText.h"
#include "core/SplashControl.h"
#include "core/SplashDiag.h"
#include "core/GameSplashGate.h"
#include "core/SplashDirector.h"
#include "core/SplashGame.h"
#include "core/SplashGaugeRenderer.h"
#include "core/SplashHandoff.h"
#include "core/SplashMaterialLayer.h"
#include "core/SplashPresenter.h"
#include "core/SplashProgress.h"
#include "core/SplashRenderer.h"
#include "core/SplashSequencer.h"
#include "core/SplashTitleBlock.h"
#include "core/Version.h"

#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "dwmapi.lib")

namespace dx12e
{
namespace
{
namespace sp = splash;

// --splash-selftest 用の表題欄の写し（SetTestNoShow(true) のときだけ置く）
// 窓の作り直し（DComp → ULW の縮退）の間は WM_DESTROY で終了させない
std::atomic<bool> gRecreatingWindow{false};

bool EnvOn(const wchar_t* name)
{
    wchar_t v[8] = {};
    const DWORD n = GetEnvironmentVariableW(name, v, 8);
    return n > 0 && v[0] != L'0';
}

std::mutex gTitleBlockMu;
sp::TitleBlockSnapshot gTitleBlock;

// ---------------------------------------------------------------- 窓をまたぐ引き継ぎ（W2 BD-B5）
// 目標: メインスレッドが SetHandoffTarget で書き、起動画面のスレッドが読む（seqlock。ロックなし）。
sp::handoff::TargetCell& TargetCellRef()
{
    static sp::handoff::TargetCell cell;
    return cell;
}
std::atomic<int> gHandoffPhase{0};            // PollHandoff().phase
std::atomic<double> gHandoffOverlapQpcSec{0.0};
std::mutex gHandoffStatsMu;
sp::handoff::HandoffStats gHandoffStats;
void ResetHandoffState()
{
    gHandoffPhase.store(0);
    gHandoffOverlapQpcSec.store(0.0);
    std::lock_guard<std::mutex> lk(gHandoffStatsMu);
    gHandoffStats = sp::handoff::HandoffStats{};
}

// 飛行窓（UnoSplashFlight）。フォーカスもクリックも奪わない（WS_EX_TRANSPARENT | WS_EX_NOACTIVATE。ヒットテストも透過）。
LRESULT CALLBACK FlightProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_NCHITTEST: return HTTRANSPARENT;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_ERASEBKGND: return 1;
    case WM_CLOSE: DestroyWindow(hwnd); return 0;
    default: return DefWindowProcW(hwnd, msg, wp, lp);   // WM_DESTROY で PostQuitMessage しない（起動画面の窓のメッセージループを止めない）
    }
}

// ---------------------------------------------------------------- スレッド間の共有状態

struct G
{
    std::mutex mu;                            // 文字列群・tracker・finishCb を保護
    std::wstring title, version, logoPath, soundDir, projectName, sceneName, status;
    std::wstring statusPrefix;                // 更新直後の起動で、工程の下の小さい行に出す文言（SetStatusPrefix）
    bool projectMode = false;
    bool playSound = false;                   // この表示で起動音を鳴らす
    splash::SoundGate soundGate;              // 鳴らさない条件（Calibrate。デバイスを開く前に見る）
    bool isNew = false;
    std::vector<std::wstring> recents;
    sp::ProgressTracker tracker;
    bool manualStep = false;
    int manualIdx = 0, manualTotal = 0;
    std::function<void()> finishCb;
    std::atomic<bool> hasCb{false};           // finishCb が保留中（Pump がロックを避けるための印）

    HANDLE thread = nullptr;
    HANDLE readyEv = nullptr;
    HANDLE quitEv = nullptr;                  // 終了要求（Close）。合成クロックの待ちへ渡して、終了で 100ms 待たせない（W2 BD-B3）
    std::atomic<HWND> hwnd{nullptr};
    std::atomic<double> lastSteadyMaxMs{0.0};  // 30 フレーム目以降の 1 フレーム（描画 + 表示）の最大
    std::atomic<bool> done{true};             // スレッドが終わった（or 未開始）
    std::atomic<bool> suppressed{false};
    std::atomic<bool> soundOn{true};
    std::atomic<bool> soundStopped{false};    // StopSound 済み（この表示ではもう鳴らさない）
    std::atomic<bool> expectProject{false};
    std::atomic<bool> skipReq{false};         // スキップ要求（クリック / Skip()）。Graphite Gauge だけが見る
    std::atomic<int> curStage{-1};            // 直近に入った splash::Stage（Graphite Gauge の工程表示用）
    // 配布ゲーム（W2-GR1。ShowGameStartup）。gameMode のとき: 音なし・エディタの履歴/前回の時間/設定ファイルを読み書きしない・題名はゲームのもの
    std::atomic<bool> gameMode{false};
    std::atomic<bool> tipShown{false};   // Director が Tips を出した（配布ゲームでは出てはならない。検査用）
    bool gameHasAccent = false;
    std::uint32_t gameAccentRgb = 0;
    std::atomic<double> firstFrameProcessMs{-1.0};   // 1 枚目を載せた時刻（プロセスの生成から）
    std::atomic<double> showCalledProcessMs{-1.0};
    std::atomic<bool> wantMain{false};
    std::atomic<double> finishAt{-1.0};
    std::atomic<double> mainShownAt{-1.0};
    LARGE_INTEGER t0{}, freq{};
    double predictedFinishSec = 3.0;

    // 検証用（--splash-selftest）: 窓を【出さずに】スレッド・描画・ULW・終了の流れを通す。
    std::atomic<bool> testNoShow{false};
    std::atomic<uint64_t> frames{0};
    std::atomic<double> renderMsSum{0.0}, renderMsMax{0.0};
    std::atomic<bool> usedD2d{false}, usedWarp{false};
    double lifetimeSec = 0.0;
    double threadCpuSec = 0.0, cpuAt30 = 0.0, tAt30 = 0.0;   // スプラッシュのスレッド自身の CPU 時間（検証用）
};

G& S()
{
    static G* g = new G();                    // 意図的にリーク（プロセス終了時のスレッド競合を避ける）
    return *g;
}

// このスレッドの CPU 時間（カーネル + ユーザー、秒）。
double ThreadCpuSec()
{
    FILETIME c, e, k, u;
    if (!GetThreadTimes(GetCurrentThread(), &c, &e, &k, &u)) return 0.0;
    auto v = [](FILETIME f) { return static_cast<double>((static_cast<unsigned long long>(f.dwHighDateTime) << 32) | f.dwLowDateTime) * 1e-7; };
    return v(k) + v(u);
}

double Now()
{
    G& g = S();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return static_cast<double>(c.QuadPart - g.t0.QuadPart) / static_cast<double>(g.freq.QuadPart);
}

// プロセスの生成からの経過 ms（起動画面が「起動から何 ms で出たか」の計測用。W2-GR1）。取れなければ負。
double ProcessAgeMs()
{
    FILETIME c, e, k, u;
    if (!GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u)) return -1.0;
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    auto v = [](FILETIME f) { return static_cast<double>((static_cast<unsigned long long>(f.dwHighDateTime) << 32) | f.dwLowDateTime); };
    const double d = (v(now) - v(c)) * 1e-4;   // 100ns → ms
    return d < 0.0 ? 0.0 : d;
}

// ---------------------------------------------------------------- startup.json（前回までの起動所要時間の EMA）

std::filesystem::path StartupJsonPath()
{
    PWSTR known = nullptr;
    std::filesystem::path p;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &known)) && known)
        p = std::filesystem::path(known) / L"UnoEngine" / L"startup.json";
    if (known) CoTaskMemFree(known);
    return p;
}

// 読めなければ（無い/壊れている）0 を返す＝「履歴なし」。予測には ClampStartupMs を通す。
double ReadStartupMsRaw()
{
    const auto p = StartupJsonPath();
    if (p.empty()) return 0.0;
    std::ifstream f(p, std::ios::binary);
    if (!f) return 0.0;
    const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (text.find("\"startupMs\"") == std::string::npos) return 0.0;
    return sp::ParseStartupJson(text);
}

void SaveStartupMs(double measuredMs)
{
    const auto p = StartupJsonPath();
    if (p.empty()) return;
    std::error_code ec;
    std::filesystem::create_directories(p.parent_path(), ec);
    const double next = sp::UpdateStartupEma(ReadStartupMsRaw(), measuredMs);
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    if (f) f << sp::FormatStartupJson(next);
}

// 設定 startupSoundMode（既定 off = 鳴らさない）。エディタ全体（プロジェクトに依らない）の設定なので、既存のグローバルな
// エディタ状態 %APPDATA%\DX12Engine\editor_state.json（ProjectManager が lastOpenedScene を持つ JSON。
// 読み書きは「既存を読んでマージ」）に camelCase のキーで持つ。プロジェクトごとの settings.json は
// プロジェクトを開く前（=スプラッシュの時点）には無いので使えない。
std::filesystem::path EditorStatePath()
{
    wchar_t appData[MAX_PATH] = {};
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, 0, appData))) return {};
    return std::filesystem::path(appData) / L"DX12Engine" / L"editor_state.json";
}

// 保存された起動音のモード。startupSoundMode（"full"|"always"|"off"）と古いキー startupSound（bool）の両方を読んで決める
// （規則は sp::ResolveStartupSoundMode。既定は Off。キーが無い・壊れている・読めない・startupSound だけの古い設定ファイルも Off。
//  "full" / "always" を明示したときだけ鳴る）。
sp::StartupSoundMode ReadStartupSoundMode()
{
    const auto p = EditorStatePath();
    if (p.empty()) return sp::StartupSoundMode::Off;
    std::ifstream f(p);
    if (!f) return sp::StartupSoundMode::Off;
    const nlohmann::json j = nlohmann::json::parse(f, nullptr, false);
    if (!j.is_object()) return sp::StartupSoundMode::Off;
    std::string name;
    const char* namePtr = nullptr;
    if (j.contains("startupSoundMode") && j["startupSoundMode"].is_string())
    {
        name = j["startupSoundMode"].get<std::string>();
        namePtr = name.c_str();
    }
    const int legacy = (j.contains("startupSound") && j["startupSound"].is_boolean()) ? (j["startupSound"].get<bool>() ? 1 : 0) : -1;
    return sp::ResolveStartupSoundMode(namePtr, legacy);
}

// 読んでマージして書く（lastOpenedScene など他のキーは消さない）。startupSoundMode と startupSound の両方を書く
// （古いビルドで開いても startupSound で動く）。
void WriteStartupSoundMode(sp::StartupSoundMode m)
{
    const auto p = EditorStatePath();
    if (p.empty()) return;
    std::error_code ec;
    std::filesystem::create_directories(p.parent_path(), ec);
    nlohmann::json j = nlohmann::json::object();
    {
        std::ifstream f(p);
        if (f)
        {
            nlohmann::json cur = nlohmann::json::parse(f, nullptr, false);
            if (cur.is_object()) j = std::move(cur);     // 既存のキー（lastOpenedScene 等）を保つ
        }
    }
    j["startupSoundMode"] = sp::StartupSoundModeName(m);
    j["startupSound"] = m != sp::StartupSoundMode::Off;
    std::ofstream o(p, std::ios::trunc);
    if (o) o << j.dump(2);
}

// 起動画面の絵の質（W2 BD-B8）。設定 splashStyle（"rich"|"standard"。無ければ Rich = オーナーの決定）を editor_state.json から読む。
// 実効の値は --splash-style > 環境変数 UNO_SPLASH_STYLE > この設定 > Rich（sp::ResolveSplashStyle）。
bool ReadSavedSplashStyle(sp::SplashStyle& out)
{
    const auto p = EditorStatePath();
    if (p.empty()) return false;
    std::ifstream f(p);
    if (!f) return false;
    const nlohmann::json j = nlohmann::json::parse(f, nullptr, false);
    if (!j.is_object() || !j.contains("splashStyle") || !j["splashStyle"].is_string()) return false;
    return sp::material::ParseStyleName(j["splashStyle"].get<std::string>().c_str(), out);
}
void WriteSavedSplashStyle(sp::SplashStyle s)
{
    const auto p = EditorStatePath();
    if (p.empty()) return;
    std::error_code ec;
    std::filesystem::create_directories(p.parent_path(), ec);
    nlohmann::json j = nlohmann::json::object();
    {
        std::ifstream f(p);
        if (f)
        {
            nlohmann::json cur = nlohmann::json::parse(f, nullptr, false);
            if (cur.is_object()) j = std::move(cur);     // 他のキーを保つ
        }
    }
    j["splashStyle"] = sp::material::StyleName(s);
    std::ofstream o(p, std::ios::trunc);
    if (o) o << j.dump(2);
}
sp::SplashStyle EffectiveSplashStyle()
{
    sp::SplashStyle saved = sp::SplashStyle::Rich;
    const bool have = ReadSavedSplashStyle(saved);
    return sp::ResolveSplashStyle(have, saved);
}
bool StyleIsRich() { return EffectiveSplashStyle() == sp::SplashStyle::Rich; }

// ---------------------------------------------------------------- 縮退用の GDI+ 描画（D2D が使えないときだけ）

constexpr COLORREF kLBg     = RGB(0x0e, 0x0e, 0x10);
constexpr COLORREF kLBorder = RGB(0x2a, 0x2a, 0x2f);
constexpr COLORREF kLTitle  = RGB(0xd6, 0xd6, 0xdb);
constexpr COLORREF kLSub    = RGB(0x9c, 0x9c, 0xa6);
constexpr COLORREF kLTrack  = RGB(0x1f, 0x1f, 0x23);
constexpr COLORREF kLAccent = RGB(0x2f, 0x8c, 0xff);

void PaintLegacy(HDC mem, int w, int h, float scale, const sp::SplashFrame& f, const sp::SplashContent& c, Gdiplus::Bitmap* logo)
{
    auto Sc = [&](int v) { return static_cast<int>(v * scale + 0.5f); };
    RECT rc{ 0, 0, w, h };
    HBRUSH bg = CreateSolidBrush(kLBg);
    FillRect(mem, &rc, bg);
    DeleteObject(bg);
    HPEN pen = CreatePen(PS_SOLID, std::max(1, Sc(1)), kLBorder);
    HGDIOBJ op = SelectObject(mem, pen), ob = SelectObject(mem, GetStockObject(NULL_BRUSH));
    RoundRect(mem, 0, 0, w, h, Sc(28), Sc(28));
    SelectObject(mem, op); SelectObject(mem, ob); DeleteObject(pen);

    const int logoSize = Sc(96), logoX = Sc(40), logoY = Sc(64);
    bool hasLogo = false;
    if (logo && logo->GetLastStatus() == Gdiplus::Ok)
    {
        Gdiplus::Graphics g(mem);
        g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
        g.DrawImage(logo, logoX, logoY, logoSize, logoSize);
        hasLogo = true;
    }
    SetBkMode(mem, TRANSPARENT);
    auto font = [&](int px, int weight) {
        return CreateFontW(-Sc(px), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                           CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Yu Gothic UI");
    };
    HFONT ft = font(40, FW_SEMIBOLD);
    HGDIOBJ of = SelectObject(mem, ft);
    SetTextColor(mem, kLTitle);
    RECT tr{ hasLogo ? logoX + logoSize + Sc(28) : Sc(40), Sc(70), w - Sc(24), Sc(130) };
    DrawTextW(mem, c.title.c_str(), -1, &tr, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_END_ELLIPSIS);
    SelectObject(mem, of); DeleteObject(ft);

    HFONT fs = font(14, FW_NORMAL);
    of = SelectObject(mem, fs);
    SetTextColor(mem, kLSub);
    std::wstring st = c.stepCur;
    if (f.percent > 0) st += L"   " + std::to_wstring(f.percent) + L"%";
    RECT sr{ Sc(40), h - Sc(70), w - Sc(140), h - Sc(44) };
    DrawTextW(mem, st.c_str(), -1, &sr, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_END_ELLIPSIS);
    RECT vr{ w - Sc(140), h - Sc(70), w - Sc(40), h - Sc(44) };
    DrawTextW(mem, c.version.c_str(), -1, &vr, DT_RIGHT | DT_TOP | DT_SINGLELINE);
    SelectObject(mem, of); DeleteObject(fs);

    const int bx0 = Sc(40), bx1 = w - Sc(40), by0 = h - Sc(36), by1 = h - Sc(30);
    HBRUSH track = CreateSolidBrush(kLTrack);
    RECT trr{ bx0, by0, bx1, by1 };
    FillRect(mem, &trr, track); DeleteObject(track);
    RECT fill{ bx0, by0, bx0 + static_cast<int>((bx1 - bx0) * std::min(1.0, std::max(0.0, f.progress))), by1 };
    if (fill.right > fill.left)
    {
        HBRUSH acc = CreateSolidBrush(kLAccent);
        FillRect(mem, &fill, acc); DeleteObject(acc);
    }
}

// ---------------------------------------------------------------- 窓スレッド

LRESULT CALLBACK SplashProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;       // クリックしても前面を奪わない
    case WM_LBUTTONDOWN: case WM_KEYDOWN: S().skipReq.store(true); return 0;   // スキップ（Graphite Gauge。ロック以降は窓が入力を通すので届かない）
    case WM_CLOSE: DestroyWindow(hwnd); return 0;
    case WM_DESTROY: if (!gRecreatingWindow.load()) PostQuitMessage(0); return 0;
    case WM_ERASEBKGND: return 1;
    default: return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

DWORD WINAPI SplashThread(LPVOID)
{
    G& g = S();
    const bool projectMode = g.projectMode;
    float scale = sp::EffectiveDpiScale();   // Gauge は窓を出すモニターの倍率に差し替える
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);   // PSO のコンパイルが全コアを使うあいだも絵を止めない
    sp::ResetPresenterStats();

    WNDCLASSEXW wc{};
    wc.cbSize        = sizeof(wc);
    wc.lpfnWndProc   = SplashProc;
    wc.hInstance     = GetModuleHandleW(nullptr);
    wc.hCursor       = LoadCursorW(nullptr, IDC_APPSTARTING);
    wc.lpszClassName = L"UnoSplashWnd";
    RegisterClassExW(&wc);   // 二重登録は失敗するだけで無害

    // ---- 窓を先に作って、メインスレッドを待たせない（描画器の立ち上げ D3D11/D2D は 100 ms 前後かかる）。
    //      窓の大きさは描画器の物理 px と同じ式（論理寸法 × 表示倍率）。窓は 1 枚目を載せるまで表示しない。
    int winW = static_cast<int>(std::lround(sp::kWindowW * scale));
    int winH = static_cast<int>(std::lround(sp::kWindowH * scale));
    const int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    int posX = (sw - winW) / 2, posY = (sh - winH) / 2;

    // Graphite Gauge（既定）。UNO_SPLASH_FORCE_GDI のときは縮退経路（classic の GDI+）を通すので使わない。
    bool gauge = sp::UseGaugeStyle() && GetEnvironmentVariableW(L"UNO_SPLASH_FORCE_GDI", nullptr, 0) == 0;
    sp::GaugeLayout gLayout;
    RECT work{ 0, 0, sw, sh };
    if (gauge)
    {
        // マウスカーソルのあるモニターの作業領域の中央（カーソルは読むだけ。動かさない）
        POINT cur{};
        GetCursorPos(&cur);
        MONITORINFO mi{ sizeof(mi) };
        const HMONITOR mon = MonitorFromPoint(cur, MONITOR_DEFAULTTOPRIMARY);
        if (GetMonitorInfoW(mon, &mi)) work = mi.rcWork;
        scale = sp::MonitorDpiScale(mon);   // 段階 L/M/S と窓の物理サイズは、そのモニターの倍率で決める（混在 DPI）
        gLayout = sp::PickGaugeLayout((work.right - work.left) / scale, (work.bottom - work.top) / scale);
        if (sp::UiV2Requested()) sp::ApplyGaugeV2Geo(gLayout.geo);   // UI v2: 文字盤の位置（引き継ぎの出発点も同じ値）
        sp::GaugeWindowPixels(gLayout, scale, winW, winH);
        posX = work.left + ((work.right - work.left) - winW) / 2;
        posY = work.top + ((work.bottom - work.top) - winH) / 2;
    }

    // WS_POPUP=枠なし / WS_EX_TOOLWINDOW=タスクバー非表示。
    //   Graphite Gauge は WS_EX_NOREDIRECTIONBITMAP（DirectComposition。後から切り替えられないので作るときに決める）、
    //   classic と GDI+ の縮退は WS_EX_LAYERED（per-pixel alpha の ULW）。
    // TOPMOST にはしない（アップデータの MessageBox 等を隠さないため。最前面へ上げるのはメイン窓を出す直前だけ）。
    sp::PresenterKind wantKind = sp::PickPresenter(gauge, EnvOn(L"UNO_SPLASH_NO_DCOMP"), GetEnvironmentVariableW(L"UNO_SPLASH_FORCE_GDI", nullptr, 0) > 0);
    auto makeWindow = [&](bool noRedirect) -> HWND {
        const DWORD ex = noRedirect ? (WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW) : (WS_EX_LAYERED | WS_EX_TOOLWINDOW);
        HWND h = CreateWindowExW(ex, L"UnoSplashWnd", L"", WS_POPUP, posX, posY, winW, winH, nullptr, nullptr, wc.hInstance, nullptr);
        if (h && gauge)
        {
            // 四角い窓（Win11 が角を丸めない）。地は不透明
            const DWORD pref = 1;   // DWMWCP_DONOTROUND
            DwmSetWindowAttribute(h, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &pref, sizeof(pref));
        }
        return h;
    };
    HWND hwnd = makeWindow(sp::WindowNeedsNoRedirectionBitmap(wantKind));
    g.hwnd.store(hwnd);
    if (g.readyEv) SetEvent(g.readyEv);                // ウィンドウ生成完了（メインスレッドを待たせない）
    if (!hwnd)
    {
        SplashDiag("スプラッシュ窓を作れませんでした");
        g.done.store(true);
        return 0;
    }

    // ---- 描画器。失敗 = GDI+ の簡易描画へ縮退（窓はカードの大きさに直す）
    std::unique_ptr<sp::GaugeSurface> gsurf;
    if (gauge)
    {
        gsurf = std::make_unique<sp::GaugeSurface>();
        if (!gsurf->Init(scale, gLayout))
        {
            SplashDiag("Graphite Gauge の描画面の初期化に失敗（従来のカードへ切り替え）: " + gsurf->LastError());
            gsurf.reset();
            gauge = false;
            scale = sp::EffectiveDpiScale();   // 従来のカードはプライマリ中央・システム倍率
            if (sp::WindowNeedsNoRedirectionBitmap(wantKind))
            {
                // DComp 用に作った窓は、ULW 用の窓へ作り直す（同じ窓で切り替えない）
                gRecreatingWindow.store(true);
                DestroyWindow(hwnd);
                gRecreatingWindow.store(false);
                hwnd = makeWindow(false);
                g.hwnd.store(hwnd);
                wantKind = sp::PresenterKind::Ulw;
                if (!hwnd) { SplashDiag("スプラッシュ窓を作り直せませんでした"); g.done.store(true); return 0; }
            }
            // 窓を従来のカードの大きさ・位置へ戻す
            winW = static_cast<int>(std::lround(sp::kWindowW * scale));
            winH = static_cast<int>(std::lround(sp::kWindowH * scale));
            SetWindowPos(hwnd, nullptr, (sw - winW) / 2, (sh - winH) / 2, winW, winH, SWP_NOZORDER | SWP_NOACTIVATE);
        }
    }
    auto renderer = std::make_unique<sp::SplashRenderer>();
    // UNO_SPLASH_FORCE_GDI=1: D2D の初期化に失敗したことにして、縮退経路（GDI+）を通す（検証用。--splash-selftest と併用）。
    const bool forceGdi = GetEnvironmentVariableW(L"UNO_SPLASH_FORCE_GDI", nullptr, 0) > 0;
    bool d2d = gauge ? true : (!forceGdi && renderer->Init(scale, g.logoPath));
    if (forceGdi) SplashDiag("UNO_SPLASH_FORCE_GDI: 縮退経路（GDI+）を強制します");
    else if (!d2d) SplashDiag("D2D 描画器の初期化に失敗（GDI+ の簡易描画へ縮退）: " + renderer->LastError());
    else if (gauge ? gsurf->UsedWarp() : renderer->UsedWarp()) SplashDiag("D3D11 はソフトウェア（WARP）で動作");
    g.usedD2d.store(d2d);
    g.usedWarp.store(d2d && (gauge ? gsurf->UsedWarp() : renderer->UsedWarp()));
    const double lifeT0 = Now();

    ULONG_PTR gdipToken = 0;
    std::unique_ptr<Gdiplus::Bitmap> legacyLogo;
    if (!d2d)
    {
        winW = static_cast<int>(std::lround(sp::kCardW * scale));
        winH = static_cast<int>(std::lround(sp::kCardH * scale));
        SetWindowPos(hwnd, nullptr, (sw - winW) / 2, (sh - winH) / 2, winW, winH, SWP_NOZORDER | SWP_NOACTIVATE);
        HRGN rgn = CreateRoundRectRgn(0, 0, winW + 1, winH + 1, static_cast<int>(28 * scale), static_cast<int>(28 * scale));
        SetWindowRgn(hwnd, rgn, FALSE);                // 所有権は OS へ移る
        Gdiplus::GdiplusStartupInput in;
        if (Gdiplus::GdiplusStartup(&gdipToken, &in, nullptr) == Gdiplus::Ok && !g.logoPath.empty())
        {
            legacyLogo = std::make_unique<Gdiplus::Bitmap>(g.logoPath.c_str());
            if (legacyLogo->GetLastStatus() != Gdiplus::Ok) legacyLogo.reset();
        }
    }
    if (gauge) { winW = gsurf->Width(); winH = gsurf->Height(); }

    // ---- 表示器。DComp（Graphite Gauge）→ ULW → GDI+。DComp の初期化に失敗したら、窓を WS_EX_LAYERED で作り直してから ULW へ
    std::unique_ptr<sp::IPresenter> presenter;
    sp::UlwPresenter* ulw = nullptr;
    sp::CostCaps caps;
    const bool richStyle = StyleIsRich();   // --splash-style > UNO_SPLASH_STYLE > 設定 splashStyle > rich
    if (gauge)
    {
        caps = sp::CapsFor(gsurf->UsedWarp(), GetSystemMetrics(SM_REMOTESESSION) != 0);
        gsurf->SetTrailLimit(caps.trailLines);
        gsurf->SetRich(richStyle);
        sp::PublishStyle(richStyle ? "rich" : "standard");
        if (caps.maxHz > 0.0) SplashDiag("WARP / リモートセッション: 60Hz 上限・残像 3 本");
    }
    if (gauge && wantKind == sp::PresenterKind::DComp)
    {
        std::string why;
        const sp::MonitorInfoEx mon = sp::QueryMonitorInfoEx(MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY));
        sp::PublishMonitor(mon.sdrWhiteNits);
        // HDR は、窓のあるモニタが G2084 のときだけ（BA-13 のリッチのときだけ。標準は常に 8bit）。UNO_SPLASH_FORCE_HDR は検証用（SDR のモニタでも FP16 の経路を通す）
        const bool hdr = EnvOn(L"UNO_SPLASH_FORCE_HDR") || sp::ShouldUseHdr(mon.colorSpace, richStyle, EnvOn(L"UNO_SPLASH_NO_HDR"));
        const float white = sp::SdrWhiteScale(mon.sdrWhiteNits);
        bool bound = gsurf->BindSwapChain(hdr, white, static_cast<float>(sp::material::HdrSpecularPeakScRgb(mon.maxLuminance, white)));
        if (!bound && hdr) bound = gsurf->BindSwapChain(false, 1.0f);
        if (bound)
        {
            presenter = sp::CreateDCompPresenter(hwnd, *gsurf, sp::DCompOptions{}, why);
            if (presenter && EnvOn(L"UNO_SPLASH_FAIL_DCOMP")) { presenter.reset(); why = "UNO_SPLASH_FAIL_DCOMP（検証用: 窓の作り直しと ULW への縮退を通す）"; }
            if (!presenter)
            {
                // スワップチェーンのモードは戻せないので、描画面を作り直す
                gsurf = std::make_unique<sp::GaugeSurface>();
                if (!gsurf->Init(scale, gLayout))
                {
                    SplashDiag("描画面の再初期化に失敗: " + gsurf->LastError());
                    gsurf.reset();
                    DestroyWindow(hwnd);
                    g.hwnd.store(nullptr);
                    g.done.store(true);
                    return 0;
                }
                gsurf->SetTrailLimit(caps.trailLines);
                gsurf->SetRich(richStyle);
            }
        }
        else why = gsurf->LastError();
        if (!presenter)
        {
            SplashDiag("DirectComposition の初期化に失敗（窓を作り直して ULW へ縮退）: " + why);
            gRecreatingWindow.store(true);
            DestroyWindow(hwnd);
            gRecreatingWindow.store(false);
            hwnd = makeWindow(false);
            g.hwnd.store(hwnd);
            wantKind = sp::PresenterKind::Ulw;
            if (!hwnd) { SplashDiag("スプラッシュ窓を作り直せませんでした"); gsurf.reset(); g.done.store(true); return 0; }
        }
    }
    if (!presenter)
    {
        auto u = sp::UlwPresenter::Create(hwnd, winW, winH, gauge ? gsurf.get() : nullptr, d2d);
        ulw = u.get();
        presenter = std::move(u);
    }
    sp::PublishPresenterChoice(presenter && presenter->Kind() == sp::PresenterKind::DComp ? sp::PresenterKind::DComp
                                                                                           : (d2d ? sp::PresenterKind::Ulw : sp::PresenterKind::Gdi),
                               caps.maxHz, caps.trailLines);
    if (!presenter)
    {
        SplashDiag("スプラッシュの描画面（DIB）を作れませんでした");
        DestroyWindow(hwnd);
        g.hwnd.store(nullptr);
        renderer.reset();
        if (gdipToken) { legacyLogo.reset(); Gdiplus::GdiplusShutdown(gdipToken); }
        g.done.store(true);
        return 0;
    }

    // ---- 演出監督
    sp::DirectorConfig cfg;
    cfg.projectMode = projectMode;
    cfg.tipSeed = static_cast<uint32_t>(GetTickCount64() ^ (GetCurrentProcessId() * 2654435761u));
    // 配布ゲームにはエディタの操作 Tips（Ctrl+K など）を出さない。縮退の classic カードでも Tips 欄は空のまま（W2-GR1）
    if (!g.gameMode.load()) cfg.tips = sp::TipsWide();
    cfg.base.title = g.title;
    cfg.base.version = g.version;
    cfg.base.buildInfo = sp::BuildInfoText();
    cfg.base.recents = g.recents;
    cfg.base.projectName = g.projectName;
    cfg.base.sceneName = g.sceneName;
    cfg.readyLabel = L"プロジェクトを開きます";
    if (g.gameMode.load()) cfg.readyLabel = L"準備が整いました";   // ゲームは中立の 1 文だけ（エディタ向けの「今日もよい作品を…」を使わない）
    else if (!projectMode) cfg.readyLabels = sp::DefaultReadyLabels();
    sp::Director director(cfg);

    // ---- 起動音（起動のみ。失敗は黙って続行）
    bool soundStarted = false, hitFired = false;
    double hitAt = 0.0;    // ready 開始からの秒
    auto startSound = [&]() {
        if (gauge) return;   // Graphite Gauge の起動音（Calibrate）は BD5 で音を主時計にして鳴らす。ここの旧音は鳴らさない
        if (!g.playSound || g.soundStopped.load()) return;
        const double raw = ReadStartupMsRaw();
        const double predicted = sp::ClampStartupMs(raw > 0.0 ? raw : sp::kStartupDefaultMs) / 1000.0;
        g.predictedFinishSec = predicted;
        const sp::TimingParams tp;
        soundStarted = SplashSound::Start(g.soundDir, predicted, tp.PopAfterReady());
        if (soundStarted) hitAt = SplashSound::TriggerOffsetSec();
    };

    // ---- フレームループ（60fps 固定 = 自前の高精度タイマ）
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!timer) timer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
    const double frameSec = 1.0 / 60.0;
    double nextDeadline = Now();
    bool shown = false;
    int  failCount = 0;
    // 1 枚目を載せた時刻（プロセスの生成から）を残す。配布ゲームの「起動から 0.5 秒未満で出る」の計測と診断ログ（W2-GR1）
    auto noteFirstFrame = [&]() {
        const double age = ProcessAgeMs();
        g.firstFrameProcessMs.store(age);
        char buf[96];
        std::snprintf(buf, sizeof(buf), "first frame @ %.0f ms（プロセス開始から）", age);
        SplashDiag(buf);
    };

    auto recordStats = [&](double r0) {
        const double ms = (Now() - r0) * 1000.0;
        if (g.frames.fetch_add(1) + 1 == 30) { g.cpuAt30 = ThreadCpuSec(); g.tAt30 = Now(); }   // 初期化（D3D/D2D の立ち上げ）を除いた定常の CPU を測るための基準
        double cur = g.renderMsSum.load();
        while (!g.renderMsSum.compare_exchange_weak(cur, cur + ms)) {}
        if (ms > g.renderMsMax.load()) g.renderMsMax.store(ms);
        if (g.frames.load() > 30 && ms > g.lastSteadyMaxMs.load()) g.lastSteadyMaxMs.store(ms);
    };

    // ---- Graphite Gauge の 1 フレーム
    sp::SplashInfo ginfo;
    sp::GaugeFastDriver gdrv;
    const bool gReduce = gauge && sp::ReduceMotionRequested();
    double gStart = -1.0;
    sp::TimelineClock gClock;               // 絵の時計。音が動いていれば音の時計（音が主）、無い・止まったときは QPC
    bool gAudioExpected = false;            // 起動音を始める（デバイスを開きに行く）予定
    bool gAudioStarted = false;
    double gAudioStartWall = -1.0;          // Start を呼んだ時刻（デバイスを開くのに掛かった時間の診断用）
    bool gAudioOpenLogged = false;
    auto startGaugeSound = [&]() {
        if (!gauge || gAudioStarted) return;
        if (!gAudioExpected) { gAudioStarted = true; return; }
        if (g.soundStopped.load()) { gAudioExpected = false; return; }      // Start が abortReq を戻す前に StopSound が来ていたら鳴らさない
        gAudioStarted = true;
        gAudioExpected = CalibrateSound::Start(g.soundGate, gReduce);
        if (g.soundStopped.load()) CalibrateSound::Abort();                // Start の最中に来た StopSound は Start に消されないよう再度伝える
        gAudioStartWall = CalibrateSound::QpcMs();
    };
    bool gThrough = false;
    bool gMainLocked = false;   // 完了要求を観測し、かつロックの絵に達した（本体を出す・窓を入力透過にする条件）
    int gLastStep = -1;
    double gStepEnter = 0.0;

    // ---- 窓をまたぐ引き継ぎ（W2 BD-B5）。純ロジックは SplashHandoff.h の Driver。ここは窓・スワップチェーン・音・統計へつなぐだけ
    sp::handoff::Driver hdrv(gReduce);
    struct FlightWin
    {
        HWND hwnd = nullptr;
        sp::handoff::IRect rect;
        bool live = false, shown = false, failed = false;
    } fl;
    double hAnchorMs = -1.0, hFinishSeenMs = -1.0;     // 引き継ぎの時計の原点（ロックの絵の時刻。スキップ後の遅い完了要求はその時刻）
    bool hStartValid = false;
    sp::handoff::LogoBox hStart;                       // 起動画面の U の箱（画面座標）
    int hOriginX = 0, hOriginY = 0;                    // 起動画面の窓の左上（画面座標）
    bool hHaveTarget = false;
    sp::HandoffTarget hTarget{};
    std::uint32_t hGen = 0;
    int hPhaseOrder = 0;
    double hVramBefore = -1.0;
    auto statsLock = [&]() { return std::unique_lock<std::mutex>(gHandoffStatsMu); };

    auto closeFlight = [&]() {
        if (!fl.live && !fl.hwnd) return;
        presenter->DetachFlight();
        if (fl.hwnd) { DestroyWindow(fl.hwnd); fl.hwnd = nullptr; }
        if (gsurf) gsurf->ReleaseFlight();
        fl.live = false;
        const double after = gsurf ? gsurf->LocalVramMb() : -1.0;
        auto lk = statsLock();
        gHandoffStats.vramAfterMb = after;
    };
    // 飛行窓を作る: 窓（作ってから 1 枚目を描くまで表示しない）→ 2 本目のスワップチェーン → DComp の 2 つ目のターゲット。失敗したら何も残さず false
    // 余白を 48px 足して、目標の小さな補正は窓の中に収める。収まらない補正は飛行中に窓を作り直す（grow = 古い窓との和）
    auto createFlight = [&](const sp::handoff::LogoBox& target, const sp::handoff::IRect* grow = nullptr) -> bool {
        fl.rect = sp::handoff::FlightWindowRect(hStart, target, sp::handoff::kFlightMarginPx + 48.0);
        if (grow)
        {
            const int x0 = std::min(fl.rect.x, grow->x), y0 = std::min(fl.rect.y, grow->y);
            const int x1 = std::max(fl.rect.x + fl.rect.w, grow->x + grow->w), y1 = std::max(fl.rect.y + fl.rect.h, grow->y + grow->h);
            fl.rect.x = x0; fl.rect.y = y0; fl.rect.w = x1 - x0; fl.rect.h = y1 - y0;
        }
        if (!sp::handoff::FlightWindowFits(fl.rect)) return false;
        static std::atomic<bool> classDone{false};
        if (!classDone.exchange(true))
        {
            WNDCLASSEXW fc{};
            fc.cbSize = sizeof(fc);
            fc.lpfnWndProc = FlightProc;
            fc.hInstance = GetModuleHandleW(nullptr);
            fc.lpszClassName = L"UnoSplashFlight";
            RegisterClassExW(&fc);
        }
        const DWORD ex = WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE;
        fl.hwnd = CreateWindowExW(ex, L"UnoSplashFlight", L"", WS_POPUP, fl.rect.x, fl.rect.y, fl.rect.w, fl.rect.h, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!fl.hwnd) return false;
        hVramBefore = gsurf->LocalVramMb();
        std::string why;
        if (!gsurf->CreateFlight(fl.rect.w, fl.rect.h) || !presenter->AttachFlight(fl.hwnd, gsurf->FlightSwapChain(), why))
        {
            SplashDiag("handoff flight window failed (degrade): " + (why.empty() ? gsurf->LastError() : why));
            presenter->DetachFlight();
            gsurf->ReleaseFlight();
            DestroyWindow(fl.hwnd);
            fl.hwnd = nullptr;
            return false;
        }
        fl.live = true;
        auto lk = statsLock();
        gHandoffStats.flightWindowCreated = true;
        gHandoffStats.flightW = fl.rect.w;
        gHandoffStats.flightH = fl.rect.h;
        gHandoffStats.vramBeforeMb = hVramBefore;
        return true;
    };
    if (gauge)
    {
        ginfo.projectMode = projectMode;
        ginfo.gameMode = g.gameMode.load();
        ginfo.hasAccent = g.gameHasAccent;
        ginfo.accentRgb = g.gameAccentRgb;
        ginfo.isNew = g.isNew;
        ginfo.projectName = g.projectName;
        ginfo.version = g.version;
        // UN-<major>.<minor>.<patch>。配布ゲームの図番は、ゲームの版ではなくエンジンの版（ランタイムの版）
        ginfo.drawingNo = sp::DrawingNumberFromVersion(ginfo.gameMode ? sp::Utf8ToWide(kEngineVersion) : g.version);
        ginfo.verLines.push_back(sp::BuildInfoText());
        ginfo.verLines.push_back(gsurf->GpuInfoLine());
        const double prevMs = ginfo.gameMode ? 0.0 : ReadStartupMsRaw();   // 配布ゲームはエディタの「前回の起動時間」を読まない
        if (prevMs > 0.0)
        {
            wchar_t b[40];
            std::swprintf(b, 40, L"前回 %.2f s", prevMs / 1000.0);
            ginfo.verLines.push_back(b);
        }
        std::filesystem::path assets;
        if (!g.logoPath.empty()) assets = std::filesystem::path(g.logoPath).parent_path().parent_path().parent_path();
        ginfo.fontFile = sp::SplashFontPath(assets.wstring());
        const int n = sp::GaugeStepCount(projectMode, g.isNew);
        for (int i = 0; i < n; ++i)
        {
            sp::SplashStepCell c;
            wchar_t no[8];
            std::swprintf(no, 8, L"%02d", i + 1);
            c.no = no;
            c.name = ginfo.gameMode ? sp::GameStepName(i) : sp::GaugeStepName(projectMode, g.isNew, i);
            ginfo.steps.push_back(std::move(c));
        }
    }

    auto tickGauge = [&]() -> bool {
        const double wall = Now();
        // 絵の時刻 = 次に表示される時刻（DComp の nextEstimatedFrameTime）。取れない表示器は「いま」（W2 BD-B3 / 5）
        const double wallMs = presenter->DisplayTimeMs(CalibrateSound::QpcMs());
        if (gStart < 0.0)
        {
            gStart = wall;
            gAudioExpected = g.playSound && !g.soundStopped.load();
            gClock.Begin(wallMs, gAudioExpected);
        }
        // 絵の時刻 = 聞こえている音の時刻（音が主時計）。音のデバイスを開けなかった・止まったときは QPC で完走する
        double audioMs = -1.0;
        if (gAudioExpected && gAudioStarted)
        {
            double a = 0.0;
            if (CalibrateSound::TimelineMs(wallMs, &a))
            {
                audioMs = a;
                if (!gAudioOpenLogged && gAudioStartWall >= 0.0)
                {
                    gAudioOpenLogged = true;
                    SplashDiag("起動音(Calibrate): 音の時計が動くまで " + std::to_string(static_cast<int>(wallMs - gAudioStartWall)) + " ms（絵はそのあいだ t=0 で待つ）");
                }
            }
            if (CalibrateSound::GetState() == CalibrateSound::State::Failed) gClock.ForceWall(wallMs);
        }
        if (gAudioStarted && !gAudioExpected) gClock.ForceWall(wallMs);   // Start が断られた・止められた: 猶予を待たず QPC で進める
        const double tMs = gClock.Now(wallMs, audioMs);
        // 絵が QPC へ落ちた（デバイスを開くのが遅い・止まった）なら、あとから始まる音は絵とずれるので止める。以降、音へは何も渡さない
        if (gAudioExpected && gAudioStarted && !gClock.UsingAudio())
        {
            CalibrateSound::Abort();
            gAudioExpected = false;
        }
        const bool audioLive = sp::AudioDrivesPicture(gAudioExpected, gAudioStarted, gClock);
        std::wstring status, statusPrefix;
        double target = 0.0;
        int idx = 0, total = 0;
        {
            std::lock_guard<std::mutex> lk(g.mu);
            status = g.status;
            statusPrefix = g.statusPrefix;
            target = g.tracker.Value(wall);
            idx = g.tracker.StepIndex();
            total = g.tracker.StepTotal();
            if (g.manualStep) { idx = g.manualIdx; total = g.manualTotal; }
            ginfo.sceneName = g.sceneName;
            if (!g.projectName.empty()) ginfo.projectName = g.projectName;
        }
        if (gauge && g.testNoShow.load())
        {
            // --splash-selftest の検査用（本番では置かない）。スレッド内で組んだ表題欄の写しを渡す
            sp::TitleBlockSnapshot snap;
            snap.valid = true;
            snap.drawingNo = ginfo.drawingNo;
            snap.verLines = ginfo.verLines;
            snap.sceneName = ginfo.sceneName;
            snap.adapterName = gsurf->AdapterName();
            snap.warp = gsurf->UsedWarp();
            snap.driverQueryMs = gsurf->DriverQueryMs();
            std::lock_guard<std::mutex> lk(gTitleBlockMu);
            gTitleBlock = std::move(snap);
        }
        const double finishAt = g.finishAt.load();
        const bool finishReq = finishAt >= 0.0;
        const sp::CalibrateEvents& ev = sp::DefaultCalibrateEvents();
        sp::GaugeFrame f;
        bool lockedForMain = false;
        if (gReduce)
        {
            // 完了要求のタイムライン時刻 = いまの時刻 - 要求からの経過（Now() は秒。要求は Finish() が Now() で記録）
            const double finMs = finishReq ? std::max(0.0, tMs - (Now() - finishAt) * 1000.0) : std::nan("");
            f = sp::EvaluateGauge(sp::GaugePath::Reduce, tMs, 0.f, ev, sp::GaugeExitStartMs(ev.pingMs, finMs));
            lockedForMain = finishReq;
            if (g.skipReq.exchange(false)) { double used = tMs; if (audioLive) CalibrateSound::Skip(tMs, &used); }   // Reduce Motion でも音はロック以降へ（絵は最初から静的）。master のロックを過ぎていれば音は何もしない
        }
        else
        {
            // 速い経路 → 遅い経路: full を落としてベッド + クリックへ。音がすでに C23 の頭の近くまで描き置きされていて手遅れなら持ち替えない
            // （音は master のまま最後まで。絵も速い経路のままにして、C23 とロックの音が二重に鳴らないようにする）
            if (gdrv.HandOverPending(tMs, finishReq))
            {
                if (audioLive && !CalibrateSound::HandOver(tMs)) gdrv.VetoHandOver();
            }
            gdrv.Update(tMs, static_cast<float>(target), finishReq);
            if (g.skipReq.exchange(false))
            {
                // 音は描き置き済みのぶんを書き換えられない。音が描き終えた時刻以降にスキップし（読み取りと同じ 1 回の呼び出しで）、絵も同じ時刻でロックへ飛ばす（音と絵が揃う）
                double used = tMs;
                if (audioLive) CalibrateSound::Skip(tMs, &used);
                gdrv.Skip(used);
            }
            {
                const std::vector<std::uint32_t> cancelled = gdrv.TakeCancelledCueIds();
                const std::vector<sp::GaugeCue> cues = gdrv.TakeCues();
                if (audioLive)
                {
                    CalibrateSound::CancelCues(cancelled);
                    if (!cues.empty()) CalibrateSound::AddCues(cues);
                }
            }
            f = gdrv.Frame(tMs);
            const double lockWall = gdrv.LockWallMs();
            // 完了要求の前にスキップしても、絵がロックするだけで「完了」の扱いにはしない（読み込みはまだ続いている）
            lockedForMain = gdrv.FinishObserved() && !std::isnan(lockWall) && tMs >= lockWall;
        }
        gMainLocked = lockedForMain;
        if (lockedForMain && !g.wantMain.load()) g.wantMain.store(true);

        // ---- 窓をまたぐ引き継ぎ（BD-B5）。ロックのあとだけ。目標が無い・遅い・縮退のときは従来の絵のまま（f を変えない）
        if (finishReq && hFinishSeenMs < 0.0) hFinishSeenMs = tMs;
        if (gReduce)
        {
            // Reduce Motion は飛ばない（W1 の 180ms を 160ms のクロスフェードにする。終わりの時刻は従来どおり max(ピン, 完了要求)）
            f.fadeOutT = static_cast<float>(sp::Clamp01(static_cast<double>(f.fadeOutT) * (sp::gauge::kFadeOutMs / sp::handoff::kFadeMs)));
        }
        if (lockedForMain)
        {
            if (hAnchorMs < 0.0)
            {
                hAnchorMs = gReduce ? tMs : std::max(gdrv.LockWallMs(), hFinishSeenMs);
                auto lk = statsLock();
                gHandoffStats.reduceMotion = gReduce;
                gHandoffStats.lockTimelineMs = hAnchorMs;
            }
            if (!hStartValid && !gReduce)
            {
                RECT wr{};
                if (GetWindowRect(hwnd, &wr))
                {
                    const double sc = static_cast<double>(scale) * static_cast<double>(gLayout.fit);
                    hOriginX = wr.left; hOriginY = wr.top;
                    hStart = sp::handoff::StartBoxFromHub(wr.left + gLayout.geo.dcx * sc, wr.top + gLayout.geo.dcy * sc, gLayout.geo.K * sc);
                    hStartValid = true;
                }
            }
            sp::HandoffTarget tg;
            std::uint32_t gen = 0;
            if (TargetCellRef().Load(tg, gen)) { hHaveTarget = true; hTarget = tg; hGen = gen; }

            sp::handoff::DriverInput in;
            in.sinceLockMs = tMs - hAnchorMs;
            in.hasTarget = hHaveTarget;
            in.targetGen = hGen;
            in.target = sp::handoff::BoxFromRect(hTarget.x, hTarget.y, hTarget.w, hTarget.h);
            in.startValid = hStartValid;
            in.start = hStart;
            in.flightAvailable = presenter->SupportsFlight() && gsurf && gsurf->HasSwapChain() && !fl.failed;
            sp::handoff::DriverOutput ho = hdrv.Update(in);
            const bool swapNoPing = ho.swapToNoPing;
            // 飛ぶと決めたら、窓とスワップチェーンを先に作る（作れなければ縮退。音の予約はその後）
            if ((hdrv.GetPath() == sp::handoff::Path::Fast || hdrv.GetPath() == sp::handoff::Path::Late) && !fl.live && !fl.failed)
            {
                if (!createFlight(in.target))
                {
                    fl.failed = true;
                    hdrv.ForceDegrade();
                    ho = hdrv.Update(in);
                    ho.swapToNoPing = swapNoPing;
                }
            }
            // 飛行中に目標が補正され、目標の箱が窓からはみ出すなら、窓を広げて作り直す（U の切れ・消えを防ぐ）。広げられなければ縮退
            if (fl.live && !fl.failed && ho.phase != -1 && hdrv.Traj().Retargets() > 0)
            {
                const sp::handoff::LogoBox& t = in.target;
                const double m = sp::handoff::kFlightMarginPx;
                if (t.x - m < fl.rect.x || t.y - m < fl.rect.y || t.x + t.sz + m > fl.rect.x + fl.rect.w || t.y + t.sz + m > fl.rect.y + fl.rect.h)
                {
                    const sp::handoff::IRect old = fl.rect;
                    closeFlight();
                    fl.shown = false;
                    if (!createFlight(t, &old))
                    {
                        fl.failed = true;
                        hdrv.ForceDegrade();
                        ho = hdrv.Update(in);
                    }
                }
            }
            if (audioLive)
            {
                if (ho.swapToNoPing && CalibrateSound::SwapToNoPing(tMs)) { auto lk = statsLock(); gHandoffStats.noPingSwapped = true; }
                if (ho.schedulePing && CalibrateSound::SchedulePing(hAnchorMs + ho.pingSinceLockMs)) { auto lk = statsLock(); gHandoffStats.pingScheduled = true; }
            }
            // フレームへ反映
            sp::handoff::ApplyToFrame(ho, f, hOriginX, hOriginY);
            // 公開する phase と統計
            if (ho.enteredOverlap) gHandoffOverlapQpcSec.store(wallMs * 1e-3);   // phase を立てる前に時刻を置く（A が phase >= 2 を見たら時刻も有効）
            if (ho.phase != gHandoffPhase.load())
            {
                gHandoffPhase.store(ho.phase);
                auto lk = statsLock();
                gHandoffStats.finalPhase = ho.phase;
                gHandoffStats.path = static_cast<int>(hdrv.GetPath());
                gHandoffStats.degradeReason = static_cast<int>(hdrv.Reason());
                const int phIdx = ho.phase == 1 ? 0 : (ho.phase == 2 ? 1 : (ho.phase == 3 ? 2 : (ho.phase == -1 ? 3 : -1)));
                if (phIdx >= 0 && gHandoffStats.phaseSequence[phIdx] == 0) gHandoffStats.phaseSequence[phIdx] = ++hPhaseOrder;
                if (ho.phase == 1) gHandoffStats.flightStartTimelineMs = tMs;
                if (ho.phase == 3) gHandoffStats.doneTimelineMs = tMs;
                if (ho.phase == 2 && gHandoffStats.overlapTimelineMs < 0.0)
                {
                    gHandoffStats.overlapTimelineMs = tMs;
                    if (ho.boxValid)
                        gHandoffStats.overlapErrorPx = std::max({ std::fabs(ho.box.Cx() - in.target.Cx()), std::fabs(ho.box.Cy() - in.target.Cy()), std::fabs(ho.box.sz - in.target.sz) });
                }
            }
            else if (ho.enteredOverlap && ho.phase == 2)
            {
                auto lk = statsLock();
                gHandoffStats.overlapTimelineMs = tMs;
            }
            {
                auto lk = statsLock();
                gHandoffStats.path = static_cast<int>(hdrv.GetPath());
                gHandoffStats.degradeReason = static_cast<int>(hdrv.Reason());
                gHandoffStats.retargets = hdrv.Traj().Retargets();
                gHandoffStats.decisionTimelineMs = hdrv.GetPath() == sp::handoff::Path::Undecided ? -1.0 : hAnchorMs + sp::handoff::kDecisionSinceLockMs;
                gHandoffStats.targetSeen = hHaveTarget;
            }
            if (ho.phase == -1 && fl.live) closeFlight();   // 飛行の途中で縮退（補正が大きすぎる等）はしないが、念のため窓を残さない
        }

        // 工程の表示（5 本。終わった工程の秒数は実測）
        {
            const int stage = g.curStage.load();
            int step = stage >= 0 ? sp::GaugeDisplayStep(static_cast<sp::Stage>(stage), projectMode, g.isNew) : -1;
            const int n = static_cast<int>(ginfo.steps.size());
            if (step >= n) step = n - 1;
            if (step < 0 && gLastStep < 0) step = 0;
            if (step > gLastStep)
            {
                if (gLastStep >= 0) ginfo.steps[static_cast<size_t>(gLastStep)].sec = wall - gStepEnter;
                gStepEnter = wall;
                gLastStep = step;
            }
            ginfo.stepCur = std::max(gLastStep, 0);
        }
        while (!status.empty() && (status.back() == L'.' || status.back() == L'\u2026')) status.pop_back();
        ginfo.stepTitle = lockedForMain ? L"校正完了" : status;
        if (lockedForMain) ginfo.stepDetail = L"すべての工程が完了しました";
        else if (!statusPrefix.empty()) ginfo.stepDetail = statusPrefix;   // 更新直後の起動。表題の欄は数字と重なるので、下の小さい行に出す
        else if (total > 0) { wchar_t b[32]; std::swprintf(b, 32, L"手順 %d / %d", idx, total); ginfo.stepDetail = b; }
        else ginfo.stepDetail.clear();
        ginfo.progress = lockedForMain ? 1.0 : target;

        const double r0 = Now();
        bool ok = gsurf->Draw(f, ginfo);
        if (ok && fl.live && f.handoffPhase >= 1)
        {
            // 飛行窓: 先に自分の Present（垂直同期を待たない）、そのあと主の窓。U は主の窓の絵から消えたのと同じフレームで飛行窓に現れる（ほぼ同じ合成の拍に載る）
            if (gsurf->DrawFlight(f, static_cast<float>(hOriginX - fl.rect.x), static_cast<float>(hOriginY - fl.rect.y)) && gsurf->PresentFlight())
            {
                presenter->SetFlightAlpha(1.0 - static_cast<double>(f.fadeOutT));
                if (!fl.shown)
                {
                    fl.shown = true;
                    if (!g.testNoShow.load()) ShowWindow(fl.hwnd, SW_SHOWNA);   // 1 枚目を載せてから出す（フォーカスは奪わない）
                    const double peak = gsurf->LocalVramMb();
                    auto lk = statsLock();
                    gHandoffStats.vramPeakMb = peak;
                }
            }
            else
            {
                SplashDiag("handoff flight draw failed (flight window released): " + gsurf->LastError());
                closeFlight();
                fl.failed = true;
            }
        }
        if (ok) ok = presenter->Present(1.0 - static_cast<double>(f.fadeOutT));
        if (f.handoffPhase >= 3 && fl.live) closeFlight();   // 重なって、フェードも済んだ: 飛行窓とスワップチェーンを解放する（このあと主の窓も閉じる）
        if (!ok) { if (++failCount >= 3) return false; }
        else failCount = 0;
        recordStats(r0);
        if (!shown)
        {
            if (!g.testNoShow.load()) ShowWindow(hwnd, SW_SHOWNORMAL);
            shown = true;
            sp::PublishFontLoadMs(gsurf->FontLoadMs());
            sp::PublishFirstFrameMs(Now() * 1000.0);
            noteFirstFrame();
            startGaugeSound();   // 1 枚目を載せてから鳴らす（音の時計が動き出すまで絵は t=0 で待つ）
        }
        // ロックの瞬間に本体を出す。以降、マウスとキーは本体へ届く（窓は入力を通し、前面は奪わない）
        if (gMainLocked && !gThrough && !g.testNoShow.load())
        {
            gThrough = true;
            SetWindowLongPtrW(hwnd, GWL_EXSTYLE, GetWindowLongPtrW(hwnd, GWL_EXSTYLE) | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE);
            SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        }
        // 本体を出し終えて（またはコールバックが無くて）、退場のフェードが済んだら閉じる
        const bool mainDone = g.mainShownAt.load() >= 0.0 || !g.hasCb.load();
        return !(f.fadeOutT >= 1.0f && mainDone);
    };

    auto tick = [&]() -> bool {
        if (gauge) return tickGauge();
        const double t = Now();
        std::wstring status;
        double target = 0.0;
        int idx = 0, total = 0;
        {
            std::lock_guard<std::mutex> lk(g.mu);
            status = g.status;
            target = g.tracker.Value(t);
            idx = g.tracker.StepIndex();
            total = g.tracker.StepTotal();
            if (g.manualStep) { idx = g.manualIdx; total = g.manualTotal; }
        }
        const sp::SplashFrame f = director.Step(t, target, status, idx, total, g.finishAt.load(), g.mainShownAt.load());
        if (f.wantMainShow) g.wantMain.store(true);
        if (!director.content().tip.empty()) g.tipShown.store(true);
        if (soundStarted && !hitFired && f.sinceReady >= hitAt) { SplashSound::TriggerHit(); hitFired = true; }

        const double r0 = Now();
        bool ok = true;
        if (d2d)
        {
            ok = renderer->Draw(f, director.content()) && renderer->CopyPixels(static_cast<uint8_t*>(ulw->Bits()), winW * 4);
        }
        else
        {
            PaintLegacy(static_cast<HDC>(ulw->Dc()), winW, winH, scale, f, director.content(), legacyLogo.get());
        }
        if (!ok) { if (++failCount >= 3) return false; }
        else failCount = 0;
        presenter->Present(f.windowAlpha);
        recordStats(r0);
        if (!shown)
        {
            if (!g.testNoShow.load()) ShowWindow(hwnd, SW_SHOWNORMAL);   // 1 枚目を載せてから出す（空の窓が一瞬見えない）
            shown = true;
            noteFirstFrame();
            startSound();
        }
        // メイン窓を出す直前に最前面（TOPMOST）へ上げる。メイン窓は Show() で前面に出るので、上げておかないと
        // 1 フレームだけメイン窓がスプラッシュを覆ってちらつく。前面（フォーカス）は奪わない。退場（0.35 秒）で消える。
        if (f.wantMainShow && !g.testNoShow.load())
            SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        return !f.finished;
    };

    bool running = true;
    bool wasSelfPaced = false;
    double lastDrawT = -1.0;
    while (running)
    {
        // 合成クロック（無ければ waitable swapchain）で拍を取る表示器は、それに任せる。無い・縮退したら今の 60Hz の高精度タイマ
        const bool selfPaced = presenter->OwnsPacing();
        if (selfPaced)
        {
            const sp::WaitResult wr = presenter->WaitNextFrame(g.quitEv);
            if (wr == sp::WaitResult::Quit)
            {
                MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_ALLINPUT);   // 終了要求のあとの WM_CLOSE を待つ（空回りしない）
            }
            else
            {
                const double t = Now();
                // WARP / RDP: 60Hz を上限にする（120Hz の拍なら 2 拍に 1 回）
                const bool skip = caps.maxHz > 0.0 && lastDrawT >= 0.0 && (t - lastDrawT) < 0.85 / caps.maxHz;
                if (!skip)
                {
                    lastDrawT = t;
                    if (!tick()) { DestroyWindow(hwnd); }
                }
            }
        }
        else
        {
            const double now = Now();
            if (wasSelfPaced) nextDeadline = now;
            if (timer)
            {
                double wait = nextDeadline - now;
                if (wait < 0.0) { wait = 0.0; if (now - nextDeadline > 0.1) nextDeadline = now; }   // 大きく遅れたら追いつくのを諦めて再同期
                LARGE_INTEGER due;
                due.QuadPart = -static_cast<LONGLONG>(wait * 1e7);
                SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
            }
            const DWORD w = timer ? MsgWaitForMultipleObjects(1, &timer, FALSE, INFINITE, QS_ALLINPUT) : WAIT_TIMEOUT;
            if (!timer) Sleep(16);
            if (w == WAIT_OBJECT_0 || !timer)
            {
                nextDeadline += frameSec;
                if (!tick()) { DestroyWindow(hwnd); }
            }
        }
        wasSelfPaced = selfPaced;
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
        {
            if (msg.message == WM_QUIT) { running = false; break; }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    if (timer) CloseHandle(timer);
    g.hwnd.store(nullptr);
    g.lifetimeSec = Now() - lifeT0;
    g.threadCpuSec = ThreadCpuSec();
    {
        // 定常（30 フレーム目以降）の CPU: 1 フレームあたりの CPU 時間と、1 コアに対する割合
        const uint64_t fr = g.frames.load();
        const double wallSteady = g.tAt30 > 0.0 ? Now() - g.tAt30 : 0.0;
        const double cpuSteady = g.tAt30 > 0.0 ? g.threadCpuSec - g.cpuAt30 : 0.0;
        sp::PublishCpuStats(fr > 30 ? cpuSteady * 1000.0 / static_cast<double>(fr - 30) : 0.0, g.lastSteadyMaxMs.load(),
                            wallSteady > 0.0 ? 100.0 * cpuSteady / wallSteady : 0.0);
    }
    closeFlight();   // 飛行窓が残っていれば閉じる（Close での終了など）
    if (gHandoffPhase.load() == 2)
    {
        gHandoffPhase.store(3);   // 重なったあとスプラッシュが消えた = 完了
        auto lk = statsLock();
        gHandoffStats.finalPhase = 3;
        if (gHandoffStats.phaseSequence[2] == 0) gHandoffStats.phaseSequence[2] = ++hPhaseOrder;
    }
    if (gsurf && gHandoffStats.flightWindowCreated)
    {
        double after = gsurf->LocalVramMb();
        // DWM が飛行窓のスワップチェーンの参照を離すのは非同期。検査（selftest）のときだけ、戻るまで最大 1 秒待って測る（本番は待たない）
        for (int i = 0; g.testNoShow.load() && hVramBefore >= 0.0 && after >= 0.0 && after - hVramBefore > 4.0 && i < 20; ++i)
        {
            Sleep(50);
            after = gsurf->LocalVramMb();
        }
        auto lk = statsLock();
        gHandoffStats.vramAfterMb = after;   // 解放のあとの値で上書き（closeFlight の直後は GPU がまだ返していないことがある）
    }
    if (caps.maxHz > 0.0) presenter->SetStride(sp::FrameStride(presenter->RefreshHz(), caps.maxHz));
    presenter->Finalize();
    presenter.reset();          // DComp のデバイスとターゲットは描画面（スワップチェーン）より先に解放する
    renderer.reset();
    gsurf.reset();
    if (gdipToken) { legacyLogo.reset(); Gdiplus::GdiplusShutdown(gdipToken); }
    g.done.store(true);
    return 0;
}

// 終わったスレッドの後始末（再表示に備える）
void ReapThread(G& g)
{
    if (g.thread && g.done.load())
    {
        WaitForSingleObject(g.thread, 1000);
        CloseHandle(g.thread);
        g.thread = nullptr;
        if (g.readyEv) { CloseHandle(g.readyEv); g.readyEv = nullptr; }
        if (g.quitEv) { CloseHandle(g.quitEv); g.quitEv = nullptr; }
    }
}

void StartThread(G& g)
{
    g.done.store(false);
    g.wantMain.store(false);
    g.finishAt.store(-1.0);
    g.mainShownAt.store(-1.0);
    QueryPerformanceFrequency(&g.freq);
    QueryPerformanceCounter(&g.t0);
    g.readyEv = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g.quitEv = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g.lastSteadyMaxMs.store(0.0);
    g.thread = CreateThread(nullptr, 0, SplashThread, nullptr, 0, nullptr);
    if (!g.thread)
    {
        if (g.readyEv) { CloseHandle(g.readyEv); g.readyEv = nullptr; }
        if (g.quitEv) { CloseHandle(g.quitEv); g.quitEv = nullptr; }
        g.done.store(true);
        return;
    }
    // ウィンドウ生成まで少しだけ待つ（初期化ログより先に画面へ出すため。失敗しても続行）。
    // 描画器の初期化（D3D11/D2D）は窓の生成より前に走るので、待つのは数十 ms。
    if (g.readyEv) WaitForSingleObject(g.readyEv, 1500);
}

void ShowCommon(bool projectMode, const std::string& titleUtf8, const std::string& versionUtf8, const std::string& logoPathUtf8,
                const std::string& projectNameUtf8, bool isNew, const sp::GameSplashConfig* game = nullptr)
{
    G& g = S();
    if (g.suppressed.load()) return;           // --background / --headless: スプラッシュ窓を出さない
    ReapThread(g);
    if (g.thread) return;                      // 表示中（起動の続きとして進む）
    const bool isGame = game != nullptr;       // 配布ゲーム（W2-GR1）
    g.gameMode.store(isGame);
    g.gameHasAccent = isGame && game->hasAccent;
    g.gameAccentRgb = isGame ? game->accentRgb : 0u;
    g.firstFrameProcessMs.store(-1.0);
    g.tipShown.store(false);
    g.showCalledProcessMs.store(ProcessAgeMs());

    {
        std::lock_guard<std::mutex> lk(g.mu);
        g.title = sp::Utf8ToWide(titleUtf8);
        g.version = sp::Utf8ToWide(versionUtf8);
        g.logoPath = sp::Utf8ToWide(logoPathUtf8);
        g.projectMode = projectMode;
        g.isNew = isNew;
        g.projectName = sp::Utf8ToWide(projectNameUtf8);
        g.sceneName.clear();
        g.status = L"...";
        g.manualStep = false;
        g.finishCb = nullptr;
        // 配布ゲームはエディタの最近のプロジェクト（ユーザーデータ）を読まない
        g.recents = (projectMode || isGame) ? std::vector<std::wstring>() : sp::RecentProjectNames(3);
        g.tracker.Configure(isGame ? sp::GameStartupPlan()
                                   : (projectMode ? sp::ProjectLoadPlan(isNew) : sp::StartupPlan(g.expectProject.load())));
        // <assets>/editor/icons/logo.png から <assets> を割り出す
        std::filesystem::path assets;
        if (!g.logoPath.empty())
            assets = std::filesystem::path(g.logoPath).parent_path().parent_path().parent_path();
        g.soundDir = assets.empty() ? std::wstring() : (assets / L"editor" / L"sounds").wstring() + L"\\";
        // 起動音: 起動のみ / 引数・環境変数・設定でオフ可 / デバイスは Start が黙って判定
        // 鳴らさない条件（設定オフ / --no-splash-sound / UNO_NO_SPLASH_SOUND / ヘッドレス・selftest / リモートデスクトップ）は SoundGate が持ち、
        // どれか 1 つでも当てはまれば音声デバイスを開かない（W1-BD5）
        splash::SoundGate gate;
        gate.argOn = g.soundOn.load() && !isGame;   // 配布ゲームはエディタの起動音を鳴らさない（設定ファイルも読まない）
        gate.headless = g.testNoShow.load() || g.suppressed.load();
        gate.remoteSession = GetSystemMetrics(SM_REMOTESESSION) != 0;
        {
            wchar_t env[8] = {};
            gate.envOff = GetEnvironmentVariableW(L"UNO_NO_SPLASH_SOUND", env, 8) > 0 && env[0] != L'0';
        }
        if (!isGame) gate.mode = ReadStartupSoundMode();
        g.soundGate = gate;
        g.playSound = !projectMode && !isGame && gate.Allowed();
        g.soundStopped.store(false);
        g.skipReq.store(false);
        g.curStage.store(-1);
        TargetCellRef().Reset();   // 前の表示の目標を持ち越さない（スレッドは居ない）
        ResetHandoffState();
    }
    StartThread(g);
}

} // namespace

// ---------------------------------------------------------------- 公開 API

void SplashScreen::Show(const std::string& titleUtf8, const std::string& versionUtf8, const std::string& logoPathUtf8)
{
    ShowCommon(false, titleUtf8, versionUtf8, logoPathUtf8, std::string(), false);
}

void SplashScreen::ShowProjectLoad(const std::string& titleUtf8, const std::string& versionUtf8, const std::string& logoPathUtf8,
                                   const std::string& projectNameUtf8, bool isNew)
{
    ShowCommon(true, titleUtf8, versionUtf8, logoPathUtf8, projectNameUtf8, isNew);
}

void SplashScreen::ExpectProjectLoad(bool on) { S().expectProject.store(on); }

void SplashScreen::SetSuppressed(bool on) { S().suppressed.store(on); }
void SplashScreen::SetSoundEnabled(bool on) { S().soundOn.store(on); }

void SplashScreen::StopSound()
{
    S().soundStopped.store(true);
    SplashSound::Abort();
    CalibrateSound::Abort();
}

void SplashScreen::SetTestNoShow(bool on) { S().testNoShow.store(on); }

namespace splash
{
void ShowGameStartup(const GameSplashConfig& cfg)
{
    const std::string title = NormalizeGameTitle(cfg.title);
    // ロゴ（GDI+ の縮退経路だけが使う）は渡さない: 配布ゲームの pak にはエディタのロゴが無い。縮退時は題名の文字だけのカード
    ShowCommon(false, title, cfg.version, std::string(), title, false, &cfg);
}
double GameSplashFirstFrameProcessMs()
{
    const double keyArt = GameGateKeyArtShownMs();   // キーアートの窓を出した時刻（出していなければ負）
    return keyArt >= 0.0 ? keyArt : S().firstFrameProcessMs.load();
}
bool GameSplashTestNoShow() { return S().testNoShow.load(); }
double GameSplashProcessAgeMs() { return ProcessAgeMs(); }
bool GameSplashTipShown() { return S().tipShown.load(); }
double GameSplashShowCalledProcessMs() { return S().showCalledProcessMs.load(); }
bool GameSplashSoundRequested() { G& g = S(); std::lock_guard<std::mutex> lk(g.mu); return g.playSound; }
void RequestSplashSkip() { S().skipReq.store(true); }

// ---- 窓をまたぐ引き継ぎ（W2 BD-B5）
void SetHandoffTarget(const HandoffTarget& t) { TargetCellRef().Store(t); }   // ロックなしの 1 書き込み（seqlock）。メインスレッド専用（ライターは 1 つ）
HandoffState PollHandoff()
{
    HandoffState s;
    s.phase = gHandoffPhase.load(std::memory_order_acquire);
    s.tOverlapQpcSec = gHandoffOverlapQpcSec.load(std::memory_order_acquire);
    return s;
}
namespace handoff
{
HandoffStats GetHandoffStats()
{
    std::lock_guard<std::mutex> lk(gHandoffStatsMu);
    return gHandoffStats;
}
}
// 起動音のモード（W2-BD-B4）。保存先は editor_state.json（他のキーは保つ）。起動画面は表示のたびに読む。
StartupSoundMode GetStartupSoundMode() { return ReadStartupSoundMode(); }
void SetStartupSoundMode(StartupSoundMode m) { WriteStartupSoundMode(m); }
// 絵の質（W2 BD-B8）。Get は実効の値（コマンドライン・環境変数の上書きを含む）。Set は設定ファイルへ保存（次の起動から効く）。
SplashStyle GetSplashStyle() { return EffectiveSplashStyle(); }
void SetSplashStyle(SplashStyle s) { WriteSavedSplashStyle(s); }
TitleBlockSnapshot GetTitleBlockSnapshotForTest()
{
    std::lock_guard<std::mutex> lk(gTitleBlockMu);
    return gTitleBlock;
}
}

SplashScreen::TestStats SplashScreen::GetTestStats()
{
    G& g = S();
    TestStats t;
    t.frames = g.frames.load();
    t.avgRenderMs = t.frames ? g.renderMsSum.load() / static_cast<double>(t.frames) : 0.0;
    t.maxRenderMs = g.renderMsMax.load();
    t.lifetimeSec = g.lifetimeSec;
    t.threadCpuSec = g.threadCpuSec;
    t.steadyCpuPercent = (g.lifetimeSec + 0.0 > g.tAt30 && g.tAt30 > 0.0) ? 100.0 * (g.threadCpuSec - g.cpuAt30) / (g.lifetimeSec - (g.tAt30)) : 0.0;
    t.d2d = g.usedD2d.load();
    t.warp = g.usedWarp.load();
    return t;
}

bool SplashScreen::GetStartupSoundSetting() { return ReadStartupSoundMode() != sp::StartupSoundMode::Off; }

void SplashScreen::SetStartupSoundSetting(bool on)
{
    // チェックボックスは オン/オフ だけ。オンにするときは今のモード（Always など）を保つ
    const sp::StartupSoundMode cur = ReadStartupSoundMode();
    WriteStartupSoundMode(on ? (cur == sp::StartupSoundMode::Off ? sp::StartupSoundMode::Full : cur) : sp::StartupSoundMode::Off);
}
bool SplashScreen::IsShowing() { G& g = S(); return g.thread != nullptr && !g.done.load(); }

void SplashScreen::SetStatus(const std::string& statusUtf8)
{
    G& g = S();
    std::lock_guard<std::mutex> lk(g.mu);
    g.status = sp::Utf8ToWide(statusUtf8);
    // 再描画は 60fps のフレームループが拾うので通知不要。窓が未表示なら文字列だけ更新される。
}

void SplashScreen::SetStatusPrefix(const std::string& prefixUtf8)
{
    G& g = S();
    std::lock_guard<std::mutex> lk(g.mu);
    g.statusPrefix = sp::Utf8ToWide(prefixUtf8);
}

void SplashScreen::SetStage(sp::Stage stage, const std::string& labelUtf8)
{
    if (sp::GameGateSetStage(stage)) return;   // 配布ゲームの起動スプラッシュ（キーアート / まだ出していない題名 + メーター）
    G& g = S();
    if (g.done.load())
    {
        // 窓が無い（--background / --headless / ゲーム）。進捗は動かさないが、段階の開始時刻だけ診断ログへ残す
        // （プロセス開始からの実測。段階の重みの調整に使う）。1 段階につき 1 行。
        static std::atomic<int> s_last{-1};
        const int id = static_cast<int>(stage);
        if (id > s_last.load())
        {
            s_last.store(id);
            static const ULONGLONG s_base = GetTickCount64();
            char buf[112];
            std::snprintf(buf, sizeof(buf), "stage %s @ %llu ms（窓なし・起動処理の開始からの実測）", sp::StageName(stage),
                          static_cast<unsigned long long>(GetTickCount64() - s_base));
            SplashDiag(buf);
        }
        return;
    }
    const double t = Now();
    std::lock_guard<std::mutex> lk(g.mu);
    const int before = g.tracker.CurrentStageIndex();
    if (!g.tracker.Begin(stage, t)) return;   // 計画に無い段階/逆戻りは無視（文言も触らない）
    std::string label = labelUtf8;
    if (label.empty() && g.gameMode.load()) label = sp::GameStageLabelUtf8(stage);   // 配布ゲームは「エディタ」を出さない文言
    g.status = sp::Utf8ToWide(label.empty() ? std::string(sp::StageLabelUtf8(stage)) : label);
    g.curStage.store(static_cast<int>(stage));
    g.manualStep = false;
    if (g.tracker.CurrentStageIndex() != before)
    {
        // 段階の開始時刻を診断ログへ（重みの実測調整に使う。Logger 初期化後に FlushDiagnostics が流す）
        char buf[96];
        std::snprintf(buf, sizeof(buf), "stage %s @ %.0f ms", sp::StageName(stage), t * 1000.0);
        SplashDiag(buf);
    }
}

void SplashScreen::SetStageProgress(float fraction)
{
    if (sp::GameGateSetStageProgress(fraction)) return;
    G& g = S();
    if (g.done.load()) return;
    std::lock_guard<std::mutex> lk(g.mu);
    g.tracker.SetSub(static_cast<double>(fraction));
}

void SplashScreen::SetProgress(float fraction)
{
    if (sp::GameGateSetProgress(fraction)) return;
    G& g = S();
    if (g.done.load()) return;
    std::lock_guard<std::mutex> lk(g.mu);
    g.tracker.SetAbsolute(static_cast<double>(fraction));
}

void SplashScreen::SetStep(int index, int total, const std::string& labelUtf8)
{
    G& g = S();
    std::lock_guard<std::mutex> lk(g.mu);
    g.manualStep = true;
    g.manualIdx = index;
    g.manualTotal = total;
    g.status = sp::Utf8ToWide(labelUtf8);
}

void SplashScreen::SetProjectInfo(const std::string& projectNameUtf8, const std::string& sceneNameUtf8)
{
    G& g = S();
    std::lock_guard<std::mutex> lk(g.mu);
    if (!projectNameUtf8.empty()) g.projectName = sp::Utf8ToWide(projectNameUtf8);
    g.sceneName = sp::Utf8ToWide(sceneNameUtf8);
}

void SplashScreen::Finish(std::function<void()> showMainWindow)
{
    if (sp::GameGateFinish(showMainWindow)) return;   // 配布ゲーム: 「遅いときだけ出す」の判定へ
    G& g = S();
    if (!IsShowing())
    {
        if (showMainWindow) showMainWindow();   // スプラッシュ無し: そのまま出す
        return;
    }
    const double t = Now();
    bool startup = false;
    {
        std::lock_guard<std::mutex> lk(g.mu);
        g.finishCb = std::move(showMainWindow);
        g.hasCb.store(g.finishCb != nullptr);
        startup = !g.projectMode;
    }
    if (g.finishAt.load() < 0.0) g.finishAt.store(t);   // 二重呼び出しでは最初の時刻を保つ
    if (startup && !g.gameMode.load()) SaveStartupMs(t * 1000.0);   // 次回の起動音の同期に使う（EMA）。配布ゲームはエディタの記録を書かない
    // 配布ゲーム: 起動の完了を待つ間に演出のイントロを見せ切る必要はない。ロックへ飛ばして最短で退場する（速い 2 回目以降の起動を待たせない）
    if (g.gameMode.load()) g.skipReq.store(true);
    char buf[64];
    std::snprintf(buf, sizeof(buf), "finish @ %.0f ms", t * 1000.0);
    SplashDiag(buf);
}

void SplashScreen::PumpMainThread()
{
    G& g = S();
    sp::GameGatePump();
    if (SplashDiagPending()) FlushDiagnostics();
    if (!g.hasCb.load()) return;                // 保留なし（ゲームや、スプラッシュ抑止時）: ロックも取らない
    std::function<void()> cb;
    {
        std::lock_guard<std::mutex> lk(g.mu);
        if (!g.finishCb) return;
        // 演出が要求したとき、またはスプラッシュのスレッドが既に居ないとき（縮退・異常終了）に実行する
        if (!(g.wantMain.exchange(false) || g.done.load())) return;
        cb = std::move(g.finishCb);
        g.finishCb = nullptr;
        g.hasCb.store(false);
    }
    if (cb) cb();
    g.mainShownAt.store(Now());
}

void SplashScreen::Close()
{
    sp::GameGateShutdown();
    G& g = S();
    SplashSound::Abort();
    CalibrateSound::Abort();
    {
        std::lock_guard<std::mutex> lk(g.mu);
        g.finishCb = nullptr;
        g.hasCb.store(false);
    }
    if (!g.thread) return;
    if (g.quitEv) SetEvent(g.quitEv);   // 合成クロックの待ちを起こす（終了で 100ms 待たない）
    if (HWND hwnd = g.hwnd.load()) PostMessageW(hwnd, WM_CLOSE, 0, 0);
    WaitForSingleObject(g.thread, 3000);
    if (g.done.load()) ReapThread(g);
}

void SplashScreen::FlushDiagnostics()
{
    for (const auto& line : SplashDiagTake()) Logger::Info("スプラッシュ: {}", line);
}

} // namespace dx12e
