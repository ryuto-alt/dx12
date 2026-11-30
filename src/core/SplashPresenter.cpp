#include "core/SplashPresenter.h"

#include <Windows.h>
#include <dcomp.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <vector>

#include "core/SplashDiag.h"
#include "core/SplashGaugeRenderer.h"

#pragma comment(lib, "dxgi.lib")

namespace dx12e::splash
{
using Microsoft::WRL::ComPtr;

// ---------------------------------------------------------------- 統計（プロセスに 1 つ。起動画面は 1 回しか出ない）

namespace
{
std::mutex gStatsMu;
PresenterStatsEx gStats;
std::atomic<unsigned long long> gReadback{0};

void PublishInterval(const IntervalSummary& s, double refreshHz, bool clockAdvanced, const char* pace, bool hdr, bool ownSource = false)
{
    std::lock_guard<std::mutex> lk(gStatsMu);
    gStats.base.intervalP50Ms = s.count ? s.p50Ms : -1.0;
    gStats.base.intervalP99Ms = s.count ? s.p99Ms : -1.0;
    gStats.base.refreshHz = refreshHz;
    gStats.base.hdr = hdr;
    gStats.jitterP99Ms = (clockAdvanced && s.count) ? s.jitterP99Ms : -1.0;
    gStats.intervalSamples = s.count;
    gStats.multiBeat = s.multiBeat;
    gStats.clockAdvanced = clockAdvanced;
    gStats.verdict = JudgeInterval(s, refreshHz, clockAdvanced);
    gStats.pace = pace;
    gStats.intervalSource = ownSource ? "own-present" : "dwm-clock";
}
} // namespace

PresenterStatsEx GetPresenterStatsEx()
{
    std::lock_guard<std::mutex> lk(gStatsMu);
    PresenterStatsEx r = gStats;
    r.base.readbackBytes = gReadback.load();
    return r;
}
PresenterStats GetPresenterStats() { return GetPresenterStatsEx().base; }

void PublishVram(double mb)
{
    std::lock_guard<std::mutex> lk(gStatsMu);
    gStats.peakVramMb = std::max(gStats.peakVramMb, mb);
}

void PublishCpuStats(double cpuAvgMs, double cpuMaxMs, double cpuCorePct)
{
    std::lock_guard<std::mutex> lk(gStatsMu);
    gStats.base.cpuAvgMs = cpuAvgMs;
    gStats.base.cpuMaxMs = cpuMaxMs;
    gStats.base.cpuCorePct = cpuCorePct;
}
void PublishPresenterChoice(PresenterKind kind, double capHz, int trailLines)
{
    std::lock_guard<std::mutex> lk(gStatsMu);
    gStats.base.presenter = PresenterName(kind);
    gStats.capHz = capHz;
    gStats.trailLines = trailLines;
}
void PublishMonitor(double sdrWhiteNits)
{
    std::lock_guard<std::mutex> lk(gStatsMu);
    gStats.sdrWhiteKnown = sdrWhiteNits > 0.0;
    gStats.sdrWhiteNits = sdrWhiteNits;
}
void PublishFirstFrameMs(double ms)
{
    std::lock_guard<std::mutex> lk(gStatsMu);
    gStats.firstFrameMs = ms;
}
void PublishFontLoadMs(double ms)
{
    std::lock_guard<std::mutex> lk(gStatsMu);
    gStats.fontLoadMs = ms;
}
void PublishStyle(const char* styleName)
{
    std::lock_guard<std::mutex> lk(gStatsMu);
    gStats.style = styleName ? styleName : "rich";
}
void ResetPresenterStats()
{
    std::lock_guard<std::mutex> lk(gStatsMu);
    gStats = PresenterStatsEx();
    gStats.jitterP99Ms = -1.0;
    gStats.fontLoadMs = -1.0;
    gStats.firstFrameMs = -1.0;
    gStats.base.intervalP50Ms = gStats.base.intervalP99Ms = -1.0;
    gReadback.store(0);
}

// ---------------------------------------------------------------- ULW

struct UlwPresenter::Dib
{
    HDC mem = nullptr;
    HBITMAP bmp = nullptr;
    HGDIOBJ old = nullptr;
    void* bits = nullptr;
    bool Create(int width, int height)
    {
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = width;
        bi.bmiHeader.biHeight = -height;               // top-down
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        HDC scr = GetDC(nullptr);
        mem = CreateCompatibleDC(scr);
        bmp = CreateDIBSection(scr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        ReleaseDC(nullptr, scr);
        if (!mem || !bmp || !bits) return false;
        old = SelectObject(mem, bmp);
        return true;
    }
    ~Dib()
    {
        if (mem && old) SelectObject(mem, old);
        if (bmp) DeleteObject(bmp);
        if (mem) DeleteDC(mem);
    }
};

std::unique_ptr<UlwPresenter> UlwPresenter::Create(void* hwnd, int w, int h, GaugeSurface* surface, bool perPixelAlpha)
{
    std::unique_ptr<UlwPresenter> p(new UlwPresenter());
    p->hwnd_ = hwnd;
    p->surf_ = surface;
    p->alpha_ = perPixelAlpha;
    if (!p->Resize(w, h)) return nullptr;
    return p;
}
UlwPresenter::~UlwPresenter() = default;
bool UlwPresenter::Resize(int w, int h)
{
    auto d = std::make_unique<Dib>();
    if (!d->Create(w, h)) return false;
    dib_ = std::move(d);
    w_ = w; h_ = h;
    return true;
}
void* UlwPresenter::Dc() const { return dib_ ? dib_->mem : nullptr; }
void* UlwPresenter::Bits() const { return dib_ ? dib_->bits : nullptr; }

bool UlwPresenter::Present(double alpha)
{
    if (!dib_) return false;
    if (surf_)
    {
        if (!surf_->CopyPixels(static_cast<std::uint8_t*>(dib_->bits), w_ * 4)) return false;
        const unsigned long long bytes = static_cast<unsigned long long>(w_) * static_cast<unsigned long long>(h_) * 4ull;
        readback_ += bytes;
        gReadback.fetch_add(bytes);
    }
    else if (alpha_)
    {
        // classic（SplashRenderer）は呼び側が D2D の結果を DIB へ読み戻している（GDI+ は読み戻さない）
        const unsigned long long bytes = static_cast<unsigned long long>(w_) * static_cast<unsigned long long>(h_) * 4ull;
        readback_ += bytes;
        gReadback.fetch_add(bytes);
    }
    BLENDFUNCTION bf{};
    bf.BlendOp = AC_SRC_OVER;
    bf.SourceConstantAlpha = static_cast<BYTE>(std::lround(std::min(1.0, std::max(0.0, alpha)) * 255.0));
    bf.AlphaFormat = alpha_ ? AC_SRC_ALPHA : 0;
    POINT src{ 0, 0 };
    SIZE size{ w_, h_ };
    HDC scr = GetDC(nullptr);
    UpdateLayeredWindow(static_cast<HWND>(hwnd_), scr, nullptr, &size, dib_->mem, &src, 0, &bf, ULW_ALPHA);
    ReleaseDC(nullptr, scr);
    return true;
}

// ---------------------------------------------------------------- Offscreen

bool OffscreenPresenter::CopyTo(std::uint8_t* dst, int dstPitch)
{
    if (!surf_->CopyPixels(dst, dstPitch)) return false;
    readback_ += static_cast<unsigned long long>(surf_->Width()) * static_cast<unsigned long long>(surf_->Height()) * 4ull;
    return true;
}

// ---------------------------------------------------------------- モニタの情報

namespace
{
double QuerySdrWhiteNits(const wchar_t* gdiName)
{
    UINT32 np = 0, nm = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) != ERROR_SUCCESS || np == 0) return 0.0;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(np);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(nm);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths.data(), &nm, modes.data(), nullptr) != ERROR_SUCCESS) return 0.0;
    for (UINT32 i = 0; i < np; ++i)
    {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME sn{};
        sn.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        sn.header.size = sizeof(sn);
        sn.header.adapterId = paths[i].sourceInfo.adapterId;
        sn.header.id = paths[i].sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&sn.header) != ERROR_SUCCESS) continue;
        if (wcscmp(sn.viewGdiDeviceName, gdiName) != 0) continue;
        DISPLAYCONFIG_SDR_WHITE_LEVEL wl{};
        wl.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL;
        wl.header.size = sizeof(wl);
        wl.header.adapterId = paths[i].targetInfo.adapterId;
        wl.header.id = paths[i].targetInfo.id;
        if (DisplayConfigGetDeviceInfo(&wl.header) != ERROR_SUCCESS) return 0.0;
        return static_cast<double>(wl.SDRWhiteLevel) / 1000.0 * 80.0;   // 1000 = 80 nit
    }
    return 0.0;
}
} // namespace

MonitorInfoEx QueryMonitorInfoEx(void* hmonitor)
{
    MonitorInfoEx r;
    HMONITOR mon = static_cast<HMONITOR>(hmonitor);
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (!mon || !GetMonitorInfoW(mon, &mi)) return r;
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    if (EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency > 1) r.refreshHz = static_cast<double>(dm.dmDisplayFrequency);
    r.sdrWhiteNits = QuerySdrWhiteNits(mi.szDevice);
    ComPtr<IDXGIFactory1> fac;
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&fac))))
    {
        ComPtr<IDXGIAdapter1> ad;
        for (UINT a = 0; r.colorSpace < 0 && fac->EnumAdapters1(a, &ad) != DXGI_ERROR_NOT_FOUND; ++a, ad.Reset())
        {
            ComPtr<IDXGIOutput> out;
            for (UINT o = 0; ad->EnumOutputs(o, &out) != DXGI_ERROR_NOT_FOUND; ++o, out.Reset())
            {
                DXGI_OUTPUT_DESC od{};
                if (FAILED(out->GetDesc(&od)) || od.Monitor != mon) continue;
                ComPtr<IDXGIOutput6> o6;
                DXGI_OUTPUT_DESC1 d1{};
                if (SUCCEEDED(out.As(&o6)) && SUCCEEDED(o6->GetDesc1(&d1)))
                {
                    r.colorSpace = static_cast<int>(d1.ColorSpace);
                    r.maxLuminance = d1.MaxLuminance;
                }
                break;
            }
        }
    }
    return r;
}

// ---------------------------------------------------------------- DirectComposition

namespace
{
using PFN_DCompositionCreateDevice3 = HRESULT(WINAPI*)(IUnknown*, REFIID, void**);
using PFN_DCompositionWaitForCompositorClock = DWORD(WINAPI*)(UINT, const HANDLE*, DWORD);

class DCompPresenter final : public IPresenter
{
public:
    ~DCompPresenter() override { Finalize(); }

    bool Init(HWND hwnd, GaugeSurface& surface, const DCompOptions& opt, std::string& err)
    {
        surf_ = &surface;
        mod_ = LoadLibraryW(L"dcomp.dll");
        if (!mod_) { err = "dcomp.dll"; return false; }
        auto create3 = reinterpret_cast<PFN_DCompositionCreateDevice3>(GetProcAddress(mod_, "DCompositionCreateDevice3"));
        if (!create3) { err = "DCompositionCreateDevice3"; return false; }
        waitClock_ = opt.allowCompositorClock ? reinterpret_cast<PFN_DCompositionWaitForCompositorClock>(GetProcAddress(mod_, "DCompositionWaitForCompositorClock")) : nullptr;
        IUnknown* dxgi = static_cast<IUnknown*>(surface.DxgiDevice());
        if (!dxgi || !surface.SwapChain()) { err = "no swapchain"; return false; }
        if (FAILED(create3(dxgi, IID_PPV_ARGS(&dev_)))) { err = "DCompositionCreateDevice3"; return false; }
        if (FAILED(dev_->CreateTargetForHwnd(hwnd, TRUE, &target_))) { err = "CreateTargetForHwnd"; return false; }
        if (FAILED(dev_->CreateVisual(&visual_))) { err = "CreateVisual"; return false; }
        if (FAILED(visual_->SetContent(surface.SwapChain()))) { err = "SetContent"; return false; }
        if (FAILED(target_->SetRoot(visual_.Get()))) { err = "SetRoot"; return false; }
        visual_.As(&visual3_);        // 無ければ退場のフェードは出ない（窓は消える）
        dev_.As(&stat_);              // 無ければ表示時刻と間隔は取れない
        if (FAILED(dev_->Commit())) { err = "Commit"; return false; }
        waitable_ = static_cast<HANDLE>(surface.FrameLatencyWaitable());
        pace_ = PickPace(waitClock_ != nullptr, waitable_ != nullptr);
        hdr_ = surface.IsHdr();
        return true;
    }

    PresenterKind Kind() const override { return PresenterKind::DComp; }
    bool SupportsFlight() const override { return dev_ != nullptr; }
    bool AttachFlight(void* hwnd, IUnknown* swapChain, std::string& err) override
    {
        if (!dev_ || !swapChain || !hwnd) { err = "no device"; return false; }
        DetachFlight();
        if (FAILED(dev_->CreateTargetForHwnd(static_cast<HWND>(hwnd), TRUE, &ftarget_))) { err = "CreateTargetForHwnd(flight)"; return false; }
        if (FAILED(dev_->CreateVisual(&fvisual_))) { err = "CreateVisual(flight)"; DetachFlight(); return false; }
        if (FAILED(fvisual_->SetContent(swapChain))) { err = "SetContent(flight)"; DetachFlight(); return false; }
        if (FAILED(ftarget_->SetRoot(fvisual_.Get()))) { err = "SetRoot(flight)"; DetachFlight(); return false; }
        fvisual_.As(&fvisual3_);
        if (FAILED(dev_->Commit())) { err = "Commit(flight)"; DetachFlight(); return false; }
        lastFlightOpacity_ = -1.f;
        return true;
    }
    void SetFlightAlpha(double alpha) override
    {
        if (!fvisual3_) return;
        const float a = static_cast<float>(std::min(1.0, std::max(0.0, alpha)));
        if (a == lastFlightOpacity_) return;
        fvisual3_->SetOpacity(a);
        dev_->Commit();
        lastFlightOpacity_ = a;
    }
    void DetachFlight() override
    {
        const bool had = ftarget_ || fvisual_;
        fvisual3_.Reset();
        fvisual_.Reset();
        ftarget_.Reset();
        if (had && dev_) dev_->Commit();
    }
    bool OwnsPacing() const override { return pace_ != PaceMode::Timer; }
    bool IsHdr() const override { return hdr_; }
    double RefreshHz() const override { return refreshHz_; }
    void SetStride(int s) override { stride_ = std::max(1, s); }

    bool Present(double alpha) override
    {
        if (visual3_)
        {
            const float a = static_cast<float>(std::min(1.0, std::max(0.0, alpha)));
            if (a != lastOpacity_)
            {
                visual3_->SetOpacity(a);
                dev_->Commit();
                lastOpacity_ = a;
            }
        }
        return surf_->PresentSwapChain();
    }

    WaitResult WaitNextFrame(void* quitEvent) override
    {
        HANDLE quit = static_cast<HANDLE>(quitEvent);
        if (pace_ == PaceMode::CompositorClock)
        {
            // 終了イベントを一緒に渡す（終了で 100ms 待たない）。count 番目 = 合成クロックの拍
            const DWORD r = waitClock_(quit ? 1u : 0u, quit ? &quit : nullptr, 100);
            const DWORD n = quit ? 1u : 0u;
            if (r == WAIT_OBJECT_0 + n) return WaitResult::Tick;
            if (quit && r == WAIT_OBJECT_0) return WaitResult::Quit;
            if (r == WAIT_TIMEOUT) return WaitResult::Timeout;
            pace_ = NextPaceOnFailure(pace_, waitable_ != nullptr);   // 呼べない・失敗: 次の手段へ
            SplashDiag("DCompositionWaitForCompositorClock が失敗（waitable swapchain / タイマへ縮退）");
            return WaitResult::Timeout;
        }
        if (pace_ == PaceMode::Waitable)
        {
            HANDLE h[2] = { quit, waitable_ };
            const DWORD n = quit ? 2u : 1u;
            const DWORD r = WaitForMultipleObjects(n, quit ? h : h + 1, FALSE, 100);
            if (quit && r == WAIT_OBJECT_0) return WaitResult::Quit;
            if (r == WAIT_OBJECT_0 + n - 1) return WaitResult::Tick;
            if (r == WAIT_TIMEOUT) return WaitResult::Timeout;
            pace_ = PaceMode::Timer;
            return WaitResult::Timeout;
        }
        return WaitResult::Tick;
    }

    double DisplayTimeMs(double nowMs) override
    {
        if (!stat_) return nowMs;
        DCOMPOSITION_FRAME_STATISTICS fs{};
        if (FAILED(stat_->GetFrameStatistics(&fs)) || fs.timeFrequency.QuadPart <= 0) return nowMs;
        const double f = static_cast<double>(fs.timeFrequency.QuadPart);
        const double nextMs = static_cast<double>(fs.nextEstimatedFrameTime.QuadPart) * 1000.0 / f;
        if (const double hz = RefreshHzFromRational(fs.currentCompositionRate.Numerator, fs.currentCompositionRate.Denominator); hz > 0.0) refreshHz_ = hz;
        // 間隔 = DWM が実際に合成したフレームの時刻（lastFrameTime）の差。進み具合の判定は nextEstimatedFrameTime
        ++polls_;
        if (nextMs != prevNextMs_) { if (prevNextMs_ != 0.0) ++nextAdvances_; prevNextMs_ = nextMs; }
        const LONGLONG lf = fs.lastFrameTime.QuadPart;
        if (lf > 0 && lf != prevLast_)
        {
            if (prevLast_ > 0 && polls_ > 30) intervals_.push_back(static_cast<double>(lf - prevLast_) * 1000.0 / f);
            prevLast_ = lf;
        }
        PollOwnPresents();
        PollVram();
        lastChosen_ = ChooseDisplayTimeMs(nextMs, nowMs, lastChosen_);
        return lastChosen_;
    }

    // 自分の Present の表示時刻（スワップチェーンの統計）。DWM 全体の合成クロックではなく、このスワップチェーンが実際に表示された時刻の差を取る
    // 起動画面のプロセス内の VRAM 使用量（ローカル セグメント）の最大。
    void PollVram()
    {
        if ((vramPolls_++ & 15) != 0 || !surf_ || !surf_->DxgiDevice()) return;
        if (!adapter3_)
        {
            if (vramTried_) return;
            vramTried_ = true;
            ComPtr<IDXGIAdapter> ad;
            if (FAILED(static_cast<IDXGIDevice*>(surf_->DxgiDevice())->GetAdapter(&ad))) return;
            ad.As(&adapter3_);
            if (!adapter3_) return;
        }
        DXGI_QUERY_VIDEO_MEMORY_INFO vi{};
        if (SUCCEEDED(adapter3_->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &vi)))
            PublishVram(static_cast<double>(vi.CurrentUsage) / (1024.0 * 1024.0));
    }

    void PollOwnPresents()
    {
        if (!sc_)
        {
            if (ownTried_ || !surf_ || !surf_->SwapChain()) return;
            ownTried_ = true;
            surf_->SwapChain()->QueryInterface(IID_PPV_ARGS(&sc_));
            if (!sc_) return;
        }
        DXGI_FRAME_STATISTICS st{};
        const HRESULT hrs = sc_->GetFrameStatistics(&st);
        if (FAILED(hrs) && !statLogged_) { statLogged_ = true; { char b[96]; std::snprintf(b, sizeof(b), "IDXGISwapChain::GetFrameStatistics hr=0x%08X", static_cast<unsigned>(hrs)); SplashDiag(b); } }
        if (FAILED(hrs) || st.SyncQPCTime.QuadPart <= 0 || st.PresentCount == lastPc_) return;
        static const double freq = [] { LARGE_INTEGER f{}; QueryPerformanceFrequency(&f); return static_cast<double>(f.QuadPart); }();
        if (lastPc_ != 0 && st.SyncQPCTime.QuadPart > lastSync_ && ownPolls_++ > 30)
            own_.push_back({ static_cast<double>(st.SyncQPCTime.QuadPart - lastSync_) * 1000.0 / freq, st.PresentCount - lastPc_ });
        lastPc_ = st.PresentCount;
        lastSync_ = st.SyncQPCTime.QuadPart;
    }

    void Finalize() override
    {
        if (finalized_) return;
        finalized_ = true;
        if (polls_ == 0) return;   // 1 フレームも出さずに捨てられた（縮退）: 統計は ULW の側が語る
        const double hz = refreshHz_;
        const double period = hz > 0.0 ? 1000.0 / hz : 0.0;
        // 自分の Present の統計が取れたらそれで判定する。取れなければ DWM の合成クロックの差（参考値。落ちたフレームは検出できない）
        const bool own = own_.size() >= kMinIntervalSamples;
        const IntervalSummary s = own ? SummarizePresentIntervals(own_, period, stride_) : SummarizeIntervals(intervals_, period, stride_);
        // nextEstimatedFrameTime が進まない（非表示の窓などで DWM が拍を刻まない）なら、合否は「記録のみ」
        const bool advanced = own || nextAdvances_ >= 10;
        const char* pn = pace_ == PaceMode::CompositorClock ? "compositor-clock" : (pace_ == PaceMode::Waitable ? "waitable" : "timer");
        PublishInterval(s, hz, advanced, pn, hdr_, own);
    }

private:
    GaugeSurface* surf_ = nullptr;
    HMODULE mod_ = nullptr;
    PFN_DCompositionWaitForCompositorClock waitClock_ = nullptr;
    ComPtr<IDCompositionDesktopDevice> dev_;
    ComPtr<IDCompositionDevice> stat_;
    ComPtr<IDXGISwapChain> sc_;
    ComPtr<IDXGIAdapter3> adapter3_;
    bool vramTried_ = false;
    unsigned vramPolls_ = 0;
    bool ownTried_ = false, statLogged_ = false;
    unsigned lastPc_ = 0, ownPolls_ = 0;
    LONGLONG lastSync_ = 0;
    std::vector<PresentSample> own_;
    ComPtr<IDCompositionTarget> target_;
    ComPtr<IDCompositionVisual2> visual_;
    ComPtr<IDCompositionVisual3> visual3_;
    ComPtr<IDCompositionTarget> ftarget_;       // 引き継ぎの飛行窓（BD-B5）
    ComPtr<IDCompositionVisual2> fvisual_;
    ComPtr<IDCompositionVisual3> fvisual3_;
    float lastFlightOpacity_ = -1.f;
    HANDLE waitable_ = nullptr;
    PaceMode pace_ = PaceMode::Timer;
    bool hdr_ = false, finalized_ = false;
    int stride_ = 1;
    float lastOpacity_ = -1.f;
    double refreshHz_ = 0.0, prevNextMs_ = 0.0, lastChosen_ = 0.0;
    LONGLONG prevLast_ = 0;
    unsigned polls_ = 0, nextAdvances_ = 0;
    std::vector<double> intervals_;
};
} // namespace

std::unique_ptr<IPresenter> CreateDCompPresenter(void* hwnd, GaugeSurface& surface, const DCompOptions& opt, std::string& err)
{
    auto p = std::make_unique<DCompPresenter>();
    if (!p->Init(static_cast<HWND>(hwnd), surface, opt, err)) return nullptr;
    return p;
}

} // namespace dx12e::splash
