#include "renderer/vfx/VfxScreenPass.h"
#include "renderer/vfx/VfxRuntime.h"

#include <algorithm>
#include <stdexcept>
#include <string>
#include <vector>

#include "core/Logger.h"
#include "core/PathResolver.h"
#include "graphics/DeferredRelease.h"
#include "graphics/DescriptorHeap.h"
#include "graphics/GpuMarker.h"
#include "graphics/GpuTimer.h"
#include "renderer/vfx/VfxScreenMath.h"
#include "resource/ShaderCompiler.h"

using Microsoft::WRL::ComPtr;

namespace dx12e::vfx
{
namespace
{
// shaders/vfx/VfxScreen.hlsl の ScreenCB と一致させること
struct ScreenCB
{
    float move[4];     // xy = ずらす量, z = 傾き, w = 縦横比（幅 / 高さ）
    float radial[4];   // xy = 中心の uv, z = 放射ぼけ, w = 色ずれ
    float flash[4];    // rgb = 重ねる色, w = 元の絵を残す割合
    float misc[4];     // x = 暗転, y = 高さ（px）, z = 揺れの間の拡大
    u32   src[4];      // x = 写しの SRV
};
constexpr u32 kDwords = sizeof(ScreenCB) / 4;

// 2 つの遷移を 1 回で出す（GPU の待ちが 1 回で済む）
void Barriers(ID3D12GraphicsCommandList* cmd, ID3D12Resource* color, D3D12_RESOURCE_STATES colorFrom, D3D12_RESOURCE_STATES colorTo,
              ID3D12Resource* copy, D3D12_RESOURCE_STATES copyFrom, D3D12_RESOURCE_STATES copyTo)
{
    D3D12_RESOURCE_BARRIER b[2]{};
    for (auto& x : b) { x.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; x.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES; }
    b[0].Transition.pResource = color; b[0].Transition.StateBefore = colorFrom; b[0].Transition.StateAfter = colorTo;
    b[1].Transition.pResource = copy;  b[1].Transition.StateBefore = copyFrom;  b[1].Transition.StateAfter = copyTo;
    cmd->ResourceBarrier(2, b);
}
} // namespace

ScreenPass::~ScreenPass()
{
    for (auto& kv : m_pso) PsoQueue::Get().Wait(kv.second.job);
    // 記述子は返さない（VfxSystem のデストラクタと同じ理由: SRV ヒープは先に破棄済み）
    DeferredRelease::DeferObject(m_copy);
    DeferredRelease::DeferObject(m_rs);
    for (auto& kv : m_pso) DeferredRelease::DeferObject(kv.second.pso);
}

bool ScreenPass::Prepare(ID3D12Device* dev, DXGI_FORMAT target)
{
    if (!m_rs)
    {
        D3D12_ROOT_PARAMETER p{};
        p.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        p.Constants.Num32BitValues = kDwords;
        p.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        D3D12_STATIC_SAMPLER_DESC s{};
        s.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        s.AddressU = s.AddressV = s.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;   // 外は読まない（揺れは ShakeZoom、放射ぼけと色ずれは KeepInside が収める）
        s.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        s.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        D3D12_ROOT_SIGNATURE_DESC d{};
        d.NumParameters = 1; d.pParameters = &p; d.NumStaticSamplers = 1; d.pStaticSamplers = &s;
        d.Flags = D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED;
        if (!MakeRootSignature(dev, d, m_rs)) return false;
    }
    if (m_pso.count(target)) return true;
    Pso& out = m_pso[target];
    out.job = PsoQueue::Get().Submit([&out, rs = m_rs, dev = ComPtr<ID3D12Device>(dev), target]
    {
        std::vector<u8> vs, ps;
        try
        {
            const std::wstring dir = PathResolver::ShaderDirW();
            vs = ShaderCompiler::LoadFromFile(dir + L"VfxScreen_VS.cso").data;
            ps = ShaderCompiler::LoadFromFile(dir + L"VfxScreen_PS.cso").data;
        }
        catch (const std::exception&) { return; }
        if (vs.empty() || ps.empty()) return;
        D3D12_GRAPHICS_PIPELINE_STATE_DESC g{};
        g.pRootSignature = rs.Get();
        g.VS = { vs.data(), vs.size() };
        g.PS = { ps.data(), ps.size() };
        g.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        g.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        g.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        g.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_RED | D3D12_COLOR_WRITE_ENABLE_GREEN | D3D12_COLOR_WRITE_ENABLE_BLUE;
        g.SampleMask = UINT_MAX;
        g.NumRenderTargets = 1;
        g.RTVFormats[0] = target;
        g.SampleDesc = {1, 0};
        out.pso = MakePso(dev.Get(), g, "VfxScreen");
    }, true);
    return true;
}

bool ScreenPass::Ensure(StageCtx& ctx, ID3D12Device* dev, const D3D12_RESOURCE_DESC& target, u32 w, u32 h)
{
    if (m_copy && m_w == w && m_h == h && m_copyFmt == target.Format) return true;
    // 大きさが変わったら番号も取り直す（前の番号は、まだ流れているフレームが読む）
    if (m_copy)
    {
        DeferredRelease::DeferObject(m_copy);
        DeferredRelease::Defer([](u64 heap, u32 index, u32) { reinterpret_cast<DescriptorHeap*>(static_cast<uintptr_t>(heap))->Free(index); },
                               static_cast<u64>(reinterpret_cast<uintptr_t>(ctx.descriptors)), m_srv, 0u);
    }
    m_vram = 0;
    m_srv = ctx.descriptors->AllocateIndex();
    if (m_srv == 0xFFFFFFFFu) return false;
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = w; d.Height = h; d.DepthOrArraySize = 1; d.MipLevels = 1;
    d.Format = target.Format; d.SampleDesc = {1, 0};
    if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(&m_copy)))) return false;
    m_copy->SetName(L"UnoFX Screen copy");
    dev->CreateShaderResourceView(m_copy.Get(), nullptr, ctx.descriptors->GetCpuHandle(m_srv));
    m_w = w; m_h = h; m_copyFmt = target.Format;
    m_vram = dev->GetResourceAllocationInfo(0, 1, &d).SizeInBytes;
    return true;
}

void ScreenPass::Draw(StageCtx& ctx, const ScreenState& s)
{
    if (m_failed || !s.Visible() || !ctx.primary || !ctx.sceneColor || ctx.sceneRtv.ptr == 0 || !ctx.descriptors) return;
    const D3D12_RESOURCE_DESC target = ctx.sceneColor->GetDesc();
    const u32 tw = static_cast<u32>(target.Width), th = target.Height;
    const u32 x0 = ctx.vpW ? ctx.vpLeft : 0u, y0 = ctx.vpW ? ctx.vpTop : 0u;
    if (x0 >= tw || y0 >= th) return;
    const u32 w = (std::min)(ctx.vpW ? ctx.vpW : tw, tw - x0), h = (std::min)(ctx.vpW ? ctx.vpH : th, th - y0);
    if (w == 0 || h == 0) return;
    ComPtr<ID3D12Device> dev;
    const bool asked = SUCCEEDED(ctx.cmd->GetDevice(IID_PPV_ARGS(&dev))) && Prepare(dev.Get(), target.Format);
    if (asked)
    {
        const PsoQueue::Handle& job = m_pso[target.Format].job;
        if (Runtime::Get().WaitGpu()) PsoQueue::Get().Wait(job);
        if (!job->Done()) return;
    }
    if (!asked || !m_pso[target.Format].pso || !Ensure(ctx, dev.Get(), target, w, h))
    {
        m_failed = true;
        Logger::Error("UnoFX: 画面の反応（screen）のパスを作れない（VfxScreen_VS / PS.cso とメモリを確認）。揺れや閃光は出ない");
        return;
    }
    ID3D12GraphicsCommandList* cmd = ctx.cmd;
    GpuScope scope(cmd, ctx.timer, GpuTimer::LensFx);
    // このステージの sceneColor は、呼び出し側が RENDER_TARGET で渡し、RENDER_TARGET のまま受け取る（遷移の口は無い）
    Barriers(cmd, ctx.sceneColor, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE,
             m_copy.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
    D3D12_TEXTURE_COPY_LOCATION to{}, from{};
    to.pResource = m_copy.Get();     to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    from.pResource = ctx.sceneColor; from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    const D3D12_BOX box{x0, y0, 0, x0 + w, y0 + h, 1};
    cmd->CopyTextureRegion(&to, 0, 0, 0, &from, &box);
    Barriers(cmd, ctx.sceneColor, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET,
             m_copy.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

    ScreenCB cb{};
    cb.move[0] = s.shake[0]; cb.move[1] = s.shake[1]; cb.move[2] = s.roll; cb.move[3] = static_cast<float>(w) / static_cast<float>(h);
    cb.radial[0] = s.center[0]; cb.radial[1] = s.center[1]; cb.radial[2] = s.blur; cb.radial[3] = s.chroma;
    cb.flash[0] = s.flash[0]; cb.flash[1] = s.flash[1]; cb.flash[2] = s.flash[2]; cb.flash[3] = s.flashKeep;
    cb.misc[0] = s.dark; cb.misc[1] = static_cast<float>(h); cb.misc[2] = ShakeZoom(s, cb.move[3]);
    cb.src[0] = m_srv;
    ID3D12DescriptorHeap* heaps[] = { ctx.descriptors->GetHeap() };
    cmd->SetDescriptorHeaps(1, heaps);
    cmd->SetGraphicsRootSignature(m_rs.Get());
    cmd->SetPipelineState(m_pso[target.Format].pso.Get());
    cmd->SetGraphicsRoot32BitConstants(0, kDwords, &cb, 0);
    cmd->OMSetRenderTargets(1, &ctx.sceneRtv, FALSE, nullptr);
    const D3D12_VIEWPORT vp{static_cast<float>(x0), static_cast<float>(y0), static_cast<float>(w), static_cast<float>(h), 0.0f, 1.0f};
    const D3D12_RECT sc{static_cast<LONG>(x0), static_cast<LONG>(y0), static_cast<LONG>(x0 + w), static_cast<LONG>(y0 + h)};
    cmd->RSSetViewports(1, &vp);
    cmd->RSSetScissorRects(1, &sc);
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    cmd->DrawInstanced(3, 1, 0, 0);
}

} // namespace dx12e::vfx
