#include "SwapChain.h"

#include "GraphicsDevice.h"
#include "CommandQueue.h"
#include "DescriptorHeap.h"
#include "core/Assert.h"
#include "core/Logger.h"
#include "core/Window.h"

using Microsoft::WRL::ComPtr;

namespace dx12e
{

namespace
{
double QpcToUs(i64 ticks)
{
    static const double sFreq = []{ LARGE_INTEGER f; QueryPerformanceFrequency(&f); return static_cast<double>(f.QuadPart); }();
    return static_cast<double>(ticks) * 1e6 / sFreq;
}
i64 QpcNow() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }
} // namespace

PresentOutcome ClassifyPresentResult(HRESULT hr)
{
    if (hr == DXGI_STATUS_OCCLUDED) return PresentOutcome::Occluded;
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) return PresentOutcome::DeviceLost;
    return FAILED(hr) ? PresentOutcome::Failed : PresentOutcome::Ok;
}

bool FrameLatencyGate::Wait(const WaitFn& fn)
{
    if (m_deviceLost) { ++m_stats.skippedLost; return true; }
    if (m_waitsDone > m_presentsDone) { ++m_stats.skippedUnpaired; return true; }
    ++m_waitsDone;
    if (!fn) return true;

    const bool poll = m_occluded;   // 遮蔽中は確認だけ（止まらない）
    const DWORD timeout = poll ? 0u : kFrameLatencyWaitTimeoutMs;
    const i64 t0 = QpcNow();
    const DWORD r = fn(timeout);
    const double us = QpcToUs(QpcNow() - t0);

    ++m_stats.waits;
    if (poll) ++m_stats.polled;
    m_stats.lastWaitUs = us;
    m_stats.totalWaitUs += us;
    if (us > m_stats.maxWaitUs) m_stats.maxWaitUs = us;
    if (r == WAIT_OBJECT_0) return true;
    // WAIT_TIMEOUT / WAIT_FAILED / WAIT_ABANDONED: 待たずに進む（どれも呼び出しは即座に戻る）
    ++m_stats.timeouts;
    return false;
}

void FrameLatencyGate::OnPresent(HRESULT hr, double presentUs, double inputToPresentUs)
{
    const PresentOutcome o = ClassifyPresentResult(hr);
    ++m_presentsDone;
    ++m_stats.presents;
    m_occluded = (o == PresentOutcome::Occluded);
    if (m_occluded) ++m_stats.occludedPresents;
    if (o == PresentOutcome::DeviceLost) m_deviceLost = true;
    else if (o == PresentOutcome::Ok || o == PresentOutcome::Occluded) m_deviceLost = false;
    m_stats.lastPresentUs = presentUs;
    m_stats.totalPresentUs += presentUs;
    if (inputToPresentUs >= 0.0)
    {
        m_stats.lastInputToPresentUs = inputToPresentUs;
        m_stats.totalInputToPresentUs += inputToPresentUs;
        ++m_stats.inputToPresentSamples;
    }
}

SwapChain::~SwapChain()
{
    if (m_waitable) { CloseHandle(m_waitable); m_waitable = nullptr; }
}

UINT SwapChain::SwapChainFlags() const
{
    return (m_tearingSupported ? static_cast<UINT>(DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING) : 0u)
         | static_cast<UINT>(DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT);
}

void SwapChain::SetFrameLatency(u32 n)
{
    m_frameLatency = ClampFrameLatency(n);
    if (m_swapChain && m_waitable)
        m_swapChain->SetMaximumFrameLatency(m_frameLatency);
}

bool SwapChain::WaitForFrame()
{
    if (!m_waitable) return true;   // 素通し
    const HANDLE h = m_waitable;
    const bool ok = m_gate.Wait([h](DWORD ms) { return WaitForSingleObjectEx(h, ms, TRUE); });
    m_inputStampQpc = QpcNow();     // ここから入力を読む
    return ok;
}

void SwapChain::Initialize(Window& window, GraphicsDevice& device,
                           CommandQueue& directQueue, DescriptorHeap& rtvHeap)
{
    // ティアリングサポート検出
    ComPtr<IDXGIFactory5> factory5;
    if (SUCCEEDED(device.GetFactory()->QueryInterface(IID_PPV_ARGS(&factory5))))
    {
        BOOL allowTearing = FALSE;
        if (SUCCEEDED(factory5->CheckFeatureSupport(
                DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allowTearing, sizeof(allowTearing))))
        {
            m_tearingSupported = (allowTearing == TRUE);
        }
    }
    Logger::Info("Tearing support: {}", m_tearingSupported ? "yes" : "no");

    DXGI_SWAP_CHAIN_DESC1 swapChainDesc{};
    swapChainDesc.Width       = window.GetWidth();
    swapChainDesc.Height      = window.GetHeight();
    swapChainDesc.Format      = m_format;
    swapChainDesc.Stereo      = FALSE;
    swapChainDesc.SampleDesc  = { 1, 0 };
    swapChainDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    swapChainDesc.BufferCount = kFrameCount;
    swapChainDesc.Scaling     = DXGI_SCALING_STRETCH;
    swapChainDesc.SwapEffect  = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    swapChainDesc.AlphaMode   = DXGI_ALPHA_MODE_UNSPECIFIED;
    swapChainDesc.Flags       = SwapChainFlags();

    ComPtr<IDXGISwapChain1> swapChain1;
    ThrowIfFailed(device.GetFactory()->CreateSwapChainForHwnd(
        directQueue.GetQueue(),
        window.GetHwnd(),
        &swapChainDesc,
        nullptr,
        nullptr,
        &swapChain1));

    // ALT+ENTER によるフルスクリーン切り替えを無効化
    ThrowIfFailed(device.GetFactory()->MakeWindowAssociation(
        window.GetHwnd(), DXGI_MWA_NO_ALT_ENTER));

    ThrowIfFailed(swapChain1.As(&m_swapChain));

    // W2-CF5: waitable。既定の最大遅延は 3（DXGI の既定と同じ）。
    m_waitable = m_swapChain->GetFrameLatencyWaitableObject();
    m_swapChain->SetMaximumFrameLatency(m_frameLatency);

    m_currentFrameIndex = m_swapChain->GetCurrentBackBufferIndex();

    // バックバッファ取得 + RTV作成
    CreateRenderTargetViews(device.GetDevice(), rtvHeap);

    Logger::Info("SwapChain initialized ({}x{}, {} buffers, FLIP_DISCARD, waitable latency {})",
        window.GetWidth(), window.GetHeight(), kFrameCount, m_frameLatency);
}

void SwapChain::Present(bool vsync)
{
    UINT syncInterval = vsync ? 1 : 0;
    UINT flags = (!vsync && m_tearingSupported) ? DXGI_PRESENT_ALLOW_TEARING : 0;
    const i64 t0 = QpcNow();
    const HRESULT hr = m_swapChain->Present(syncInterval, flags);
    const i64 t1 = QpcNow();
    // 遮蔽（DXGI_STATUS_OCCLUDED）は成功コード。ゲートが以後の待ちを 0ms の確認に切り替える。デバイス消失は下で投げる。
    m_gate.OnPresent(hr, QpcToUs(t1 - t0), m_inputStampQpc ? QpcToUs(t1 - m_inputStampQpc) : -1.0);
    m_inputStampQpc = 0;
    ThrowIfFailed(hr);
    m_currentFrameIndex = m_swapChain->GetCurrentBackBufferIndex();
}

void SwapChain::Resize(u32 width, u32 height, DescriptorHeap& /*rtvHeap*/)
{
    // バックバッファの参照を解放
    for (auto& buffer : m_backBuffers)
    {
        buffer.Reset();
    }

    ThrowIfFailed(m_swapChain->ResizeBuffers(
        kFrameCount,
        width,
        height,
        m_format,
        SwapChainFlags()));   // 作成時と同じフラグ（WAITABLE を落とすと DXGI_ERROR_INVALID_CALL）
    if (m_waitable) m_swapChain->SetMaximumFrameLatency(m_frameLatency);
    m_gate.ResetPairing();

    m_currentFrameIndex = m_swapChain->GetCurrentBackBufferIndex();

    // バックバッファ再取得 + 既存RTVハンドルにRTV上書き作成
    ComPtr<ID3D12Device> device;
    ThrowIfFailed(m_swapChain->GetDevice(IID_PPV_ARGS(&device)));
    for (u32 i = 0; i < kFrameCount; ++i)
    {
        ThrowIfFailed(m_swapChain->GetBuffer(i, IID_PPV_ARGS(&m_backBuffers[i])));
        device->CreateRenderTargetView(m_backBuffers[i].Get(), nullptr, m_rtvHandles[i]);
    }

    Logger::Info("SwapChain resized ({}x{})", width, height);
}

void SwapChain::CreateRenderTargetViews(ID3D12Device* device, DescriptorHeap& rtvHeap)
{
    for (u32 i = 0; i < kFrameCount; ++i)
    {
        ThrowIfFailed(m_swapChain->GetBuffer(i, IID_PPV_ARGS(&m_backBuffers[i])));

        m_rtvHandles[i] = rtvHeap.Allocate();
        device->CreateRenderTargetView(m_backBuffers[i].Get(), nullptr, m_rtvHandles[i]);
    }
}

} // namespace dx12e
