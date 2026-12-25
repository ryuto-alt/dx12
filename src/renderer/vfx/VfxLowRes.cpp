#include "renderer/vfx/VfxLowRes.h"

#include <algorithm>
#include <cstring>

#include "core/Logger.h"
#include "core/PathResolver.h"
#include "graphics/DeferredRelease.h"
#include "graphics/DescriptorHeap.h"
#include "renderer/vfx/VfxLowResMath.h"
#include "resource/ShaderCompiler.h"

using Microsoft::WRL::ComPtr;

namespace dx12e::vfx
{
namespace
{
constexpr u32 kNone = 0xFFFFFFFFu;
// HLSL の LowResCB（16 DWORD）と一致
struct LowResCB
{
    float d0[4];   // projA, projB, ortho, coverageScale
    u32   i0[4];   // 全解像度の深度 SRV, 半解像度の色 SRV, 最小 / 最大の SRV, 最小 / 最大の UAV
    float dims[4]; // 全 W, 全 H, 半 W, 半 H
    u32   i1[4];   // x = 縁を数える, y = smoothFar（float のビット）
};
static_assert(sizeof(LowResCB) == 16 * 4, "LowResCB は 16 DWORD");

D3D12_HEAP_PROPERTIES Heap(D3D12_HEAP_TYPE t) { D3D12_HEAP_PROPERTIES h{}; h.Type = t; return h; }

bool MakeBuffer(ID3D12Device* dev, D3D12_HEAP_TYPE type, u64 size, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES init, ComPtr<ID3D12Resource>& out)
{
    const D3D12_HEAP_PROPERTIES hp = Heap(type);
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; d.Width = size; d.Height = 1; d.DepthOrArraySize = 1; d.MipLevels = 1;
    d.Format = DXGI_FORMAT_UNKNOWN; d.SampleDesc = {1, 0}; d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR; d.Flags = flags;
    return SUCCEEDED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, init, nullptr, IID_PPV_ARGS(&out)));
}
} // namespace

LowRes::~LowRes()
{
    PsoQueue::Get().Wait(m_job);
    for (int i = 0; i < 4; ++i)
        if (m_edgeRbMapped[i] && m_edgeRb[i]) m_edgeRb[i]->Unmap(0, nullptr);
    ComPtr<ID3D12Resource>* const owned[] = { &m_color, &m_minmax, &m_depth, &m_edge, &m_edgeZero, &m_edgeRb[0], &m_edgeRb[1], &m_edgeRb[2], &m_edgeRb[3] };
    for (ComPtr<ID3D12Resource>* r : owned)
        if (*r) DeferredRelease::Defer(std::move(*r), nullptr);
}

bool LowRes::Create(ID3D12Device* dev, DescriptorHeap* heap)
{
    if (m_created) return m_ready;
    m_created = true;
    if (!dev || !heap) return false;
    {
        D3D12_ROOT_PARAMETER p[2]{};
        p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS; p[0].Constants.ShaderRegister = 0; p[0].Constants.Num32BitValues = 16;
        p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; p[1].Descriptor.ShaderRegister = 0; p[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        D3D12_STATIC_SAMPLER_DESC ss{};
        ss.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        ss.AddressU = ss.AddressV = ss.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        ss.MaxLOD = D3D12_FLOAT32_MAX; ss.ShaderRegister = 0; ss.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        ss.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        D3D12_ROOT_SIGNATURE_DESC d{};
        d.NumParameters = 2; d.pParameters = p; d.NumStaticSamplers = 1; d.pStaticSamplers = &ss;
        d.Flags = D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED
                | D3D12_ROOT_SIGNATURE_FLAG_DENY_HULL_SHADER_ROOT_ACCESS | D3D12_ROOT_SIGNATURE_FLAG_DENY_DOMAIN_SHADER_ROOT_ACCESS
                | D3D12_ROOT_SIGNATURE_FLAG_DENY_GEOMETRY_SHADER_ROOT_ACCESS;
        if (!MakeRootSignature(dev, d, m_rs)) return false;
    }
    m_job = PsoQueue::Get().Submit([this, dev = ComPtr<ID3D12Device>(dev)] { CreatePsos(dev.Get()); }, true);
    // 記述子（RTV 1、DSV 2 = 書き込み / 読み取り専用）
    {
        D3D12_DESCRIPTOR_HEAP_DESC rh{}; rh.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV; rh.NumDescriptors = 1;
        D3D12_DESCRIPTOR_HEAP_DESC dh{}; dh.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV; dh.NumDescriptors = 2;
        if (FAILED(dev->CreateDescriptorHeap(&rh, IID_PPV_ARGS(&m_rtvHeap))) || FAILED(dev->CreateDescriptorHeap(&dh, IID_PPV_ARGS(&m_dsvHeap)))) return false;
        m_rtv = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
        m_dsv = m_dsvHeap->GetCPUDescriptorHandleForHeapStart();
        const u32 inc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
        m_dsvRo = m_dsv; m_dsvRo.ptr += inc;
    }
    m_colorSrv = heap->AllocateIndex(); m_minmaxSrv = heap->AllocateIndex(); m_minmaxUav = heap->AllocateIndex();
    if (m_colorSrv == kNone || m_minmaxSrv == kNone || m_minmaxUav == kNone) return false;
    // 縁のカウンタ
    if (!MakeBuffer(dev, D3D12_HEAP_TYPE_DEFAULT, 16, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON, m_edge)) return false;
    if (!MakeBuffer(dev, D3D12_HEAP_TYPE_UPLOAD, 16, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ, m_edgeZero)) return false;
    {
        void* m = nullptr; const D3D12_RANGE none{0, 0};
        if (FAILED(m_edgeZero->Map(0, &none, &m))) return false;
        std::memset(m, 0, 16);
        m_edgeZero->Unmap(0, nullptr);
    }
    for (int i = 0; i < 4; ++i)
    {
        if (!MakeBuffer(dev, D3D12_HEAP_TYPE_READBACK, 16, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST, m_edgeRb[i])) return false;
        void* m = nullptr;
        if (FAILED(m_edgeRb[i]->Map(0, nullptr, &m))) return false;
        m_edgeRbMapped[i] = static_cast<u32*>(m);
        std::memset(m, 0, 16);
    }
    m_edgeState = D3D12_RESOURCE_STATE_COMMON;
    m_vram = 16;
    m_ready = false;   // 資源（RT）は Resize で作る
    return true;
}

void LowRes::CreatePsos(ID3D12Device* dev)   // 裏のスレッド
{
    const std::wstring dir = PathResolver::ShaderDirW();
    auto csb = ShaderCompiler::LoadFromFile(dir + L"VfxLowResDepth_CS.cso");
    auto vsb = ShaderCompiler::LoadFromFile(dir + L"VfxLowResFs_VS.cso");
    auto dwb = ShaderCompiler::LoadFromFile(dir + L"VfxLowResDepthWrite_PS.cso");
    auto cpb = ShaderCompiler::LoadFromFile(dir + L"VfxLowResComposite_PS.cso");
    auto cvb = ShaderCompiler::LoadFromFile(dir + L"VfxLowResCoverage_PS.cso");
    if (csb.GetSize() == 0 || vsb.GetSize() == 0 || dwb.GetSize() == 0 || cpb.GetSize() == 0 || cvb.GetSize() == 0)
    {
        Logger::Warn("UnoFX: 半解像度の合成のシェーダを読めない（Shaders を先にビルド）。全解像度で描く");
        return;
    }
    {
        D3D12_COMPUTE_PIPELINE_STATE_DESC c{};
        c.pRootSignature = m_rs.Get(); c.CS = { csb.GetData(), csb.GetSize() };
        m_psoReduce = MakePso(dev, c, "VfxLowRes");
    }
    D3D12_GRAPHICS_PIPELINE_STATE_DESC g{};
    g.pRootSignature = m_rs.Get();
    g.VS = { vsb.GetData(), vsb.GetSize() };
    g.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    g.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID; g.RasterizerState.CullMode = D3D12_CULL_MODE_NONE; g.RasterizerState.DepthClipEnable = TRUE;
    g.SampleMask = UINT_MAX; g.SampleDesc = {1, 0};
    // 半解像度の D32 を最大の深度で書く（RT なし。深度は常に書く）
    {
        D3D12_GRAPHICS_PIPELINE_STATE_DESC d = g;
        d.PS = { dwb.GetData(), dwb.GetSize() };
        d.NumRenderTargets = 0;
        d.DSVFormat = kDepthFormat;
        d.DepthStencilState.DepthEnable = TRUE;
        d.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
        d.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        m_psoDepthWrite = MakePso(dev, d, "VfxLowRes");
    }
    // 合成: scene * T + C（出力 = (C, T)。SrcBlend ONE / DestBlend SRC_ALPHA）。シーンの α は変えない
    {
        D3D12_GRAPHICS_PIPELINE_STATE_DESC d = g;
        d.PS = { cpb.GetData(), cpb.GetSize() };
        d.NumRenderTargets = 1; d.RTVFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
        auto& rt = d.BlendState.RenderTarget[0];
        rt.BlendEnable = TRUE;
        rt.SrcBlend = D3D12_BLEND_ONE; rt.DestBlend = D3D12_BLEND_SRC_ALPHA; rt.BlendOp = D3D12_BLEND_OP_ADD;
        rt.SrcBlendAlpha = D3D12_BLEND_ZERO; rt.DestBlendAlpha = D3D12_BLEND_ONE; rt.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        rt.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        m_psoComposite = MakePso(dev, d, "VfxLowRes");
    }
    // 反応マスクへの被覆: R8、MAX のブレンド
    {
        D3D12_GRAPHICS_PIPELINE_STATE_DESC d = g;
        d.PS = { cvb.GetData(), cvb.GetSize() };
        d.NumRenderTargets = 1; d.RTVFormats[0] = DXGI_FORMAT_R8_UNORM;
        auto& rt = d.BlendState.RenderTarget[0];
        rt.BlendEnable = TRUE;
        rt.SrcBlend = D3D12_BLEND_ONE; rt.DestBlend = D3D12_BLEND_ONE; rt.BlendOp = D3D12_BLEND_OP_MAX;
        rt.SrcBlendAlpha = D3D12_BLEND_ONE; rt.DestBlendAlpha = D3D12_BLEND_ONE; rt.BlendOpAlpha = D3D12_BLEND_OP_MAX;
        rt.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        m_psoCoverage = MakePso(dev, d, "VfxLowRes");
    }
    // refine の、縁の画素を選ぶ版と、そこを飛ばす合成
    {
        const auto mk = ShaderCompiler::LoadFromFile(dir + L"VfxLowResMask_PS.cso"),
                   cp = ShaderCompiler::LoadFromFile(dir + L"VfxLowResComposite_PS.cso");
        g = {};
        g.pRootSignature = m_rs.Get();
        g.VS = { vsb.GetData(), vsb.GetSize() }; g.PS = { mk.GetData(), mk.GetSize() };
        g.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        g.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID; g.RasterizerState.CullMode = D3D12_CULL_MODE_NONE; g.RasterizerState.DepthClipEnable = TRUE;
        g.SampleMask = UINT_MAX; g.SampleDesc = {1, 0};
        g.DSVFormat = kDepthFormat;
        g.DepthStencilState.DepthEnable = TRUE;
        g.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
        g.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        m_psoMask = MakePso(dev, g, "VfxLowRes");
        g.PS = { cp.GetData(), cp.GetSize() };
        g.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
        g.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_GREATER;
        g.NumRenderTargets = 1; g.RTVFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
        auto& rt = g.BlendState.RenderTarget[0];
        rt.BlendEnable = TRUE;
        rt.SrcBlend = D3D12_BLEND_ONE; rt.DestBlend = D3D12_BLEND_SRC_ALPHA; rt.BlendOp = D3D12_BLEND_OP_ADD;
        rt.SrcBlendAlpha = D3D12_BLEND_ZERO; rt.DestBlendAlpha = D3D12_BLEND_ONE; rt.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        rt.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        m_psoCompositeMasked = MakePso(dev, g, "VfxLowRes");
    }
}

void LowRes::ReleaseLevels()
{
    if (m_levels[0].Empty()) return;
    for (LeveledTexture& l : m_levels) l.Reset();
    m_color.Reset(); m_minmax.Reset(); m_depth.Reset();
    m_colorSrv = m_baseSrv[0]; m_minmaxSrv = m_baseSrv[1]; m_minmaxUav = m_baseSrv[2];
    m_ready = false; m_hasFrame = false;
}

bool LowRes::Resize(ID3D12Device* dev, DescriptorHeap* heap, u32 fullW, u32 fullH, bool wait)
{
    if (!m_created) Create(dev, heap);
    if (wait) PsoQueue::Get().Wait(m_job);
    if (!m_job || !m_job->Done()) return false;
    if (!m_edgeRbMapped[3] || !m_psoDepthWrite || !m_psoComposite || !m_psoCoverage || !m_psoReduce || !m_rtvHeap || fullW == 0 || fullH == 0) return false;
    const bool leveled = reslevel::Active();
    if (m_ready && m_fullW == fullW && m_fullH == fullH && leveled == !m_levels[0].Empty()) return true;
    m_ready = false;
    const u32 w = lowres::HalfDim(fullW), h = lowres::HalfDim(fullH);
    ComPtr<ID3D12Resource>* const old[] = { &m_color, &m_minmax, &m_depth };
    if (!m_levels[0].Empty() && !leveled)   // 動的解像度をやめた: 元の番号と従来の確保へ戻る
        ReleaseLevels();
    if (m_levels[0].Empty())
    {
        for (ComPtr<ID3D12Resource>* r : old)
            if (*r) DeferredRelease::Defer(std::move(*r), nullptr);
        if (leveled) { m_baseSrv[0] = m_colorSrv; m_baseSrv[1] = m_minmaxSrv; m_baseSrv[2] = m_minmaxUav; }
    }
    bool created[3] = {true, true, true};
    const D3D12_RESOURCE_STATES leaving[3] = { m_colorState, m_minmaxState, m_depthState };
    u32 slot = 0;   // tex() を呼ぶ順（color / minmax / depth）
    const D3D12_HEAP_PROPERTIES hp = Heap(D3D12_HEAP_TYPE_DEFAULT);
    auto tex = [&](DXGI_FORMAT fmt, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES init, const D3D12_CLEAR_VALUE* cv, ComPtr<ID3D12Resource>& out) -> bool
    {
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = w; d.Height = h; d.DepthOrArraySize = 1; d.MipLevels = 1;
        d.Format = fmt; d.SampleDesc = {1, 0}; d.Flags = flags;
        if (leveled)
        {
            const u32 k = slot++;
            LeveledTexture::Entry* e = m_levels[k].Use(dev, d, cv, init, leaving[k], heap, k == 0 ? 1u : k == 1 ? 2u : 0u, created[k]);
            if (!e) return false;
            out = e->res;
            if (k == 0) m_colorSrv = e->desc;
            if (k == 1) { m_minmaxSrv = e->desc; m_minmaxUav = e->desc + 1; }
            return true;
        }
        return SUCCEEDED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, init, cv, IID_PPV_ARGS(&out)));
    };
    D3D12_CLEAR_VALUE ccv{}; ccv.Format = kColorFormat; ccv.Color[3] = 1.0f;
    D3D12_CLEAR_VALUE dcv{}; dcv.Format = kDepthFormat; dcv.DepthStencil.Depth = 1.0f;
    if (!tex(kColorFormat, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &ccv, m_color) ||
        !tex(DXGI_FORMAT_R16G16_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr, m_minmax) ||
        !tex(kDepthFormat, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL, D3D12_RESOURCE_STATE_DEPTH_READ, &dcv, m_depth))
    {
        m_color.Reset(); m_minmax.Reset(); m_depth.Reset();
        Logger::Warn("UnoFX: 半解像度の RT を作れない（{}x{}）。全解像度で描く", w, h);
        return false;
    }
    m_colorState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    m_minmaxState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    m_depthState = D3D12_RESOURCE_STATE_DEPTH_READ;
    dev->CreateRenderTargetView(m_color.Get(), nullptr, m_rtv);
    {
        D3D12_DEPTH_STENCIL_VIEW_DESC dv{}; dv.Format = kDepthFormat; dv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
        dev->CreateDepthStencilView(m_depth.Get(), &dv, m_dsv);
        dv.Flags = D3D12_DSV_FLAG_READ_ONLY_DEPTH;
        dev->CreateDepthStencilView(m_depth.Get(), &dv, m_dsvRo);
    }
    {
        D3D12_SHADER_RESOURCE_VIEW_DESC sv{}; sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D; sv.Texture2D.MipLevels = 1;
        sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        sv.Format = kColorFormat;
        if (created[0]) dev->CreateShaderResourceView(m_color.Get(), &sv, heap->GetCpuHandle(m_colorSrv));
        sv.Format = DXGI_FORMAT_R16G16_FLOAT;
        if (created[1]) dev->CreateShaderResourceView(m_minmax.Get(), &sv, heap->GetCpuHandle(m_minmaxSrv));
        D3D12_UNORDERED_ACCESS_VIEW_DESC uv{}; uv.Format = DXGI_FORMAT_R16G16_FLOAT; uv.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        if (created[1]) dev->CreateUnorderedAccessView(m_minmax.Get(), nullptr, &uv, heap->GetCpuHandle(m_minmaxUav));
    }
    m_w = w; m_h = h; m_fullW = fullW; m_fullH = fullH;
    m_vram = 16 + u64(w) * h * (8 + 4 + 4);
    m_hasFrame = false;
    m_ready = true;
    return true;
}

void LowRes::Transition(ID3D12GraphicsCommandList* cmd, ID3D12Resource* r, D3D12_RESOURCE_STATES& cur, D3D12_RESOURCE_STATES to)
{
    if (cur == to) return;
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = r; b.Transition.StateBefore = cur; b.Transition.StateAfter = to;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    cmd->ResourceBarrier(1, &b);
    cur = to;
}

void LowRes::SetCommon(ID3D12GraphicsCommandList* cmd, DescriptorHeap* heap, const Params& p, u32 w, u32 h)
{
    (void)heap;
    LowResCB cb{};
    cb.d0[0] = p.projA; cb.d0[1] = p.projB; cb.d0[2] = p.ortho ? 1.0f : 0.0f; cb.d0[3] = p.coverageScale;
    cb.i0[0] = p.fullDepthSrv; cb.i0[1] = m_colorSrv; cb.i0[2] = m_minmaxSrv; cb.i0[3] = m_minmaxUav;
    cb.dims[0] = float(p.fullW); cb.dims[1] = float(p.fullH); cb.dims[2] = float(m_w); cb.dims[3] = float(m_h);
    cb.i1[0] = p.countEdges ? 1u : 0u;
    std::memcpy(&cb.i1[1], &p.smoothFar, sizeof(float));
    std::memcpy(&cb.i1[2], &p.refine, sizeof(float));
    const D3D12_VIEWPORT vp{0.0f, 0.0f, float(w), float(h), 0.0f, 1.0f};
    const D3D12_RECT sc{0, 0, LONG(w), LONG(h)};
    cmd->RSSetViewports(1, &vp);
    cmd->RSSetScissorRects(1, &sc);
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    cmd->SetGraphicsRoot32BitConstants(0, 16, &cb, 0);
    cmd->SetGraphicsRootUnorderedAccessView(1, m_edge->GetGPUVirtualAddress());
}

void LowRes::ReduceDepth(ID3D12GraphicsCommandList* cmd, DescriptorHeap* heap, const Params& p)
{
    if (!m_ready) return;
    ID3D12DescriptorHeap* heaps[] = { heap->GetHeap() };
    cmd->SetDescriptorHeaps(1, heaps);
    // 1) 最小 / 最大の線形深度（CS）
    Transition(cmd, m_minmax.Get(), m_minmaxState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    {
        LowResCB cb{};
        cb.d0[0] = p.projA; cb.d0[1] = p.projB; cb.d0[2] = p.ortho ? 1.0f : 0.0f;
        cb.i0[0] = p.fullDepthSrv; cb.i0[1] = m_colorSrv; cb.i0[2] = m_minmaxSrv; cb.i0[3] = m_minmaxUav;
        cb.dims[0] = float(p.fullW); cb.dims[1] = float(p.fullH); cb.dims[2] = float(m_w); cb.dims[3] = float(m_h);
        cmd->SetComputeRootSignature(m_rs.Get());
        cmd->SetPipelineState(m_psoReduce.Get());
        cmd->SetComputeRoot32BitConstants(0, 16, &cb, 0);
        cmd->Dispatch((m_w + 7) / 8, (m_h + 7) / 8, 1);
    }
    Transition(cmd, m_minmax.Get(), m_minmaxState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    // 2) 最大の NDC 深度で半解像度の D32 を作る
    Transition(cmd, m_depth.Get(), m_depthState, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    cmd->OMSetRenderTargets(0, nullptr, FALSE, &m_dsv);
    cmd->SetGraphicsRootSignature(m_rs.Get());
    cmd->SetPipelineState(m_psoDepthWrite.Get());
    SetCommon(cmd, heap, p, m_w, m_h);
    cmd->DrawInstanced(3, 1, 0, 0);
    Transition(cmd, m_depth.Get(), m_depthState, D3D12_RESOURCE_STATE_DEPTH_READ);
}

void LowRes::BeginHalf(ID3D12GraphicsCommandList* cmd)
{
    Transition(cmd, m_color.Get(), m_colorState, D3D12_RESOURCE_STATE_RENDER_TARGET);
    const float clear[4] = { 0.0f, 0.0f, 0.0f, 1.0f };   // C = 0、T = 1
    cmd->ClearRenderTargetView(m_rtv, clear, 0, nullptr);
    cmd->OMSetRenderTargets(1, &m_rtv, FALSE, &m_dsvRo);
    const D3D12_VIEWPORT vp{0.0f, 0.0f, float(m_w), float(m_h), 0.0f, 1.0f};
    const D3D12_RECT sc{0, 0, LONG(m_w), LONG(m_h)};
    cmd->RSSetViewports(1, &vp);
    cmd->RSSetScissorRects(1, &sc);
}

void LowRes::EndHalf(ID3D12GraphicsCommandList* cmd)
{
    Transition(cmd, m_color.Get(), m_colorState, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    m_hasFrame = true;
}

bool LowRes::MarkEdges(ID3D12GraphicsCommandList* cmd, DescriptorHeap* heap, const Params& p)
{
    if (!m_ready || m_maskFailed || p.refine <= 0.0f) return false;
    ComPtr<ID3D12Device> dev;
    if (FAILED(cmd->GetDevice(IID_PPV_ARGS(&dev)))) return false;
    if (!m_maskHeap)
    {
        m_maskFailed = true;
        if (!m_psoMask || !m_psoCompositeMasked) return false;
        D3D12_DESCRIPTOR_HEAP_DESC dh{}; dh.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV; dh.NumDescriptors = 1;
        if (FAILED(dev->CreateDescriptorHeap(&dh, IID_PPV_ARGS(&m_maskHeap)))) return false;
        m_maskDsv = m_maskHeap->GetCPUDescriptorHandleForHeapStart();
        m_maskFailed = false;
    }
    if (p.fullW > m_maskW || p.fullH > m_maskH)   // 大きい方へだけ作り直す（動的解像度で毎フレーム作らない）
    {
        const u32 w = std::max(p.fullW, m_maskW), h = std::max(p.fullH, m_maskH);
        const D3D12_HEAP_PROPERTIES hp = Heap(D3D12_HEAP_TYPE_DEFAULT);
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = w; d.Height = h; d.DepthOrArraySize = 1; d.MipLevels = 1;
        d.Format = kDepthFormat; d.SampleDesc = {1, 0}; d.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL | D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;
        D3D12_CLEAR_VALUE cv{}; cv.Format = kDepthFormat;   // 0 で消す
        if (m_mask) DeferredRelease::DeferObject(m_mask);
        if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_DEPTH_WRITE, &cv, IID_PPV_ARGS(&m_mask))))
        {
            m_maskFailed = true; m_maskBytes = 0;
            Logger::Warn("UnoFX: 縁の描き直しのマスク {}x{} を作れない。半解像度のまま合成する", w, h);
            return false;
        }
        m_mask->SetName(L"UnoFX edge mask");
        dev->CreateDepthStencilView(m_mask.Get(), nullptr, m_maskDsv);
        m_maskW = w; m_maskH = h; m_maskBytes = u64(w) * h * 4;
    }
    const D3D12_RECT rc{0, 0, LONG(p.fullW), LONG(p.fullH)};
    cmd->ClearDepthStencilView(m_maskDsv, D3D12_CLEAR_FLAG_DEPTH, 0.0f, 0, 1, &rc);
    ID3D12DescriptorHeap* heaps[] = { heap->GetHeap() };
    cmd->SetDescriptorHeaps(1, heaps);
    cmd->OMSetRenderTargets(0, nullptr, FALSE, &m_maskDsv);
    cmd->SetGraphicsRootSignature(m_rs.Get());
    cmd->SetPipelineState(m_psoMask.Get());
    Transition(cmd, m_edge.Get(), m_edgeState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    SetCommon(cmd, heap, p, p.fullW, p.fullH);
    cmd->DrawInstanced(3, 1, 0, 0);
    return true;
}

void LowRes::Composite(ID3D12GraphicsCommandList* cmd, DescriptorHeap* heap, D3D12_CPU_DESCRIPTOR_HANDLE sceneRtv, const Params& p)
{
    if (!m_ready) return;
    ID3D12DescriptorHeap* heaps[] = { heap->GetHeap() };
    cmd->SetDescriptorHeaps(1, heaps);
    const bool count = p.countEdges;
    if (count)
    {
        Transition(cmd, m_edge.Get(), m_edgeState, D3D12_RESOURCE_STATE_COPY_DEST);
        cmd->CopyBufferRegion(m_edge.Get(), 0, m_edgeZero.Get(), 0, 4);
        Transition(cmd, m_edge.Get(), m_edgeState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    }
    const bool masked = p.refine > 0.0f && m_psoCompositeMasked && m_mask;
    cmd->OMSetRenderTargets(1, &sceneRtv, FALSE, masked ? &m_maskDsv : nullptr);
    cmd->SetGraphicsRootSignature(m_rs.Get());
    cmd->SetPipelineState(masked ? m_psoCompositeMasked.Get() : m_psoComposite.Get());
    Params q = p;
    SetCommon(cmd, heap, q, p.fullW, p.fullH);
    if (masked)   // 三角形の深度を 0.5 にして、GREATER = 選ばれていない（0 の）画素だけに描く
    {
        const D3D12_VIEWPORT vp{0.0f, 0.0f, float(p.fullW), float(p.fullH), 0.5f, 0.5f};
        cmd->RSSetViewports(1, &vp);
    }
    if (!count)
    {
        // カウンタの UAV は使わないが、ルートの UAV には有効なアドレスが要る（読み書きしない）
        Transition(cmd, m_edge.Get(), m_edgeState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    }
    cmd->DrawInstanced(3, 1, 0, 0);
    if (count)
    {
        const u32 slot = m_edgeWrite % 4u;
        Transition(cmd, m_edge.Get(), m_edgeState, D3D12_RESOURCE_STATE_COPY_SOURCE);
        cmd->CopyBufferRegion(m_edgeRb[slot].Get(), 0, m_edge.Get(), 0, 4);
        m_edgeFramePixels = p.fullW * p.fullH;
        ++m_edgeWrite;
        m_edgeWritten = std::min(m_edgeWritten + 1u, 4u);
    }
}

void LowRes::CoverageUpsample(ID3D12GraphicsCommandList* cmd, DescriptorHeap* heap, D3D12_CPU_DESCRIPTOR_HANDLE r8Rtv, const Params& p)
{
    if (!m_ready || !m_hasFrame) return;
    ID3D12DescriptorHeap* heaps[] = { heap->GetHeap() };
    cmd->SetDescriptorHeaps(1, heaps);
    Transition(cmd, m_edge.Get(), m_edgeState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    cmd->OMSetRenderTargets(1, &r8Rtv, FALSE, nullptr);
    cmd->SetGraphicsRootSignature(m_rs.Get());
    cmd->SetPipelineState(m_psoCoverage.Get());
    Params q = p; q.countEdges = false;
    SetCommon(cmd, heap, q, p.fullW, p.fullH);
    cmd->DrawInstanced(3, 1, 0, 0);
}

float LowRes::PollEdgePct()
{
    // 4 回ぶん溜まってから、いちばん古い枠（3 回前に書いた枠）を読む
    if (m_edgeWritten >= 4 && m_edgeFramePixels > 0)
    {
        const u32 slot = m_edgeWrite % 4u;   // 次に書く枠 = いちばん古い
        const u32 n = m_edgeRbMapped[slot] ? m_edgeRbMapped[slot][0] : 0u;
        m_edgePct = 100.0f * float(n) / float(m_edgeFramePixels);
    }
    return m_edgePct;
}

} // namespace dx12e::vfx
