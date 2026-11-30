#include "renderer/CsmStaticCache.h"

#include "core/Logger.h"
#include "graphics/DescriptorHeap.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace dx12e
{
using namespace csmcache;

namespace
{
constexpr size_t kCount = static_cast<size_t>(Invalidate::Count);
constexpr size_t kMaxDirtyRects = 16;   // これを超えたら 1 つの外接矩形にまとめる
}

bool CsmStaticCache::Create(ID3D12Device* device, DescriptorHeap* srvHeap, u32 mode, u32 res)
{
    Release(srvHeap);
    if (!device || !srvHeap || mode == kModeOff || res < 256) return false;

    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = res; d.Height = res;
    d.DepthOrArraySize = static_cast<UINT16>(kCascades);
    d.MipLevels = 1;
    d.Format = DXGI_FORMAT_R16_TYPELESS;
    d.SampleDesc = {1, 0};
    d.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    D3D12_CLEAR_VALUE cv{};
    cv.Format = DXGI_FORMAT_D16_UNORM;
    cv.DepthStencil = {1.0f, 0};
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    if (FAILED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &cv,
                                               IID_PPV_ARGS(&m_resource))))
    {
        Logger::Warn("CSM 静的層: {}x{} x{} D16 を確保できない", res, res, kCascades);
        m_resource.Reset();
        return false;
    }
    D3D12_DESCRIPTOR_HEAP_DESC hd{};
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    hd.NumDescriptors = kCascades;
    if (FAILED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&m_dsvHeap))))
    {
        m_resource.Reset();
        return false;
    }
    m_dsvInc = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
    for (u32 i = 0; i < kCascades; ++i)
    {
        D3D12_DEPTH_STENCIL_VIEW_DESC dv{};
        dv.Format = DXGI_FORMAT_D16_UNORM;
        dv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DARRAY;
        dv.Texture2DArray.FirstArraySlice = i;
        dv.Texture2DArray.ArraySize = 1;
        device->CreateDepthStencilView(m_resource.Get(), &dv, Dsv(i));
    }
    m_srvIndex = srvHeap->AllocateIndex();
    D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
    sv.Format = DXGI_FORMAT_R16_UNORM;
    sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
    sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sv.Texture2DArray.MipLevels = 1;
    sv.Texture2DArray.ArraySize = kCascades;
    device->CreateShaderResourceView(m_resource.Get(), &sv, srvHeap->GetCpuHandle(m_srvIndex));
    m_mode = mode; m_res = res;
    m_haveState = false;   // 次の BeginFrame が構築として扱う
    ResetAll(0);
    Logger::Info("CSM 静的層: モード {} {}x{} x{} D16（{} MB）", mode, res, res, kCascades, Bytes() / (1024 * 1024));
    return true;
}

void CsmStaticCache::Release(DescriptorHeap* srvHeap)
{
    if (m_srvIndex != 0xFFFFFFFFu && srvHeap) srvHeap->Free(m_srvIndex);
    m_srvIndex = 0xFFFFFFFFu;
    m_resource.Reset();
    m_dsvHeap.Reset();
    m_mode = 0; m_res = 0;
    m_viewValid = false;
    m_haveState = false;
    m_entries.clear();
    m_staticFlags.clear();
    m_groups.clear(); m_groupFlags.clear(); m_groupSetHash = 0;
    for (auto& c : m_cas) c = Cascade{};
}

D3D12_CPU_DESCRIPTOR_HANDLE CsmStaticCache::Dsv(u32 c) const
{
    D3D12_CPU_DESCRIPTOR_HANDLE h = m_dsvHeap ? m_dsvHeap->GetCPUDescriptorHandleForHeapStart() : D3D12_CPU_DESCRIPTOR_HANDLE{};
    h.ptr += static_cast<SIZE_T>(c) * m_dsvInc;
    return h;
}

u32 CsmStaticCache::ValidMask() const
{
    u32 m = 0;
    for (u32 c = 0; c < kCascades; ++c) if (m_cas[c].valid) m |= 1u << c;
    return m;
}

void CsmStaticCache::ResetAll(u32 frame)
{
    for (auto& c : m_cas)
    {
        c.valid = false; c.pendingFull = true; c.havePlace = false; c.refreshing = false;
        c.pieces.clear(); c.dirtyPieces.clear(); c.dirty.clear(); c.pendingTexels = 0;
    }
    for (auto& e : m_entries) { e.second.inStatic = false; e.second.lastChange = static_cast<i64>(frame); }   // 作り直し。静的の判定は最初の走査でやり直す
    m_entries.clear();
    m_staticFlags.clear();
    m_haveZ = false;
    m_initialScan = true;
    m_viewValid = false;
}

Invalidate CsmStaticCache::BeginFrame(u32 frame, int sceneGen, const DirectX::XMFLOAT3& lightDirIn, bool sunContinuous,
                                      const DirectX::XMFLOAT3& cameraPos, bool freeze)
{
    using namespace DirectX;
    m_frozen = freeze;
    XMFLOAT3 ld = lightDirIn;
    {
        XMVECTOR v = XMVector3Normalize(XMLoadFloat3(&ld));
        XMStoreFloat3(&ld, v);
    }
    InvalidateInputs in;
    in.haveState = m_haveState;
    in.modePrev = m_modePrev; in.modeNow = m_mode;
    in.resPrev = m_resPrev;   in.resNow = m_res;
    in.scenePrev = m_sceneGen; in.sceneNow = sceneGen;
    in.lightPrev = m_lightDir; in.lightNow = ld;
    in.sunContinuous = sunContinuous;
    // Epic の静的層の走る太陽: 光の方向では全面を無効化せず、古い内容を有効のまま持って 4 フレーム以上かけて描き直す
    //   High（C6 が読む 4096）も同じ: 0.25° ごとの段階更新を、全カスケード一斉の無効化ではなく 1 フレーム 1 カスケードの償却で行い、
    //   描き直しの間も古い内容を有効のまま持つ（無効化の瞬間に静的層が全部消えて 4096x3 を一度に描く山を作らない）。
    const bool rolling = sunContinuous;
    if (rolling) in.lightNow = in.lightPrev;
    Invalidate why = Invalidate::None;
    if (!freeze) why = DecideInvalidate(in);
    const bool build = !m_haveState;
    if (why != Invalidate::None || build)
    {
        if (freeze && build) { /* 凍結中でも最初の構築は要る */ }
        ResetAll(frame);
        m_lightDir = ld;
        m_basis = MakeBasis(ld);
        m_origin = {std::round(cameraPos.x), std::round(cameraPos.y), std::round(cameraPos.z)};
        if (why != Invalidate::None)
        {
            ++m_stats.invalidations[static_cast<size_t>(why)];
            m_stats.lastInvalidate = why;
        }
    }
    else if (rolling && !freeze)
    {
        bool anyPending = false;
        for (const auto& k : m_cas) if (k.havePlace && k.pendingFull) anyPending = true;
        if (EpicRollingDue(AngleDegrees(m_lightDir, ld), frame - m_lastRefreshFrame, anyPending,
                           m_mode == kModeHigh ? kSunStepDegrees : kLightDirDegrees))
            StartRollingRefresh(frame, ld);
    }
    m_haveState = true;
    m_sceneGen = sceneGen; m_modePrev = m_mode; m_resPrev = m_res;
    m_override = PassOverride{};
    m_stats.lastFramePieces = 0; m_stats.lastFrameTexels = 0;
    return why;
}

void CsmStaticCache::StartRollingRefresh(u32 frame, const DirectX::XMFLOAT3& newLightDir)
{
    m_lightDir = newLightDir;
    m_basis = MakeBasis(newLightDir);
    m_haveZ = false;   // Z の範囲は光の向きの座標なので、UpdateItems が新しい基底で決め直す
    m_lastRefreshFrame = frame;
    ++m_stats.rollingRefreshes;
    for (auto& k : m_cas)
    {
        if (!k.havePlace) continue;
        if (k.valid && !k.refreshing)
        {
            k.sampleViewProj = k.viewProj;   // 描き直しが終わるまで、古い内容を古い行列 / 原点で読ませる
            k.sampleOrigin = k.origin;
            k.refreshing = true;
        }
        k.havePlace = false;                 // 次の SetCascade が新しい基底で原点を置き直す
        k.pendingFull = true;
        k.pieces.clear(); k.dirtyPieces.clear(); k.dirty.clear(); k.pendingTexels = 0;
    }
}

void CsmStaticCache::RebuildMatrix(u32 c)
{
    Cascade& k = m_cas[c];
    k.viewProj = BuildViewProj(m_basis, m_origin, k.texel, static_cast<int>(m_res), k.origin, m_haveZ ? m_z : ZRange{-1.0f, 1.0f});
}

void CsmStaticCache::SetCascade(u32 c, const DirectX::XMFLOAT3& centerWorld, f32 radius)
{
    if (c >= kCascades || !Created() || m_frozen) return;
    Cascade& k = m_cas[c];
    const int res = static_cast<int>(m_res);
    if (!(radius > 0.0f)) return;
    if (k.havePlace && !CascadeShapeOk(k.radius, radius))
    {
        // 球が窓に収まらなくなった。全体を作り直す（光の基底はそのまま、次の BeginFrame を待たず自分でやり直す）
        ++m_stats.invalidations[static_cast<size_t>(Invalidate::CascadeShape)];
        m_stats.lastInvalidate = Invalidate::CascadeShape;
        const DirectX::XMFLOAT3 keepL = m_lightDir;
        ResetAll(0);
        m_lightDir = keepL;
    }
    const LightTexel lt = [&] {
        if (!k.havePlace) { return LightTexel{0, 0, 0}; }
        return ToLightTexel(m_basis, m_origin, centerWorld, k.texel);
    }();
    if (!k.havePlace)
    {
        k.radius = radius;
        k.texel = 2.0f * radius * (1.0f + kWindowMargin) / static_cast<f32>(res);
        const LightTexel t0 = ToLightTexel(m_basis, m_origin, centerWorld, k.texel);
        k.origin = TargetOrigin(t0.x, t0.y, res);
        k.havePlace = true;
        k.pendingFull = true;
        if (!k.refreshing) k.valid = false;   // 古い内容を読ませ続ける更新の間は valid のまま
        k.pieces.clear(); k.dirtyPieces.clear(); k.dirty.clear();
        RebuildMatrix(c);
        return;
    }
    const Int2 target = TargetOrigin(lt.x, lt.y, res);
    const Int2 next = ScrollOrigin(k.origin, target, res);
    if (next == k.origin) return;
    ScrollPlan plan = PlanScroll(k.origin, next, res);
    k.origin = next;
    RebuildMatrix(c);
    if (k.pendingFull) return;   // 全面の描き直し待ちの間は、描くときの原点で全面を描く
    if (plan.kind == ScrollKind::Full)
    {
        k.pendingFull = true; k.valid = false;
        k.pieces.clear(); k.dirtyPieces.clear(); k.dirty.clear(); k.pendingTexels = 0;
    }
    else if (plan.kind == ScrollKind::Strips)
    {
        // 窓が動いたので、前に積んだ待ち（原点が古い）の座標は当てにならない: 窓の外へ出た分は捨て、残りは帯と一緒に描き直す
        for (const auto& p : plan.pieces) k.pieces.push_back(p);
        k.pendingTexels += static_cast<u64>(plan.texels);
    }
}

RectI CsmStaticCache::SphereRect(u32 c, const DirectX::XMFLOAT3& center, f32 radius) const
{
    const Cascade& k = m_cas[c];
    const LightTexel lt = ToLightTexel(m_basis, m_origin, center, k.texel);
    return SphereToTexelRect(lt.x, lt.y, radius / k.texel);
}

void CsmStaticCache::MarkDirty(const DirectX::XMFLOAT3& center, f32 radius)
{
    for (u32 c = 0; c < kCascades; ++c)
    {
        Cascade& k = m_cas[c];
        if (!k.havePlace || k.pendingFull) continue;   // 全面を描き直すので汚す意味が無い
        k.dirty.push_back(SphereRect(c, center, radius));
    }
}

void CsmStaticCache::FlushDirty(u32 c)
{
    Cascade& k = m_cas[c];
    if (k.dirty.empty()) return;
    const int res = static_cast<int>(m_res);
    if (k.dirty.size() > kMaxDirtyRects)
    {
        RectI u{};
        for (const auto& r : k.dirty) u = Union(u, r);
        k.dirty.assign(1, u);
    }
    for (const auto& r : k.dirty)
    {
        DirtyToPieces(r, k.origin, res, k.dirtyPieces);
    }
    k.dirty.clear();
}

void CsmStaticCache::UpdateItems(u32 frame, const std::vector<ItemIn>& items, std::vector<u8>& outStatic, bool groupsHashChanged)
{
    using namespace DirectX;
    outStatic.assign(items.size(), 0);
    if (!Created()) return;
    if (m_frozen) { outStatic = m_staticFlags.size() == items.size() ? m_staticFlags : outStatic; return; }

    if (groupsHashChanged && m_haveState && !m_initialScan)
    {
        ++m_stats.invalidations[static_cast<size_t>(Invalidate::GroupChanged)];
        m_stats.lastInvalidate = Invalidate::GroupChanged;
        const DirectX::XMFLOAT3 keepL = m_lightDir;
        ResetAll(frame);
        m_lightDir = keepL;
    }

    // Z の範囲（光の向きの座標）: 静的になり得る物の境界で決めて固定する。出たら全面を作り直す。
    f32 zmin = 1e30f, zmax = -1e30f;
    u32 eligible = 0;
    for (const ItemIn& it : items)
    {
        if (!it.eligible) continue;
        const XMFLOAT3 d{it.center.x - m_origin.x, it.center.y - m_origin.y, it.center.z - m_origin.z};
        const f32 z = Dot3(d, m_basis.L);
        zmin = (std::min)(zmin, z - it.radius); zmax = (std::max)(zmax, z + it.radius);
        ++eligible;
    }
    m_stats.eligibleItems = eligible;
    if (eligible > 0)
    {
        if (!m_haveZ)
        {
            m_z = FixZRange(zmin, zmax); m_haveZ = true;
            for (u32 c = 0; c < kCascades; ++c) if (m_cas[c].havePlace) RebuildMatrix(c);
        }
        else if (!ZRangeCovers(m_z, zmin, zmax))
        {
            ++m_stats.invalidations[static_cast<size_t>(Invalidate::ZRange)];
            m_stats.lastInvalidate = Invalidate::ZRange;
            m_haveZ = false;
            for (u32 c = 0; c < kCascades; ++c)
            {
                Cascade& k = m_cas[c];
                k.valid = false; k.refreshing = false; k.pendingFull = true; k.pieces.clear(); k.dirtyPieces.clear(); k.dirty.clear(); k.pendingTexels = 0;
            }
            for (auto& e : m_entries) { e.second.inStatic = false; }
            m_z = FixZRange(zmin, zmax); m_haveZ = true;
            for (u32 c = 0; c < kCascades; ++c) if (m_cas[c].havePlace) RebuildMatrix(c);
            m_initialScan = true;   // 全部いったん静的として数え直す（動いていない物は即座に層へ戻る）
        }
    }
    else if (!m_haveZ)
    {
        m_z = ZRange{-1.0f, 1.0f}; m_haveZ = true;
        for (u32 c = 0; c < kCascades; ++c) if (m_cas[c].havePlace) RebuildMatrix(c);
    }

    u32 staticCount = 0;
    for (size_t i = 0; i < items.size(); ++i)
    {
        const ItemIn& it = items[i];
        if (!it.eligible) continue;
        auto ins = m_entries.try_emplace(it.key);
        Entry& e = ins.first->second;
        if (ins.second)
        {
            e.worldHash = it.worldHash;
            // 最初の走査（作り直しの直後）に居た物は、すでに動いていないものとして扱う（空の層を 2 秒見せない）
            e.lastChange = static_cast<i64>(frame) - (m_initialScan ? static_cast<i64>(kStaticAfterFrames) : 0);
            e.inStatic = false;
        }
        else if (e.worldHash != it.worldHash)
        {
            e.worldHash = it.worldHash;
            e.lastChange = static_cast<i64>(frame);
            if (e.inStatic) { MarkDirty(e.center, e.radius); e.inStatic = false; }   // 動いた: 古い場所の影を消す
        }
        e.seen = frame + 1;
        const bool wantStatic = IsStaticCaster(true, static_cast<u32>((std::max)(static_cast<i64>(0), static_cast<i64>(frame) - e.lastChange)));
        if (wantStatic && !e.inStatic)
        {
            e.inStatic = true; e.center = it.center; e.radius = it.radius;
            if (!m_initialScan) MarkDirty(e.center, e.radius);   // 新しく静的になった: その矩形を描き直す
        }
        else if (e.inStatic)
        {
            e.center = it.center; e.radius = it.radius;
        }
        if (e.inStatic) { outStatic[i] = 1; ++staticCount; }
    }
    // 消えた物
    for (auto it = m_entries.begin(); it != m_entries.end();)
    {
        if (it->second.seen != frame + 1)
        {
            if (it->second.inStatic) MarkDirty(it->second.center, it->second.radius);
            it = m_entries.erase(it);
        }
        else ++it;
    }
    m_initialScan = false;
    m_stats.staticItems = staticCount;
    m_staticFlags = outStatic;
    for (u32 c = 0; c < kCascades; ++c) FlushDirty(c);
}

bool CsmStaticCache::UpdateGroups(u32 frame, const std::vector<GroupIn>& groups, std::vector<u8>& outStatic)
{
    outStatic.assign(groups.size(), 0);
    if (!Created()) { m_groupFlags.clear(); m_groupSetHash = 0; return false; }
    if (m_frozen)
    {
        if (m_groupFlags.size() == groups.size()) outStatic = m_groupFlags;
        return false;
    }
    u64 setHash = 0;
    for (size_t i = 0; i < groups.size(); ++i)
    {
        const GroupIn& g = groups[i];
        auto ins = m_groups.try_emplace(g.key);
        GroupEntry& e = ins.first->second;
        if (ins.second || e.contentHash != g.contentHash) { e.contentHash = g.contentHash; e.lastChange = static_cast<i64>(frame); }
        if (g.moved) e.lastChange = static_cast<i64>(frame);
        e.seen = frame + 1;
        const u32 since = static_cast<u32>((std::max)(static_cast<i64>(0), static_cast<i64>(frame) - e.lastChange));
        if (IsStaticGroup(g.moved, since))
        {
            outStatic[i] = 1;
            u64 h = (g.key * 0x9E3779B97F4A7C15ull) ^ (g.contentHash + 0x632BE59BD9B4E019ull);
            h ^= h >> 29; h *= 0xBF58476D1CE4E5B9ull; h ^= h >> 32;
            setHash += h;   // 順序に依らない集合のハッシュ
        }
    }
    for (auto it = m_groups.begin(); it != m_groups.end();)
        it = (it->second.seen != frame + 1) ? m_groups.erase(it) : std::next(it);
    const bool changed = (setHash != m_groupSetHash);
    m_groupSetHash = setHash;
    m_groupFlags = outStatic;
    return changed;
}

void CsmStaticCache::CollectWork(u32 frame, std::vector<Work>& out)
{
    out.clear();
    if (!Created() || m_frozen) return;
    const int res = static_cast<int>(m_res);
    u32 pending = 0;
    for (u32 c = 0; c < kCascades; ++c)
        if (m_cas[c].havePlace && m_cas[c].pendingFull) pending |= 1u << c;
    const u32 full = PickFullRedrawCascade(pending, frame);

    auto emit = [&](u32 c, const Piece& p, bool isFull)
    {
        Cascade& k = m_cas[c];
        Work w;
        w.cascade = c; w.full = isFull; w.piece = p; w.texel = k.texel;
        w.viewProj = BuildViewProj(m_basis, m_origin, k.texel, res, {p.kx * res, p.ky * res}, m_z);
        w.cullViewProj = BuildPieceCullViewProj(w.viewProj, p.px, res);
        out.push_back(w);
        m_stats.lastFrameTexels += static_cast<u64>(p.px.Area());
    };
    for (u32 c = 0; c < kCascades; ++c)
    {
        Cascade& k = m_cas[c];
        if (!k.havePlace) continue;
        if (k.pendingFull)
        {
            if (c != full) continue;
            std::vector<Piece> ps;
            SplitToPieces({k.origin.x, k.origin.y, k.origin.x + res, k.origin.y + res}, res, ps);
            for (const Piece& p : ps) emit(c, p, true);
            k.pendingFull = false; k.valid = true; k.refreshing = false;
            k.pieces.clear(); k.dirtyPieces.clear(); k.dirty.clear(); k.pendingTexels = 0;
            ++m_stats.fullRedraws;
            continue;
        }
        if (!k.valid) continue;
        // 窓の外へ出た待ちは捨てる（原点が動いた後の古い片）
        const RectI window{k.origin.x, k.origin.y, k.origin.x + res, k.origin.y + res};
        for (const Piece& p : k.pieces)
        {
            const RectI wr{p.px.x0 + p.kx * res, p.px.y0 + p.ky * res, p.px.x1 + p.kx * res, p.px.y1 + p.ky * res};
            if (!Overlaps(wr, window)) continue;
            emit(c, p, false);
            m_stats.bandTexels += static_cast<u64>(p.px.Area());
            ++m_stats.stripUpdates;
        }
        k.pieces.clear(); k.pendingTexels = 0;
        for (const Piece& p : k.dirtyPieces)
        {
            emit(c, p, false);
            m_stats.bandTexels += static_cast<u64>(p.px.Area());
            ++m_stats.dirtyUpdates;
        }
        k.dirtyPieces.clear();
    }
    m_stats.lastFramePieces = static_cast<u32>(out.size());
}

void CsmStaticCache::RefreshView(D3D12_GPU_DESCRIPTOR_HANDLE srvGpu)
{
    const u32 mask = ValidMask();
    for (u32 c = 0; c < kCascades; ++c)
    {
        const bool old = m_cas[c].refreshing;   // 全面の更新待ちの間は、古い内容に対応する古い行列 / 原点を渡す
        m_matrices[c] = old ? m_cas[c].sampleViewProj : m_cas[c].viewProj;
        const DirectX::XMFLOAT2 w = WrapOffset(old ? m_cas[c].sampleOrigin : m_cas[c].origin, static_cast<int>(m_res ? m_res : 1));
        m_wrap[c] = {w.x, w.y, 0.0f, 0.0f};
    }
    m_view.srv = srvGpu;
    m_view.res = m_res;
    m_view.cascades = kCascades;
    m_view.viewProj = m_matrices;
    m_viewValid = Created() && mask != 0;
}

} // namespace dx12e
