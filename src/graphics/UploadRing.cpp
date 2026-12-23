#include "graphics/UploadRing.h"

#include "core/Assert.h"
#include "core/Logger.h"
#include "graphics/GraphicsDevice.h"
#include "graphics/VramBudget.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

using Microsoft::WRL::ComPtr;

namespace dx12e
{

// ===========================================================================
// RingAllocator
// ===========================================================================
bool RingAllocator::Allocate(u64 size, u64 align, u64& offset)
{
    if (size == 0 || size > m_capacity) return false;
    if (align == 0) align = 1;
    const u64 a = (m_head + align - 1) / align * align;
    u64 off = 0, need = 0, newHead = 0;
    if (a + size <= m_capacity)
    {
        off = a;
        need = (a - m_head) + size;
        newHead = a + size;
    }
    else
    {
        // 末尾に収まらない: 残りを捨てて先頭へ巻き戻す（捨てた分も区画に数える＝その区画が返るまで使えない）。
        off = 0;
        need = (m_capacity - m_head) + size;
        newHead = size;
    }
    if (m_used + need > m_capacity) return false;

    if (!HasOpen()) m_segs.push_back(Seg{});
    m_segs.back().bytes += need;
    m_used += need;
    m_head = newHead;
    offset = off;
    return true;
}

void RingAllocator::Seal(u64 fence)
{
    if (!HasOpen()) return;
    m_segs.back().fence = fence;
}

void RingAllocator::Reclaim(u64 completed)
{
    // 先頭から、完了した（fence != 0 && fence <= completed）区画だけを返す。開いた区画・未完了の区画で止まる＝それより後ろは返さない。
    while (!m_segs.empty())
    {
        const Seg& s = m_segs.front();
        if (s.fence == 0 || s.fence > completed) break;
        m_used -= s.bytes;
        m_segs.pop_front();
    }
    if (m_segs.empty())
    {
        m_used = 0;
        m_head = 0;   // 空なら先頭へ戻す（無駄な巻き戻しを避ける）
    }
}

// ===========================================================================
// 共有状態
// ===========================================================================
namespace
{
std::unique_ptr<UploadRing> s_active;
std::atomic<UploadRing*> s_activePtr{nullptr};
std::atomic<int>         s_directQueues{0};
thread_local UploadContext* t_context = nullptr;

bool EnvOff(const char* name)
{
    char buf[8]{};
    size_t len = 0;
    return ::getenv_s(&len, buf, sizeof(buf), name) == 0 && len > 0 && buf[0] == '0';
}
} // namespace

// UploadRing のコンストラクタは private なので、生成と削除は静的関数の中で行う。
UploadRing* UploadRing::Create(GraphicsDevice& device)
{
    Destroy(nullptr);
    std::unique_ptr<UploadRing> r(new UploadRing());
    if (!r->Init(device)) return nullptr;
    UploadRing* raw = r.get();
    s_active = std::move(r);
    s_activePtr.store(raw, std::memory_order_release);
    return raw;
}

void UploadRing::Destroy(ID3D12Device* device)
{
    UploadRing* cur = s_activePtr.load(std::memory_order_acquire);
    if (!cur) return;
    if (device && cur->m_device.Get() != device) return;
    s_activePtr.store(nullptr, std::memory_order_release);
    s_active.reset();   // ~UploadRing
}

UploadRing* UploadRing::Active() { return s_activePtr.load(std::memory_order_acquire); }

void UploadRing::NoteDirectQueue(int delta) { s_directQueues.fetch_add(delta, std::memory_order_relaxed); }

bool UploadRing::Init(GraphicsDevice& device)
{
    m_device = device.GetDevice();
    m_asyncDisabled = EnvOff("DX12E_ASYNC_UPLOAD");
    m_gpuUploadSupported = !EnvOff("DX12E_GPU_UPLOAD_HEAP") && device.GetAllocator() &&
                           device.GetAllocator()->IsGPUUploadHeapSupported() != FALSE;
    try
    {
        m_copyQueue.Initialize(device, D3D12_COMMAND_LIST_TYPE_COPY);
        ThrowIfFailed(m_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_directFence)));
    }
    catch (...)
    {
        Logger::Warn("UploadRing: Copy キューを作れないので非同期アップロードは使いません");
        m_asyncDisabled = true;
    }
    Logger::Info("UploadRing: asyncDisabled={} gpuUploadHeap={}", m_asyncDisabled, m_gpuUploadSupported);
    return true;
}

UploadRing::~UploadRing()
{
    std::lock_guard<std::mutex> lk(m_mutex);
    if (m_asyncDisabled && !m_copyQueue.GetQueue()) return;
    // 出したバッチの完了と、Direct の遷移のリストの完了を待ってから資源を手放す（上限付き。デバイス喪失で固まらない）。
    FlushLocked();
    if (m_copyQueue.GetQueue())
    {
        const u64 last = m_copyQueue.GetLastSignaledValue();
        const ULONGLONG t0 = ::GetTickCount64();
        while (m_copyQueue.GetCompletedValue() < last && ::GetTickCount64() - t0 < 2000) ::Sleep(1);
    }
    if (m_directFence)
    {
        const ULONGLONG t0 = ::GetTickCount64();
        while (m_directFence->GetCompletedValue() < m_directValue && ::GetTickCount64() - t0 < 2000) ::Sleep(1);
    }
    if (m_ring && m_ringMapped) m_ring->Unmap(0, nullptr);
}

bool UploadRing::AsyncEnabled() const
{
    return !m_asyncDisabled && s_directQueues.load(std::memory_order_relaxed) > 0;
}

bool UploadRing::EnsureRing()
{
    if (m_ring) return true;
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = kRingBytes;
    rd.Height = 1;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(m_device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                 IID_PPV_ARGS(&m_ring))))
        return false;
    D3D12_RANGE none{0, 0};
    void* mapped = nullptr;
    if (FAILED(m_ring->Map(0, &none, &mapped)))
    {
        m_ring.Reset();
        return false;
    }
    m_ringMapped = static_cast<u8*>(mapped);
    Logger::Info("UploadRing: リング {} MB を確保（UPLOAD ヒープ。CPU の書き込み専用）", kRingBytes >> 20);
    return true;
}

void UploadRing::ReclaimLocked()
{
    const u64 completed = m_copyQueue.GetCompletedValue();
    m_alloc.Reclaim(completed);
    m_dedicated.erase(std::remove_if(m_dedicated.begin(), m_dedicated.end(),
                                     [&](const Dedicated& d) { return d.fence != 0 && d.fence <= completed; }),
                      m_dedicated.end());
    m_buffers.erase(std::remove_if(m_buffers.begin(), m_buffers.end(),
                                   [&](const PendingBarrier& b) { return b.fence != 0 && b.fence <= completed; }),
                    m_buffers.end());
}

bool UploadRing::BeginBatchLocked()
{
    if (m_open) return true;
    const u64 completed = m_copyQueue.GetCompletedValue();
    CopyList* use = nullptr;
    for (auto& c : m_copyLists)
        if (c->fence <= completed) { use = c.get(); break; }   // GPU が読み終えたアロケータだけ使い回す
    if (!use)
    {
        auto c = std::make_unique<CopyList>();
        if (FAILED(m_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COPY, IID_PPV_ARGS(&c->alloc)))) return false;
        if (FAILED(m_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COPY, c->alloc.Get(), nullptr, IID_PPV_ARGS(&c->list))))
            return false;
        c->list->Close();
        use = c.get();
        m_copyLists.push_back(std::move(c));
    }
    if (FAILED(use->alloc->Reset())) return false;
    if (FAILED(use->list->Reset(use->alloc.Get(), nullptr))) return false;
    m_open = use;
    m_openBytes = 0;
    return true;
}

u64 UploadRing::FlushLocked()
{
    if (!m_open) return 0;
    CopyList* c = m_open;
    m_open = nullptr;
    m_openBytes = 0;
    ThrowIfFailed(c->list->Close());
    m_copyQueue.ExecuteCommandList(c->list.Get());
    const u64 v = m_copyQueue.Signal();
    c->fence = v;
    m_alloc.Seal(v);
    for (auto& d : m_dedicated) if (d.fence == 0) d.fence = v;
    for (auto& b : m_barriers) if (b.fence == 0) b.fence = v;
    for (auto& b : m_buffers) if (b.fence == 0) b.fence = v;
    m_lastSubmitted.store(v, std::memory_order_release);
    m_openHasData.store(false, std::memory_order_release);
    ++m_stats.copySubmits;
    return v;
}

u64 UploadRing::FreeBytes()
{
    std::lock_guard<std::mutex> lk(m_mutex);
    if (m_ring) ReclaimLocked();   // 返却を見直してから数える（リング未作成なら全部空き）
    const u64 used = m_alloc.Used();
    return used >= kRingBytes ? 0 : kRingBytes - used;
}

u64 UploadRing::Flush()
{
    std::lock_guard<std::mutex> lk(m_mutex);
    return FlushLocked();
}

bool UploadRing::StageLocked(u64 total, u64 align, ID3D12Resource*& src, u8*& cpu, u64& base)
{
    // 配置: リング。空きが無ければ出して返却を見直し、それでも無ければ専用の staging。
    ReclaimLocked();
    u64 ringOff = 0;
    bool inRing = false;
    if (total <= kRingBytes)
    {
        inRing = m_alloc.Allocate(total, align, ringOff);
        if (!inRing)
        {
            FlushLocked();
            ReclaimLocked();
            inRing = m_alloc.Allocate(total, align, ringOff);
        }
    }
    if (inRing)
    {
        src = m_ring.Get();
        cpu = m_ringMapped;
        base = ringOff;
    }
    else
    {
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_UPLOAD;
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = total;
        rd.Height = 1;
        rd.DepthOrArraySize = 1;
        rd.MipLevels = 1;
        rd.SampleDesc.Count = 1;
        rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        Dedicated d;
        if (FAILED(m_device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                     IID_PPV_ARGS(&d.res))))
            return false;
        D3D12_RANGE none{0, 0};
        void* mapped = nullptr;
        if (FAILED(d.res->Map(0, &none, &mapped))) return false;
        src = d.res.Get();
        cpu = static_cast<u8*>(mapped);
        m_dedicated.push_back(std::move(d));
        ++m_stats.dedicatedStaging;
    }
    return true;
}

bool UploadRing::UploadBuffer(ID3D12Resource* dst, const void* data, u64 bytes)
{
    if (!dst || !data || bytes == 0 || m_asyncDisabled) return false;
    std::lock_guard<std::mutex> lk(m_mutex);
    if (!EnsureRing()) return false;
    ID3D12Resource* src = nullptr;
    u8* cpu = nullptr;
    u64 base = 0;
    if (!StageLocked(bytes, 16, src, cpu, base) || !BeginBatchLocked()) return false;
    std::memcpy(cpu + base, data, static_cast<size_t>(bytes));
    m_open->list->CopyBufferRegion(dst, 0, src, base, bytes);
    PendingBarrier pb;
    pb.res = dst;
    m_buffers.push_back(std::move(pb));
    m_openHasData.store(true, std::memory_order_release);
    m_openBytes += bytes;
    ++m_stats.asyncBuffers;
    m_stats.asyncBytes += bytes;
    m_stats.ringPeakBytes = std::max<u64>(m_stats.ringPeakBytes, m_alloc.Used());
    if (m_openBytes >= kFlushBytes) FlushLocked();
    return true;
}

bool UploadRing::UploadTexture(ID3D12Resource* dst, const D3D12_RESOURCE_DESC& desc, const D3D12_SUBRESOURCE_DATA* subs,
                               u32 count)
{
    if (!dst || !subs || count == 0 || m_asyncDisabled) return false;
    std::lock_guard<std::mutex> lk(m_mutex);
    if (!EnsureRing()) return false;

    std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> fps(count);
    std::vector<UINT> rows(count);
    std::vector<UINT64> rowSize(count);
    UINT64 total = 0;
    m_device->GetCopyableFootprints(&desc, 0, count, 0, fps.data(), rows.data(), rowSize.data(), &total);
    if (total == 0) return false;

    ID3D12Resource* srcRes = nullptr;
    u8* cpu = nullptr;
    u64 base = 0;
    if (!StageLocked(total, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT, srcRes, cpu, base)) return false;
    if (!BeginBatchLocked()) return false;   // ここへ来るのは Copy リストを作れないとき（まれ）。割り当て済みの区画は次の Seal で返る

    // 行コピー（Texture::Initialize の同期の経路と同じ）
    u8* dstBase = cpu + base;
    for (u32 sub = 0; sub < count; ++sub)
    {
        const auto& fp = fps[sub];
        const UINT slices = fp.Footprint.Depth;
        for (UINT slice = 0; slice < slices; ++slice)
        {
            u8* dstSlice = dstBase + fp.Offset + static_cast<size_t>(slice) * fp.Footprint.RowPitch * rows[sub];
            const u8* srcSlice = static_cast<const u8*>(subs[sub].pData) + static_cast<size_t>(slice) * subs[sub].SlicePitch;
            for (UINT row = 0; row < rows[sub]; ++row)
                std::memcpy(dstSlice + static_cast<size_t>(row) * fp.Footprint.RowPitch,
                            srcSlice + static_cast<size_t>(row) * subs[sub].RowPitch, static_cast<size_t>(rowSize[sub]));
        }
    }

    ID3D12GraphicsCommandList* cl = m_open->list.Get();
    for (u32 sub = 0; sub < count; ++sub)
    {
        D3D12_TEXTURE_COPY_LOCATION dl{};
        dl.pResource = dst;
        dl.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dl.SubresourceIndex = sub;
        D3D12_TEXTURE_COPY_LOCATION sl{};
        sl.pResource = srcRes;
        sl.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        sl.PlacedFootprint = fps[sub];
        sl.PlacedFootprint.Offset += base;
        cl->CopyTextureRegion(&dl, 0, 0, 0, &sl, nullptr);
    }
    // Copy キュー側は COPY_DEST → COMMON まで（Copy キューで使える遷移）。PIXEL_SHADER_RESOURCE への遷移は Direct 側（BarrierBatchLocked）。
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = dst;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
    cl->ResourceBarrier(1, &b);

    PendingBarrier pb;
    pb.res = dst;
    m_barriers.push_back(std::move(pb));
    m_openHasData.store(true, std::memory_order_release);
    m_openBytes += total;
    ++m_stats.asyncTextures;
    m_stats.asyncBytes += total;
    m_stats.ringPeakBytes = std::max<u64>(m_stats.ringPeakBytes, m_alloc.Used());

    if (m_openBytes >= kFlushBytes) FlushLocked();   // 大量の読み込みは GPU を待たせず、途中から Copy を走らせる
    return true;
}

void UploadRing::BarrierBatchLocked(CommandQueue& direct)
{
    // 出し済み（fence != 0）の転送の遷移を Direct で積む（Wait の直後）。未出（fence == 0）は次回へ残す。
    std::vector<D3D12_RESOURCE_BARRIER> bs;
    std::vector<PendingBarrier> rest;
    for (auto& p : m_barriers)
    {
        if (p.fence == 0) { rest.push_back(std::move(p)); continue; }
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = p.res.Get();
        b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        b.Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
        b.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        bs.push_back(b);
    }
    if (bs.empty()) { m_barriers = std::move(rest); return; }

    const u64 completed = m_directFence ? m_directFence->GetCompletedValue() : 0;
    DirectList* use = nullptr;
    for (auto& d : m_directLists)
        if (d->done <= completed) { use = d.get(); break; }
    if (!use)
    {
        auto d = std::make_unique<DirectList>();
        if (FAILED(m_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&d->alloc)))) return;
        if (FAILED(m_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, d->alloc.Get(), nullptr, IID_PPV_ARGS(&d->list))))
            return;
        d->list->Close();
        use = d.get();
        m_directLists.push_back(std::move(d));
    }
    if (FAILED(use->alloc->Reset()) || FAILED(use->list->Reset(use->alloc.Get(), nullptr))) return;
    use->list->ResourceBarrier(static_cast<UINT>(bs.size()), bs.data());
    use->list->Close();
    ID3D12CommandList* lists[] = {use->list.Get()};
    direct.GetQueue()->ExecuteCommandLists(1, lists);   // 生のキューへ（CommandQueue::ExecuteCommandList は再帰になる）
    ++m_directValue;
    direct.GetQueue()->Signal(m_directFence.Get(), m_directValue);
    use->done = m_directValue;
    m_barriers = std::move(rest);
    ++m_stats.barrierBatches;
}

void UploadRing::WaitPendingOnDirect(CommandQueue& direct)
{
    // 速い経路: 未出のバッチも無く、出し済みの値をこのキューが待ち済みなら何もしない（毎回の Execute から呼ばれる）。
    if (!m_openHasData.load(std::memory_order_acquire) &&
        m_lastSubmitted.load(std::memory_order_acquire) <= direct.UploadWaitedValue())
        return;
    std::lock_guard<std::mutex> lk(m_mutex);
    FlushLocked();
    const u64 v = m_lastSubmitted.load(std::memory_order_acquire);
    if (v <= direct.UploadWaitedValue()) return;
    direct.GpuWait(m_copyQueue.GetFence(), v);   // GPU 側の待ち。CPU は待たない
    direct.SetUploadWaitedValue(v);
    ++m_stats.directWaits;
    BarrierBatchLocked(direct);
}

void UploadRing::WaitPendingOnQueue(ID3D12CommandQueue* queue)
{
    if (!queue) return;
    std::lock_guard<std::mutex> lk(m_mutex);
    FlushLocked();
    const u64 v = m_lastSubmitted.load(std::memory_order_acquire);
    if (v) queue->Wait(m_copyQueue.GetFence(), v);
}

void UploadRing::WaitCpu(u64 fenceValue)
{
    if (fenceValue == 0) return;
    std::lock_guard<std::mutex> lk(m_mutex);
    m_copyQueue.WaitForValue(fenceValue);
}

UploadRingStats UploadRing::Stats() const
{
    std::lock_guard<std::mutex> lk(m_mutex);
    UploadRingStats s = m_stats;
    s.ringUsedBytes = m_alloc.Used();
    s.lastSubmitted = m_lastSubmitted.load();
    s.completed = m_copyQueue.GetQueue() ? m_copyQueue.GetCompletedValue() : 0;
    s.gpuUploadHeapBytes = m_gpuUploadBytes.load();
    return s;
}

bool UploadRing::ReserveGpuUpload(u64 bytes)
{
    UploadRing* r = Active();
    if (!r || !r->m_gpuUploadSupported || bytes == 0) return false;
    u64 cur = r->m_gpuUploadBytes.load(std::memory_order_relaxed);
    for (;;)
    {
        if (cur + bytes > kGpuUploadBudget) return false;
        if (r->m_gpuUploadBytes.compare_exchange_weak(cur, cur + bytes, std::memory_order_relaxed)) break;
    }
    if (auto* vb = VramBudget::Active()) vb->AddGpuUploadHeapBytes(static_cast<i64>(bytes));
    return true;
}

void UploadRing::ReleaseGpuUpload(u64 bytes)
{
    UploadRing* r = Active();
    if (!r || bytes == 0) return;
    u64 cur = r->m_gpuUploadBytes.load(std::memory_order_relaxed);
    for (;;)
    {
        const u64 next = cur > bytes ? cur - bytes : 0;
        if (r->m_gpuUploadBytes.compare_exchange_weak(cur, next, std::memory_order_relaxed)) break;
    }
    if (auto* vb = VramBudget::Active()) vb->AddGpuUploadHeapBytes(-static_cast<i64>(bytes));
}

// AppAccess::WaitUploadPendingOnDirect（RQ-C16）の窓口。Active() が無ければ何もしない。
void UploadRingWaitPendingOnDirect(CommandQueue& direct)
{
    if (UploadRing* ur = UploadRing::Active()) ur->WaitPendingOnDirect(direct);
}

// ===========================================================================
// UploadContext
// ===========================================================================
UploadContext::UploadContext()
{
    m_prev = t_context;
    UploadRing* r = UploadRing::Active();
    m_ring = (r && r->AsyncEnabled()) ? r : nullptr;
    t_context = this;
}

UploadContext::~UploadContext() { t_context = m_prev; }

UploadRing* UploadContext::Ring() { return t_context ? t_context->m_ring : nullptr; }

} // namespace dx12e
