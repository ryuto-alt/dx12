#include "graphics/BarrierBatch.h"

#include <wrl/client.h>

#include <atomic>
#include <cstdlib>
#include <mutex>
#include <string>
#include <vector>

#include "graphics/DeviceCaps.h"

namespace dx12e
{
namespace
{
std::atomic<bool> g_forceLegacy{false};

// 起動引数 --force-legacy-barriers または環境変数 DX12_FORCE_LEGACY_BARRIERS=1。
// main.cpp は CF の所有外なので、初回にここで直接見る。
bool ForceLegacyFromProcess()
{
    static const bool v = []
    {
        const wchar_t* cl = ::GetCommandLineW();
        if (cl && std::wstring(cl).find(L"--force-legacy-barriers") != std::wstring::npos) return true;
        char buf[8] = {};
        size_t len = 0;
        return ::getenv_s(&len, buf, sizeof(buf), "DX12_FORCE_LEGACY_BARRIERS") == 0 && len > 0 && buf[0] == '1';
    }();
    return v;
}
std::atomic<u64>  g_calls[static_cast<size_t>(BarrierBatch::Owner::Count)];
std::atomic<u64>  g_barriers[static_cast<size_t>(BarrierBatch::Owner::Count)];

// list からデバイスごとに 1 回だけ caps を引いて覚える（QueryDeviceCaps は一時のコマンドリストを作るので毎回は呼ばない）。
const DeviceCaps& CapsForList(ID3D12GraphicsCommandList* list)
{
    static std::mutex mtx;
    static ID3D12Device*      cachedDev = nullptr;   // 比較だけに使う（参照は持たない。別デバイスが同じ番地に来たら誤判定するので LUID も見る）
    static LUID               cachedLuid{};
    static UINT               cachedFlags = 0;
    static DeviceCaps         cachedCaps;
    Microsoft::WRL::ComPtr<ID3D12Device> dev;
    static const DeviceCaps none{};
    if (!list || FAILED(list->GetDevice(IID_PPV_ARGS(&dev)))) return none;
    std::lock_guard<std::mutex> lk(mtx);
    const LUID luid = dev->GetAdapterLuid();
    const UINT flags = 0;
    if (cachedDev != dev.Get() || cachedLuid.LowPart != luid.LowPart || cachedLuid.HighPart != luid.HighPart || cachedFlags != flags)
    {
        cachedCaps  = QueryDeviceCaps(dev.Get());
        cachedDev   = dev.Get();
        cachedLuid  = luid;
        cachedFlags = flags;
    }
    return cachedCaps;
}

bool Has(u32 v, u32 bit) { return (v & bit) != 0; }
} // namespace

// ---------------------------------------------------------------------------
BarrierBatch::BarrierBatch(ID3D12GraphicsCommandList* list, const DeviceCaps& caps, bool forceLegacy, Owner owner)
    : m_list(list), m_owner(owner)
{
    if (!forceLegacy && !BarrierBatch::ForceLegacyGlobal() && list && caps.enhancedBarriers && caps.list7)
    {
        m_list7 = AsList7(list);
        m_enhanced = (m_list7 != nullptr);
    }
}

BarrierBatch::BarrierBatch(ID3D12GraphicsCommandList* list, Owner owner)
    : BarrierBatch(list, CapsForList(list), false, owner)
{
}

BarrierBatch::~BarrierBatch() { Flush(); }

void BarrierBatch::SetForceLegacyGlobal(bool on) { g_forceLegacy.store(on, std::memory_order_relaxed); }
bool BarrierBatch::ForceLegacyGlobal() { return g_forceLegacy.load(std::memory_order_relaxed) || ForceLegacyFromProcess(); }

BarrierBatch::Stats BarrierBatch::GetStats(Owner owner)
{
    const size_t i = static_cast<size_t>(owner);
    Stats s;
    if (i < static_cast<size_t>(Owner::Count))
    {
        s.calls = g_calls[i].load(std::memory_order_relaxed);
        s.barriers = g_barriers[i].load(std::memory_order_relaxed);
    }
    return s;
}

void BarrierBatch::ResetStats()
{
    for (size_t i = 0; i < static_cast<size_t>(Owner::Count); ++i) { g_calls[i] = 0; g_barriers[i] = 0; }
}

// ---------------------------------------------------------------------------
void BarrierBatch::Push(const Entry& e)
{
    if (m_count == kMax) Flush();
    m_e[m_count++] = e;
}

void BarrierBatch::Buffer(ID3D12Resource* res, D3D12_BARRIER_SYNC sb, D3D12_BARRIER_ACCESS ab, D3D12_BARRIER_SYNC sa, D3D12_BARRIER_ACCESS aa)
{
    if (!res) return;
    // 同じバッファの UAV バリアが溜まっていれば、この遷移が覆うので外す。
    for (u32 i = 0; i < m_count; ++i)
        if (m_e[i].kind == Kind::Uav && m_e[i].res == res)
        {
            m_e[i] = m_e[--m_count];
            break;
        }
    Entry e;
    e.kind = Kind::Buffer; e.res = res; e.sb = sb; e.ab = ab; e.sa = sa; e.aa = aa;
    Push(e);
}

void BarrierBatch::Texture(ID3D12Resource* res, D3D12_BARRIER_SUBRESOURCE_RANGE range, D3D12_BARRIER_LAYOUT lb, D3D12_BARRIER_LAYOUT la,
                           D3D12_BARRIER_SYNC sb, D3D12_BARRIER_ACCESS ab, D3D12_BARRIER_SYNC sa, D3D12_BARRIER_ACCESS aa)
{
    if (!res) return;
    Entry e;
    e.kind = Kind::Texture; e.res = res; e.range = range; e.lb = lb; e.la = la; e.sb = sb; e.ab = ab; e.sa = sa; e.aa = aa;
    Push(e);
}

void BarrierBatch::Uav(ID3D12Resource* res)
{
    for (u32 i = 0; i < m_count; ++i)
    {
        const Entry& x = m_e[i];
        if (!res) { if (x.kind == Kind::UavAll) return; }
        else if (x.res == res && (x.kind == Kind::Uav || x.kind == Kind::Buffer)) return;   // 重複 / 遷移が覆う
    }
    Entry e;
    e.kind = res ? Kind::Uav : Kind::UavAll;
    e.res = res;
    Push(e);
}

void BarrierBatch::LegacyTransition(ID3D12Resource* res, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
{
    if (!res || before == after) return;
    Entry e;
    e.kind = Kind::LegacyTex; e.res = res; e.stB = before; e.stA = after;
    Push(e);
}

void BarrierBatch::BufferState(ID3D12Resource* res, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
{
    if (!res) return;
    if (before == after)
    {
        if (before == D3D12_RESOURCE_STATE_UNORDERED_ACCESS) Uav(res);
        return;
    }
    D3D12_BARRIER_SYNC sb, sa;
    D3D12_BARRIER_ACCESS ab, aa;
    StateToSyncAccess(before, sb, ab);
    StateToSyncAccess(after, sa, aa);
    Buffer(res, sb, ab, sa, aa);
}

// ---------------------------------------------------------------------------
void BarrierBatch::Flush()
{
    if (m_count == 0 || !m_list) { m_count = 0; return; }
    if (m_enhanced) FlushEnhanced(); else FlushLegacy();
    m_count = 0;
}

void BarrierBatch::FlushEnhanced()
{
    D3D12_BUFFER_BARRIER  bufs[kMax];
    D3D12_TEXTURE_BARRIER texs[kMax];
    D3D12_GLOBAL_BARRIER  glob[kMax];
    D3D12_RESOURCE_BARRIER leg[kMax];
    u32 nb = 0, nt = 0, ng = 0, nl = 0;
    // ★バッファの遷移を global バリアへ畳むのは不可: デバッグレイヤーはバッファの access をバリアごとに追跡し、
    //   global では更新されない（畳むと「COPY_DEST のまま COPY_SOURCE に使った」とエラーになる。tests/barrier_batch_test.cpp で確認）。
    for (u32 i = 0; i < m_count; ++i)
    {
        const Entry& e = m_e[i];
        switch (e.kind)
        {
        case Kind::LegacyTex:
        {
            D3D12_RESOURCE_BARRIER x{};
            x.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            x.Transition.pResource = e.res; x.Transition.StateBefore = e.stB; x.Transition.StateAfter = e.stA;
            x.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            leg[nl++] = x;
            break;
        }
        case Kind::Buffer:
        {
            D3D12_BUFFER_BARRIER b{};
            b.SyncBefore = e.sb; b.SyncAfter = e.sa; b.AccessBefore = e.ab; b.AccessAfter = e.aa;
            b.pResource = e.res; b.Offset = 0; b.Size = UINT64_MAX;
            bufs[nb++] = b;
            break;
        }
        case Kind::Uav:
        {
            D3D12_BUFFER_BARRIER b{};
            b.SyncBefore = D3D12_BARRIER_SYNC_ALL_SHADING; b.SyncAfter = D3D12_BARRIER_SYNC_ALL_SHADING;
            b.AccessBefore = D3D12_BARRIER_ACCESS_UNORDERED_ACCESS; b.AccessAfter = D3D12_BARRIER_ACCESS_UNORDERED_ACCESS;
            b.pResource = e.res; b.Offset = 0; b.Size = UINT64_MAX;
            bufs[nb++] = b;
            break;
        }
        case Kind::UavAll:
        {
            D3D12_GLOBAL_BARRIER g{};
            // legacy の UAV バリア(nullptr) は ClearUnorderedAccessView の完了も覆うので、前側に CLEAR_UNORDERED_ACCESS_VIEW を含める。
            g.SyncBefore = D3D12_BARRIER_SYNC_ALL_SHADING | D3D12_BARRIER_SYNC_CLEAR_UNORDERED_ACCESS_VIEW; g.SyncAfter = D3D12_BARRIER_SYNC_ALL_SHADING;
            g.AccessBefore = D3D12_BARRIER_ACCESS_UNORDERED_ACCESS; g.AccessAfter = D3D12_BARRIER_ACCESS_UNORDERED_ACCESS;
            glob[ng++] = g;
            break;
        }
        case Kind::Texture:
        {
            D3D12_TEXTURE_BARRIER t{};
            t.SyncBefore = e.sb; t.SyncAfter = e.sa; t.AccessBefore = e.ab; t.AccessAfter = e.aa;
            t.LayoutBefore = e.lb; t.LayoutAfter = e.la; t.pResource = e.res; t.Subresources = e.range;
            t.Flags = D3D12_TEXTURE_BARRIER_FLAG_NONE;
            texs[nt++] = t;
            break;
        }
        }
    }
    D3D12_BARRIER_GROUP groups[3];
    u32 ngroups = 0;
    if (ng) { D3D12_BARRIER_GROUP g{}; g.Type = D3D12_BARRIER_TYPE_GLOBAL; g.NumBarriers = ng; g.pGlobalBarriers = glob; groups[ngroups++] = g; }
    if (nb) { D3D12_BARRIER_GROUP g{}; g.Type = D3D12_BARRIER_TYPE_BUFFER; g.NumBarriers = nb; g.pBufferBarriers = bufs; groups[ngroups++] = g; }
    if (nt) { D3D12_BARRIER_GROUP g{}; g.Type = D3D12_BARRIER_TYPE_TEXTURE; g.NumBarriers = nt; g.pTextureBarriers = texs; groups[ngroups++] = g; }
    const size_t o = static_cast<size_t>(m_owner);
    if (nl)
    {
        m_list->ResourceBarrier(nl, leg);
        g_calls[o].fetch_add(1, std::memory_order_relaxed);
        g_barriers[o].fetch_add(nl, std::memory_order_relaxed);
    }
    if (ngroups == 0) return;
    m_list7->Barrier(ngroups, groups);
    g_calls[o].fetch_add(1, std::memory_order_relaxed);
    g_barriers[o].fetch_add(ng + nb + nt, std::memory_order_relaxed);
}

void BarrierBatch::FlushLegacy()
{
    std::vector<D3D12_RESOURCE_BARRIER> out;
    out.reserve(m_count);
    auto transition = [&](ID3D12Resource* r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b, UINT sub)
    {
        D3D12_RESOURCE_BARRIER x{};
        x.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        x.Transition.pResource = r; x.Transition.StateBefore = a; x.Transition.StateAfter = b; x.Transition.Subresource = sub;
        out.push_back(x);
    };
    auto uav = [&](ID3D12Resource* r)
    {
        D3D12_RESOURCE_BARRIER x{};
        x.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        x.UAV.pResource = r;
        out.push_back(x);
    };
    for (u32 i = 0; i < m_count; ++i)
    {
        const Entry& e = m_e[i];
        switch (e.kind)
        {
        case Kind::LegacyTex: transition(e.res, e.stB, e.stA, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES); break;
        case Kind::Buffer:
        {
            const D3D12_RESOURCE_STATES a = AccessToState(e.ab, e.sb), b = AccessToState(e.aa, e.sa);
            if (a != b) transition(e.res, a, b, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES);
            else if (Has(static_cast<u32>(e.aa), static_cast<u32>(D3D12_BARRIER_ACCESS_UNORDERED_ACCESS))) uav(e.res);
            break;
        }
        case Kind::Uav: uav(e.res); break;
        case Kind::UavAll: uav(nullptr); break;
        case Kind::Texture:
        {
            const D3D12_RESOURCE_STATES a = LayoutToState(e.lb, e.ab, e.sb), b = LayoutToState(e.la, e.aa, e.sa);
            if (a == b) { if (b == D3D12_RESOURCE_STATE_UNORDERED_ACCESS) uav(e.res); break; }
            const D3D12_RESOURCE_DESC d = e.res->GetDesc();
            const UINT mips = d.MipLevels ? d.MipLevels : 1u;
            const UINT arr = d.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D ? 1u : (d.DepthOrArraySize ? d.DepthOrArraySize : 1u);
            if (e.range.IndexOrFirstMipLevel == 0xFFFFFFFFu) { transition(e.res, a, b, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES); break; }
            const UINT nm = e.range.NumMipLevels ? e.range.NumMipLevels : 1u;
            const UINT na = e.range.NumArraySlices ? e.range.NumArraySlices : 1u;
            const UINT np = e.range.NumPlanes ? e.range.NumPlanes : 1u;
            for (UINT p = 0; p < np; ++p)
                for (UINT s = 0; s < na; ++s)
                    for (UINT m = 0; m < nm; ++m)
                        transition(e.res, a, b, (e.range.IndexOrFirstMipLevel + m) + (e.range.FirstArraySlice + s) * mips + (e.range.FirstPlane + p) * mips * arr);
            break;
        }
        }
    }
    if (out.empty()) return;
    m_list->ResourceBarrier(static_cast<UINT>(out.size()), out.data());
    const size_t o = static_cast<size_t>(m_owner);
    g_calls[o].fetch_add(1, std::memory_order_relaxed);
    g_barriers[o].fetch_add(out.size(), std::memory_order_relaxed);
}

// ---------------------------------------------------------------------------
// 写像
// ---------------------------------------------------------------------------
void BarrierBatch::StateToSyncAccess(D3D12_RESOURCE_STATES s, D3D12_BARRIER_SYNC& sync, D3D12_BARRIER_ACCESS& access)
{
    if (s == D3D12_RESOURCE_STATE_COMMON) { sync = D3D12_BARRIER_SYNC_ALL; access = D3D12_BARRIER_ACCESS_COMMON; return; }
    u32 sy = 0, ac = 0;
    const u32 st = static_cast<u32>(s);
    if (st & D3D12_RESOURCE_STATE_UNORDERED_ACCESS)        { sy |= D3D12_BARRIER_SYNC_ALL_SHADING; ac |= D3D12_BARRIER_ACCESS_UNORDERED_ACCESS; }
    if (st & D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER) { sy |= D3D12_BARRIER_SYNC_ALL_SHADING | D3D12_BARRIER_SYNC_VERTEX_SHADING; ac |= D3D12_BARRIER_ACCESS_VERTEX_BUFFER | D3D12_BARRIER_ACCESS_CONSTANT_BUFFER; }
    if (st & D3D12_RESOURCE_STATE_INDEX_BUFFER)            { sy |= D3D12_BARRIER_SYNC_INDEX_INPUT; ac |= D3D12_BARRIER_ACCESS_INDEX_BUFFER; }
    if (st & D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT)       { sy |= D3D12_BARRIER_SYNC_EXECUTE_INDIRECT; ac |= D3D12_BARRIER_ACCESS_INDIRECT_ARGUMENT; }
    if (st & D3D12_RESOURCE_STATE_COPY_DEST)               { sy |= D3D12_BARRIER_SYNC_COPY; ac |= D3D12_BARRIER_ACCESS_COPY_DEST; }
    if (st & D3D12_RESOURCE_STATE_COPY_SOURCE)             { sy |= D3D12_BARRIER_SYNC_COPY; ac |= D3D12_BARRIER_ACCESS_COPY_SOURCE; }
    const bool px = (st & D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE) != 0, npx = (st & D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) != 0;
    if (px || npx)
    {
        sy |= (px && npx) ? D3D12_BARRIER_SYNC_ALL_SHADING : (px ? D3D12_BARRIER_SYNC_PIXEL_SHADING : D3D12_BARRIER_SYNC_NON_PIXEL_SHADING);
        ac |= D3D12_BARRIER_ACCESS_SHADER_RESOURCE;
    }
    if (sy == 0) { sync = D3D12_BARRIER_SYNC_ALL; access = D3D12_BARRIER_ACCESS_COMMON; return; }
    sync = static_cast<D3D12_BARRIER_SYNC>(sy);
    access = static_cast<D3D12_BARRIER_ACCESS>(ac);
}

D3D12_RESOURCE_STATES BarrierBatch::AccessToState(D3D12_BARRIER_ACCESS access, D3D12_BARRIER_SYNC sync)
{
    const u32 a = static_cast<u32>(access), sy = static_cast<u32>(sync);
    if (a == static_cast<u32>(D3D12_BARRIER_ACCESS_COMMON) || a == static_cast<u32>(D3D12_BARRIER_ACCESS_NO_ACCESS)) return D3D12_RESOURCE_STATE_COMMON;
    if (a & D3D12_BARRIER_ACCESS_UNORDERED_ACCESS) return D3D12_RESOURCE_STATE_UNORDERED_ACCESS;   // 書き込み状態は他と組めない
    if (a & D3D12_BARRIER_ACCESS_COPY_DEST) return D3D12_RESOURCE_STATE_COPY_DEST;
    if (a & D3D12_BARRIER_ACCESS_RENDER_TARGET) return D3D12_RESOURCE_STATE_RENDER_TARGET;
    if (a & D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE) return D3D12_RESOURCE_STATE_DEPTH_WRITE;
    if (a & D3D12_BARRIER_ACCESS_STREAM_OUTPUT) return D3D12_RESOURCE_STATE_STREAM_OUT;
    u32 s = 0;
    if (a & (D3D12_BARRIER_ACCESS_VERTEX_BUFFER | D3D12_BARRIER_ACCESS_CONSTANT_BUFFER)) s |= D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER;
    if (a & D3D12_BARRIER_ACCESS_INDEX_BUFFER) s |= D3D12_RESOURCE_STATE_INDEX_BUFFER;
    if (a & D3D12_BARRIER_ACCESS_INDIRECT_ARGUMENT) s |= D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;
    if (a & D3D12_BARRIER_ACCESS_COPY_SOURCE) s |= D3D12_RESOURCE_STATE_COPY_SOURCE;
    if (a & D3D12_BARRIER_ACCESS_DEPTH_STENCIL_READ) s |= D3D12_RESOURCE_STATE_DEPTH_READ;
    if (a & D3D12_BARRIER_ACCESS_SHADER_RESOURCE)
    {
        const u32 pixelBits = D3D12_BARRIER_SYNC_PIXEL_SHADING | D3D12_BARRIER_SYNC_ALL_SHADING | D3D12_BARRIER_SYNC_DRAW | D3D12_BARRIER_SYNC_ALL;
        s |= D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        if (sy & pixelBits) s |= D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    }
    return static_cast<D3D12_RESOURCE_STATES>(s);
}

D3D12_RESOURCE_STATES BarrierBatch::LayoutToState(D3D12_BARRIER_LAYOUT layout, D3D12_BARRIER_ACCESS access, D3D12_BARRIER_SYNC sync)
{
    switch (layout)
    {
    case D3D12_BARRIER_LAYOUT_COMMON:
    case D3D12_BARRIER_LAYOUT_UNDEFINED:         return D3D12_RESOURCE_STATE_COMMON;
    case D3D12_BARRIER_LAYOUT_RENDER_TARGET:     return D3D12_RESOURCE_STATE_RENDER_TARGET;
    case D3D12_BARRIER_LAYOUT_UNORDERED_ACCESS:  return D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    case D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_WRITE: return D3D12_RESOURCE_STATE_DEPTH_WRITE;
    case D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_READ:  return D3D12_RESOURCE_STATE_DEPTH_READ;
    case D3D12_BARRIER_LAYOUT_SHADER_RESOURCE:
    case D3D12_BARRIER_LAYOUT_GENERIC_READ:
        return AccessToState(access == D3D12_BARRIER_ACCESS_COMMON ? D3D12_BARRIER_ACCESS_SHADER_RESOURCE : access, sync);
    case D3D12_BARRIER_LAYOUT_COPY_SOURCE:       return D3D12_RESOURCE_STATE_COPY_SOURCE;
    case D3D12_BARRIER_LAYOUT_COPY_DEST:         return D3D12_RESOURCE_STATE_COPY_DEST;
    case D3D12_BARRIER_LAYOUT_RESOLVE_SOURCE:    return D3D12_RESOURCE_STATE_RESOLVE_SOURCE;
    case D3D12_BARRIER_LAYOUT_RESOLVE_DEST:      return D3D12_RESOURCE_STATE_RESOLVE_DEST;
    default:                                     return D3D12_RESOURCE_STATE_COMMON;
    }
}

} // namespace dx12e
