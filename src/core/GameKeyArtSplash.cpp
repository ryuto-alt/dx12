// 配布ゲームのキーアート起動スプラッシュ（自己完結のモジュール。仕様は GameKeyArtSplash.h）。
// 依存: Win32 / WIC / 標準ライブラリ。状態遷移は KeyArtSplashLogic.h（純ロジック）。

#include "core/GameKeyArtSplash.h"
#include "core/KeyArtSplashLogic.h"

#include <Windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>

namespace dx12e::keyart
{
namespace
{
using Microsoft::WRL::ComPtr;

constexpr const wchar_t* kClassName = L"UnoGameKeyArtSplash";

// プロセスの生成からの経過 ms。取れなければ 0。
double ProcessAgeMs()
{
    FILETIME c, e, k, u;
    if (!GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u)) return 0.0;
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    auto v = [](FILETIME f) { return static_cast<double>((static_cast<unsigned long long>(f.dwHighDateTime) << 32) | f.dwLowDateTime); };
    const double d = (v(now) - v(c)) * 1e-4;
    return d < 0.0 ? 0.0 : d;
}

struct Decoded
{
    std::vector<std::uint8_t> pix;   // premultiplied BGRA, w*h*4
    int w = 0, h = 0;
};

bool DecodeToPBGRA(const std::vector<std::uint8_t>& bytes, double dpiScale, int workW, int workH, Decoded& out, std::string& err)
{
    ComPtr<IWICImagingFactory> fac;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&fac)))) { err = "WIC factory"; return false; }
    ComPtr<IWICStream> stream;
    if (FAILED(fac->CreateStream(&stream)) || FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(bytes.data()), static_cast<DWORD>(bytes.size())))) { err = "WIC stream"; return false; }
    ComPtr<IWICBitmapDecoder> dec;
    if (FAILED(fac->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &dec))) { err = "decode (unsupported or corrupt)"; return false; }
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(dec->GetFrame(0, &frame))) { err = "frame"; return false; }
    UINT sw = 0, sh = 0;
    if (FAILED(frame->GetSize(&sw, &sh)) || sw == 0 || sh == 0) { err = "size"; return false; }
    int tw = 0, th = 0;
    ComputeKeyArtSize(static_cast<int>(sw), static_cast<int>(sh), dpiScale, workW, workH, 0.7, tw, th);
    ComPtr<IWICFormatConverter> conv;
    if (FAILED(fac->CreateFormatConverter(&conv)) ||
        FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) { err = "convert"; return false; }
    ComPtr<IWICBitmapSource> src = conv;
    if (tw != static_cast<int>(sw) || th != static_cast<int>(sh))
    {
        ComPtr<IWICBitmapScaler> sc;
        if (FAILED(fac->CreateBitmapScaler(&sc)) || FAILED(sc->Initialize(conv.Get(), static_cast<UINT>(tw), static_cast<UINT>(th), WICBitmapInterpolationModeFant))) { err = "scale"; return false; }
        src = sc;
    }
    out.w = tw;
    out.h = th;
    out.pix.assign(static_cast<size_t>(tw) * static_cast<size_t>(th) * 4u, 0);
    if (FAILED(src->CopyPixels(nullptr, static_cast<UINT>(tw) * 4u, static_cast<UINT>(out.pix.size()), out.pix.data()))) { err = "copy pixels"; return false; }
    return true;
}

// premultiplied BGRA の 1 画素へ、(r,g,b) を不透明度 a(0..255) で「over」で重ねる
inline void OverPx(std::uint8_t* px, int r, int g, int b, int a)
{
    const int ia = 255 - a;
    px[0] = static_cast<std::uint8_t>(std::min(255, (b * a + 127) / 255 + (px[0] * ia + 127) / 255));
    px[1] = static_cast<std::uint8_t>(std::min(255, (g * a + 127) / 255 + (px[1] * ia + 127) / 255));
    px[2] = static_cast<std::uint8_t>(std::min(255, (r * a + 127) / 255 + (px[2] * ia + 127) / 255));
    px[3] = static_cast<std::uint8_t>(std::min(255, a + (px[3] * ia + 127) / 255));
}

// 1 フレームを作る: 画像 + 下端の進み具合のバー（透明な画素には描かない）
void ComposeFrame(const Decoded& d, bool bar, float progress, std::uint32_t rgb, double dpiScale, std::uint8_t* dst)
{
    std::memcpy(dst, d.pix.data(), d.pix.size());
    if (!bar) return;
    const int bh = std::min(d.h, ProgressBarHeightPx(d.h, dpiScale));
    const float p = std::clamp(progress, 0.0f, 1.0f);
    const int fillW = static_cast<int>(std::lround(static_cast<double>(d.w) * p));
    const int r = static_cast<int>((rgb >> 16) & 0xFF), g = static_cast<int>((rgb >> 8) & 0xFF), b = static_cast<int>(rgb & 0xFF);
    for (int y = d.h - bh; y < d.h; ++y)
    {
        std::uint8_t* row = dst + static_cast<size_t>(y) * static_cast<size_t>(d.w) * 4u;
        for (int x = 0; x < d.w; ++x)
        {
            std::uint8_t* px = row + static_cast<size_t>(x) * 4u;
            const int baseA = px[3];
            if (baseA == 0) continue;                       // 形抜きの外には描かない
            OverPx(px, 0, 0, 0, (baseA * 90 + 127) / 255);   // 溝（黒 35%）
            if (x < fillW) OverPx(px, r, g, b, baseA);       // 進んだ分
        }
    }
}

bool PrimaryWork(RECT& work)
{
    const POINT pt{ 0, 0 };
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (mon && GetMonitorInfoW(mon, &mi)) { work = mi.rcWork; return true; }
    return SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0) != 0;
}

double SystemDpiScale()
{
    const UINT dpi = GetDpiForSystem();
    return dpi > 0 ? static_cast<double>(dpi) / 96.0 : 1.0;
}

LRESULT CALLBACK SplashWndProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m)
    {
    case WM_SETCURSOR: SetCursor(LoadCursorW(nullptr, IDC_APPSTARTING)); return TRUE;   // 待機カーソル
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;                                         // クリックでフォーカスを奪わない・閉じない
    case WM_CLOSE: return 0;                                                             // 閉じる操作は無視（Shutdown / 終了は DestroyWindow）
    default: break;
    }
    return DefWindowProcW(h, m, w, l);
}

struct State
{
    std::mutex mu;
    HANDLE wakeEv = nullptr;          // 専用スレッドを起こす（自動リセット）
    std::thread th;
    KeyArtConfig cfg;
    std::vector<std::uint8_t> bytes;
    ShowGate gate;
    std::function<void()> finishCb;
    bool started = false;             // Start 済みで、まだ終わっていない
    bool failed = false;              // デコード・スレッドの失敗（画像は出さない）
    std::atomic<bool> quit{false};
    std::atomic<bool> cbDue{false};   // メインスレッドが callback を呼ぶ番
    std::atomic<bool> cbRan{false};   // callback を呼んだ（フェードアウトへ）
    std::atomic<double> cbRanMs{-1.0};
    std::atomic<bool> shown{false};
    std::atomic<double> firstShownMs{-1.0};
    std::atomic<float> progress{0.0f};
};

State& S()
{
    static State* s = new State();   // 意図的にリーク（プロセス終了時のスレッド競合を避ける）
    return *s;
}

void Log(State& s, const std::string& m)
{
    if (s.cfg.log) s.cfg.log(m);
}

std::string Fmt(const char* f, double a, double b = 0.0)
{
    char buf[160];
    std::snprintf(buf, sizeof(buf), f, a, b);
    return buf;
}

void ThreadMain()
{
    State& s = S();
    const HRESULT coHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool coOk = SUCCEEDED(coHr);

    // ---- 配置と画像（時間が来る前に済ませる。メインスレッドを待たせない）
    RECT work{ 0, 0, 1920, 1080 };
    PrimaryWork(work);
    const double dpi = SystemDpiScale();
    Decoded img;
    std::string err;
    const double d0 = ProcessAgeMs();
    const bool decoded = DecodeToPBGRA(s.bytes, dpi, static_cast<int>(work.right - work.left), static_cast<int>(work.bottom - work.top), img, err);
    if (!decoded)
    {
        {
            std::lock_guard<std::mutex> lk(s.mu);
            s.failed = true;
            s.started = false;
            if (s.finishCb) s.cbDue.store(true);   // Finish は先に来ていた: メインスレッドに callback を渡す
        }
        Log(s, "keyart: 画像を読めない（" + err + "）。キーアートは出さない");
        if (coOk) CoUninitialize();
        return;
    }
    Log(s, Fmt("keyart: 画像を用意 %.0f x ", img.w) + std::to_string(img.h) + Fmt(" px（デコード %.0f ms）", ProcessAgeMs() - d0));

    HWND hwnd = nullptr;
    HDC memDc = nullptr;
    HBITMAP dib = nullptr;
    std::uint8_t* dibBits = nullptr;
    HDC scrDc = nullptr;
    POINT pos{ 0, 0 };
    ATOM cls = 0;
    bool topmostDone = false;
    int lastAlpha = -1;
    float lastProgress = -1.0f;
    double fadeOutStartMs = -1.0;
    const HINSTANCE inst = GetModuleHandleW(nullptr);

    auto createWindow = [&]() -> bool {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = SplashWndProc;
        wc.hInstance = inst;
        wc.lpszClassName = kClassName;
        wc.hCursor = LoadCursorW(nullptr, IDC_APPSTARTING);
        wc.hIcon = static_cast<HICON>(LoadImageW(inst, MAKEINTRESOURCEW(101 /*IDI_APPICON*/), IMAGE_ICON, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR));
        wc.hIconSm = static_cast<HICON>(LoadImageW(inst, MAKEINTRESOURCEW(101), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));
        if (!wc.hIcon) wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
        if (!wc.hIconSm) wc.hIconSm = wc.hIcon;
        cls = RegisterClassExW(&wc);
        if (!cls) return false;
        int px = 0, py = 0;
        CenterOnWorkArea(static_cast<int>(work.left), static_cast<int>(work.top), static_cast<int>(work.right), static_cast<int>(work.bottom), img.w, img.h, px, py);
        pos.x = px;
        pos.y = py;
        hwnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_APPWINDOW, kClassName, s.cfg.title.empty() ? L"Game" : s.cfg.title.c_str(), WS_POPUP,
                               pos.x, pos.y, img.w, img.h, nullptr, nullptr, inst, nullptr);
        if (!hwnd) return false;
        scrDc = GetDC(nullptr);
        memDc = CreateCompatibleDC(scrDc);
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
        bi.bmiHeader.biWidth = img.w;
        bi.bmiHeader.biHeight = -img.h;   // top-down
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        dib = CreateDIBSection(scrDc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!dib || !bits) return false;
        dibBits = static_cast<std::uint8_t*>(bits);
        SelectObject(memDc, dib);
        return true;
    };

    auto present = [&](int alpha) {
        ComposeFrame(img, s.cfg.progressBar, lastProgress, s.cfg.hasAccent ? s.cfg.accentRgb : 0xFFFFFFu, dpi, dibBits);
        SIZE size{ img.w, img.h };
        POINT src{ 0, 0 };
        BLENDFUNCTION bf{ AC_SRC_OVER, 0, static_cast<BYTE>(alpha), AC_SRC_ALPHA };
        UpdateLayeredWindow(hwnd, scrDc, &pos, &size, memDc, &src, 0, &bf, ULW_ALPHA);
    };

    bool windowOk = true;
    for (;;)
    {
        if (s.quit.load()) break;
        const double now = ProcessAgeMs();
        ShowGate::Action act;
        double wake;
        {
            std::lock_guard<std::mutex> lk(s.mu);
            act = s.gate.Tick(now);
            wake = s.gate.NextWakeMs(now);
        }
        if (act == ShowGate::Action::Show)
        {
            s.firstShownMs.store(now);
            if (!s.cfg.noShow)
            {
                windowOk = createWindow();
                if (windowOk)
                {
                    lastProgress = -1.0f;
                    present(0);
                    ShowWindow(hwnd, SW_SHOWNOACTIVATE);   // 前面へ割り込まない（TOPMOST にしない）
                }
            }
            s.shown.store(true);
            Log(s, Fmt("keyart: 表示 @ %.0f ms", now) + (s.cfg.noShow ? "（検査: 窓なし）" : (windowOk ? "" : "（窓を作れなかった）")));
        }
        else if (act == ShowGate::Action::FireCallback)
        {
            Log(s, Fmt("keyart: 最低表示を満たした。ゲームの窓へ引き継ぐ @ %.0f ms", now));
            s.cbDue.store(true);
        }

        // ---- 描画（出している間）
        if (s.shown.load() && !s.cfg.noShow && windowOk && hwnd)
        {
            int alpha;
            if (s.cbRan.load())
            {
                if (!topmostDone)
                {
                    // ゲームの窓を出した後は、その上でフェードアウトする
                    SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
                    fadeOutStartMs = now;
                    topmostDone = true;
                }
                alpha = FadeOutAlpha(now - fadeOutStartMs);
                if (alpha <= 0) break;
            }
            else
            {
                alpha = FadeInAlpha(now - s.firstShownMs.load());
            }
            float p = s.cfg.progressProvider ? s.cfg.progressProvider() : s.progress.load();
            p = std::clamp(std::max(p, std::max(lastProgress, 0.0f)), 0.0f, 1.0f);
            if (alpha != lastAlpha || p != lastProgress)
            {
                lastProgress = p;
                lastAlpha = alpha;
                present(alpha);
            }
        }
        else if (s.cbRan.load())
        {
            break;   // 窓なし（検査・窓の失敗）: 引き継ぎ後はすぐ終わる
        }

        // ---- 待つ（出している間は 60fps 弱で進み具合を追う。出ていなければ次の判定の時刻まで）
        DWORD timeout;
        if (s.shown.load() && windowOk && !s.cfg.noShow) timeout = 16;
        else if (wake < 0.0) timeout = 100;
        else timeout = static_cast<DWORD>(std::clamp(wake, 1.0, 100.0));
        if (s.cbDue.load() && !s.cbRan.load() && timeout > 8) timeout = 8;   // メインスレッドが callback を呼ぶのを待つ間も細かく見る
        MsgWaitForMultipleObjects(1, &s.wakeEv, FALSE, timeout, QS_ALLINPUT);
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
        {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    if (hwnd) DestroyWindow(hwnd);
    if (dib) DeleteObject(dib);
    if (memDc) DeleteDC(memDc);
    if (scrDc) ReleaseDC(nullptr, scrDc);
    if (cls) UnregisterClassW(kClassName, inst);
    {
        std::lock_guard<std::mutex> lk(s.mu);
        s.started = false;
    }
    Log(s, Fmt("keyart: 終了 @ %.0f ms", ProcessAgeMs()));
    if (coOk) CoUninitialize();
}

void Reap(State& s)
{
    if (s.th.joinable()) s.th.join();
    if (s.wakeEv) { CloseHandle(s.wakeEv); s.wakeEv = nullptr; }
}

} // namespace

// ---------------------------------------------------------------- 公開 API

bool Start(const KeyArtConfig& cfg, std::vector<std::uint8_t> imageBytes)
{
    State& s = S();
    {
        std::lock_guard<std::mutex> lk(s.mu);
        if (s.started) return false;
    }
    Reap(s);
    s.cfg = cfg;
    s.bytes = std::move(imageBytes);
    s.gate = ShowGate();
    s.gate.Configure(cfg.showAfterMs, cfg.minShowMs);
    s.finishCb = nullptr;
    s.failed = false;
    s.quit.store(false);
    s.cbDue.store(false);
    s.cbRan.store(false);
    s.cbRanMs.store(-1.0);
    s.shown.store(false);
    s.firstShownMs.store(-1.0);
    s.progress.store(0.0f);
    s.wakeEv = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!s.wakeEv) return false;
    s.started = true;
    try
    {
        s.th = std::thread(ThreadMain);
    }
    catch (...)
    {
        s.started = false;
        Reap(s);
        return false;
    }
    return true;
}

void SetProgress(float fraction)
{
    State& s = S();
    const float f = std::clamp(fraction, 0.0f, 1.0f);
    float cur = s.progress.load();
    while (f > cur && !s.progress.compare_exchange_weak(cur, f)) {}
}

void Finish(std::function<void()> showMainWindow)
{
    State& s = S();
    bool callNow = false;
    {
        std::lock_guard<std::mutex> lk(s.mu);
        if (!s.started || s.failed)
        {
            callNow = true;                          // 動いていない（失敗・未起動）: そのまま出す
        }
        else if (s.gate.FinishRequested())
        {
            return;                                  // 二重呼び出しは無視
        }
        else if (s.gate.OnFinish(ProcessAgeMs()))
        {
            callNow = true;                          // 速い起動: 一度も出さずにゲームの窓へ
            s.quit.store(true);
        }
        else
        {
            s.finishCb = std::move(showMainWindow);
            showMainWindow = nullptr;
        }
    }
    if (callNow)
    {
        if (s.cfg.log) s.cfg.log("keyart: 出さずにゲームの窓へ（準備が showAfterMs より早く終わった、または画像なし）");
        if (showMainWindow) showMainWindow();
    }
    if (s.wakeEv) SetEvent(s.wakeEv);
}

void PumpMainThread()
{
    State& s = S();
    if (!s.cbDue.load()) return;
    std::function<void()> cb;
    {
        std::lock_guard<std::mutex> lk(s.mu);
        if (!s.finishCb) return;
        cb = std::move(s.finishCb);
        s.finishCb = nullptr;
        s.cbDue.store(false);
    }
    if (cb) cb();
    s.cbRanMs.store(ProcessAgeMs());
    s.cbRan.store(true);
    if (s.wakeEv) SetEvent(s.wakeEv);
}

void Shutdown()
{
    State& s = S();
    s.quit.store(true);
    {
        std::lock_guard<std::mutex> lk(s.mu);
        s.finishCb = nullptr;
    }
    if (s.wakeEv) SetEvent(s.wakeEv);
    Reap(s);
    std::lock_guard<std::mutex> lk(s.mu);
    s.started = false;
}

bool IsActive()
{
    State& s = S();
    std::lock_guard<std::mutex> lk(s.mu);
    return s.started;
}

double FirstShownProcessMs() { return S().firstShownMs.load(); }
bool WasShown() { return S().shown.load(); }

// ---------------------------------------------------------------- 検査・プレビュー

namespace
{
struct CoScope
{
    bool ok;
    CoScope() { const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED); ok = SUCCEEDED(hr); }
    ~CoScope() { if (ok) CoUninitialize(); }
};

bool EncodePngToStream(const std::uint8_t* bgra, int w, int h, IStream* out, IWICImagingFactory* fac)
{
    ComPtr<IWICBitmapEncoder> enc;
    if (FAILED(fac->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc))) return false;
    if (FAILED(enc->Initialize(out, WICBitmapEncoderNoCache))) return false;
    ComPtr<IWICBitmapFrameEncode> fr;
    ComPtr<IPropertyBag2> props;
    if (FAILED(enc->CreateNewFrame(&fr, &props)) || FAILED(fr->Initialize(props.Get()))) return false;
    if (FAILED(fr->SetSize(static_cast<UINT>(w), static_cast<UINT>(h)))) return false;
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;   // 渡すのは straight に直した値（下で変換）
    if (FAILED(fr->SetPixelFormat(&fmt))) return false;
    if (FAILED(fr->WritePixels(static_cast<UINT>(h), static_cast<UINT>(w) * 4u, static_cast<UINT>(w) * static_cast<UINT>(h) * 4u, const_cast<BYTE*>(bgra)))) return false;
    return SUCCEEDED(fr->Commit()) && SUCCEEDED(enc->Commit());
}

// premultiplied → straight（PNG は straight alpha）
std::vector<std::uint8_t> ToStraight(const std::uint8_t* p, size_t n)
{
    std::vector<std::uint8_t> o(p, p + n);
    for (size_t i = 0; i + 3 < n; i += 4)
    {
        const int a = o[i + 3];
        if (a > 0 && a < 255)
            for (int c = 0; c < 3; ++c) o[i + static_cast<size_t>(c)] = static_cast<std::uint8_t>(std::min(255, (o[i + static_cast<size_t>(c)] * 255 + a / 2) / a));
    }
    return o;
}
} // namespace

bool RenderToPng(const KeyArtConfig& cfg, const std::vector<std::uint8_t>& imageBytes, float progress, double dpiScale, int workW, int workH,
                 const std::wstring& outPngPath, std::string* err)
{
    auto fail = [&](const std::string& m) { if (err) *err = m; return false; };
    CoScope co;
    Decoded d;
    std::string e;
    if (!DecodeToPBGRA(imageBytes, dpiScale, workW, workH, d, e)) return fail(e);
    std::vector<std::uint8_t> frame(d.pix.size());
    ComposeFrame(d, cfg.progressBar, progress, cfg.hasAccent ? cfg.accentRgb : 0xFFFFFFu, dpiScale, frame.data());
    const std::vector<std::uint8_t> straight = ToStraight(frame.data(), frame.size());
    ComPtr<IWICImagingFactory> fac;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&fac)))) return fail("WIC factory");
    ComPtr<IWICStream> st;
    if (FAILED(fac->CreateStream(&st)) || FAILED(st->InitializeFromFilename(outPngPath.c_str(), GENERIC_WRITE))) return fail("open output");
    if (!EncodePngToStream(straight.data(), d.w, d.h, st.Get(), fac.Get())) return fail("encode png");
    return true;
}

bool EncodePngBgra(const std::vector<std::uint8_t>& bgra, int w, int h, std::vector<std::uint8_t>& outPng)
{
    if (w <= 0 || h <= 0 || bgra.size() < static_cast<size_t>(w) * static_cast<size_t>(h) * 4u) return false;
    CoScope co;
    ComPtr<IWICImagingFactory> fac;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&fac)))) return false;
    ComPtr<IStream> mem;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &mem))) return false;
    if (!EncodePngToStream(bgra.data(), w, h, mem.Get(), fac.Get())) return false;
    STATSTG stat{};
    if (FAILED(mem->Stat(&stat, STATFLAG_NONAME))) return false;
    const LARGE_INTEGER zero{};
    if (FAILED(mem->Seek(zero, STREAM_SEEK_SET, nullptr))) return false;
    outPng.assign(static_cast<size_t>(stat.cbSize.QuadPart), 0);
    ULONG got = 0;
    if (FAILED(mem->Read(outPng.data(), static_cast<ULONG>(outPng.size()), &got))) return false;
    outPng.resize(got);
    return !outPng.empty();
}

} // namespace dx12e::keyart
