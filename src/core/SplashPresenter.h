#pragma once

// ===========================================================================
// 起動画面の表示器（W2 BD-B3 / BA-8）。窓へ 1 フレームを出す方法を IPresenter の裏に隠す。
// ---------------------------------------------------------------------------
//   DCompPresenter    … DirectComposition の合成スワップチェーン。窓は WS_EX_NOREDIRECTIONBITMAP。読み戻し（CopyPixels）も DIB も使わない。
//                       ペースは DCompositionWaitForCompositorClock（無ければ waitable swapchain、さらに無ければ呼び側の 60Hz タイマ）。
//   UlwPresenter      … 今のコード（D2D の描画結果を DIB へ読み戻し → UpdateLayeredWindow）。DComp が使えないときの縮退先。
//                       classic（SplashRenderer）と GDI+ の簡易描画も、DIB を通してここへ出す。
//   OffscreenPresenter… 窓なし（--splash-dump / プレビュー）。描いた結果を CopyPixels で受け取る。
// 縮退の順は DComp → ULW → GDI+。DComp の初期化に失敗したら、窓を WS_EX_LAYERED で作り直してから ULW へ進む（同じ窓で切り替えない）。
//
// 上半分は Windows に依存しない純ロジック（間隔の統計・縮退の順・ペースの選び方・HDR の判定）。tests/splash_presenter_test.cpp が通す。
// ===========================================================================

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "core/SplashControl.h"

struct IUnknown;

namespace dx12e::splash
{

// ---------------------------------------------------------------- 純ロジック

enum class PresenterKind : int { DComp = 0, Ulw = 1, Gdi = 2, Offscreen = 3 };

inline const char* PresenterName(PresenterKind k)
{
    switch (k)
    {
    case PresenterKind::DComp: return "dcomp";
    case PresenterKind::Ulw: return "ulw";
    case PresenterKind::Gdi: return "gdi+";
    case PresenterKind::Offscreen: return "offscreen";
    }
    return "";
}

// 最初に試す表示器。noDcomp = 環境変数 UNO_SPLASH_NO_DCOMP=1、forceGdi = UNO_SPLASH_FORCE_GDI=1、gauge = Graphite Gauge（classic は DComp にしない）。
inline PresenterKind PickPresenter(bool gauge, bool noDcomp, bool forceGdi)
{
    if (forceGdi) return PresenterKind::Gdi;
    if (gauge && !noDcomp) return PresenterKind::DComp;
    return PresenterKind::Ulw;
}

// 初期化に失敗したときの次の表示器。DComp → ULW → GDI+。GDI+ より先は無い（同じ値を返す）。
inline PresenterKind NextOnFailure(PresenterKind k)
{
    switch (k)
    {
    case PresenterKind::DComp: return PresenterKind::Ulw;
    case PresenterKind::Ulw: return PresenterKind::Gdi;
    default: return k;
    }
}

// 窓の作り方（作るときに決める。後から切り替えられない）
inline bool WindowNeedsNoRedirectionBitmap(PresenterKind k) { return k == PresenterKind::DComp; }

// ペースの取り方（§2.7.0）。合成クロック → waitable swapchain → 呼び側の 60Hz タイマ。
enum class PaceMode : int { CompositorClock = 0, Waitable = 1, Timer = 2 };
inline PaceMode PickPace(bool hasCompositorClock, bool hasWaitable)
{
    if (hasCompositorClock) return PaceMode::CompositorClock;
    if (hasWaitable) return PaceMode::Waitable;
    return PaceMode::Timer;
}
inline PaceMode NextPaceOnFailure(PaceMode m, bool hasWaitable)
{
    if (m == PaceMode::CompositorClock) return hasWaitable ? PaceMode::Waitable : PaceMode::Timer;
    return PaceMode::Timer;
}

// WARP と RDP では 60Hz を上限にし、指針の残像を 3 本にする（既定は上限なし・12 本）
struct CostCaps
{
    double maxHz = 0.0;     // 0 = 上限なし
    int trailLines = 12;
};
inline CostCaps CapsFor(bool warp, bool remoteSession)
{
    CostCaps c;
    if (warp || remoteSession) { c.maxHz = 60.0; c.trailLines = 3; }
    return c;
}
// 合成クロックの拍が maxHz より速いとき、何拍に 1 回描くか（1 = 毎拍）
inline int FrameStride(double refreshHz, double maxHz)
{
    if (!(maxHz > 0.0) || !(refreshHz > maxHz * 1.25)) return 1;
    return std::max(1, static_cast<int>(std::lround(refreshHz / maxHz)));
}

// HDR の判定: 窓のあるモニタの色空間が G2084_NONE_P2020（DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 = 12）で、リッチのときだけ。
inline constexpr int kDxgiColorSpaceG2084P2020 = 12;
inline bool ShouldUseHdr(int outputColorSpace, bool richStyle, bool disabledByEnv)
{
    return !disabledByEnv && richStyle && outputColorSpace == kDxgiColorSpaceG2084P2020;
}
// SDR の白レベル（nit）→ scRGB の倍率（scRGB の 1.0 = 80 nit）。取れない・異常値は 1.0（= 80 nit）
inline float SdrWhiteScale(double nits)
{
    if (!(nits >= 40.0) || !(nits <= 1000.0)) return 1.0f;
    return static_cast<float>(nits / 80.0);
}

// 絵の時刻 = 次に表示される時刻。DComp の nextEstimatedFrameTime（QPC ms）を、使ってよいときだけ採る。
// 使ってよい = 有限で、いまの時刻 now から 100ms 先までの範囲。前回より戻らない。
inline double ChooseDisplayTimeMs(double nextEstimatedMs, double nowMs, double lastChosenMs)
{
    double t = nowMs;
    if (std::isfinite(nextEstimatedMs) && nextEstimatedMs >= nowMs - 1.0 && nextEstimatedMs <= nowMs + 100.0) t = nextEstimatedMs;
    return std::max(t, lastChosenMs);
}

// 直線補間の分位点（v は昇順でなくてよい。空は 0）
inline double Percentile(std::vector<double> v, double p)
{
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    if (v.size() == 1) return v[0];
    const double pos = std::min(1.0, std::max(0.0, p)) * static_cast<double>(v.size() - 1);
    const size_t i = static_cast<size_t>(pos);
    const size_t j = std::min(i + 1, v.size() - 1);
    const double fr = pos - static_cast<double>(i);
    return v[i] + (v[j] - v[i]) * fr;
}

struct IntervalSummary
{
    size_t count = 0;
    double p50Ms = 0.0, p99Ms = 0.0;   // 1 フレームあたりの間隔（下の正規化のあと）
    double jitterP99Ms = 0.0;          // |間隔 − 周期| の p99
    size_t multiBeat = 0;              // 周期の 1.5 倍以上（2 拍以上）あいた観測の数
    bool strict = false;               // true = 自分の Present の間隔（落ちたフレームを揺らぎに数える）。合否で multiBeat が 1% を超えたら不合格
};
// intervalsMs: DWM が合成したフレームの時刻（lastFrameTime）の、観測した値どうしの差（ms）。periodMs: 1 拍の周期。stride: 何拍に 1 回描くか（上限つきのとき 2）。
// 差が n 拍ぶん（n = 最も近い整数）なら n で割って 1 フレームの間隔にする（合成クロックの拍で起きたあと統計の更新が追いつく前に読むと、
// 1 つの観測が 2 拍をまたぐことがある。本当にフレームが落ちたときも 2 拍以上になるので、数は multiBeat に残す）。
inline IntervalSummary SummarizeIntervals(const std::vector<double>& intervalsMs, double periodMs, int stride = 1)
{
    IntervalSummary s;
    s.count = intervalsMs.size();
    if (intervalsMs.empty()) return s;
    const double target = periodMs * static_cast<double>(std::max(1, stride));
    std::vector<double> per;
    per.reserve(intervalsMs.size());
    for (double v : intervalsMs)
    {
        double n = 1.0;
        if (target > 0.0) n = std::max(1.0, std::round(v / target));
        if (n >= 2.0) ++s.multiBeat;
        per.push_back(v / n);
    }
    s.p50Ms = Percentile(per, 0.50);
    s.p99Ms = Percentile(per, 0.99);
    if (!(target > 0.0)) return s;
    std::vector<double> dev;
    dev.reserve(per.size());
    for (double v : per) dev.push_back(std::fabs(v - target));
    s.jitterP99Ms = Percentile(dev, 0.99);
    return s;
}

// 自分の Present の間隔（IDXGISwapChain::GetFrameStatistics の SyncQPCTime の差 dt、PresentCount の差 dp）の集計。
// 1 Present あたり dt/dp。n 拍あいた（落ちた）フレームは割らずに |nT - T| を揺らぎとして数える。
struct PresentSample { double dtMs; unsigned dp; };
inline IntervalSummary SummarizePresentIntervals(const std::vector<PresentSample>& samples, double periodMs, int stride = 1)
{
    IntervalSummary s;
    s.strict = true;
    s.count = samples.size();
    if (samples.empty()) return s;
    const double target = periodMs * static_cast<double>(std::max(1, stride));
    std::vector<double> per, dev;
    for (const PresentSample& x : samples)
    {
        const double v = x.dtMs / static_cast<double>(std::max(1u, x.dp));
        per.push_back(v);
        if (target > 0.0)
        {
            if (v >= target * 1.5) ++s.multiBeat;
            dev.push_back(std::fabs(v - target));
        }
    }
    s.p50Ms = Percentile(per, 0.50);
    s.p99Ms = Percentile(per, 0.99);
    if (!dev.empty()) s.jitterP99Ms = Percentile(dev, 0.99);
    return s;
}

enum class IntervalVerdict : int { Pass = 0, Fail = 1, RecordOnly = 2 };
inline constexpr double kJitterLimitMs = 1.0;
inline constexpr size_t kMinIntervalSamples = 30;
// 合否: リフレッシュレートが 55Hz 以上なら 1.0ms で判定する（120Hz の環境は 120Hz、60Hz のモニタは 60Hz、165Hz などもそのまま）。
// 取れなかった（nextEstimatedFrameTime が進まない・サンプル不足）・55Hz 未満は「記録のみ」。
inline IntervalVerdict JudgeInterval(const IntervalSummary& s, double refreshHz, bool clockAdvanced)
{
    if (!clockAdvanced || s.count < kMinIntervalSamples) return IntervalVerdict::RecordOnly;
    if (!(refreshHz >= 55.0)) return IntervalVerdict::RecordOnly;
    if (s.strict && static_cast<double>(s.multiBeat) > 0.01 * static_cast<double>(s.count)) return IntervalVerdict::Fail;   // 落ちたフレームが 1% 超
    return s.jitterP99Ms <= kJitterLimitMs ? IntervalVerdict::Pass : IntervalVerdict::Fail;
}
inline const char* VerdictName(IntervalVerdict v)
{
    switch (v)
    {
    case IntervalVerdict::Pass: return "pass";
    case IntervalVerdict::Fail: return "fail";
    default: return "record-only";
    }
}

// currentCompositionRate（DXGI_RATIONAL）→ Hz。0 / 異常値は 0
inline double RefreshHzFromRational(unsigned num, unsigned den)
{
    if (den == 0 || num == 0) return 0.0;
    const double hz = static_cast<double>(num) / static_cast<double>(den);
    return (hz >= 20.0 && hz <= 1000.0) ? hz : 0.0;
}

// CPU の合否（PP §3.4）: 1 フレームの CPU 2.0ms 以下、1 コアの 15% 以下（60Hz 基準）。
//   1 コアの割合は「1 フレームの CPU 時間 × 表示レート」なので、高リフレッシュのモニタ（144 / 165Hz）では同じ 1 フレームの重さでも
//   割合が上がる。割合の上限は表示レートに比例させる（60Hz 以下は 15% のまま）。1 フレームの 2.0ms は表示レートに依らない。
inline double CpuCoreBudgetPct(double refreshHz) { return 15.0 * std::max(1.0, refreshHz > 0.0 ? refreshHz / 60.0 : 1.0); }
inline bool CpuWithinBudget(double cpuAvgMs, double cpuCorePct, double refreshHz = 60.0)
{
    return cpuAvgMs <= 2.0 && cpuCorePct <= CpuCoreBudgetPct(refreshHz);
}

// ---------------------------------------------------------------- 統計（--splash-selftest が読む）

// PresenterStats（SplashControl.h）に足した、この表示器だけの詳しい値。--splash-selftest の JSON が使う。
struct PresenterStatsEx
{
    PresenterStats base;
    double jitterP99Ms = -1.0;       // 取れなければ負（JSON では null）
    size_t intervalSamples = 0;
    size_t multiBeat = 0;
    bool clockAdvanced = false;      // nextEstimatedFrameTime が進んだ
    IntervalVerdict verdict = IntervalVerdict::RecordOnly;
    const char* intervalSource = "dwm-clock";   // own-present = このスワップチェーンの Present の統計 / dwm-clock = DWM 全体の合成クロック（参考値）
    double peakVramMb = 0.0;         // 起動画面の間の VRAM 使用量（ローカル）の最大。PP の上限は 40MB（プロセス全体の値なので上限より大きければ要内訳）
    const char* pace = "timer";      // compositor-clock / waitable / timer
    bool sdrWhiteKnown = false;
    double sdrWhiteNits = 0.0;
    int trailLines = 12;
    double capHz = 0.0;
    double firstFrameMs = -1.0;      // Show から 1 枚目を載せるまで（起動時間の回帰の確認用）。取れなければ負
    double fontLoadMs = -1.0;        // W1-BD10: 書体をメモリから読む時間（増分の上限 5ms）。取れなければ負
    const char* style = "rich";      // W2 BD-B8: この起動で通った絵の質（"rich" / "standard"。静的な文字列）。既定は rich
};
PresenterStatsEx GetPresenterStatsEx();
// SplashScreen のスレッドが、終わりに CPU の値を渡す
void PublishCpuStats(double cpuAvgMs, double cpuMaxMs, double cpuCorePct);
void PublishVram(double mb);   // 起動画面中の VRAM 使用量（MB）の最大を更新
// 表示器が決まったときに渡す（名前は PresenterName の静的な文字列）
void PublishPresenterChoice(PresenterKind kind, double capHz, int trailLines);
// 窓のあるモニタの SDR の白レベル（nit。取れなければ 0）
void PublishMonitor(double sdrWhiteNits);
void PublishFontLoadMs(double ms);
void PublishFirstFrameMs(double ms);
void PublishStyle(const char* styleName);   // 静的な文字列（"rich" / "standard"）
void ResetPresenterStats();

// ---------------------------------------------------------------- 表示器（Windows 依存）

class GaugeSurface;

enum class WaitResult : int { Tick = 0, Quit = 1, Timeout = 2 };

class IPresenter
{
public:
    virtual ~IPresenter() = default;
    virtual PresenterKind Kind() const = 0;
    // 描き終えたフレームを窓へ出す。alpha 0..1 は窓全体の濃さ（退場のフェード）。
    virtual bool Present(double alpha) = 0;
    // 次の拍まで待つ。quitEvent が立てば Quit。呼び側のタイマで進める表示器は Tick をすぐ返す（OwnsPacing() == false）。
    virtual WaitResult WaitNextFrame(void* quitEvent) { (void)quitEvent; return WaitResult::Tick; }
    virtual bool OwnsPacing() const { return false; }
    // 次に表示される時刻（QPC ms）。分からなければ nowMs をそのまま返す。
    virtual double DisplayTimeMs(double nowMs) { return nowMs; }
    virtual double RefreshHz() const { return 0.0; }
    // 何拍に 1 回描くか（WARP / RDP の 60Hz 上限。統計の判定に使う）
    virtual void SetStride(int) {}
    virtual bool IsHdr() const { return false; }
    virtual unsigned long long ReadbackBytes() const { return 0; }
    // 終わりに呼ぶ: 集めた間隔を統計へ流す
    virtual void Finalize() {}
    // ---- 引き継ぎの飛行窓（W2 BD-B5。DComp だけ）: 2 枚目の窓 hwnd へ、2 本目のスワップチェーンを同じ IDCompositionDevice の 2 つ目のターゲットとして付ける。
    virtual bool SupportsFlight() const { return false; }
    virtual bool AttachFlight(void* hwnd, IUnknown* swapChain, std::string& err) { (void)hwnd; (void)swapChain; err = "unsupported"; return false; }
    // 飛行窓の濃さ（フェードアウト）。Commit まで済ませる
    virtual void SetFlightAlpha(double alpha) { (void)alpha; }
    virtual void DetachFlight() {}
};

// ULW（読み戻し + UpdateLayeredWindow）。surface が null のとき、呼び側が Bits() へ描いてから Present する（classic / GDI+）。
class UlwPresenter final : public IPresenter
{
public:
    // hwnd は WS_EX_LAYERED の窓。w×h = DIB の大きさ（物理 px）。surface があれば Present で CopyPixels してから出す。
    static std::unique_ptr<UlwPresenter> Create(void* hwnd, int w, int h, GaugeSurface* surface, bool perPixelAlpha);
    ~UlwPresenter() override;
    PresenterKind Kind() const override { return PresenterKind::Ulw; }
    bool Present(double alpha) override;
    unsigned long long ReadbackBytes() const override { return readback_; }
    void* Dc() const;      // GDI で描くためのメモリ DC（GDI+ の簡易描画）
    void* Bits() const;    // BGRA の画素（行間 = Width()*4）
    int Width() const { return w_; }
    int Height() const { return h_; }
    // DIB の寸法を変える（従来のカードへ戻したとき）
    bool Resize(int w, int h);

private:
    UlwPresenter() = default;
    struct Dib;
    std::unique_ptr<Dib> dib_;
    void* hwnd_ = nullptr;
    GaugeSurface* surf_ = nullptr;
    bool alpha_ = true;
    int w_ = 0, h_ = 0;
    unsigned long long readback_ = 0;
};

// DirectComposition。surface を BindSwapChain した状態で作る。失敗は nullptr（err に理由）。
struct DCompOptions
{
    bool allowCompositorClock = true;   // 検証用に切れる
};
std::unique_ptr<IPresenter> CreateDCompPresenter(void* hwnd, GaugeSurface& surface, const DCompOptions& opt, std::string& err);

// 窓なし。描いた結果を CopyPixels で受け取る。
class OffscreenPresenter final : public IPresenter
{
public:
    explicit OffscreenPresenter(GaugeSurface& surface) : surf_(&surface) {}
    PresenterKind Kind() const override { return PresenterKind::Offscreen; }
    bool Present(double alpha) override { (void)alpha; return true; }
    bool CopyTo(std::uint8_t* dst, int dstPitch);
    unsigned long long ReadbackBytes() const override { return readback_; }

private:
    GaugeSurface* surf_;
    unsigned long long readback_ = 0;
};

// モニタの情報（窓のあるモニタ。HMONITOR は void* で受ける）
struct MonitorInfoEx
{
    int colorSpace = -1;          // DXGI_COLOR_SPACE_TYPE（取れなければ -1）
    float maxLuminance = 0.f;
    double refreshHz = 0.0;
    double sdrWhiteNits = 0.0;    // 取れなければ 0
};
MonitorInfoEx QueryMonitorInfoEx(void* hmonitor);

} // namespace dx12e::splash
