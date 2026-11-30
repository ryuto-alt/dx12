#pragma once

#include <Windows.h>

#include <directx/d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <array>
#include <functional>

#include "core/Types.h"

namespace dx12e
{

class Window;
class GraphicsDevice;
class CommandQueue;
class DescriptorHeap;

// ---- W2-CF5: waitable swapchain のフレーム遅延の待ち（純ロジック。デバイス無しでテストできる）----------------------
// 待ちには必ず上限の時間を付ける（デバイスの消失・遮蔽・止まったコンポジタで無限に待たない）。
constexpr u32 kFrameLatencyWaitTimeoutMs = 100;
constexpr u32 kFrameLatencyMin           = 1;
constexpr u32 kFrameLatencyMax           = 3;   // = SwapChain::kFrameCount
constexpr u32 kFrameLatencyDefault       = 3;   // DXGI の既定と同じ（今と同じ振る舞い）

constexpr u32 ClampFrameLatency(u32 n) { return n < kFrameLatencyMin ? kFrameLatencyMin : (n > kFrameLatencyMax ? kFrameLatencyMax : n); }

enum class PresentOutcome : u8 { Ok, Occluded, DeviceLost, Failed };
PresentOutcome ClassifyPresentResult(HRESULT hr);   // DXGI_STATUS_OCCLUDED は成功コード（Occluded）。DEVICE_REMOVED / RESET は DeviceLost

struct FrameLatencyStats
{
    u64    waits = 0;               // 実際に待ちを試みた回数
    u64    timeouts = 0;            // 上限の時間で戻った（または待ちが失敗した）回数
    u64    skippedUnpaired = 0;     // Present と対にならない待ちを見送った回数（描画しない周回で呼ばれたとき）
    u64    skippedLost = 0;         // デバイス消失後に見送った回数
    u64    polled = 0;              // 遮蔽中に待たずに（0ms で）確認だけした回数
    u64    presents = 0;
    u64    occludedPresents = 0;
    double lastWaitUs = 0, totalWaitUs = 0, maxWaitUs = 0;
    double lastPresentUs = 0, totalPresentUs = 0;               // Present 呼び出し自体の時間
    double lastInputToPresentUs = 0, totalInputToPresentUs = 0; // 待ちが戻った時点（入力を読む）から Present が戻るまで
    u64    inputToPresentSamples = 0;
    double AvgWaitUs() const { return waits ? totalWaitUs / static_cast<double>(waits) : 0.0; }
    double AvgPresentUs() const { return presents ? totalPresentUs / static_cast<double>(presents) : 0.0; }
    double AvgInputToPresentUs() const { return inputToPresentSamples ? totalInputToPresentUs / static_cast<double>(inputToPresentSamples) : 0.0; }
};

// 待ちの判断と統計。実際の待ち（WaitForSingleObjectEx）は呼び出し側が関数で渡す（テストでモックにできる）。
class FrameLatencyGate
{
public:
    using WaitFn = std::function<DWORD(DWORD timeoutMs)>;

    // 待つ。戻り値 false = 上限の時間で戻った（シグナルされなかった）。見送ったときは true。
    //  ・直前の Present が遮蔽（DXGI_STATUS_OCCLUDED）なら 0ms の確認だけ（100ms ずつ止まらない）。
    //  ・デバイス消失後は待たない。
    //  ・Present と対にならない待ち（前回の待ちから Present が無い）は見送る（トークンを使い切って止まるのを防ぐ）。
    bool Wait(const WaitFn& fn);
    void OnPresent(HRESULT hr, double presentUs, double inputToPresentUs);
    void ResetPairing() { m_waitsDone = m_presentsDone; }   // ResizeBuffers の後など

    const FrameLatencyStats& Stats() const { return m_stats; }
    bool Occluded() const { return m_occluded; }
    bool DeviceLost() const { return m_deviceLost; }
    void ClearStats() { m_stats = FrameLatencyStats{}; }

private:
    FrameLatencyStats m_stats;
    u64  m_waitsDone = 0, m_presentsDone = 0;
    bool m_occluded = false;
    bool m_deviceLost = false;
};

class SwapChain
{
public:
    static constexpr u32 kFrameCount = 3;

    SwapChain() = default;
    ~SwapChain();

    SwapChain(const SwapChain&) = delete;
    SwapChain& operator=(const SwapChain&) = delete;

    void Initialize(Window& window, GraphicsDevice& device,
                    CommandQueue& directQueue, DescriptorHeap& rtvHeap);

    void Present(bool vsync);
    void Resize(u32 width, u32 height, DescriptorHeap& rtvHeap);

    bool IsTearingSupported() const { return m_tearingSupported; }

    // ---- W2-CF5: waitable swapchain ----
    // SetMaximumFrameLatency(n)。n は 1..3 に丸める。既定 3（DXGI の既定と同じ）。Epic / 新規シーンのプロファイルは 2。
    void SetFrameLatency(u32 n);
    u32  GetFrameLatency() const { return m_frameLatency; }
    bool IsWaitable() const { return m_waitable != nullptr; }
    // Run ループの先頭（入力を読む前）で呼ぶ。上限 kFrameLatencyWaitTimeoutMs で必ず戻る。待ちオブジェクトが無ければ素通し。
    bool WaitForFrame();
    const FrameLatencyStats& LatencyStats() const { return m_gate.Stats(); }
    bool Occluded() const { return m_gate.Occluded(); }
    void ResetLatencyStats() { m_gate.ClearStats(); }

    ID3D12Resource*             GetCurrentBackBuffer()      const { return m_backBuffers[m_currentFrameIndex].Get(); }
    u32                         GetCurrentBackBufferIndex()  const { return m_currentFrameIndex; }
    D3D12_CPU_DESCRIPTOR_HANDLE GetCurrentRTV()             const { return m_rtvHandles[m_currentFrameIndex]; }
    DXGI_FORMAT                 GetFormat()                 const { return m_format; }

private:
    void CreateRenderTargetViews(ID3D12Device* device, DescriptorHeap& rtvHeap);
    UINT SwapChainFlags() const;   // 作成と ResizeBuffers で同じ値を渡す（ALLOW_TEARING | FRAME_LATENCY_WAITABLE_OBJECT）

    Microsoft::WRL::ComPtr<IDXGISwapChain4>                              m_swapChain;
    std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, kFrameCount>      m_backBuffers;
    std::array<D3D12_CPU_DESCRIPTOR_HANDLE, kFrameCount>                 m_rtvHandles{};
    u32                                                                  m_currentFrameIndex = 0;
    DXGI_FORMAT                                                          m_format = DXGI_FORMAT_R8G8B8A8_UNORM;
    bool                                                                 m_tearingSupported = false;
    HANDLE                                                               m_waitable = nullptr;   // GetFrameLatencyWaitableObject（複製。デストラクタで閉じる）
    u32                                                                  m_frameLatency = kFrameLatencyDefault;
    FrameLatencyGate                                                     m_gate;
    i64                                                                  m_inputStampQpc = 0;    // 直近の待ちが戻った時刻（0 = 無し）
};

} // namespace dx12e
