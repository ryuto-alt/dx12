#include "CommandQueue.h"

#include "GraphicsDevice.h"
#include "graphics/UploadRing.h"
#include "core/Assert.h"
#include "core/Logger.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace dx12e
{

namespace
{
std::atomic<u64> g_waitIdleCount{0};

// 監査（シーン切替の計測）。g_auditOn が false の間は WaitIdle が mutex に触れない。
std::atomic<bool>                     g_auditOn{false};
std::mutex                            g_auditMutex;
std::vector<CommandQueue::WaitIdleSite> g_auditSites;
}

void CommandQueue::BeginWaitIdleAudit()
{
    std::lock_guard<std::mutex> lk(g_auditMutex);
    g_auditSites.clear();
    g_auditOn.store(true, std::memory_order_release);
}

std::vector<CommandQueue::WaitIdleSite> CommandQueue::EndWaitIdleAudit()
{
    g_auditOn.store(false, std::memory_order_release);
    std::lock_guard<std::mutex> lk(g_auditMutex);
    std::vector<WaitIdleSite> out = std::move(g_auditSites);
    g_auditSites.clear();
    std::sort(out.begin(), out.end(), [](const WaitIdleSite& a, const WaitIdleSite& b) {
        if (a.count != b.count) return a.count > b.count;
        return a.totalMs > b.totalMs;
    });
    return out;
}

CommandQueue::~CommandQueue()
{
    if (m_uploadAttached) UploadRing::NoteDirectQueue(-1);
    if (m_fenceEvent)
    {
        CloseHandle(m_fenceEvent);
        m_fenceEvent = nullptr;
    }
}

void CommandQueue::Initialize(GraphicsDevice& device, D3D12_COMMAND_LIST_TYPE type)
{
    m_type = type;

    // --- Command Queue ---
    D3D12_COMMAND_QUEUE_DESC queueDesc{};
    queueDesc.Type     = type;
    queueDesc.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
    queueDesc.Flags    = D3D12_COMMAND_QUEUE_FLAG_NONE;
    queueDesc.NodeMask = 0;

    ThrowIfFailed(device.GetDevice()->CreateCommandQueue(
        &queueDesc, IID_PPV_ARGS(&m_queue)));

    // --- Fence ---
    ThrowIfFailed(device.GetDevice()->CreateFence(
        0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_fence)));

    // --- Fence Event ---
    m_fenceEvent = CreateEvent(nullptr, FALSE, FALSE, nullptr);
    DX_ASSERT(m_fenceEvent != nullptr, "Failed to create fence event");

    // W2-CF4: DIRECT キューが 1 本でもあるときだけ UploadRing の非同期アップロードを使う（実行の直前に待ちを積めるため）。
    if (type == D3D12_COMMAND_LIST_TYPE_DIRECT && !m_uploadAttached)
    {
        UploadRing::NoteDirectQueue(+1);
        m_uploadAttached = true;
    }

    Logger::Info("CommandQueue initialized (type: {})", static_cast<int>(type));
}

void CommandQueue::ExecuteCommandList(ID3D12GraphicsCommandList* cmdList)
{
    // W2-CF4: Copy キューの転送を、この実行より前に GPU 側で待つ。同じフレームで読み込んだテクスチャも、このキューの実行が始まる前に
    //   転送が済む（フレーム先頭の RQ-C16 の呼び出しと同じ関数。積み済みなら何もしない）。
    if (m_uploadAttached)
    {
        if (UploadRing* ur = UploadRing::Active()) ur->WaitPendingOnDirect(*this);
    }
    ID3D12CommandList* lists[] = { cmdList };
    m_queue->ExecuteCommandLists(1, lists);
}

u64 CommandQueue::Signal()
{
    ++m_fenceValue;
    ThrowIfFailed(m_queue->Signal(m_fence.Get(), m_fenceValue));
    return m_fenceValue;
}

void CommandQueue::WaitForValue(u64 value)
{
    if (m_fence->GetCompletedValue() < value)
    {
        ThrowIfFailed(m_fence->SetEventOnCompletion(value, m_fenceEvent));
        WaitForSingleObject(m_fenceEvent, INFINITE);
    }
}

void CommandQueue::GpuWait(ID3D12Fence* fence, u64 value)
{
    ThrowIfFailed(m_queue->Wait(fence, value));
}

u64 CommandQueue::WaitIdleCount() { return g_waitIdleCount.load(std::memory_order_relaxed); }

void CommandQueue::WaitIdle(std::source_location loc)
{
    g_waitIdleCount.fetch_add(1, std::memory_order_relaxed);
    if (!g_auditOn.load(std::memory_order_acquire))
    {
        u64 value = Signal();
        WaitForValue(value);
        return;
    }
    const auto t0 = std::chrono::steady_clock::now();
    u64 value = Signal();
    WaitForValue(value);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::lock_guard<std::mutex> lk(g_auditMutex);
    for (auto& s : g_auditSites)
    {
        if (s.line == loc.line() && std::strcmp(s.file, loc.file_name()) == 0)
        {
            ++s.count; s.totalMs += ms; if (ms > s.maxMs) s.maxMs = ms;
            return;
        }
    }
    WaitIdleSite s;
    s.file = loc.file_name(); s.function = loc.function_name(); s.line = loc.line();
    s.count = 1; s.totalMs = ms; s.maxMs = ms;
    g_auditSites.push_back(s);
}

} // namespace dx12e
