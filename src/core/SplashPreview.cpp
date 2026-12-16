#include "core/SplashPreview.h"

#include <Windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/DpiScale.h"
#include "core/GameKeyArtSplash.h"
#include "core/KeyArtSplashLogic.h"
#include "core/SplashAudio.h"
#include "core/SplashBrandGeometry.h"
#include "core/SplashCommon.h"
#include "core/SplashInfoText.h"
#include "core/SplashControl.h"
#include "core/SplashDirector.h"
#include "core/SplashGame.h"
#include "core/SplashGaugeRenderer.h"
#include "core/SplashHandoff.h"
#include "core/SplashPresenter.h"
#include "core/SplashProgress.h"
#include "core/SplashRenderer.h"
#include "core/SplashSequencer.h"
#include "core/SplashTitleBlock.h"
#include "core/SplashScreen.h"
#include "core/Version.h"

#pragma comment(lib, "windowscodecs.lib")

namespace dx12e
{
namespace
{
using Microsoft::WRL::ComPtr;
namespace sp = splash;

struct Options
{
    std::filesystem::path dir;
    float dpi = 1.0f;
    bool projectMode = false;
    bool loadingMode = false;                // --splash-mode loading（ロード表示。ゲームモード + loadingMode。UI v2 で中央 1 列）
    bool gameMode = false;                   // --splash-mode game（配布ゲームの起動画面。--splash-project が題名、--splash-game-accent #RRGGBB）
    std::string gameAccent;
    std::wstring statusPrefix;               // --splash-status-prefix <文言>（更新直後の起動の文言を確かめる。段階の文言の頭に付く）
    std::wstring projectName = L"Junction";
    std::string backdrop = "mid";
    double fps = 30.0;
    // ---- Graphite Gauge（--splash-dump / 既定のスタイル）
    bool dump = false;                       // --splash-dump <dir>
    std::vector<double> times;               // --splash-times 0,148,...（ms）。空なら 1000/fps ごと
    std::vector<double> skipAt;              // --splash-skip-at ms,...（仮想スキップ）
    double finishAtMs = 1000.0;              // --splash-finish-at ms（完了要求の時刻。台本）
    std::string tier = "L";                  // --splash-tier L|M|S
    bool warp = false;                       // --splash-warp（WARP で測る）
    bool reduce = false;                     // --splash-reduce（Reduce Motion の姿）
    bool classic = false;                    // --splash-style classic
    // ---- 窓をまたぐ引き継ぎ（W2 BD-B5）
    std::vector<double> handoffRect;         // --handoff-rect x,y,w,h[,dpi]（スクリーン座標の物理 px。負も可）。空なら引き継ぎなし（従来の絵のまま）
    double handoffAtMs = -1.0;               // --handoff-at-ms N: 目標がロックの絵からこの ms 後に届く（既定 -1 = 最初から届いている。遅着の確認用）
    std::vector<double> handoffOrigin;       // --handoff-origin x,y: スプラッシュの窓の左上（画面座標）。既定は 2560x1440 の中央
    bool reduceMotionArg = false;            // --reduce-motion（--splash-selftest。UNO_SPLASH_REDUCE_MOTION=1 と同じ）
};

std::vector<double> ParseNumList(const std::wstring& w)
{
    std::vector<double> v;
    std::wstringstream ss(w);
    std::wstring item;
    while (std::getline(ss, item, L',')) if (!item.empty()) v.push_back(_wtof(item.c_str()));
    return v;
}

// 数値・キーワードだけの引数用（ASCII 前提）。
std::string Narrow(const std::wstring& w)
{
    std::string s;
    s.reserve(w.size());
    for (wchar_t c : w) s.push_back(c < 128 ? static_cast<char>(c) : '?');
    return s;
}

std::string WideToUtf8Local(const std::wstring& w)
{
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(std::max(n, 0)), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

// 表題欄に個人の情報（PC 名・ユーザー名）が出ていないか。出ていれば true
bool ContainsPersonalInfo(const std::vector<std::wstring>& lines)
{
    std::vector<std::wstring> needles;
    wchar_t buf[256] = {};
    DWORD n = 256;
    if (GetComputerNameW(buf, &n) && n >= 3) needles.emplace_back(buf, n);
    n = GetEnvironmentVariableW(L"USERNAME", buf, 256);
    if (n >= 4 && n < 256) needles.emplace_back(buf, n);
    for (const auto& l : lines)
        for (const auto& nd : needles)
            if (l.find(nd) != std::wstring::npos) return true;
    return false;
}

bool ParseArgs(int argc, wchar_t** argv, Options& o, bool& requested)
{
    requested = false;
    for (int i = 1; i < argc; ++i)
    {
        const std::wstring a = argv[i];
        auto next = [&](std::wstring& out) { if (i + 1 < argc) { out = argv[++i]; return true; } return false; };
        std::wstring v;
        if (a == L"--splash-preview") { if (next(v)) { o.dir = v; requested = true; } }
        else if (a == L"--splash-dump") { if (next(v)) { o.dir = v; o.dump = true; requested = true; } }
        else if (a == L"--splash-times") { if (next(v)) o.times = ParseNumList(v); }
        else if (a == L"--splash-skip-at") { if (next(v)) o.skipAt = ParseNumList(v); }
        else if (a == L"--splash-finish-at") { if (next(v)) o.finishAtMs = _wtof(v.c_str()); }
        else if (a == L"--splash-tier") { if (next(v)) o.tier = Narrow(v); }
        else if (a == L"--splash-warp") o.warp = true;
        else if (a == L"--splash-reduce") o.reduce = true;
        else if (a == L"--handoff-rect") { if (next(v)) o.handoffRect = ParseNumList(v); }
        else if (a == L"--handoff-at-ms") { if (next(v)) o.handoffAtMs = _wtof(v.c_str()); }
        else if (a == L"--handoff-origin") { if (next(v)) o.handoffOrigin = ParseNumList(v); }
        else if (a == L"--splash-style") { if (next(v)) o.classic = (v == L"classic"); }
        else if (a == L"--dpi-scale") { if (next(v)) { float s = 1.0f; if (dpi::ParseScale(Narrow(v), s)) o.dpi = s; } }
        else if (a.rfind(L"--dpi-scale=", 0) == 0) { float s = 1.0f; if (dpi::ParseScale(Narrow(a.substr(12)), s)) o.dpi = s; }
        else if (a == L"--splash-mode") { if (next(v)) { o.projectMode = (v == L"project"); o.gameMode = (v == L"game" || v == L"loading"); o.loadingMode = (v == L"loading"); } }
        else if (a == L"--splash-status-prefix") { if (next(v)) o.statusPrefix = v; }
        else if (a == L"--splash-game-accent") { if (next(v)) o.gameAccent = Narrow(v); }
        else if (a == L"--splash-project") { if (next(v)) o.projectName = v; }
        else if (a == L"--splash-backdrop") { if (next(v)) o.backdrop = Narrow(v); }
        else if (a == L"--splash-fps") { if (next(v)) o.fps = std::max(5.0, std::min(120.0, _wtof(v.c_str()))); }
    }
    return requested && !o.dir.empty();
}

bool WritePng(const std::filesystem::path& path, const uint8_t* bgra, int w, int h, bool premultiplied = false)
{
    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) return false;
    ComPtr<IWICStream> stream;
    if (FAILED(wic->CreateStream(&stream))) return false;
    if (FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE))) return false;
    ComPtr<IWICBitmapEncoder> enc;
    if (FAILED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc))) return false;
    if (FAILED(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache))) return false;
    ComPtr<IWICBitmapFrameEncode> fr;
    if (FAILED(enc->CreateNewFrame(&fr, nullptr))) return false;
    if (FAILED(fr->Initialize(nullptr))) return false;
    if (FAILED(fr->SetSize(static_cast<UINT>(w), static_cast<UINT>(h)))) return false;
    WICPixelFormatGUID fmt = premultiplied ? GUID_WICPixelFormat32bppPBGRA : GUID_WICPixelFormat32bppBGRA;
    if (FAILED(fr->SetPixelFormat(&fmt))) return false;
    if (FAILED(fr->WritePixels(static_cast<UINT>(h), static_cast<UINT>(w * 4), static_cast<UINT>(w * 4 * h), const_cast<BYTE*>(bgra)))) return false;
    if (FAILED(fr->Commit())) return false;
    return SUCCEEDED(enc->Commit());
}

// 背景（デスクトップ想定）の色。位置 (x,y)/(w,h) で緩いグラデーション。
void Backdrop(const std::string& kind, int x, int y, int w, int h, double& r, double& g, double& b)
{
    const double u = static_cast<double>(x) / w, v = static_cast<double>(y) / h;
    if (kind == "light") { const double k = 0.86 - 0.06 * v; r = k; g = k + 0.01; b = k + 0.03; }
    else if (kind == "dark") { const double k = 0.10 + 0.04 * v; r = k; g = k + 0.005; b = k + 0.015; }
    else { r = 0.30 + 0.16 * u; g = 0.40 + 0.14 * (1.0 - v) * 0.6 + 0.06 * u; b = 0.58 + 0.10 * (1.0 - v); }   // 青みのある壁紙風
}

const char* PhaseName(sp::Phase p)
{
    switch (p)
    {
    case sp::Phase::Intro: return "intro";
    case sp::Phase::Loading: return "loading";
    case sp::Phase::Ready: return "ready";
    case sp::Phase::Transition: return "transition";
    default: return "done";
    }
}

struct StageEvent { double t; sp::Stage stage; };

// 開発ツリー / 配布のどちらでも <assets>/editor/splash/fonts を探す
std::wstring FindSplashFont()
{
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::filesystem::path base = std::filesystem::path(exe).parent_path();
    std::error_code ec;
    for (int up = 0; up < 5; ++up)
    {
        const std::wstring f = sp::SplashFontPath((base / L"assets").wstring());
        if (!f.empty()) return f;
        base = base.parent_path();
    }
    return {};
}

// 台本の文言（決定論。実機の GPU 名などは入れない）。
// dump は固定値（「Fixture GPU · 8 GB · Driver 581.42」など）。実機の図番・GPU・ドライバ・シーン名は --splash-selftest の JSON（selftest.json）で検査する。
sp::SplashInfo MakeDumpInfo(const Options& o)
{
    sp::SplashInfo info;
    info.projectMode = o.projectMode;
    info.projectName = o.projectName;
    info.sceneName = L"scenes/main.json";
    info.version = L"v" + sp::Utf8ToWide(kEngineVersion);
    info.drawingNo = sp::DrawingNumberFromVersion(sp::Utf8ToWide(kEngineVersion));   // UN-<major>.<minor>.<patch>
    // 決定論の固定文（実機の GPU 名・ドライバは入れない。ゴールデンを安定させる）
    info.verLines = { L"2026-11-27 12:00 ビルド", L"Fixture GPU · 8 GB · Driver 581.42", L"前回 3.78 s" };
    info.fontFile = FindSplashFont();
    if (o.gameMode)
    {
        // 配布ゲーム（W2-GR1）: 題名はゲームのもの、エディタの「前回」の行・シーン名は出さない
        info.gameMode = true;
        if (o.loadingMode)
        {
            info.loadingMode = true;
            info.drawingNo = L"UN-LD";
            info.eyebrowText = L"UN-" + sp::Utf8ToWide(kEngineVersion) + L"  ·  SCENE 02";
        }
        info.sceneName.clear();
        info.verLines.pop_back();
        sp::GameSplashConfig gc;
        if (!o.gameAccent.empty()) sp::ApplyGameSplashJson("{\"accent\":\"" + o.gameAccent + "\"}", gc);
        info.hasAccent = gc.hasAccent;
        info.accentRgb = gc.accentRgb;
    }
    const int n = sp::GaugeStepCount(o.projectMode, false);
    for (int i = 0; i < n; ++i)
    {
        sp::SplashStepCell c;
        wchar_t no[8];
        std::swprintf(no, 8, L"%02d", i + 1);
        c.no = no;
        c.name = o.gameMode ? sp::GameStepName(i) : sp::GaugeStepName(o.projectMode, false, i);
        info.steps.push_back(std::move(c));
    }
    return info;
}

// PCM16 ステレオの WAV（float interleaved を丸めて書く）
bool WriteWavPcm16(const std::filesystem::path& path, const std::vector<float>& st, int sampleRate)
{
    std::ofstream f(path, std::ios::binary);
    if (!f) return false;
    const uint32_t dataBytes = static_cast<uint32_t>(st.size() * 2);
    auto w32 = [&](uint32_t v) { f.write(reinterpret_cast<const char*>(&v), 4); };
    auto w16 = [&](uint16_t v) { f.write(reinterpret_cast<const char*>(&v), 2); };
    f.write("RIFF", 4); w32(36 + dataBytes); f.write("WAVE", 4);
    f.write("fmt ", 4); w32(16); w16(1); w16(2); w32(static_cast<uint32_t>(sampleRate)); w32(static_cast<uint32_t>(sampleRate) * 4); w16(4); w16(16);
    f.write("data", 4); w32(dataBytes);
    for (float v : st)
    {
        const int16_t q = static_cast<int16_t>(std::lround(std::max(-1.0f, std::min(1.0f, v)) * 32767.0f));
        f.write(reinterpret_cast<const char*>(&q), 2);
    }
    return static_cast<bool>(f);
}

// events.json の kind と同じ小文字の名前
const char* EventKindName(sp::calibrate::EventKind k)
{
    using K = sp::calibrate::EventKind;
    switch (k)
    {
    case K::Duck: return "duck";
    case K::Click: return "click";
    case K::Latch: return "latch";
    case K::Tok: return "tok";
    case K::Sub: return "sub";
    case K::Bell: return "bell";
    case K::Ping: return "ping";
    case K::End: return "end";
    }
    return "?";
}

// --splash-dump / 既定のプレビュー（Graphite Gauge）: 窓なし・音なしで、指定時刻の絵を PNG に書く。
// 実窓と同じ GaugeSurface + GaugeFastDriver を 60Hz の台本で走らせる（時計は仮想）。
int RunGaugeDump(const Options& o)
{
    std::error_code ec;
    std::filesystem::create_directories(o.dir, ec);
    if (o.dpi != 1.0f) dpi::SetOverride(o.dpi);
    sp::GaugeLayout lay;
    lay.tier = o.tier == "M" ? sp::GaugeTier::M : (o.tier == "S" ? sp::GaugeTier::S : sp::GaugeTier::L);
    lay.geo = sp::MakeGaugeGeo(lay.tier);
    if (sp::UiV2Requested()) sp::ApplyGaugeV2Geo(lay.geo);   // UI v2: 文字盤の位置（引き継ぎの出発点も同じ値）
    sp::GaugeSurface surf;
    sp::OffscreenPresenter offscreen(surf);   // --splash-dump は窓なし（読み戻しで受ける）
    if (!surf.Init(o.dpi, lay, o.warp))
    {
        std::fprintf(stderr, "splash-dump: 描画面の初期化に失敗: %s\n", surf.LastError().c_str());
        return 1;
    }
    // 絵の質（W2 BD-B8）: --splash-style rich|standard / UNO_SPLASH_STYLE。既定は rich。ダンプは決定論のため、利用者の設定ファイルは読まない。
    {
        wchar_t envv[16] = {};
        GetEnvironmentVariableW(L"UNO_SPLASH_STYLE", envv, 16);
        sp::SplashStyle style = sp::SplashStyle::Rich;
        sp::ParseSplashStyleOverride(GetCommandLineW(), envv, style);
        surf.SetRich(style == sp::SplashStyle::Rich);
    }
    std::printf("splash-dump: dpi=%.2f tier=%s size=%dx%d px  %s%s style=%s\n", o.dpi, o.tier.c_str(), surf.Width(), surf.Height(),
                surf.UsedWarp() ? "WARP" : "GPU", o.reduce ? " reduce" : "", surf.IsRich() ? "rich" : "standard");

    std::vector<double> times = o.times;
    if (times.empty())
        for (double t = 0.0; t <= 2500.0 + 1e-9; t += 1000.0 / o.fps) times.push_back(t);
    std::sort(times.begin(), times.end());
    const double maxT = times.back();

    sp::SplashInfo info = MakeDumpInfo(o);
    const int n = static_cast<int>(info.steps.size());
    const sp::CalibrateEvents& ev = sp::DefaultCalibrateEvents();
    sp::GaugeFastDriver drv;
    // ---- 窓をまたぐ引き継ぎ（W2 BD-B5）: --handoff-rect があるときだけ。実窓（SplashScreen.cpp）と同じ Driver と ApplyToFrame を通す
    const bool haveHandoff = o.handoffRect.size() >= 4;
    sp::handoff::Driver hdrv(o.reduce);
    sp::handoff::LogoBox hTargetBox, hStartBox;
    double hOriginX = 0.0, hOriginY = 0.0, hAnchor = -1.0, hFinishSeen = -1.0;
    sp::handoff::IRect hFlightRect;
    sp::handoff::DriverOutput hLast;
    nlohmann::json hRows = nlohmann::json::array();
    if (haveHandoff)
    {
        const double hsc = static_cast<double>(o.dpi) * static_cast<double>(lay.fit);
        hOriginX = o.handoffOrigin.size() >= 2 ? o.handoffOrigin[0] : std::floor((2560.0 - surf.Width()) * 0.5);
        hOriginY = o.handoffOrigin.size() >= 2 ? o.handoffOrigin[1] : std::floor((1440.0 - surf.Height()) * 0.5);
        hTargetBox = sp::handoff::BoxFromRect(o.handoffRect[0], o.handoffRect[1], o.handoffRect[2], o.handoffRect[3]);
        hStartBox = sp::handoff::StartBoxFromHub(hOriginX + lay.geo.dcx * hsc, hOriginY + lay.geo.dcy * hsc, lay.geo.K * hsc);
        hFlightRect = sp::handoff::FlightWindowRect(hStartBox, hTargetBox);
    }
    // A/V 検証用の音（W1-BD8）: 実デバイスを開かず、実窓と同じ CalibrateSequencer をオフラインで回す。窓の経路（SplashScreen.cpp）と同じ順序でコマンドを出す
    std::unique_ptr<sp::CalibrateSequencer> aseq;
    std::vector<float> audio;   // ステレオ interleaved。先頭サンプル = タイムライン 0ms
    if (const auto bank = CalibrateSound::LoadBankOffline(); bank && bank->Valid())
    {
        aseq = std::make_unique<sp::CalibrateSequencer>(bank, o.reduce);
        aseq->Begin();
    }
    else std::fprintf(stderr, "splash-dump: 起動音の音源（exe の RCDATA）を読めないので audio.wav は書きません\n");
    auto renderAudioTo = [&](double ms)
    {
        if (!aseq) return;
        const std::int64_t target = sp::seq::MsToFrame(ms);
        while (aseq->OutFrame() < target)
        {
            const int n = static_cast<int>(std::min<std::int64_t>(1024, target - aseq->OutFrame()));
            const size_t at = audio.size();
            audio.resize(at + static_cast<size_t>(n) * 2);
            aseq->Render(audio.data() + at, n);
        }
    };
    double skipCutoffMs = -1.0;   // スキップが効いた時点のタイムライン時刻。これより後のイベント（スキップで鳴らなくなる音）は event 列に載せない
    std::vector<double> skip = o.skipAt;
    std::sort(skip.begin(), skip.end());
    size_t nextSkip = 0;

    // 更新の時刻列 = 60Hz の格子 + 書き出す時刻（単調）
    std::vector<double> ticks;
    for (double t = 0.0; t <= maxT + 1e-9; t += 1000.0 / 60.0) ticks.push_back(t);
    for (double t : times) ticks.push_back(t);
    for (double t : skip) ticks.push_back(t);
    std::sort(ticks.begin(), ticks.end());
    ticks.erase(std::unique(ticks.begin(), ticks.end()), ticks.end());

    const int W = surf.Width(), H = surf.Height();
    std::vector<uint8_t> px(static_cast<size_t>(W) * static_cast<size_t>(H) * 4);
    std::ofstream csv(o.dir / "frames.csv");
    // t / phase / percent は classic の frames.csv と同じ列（splash_contact_sheet.py 互換）。
    // t は【その絵の正規タイムライン上の時刻[秒]】（GaugeFrame.timelineMs / 1000）。tMs は仮想の壁時計[ms]（速い経路では同じ値）。
    // 後ろの 4 列は A/V 検証用（W1-BD8。tools/check_splash_av.py が読む。契約はその冒頭）:
    //   event  = 前の絵のタイムライン時刻（含まない）〜この絵の時刻（含む）に入る音のイベント。"kind:index"（events.json と同じ名前）を ';' でつなぐ。無ければ空
    //            スキップが効いた後は載せない（鳴らなくなるため。スキップの LockTail は載らない）。Reduce Motion は絵が最初から静止で、ロック（latch:0）は表の時刻のまま載る（検査の対象外）
    //            既定の書き出し（0〜2500ms）には end:0（3750ms）は入らない
    //   frame  = 出力 fps の格子での番号（round(t * fps)）
    //   gpu_ms = Draw の GPU 時間（D3D11 のタイムスタンプ。読めなければ -1）、cpu_ms = Draw 呼び出しの CPU 時間
    csv << "index,tMs,needleDeg,locked,file,t,phase,percent,event,frame,gpu_ms,cpu_ms\n";
    surf.EnableGpuTiming(true);
    double prevTimelineMs = -1.0;
    size_t wi = 0;
    int written = 0;
    double drawSum = 0.0, drawMax = 0.0, copySum = 0.0;
    auto wall = [] { LARGE_INTEGER c, f; QueryPerformanceCounter(&c); QueryPerformanceFrequency(&f); return static_cast<double>(c.QuadPart) * 1000.0 / static_cast<double>(f.QuadPart); };
    int lastStep = -1;
    for (double t : ticks)
    {
        renderAudioTo(t);   // 音は壁時計 t まで描き置く（以降の予約は t より後ろにしか入らない）
        const bool finishReq = t >= o.finishAtMs;
        const double prog = std::min(0.995, sp::Clamp01(t / std::max(1.0, o.finishAtMs)) * 0.995);
        sp::GaugeFrame f;
        bool locked = false;
        double dispProg = prog;
        if (o.reduce)
        {
            const double finMs = finishReq ? o.finishAtMs : std::nan("");
            f = sp::EvaluateGauge(sp::GaugePath::Reduce, t, 0.f, ev, sp::GaugeExitStartMs(ev.pingMs, finMs));
            locked = finishReq;
            while (nextSkip < skip.size() && skip[nextSkip] <= t + 1e-9)   // Reduce Motion でも音はロック以降へ（絵は最初から静的）
            {
                double used = t;
                if (aseq && aseq->Skip(t, &used) && skipCutoffMs < 0.0) skipCutoffMs = t;
                ++nextSkip;
            }
        }
        else
        {
            // 窓の経路（SplashScreen.cpp）と同じ順序: 持ち替えの可否 → Update → スキップ（音が描き終えた時刻に絵も合わせる）→ 予約の取り消しと追加
            if (drv.HandOverPending(t, finishReq) && aseq && !aseq->HandOver(t)) drv.VetoHandOver();
            drv.Update(t, static_cast<float>(prog), finishReq);
            while (nextSkip < skip.size() && skip[nextSkip] <= t + 1e-9)
            {
                const double preTl = drv.Frame(t).timelineMs;
                double used = t;
                if (aseq) aseq->Skip(t, &used);
                drv.Skip(used);
                if (drv.Skipped() && skipCutoffMs < 0.0) skipCutoffMs = preTl;
                ++nextSkip;
            }
            if (aseq)
            {
                for (std::uint32_t id : drv.TakeCancelledCueIds()) aseq->CancelCue(id);
                for (const sp::GaugeCue& c : drv.TakeCues()) aseq->AddCue(c);
            }
            f = drv.Frame(t);
            const double lw = drv.LockWallMs();
            // 完了要求の前にスキップしても「完了」の扱いにしない（窓の SplashScreen.cpp と同じ。読み込みはまだ続いている）
            locked = drv.FinishObserved() && !std::isnan(lw) && t >= lw;
            // 工程・進捗の表示は絵のタイムラインに合わせる（スキップで絵が先へ飛んだ分、読み込みも進んだ扱い。
            // 100% と「完了」の文言だけが先に進み、工程の帯と表題欄が 02/05・校正中のまま残らないように。スキップなしでは t と同じ）
            if (drv.Skipped()) dispProg = std::min(0.995, sp::Clamp01(static_cast<double>(f.timelineMs) / std::max(1.0, o.finishAtMs)) * 0.995);
        }
        if (haveHandoff)
        {
            if (finishReq && hFinishSeen < 0.0) hFinishSeen = t;
            if (o.reduce) f.fadeOutT = static_cast<float>(sp::Clamp01(static_cast<double>(f.fadeOutT) * (sp::gauge::kFadeOutMs / sp::handoff::kFadeMs)));
            if (locked)
            {
                if (hAnchor < 0.0) hAnchor = o.reduce ? t : std::max(drv.LockWallMs(), hFinishSeen);
                sp::handoff::DriverInput in;
                in.sinceLockMs = t - hAnchor;
                in.hasTarget = o.handoffAtMs < 0.0 || in.sinceLockMs >= o.handoffAtMs;
                in.targetGen = 1;
                in.target = hTargetBox;
                in.startValid = true;
                in.start = hStartBox;
                in.flightAvailable = true;
                hLast = hdrv.Update(in);
                if (aseq && hLast.swapToNoPing) aseq->SwapToNoPing(t);
                if (aseq && hLast.schedulePing) aseq->SchedulePing(hAnchor + hLast.pingSinceLockMs);
                sp::handoff::ApplyToFrame(hLast, f, hOriginX, hOriginY);
            }
        }
        const int step = std::min(n - 1, static_cast<int>(dispProg * n));
        if (step > lastStep)
        {
            // スキップで工程が飛んだときも、飛ばした工程の秒数を自然に通ったときと同じ値で埋める
            for (int k = std::max(0, lastStep); lastStep >= 0 && k < step; ++k) info.steps[static_cast<size_t>(k)].sec = 0.20 + 0.11 * k;
            lastStep = step;
        }
        info.stepCur = std::max(0, lastStep);
        static const wchar_t* const kTitles[5] = { L"コアを初期化中", L"グラフィックスデバイスを初期化中", L"シェーダーとパイプラインを構築中", L"アセットを読み込み中", L"エディタUIを初期化中" };
        info.stepTitle = locked ? L"校正完了" : kTitles[std::min(info.stepCur, 4)];
        info.stepDetail = locked ? L"すべての工程が完了しました" : (!o.statusPrefix.empty() ? o.statusPrefix : o.loadingMode ? L"シーンのデータを読み込んでいます" : L"8,536 / 12,480 件");
        info.progress = locked ? 1.0 : dispProg;
        if (wi >= times.size() || std::fabs(t - times[wi]) > 1e-9) continue;
        ++wi;
        const double d0 = wall();
        if (!surf.Draw(f, info)) { std::fprintf(stderr, "splash-dump: 描画に失敗 (t=%.1f): %s\n", t, surf.LastError().c_str()); return 1; }
        const double d1 = wall();
        if (!offscreen.CopyTo(px.data(), W * 4)) { std::fprintf(stderr, "splash-dump: 読み戻しに失敗\n"); return 1; }
        const double d2 = wall();
        drawSum += d1 - d0; drawMax = std::max(drawMax, d1 - d0); copySum += d2 - d1;
        char name[64];
        std::snprintf(name, sizeof(name), "kf_%04d_ms.png", static_cast<int>(std::lround(t)));
        if (!WritePng(o.dir / name, px.data(), W, H)) { std::fprintf(stderr, "splash-dump: PNG を書けません: %s\n", name); return 1; }
        std::string evs;
        const double tlMs = static_cast<double>(f.timelineMs);
        constexpr double kEps = 1.5e-4;   // timelineMs は float（2.5 秒付近で 2.4e-4ms 刻み）
        for (const auto& e : sp::calibrate::kEvents)
        {
            if (!(e.tMs > prevTimelineMs + kEps && e.tMs <= tlMs + kEps)) continue;
            if (skipCutoffMs >= 0.0 && e.tMs > skipCutoffMs + kEps) continue;
            if (!evs.empty()) evs += ';';
            evs += EventKindName(e.kind);
            evs += ':';
            evs += std::to_string(e.index);
        }
        prevTimelineMs = tlMs;
        char row[360];
        std::snprintf(row, sizeof(row), "%d,%.1f,%.2f,%d,%s,%.9f,%s,%.1f,%s,%ld,%.4f,%.4f\n", written, t, f.needleDeg, f.locked ? 1 : 0, name, tlMs / 1000.0,
                      locked ? "locked" : (finishReq ? "finish" : "gauge"), info.progress * 100.0, evs.c_str(),
                      std::lround(tlMs * o.fps / 1000.0), surf.LastGpuMs(), d1 - d0);
        csv << row;
        if (haveHandoff)
        {
            nlohmann::json hr = { {"tMs", t}, {"file", name}, {"phase", f.handoffPhase}, {"handoffT", f.handoffT}, {"pinT", f.pinT}, {"fadeOutT", f.fadeOutT} };
            if (f.handoffPhase >= 1 && f.logoRectPx[2] > 0.f)
            {
                hr["boxScreen"] = { hLast.box.x, hLast.box.y, hLast.box.sz };
                std::vector<std::uint8_t> fpx;
                if (surf.DumpFlight(f, hFlightRect.w, hFlightRect.h, static_cast<float>(hOriginX - hFlightRect.x), static_cast<float>(hOriginY - hFlightRect.y), fpx))
                {
                    char fname[64];
                    std::snprintf(fname, sizeof(fname), "flight_%04d_ms.png", static_cast<int>(std::lround(t)));
                    WritePng(o.dir / fname, fpx.data(), hFlightRect.w, hFlightRect.h, /*premultiplied*/ true);
                    hr["flightFile"] = fname;
                }
            }
            hRows.push_back(std::move(hr));
        }
        ++written;
    }
    if (haveHandoff)
    {
        nlohmann::json hj = {
            {"version", 1}, {"origin", {hOriginX, hOriginY}}, {"reduce", o.reduce}, {"anchorMs", hAnchor},
            {"path", static_cast<int>(hdrv.GetPath())}, {"degradeReason", static_cast<int>(hdrv.Reason())},
            {"startBox", {hStartBox.x, hStartBox.y, hStartBox.sz}}, {"targetBox", {hTargetBox.x, hTargetBox.y, hTargetBox.sz}},
            {"flightRect", {hFlightRect.x, hFlightRect.y, hFlightRect.w, hFlightRect.h}},
            {"flightStartSinceLockMs", hdrv.FlightStartSinceLockMs()}, {"pinSinceLockMs", hdrv.PinSinceLockMs()},
            {"noPingSwapped", aseq ? aseq->NoPingSwapped() : false}, {"pingFrame", aseq ? aseq->PingFrame() : -1},
            {"rows", hRows} };
        std::ofstream hf(o.dir / "handoff.json", std::ios::binary);
        hf << hj.dump(2) << "\n";
    }
    // av.json / audio.wav（tools/check_splash_av.py の契約）。layout は画素の縁を原点とする連続座標。regions（黄の許可領域）は出さない
    {
        const float sc = o.dpi * lay.fit;
        const sp::GaugeGeo& g = lay.geo;
        const double needleLen = (g.rTickOut - 6.f) * sc;
        const double hubR = uno::brand::kHubR * g.K * sc;
        const double halfW = 0.5 * std::max(sp::gauge_layout::kNeedleW0 * sp::gauge_layout::kNeedleWScaleRoot,
                                            sp::gauge_layout::kNeedleW1 * sp::gauge_layout::kNeedleWScaleTip) * g.K * sc;
        const bool haveAudio = aseq && WriteWavPcm16(o.dir / "audio.wav", audio, sp::calibrate::kSampleRate);
        std::ofstream av(o.dir / "av.json");
        char buf[640];
        std::snprintf(buf, sizeof(buf),
                      "{\"version\":1,\"fps\":%.6g,\"dpiScale\":%.6g,%s\"audioOriginMs\":0.0,\n"
                      " \"layout\":{\"hub\":[%.6f,%.6f],\"needleLenPx\":%.6f,\"hubRadiusPx\":%.6f,\"needleHalfWidthPx\":%.6f}}\n",
                      o.fps, static_cast<double>(o.dpi), haveAudio ? "\"audio\":\"audio.wav\"," : "",
                      static_cast<double>(g.dcx * sc), static_cast<double>(g.dcy * sc), needleLen, hubR, halfW);
        av << buf;
    }
    std::printf("splash-dump: %d 枚 -> %ls  draw avg %.2f ms max %.2f ms  readback avg %.2f ms  staticBakes=%u\n", written, o.dir.c_str(),
                written ? drawSum / written : 0.0, drawMax, written ? copySum / written : 0.0, surf.StaticBakeCount());
    return 0;
}

} // namespace

// ---- 実窓のコードを窓なしで通す自己検査
bool RunSelfTest(int argc, wchar_t** argv, int& exitCode)
{
    std::filesystem::path dir;
    float dpiScale = 1.0f;
    bool requested = false;
    std::vector<double> skipAtMs;      // --splash-skip-at ms,...: Show からの経過時刻で SplashScreen::Skip() を呼ぶ（仮想入力）
    std::vector<double> handoffRect;   // --handoff-rect x,y,w,h[,dpi]（W2 BD-B5）
    double handoffAtMs = -1.0;
    for (int i = 1; i < argc; ++i)
    {
        const std::wstring a = argv[i];
        if (a == L"--splash-skip-at" && i + 1 < argc) skipAtMs = ParseNumList(argv[++i]);
        else if (a == L"--splash-selftest" && i + 1 < argc) { dir = argv[++i]; requested = true; }
        else if (a == L"--dpi-scale" && i + 1 < argc) { float s = 1.0f; if (dpi::ParseScale(Narrow(argv[++i]), s)) dpiScale = s; }
        else if (a == L"--handoff-rect" && i + 1 < argc) handoffRect = ParseNumList(argv[++i]);   // x,y,w,h[,dpi]（スクリーン座標の物理 px）
        else if (a == L"--handoff-at-ms" && i + 1 < argc) handoffAtMs = _wtof(argv[++i]);       // Finish からこの ms 後に目標を渡す（既定 = Finish の前に渡す）
        else if (a == L"--reduce-motion") SetEnvironmentVariableW(L"UNO_SPLASH_REDUCE_MOTION", L"1");   // この selftest だけ（OS の設定は触らない）
    }
    if (!requested) return false;
    const bool haveHandoff = handoffRect.size() >= 4;
    auto sendTarget = [&] {
        splash::HandoffTarget t;
        t.x = static_cast<int>(std::lround(handoffRect[0])); t.y = static_cast<int>(std::lround(handoffRect[1]));
        t.w = static_cast<int>(std::lround(handoffRect[2])); t.h = static_cast<int>(std::lround(handoffRect[3]));
        t.dpi = handoffRect.size() >= 5 ? static_cast<float>(handoffRect[4]) : 1.0f;
        splash::SetHandoffTarget(t);
    };
    exitCode = 1;
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (dpiScale != 1.0f) dpi::SetOverride(dpiScale);
    std::ofstream log(dir / "selftest.txt");

    auto cpuSec = [] {
        FILETIME c, e, k, u;
        GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u);
        auto v = [](FILETIME f) { return static_cast<double>((static_cast<unsigned long long>(f.dwHighDateTime) << 32) | f.dwLowDateTime) * 1e-7; };
        return v(k) + v(u);
    };
    auto wallSec = [] { LARGE_INTEGER c, f; QueryPerformanceCounter(&c); QueryPerformanceFrequency(&f); return static_cast<double>(c.QuadPart) / static_cast<double>(f.QuadPart); };

    // 開発ツリー/配布のどちらでもロゴを探す（プレビューと同じ）
    std::wstring logo;
    {
        wchar_t exe[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::filesystem::path base = std::filesystem::path(exe).parent_path();
        for (int up = 0; up < 5 && logo.empty(); ++up)
        {
            const auto cand = base / L"assets" / L"editor" / L"icons" / L"logo.png";
            if (std::filesystem::exists(cand, ec)) logo = cand.wstring();
            base = base.parent_path();
        }
    }
    std::string logoU8;
    for (wchar_t c : logo) logoU8.push_back(c < 128 ? static_cast<char>(c) : '?');   // 検証用: 非 ASCII のパスは想定しない

    SplashScreen::SetTestNoShow(true);
    const std::wstring kSelftestScene = L"scenes/selftest_scene.json";
    const double w0 = wallSec(), c0 = cpuSec();
    SplashScreen::Show(kEngineName, std::string("v") + kEngineVersion, logoU8);
    log << "IsShowing after Show: " << (SplashScreen::IsShowing() ? "yes" : "no") << "\n";
    if (!SplashScreen::IsShowing()) { log << "FAIL: スレッドが起動しない\n"; return true; }
    SplashScreen::SetProjectInfo("selftest", WideToUtf8Local(kSelftestScene));   // 表題欄のシーン名（本番と同じ口）

    // 初期化の流れを模す（メインスレッドがブロックしても止まらないことを確かめるため、途中で 700ms 固まる）
    const sp::Stage seq[] = { sp::Stage::UpdateCheck, sp::Stage::Window, sp::Stage::Graphics, sp::Stage::Audio, sp::Stage::Physics,
                              sp::Stage::Shaders, sp::Stage::Assets, sp::Stage::Scripts, sp::Stage::ShadowMap, sp::Stage::EditorUi,
                              sp::Stage::Renderer, sp::Stage::EnvMap, sp::Stage::Finalize };
    const double tStart = wallSec();
    size_t skipIdx = 0;
    std::sort(skipAtMs.begin(), skipAtMs.end());
    auto pumpSkips = [&] {
        while (skipIdx < skipAtMs.size() && (wallSec() - w0) * 1000.0 >= skipAtMs[skipIdx]) { sp::RequestSplashSkip(); ++skipIdx; }
    };
    for (sp::Stage st : seq)
    {
        pumpSkips();
        SplashScreen::SetStage(st);
        if (st == sp::Stage::Renderer) Sleep(700);   // 重い処理（メインスレッドが固まる）
        else Sleep(180);
    }
    const auto before = SplashScreen::GetTestStats();
    const double initElapsed = wallSec() - tStart;
    log << "frames during ~" << initElapsed << " s of init (incl. a 700 ms main-thread freeze): " << before.frames << "\n";

    // 終了: リング完成 → 周回 → ポン → メイン窓（コールバック）→ 退場
    double cbAt = -1.0;
    const double finishReq = wallSec();
    if (haveHandoff && handoffAtMs < 0.0) sendTarget();   // 本番と同じく、Finish を呼ぶ側（メインスレッド）が目標を渡す
    SplashScreen::Finish([&] { cbAt = wallSec() - finishReq; });
    double doneAt = -1.0;
    bool targetSent = haveHandoff && handoffAtMs < 0.0;
    double ph1At = -1.0, ph2At = -1.0, ph3At = -1.0;   // PollHandoff().phase が 1 / 2 / 3 以上になった最初の時刻（Finish からの壁時計 s。コールバックとの順序の検査用）
    while (wallSec() - finishReq < 6.0)
    {
        if (haveHandoff)
        {
            const int phNow = sp::PollHandoff().phase;
            const double nowS = wallSec() - finishReq;
            if (phNow >= 1 && ph1At < 0.0) ph1At = nowS;
            if (phNow >= 2 && ph2At < 0.0) ph2At = nowS;
            if (phNow >= 3 && ph3At < 0.0) ph3At = nowS;
        }
        if (haveHandoff && !targetSent && (wallSec() - finishReq) * 1000.0 >= handoffAtMs) { sendTarget(); targetSent = true; }
        pumpSkips();
        SplashScreen::PumpMainThread();
        if (!SplashScreen::IsShowing()) { doneAt = wallSec() - finishReq; break; }
        Sleep(8);
    }
    const double w1 = wallSec(), c1 = cpuSec();
    const auto st = SplashScreen::GetTestStats();
    const sp::TimingParams tp;
    const double expectCb = tp.ReadyDur();
    log << "renderer: " << (st.d2d ? "D2D" : "GDI+ fallback") << (st.warp ? " (WARP)" : "") << "\n";
    log << "frames total: " << st.frames << "  lifetime " << st.lifetimeSec << " s  => " << (st.lifetimeSec > 0 ? st.frames / st.lifetimeSec : 0) << " fps\n";
    log << "render+copy+ULW per frame: avg " << st.avgRenderMs << " ms  max " << st.maxRenderMs << " ms\n";
    log << "splash thread CPU: total " << st.threadCpuSec << " s (D3D/D2D 立ち上げ込み)  steady " << st.steadyCpuPercent << " % of one core\n";
    log << "process CPU: " << (c1 - c0) << " s over " << (w1 - w0) << " s wall => " << 100.0 * (c1 - c0) / (w1 - w0) << " % of one core (whole test process)\n";
    log << "showMainWindow callback at +" << cbAt << " s after Finish (expected >= " << expectCb << " s)\n";
    log << "splash gone at +" << doneAt << " s after Finish (expected ~" << expectCb + tp.transitionDur << " s)\n";
    // UNO_SPLASH_FORCE_GDI=1 のときは縮退経路（GDI+）を通す検査なので、D2D でなくてよい
    const bool forcedGdi = GetEnvironmentVariableW(L"UNO_SPLASH_FORCE_GDI", nullptr, 0) > 0;
    const bool gaugeStyle = sp::UseGaugeStyle() && !forcedGdi;
    bool ok = false;
    nlohmann::json j = nlohmann::json::object();
    if (gaugeStyle)
    {
        // Graphite Gauge: 本体はロックの瞬間に出る（完了要求から 0.3〜1.7 秒の最終接近、または正規のタイムライン）。
        // 退場（ピン → 窓のフェード 180ms）まで見届けて消える。時刻は SplashGaugeMotion.h の規則（絶対値は固定しない）。
        log << "style: Graphite Gauge" << (sp::ReduceMotionRequested() ? " (Reduce Motion)" : "") << "\n";
        ok = st.d2d && st.frames > 100 && cbAt >= 0.0 && cbAt < 4.0 && doneAt > cbAt && doneAt < cbAt + 2.5;
    }
    else
    {
        ok = (st.d2d || forcedGdi) && st.frames > 100 && cbAt >= expectCb - 0.05 && cbAt < expectCb + 0.5 && doneAt > cbAt && doneAt < expectCb + tp.transitionDur + 0.6;
    }
    // 表題欄（W2-BS0 / G48）: 本番の経路（SplashScreen のスレッドが組んだ図番・GPU 行・シーン名）を JSON に出して検査する。
    //   図番 = UN-<版>、GPU 行 = 名前と Driver（WARP は "WARP · Driver —"）、シーン名 = SetProjectInfo の値、ドライバ版の取得は 5 ms 未満、個人情報なし
    if (gaugeStyle)
    {
        const sp::TitleBlockSnapshot tb = sp::GetTitleBlockSnapshotForTest();
        const std::wstring expectNo = sp::DrawingNumberFromVersion(sp::Utf8ToWide(kEngineVersion));
        const std::wstring gpuLine = tb.verLines.size() >= 2 ? tb.verLines[1] : std::wstring();
        const bool noOk = tb.valid && tb.drawingNo.rfind(L"UN-", 0) == 0 && tb.drawingNo == expectNo;
        const bool gpuOk = !gpuLine.empty() && gpuLine.find(L"Driver ") != std::wstring::npos &&
                           (tb.warp ? gpuLine == L"WARP · Driver —" : (!tb.adapterName.empty() && gpuLine.rfind(tb.adapterName, 0) == 0));
        const bool sceneOk = tb.sceneName == kSelftestScene;
        const bool timeOk = tb.driverQueryMs < 5.0;
        const bool privOk = !ContainsPersonalInfo(tb.verLines);
        j["drawingNo"] = WideToUtf8Local(tb.drawingNo);
        j["expectedDrawingNo"] = WideToUtf8Local(expectNo);
        nlohmann::json vl = nlohmann::json::array();
        for (const auto& l : tb.verLines) vl.push_back(WideToUtf8Local(l));
        j["verLines"] = vl;
        j["gpuLine"] = WideToUtf8Local(gpuLine);
        j["adapterName"] = WideToUtf8Local(tb.adapterName);
        j["warp"] = tb.warp;
        j["sceneName"] = WideToUtf8Local(tb.sceneName);
        j["driverQueryMs"] = tb.driverQueryMs;
        j["checks"] = { {"drawingNo", noOk}, {"gpuLine", gpuOk}, {"sceneName", sceneOk}, {"driverQueryUnder5ms", timeOk}, {"noPersonalInfo", privOk} };
        log << "title block: drawingNo=" << j["drawingNo"].get<std::string>() << " gpu=" << j["gpuLine"].get<std::string>()
            << " scene=" << j["sceneName"].get<std::string>() << " driverQueryMs=" << tb.driverQueryMs
            << " checks(no/gpu/scene/time/priv)=" << noOk << gpuOk << sceneOk << timeOk << privOk << "\n";
        ok = ok && noOk && gpuOk && sceneOk && timeOk && privOk;
    }
    // 表示器（W2 BD-B3 / G15）: DComp の合成スワップチェーン。読み戻し 0、CPU 2.0ms / 1 コア 15% 以下、間隔の揺らぎ、縮退の順
    {
        const sp::PresenterStatsEx ps = sp::GetPresenterStatsEx();
        const std::string name = ps.base.presenter ? ps.base.presenter : "";
        const bool noDcomp = GetEnvironmentVariableW(L"UNO_SPLASH_NO_DCOMP", nullptr, 0) > 0 || GetEnvironmentVariableW(L"UNO_SPLASH_FAIL_DCOMP", nullptr, 0) > 0;
        const std::string expect = forcedGdi ? "gdi+" : ((!gaugeStyle || noDcomp) ? "ulw" : "dcomp");
        const bool nameOk = name == expect;
        const bool readOk = name != "dcomp" || ps.base.readbackBytes == 0;
        // 1 コアの割合の上限は実際に描いたレート（リフレッシュと上限の小さい方）に比例させる（165Hz で 60Hz 基準の 15% は厳しすぎる）
        const double budgetHz = (ps.capHz > 0.0 && ps.base.refreshHz > ps.capHz) ? ps.capHz : ps.base.refreshHz;
        const bool cpuOk = name != "dcomp" || sp::CpuWithinBudget(ps.base.cpuAvgMs, ps.base.cpuCorePct, budgetHz);
        const bool intervalOk = ps.verdict != sp::IntervalVerdict::Fail;
        const bool vramOk = name != "dcomp" || ps.peakVramMb <= 40.0;   // 参考: プロセス全体の値
        const bool fontOk = ps.fontLoadMs < 0.0 || ps.fontLoadMs <= 5.0;
        auto num = [](double v) { return v < 0.0 ? nlohmann::json(nullptr) : nlohmann::json(v); };
        j["presenter"] = name;
        j["style"] = ps.style;   // W2 BD-B8: 設定ファイルの無い状態の既定は "rich"（--splash-style standard で "standard"）
        j["cpuAvgMs"] = ps.base.cpuAvgMs;
        j["cpuMaxMs"] = ps.base.cpuMaxMs;
        j["cpuCorePct"] = ps.base.cpuCorePct;
        j["cpuCoreBudgetPct"] = sp::CpuCoreBudgetPct(budgetHz);
        j["intervalP50Ms"] = num(ps.base.intervalP50Ms);
        j["intervalP99Ms"] = num(ps.base.intervalP99Ms);
        j["intervalJitterP99Ms"] = num(ps.jitterP99Ms);
        j["refreshHz"] = ps.base.refreshHz;
        j["readbackBytes"] = ps.base.readbackBytes;
        j["intervalSource"] = ps.intervalSource;
        j["peakVramMb"] = ps.peakVramMb;
        j["vramWithin40Mb"] = vramOk;
        j["hdr"] = ps.base.hdr;
        j["pace"] = ps.pace;
        j["intervalVerdict"] = sp::VerdictName(ps.verdict);
        j["intervalSamples"] = ps.intervalSamples;
        j["multiBeatSamples"] = ps.multiBeat;
        j["clockAdvanced"] = ps.clockAdvanced;
        j["sdrWhiteNits"] = ps.sdrWhiteKnown ? nlohmann::json(ps.sdrWhiteNits) : nlohmann::json(nullptr);
        j["trailLines"] = ps.trailLines;
        j["capHz"] = ps.capHz;
        j["fontLoadMs"] = num(ps.fontLoadMs);
        j["firstFrameMs"] = num(ps.firstFrameMs);
        j["presenterChecks"] = { {"presenter", nameOk}, {"readbackZero", readOk}, {"cpuBudget", cpuOk}, {"intervalJitter", intervalOk}, {"fontDelayUnder5ms", fontOk} };
        log << "presenter: " << name << " (expected " << expect << ") pace=" << ps.pace << " refresh=" << ps.base.refreshHz << " Hz hdr=" << ps.base.hdr
            << " readbackBytes=" << ps.base.readbackBytes << " cpuAvg=" << ps.base.cpuAvgMs << " ms cpuMax=" << ps.base.cpuMaxMs << " ms core=" << ps.base.cpuCorePct
            << "% interval p50/p99=" << ps.base.intervalP50Ms << "/" << ps.base.intervalP99Ms << " ms jitterP99=" << ps.jitterP99Ms << " ms verdict="
            << sp::VerdictName(ps.verdict) << " samples=" << ps.intervalSamples << " multiBeat=" << ps.multiBeat << " fontLoad=" << ps.fontLoadMs << " ms\n";
        ok = ok && nameOk && readOk && cpuOk && intervalOk && fontOk;
    }
    // 窓をまたぐ引き継ぎ（W2 BD-B5）: phase の順序（1 → 2 → 3）と時刻、重なった時刻の目標との差、飛行窓の VRAM（増分が引き継ぎの間だけで 30MB 以下・終了後に戻る）
    if (gaugeStyle)
    {
        const sp::handoff::HandoffStats hs = sp::handoff::GetHandoffStats();
        const sp::HandoffState ps = sp::PollHandoff();
        auto num = [](double v) { return v < 0.0 ? nlohmann::json(nullptr) : nlohmann::json(v); };
        nlohmann::json h = nlohmann::json::object();
        h["requested"] = haveHandoff;
        h["reduceMotion"] = hs.reduceMotion;
        h["path"] = hs.path;              // 0 未判定 / 1 速い経路 / 2 遅着 / 3 遅着の待ち / 4 縮退 / 5 Reduce Motion
        h["degradeReason"] = hs.degradeReason;
        h["finalPhase"] = hs.finalPhase;
        h["pollPhase"] = ps.phase;
        h["flightWindowCreated"] = hs.flightWindowCreated;
        h["noPingSwapped"] = hs.noPingSwapped;
        h["pingScheduled"] = hs.pingScheduled;
        h["lockTimelineMs"] = num(hs.lockTimelineMs);
        h["decisionTimelineMs"] = num(hs.decisionTimelineMs);
        h["flightStartTimelineMs"] = num(hs.flightStartTimelineMs);
        h["overlapTimelineMs"] = num(hs.overlapTimelineMs);
        h["doneTimelineMs"] = num(hs.doneTimelineMs);
        h["overlapSinceLockMs"] = (hs.overlapTimelineMs >= 0.0 && hs.lockTimelineMs >= 0.0) ? nlohmann::json(hs.overlapTimelineMs - hs.lockTimelineMs) : nlohmann::json(nullptr);
        h["overlapErrorPx"] = num(hs.overlapErrorPx);
        h["phaseSequence"] = { hs.phaseSequence[0], hs.phaseSequence[1], hs.phaseSequence[2], hs.phaseSequence[3] };   // phase 1 / 2 / 3 / -1 を見た順（0 = 見ていない）
        h["vramBeforeMb"] = num(hs.vramBeforeMb);
        h["vramPeakMb"] = num(hs.vramPeakMb);
        h["vramAfterMb"] = num(hs.vramAfterMb);
        h["flightW"] = hs.flightW;
        h["flightH"] = hs.flightH;
        h["retargets"] = hs.retargets;
        h["targetSeen"] = hs.targetSeen;
        // 検査: 引き継ぎが要求され、飛行窓が使えた（縮退でも Reduce Motion でもない）ときだけ順序・誤差・VRAM を判定する。縮退・Reduce は「完走した」ことだけ
        const bool flew = haveHandoff && hs.flightWindowCreated && (hs.path == 1 || hs.path == 2);
        // 速い経路（目標が Finish の前に届く）を DComp で通す環境では、飛行窓が出て path = 1 で完走することを必須にする（沈黙の縮退で検査が素通りしないように）。
        // DComp が使えない環境（GDI+ / ULW / UNO_SPLASH_NO_DCOMP）は、明示の環境スキップとして記録する。
        const sp::PresenterStatsEx pse = sp::GetPresenterStatsEx();
        const bool dcompOn = pse.base.presenter && std::string(pse.base.presenter) == "dcomp";
        const bool expectFly = haveHandoff && !hs.reduceMotion && handoffAtMs < 0.0 && dcompOn;
        const bool envSkip = haveHandoff && !hs.reduceMotion && handoffAtMs < 0.0 && !dcompOn;
        const bool flyOk = !expectFly || (hs.flightWindowCreated && hs.path == 1 && hs.finalPhase == 3);
        // Finish → メイン窓を出すコールバック → phase 1 → 2 → 3（コールバックは phase 1 より先。1 回の巡回 = 30ms の余裕）
        const bool cbOrderOk = !expectFly || (cbAt >= 0.0 && ph1At >= 0.0 && cbAt <= ph1At + 0.03 && ph1At <= ph2At && ph2At <= ph3At);
        const bool orderOk = !flew || (hs.phaseSequence[0] > 0 && hs.phaseSequence[1] > hs.phaseSequence[0] && hs.phaseSequence[2] > hs.phaseSequence[1]);
        const bool errOk = !flew || (hs.overlapErrorPx >= 0.0 && hs.overlapErrorPx <= 0.5);
        const double vramInc = (hs.vramBeforeMb >= 0.0 && hs.vramPeakMb >= 0.0) ? hs.vramPeakMb - hs.vramBeforeMb : -1.0;
        const double vramRes = (hs.vramBeforeMb >= 0.0 && hs.vramAfterMb >= 0.0) ? hs.vramAfterMb - hs.vramBeforeMb : -1.0;
        // 飛ぶはずの環境では VRAM が読めなかったことも失敗にする（読めないまま素通りしない）
        const bool vramOk = !flew || (vramInc < 0.0 ? !expectFly : (vramInc <= 30.0 && vramRes <= 4.0));   // 4MB = ドライバの確保の揺れ
        const bool reduceOk = !(haveHandoff && hs.reduceMotion) || (hs.path == 5 && hs.phaseSequence[1] > 0 && !hs.flightWindowCreated);
        h["vramIncreaseMb"] = num(vramInc);
        h["vramResidualMb"] = num(vramRes);
        h["checks"] = { {"phaseOrder", orderOk}, {"overlapWithin0_5px", errOk}, {"vramWithin30Mb", vramOk}, {"reduceMotionNoFlight", reduceOk},
                        {"flewOnFastPath", flyOk}, {"callbackBeforeFlight", cbOrderOk} };
        h["expectFly"] = expectFly;
        h["envSkip"] = envSkip;   // DComp が無く、飛行の検査を行わなかった（環境スキップ）
        h["callbackAtSec"] = num(cbAt);
        h["phaseWallSec"] = { num(ph1At), num(ph2At), num(ph3At) };
        j["handoff"] = h;
        log << "handoff: path=" << hs.path << " phases(1/2/3/-1 order)=" << hs.phaseSequence[0] << hs.phaseSequence[1] << hs.phaseSequence[2] << hs.phaseSequence[3]
            << " overlapSinceLock=" << (hs.overlapTimelineMs - hs.lockTimelineMs) << " ms err=" << hs.overlapErrorPx << " px vram +" << vramInc << " / residual " << vramRes
            << " MB checks(order/err/vram/reduce)=" << orderOk << errOk << vramOk << reduceOk << "\n";
        if (envSkip) log << "handoff: SKIP（DComp が使えない環境。飛行の検査は行っていない）\n";
        log << "handoff: expectFly=" << expectFly << " flyOk=" << flyOk << " cbAt=" << cbAt << " phase wall(1/2/3)=" << ph1At << "/" << ph2At << "/" << ph3At << " cbOrderOk=" << cbOrderOk << "\n";
        ok = ok && orderOk && errOk && vramOk && reduceOk && flyOk && cbOrderOk;
    }
    {
        std::ofstream jf(dir / "selftest.json", std::ios::binary);
        jf << j.dump(2) << "\n";
    }
    // 700ms 固まっている間も描画が続いていたか（フレーム数が 60fps 相当なら止まっていない）
    ok = ok && static_cast<double>(before.frames) > 60.0 * 0.8 * (initElapsed - 0.3);
    log << (ok ? "RESULT: OK\n" : "RESULT: NG\n");
    exitCode = ok ? 0 : 1;
    return true;
}

// ---- 配布ゲームの起動画面の自己検査（W2-GR1）: --splash-game-selftest <dir> [--splash-game-max-ms N] [--splash-game-accent #RRGGBB]
//   GameRuntime の起動と同じ順序を窓なしで再現する: ShowGameStartup → （重い初期化 = メインスレッドが固まる）→ Finish。
//   「起動画面が重い初期化より前に出る」ことを、1 枚目を載せた時刻（プロセスの生成から）と、メインスレッドが固まっている間に描き続けたかで確かめる。
//   窓は作るが表示しない（SetTestNoShow）。音は鳴らさない（設定ごと検査）。結果は <dir>\game_selftest.json / game_selftest.txt。
bool RunGameSplashSelfTestIfRequested(int argc, wchar_t** argv, int& exitCode)
{
    std::filesystem::path dir;
    bool requested = false;
    double maxFirstMs = 500.0;                 // オーナーの要求: 起動から 0.5 秒未満
    std::string accent;
    for (int i = 1; i < argc; ++i)
    {
        const std::wstring a = argv[i];
        if (a == L"--splash-game-selftest" && i + 1 < argc) { dir = argv[++i]; requested = true; }
        else if (a == L"--splash-game-max-ms" && i + 1 < argc) { maxFirstMs = std::wcstod(argv[++i], nullptr); }
        else if (a == L"--splash-game-accent" && i + 1 < argc) { accent = Narrow(argv[++i]); }
    }
    if (!requested) return false;
    exitCode = 1;
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    std::ofstream log(dir / "game_selftest.txt");
    auto wallSec = [] { LARGE_INTEGER c, f; QueryPerformanceCounter(&c); QueryPerformanceFrequency(&f); return static_cast<double>(c.QuadPart) / static_cast<double>(f.QuadPart); };

    SplashScreen::SetTestNoShow(true);
    sp::GameSplashConfig cfg;
    cfg.title = "テスト用ゲーム";
    cfg.version = "v1.2.3";
    if (!accent.empty()) sp::ApplyGameSplashJson("{\"accent\":\"" + accent + "\"}", cfg);
    const double w0 = wallSec();
    sp::ShowGameStartup(cfg);
    const double showReturnSec = wallSec() - w0;
    log << "ShowGameStartup returned after " << showReturnSec * 1000.0 << " ms; IsShowing=" << (SplashScreen::IsShowing() ? "yes" : "no") << "\n";
    if (!SplashScreen::IsShowing()) { log << "FAIL: スレッドが起動しない\n"; return true; }

    // 重い初期化の模擬（メインスレッドが固まる）。段階は配布ゲームが通るものだけ。最初の重い処理の前に 1 枚目が出ていること。
    const sp::Stage seq[] = { sp::Stage::Window, sp::Stage::Graphics, sp::Stage::Audio, sp::Stage::Physics, sp::Stage::Shaders, sp::Stage::Assets,
                              sp::Stage::Scripts, sp::Stage::ShadowMap, sp::Stage::EditorUi, sp::Stage::Renderer, sp::Stage::EnvMap, sp::Stage::Finalize };
    const double firstAtShowReturn = sp::GameSplashFirstFrameProcessMs();   // Show が戻った時点で出ているか（出ていなくてよい。参考）
    const double heavyStartAge = sp::GameSplashShowCalledProcessMs() + showReturnSec * 1000.0;
    const double h0 = wallSec();
    for (sp::Stage st : seq)
    {
        SplashScreen::SetStage(st);
        if (st == sp::Stage::Scripts || st == sp::Stage::Renderer) Sleep(500);   // 重い処理（PSO・RT の模擬）
        else Sleep(60);
    }
    const double heavySec = wallSec() - h0;
    const auto before = SplashScreen::GetTestStats();
    const double firstFrame = sp::GameSplashFirstFrameProcessMs();
    const bool firstDuringHeavy = firstFrame >= 0.0;   // 重い初期化の間（メインスレッドが固まっている間）に 1 枚目が載った

    // 終了: Finish → ロック → コールバック → 退場
    double cbAt = -1.0, doneAt = -1.0;
    const double finishReq = wallSec();
    SplashScreen::Finish([&] { cbAt = wallSec() - finishReq; });
    while (wallSec() - finishReq < 6.0)
    {
        SplashScreen::PumpMainThread();
        if (!SplashScreen::IsShowing()) { doneAt = wallSec() - finishReq; break; }
        Sleep(8);
    }
    const auto st = SplashScreen::GetTestStats();
    const sp::TitleBlockSnapshot tb = sp::GetTitleBlockSnapshotForTest();
    const sp::PresenterStatsEx ps = sp::GetPresenterStatsEx();
    const bool gaugeStyle = sp::UseGaugeStyle() && GetEnvironmentVariableW(L"UNO_SPLASH_FORCE_GDI", nullptr, 0) == 0;

    const bool shownOk = firstFrame >= 0.0 && firstFrame <= maxFirstMs;
    const bool beforeHeavyOk = firstDuringHeavy && firstFrame < heavyStartAge + heavySec * 1000.0;
    const bool animOk = static_cast<double>(before.frames) > 60.0 * 0.5 * heavySec;           // 固まっている間も描いていた（半分以上のフレーム）
    const bool soundOk = !sp::GameSplashSoundRequested();
    const bool noTipsOk = !sp::GameSplashTipShown();                                           // エディタの操作 Tips（Ctrl+K など）を出さない（classic カードの縮退でも）
    const bool cbOk = cbAt >= 0.0 && cbAt < 3.0 && doneAt > cbAt;                              // Finish は最短で退場する（イントロを見せ切らない）
    // 表題欄: 図番はエンジンの版、「前回」の行などエディタの記録を出さない、個人情報なし
    bool titleOk = true;
    if (gaugeStyle)
    {
        const std::wstring expectNo = sp::DrawingNumberFromVersion(sp::Utf8ToWide(kEngineVersion));
        bool noPrev = true;
        for (const auto& l : tb.verLines) if (l.find(L"前回") != std::wstring::npos) noPrev = false;
        titleOk = tb.valid && tb.drawingNo == expectNo && noPrev && tb.sceneName.empty() && !ContainsPersonalInfo(tb.verLines);
    }

    nlohmann::json j = nlohmann::json::object();
    j["firstFrameProcessMs"] = firstFrame;
    j["showCalledProcessMs"] = sp::GameSplashShowCalledProcessMs();
    j["showReturnMs"] = showReturnSec * 1000.0;
    j["firstFrameAtShowReturnProcessMs"] = firstAtShowReturn;
    j["maxFirstFrameMs"] = maxFirstMs;
    j["framesDuringHeavy"] = before.frames;
    j["heavySec"] = heavySec;
    j["finishCallbackSec"] = cbAt;
    j["goneSec"] = doneAt;
    j["presenter"] = ps.base.presenter ? ps.base.presenter : "";
    j["splashFirstFrameMs"] = ps.firstFrameMs;   // 起動画面のスレッドの開始から（窓 + D3D11/D2D + 書体 + 1 枚目の描画）
    j["fontLoadMs"] = ps.fontLoadMs;
    j["d2d"] = st.d2d;
    j["warp"] = st.warp;
    j["gauge"] = gaugeStyle;
    j["accent"] = cfg.hasAccent ? nlohmann::json(cfg.accentRgb) : nlohmann::json(nullptr);
    j["soundRequested"] = !soundOk;
    j["drawingNo"] = WideToUtf8Local(tb.drawingNo);
    j["checks"] = { {"firstFrameWithinMax", shownOk}, {"firstFrameBeforeHeavyEnd", beforeHeavyOk}, {"drawsWhileMainThreadBlocked", animOk},
                    {"noSound", soundOk}, {"finishFast", cbOk}, {"titleBlock", titleOk}, {"noEditorTips", noTipsOk} };
    const bool ok = shownOk && beforeHeavyOk && animOk && soundOk && cbOk && titleOk && noTipsOk;
    j["ok"] = ok;
    log << j.dump(2) << "\n" << (ok ? "RESULT: OK\n" : "RESULT: NG\n");
    {
        std::ofstream jf(dir / "game_selftest.json", std::ios::binary);
        jf << j.dump(2) << "\n";
    }
    exitCode = ok ? 0 : 1;
    return true;
}

// ---- キーアート起動スプラッシュのプレビュー（窓なし）: --splash-preview <dir> --splash-keyart <PNG|JPG> [--dpi-scale N]
//      [--splash-game-accent #RRGGBB] [--splash-no-progress-bar] [--splash-work WxH]
//   実窓と同じ描画関数（keyart::RenderToPng）で、進み具合 0% / 50% / 100% の 3 枚を <dir>\keyart_0.png / keyart_50.png / keyart_100.png に書く。
//   窓の大きさは「原寸 × DPI の倍率を、作業領域（既定 1920x1040）の 70% に収める」。
bool RunKeyArtPreviewIfRequested(int argc, wchar_t** argv, int& exitCode)
{
    std::filesystem::path dir, image;
    float dpiScale = 1.0f;
    std::string accent;
    bool bar = true;
    int workW = 1920, workH = 1040;
    for (int i = 1; i < argc; ++i)
    {
        const std::wstring a = argv[i];
        if (a == L"--splash-preview" && i + 1 < argc) dir = argv[++i];
        else if (a == L"--splash-keyart" && i + 1 < argc) image = argv[++i];
        else if (a == L"--dpi-scale" && i + 1 < argc) { float s = 1.0f; if (dpi::ParseScale(Narrow(argv[++i]), s)) dpiScale = s; }
        else if (a == L"--splash-game-accent" && i + 1 < argc) accent = Narrow(argv[++i]);
        else if (a == L"--splash-no-progress-bar") bar = false;
        else if (a == L"--splash-work" && i + 1 < argc) { const auto v = ParseNumList(argv[++i]); if (v.size() >= 2) { workW = static_cast<int>(v[0]); workH = static_cast<int>(v[1]); } }
    }
    if (dir.empty() || image.empty()) return false;
    exitCode = 1;
    std::ifstream f(image, std::ios::binary);
    const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (bytes.empty()) { std::fprintf(stderr, "splash-preview: 画像を読めません: %ls\n", image.c_str()); return true; }
    int iw = 0, ih = 0;
    const char* why = "";
    if (!keyart::ImageWithinLimits(bytes.data(), bytes.size(), iw, ih, &why))
        std::printf("splash-preview: note: this image is not used at startup (%s, %d x %d px, %zu bytes). Rendering the preview anyway\n", why, iw, ih, bytes.size());
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    keyart::KeyArtConfig cfg;
    cfg.progressBar = bar;
    sp::GameSplashConfig gc;
    if (!accent.empty()) sp::ApplyGameSplashJson("{\"accent\":\"" + accent + "\"}", gc);
    cfg.hasAccent = gc.hasAccent;
    cfg.accentRgb = gc.accentRgb;
    bool ok = true;
    for (const int pct : { 0, 50, 100 })
    {
        std::string err;
        const std::wstring out = (dir / (L"keyart_" + std::to_wstring(pct) + L".png")).wstring();
        if (!keyart::RenderToPng(cfg, bytes, static_cast<float>(pct) / 100.0f, static_cast<double>(dpiScale), workW, workH, out, &err))
        {
            std::fprintf(stderr, "splash-preview: 描画に失敗: %s\n", err.c_str());
            ok = false;
            break;
        }
        std::printf("splash-preview: keyart %d%% -> %ls\n", pct, out.c_str());
    }
    exitCode = ok ? 0 : 1;
    return true;
}

bool RunSplashPreviewIfRequested(int argc, wchar_t** argv, int& exitCode)
{
    if (RunGameSplashSelfTestIfRequested(argc, argv, exitCode)) return true;
    if (RunKeyArtPreviewIfRequested(argc, argv, exitCode)) return true;
    if (RunSelfTest(argc, argv, exitCode)) return true;
    Options o;
    bool requested = false;
    if (!ParseArgs(argc, argv, o, requested)) return false;

    exitCode = 1;
    std::error_code ec;
    std::filesystem::create_directories(o.dir, ec);

    // 既定のスタイルは Graphite Gauge。--splash-style classic（または環境変数 UNO_SPLASH_STYLE=classic）で従来のカード
    {
        wchar_t envv[16] = {};
        GetEnvironmentVariableW(L"UNO_SPLASH_STYLE", envv, 16);
        const bool gaugeStyle = !o.classic && sp::ParseGaugeStyle(L"", envv);
        if (o.dump || gaugeStyle)
        {
            exitCode = RunGaugeDump(o);
            return true;
        }
    }

    // ---- 描画器（実窓と同じ）。DPI は --dpi-scale（無ければ 1.0）
    if (o.dpi != 1.0f) dpi::SetOverride(o.dpi);
    sp::SplashRenderer renderer;
    std::wstring logo;
    {
        // exe の隣（配布）→ 開発ツリー（exe = build/release/DX12Engine.exe の 2 つ上）の順に探す
        wchar_t exe[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::filesystem::path base = std::filesystem::path(exe).parent_path();
        for (int up = 0; up < 5 && logo.empty(); ++up)
        {
            const auto cand = base / L"assets" / L"editor" / L"icons" / L"logo.png";
            if (std::filesystem::exists(cand, ec)) logo = cand.wstring();
            base = base.parent_path();
        }
    }
    if (!renderer.Init(o.dpi, logo))
    {
        std::fprintf(stderr, "splash-preview: 描画器の初期化に失敗: %s\n", renderer.LastError().c_str());
        return true;
    }
    std::printf("splash-preview: dpi=%.2f  size=%dx%d px  %s  logo=%s\n", o.dpi, renderer.Width(), renderer.Height(),
                renderer.UsedWarp() ? "WARP" : "GPU", logo.empty() ? "(none)" : "ok");

    // ---- 台本（決定論）
    sp::DirectorConfig cfg;
    cfg.projectMode = o.projectMode;
    cfg.tips = sp::TipsWide();
    cfg.tipSeed = 4242;
    cfg.base.title = sp::Utf8ToWide(kEngineName);
    cfg.base.version = L"v" + sp::Utf8ToWide(kEngineVersion);
    cfg.base.buildInfo = L"2026-09-30 12:34 ビルド";        // 決定論（実窓は exe のリンク時刻）
    cfg.base.projectName = o.projectName;
    cfg.base.sceneName = L"scenes/main.json";
    if (!o.projectMode) cfg.base.recents = { L"Junction", L"Nocturne", L"StudioLumen" };
    cfg.readyLabel = L"プロジェクトを開きます";
    if (!o.projectMode) cfg.readyLabels = sp::DefaultReadyLabels();
    sp::Director dir(cfg);

    sp::ProgressTracker tracker;
    std::vector<StageEvent> events;
    double finishAt = 0.0;
    if (!o.projectMode)
    {
        tracker.Configure(sp::StartupPlan(false));
        events = { {0.00, sp::Stage::UpdateCheck}, {0.45, sp::Stage::Window}, {0.55, sp::Stage::Graphics}, {0.95, sp::Stage::Audio},
                   {1.05, sp::Stage::Physics}, {1.15, sp::Stage::Shaders}, {2.05, sp::Stage::Assets}, {2.45, sp::Stage::Scripts},
                   {2.65, sp::Stage::ShadowMap}, {2.75, sp::Stage::EditorUi}, {3.05, sp::Stage::Renderer}, {3.25, sp::Stage::Thumbnails},
                   {3.55, sp::Stage::EnvMap}, {3.80, sp::Stage::Finalize} };
        finishAt = 4.0;
    }
    else
    {
        tracker.Configure(sp::ProjectLoadPlan(false));
        events = { {0.00, sp::Stage::ProjectScene}, {0.40, sp::Stage::ProjectAssets}, {2.60, sp::Stage::ProjectMaterials},
                   {3.30, sp::Stage::ProjectFinalize} };
        finishAt = 3.6;
    }

    // ---- 走らせる（毎フレーム進めて、書き出す時刻だけ描く）
    const double dt = 1.0 / 60.0;
    const double writeEvery = 1.0 / o.fps;
    const auto& P = dir.timeline().params();
    const double transReady = std::max(finishAt, P.introDur) + P.ReadyDur();
    const double endT = transReady + P.transitionDur + 0.12;
    double mainShownAt = -1.0;
    double nextWrite = 0.0;
    bool hit10 = false, hit40 = false, hit70 = false;
    size_t evIdx = 0;
    std::wstring status = cfg.projectMode ? L"" : L"";
    int written = 0;
    std::vector<uint8_t> px(static_cast<size_t>(renderer.Width()) * static_cast<size_t>(renderer.Height()) * 4);
    std::vector<uint8_t> out(px.size());
    std::ofstream csv(o.dir / "frames.csv");
    csv << "index,t,phase,percent,file\n";

    for (double t = 0.0; t <= endT + 1e-9; t += dt)
    {
        while (evIdx < events.size() && events[evIdx].t <= t + 1e-9)
        {
            tracker.Begin(events[evIdx].stage, t);
            status = sp::Utf8ToWide(sp::StageLabelUtf8(events[evIdx].stage));
            if (!o.statusPrefix.empty()) status = o.statusPrefix + L" " + status;
            ++evIdx;
        }
        // 段階内の実報告のある段階（サムネイル / アセット / マテリアル）
        if (!o.projectMode) { if (t >= 3.25 && t < 3.55) tracker.SetSub((t - 3.25) / 0.30); }
        else
        {
            if (t >= 0.40 && t < 2.60) tracker.SetSub((t - 0.40) / 2.20);
            if (t >= 2.60 && t < 3.30) tracker.SetSub((t - 2.60) / 0.70);
        }
        const double target = tracker.Value(t);
        const sp::SplashFrame f = dir.Step(t, target, status, tracker.StepIndex(), tracker.StepTotal(), t >= finishAt ? finishAt : -1.0, mainShownAt);
        if (f.wantMainShow) mainShownAt = t;   // プレビューではメイン窓は即座に出せたことにする

        // 書き出し判定
        bool write = false;
        std::string tag = PhaseName(f.phase);
        const bool dense = (f.phase == sp::Phase::Intro || f.phase == sp::Phase::Ready || f.phase == sp::Phase::Transition);
        if (dense && t + 1e-9 >= nextWrite) write = true;
        if (f.phase == sp::Phase::Loading)
        {
            if (!hit10 && f.progress >= 0.10) { hit10 = write = true; tag = "loading_p10"; }
            else if (!hit40 && f.progress >= 0.40) { hit40 = write = true; tag = "loading_p40"; }
            else if (!hit70 && f.progress >= 0.70) { hit70 = write = true; tag = "loading_p70"; }
        }
        if (dense) { if (write) nextWrite = t + writeEvery - 1e-9; }
        if (!write) continue;

        if (!renderer.Draw(f, dir.content()) || !renderer.CopyPixels(px.data(), renderer.Width() * 4))
        {
            std::fprintf(stderr, "splash-preview: 描画に失敗 (t=%.3f)\n", t);
            return true;
        }
        // 窓全体のフェード（実窓の SourceConstantAlpha）+ 背景へ合成
        const double ca = f.windowAlpha;
        const int w = renderer.Width(), h = renderer.Height();
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
            {
                const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4;
                double br, bg, bb;
                Backdrop(o.backdrop, x, y, w, h, br, bg, bb);
                const double a = px[i + 3] / 255.0 * ca;
                const double r = px[i + 2] / 255.0 * ca + br * (1.0 - a);
                const double g = px[i + 1] / 255.0 * ca + bg * (1.0 - a);
                const double b = px[i + 0] / 255.0 * ca + bb * (1.0 - a);
                out[i + 0] = static_cast<uint8_t>(std::lround(std::min(1.0, b) * 255.0));
                out[i + 1] = static_cast<uint8_t>(std::lround(std::min(1.0, g) * 255.0));
                out[i + 2] = static_cast<uint8_t>(std::lround(std::min(1.0, r) * 255.0));
                out[i + 3] = 255;
            }
        char name[96];
        std::snprintf(name, sizeof(name), "%03d_%s_%04dms.png", written, tag.c_str(), static_cast<int>(std::lround(t * 1000.0)));
        if (!WritePng(o.dir / name, out.data(), w, h))
        {
            std::fprintf(stderr, "splash-preview: PNG を書けません: %s\n", name);
            return true;
        }
        char row[160];
        std::snprintf(row, sizeof(row), "%d,%.3f,%s,%d,%s\n", written, t, tag.c_str(), f.percent, name);
        csv << row;
        ++written;
    }
    std::printf("splash-preview: %d 枚を書き出しました -> %ls\n", written, o.dir.c_str());
    exitCode = 0;
    return true;
}

} // namespace dx12e
