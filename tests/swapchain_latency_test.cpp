// SwapchainLatencyTests（gpu）: W2-CF5 waitable swapchain。
//   ・純ロジック（モック）: 待ちの上限（100ms）、遮蔽（DXGI_STATUS_OCCLUDED）で待ちが止まらない、デバイス消失後は待たない、
//     Present と対にならない待ちの見送り、N の丸め。
//   ・実デバイス: 出さない窓（HWND を作るだけ。Show しない）のままスワップチェーンを作り、
//     ResizeBuffers を 0x0 を含む 6 通りの大きさで続けて呼んでも、待ちが上限で必ず戻る。N の切り替え。
#include <Windows.h>

#include <chrono>
#include <cstdio>
#include <vector>

#include "core/Window.h"
#include "graphics/CommandQueue.h"
#include "graphics/DescriptorHeap.h"
#include "graphics/GraphicsDevice.h"
#include "graphics/SwapChain.h"

using namespace dx12e;

static int g_fail = 0;
#define CHECK(cond, ...)                                  \
    do {                                                  \
        if (!(cond)) {                                    \
            std::printf("FAIL: " __VA_ARGS__);            \
            std::printf("\n");                            \
            ++g_fail;                                     \
        }                                                 \
    } while (0)

static void PureLogic()
{
    CHECK(ClampFrameLatency(0) == 1 && ClampFrameLatency(1) == 1 && ClampFrameLatency(2) == 2 &&
          ClampFrameLatency(3) == 3 && ClampFrameLatency(99) == 3, "N は 1..3 に丸める");
    CHECK(kFrameLatencyDefault == 3 && kFrameLatencyDefault == SwapChain::kFrameCount, "既定は 3（DXGI の既定と同じ）");
    CHECK(kFrameLatencyWaitTimeoutMs <= 100, "待ちの上限は 100ms 以下");

    CHECK(ClassifyPresentResult(S_OK) == PresentOutcome::Ok, "S_OK");
    CHECK(ClassifyPresentResult(DXGI_STATUS_OCCLUDED) == PresentOutcome::Occluded, "OCCLUDED は成功コードの遮蔽");
    CHECK(SUCCEEDED(DXGI_STATUS_OCCLUDED), "OCCLUDED は SUCCEEDED（ThrowIfFailed で落ちない）");
    CHECK(ClassifyPresentResult(DXGI_ERROR_DEVICE_REMOVED) == PresentOutcome::DeviceLost, "DEVICE_REMOVED");
    CHECK(ClassifyPresentResult(DXGI_ERROR_DEVICE_RESET) == PresentOutcome::DeviceLost, "DEVICE_RESET");
    CHECK(ClassifyPresentResult(E_FAIL) == PresentOutcome::Failed, "E_FAIL");

    // (2) Present が OCCLUDED を返すモック: 待ちの経路が止まらない。
    {
        FrameLatencyGate g;
        std::vector<DWORD> asked;
        auto neverSignal = [&](DWORD ms) { asked.push_back(ms); return static_cast<DWORD>(WAIT_TIMEOUT); };
        // 通常: 上限 100ms で待つ（モックは即 TIMEOUT を返す）
        CHECK(!g.Wait(neverSignal), "シグナルが来なければ false（上限で戻る）");
        CHECK(asked.size() == 1 && asked[0] == kFrameLatencyWaitTimeoutMs, "通常は上限 100ms で待つ");
        // 遮蔽の Present
        g.OnPresent(DXGI_STATUS_OCCLUDED, 10.0, 20.0);
        CHECK(g.Occluded(), "遮蔽の記録");
        for (int i = 0; i < 50; ++i)
        {
            g.Wait(neverSignal);
            g.OnPresent(DXGI_STATUS_OCCLUDED, 10.0, 20.0);
        }
        bool allPoll = true;
        for (size_t i = 1; i < asked.size(); ++i) allPoll = allPoll && asked[i] == 0;
        CHECK(allPoll && asked.size() == 51, "遮蔽中は 0ms の確認だけ（100ms ずつ止まらない）");
        CHECK(g.Stats().polled == 50 && g.Stats().occludedPresents == 51, "遮蔽の統計");
        // 復帰
        g.OnPresent(S_OK, 10.0, 20.0);
        asked.clear();
        g.Wait(neverSignal);
        CHECK(asked.size() == 1 && asked[0] == kFrameLatencyWaitTimeoutMs, "遮蔽が解けたら上限つきの待ちへ戻る");
    }
    // Present と対にならない待ちは見送る（描画しない周回で呼ばれてもトークンを使い切って止まらない）
    {
        FrameLatencyGate g;
        int calls = 0;
        auto sig = [&](DWORD) { ++calls; return static_cast<DWORD>(WAIT_OBJECT_0); };
        g.Wait(sig);                       // 1 回目は待つ
        for (int i = 0; i < 10; ++i) g.Wait(sig);   // Present が無い周回
        CHECK(calls == 1 && g.Stats().skippedUnpaired == 10, "Present の無い周回では待たない");
        g.OnPresent(S_OK, 1.0, 1.0);
        g.Wait(sig);
        CHECK(calls == 2, "Present の後は待つ");
        g.ResetPairing();
        g.Wait(sig);
        CHECK(calls == 3, "ResizeBuffers の後（ResetPairing）は次の待ちが通る");
    }
    // デバイス消失後は待たない
    {
        FrameLatencyGate g;
        int calls = 0;
        auto sig = [&](DWORD) { ++calls; return static_cast<DWORD>(WAIT_TIMEOUT); };
        g.OnPresent(DXGI_ERROR_DEVICE_REMOVED, 1.0, -1.0);
        for (int i = 0; i < 5; ++i) CHECK(g.Wait(sig), "消失後は即 true");
        CHECK(calls == 0 && g.Stats().skippedLost == 5 && g.DeviceLost(), "消失後は待ちの関数を呼ばない");
    }
    // 待ちの関数が失敗を返しても戻る
    {
        FrameLatencyGate g;
        CHECK(!g.Wait([](DWORD) { return static_cast<DWORD>(WAIT_FAILED); }), "WAIT_FAILED でも戻る");
        CHECK(g.Stats().timeouts == 1, "失敗も timeouts に数える");
    }
}

static double NowMs()
{
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

int main()
{
    PureLogic();

    HINSTANCE hInst = GetModuleHandleW(nullptr);
    Window window;
    // deferShow=true: HWND を作るだけで Show しない（窓は出ない）。
    try { window.Initialize(hInst, SW_HIDE, 1280, 720, L"swapchain_latency_test", true, false); }
    catch (...) { std::printf("FAIL: Window::Initialize\n"); return 1; }

    GraphicsDevice dev;
    try { dev.Initialize(window); }
    catch (...) { std::printf("FAIL: GraphicsDevice::Initialize\n"); return 1; }

    CommandQueue queue;
    queue.Initialize(dev, D3D12_COMMAND_LIST_TYPE_DIRECT);
    DescriptorHeap rtv;
    rtv.Initialize(dev, D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 3, false);

    SwapChain sc;
    try { sc.Initialize(window, dev, queue, rtv); }
    catch (...) { std::printf("FAIL: SwapChain::Initialize\n"); return 1; }

    CHECK(sc.IsWaitable(), "waitable で作られる");
    CHECK(sc.GetFrameLatency() == 3, "既定の N は 3");

    const double budgetMs = kFrameLatencyWaitTimeoutMs + 60.0;   // 上限 + スケジューラの余裕

    // 1 フレーム: 待ち → Present。待ちは上限で必ず戻る。
    auto frame = [&](const char* tag) {
        const double t0 = NowMs();
        sc.WaitForFrame();
        const double dt = NowMs() - t0;
        CHECK(dt < budgetMs, "%s: 待ちが上限で戻らない %.1fms", tag, dt);
        try { sc.Present(false); }
        catch (...) { std::printf("FAIL: %s: Present が投げた\n", tag); ++g_fail; }
    };

    for (int i = 0; i < 10; ++i) frame("warmup");
    CHECK(sc.LatencyStats().presents == 10, "Present の統計");
    CHECK(sc.LatencyStats().waits >= 1, "待ちの統計");

    // (1) ResizeBuffers を 0x0 を含む 6 通りの大きさで続けて呼ぶ。
    struct Sz { u32 w, h; };
    const Sz sizes[6] = { {0, 0}, {1280, 720}, {1, 1}, {0, 540}, {1920, 1080}, {0, 0} };
    int idx = 0;
    for (const Sz& s : sizes)
    {
        char tag[48]; std::snprintf(tag, sizeof(tag), "resize#%d(%ux%u)", idx++, s.w, s.h);
        queue.WaitIdle();
        try { sc.Resize(s.w, s.h, rtv); }
        catch (...) { std::printf("FAIL: %s: ResizeBuffers が投げた\n", tag); ++g_fail; continue; }
        CHECK(sc.IsWaitable(), "%s: waitable のまま", tag);
        for (int k = 0; k < 4; ++k) frame(tag);
    }

    // N の切り替え
    for (u32 n : { 2u, 1u, 3u, 7u, 0u })
    {
        sc.SetFrameLatency(n);
        CHECK(sc.GetFrameLatency() == ClampFrameLatency(n), "N=%u の設定", n);
        for (int k = 0; k < 6; ++k) frame("setN");
    }

    // 最大待ち時間（実測）が上限内
    CHECK(sc.LatencyStats().maxWaitUs / 1000.0 < budgetMs, "最大の待ち %.1fms", sc.LatencyStats().maxWaitUs / 1000.0);
    std::printf("INFO: waits=%llu timeouts=%llu avgWait=%.0fus maxWait=%.0fus avgPresent=%.0fus avgInputToPresent=%.0fus\n",
        static_cast<unsigned long long>(sc.LatencyStats().waits), static_cast<unsigned long long>(sc.LatencyStats().timeouts),
        sc.LatencyStats().AvgWaitUs(), sc.LatencyStats().maxWaitUs, sc.LatencyStats().AvgPresentUs(), sc.LatencyStats().AvgInputToPresentUs());

    queue.WaitIdle();
    if (g_fail) { std::printf("swapchain_latency_test: %d FAIL\n", g_fail); return 1; }
    std::printf("swapchain_latency_test: OK\n");
    return 0;
}
