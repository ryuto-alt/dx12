// 起動画面の表示器（core/SplashPresenter.*。W2 BD-B3 / BA-8）のテスト。
//   (1) 純ロジック: 間隔の統計と合否、縮退の順、ペースの選び方、HDR の判定、表示時刻の選び方、WARP / RDP の上限
//   (2) 合成スワップチェーンのモード（WARP。窓なし）: バックバッファへ直接描いた絵が、読み戻しの経路（--splash-dump / ゴールデン）とビット一致。
//       HDR（FP16 + scRGB）では、SDR の絵に白レベルの倍率が掛かる。リサイズ後も描ける。
//   (3) DComp の表示器（窓を作るが表示しない）: 数十フレーム進めて、読み戻し 0・統計が出ること。DComp が使えない環境では SKIP。
#include "core/SplashPresenter.h"

#include <Windows.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "core/SplashGaugeRenderer.h"

namespace sp = dx12e::splash;

namespace
{
int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); ++g_fail; } } while (0)
#define CHECK_MSG(cond, ...) do { if (!(cond)) { std::printf("FAIL %s:%d  ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); ++g_fail; } } while (0)

bool Near(double a, double b, double e = 1e-9) { return std::fabs(a - b) <= e; }

void Test_Pure()
{
    // 縮退の順: DComp → ULW → GDI+
    CHECK(sp::PickPresenter(true, false, false) == sp::PresenterKind::DComp);
    CHECK(sp::PickPresenter(true, true, false) == sp::PresenterKind::Ulw);       // UNO_SPLASH_NO_DCOMP=1
    CHECK(sp::PickPresenter(true, false, true) == sp::PresenterKind::Gdi);       // UNO_SPLASH_FORCE_GDI=1
    CHECK(sp::PickPresenter(false, false, false) == sp::PresenterKind::Ulw);     // classic は DComp にしない
    CHECK(sp::NextOnFailure(sp::PresenterKind::DComp) == sp::PresenterKind::Ulw);
    CHECK(sp::NextOnFailure(sp::PresenterKind::Ulw) == sp::PresenterKind::Gdi);
    CHECK(sp::NextOnFailure(sp::PresenterKind::Gdi) == sp::PresenterKind::Gdi);
    CHECK(sp::WindowNeedsNoRedirectionBitmap(sp::PresenterKind::DComp));
    CHECK(!sp::WindowNeedsNoRedirectionBitmap(sp::PresenterKind::Ulw));
    CHECK(!sp::WindowNeedsNoRedirectionBitmap(sp::PresenterKind::Gdi));
    CHECK(std::string(sp::PresenterName(sp::PresenterKind::DComp)) == "dcomp");
    CHECK(std::string(sp::PresenterName(sp::PresenterKind::Ulw)) == "ulw");
    CHECK(std::string(sp::PresenterName(sp::PresenterKind::Gdi)) == "gdi+");

    // ペース: 合成クロック → waitable → タイマ
    CHECK(sp::PickPace(true, true) == sp::PaceMode::CompositorClock);
    CHECK(sp::PickPace(false, true) == sp::PaceMode::Waitable);
    CHECK(sp::PickPace(false, false) == sp::PaceMode::Timer);
    CHECK(sp::NextPaceOnFailure(sp::PaceMode::CompositorClock, true) == sp::PaceMode::Waitable);
    CHECK(sp::NextPaceOnFailure(sp::PaceMode::CompositorClock, false) == sp::PaceMode::Timer);
    CHECK(sp::NextPaceOnFailure(sp::PaceMode::Waitable, true) == sp::PaceMode::Timer);

    // WARP と RDP: 60Hz 上限・残像 3 本。通常は上限なし・12 本
    CHECK(sp::CapsFor(true, false).maxHz == 60.0 && sp::CapsFor(true, false).trailLines == 3);
    CHECK(sp::CapsFor(false, true).maxHz == 60.0 && sp::CapsFor(false, true).trailLines == 3);
    CHECK(sp::CapsFor(false, false).maxHz == 0.0 && sp::CapsFor(false, false).trailLines == 12);
    CHECK(sp::FrameStride(120.0, 60.0) == 2);
    CHECK(sp::FrameStride(144.0, 60.0) == 2);
    CHECK(sp::FrameStride(60.0, 60.0) == 1);
    CHECK(sp::FrameStride(120.0, 0.0) == 1);

    // HDR: G2084 のときだけ、リッチのときだけ
    CHECK(sp::ShouldUseHdr(sp::kDxgiColorSpaceG2084P2020, true, false));
    CHECK(!sp::ShouldUseHdr(sp::kDxgiColorSpaceG2084P2020, false, false));   // 標準は常に 8bit
    CHECK(!sp::ShouldUseHdr(sp::kDxgiColorSpaceG2084P2020, true, true));
    CHECK(!sp::ShouldUseHdr(0, true, false));                                // RGB_FULL_G22_NONE_P709（SDR）
    CHECK(!sp::ShouldUseHdr(-1, true, false));
    CHECK(Near(sp::SdrWhiteScale(80.0), 1.0));
    CHECK(Near(sp::SdrWhiteScale(240.0), 3.0));
    CHECK(Near(sp::SdrWhiteScale(0.0), 1.0));       // 取れない
    CHECK(Near(sp::SdrWhiteScale(5000.0), 1.0));    // 異常値

    // 表示時刻: 範囲外は「いま」、戻らない
    CHECK(Near(sp::ChooseDisplayTimeMs(1016.0, 1000.0, 0.0), 1016.0));
    CHECK(Near(sp::ChooseDisplayTimeMs(1500.0, 1000.0, 0.0), 1000.0));       // 遠すぎる
    CHECK(Near(sp::ChooseDisplayTimeMs(900.0, 1000.0, 0.0), 1000.0));        // 過去
    CHECK(Near(sp::ChooseDisplayTimeMs(std::nan(""), 1000.0, 0.0), 1000.0));
    CHECK(Near(sp::ChooseDisplayTimeMs(1005.0, 1000.0, 1010.0), 1010.0));    // 前回より戻らない

    // 分位点
    CHECK(Near(sp::Percentile({}, 0.5), 0.0));
    CHECK(Near(sp::Percentile({ 5.0 }, 0.99), 5.0));
    CHECK(Near(sp::Percentile({ 1, 2, 3, 4, 5 }, 0.5), 3.0));
    CHECK(Near(sp::Percentile({ 5, 4, 3, 2, 1 }, 1.0), 5.0));

    // 間隔の統計: 120Hz（8.333ms）。揺らぎ 0.1ms の列は合格、1 つだけ 2ms ずれても p99 に出る
    const double p120 = 1000.0 / 120.0;
    {
        std::vector<double> v;
        for (int i = 0; i < 200; ++i) v.push_back(p120 + ((i % 2) ? 0.1 : -0.1));
        const sp::IntervalSummary s = sp::SummarizeIntervals(v, p120);
        CHECK(s.count == 200 && s.multiBeat == 0);
        CHECK(Near(s.p50Ms, p120, 0.11));
        CHECK(s.jitterP99Ms < 0.11);
        CHECK(sp::JudgeInterval(s, 120.0, true) == sp::IntervalVerdict::Pass);
        CHECK(sp::JudgeInterval(s, 119.88, true) == sp::IntervalVerdict::Pass);
        CHECK(sp::JudgeInterval(s, 10.0, true) == sp::IntervalVerdict::RecordOnly);
    CHECK(sp::JudgeInterval(s, 60.0, true) == sp::IntervalVerdict::Pass);      // 60Hz のモニタは 60Hz で同じ判定
        CHECK(sp::JudgeInterval(s, 144.0, true) == sp::IntervalVerdict::Pass);
        CHECK(sp::JudgeInterval(s, 120.0, false) == sp::IntervalVerdict::RecordOnly);   // nextEstimatedFrameTime が進まない
    }
    {
        std::vector<double> v(200, p120);
        for (int i = 0; i < 10; ++i) v[static_cast<size_t>(i) * 20] = p120 + 2.0;   // 5% が 2ms ずれる
        const sp::IntervalSummary s = sp::SummarizeIntervals(v, p120);
        CHECK(s.jitterP99Ms > 1.5);
        CHECK(sp::JudgeInterval(s, 120.0, true) == sp::IntervalVerdict::Fail);
    }
    {
        // 2 拍ぶんの観測は 1 フレームの間隔に直し（揺らぎにしない）、数は multiBeat に残す
        std::vector<double> v(100, p120);
        v[10] = p120 * 2.0;
        const sp::IntervalSummary s = sp::SummarizeIntervals(v, p120);
        CHECK(s.multiBeat == 1);
        CHECK(Near(s.p99Ms, p120, 0.01));
        CHECK(s.jitterP99Ms < 0.01);
    }
    {
        // 自分の Present の間隔: 落ちたフレーム（2 拍）は割らずに揺らぎに数える
        std::vector<sp::PresentSample> v(200, sp::PresentSample{ p120, 1 });
        sp::IntervalSummary ok = sp::SummarizePresentIntervals(v, p120);
        CHECK(ok.jitterP99Ms < 0.01 && ok.multiBeat == 0);
        CHECK(sp::JudgeInterval(ok, 120.0, true) == sp::IntervalVerdict::Pass);
        for (int i = 0; i < 4; ++i) v[static_cast<size_t>(i) * 40] = { p120 * 2.0, 1 };   // 2% が落ちた
        sp::IntervalSummary bad = sp::SummarizePresentIntervals(v, p120);
        CHECK(bad.multiBeat == 4 && Near(bad.p99Ms, p120 * 2.0, 0.01));
        CHECK(sp::JudgeInterval(bad, 120.0, true) == sp::IntervalVerdict::Fail);
        v.assign(200, { p120 * 2.0, 2 });   // 2 つ Present を見逃した観測は 1 Present あたりに直す
        CHECK(sp::SummarizePresentIntervals(v, p120).multiBeat == 0);
    }
    {
        // 60Hz 上限（120Hz の拍を 2 拍に 1 回）: stride = 2 で 16.67ms を基準にする
        std::vector<double> v(100, 2.0 * p120);
        const sp::IntervalSummary s = sp::SummarizeIntervals(v, p120, 2);
        CHECK(s.jitterP99Ms < 0.01 && s.multiBeat == 0);
    }
    {
        const sp::IntervalSummary few = sp::SummarizeIntervals({ p120, p120 }, p120);
        CHECK(sp::JudgeInterval(few, 120.0, true) == sp::IntervalVerdict::RecordOnly);   // サンプル不足
        const sp::IntervalSummary none = sp::SummarizeIntervals({}, p120);
        CHECK(none.count == 0 && sp::JudgeInterval(none, 120.0, true) == sp::IntervalVerdict::RecordOnly);
    }
    CHECK(Near(sp::RefreshHzFromRational(120000, 1000), 120.0));
    CHECK(Near(sp::RefreshHzFromRational(0, 1), 0.0));
    CHECK(Near(sp::RefreshHzFromRational(60, 0), 0.0));
    CHECK(sp::CpuWithinBudget(1.9, 14.0));
    CHECK(!sp::CpuWithinBudget(2.1, 5.0));
    CHECK(!sp::CpuWithinBudget(1.0, 16.0));
    // 高リフレッシュ: 1 コアの割合の上限はレートに比例（60Hz 以下は 15% のまま。1 フレームの 2.0ms は変わらない）
    CHECK(Near(sp::CpuCoreBudgetPct(60.0), 15.0) && Near(sp::CpuCoreBudgetPct(30.0), 15.0) && Near(sp::CpuCoreBudgetPct(0.0), 15.0));
    CHECK(Near(sp::CpuCoreBudgetPct(120.0), 30.0) && Near(sp::CpuCoreBudgetPct(165.0), 41.25));
    CHECK(sp::CpuWithinBudget(1.0, 16.0, 165.0));     // 1.0ms x 165Hz = 16.5%
    CHECK(!sp::CpuWithinBudget(2.1, 16.0, 165.0));    // 1 フレームの上限は不変
    CHECK(!sp::CpuWithinBudget(1.0, 45.0, 165.0));
    CHECK(!sp::CpuWithinBudget(1.0, 16.0, 60.0));
}

// ---------------------------------------------------------------- (2) スワップチェーンのモード（WARP）
sp::SplashInfo MakeInfo()
{
    sp::SplashInfo i;
    i.version = L"v0.9.3";
    i.drawingNo = L"UN-0.9.3";
    i.verLines = { L"build 2611.26 · x64 · Development", L"WARP · Driver —", L"前回 3.78 s" };
    i.stepTitle = L"アセットを読み込み中";
    i.stepDetail = L"8,536 / 12,480 件";
    for (int k = 0; k < 5; ++k)
    {
        sp::SplashStepCell c;
        wchar_t no[8]; std::swprintf(no, 8, L"%02d", k + 1);
        c.no = no; c.name = sp::GaugeStepName(false, false, k);
        i.steps.push_back(c);
    }
    i.stepCur = 3;
    i.progress = 0.684;
    return i;
}

float HalfToFloat(std::uint16_t h)
{
    const int s = (h >> 15) & 1, e = (h >> 10) & 0x1f, m = h & 0x3ff;
    float v;
    if (e == 0) v = std::ldexp(static_cast<float>(m), -24);
    else if (e == 31) v = m ? std::nanf("") : INFINITY;
    else v = std::ldexp(static_cast<float>(m | 0x400), e - 25);
    return s ? -v : v;
}
float SrgbToLinear(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }

void Test_SwapChainMode()
{
    const sp::GaugeLayout lay = sp::PickGaugeLayout(1366, 768);   // 段階 S（小さく速い）
    const sp::GaugeFrame f = sp::EvaluateGauge(sp::GaugePath::Fast, 700.0, 0.f);
    const sp::SplashInfo info = MakeInfo();

    // 参照: 読み戻しの経路（--splash-dump / ゴールデンと同じ）
    sp::GaugeSurface ref;
    if (!ref.Init(1.0f, lay, true)) { CHECK_MSG(false, "Init(ref): %s", ref.LastError().c_str()); return; }
    CHECK(ref.Draw(f, info));
    const int W = ref.Width(), H = ref.Height();
    std::vector<std::uint8_t> refPx(static_cast<size_t>(W) * H * 4);
    CHECK(ref.CopyPixels(refPx.data(), W * 4));

    // スワップチェーンのバックバッファへ直接描く（SDR）
    {
        sp::GaugeSurface s;
        if (!s.Init(1.0f, lay, true)) { CHECK_MSG(false, "Init(sc): %s", s.LastError().c_str()); return; }
        if (!s.BindSwapChain(false, 1.0f)) { std::printf("SKIP swapchain: %s\n", s.LastError().c_str()); return; }
        CHECK(s.HasSwapChain() && !s.IsHdr() && s.SwapChain() != nullptr);
        std::vector<std::uint8_t> bb(static_cast<size_t>(W) * H * 4), bb2(bb.size());
        CHECK(s.Draw(f, info));
        CHECK(s.DebugReadBackbuffer(bb.data(), W * 4));
        CHECK_MSG(std::memcmp(bb.data(), refPx.data(), bb.size()) == 0, "SDR のバックバッファが読み戻しの経路とビット一致しない");
        CHECK(!s.CopyPixels(bb2.data(), W * 4));   // このモードでは読み戻さない（読み戻しの本数 0 を守る）
        // 2 回目: Present でバッファが回っても、同じ絵（ターゲットのビットマップを作り直さない）
        CHECK(s.PresentSwapChain());
        CHECK(s.Draw(f, info));
        CHECK(s.DebugReadBackbuffer(bb2.data(), W * 4));
        CHECK_MSG(std::memcmp(bb2.data(), refPx.data(), bb2.size()) == 0, "Present 後の 2 フレーム目がビット一致しない");
        CHECK(s.PresentSwapChain());
        // DPI 変更（ResizeBuffers）: ターゲットを先に解放し、新しい大きさで描ける
        CHECK(s.OnDpiChanged(1.5f));
        CHECK(s.Width() > W && s.Height() > H);
        CHECK(s.Draw(f, info));
        CHECK(s.PresentSwapChain());
    }

    // HDR（FP16 + scRGB）。SDR の白レベル 2.0 倍（160 nit）を掛けて載せる。窓の画素の 1 つ 1 つが sRGB → 線形 → ×2 になる
    {
        sp::GaugeSurface s;
        if (!s.Init(1.0f, lay, true)) { CHECK_MSG(false, "Init(hdr): %s", s.LastError().c_str()); return; }
        if (!s.BindSwapChain(true, 2.0f)) { std::printf("SKIP hdr swapchain: %s\n", s.LastError().c_str()); return; }
        CHECK(s.IsHdr());
        CHECK(s.Draw(f, info));
        std::vector<std::uint16_t> half(static_cast<size_t>(W) * H * 4);
        CHECK(s.DebugReadBackbuffer(half.data(), W * 8));
        double maxErr = 0.0;
        long checkedPx = 0;
        for (size_t y = 0; y < static_cast<size_t>(H); y += 7)
            for (size_t x = 0; x < static_cast<size_t>(W); x += 5)
            {
                const size_t i = (y * static_cast<size_t>(W) + x) * 4;
                const float a = refPx[i + 3] / 255.f;
                if (a < 0.999f) continue;   // 不透明の画素で比べる
                // refPx は BGRA。half は R16G16B16A16（R, G, B, A）なので、チャンネルを入れ替えて比べる
                for (int c = 0; c < 3; ++c)
                {
                    const float want = SrgbToLinear(refPx[i + c] / 255.f) * 2.0f;
                    const float got = HalfToFloat(half[i + (2 - c)]);
                    maxErr = std::max(maxErr, static_cast<double>(std::fabs(want - got)));
                }
                ++checkedPx;
            }
        CHECK(checkedPx > 1000);
        CHECK_MSG(maxErr < 0.02, "HDR の画素が sRGB→線形×白レベルと合わない（最大差 %.4f）", maxErr);
        CHECK(s.PresentSwapChain());
    }
}

// ---------------------------------------------------------------- (3) DComp の表示器（窓は作るが表示しない）
LRESULT CALLBACK TestProc(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcW(h, m, w, l); }

void Test_DComp()
{
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = TestProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"UnoSplashPresenterTest";
    RegisterClassExW(&wc);
    HWND hwnd = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW, wc.lpszClassName, L"", WS_POPUP, 0, 0, 640, 360, nullptr, nullptr, wc.hInstance, nullptr);
    if (!hwnd) { std::printf("SKIP dcomp: CreateWindowEx\n"); return; }

    const sp::GaugeLayout lay = sp::PickGaugeLayout(1366, 768);
    sp::GaugeSurface surf;
    if (!surf.Init(1.0f, lay, true)) { CHECK_MSG(false, "Init: %s", surf.LastError().c_str()); DestroyWindow(hwnd); return; }
    if (!surf.BindSwapChain(false, 1.0f)) { std::printf("SKIP dcomp: %s\n", surf.LastError().c_str()); DestroyWindow(hwnd); return; }
    std::string err;
    std::unique_ptr<sp::IPresenter> p = sp::CreateDCompPresenter(hwnd, surf, sp::DCompOptions{}, err);
    if (!p) { std::printf("SKIP dcomp: %s\n", err.c_str()); DestroyWindow(hwnd); return; }
    CHECK(p->Kind() == sp::PresenterKind::DComp);
    CHECK(p->ReadbackBytes() == 0);

    HANDLE quit = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    const sp::SplashInfo info = MakeInfo();
    int ticks = 0;
    double lastDisp = 0.0;
    LARGE_INTEGER q0, qf, q1;
    QueryPerformanceFrequency(&qf);
    QueryPerformanceCounter(&q0);
    for (int i = 0; i < 40; ++i)
    {
        const sp::WaitResult r = p->WaitNextFrame(quit);
        CHECK(r != sp::WaitResult::Quit);
        LARGE_INTEGER n;
        QueryPerformanceCounter(&n);
        const double nowMs = static_cast<double>(n.QuadPart) * 1000.0 / static_cast<double>(qf.QuadPart);
        const double disp = p->DisplayTimeMs(nowMs);
        CHECK(disp >= nowMs - 1e-6 && disp <= nowMs + 100.0 && disp >= lastDisp);
        lastDisp = disp;
        const sp::GaugeFrame f = sp::EvaluateGauge(sp::GaugePath::Fast, i * 16.0, 0.f);
        CHECK(surf.Draw(f, info));
        CHECK(p->Present(1.0));
        ++ticks;
    }
    QueryPerformanceCounter(&q1);
    CHECK(ticks == 40);
    CHECK(p->ReadbackBytes() == 0);
    p->Finalize();
    const sp::PresenterStatsEx st = sp::GetPresenterStatsEx();
    std::printf("dcomp: pace=%s refresh=%.2f Hz samples=%zu p50=%.3f p99=%.3f jitterP99=%.3f verdict=%s (%.1f ms for 40 frames)\n", st.pace, st.base.refreshHz,
                st.intervalSamples, st.base.intervalP50Ms, st.base.intervalP99Ms, st.jitterP99Ms, sp::VerdictName(st.verdict),
                static_cast<double>(q1.QuadPart - q0.QuadPart) * 1000.0 / static_cast<double>(qf.QuadPart));

    // 終了イベントを渡していれば、合成クロックの待ちはすぐに戻る（100ms 待たない）
    SetEvent(quit);
    QueryPerformanceCounter(&q0);
    CHECK(p->WaitNextFrame(quit) == sp::WaitResult::Quit);
    QueryPerformanceCounter(&q1);
    CHECK_MSG(static_cast<double>(q1.QuadPart - q0.QuadPart) * 1000.0 / static_cast<double>(qf.QuadPart) < 50.0, "終了イベントで待ちが戻らない");

    p.reset();   // DComp のデバイスを描画面より先に解放する
    CloseHandle(quit);
    DestroyWindow(hwnd);
}
} // namespace

int main()
{
    Test_Pure();
    Test_SwapChainMode();
    Test_DComp();
    if (g_fail == 0) std::printf("SplashPresenterTests: OK\n");
    return g_fail == 0 ? 0 : 1;
}
