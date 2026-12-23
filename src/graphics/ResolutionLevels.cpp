#include "graphics/ResolutionLevels.h"

#include "core/Logger.h"
#include "graphics/DeferredRelease.h"
#include "graphics/DescriptorHeap.h"
#include "graphics/GraphicsDevice.h"
#include "graphics/RenderTarget.h"

#include <algorithm>

namespace dx12e
{
namespace
{
struct Activation
{
    const void*           owner = nullptr;
    ID3D12Resource*       res   = nullptr;
    D3D12_RESOURCE_STATES from  = D3D12_RESOURCE_STATE_COMMON;
    D3D12_RESOURCE_STATES to    = D3D12_RESOURCE_STATE_COMMON;
    D3D12_RESOURCE_FLAGS  flags = D3D12_RESOURCE_FLAG_NONE;
};

struct Global
{
    bool active  = false;
    bool warming = false;
    bool dead    = false;
    int  scope   = 0;
    u32  maxW = 0, maxH = 0, curW = 0, curH = 0;
    std::vector<Activation> pending;
    std::vector<reslevel::EndHook*> hooks;
    reslevel::Stats stats;
};
Global& G() { static Global g; return g; }

void DropPending(const void* owner)
{
    auto& p = G().pending;
    p.erase(std::remove_if(p.begin(), p.end(), [&](const Activation& a) { return a.owner == owner; }), p.end());
}

u32 ScaleUp(u64 v, u32 maxV, u32 curV)
{
    if (curV == 0 || maxV <= curV) return static_cast<u32>(v);
    return static_cast<u32>((v * maxV + curV - 1) / curV) + 2u;   // 端数（半分の大きさの切り上げ）の余裕
}
} // namespace

namespace reslevel
{
void Begin(u32 maxW, u32 maxH)
{
    Global& g = G();
    g.active = true;
    g.dead = false;
    g.maxW = maxW; g.maxH = maxH;
    g.curW = maxW; g.curH = maxH;
}
void End()
{
    Global& g = G();
    const bool was = g.active;
    g.active = false; g.warming = false;
    if (was && !g.dead)
        for (EndHook* h : g.hooks) h->fn();
}
EndHook::EndHook(std::function<void()> f) : fn(std::move(f)) { G().hooks.push_back(this); }
EndHook::~EndHook() { auto& v = G().hooks; v.erase(std::remove(v.begin(), v.end(), this), v.end()); }
void Shutdown() { G().active = false; G().warming = false; G().dead = true; G().pending.clear(); }
bool Active() { return G().active; }
void SetWarming(bool on) { G().warming = on; }
bool KeepHistory() { return G().active && !G().warming; }
void SetCurrent(u32 w, u32 h) { G().curW = w; G().curH = h; }

Scope::Scope() { ++G().scope; }
Scope::~Scope() { --G().scope; }
bool InScope() { return G().active && G().scope > 0; }

void Flush(ID3D12GraphicsCommandList* cmd)
{
    auto& p = G().pending;
    if (p.empty() || !cmd) return;

    std::vector<D3D12_RESOURCE_BARRIER> alias, toInit, toFinal;
    alias.reserve(p.size());
    auto transition = [](std::vector<D3D12_RESOURCE_BARRIER>& out, ID3D12Resource* r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b)
    {
        if (a == b) return;
        D3D12_RESOURCE_BARRIER t{};
        t.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        t.Transition.pResource   = r;
        t.Transition.StateBefore = a;
        t.Transition.StateAfter  = b;
        t.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        out.push_back(t);
    };
    // Discard できる状態（RT = RENDER_TARGET / 深度 = DEPTH_WRITE / UAV = UNORDERED_ACCESS）。どれでもないものは全面のコピーで初期化される。
    auto initState = [](const Activation& a)
    {
        if (a.flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET)    return D3D12_RESOURCE_STATE_RENDER_TARGET;
        if (a.flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)    return D3D12_RESOURCE_STATE_DEPTH_WRITE;
        if (a.flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) return D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        return a.to;
    };
    for (const Activation& a : p)
    {
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_ALIASING;
        b.Aliasing.pResourceBefore = nullptr;   // 同じヒープの別レベル（どれでも）
        b.Aliasing.pResourceAfter  = a.res;
        alias.push_back(b);
        transition(toInit, a.res, a.from, initState(a));
        transition(toFinal, a.res, initState(a), a.to);
    }
    cmd->ResourceBarrier(static_cast<UINT>(alias.size()), alias.data());
    if (!toInit.empty()) cmd->ResourceBarrier(static_cast<UINT>(toInit.size()), toInit.data());
    constexpr D3D12_RESOURCE_FLAGS kDiscardable = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET
        | D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    for (const Activation& a : p)
        if (a.flags & kDiscardable) cmd->DiscardResource(a.res, nullptr);
    if (!toFinal.empty()) cmd->ResourceBarrier(static_cast<UINT>(toFinal.size()), toFinal.data());
    p.clear();
}

bool SyncForWrite(ID3D12GraphicsCommandList* cmd, GraphicsDevice& device, RenderTarget& rt, u32 w, u32 h)
{
    if (!KeepHistory() || (rt.GetWidth() == w && rt.GetHeight() == h)) return false;
    if (!rt.ResizeDeferred(device, w, h)) return false;
    Flush(cmd);
    return true;
}

Stats GetStats() { return G().stats; }
} // namespace reslevel

LeveledTexture::Entry* LeveledTexture::Use(ID3D12Device* dev, const D3D12_RESOURCE_DESC& desc, const D3D12_CLEAR_VALUE* clear,
                                           D3D12_RESOURCE_STATES initial, D3D12_RESOURCE_STATES leaving,
                                           DescriptorHeap* srvHeap, u32 descCount, bool& created)
{
    created = false;
    Global& g = G();
    if (m_cur)
    {
        // まだ有効化を記録していない（描かずに次のレベルへ進んだ）なら、実際の状態は差し替える前のまま。
        m_cur->state = leaving;
        for (const Activation& a : g.pending)
            if (a.owner == this) m_cur->state = a.from;
    }

    const u32 w = static_cast<u32>(desc.Width), h = desc.Height;
    Entry* e = nullptr;
    for (auto& it : m_entries)
        if (it->w == w && it->h == h) { e = it.get(); break; }

    if (!e)
    {
        const D3D12_RESOURCE_ALLOCATION_INFO need = dev->GetResourceAllocationInfo(0, 1, &desc);
        if (!m_heap || need.SizeInBytes > m_heapSize)
        {
            Reset();   // 入らない（最大レベルが変わった等）= 作り直し
            D3D12_RESOURCE_DESC big = desc;
            big.Width  = ScaleUp(desc.Width, g.maxW, g.curW);
            big.Height = ScaleUp(desc.Height, g.maxH, g.curH);
            const D3D12_RESOURCE_ALLOCATION_INFO bigInfo = dev->GetResourceAllocationInfo(0, 1, &big);
            D3D12_HEAP_DESC hd{};
            hd.SizeInBytes     = (std::max)(need.SizeInBytes, bigInfo.SizeInBytes);
            hd.Properties.Type = D3D12_HEAP_TYPE_DEFAULT;
            hd.Alignment       = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
            // Resource Heap Tier 1 でも通るように種別を分ける
            hd.Flags = (desc.Flags & (D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL))
                     ? D3D12_HEAP_FLAG_ALLOW_ONLY_RT_DS_TEXTURES : D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES;
            if (FAILED(dev->CreateHeap(&hd, IID_PPV_ARGS(&m_heap)))) return nullptr;
            m_heapSize = hd.SizeInBytes;
            g.stats.heapBytes += m_heapSize;
            ++g.stats.heaps;
            // 画面サイズの RT は VRAM に残す優先度を上げる（AppAccess::SetResidencyHigh と同じ意図。置いたリソースには個別に設定できない）
            Microsoft::WRL::ComPtr<ID3D12Device1> dev1;
            if (SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&dev1))))
            {
                ID3D12Pageable* pg[] = { m_heap.Get() };
                const D3D12_RESIDENCY_PRIORITY pr[] = { D3D12_RESIDENCY_PRIORITY_HIGH };
                dev1->SetResidencyPriority(1, pg, pr);
            }
        }
        auto n = std::make_unique<Entry>();
        n->w = w; n->h = h;
        if (FAILED(dev->CreatePlacedResource(m_heap.Get(), 0, &desc, initial, clear, IID_PPV_ARGS(&n->res)))) return nullptr;
        n->state = initial;
        if (descCount > 0)
        {
            m_srvHeap = srvHeap;
            n->desc = srvHeap->AllocateBlock(descCount);
            if (n->desc == DescriptorHeap::kInvalidIndex) return nullptr;
            n->descCount = descCount;
        }
        e = n.get();
        m_entries.push_back(std::move(n));
        created = true;
        ++g.stats.textures;
        ++g.stats.created;
    }

    DropPending(this);
    Activation a;
    a.owner = this; a.res = e->res.Get(); a.from = e->state; a.to = initial; a.flags = desc.Flags;
    g.pending.push_back(a);
    e->state = initial;
    if (m_cur != e) ++g.stats.switches;
    m_cur = e;
    return e;
}

void LeveledTexture::Reset()
{
    if (!m_heap && m_entries.empty()) return;
    Global& g = G();
    DropPending(this);
    for (auto& e : m_entries)
    {
        if (e->desc != 0xFFFFFFFFu && m_srvHeap && !g.dead) m_srvHeap->FreeBlock(e->desc, e->descCount);
        if (e->res) DeferredRelease::Defer(std::move(e->res), nullptr);
        --g.stats.textures;
    }
    m_entries.clear();
    m_cur = nullptr;
    if (m_heap)
    {
        g.stats.heapBytes -= m_heapSize;
        --g.stats.heaps;
        DeferredRelease::DeferObject(m_heap);   // m_heap は空になる
    }
    m_heapSize = 0;
}

} // namespace dx12e
