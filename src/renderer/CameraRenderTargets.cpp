#include "renderer/CameraRenderTargets.h"

#include <array>

#include "core/Assert.h"
#include "core/Logger.h"
#include "graphics/DeferredRelease.h"
#include "graphics/FrameResources.h"
#include "graphics/GraphicsDevice.h"

namespace dx12e
{

namespace
{
constexpr u32 kFrameConstantsBytes = 1600;   // sizeof(FrameConstantsData)。Application.cpp の static_assert と同値
}

CameraRenderTargetPool::CameraRenderTargetPool() = default;
CameraRenderTargetPool::~CameraRenderTargetPool() = default;

void CameraRenderTargetPool::Initialize(GraphicsDevice& device, DescriptorHeap* srvHeap)
{
    m_device  = &device;
    m_srvHeap = srvHeap;
    // 1 本 = RTV 2（HDR / LDR）+ DSV 1。スロットは初回に 1 度だけ確保して使い回す。
    m_rtvHeap = std::make_unique<DescriptorHeap>();
    m_rtvHeap->Initialize(device, D3D12_DESCRIPTOR_HEAP_TYPE_RTV, camrt::kMaxTargets * 2, false);
    m_dsvHeap = std::make_unique<DescriptorHeap>();
    m_dsvHeap->Initialize(device, D3D12_DESCRIPTOR_HEAP_TYPE_DSV, camrt::kMaxTargets, false);
}

// 資源だけを遅延解放へ回す。進行中のフレームが読んでいるかもしれないので即時には壊さない（DeferredRelease はフェンス連動）。
// スロットの RTV / SRV / DSV を書き換えてよいのは fence.lastSignaled までのフレームが完了してから（retireFence）。
void CameraRenderTargetPool::RetireResources(Slot& s, const Fence& fence)
{
    if (s.hdr) { auto r = s.hdr->DetachResource(); DeferredRelease::DeferObject(r); }
    if (s.ldr) { auto r = s.ldr->DetachResource(); DeferredRelease::DeferObject(r); }
    DeferredRelease::DeferObject(s.depth);
    s.retireFence = fence.lastSignaled;
    s.width = s.height = 0;
    ++s.generation;
}

void CameraRenderTargetPool::DestroyResources(Slot& s, const Fence& fence)
{
    if (s.used) Logger::Info("CameraRenderTarget: '{}' を解放（スロット {}）", s.name, static_cast<int>(&s - m_slots));
    RetireResources(s, fence);
    s.used = false;
    s.name.clear();
    s.width = s.height = 0;
    s.enabled = false;
    s.counter = 0;
    s.renderedCount = 0;
    s.lastRenderedFrame = 0;
    ++s.generation;
}

void CameraRenderTargetPool::CreateResources(Slot& s, u32 w, u32 h)
{
    const float clear[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    auto* dev = m_device->GetDevice();

    if (!s.viewsReady)
    {
        s.hdr = std::make_unique<RenderTarget>();
        s.hdr->Initialize(*m_device, m_rtvHeap.get(), m_srvHeap, w, h, kHdrFormat, clear);
        // LDR 出力は「読む側が先」。最初の読み取りで状態違反にならないよう PIXEL_SHADER_RESOURCE で作る。
        s.ldr = std::make_unique<RenderTarget>();
        s.ldr->SetInitialState(D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        s.ldr->Initialize(*m_device, m_rtvHeap.get(), m_srvHeap, w, h, kLdrFormat, clear);
        s.dsv = m_dsvHeap->Allocate();
        s.frameCB = std::make_unique<ConstantBuffer>();
        s.frameCB->Initialize(*m_device, kFrameConstantsBytes, FrameResources::kFrameCount);
        s.viewsReady = true;
    }
    else
    {
        s.hdr->Resize(*m_device, w, h);   // RTV / SRV のスロットは再利用
        s.ldr->Resize(*m_device, w, h);
    }

    // 深度（D32_FLOAT。DEPTH_WRITE で置く＝RenderView の入口 / 出口の契約）
    D3D12_RESOURCE_DESC d{};
    d.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width            = w;
    d.Height           = h;
    d.DepthOrArraySize = 1;
    d.MipLevels        = 1;
    d.Format           = DXGI_FORMAT_D32_FLOAT;
    d.SampleDesc       = {1, 0};
    d.Flags            = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    D3D12_CLEAR_VALUE cv{};
    cv.Format       = DXGI_FORMAT_D32_FLOAT;
    cv.DepthStencil = {1.0f, 0};
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    s.depth.Reset();
    ThrowIfFailed(m_device->GetDevice()->CreateCommittedResource(
        &hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_DEPTH_WRITE, &cv, IID_PPV_ARGS(&s.depth)));
    D3D12_DEPTH_STENCIL_VIEW_DESC dv{};
    dv.Format        = DXGI_FORMAT_D32_FLOAT;
    dv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
    dev->CreateDepthStencilView(s.depth.Get(), &dv, s.dsv);

    s.width = w;
    s.height = h;
    ++s.generation;
}

bool CameraRenderTargetPool::Sync(const std::vector<camrt::Request>& requests, const Fence& fence)
{
    if (!m_device) return false;

    std::array<camrt::SlotState, camrt::kMaxTargets> cur{};
    for (u32 i = 0; i < camrt::kMaxTargets; ++i)
        cur[i] = { m_slots[i].used, m_slots[i].name, m_slots[i].width, m_slots[i].height };

    const camrt::Plan plan = camrt::MakePlan(cur, requests);
    if (plan.dropped != m_dropped)
    {
        if (plan.dropped > 0)
            Logger::Warn("CameraRenderTarget: 同時に使えるのは {} 本まで。{} 本ぶんのカメラは描かれません", camrt::kMaxTargets, plan.dropped);
        m_dropped = plan.dropped;
    }

    bool changed = false;
    // ★WaitIdle はしない（設計書 §4.4）。壊す資源は DeferredRelease へ、スロットのディスクリプタは「退役フェンスの完了後」にだけ
    //   書き換える。まだ完了していないスロットは今回は見送り（plan は状態から毎回作り直すので、次の Sync で同じ作業が出る）。
    //   材質の SRV は Version() が進んだときに張り直される（ApplicationPipeline）ので、Ready() でない間は Find が null＝黒のまま。

    for (u32 s : plan.toFree)
    {
        DestroyResources(m_slots[s], fence);
        changed = true;
    }
    for (u32 s : plan.toResize)
    {
        // 大きさ変更 = 「資源を捨てる」→（退役フェンス完了後に）「作る」の 2 段。大きさは該当する要求から取る。
        for (size_t i = 0; i < requests.size(); ++i)
            if (plan.slotOfRequest[i] == static_cast<int>(s))
            {
                Slot& sl = m_slots[s];
                const u32 w = camrt::ClampSize(requests[i].width), h = camrt::ClampSize(requests[i].height);
                if (sl.hdr && sl.hdr->HasResource())
                {
                    Logger::Info("CameraRenderTarget: '{}' を {}x{} へ", sl.name, w, h);
                    RetireResources(sl, fence);   // used / name は残す。width = 0 なので次の計画でも toResize に出る
                    changed = true;
                }
                if (sl.retireFence <= fence.completed)
                {
                    CreateResources(sl, w, h);
                    changed = true;
                }
                break;
            }
    }
    for (u32 s : plan.toCreate)
    {
        if (m_slots[s].retireFence > fence.completed) continue;   // 直前まで別の持ち主が使っていた。GPU が読み終わるまで待つ
        for (size_t i = 0; i < requests.size(); ++i)
            if (plan.slotOfRequest[i] == static_cast<int>(s))
            {
                const u32 w = camrt::ClampSize(requests[i].width), h = camrt::ClampSize(requests[i].height);
                CreateResources(m_slots[s], w, h);
                m_slots[s].used = true;
                m_slots[s].name = requests[i].name;
                m_slots[s].counter = 0;
                m_slots[s].renderedCount = 0;
                Logger::Info("CameraRenderTarget: '{}' を作成 {}x{}（スロット {}）", requests[i].name, w, h, s);
                changed = true;
                break;
            }
    }

    // 毎フレームの要求（有効 / 間引き / 描くカメラ）を反映する。
    for (size_t i = 0; i < requests.size(); ++i)
    {
        const int si = plan.slotOfRequest[i];
        if (si < 0) continue;
        Slot& s = m_slots[static_cast<size_t>(si)];
        s.enabled = requests[i].enabled;
        s.every   = camrt::ClampEvery(requests[i].every);
        s.owner   = requests[i].owner;
    }

    if (changed) ++m_version;
    return changed;
}

void CameraRenderTargetPool::ReleaseAll(const Fence& fence)
{
    bool any = false;
    for (auto& s : m_slots) if (s.used) any = true;
    if (!any) return;
    for (auto& s : m_slots)
        if (s.used) DestroyResources(s, fence);
    ++m_version;
}

void CameraRenderTargetPool::ReleaseSlot(u32 index, const Fence& fence)
{
    if (index >= camrt::kMaxTargets || !m_slots[index].used) return;
    DestroyResources(m_slots[index], fence);
    ++m_version;
}

CameraRenderTargetPool::Slot* CameraRenderTargetPool::Find(const std::string& name)
{
    for (auto& s : m_slots)
        if (s.used && s.name == name) return s.Ready() ? &s : nullptr;
    return nullptr;
}

int CameraRenderTargetPool::IndexOf(const std::string& name) const
{
    for (u32 i = 0; i < camrt::kMaxTargets; ++i)
        if (m_slots[i].used && m_slots[i].name == name) return static_cast<int>(i);
    return -1;
}

u32 CameraRenderTargetPool::UsedCount() const
{
    u32 n = 0;
    for (const auto& s : m_slots) if (s.used) ++n;
    return n;
}

} // namespace dx12e
