#include "renderer/vfx/VfxLightGrid.h"

#include <cstring>

#include "core/Logger.h"
#include "core/PathResolver.h"
#include "graphics/DeferredRelease.h"
#include "graphics/DescriptorHeap.h"
#include "resource/ShaderCompiler.h"

using Microsoft::WRL::ComPtr;

namespace dx12e::vfx
{
namespace
{
constexpr u32 kNone = 0xFFFFFFFFu;
constexpr D3D12_RESOURCE_STATES kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
constexpr D3D12_RESOURCE_STATES kWrite = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
constexpr u32 kKeepFrames = 120;
enum Pass { Density, Mip, Sweep, Cone, Final, Density2, Around };   // Density2 = .uvol 版 2 を読む方

struct PassCB   // VfxLightGrid.hlsl の VlPass
{
    u32   res[4], idx[4];
    float sweep[4], step[4];
};

D3D12_RESOURCE_BARRIER To(ID3D12Resource* r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to, u32 sub = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES)
{
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = r; b.Transition.Subresource = sub;
    b.Transition.StateBefore = from; b.Transition.StateAfter = to;
    return b;
}
} // namespace

LightGrid::~LightGrid()   // 記述子は返さない（SRV ヒープが先に破棄される。LayerRenderer と同じ）
{
    PsoQueue::Get().Wait(m_job);
    for (auto& kv : m_grids) for (Tex* t : { &kv.second.tex, &kv.second.around }) DeferredRelease::DeferObject(t->res);
    for (Work& w : m_works) for (Tex* t : { &w.dens, &w.sweep, &w.cone }) DeferredRelease::DeferObject(t->res);
    for (auto& p : m_pso) DeferredRelease::DeferObject(p);
    DeferredRelease::DeferObject(m_rs);
}

bool LightGrid::Ready(ID3D12Device* dev, bool wait)
{
    if (m_ready || m_failed) return m_ready;
    if (m_job)
    {
        if (wait) PsoQueue::Get().Wait(m_job);
        if (!m_job->Done()) return false;
        for (const auto& p : m_pso) m_failed = m_failed || !p;   // 途中で抜けたら、以後は試さない（光の格子なしの古い方式で描く）
        return m_ready = !m_failed;
    }
    m_failed = true;
    D3D12_ROOT_PARAMETER p[2]{};
    p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;   // b0 = FxLayerCB
    p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    p[1].Constants.ShaderRegister = 1; p[1].Constants.Num32BitValues = sizeof(PassCB) / 4;
    D3D12_STATIC_SAMPLER_DESC s[2]{};
    for (u32 i = 0; i < 2; ++i)
    {
        s[i].Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        s[i].AddressU = s[i].AddressV = s[i].AddressW = i == 0 ? D3D12_TEXTURE_ADDRESS_MODE_WRAP : D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        s[i].MaxLOD = D3D12_FLOAT32_MAX; s[i].ShaderRegister = i; s[i].ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    }
    D3D12_ROOT_SIGNATURE_DESC d{};
    d.NumParameters = 2; d.pParameters = p; d.NumStaticSamplers = 2; d.pStaticSamplers = s;
    d.Flags = D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED;
    if (!MakeRootSignature(dev, d, m_rs)) return false;
    m_failed = false;
    m_job = PsoQueue::Get().Submit([this, dev = ComPtr<ID3D12Device>(dev)] { CreatePsos(dev.Get()); }, true);
    return Ready(dev, wait);
}

void LightGrid::CreatePsos(ID3D12Device* dev)   // 裏のスレッド
{
    static const wchar_t* const kNames[7] = { L"VfxLightDensity_CS.cso", L"VfxLightMip_CS.cso", L"VfxLightSweep_CS.cso", L"VfxLightCone_CS.cso", L"VfxLightFinal_CS.cso", L"VfxLightDensity2_CS.cso", L"VfxLightAround_CS.cso" };
    for (int i = 0; i < 7; ++i)
    {
        try
        {
            const auto cs = ShaderCompiler::LoadFromFile(PathResolver::ShaderDirW() + kNames[i]);
            D3D12_COMPUTE_PIPELINE_STATE_DESC pd{};
            pd.pRootSignature = m_rs.Get(); pd.CS = { cs.GetData(), cs.GetSize() };
            m_pso[i] = MakePso(dev, pd, "VfxLightGrid");
        }
        catch (const std::exception& e) { Logger::Warn("UnoFX: 光の格子のシェーダーを読めない（{}）。light は 2 点読みの近似で描く", e.what()); return; }
    }
}

bool LightGrid::Create(ID3D12Device* dev, DescriptorHeap& heap, Tex& t, u32 x, u32 y, u32 z, u32 mips, DXGI_FORMAT fmt, const wchar_t* name)
{
    m_heap = &heap;
    D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
    d.Width = x; d.Height = y; d.DepthOrArraySize = static_cast<UINT16>(z); d.MipLevels = static_cast<UINT16>(mips);
    d.Format = fmt; d.SampleDesc = {1, 0}; d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, kRead, nullptr, IID_PPV_ARGS(&t.res)))) return false;
    t.res->SetName(name);
    t.bytes = dev->GetResourceAllocationInfo(0, 1, &d).SizeInBytes;
    m_vram += t.bytes;
    if ((t.srv = heap.AllocateIndex()) == kNone) return false;
    dev->CreateShaderResourceView(t.res.Get(), nullptr, heap.GetCpuHandle(t.srv));
    for (u32 m = 0; m < mips; ++m)
    {
        if ((t.uav[m] = heap.AllocateIndex()) == kNone) return false;
        D3D12_UNORDERED_ACCESS_VIEW_DESC u{};
        u.Format = fmt; u.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE3D;
        u.Texture3D.MipSlice = m; u.Texture3D.WSize = 0xFFFFFFFFu;
        dev->CreateUnorderedAccessView(t.res.Get(), nullptr, &u, heap.GetCpuHandle(t.uav[m]));
    }
    return true;
}

void LightGrid::Drop(Tex& t)
{
    const auto give = [&](u32& i)
    {
        if (i == kNone) return;
        DeferredRelease::Defer([](u64 heap, u32 index, u32) { reinterpret_cast<DescriptorHeap*>(static_cast<uintptr_t>(heap))->Free(index); },
                               static_cast<u64>(reinterpret_cast<uintptr_t>(m_heap)), i, 0u);
        i = kNone;
    };
    give(t.srv);
    for (u32& u : t.uav) give(u);
    if (t.res) DeferredRelease::DeferObject(t.res);
    m_vram -= t.bytes; t.bytes = 0;
}

u32 LightGrid::Srv(u64 key, u32 frame) const
{
    const auto it = m_grids.find(key);
    return it != m_grids.end() && it->second.frame == frame ? it->second.tex.srv : kNone;
}

u32 LightGrid::AroundSrv(u64 key, u32 frame) const
{
    const auto it = m_grids.find(key);
    return it != m_grids.end() && it->second.aroundFrame == frame ? it->second.around.srv : kNone;
}

void LightGrid::Trim(u32 frame)
{
    for (auto& [key, g] : m_grids) if (g.around.res && frame - g.aroundFrame > kKeepFrames) Drop(g.around);
    for (auto it = m_grids.begin(); it != m_grids.end();)
        if (frame - it->second.frame > kKeepFrames) { Drop(it->second.tex); Drop(it->second.around); it = m_grids.erase(it); } else ++it;
    for (size_t i = 0; i < m_works.size();)
        if (frame - m_works[i].frame > kKeepFrames) { for (Tex* t : { &m_works[i].dens, &m_works[i].sweep, &m_works[i].cone }) Drop(*t); m_works.erase(m_works.begin() + static_cast<std::ptrdiff_t>(i)); } else ++i;
}

void LightGrid::Build(ID3D12GraphicsCommandList* cmd, ID3D12Device* dev, DescriptorHeap& heap, const std::vector<Job>& jobs, u32 frame)
{
    if (!m_ready || jobs.empty()) return;
    ID3D12DescriptorHeap* heaps[] = { heap.GetHeap() };
    cmd->SetDescriptorHeaps(1, heaps);
    cmd->SetComputeRootSignature(m_rs.Get());
    for (const Job& j : jobs)
    {
        const GridDims n = j.dims;
        const u32 dims[3] = { n.x, n.y, n.z }, big = std::max({ n.x, n.y, n.z }), side = LightSweepSide(n);
        Grid& g = m_grids[j.key];
        if (g.tex.res && !(g.dims == n)) { Drop(g.tex); Drop(g.around); }
        Work* w = nullptr;
        for (Work& o : m_works) if (o.dims == n) w = &o;
        bool ok = true;
        if (!g.tex.res) { g.dims = n; ok = Create(dev, heap, g.tex, n.x, n.y, n.z, 1, DXGI_FORMAT_R16G16B16A16_FLOAT, L"UnoFX LightGrid"); }
        if (ok && j.around && !g.around.res) ok = Create(dev, heap, g.around, n.x / 2, n.y / 2, n.z / 2, 1, DXGI_FORMAT_R16G16B16A16_FLOAT, L"UnoFX LightGrid around");
        if (ok && !w)
        {
            w = &m_works.emplace_back();
            w->dims = n;
            ok = Create(dev, heap, w->dens, n.x, n.y, n.z, kLightGridMips, DXGI_FORMAT_R16G16_FLOAT, L"UnoFX LightGrid density") &&
                 Create(dev, heap, w->sweep, side, side, big, 1, DXGI_FORMAT_R16_FLOAT, L"UnoFX LightGrid sweep") &&
                 Create(dev, heap, w->cone, n.x / 2, n.y / 2, n.z / 2, 1, DXGI_FORMAT_R16G16_FLOAT, L"UnoFX LightGrid cone");
        }
        if (!ok)
        {
            Logger::Error("UnoFX: 光の格子 {}x{}x{} を作れない（GPU メモリか SRV ヒープの不足）。light は 2 点読みの近似で描く", n.x, n.y, n.z);
            m_ready = false; m_failed = true;
            return;
        }
        w->frame = frame;
        const LightSweep s = MakeLightSweep(n, j.ext, j.dir);
        PassCB c{};
        const auto run = [&](Pass p, u32 x, u32 y, u32 z)
        {
            cmd->SetPipelineState(m_pso[p].Get());
            cmd->SetComputeRootConstantBufferView(0, j.cb);
            cmd->SetComputeRoot32BitConstants(1, sizeof(c) / 4, &c, 0);
            cmd->Dispatch(x, y, z);
        };
        c.res[0] = n.x; c.res[1] = n.y; c.res[2] = n.z;
        c.idx[1] = w->dens.srv; c.idx[2] = w->sweep.srv; c.idx[3] = w->cone.srv;
        D3D12_RESOURCE_BARRIER in[4] = { To(w->dens.res.Get(), kRead, kWrite), To(w->sweep.res.Get(), kRead, kWrite), To(w->cone.res.Get(), kRead, kWrite), To(g.tex.res.Get(), kRead, kWrite) };
        cmd->ResourceBarrier(4, in);
        c.idx[0] = w->dens.uav[0];
        run(j.bricks ? Density2 : Density, (n.x + 3) / 4, (n.y + 3) / 4, (n.z + 3) / 4);
        D3D12_RESOURCE_BARRIER b = To(w->dens.res.Get(), kWrite, kRead, 0);
        cmd->ResourceBarrier(1, &b);
        for (u32 m = 1; m < kLightGridMips; ++m)
        {
            const u32 x = std::max(n.x >> m, 1u), y = std::max(n.y >> m, 1u), z = std::max(n.z >> m, 1u);
            c.res[0] = x; c.res[1] = y; c.res[2] = z; c.res[3] = m; c.idx[0] = w->dens.uav[m];
            run(Mip, (x + 3) / 4, (y + 3) / 4, (z + 3) / 4);
            b = To(w->dens.res.Get(), kWrite, kRead, m);
            cmd->ResourceBarrier(1, &b);
        }
        c.res[0] = n.x; c.res[1] = n.y; c.res[2] = n.z; c.res[3] = s.axis;
        c.sweep[0] = s.shear[0]; c.sweep[1] = s.shear[1]; c.sweep[2] = s.ofs[0]; c.sweep[3] = s.ofs[1];
        c.step[0] = s.step; c.step[1] = s.fromHigh ? 1.0f : 0.0f; c.step[2] = static_cast<float>(side); c.step[3] = static_cast<float>(big);
        c.idx[0] = w->sweep.uav[0];
        run(Sweep, (std::min(s.w, side) + 7) / 8, (std::min(s.h, side) + 7) / 8, 1);
        c.idx[0] = w->cone.uav[0];
        run(Cone, (n.x / 2 + 3) / 4, (n.y / 2 + 3) / 4, (n.z / 2 + 3) / 4);
        if (j.around)
        {
            b = To(g.around.res.Get(), kRead, kWrite);
            cmd->ResourceBarrier(1, &b);
            c.idx[0] = g.around.uav[0];
            run(Around, (n.x / 2 + 3) / 4, (n.y / 2 + 3) / 4, (n.z / 2 + 3) / 4);
            b = To(g.around.res.Get(), kWrite, kRead);
            cmd->ResourceBarrier(1, &b);
            g.aroundFrame = frame;
        }
        D3D12_RESOURCE_BARRIER mid[2] = { To(w->sweep.res.Get(), kWrite, kRead), To(w->cone.res.Get(), kWrite, kRead) };
        cmd->ResourceBarrier(2, mid);
        c.idx[0] = g.tex.uav[0];
        run(Final, (dims[0] + 3) / 4, (dims[1] + 3) / 4, (dims[2] + 3) / 4);
        b = To(g.tex.res.Get(), kWrite, kRead);
        cmd->ResourceBarrier(1, &b);
        g.frame = frame;
    }
}

} // namespace dx12e::vfx
