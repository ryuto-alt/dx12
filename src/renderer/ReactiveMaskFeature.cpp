// ReactiveMaskFeature の本体（W2-BD-B2）。設計は ReactiveMaskFeature.h。
#include "renderer/ReactiveMaskFeature.h"

#include <algorithm>
#include <cstring>

#include "core/Assert.h"
#include "core/Logger.h"
#include "core/PathResolver.h"
#include "graphics/DescriptorHeap.h"
#include "graphics/DeferredRelease.h"
#include "graphics/GpuTimer.h"
#include "graphics/ResolutionLevels.h"
#include "renderer/StagePriority.h"
#include "renderer/TaaPass.h"
#include "renderer/TaauMath.h"
#include "renderer/vfx/VfxCoverage.h"
#include "resource/ShaderCompiler.h"

namespace dx12e
{
namespace
{
using Microsoft::WRL::ComPtr;

ReactiveHost g_host;
class Impl;
Impl* g_instance = nullptr;

struct Tex
{
    ComPtr<ID3D12Resource> res;
    u32 srv = DescriptorHeap::kInvalidIndex;
    u32 uav = DescriptorHeap::kInvalidIndex;
    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
};

void Barrier(ID3D12GraphicsCommandList* cmd, Tex& t, D3D12_RESOURCE_STATES to)
{
    if (!t.res || t.state == to) return;
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = t.res.Get(); b.Transition.StateBefore = t.state; b.Transition.StateAfter = to;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    cmd->ResourceBarrier(1, &b);
    t.state = to;
}

constexpr D3D12_RESOURCE_STATES kRead = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

class Impl final : public ReactiveMaskFeature
{
public:
    Impl() { g_instance = this; }
    ~Impl() override
    {
        if (g_instance == this) g_instance = nullptr;
        // SRV ヒープは Application の終了処理で先に破棄済み（VfxSystem と同じ。記述子は返さない）。
        if (m_pre.res) DeferredRelease::Defer(std::move(m_pre.res), nullptr);
        if (m_mask.res) DeferredRelease::Defer(std::move(m_mask.res), nullptr);
    }

    const char* Name() const override { return "ReactiveMask"; }
    StageMask Stages() const override
    {
        return StageBit(Stage::BeforeShadows) | StageBit(Stage::BeforeParticles) | StageBit(Stage::BeforeTemporal);
    }
    i32 Priority(Stage s) const override
    {
        switch (s)
        {
        case Stage::BeforeParticles:  return stage_priority::kBeforeParticles_BdB.lo;
        case Stage::AfterTranslucent: return stage_priority::kAfterTranslucent_BdB.lo;
        default:                      return stage_priority::kDefault_BdB.lo;
        }
    }

    // 判定。コマンドは記録しない軽い関数（フレームごとに数回呼ばれる）。
    bool Active(Stage s) const override
    {
        ReactiveFrame f;
        if (!Query(f)) return false;
        switch (s)
        {
        case Stage::BeforeShadows:    return V2Resolve(f);
        // BeforeTemporal はポストの中（GpuTimer::PostFX の内側）。マスクの書きはここで行い、Reactive を PostFX の内数に収める。
        // m_maskReady が残っているフレームも呼ぶのは、古いマスクを落とすため（前フレームがマスクのフレームだった次の 1 回だけ）。
        case Stage::BeforeTemporal:   return V2Resolve(f) || m_maskReady || (Wanted(f) && m_copyDone);
        case Stage::BeforeParticles:  return Wanted(f);   // マスクの要らないフレームは何も記録しない（コスト 0）
        default:                      return false;
        }
    }

    void Record(Stage s, StageCtx& ctx) override
    {
        ReactiveFrame f;
        if (!Query(f)) return;
        switch (s)
        {
        case Stage::BeforeShadows:
            // primary でなければ無視される。TAAU は log2(内部 / 表示) + offset（DLSS の式より 0.5 段甘い）、TAA native は offset のみ。
            // DLSS のフレーム（f.dlss）と、DLSS の作成中に TAA へ縮退したフレームは f.taau=false なので native の値へ戻る（TAAU の値を持ち越さない）。
            if (V2Resolve(f))
                ctx.SetTexMipBias(f.taau ? upscale::TaauMipBias(ctx.internalW, ctx.outW, f.v2.mipBiasOffset) : f.v2.mipBiasOffset);
            break;
        case Stage::BeforeTemporal:
            m_maskReady = false;   // 前フレームのマスクを必ず落とす（DLSS/TAAU でも古いマスクを返さない）
            if (ctx.primary && Wanted(f) && m_copyDone) RecordMask(ctx, f);
            if (ctx.primary && f.taa && V2Resolve(f))
                f.taa->SetReactive(MaskGpu(), m_maskReady, ctx.depth);   // マスクが無いフレームも深度の口だけは渡す（v2 の CS が深度を読む）
            break;
        case Stage::BeforeParticles:
            if (ctx.primary && Wanted(f)) RecordCopy(ctx);
            break;
        default: break;
        }
    }

    u64 VramBytes() const override
    {
        return (m_pre.res ? u64(m_w) * m_h * 4 : 0) + (m_mask.res ? u64(m_w) * m_h : 0);
    }

    D3D12_GPU_DESCRIPTOR_HANDLE MaskGpu() const { return m_maskReady ? m_maskGpu : D3D12_GPU_DESCRIPTOR_HANDLE{}; }
    ReactiveStats GetStats() const
    {
        ReactiveStats st = m_stats;
        st.width = m_w; st.height = m_h; st.vramBytes = VramBytes(); st.maskReady = m_maskReady;
        return st;
    }

private:
    static bool Query(ReactiveFrame& f)
    {
        return g_host.query && g_host.query(g_host.user, f);
    }
    // v2 の解決（TaaPass::ResolveV2）が走るフレーム: TAA native（quality>=1）か TAAU（W2-BD-B7。quality に依らない）。DLSS は走らない。
    static bool V2Resolve(const ReactiveFrame& f) { return f.taaEnabled && !f.dlss && (f.taau || f.v2.quality >= 1); }
    // マスクを作るフレーム: ①TAA（v2）・TAAU・DLSS のどれか、③粒子が 1 つ以上。（②主ビューは Record で見る）
    static bool Wanted(const ReactiveFrame& f)
    {
        if (!f.taaEnabled || !f.v2.reactiveEnabled || !f.particlesAlive) return false;
        return f.dlss || f.taau || f.v2.quality >= 1;
    }

    bool Ensure(StageCtx& ctx)
    {
        if (!ctx.cmd || !ctx.descriptors || !ctx.sceneColor) return false;
        ComPtr<ID3D12Device> dev;
        if (FAILED(ctx.cmd->GetDevice(IID_PPV_ARGS(&dev)))) return false;
        if (!m_copyPso && !CreatePipelines(dev.Get())) return false;

        const u32 w = std::max(ctx.internalW, 1u), h = std::max(ctx.internalH, 1u);
        if (reslevel::Active())
        {
            if (m_w != w || m_h != h || m_preLevels.Empty())
            {
                if (!UseLevel(ctx, dev.Get(), w, h)) return false;
            }
        }
        else if (!m_preLevels.Empty())   // 動的解像度をやめた: 段階の組を手放して従来の確保へ戻る
        {
            ReleaseLevels();
        }
        if (!m_pre.res || m_w != w || m_h != h)
        {
            if (m_pre.res) DeferredRelease::Defer(std::move(m_pre.res), nullptr);
            if (m_mask.res) DeferredRelease::Defer(std::move(m_mask.res), nullptr);
            m_w = w; m_h = h;
            D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
            D3D12_RESOURCE_DESC d{};
            d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            d.Width = w; d.Height = h; d.DepthOrArraySize = 1; d.MipLevels = 1; d.SampleDesc = {1, 0};
            // pre: R11G11B10（UAV 書き）。mask: R8（RTV 書き）
            d.Format = DXGI_FORMAT_R11G11B10_FLOAT; d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
            if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&m_pre.res)))) return false;
            m_pre.state = D3D12_RESOURCE_STATE_COMMON;
            d.Format = DXGI_FORMAT_R8_UNORM; d.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
            D3D12_CLEAR_VALUE cv{}; cv.Format = DXGI_FORMAT_R8_UNORM;
            if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COMMON, &cv, IID_PPV_ARGS(&m_mask.res)))) return false;
            m_mask.state = D3D12_RESOURCE_STATE_COMMON;
            if (m_pre.srv == DescriptorHeap::kInvalidIndex) { m_pre.srv = ctx.descriptors->AllocateIndex(); m_pre.uav = ctx.descriptors->AllocateIndex(); }
            if (m_mask.srv == DescriptorHeap::kInvalidIndex) m_mask.srv = ctx.descriptors->AllocateIndex();
            D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
            sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D; sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; sv.Texture2D.MipLevels = 1;
            sv.Format = DXGI_FORMAT_R11G11B10_FLOAT;
            dev->CreateShaderResourceView(m_pre.res.Get(), &sv, ctx.descriptors->GetCpuHandle(m_pre.srv));
            D3D12_UNORDERED_ACCESS_VIEW_DESC uv{}; uv.Format = DXGI_FORMAT_R11G11B10_FLOAT; uv.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
            dev->CreateUnorderedAccessView(m_pre.res.Get(), nullptr, &uv, ctx.descriptors->GetCpuHandle(m_pre.uav));
            sv.Format = DXGI_FORMAT_R8_UNORM;
            dev->CreateShaderResourceView(m_mask.res.Get(), &sv, ctx.descriptors->GetCpuHandle(m_mask.srv));
            D3D12_RENDER_TARGET_VIEW_DESC rv{}; rv.Format = DXGI_FORMAT_R8_UNORM; rv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
            dev->CreateRenderTargetView(m_mask.res.Get(), &rv, m_rtv);
            m_maskGpu = ctx.descriptors->GetGpuHandle(m_mask.srv);
            m_sceneRes.Reset();   // 解像度が変わった = scene の SRV も作り直す
        }
        if (m_sceneRes.Get() != ctx.sceneColor)
        {
            if (reslevel::Active())
            {
                // 段階の切り替えのたびに scene のテクスチャが替わる。飛行中のフレームが読む記述子を書き換えないよう 4 本を順に使う。
                if (m_sceneRing == DescriptorHeap::kInvalidIndex) m_sceneRing = ctx.descriptors->AllocateBlock(4);
                if (m_sceneRing == DescriptorHeap::kInvalidIndex) return false;
                m_sceneRingPos = (m_sceneRingPos + 1) % 4;
                m_sceneSrvCur = m_sceneRing + m_sceneRingPos;
            }
            else
            {
                if (m_sceneSrv == DescriptorHeap::kInvalidIndex) m_sceneSrv = ctx.descriptors->AllocateIndex();
                m_sceneSrvCur = m_sceneSrv;
            }
            D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
            sv.Format = ctx.sceneColor->GetDesc().Format; sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; sv.Texture2D.MipLevels = 1;
            dev->CreateShaderResourceView(ctx.sceneColor, &sv, ctx.descriptors->GetCpuHandle(m_sceneSrvCur));
            m_sceneRes = ctx.sceneColor;
        }
        return m_pre.srv != DescriptorHeap::kInvalidIndex && m_sceneSrvCur != DescriptorHeap::kInvalidIndex && m_mask.srv != DescriptorHeap::kInvalidIndex;
    }

    void ReleaseLevels()
    {
        if (m_preLevels.Empty()) return;
        m_preLevels.Reset(); m_maskLevels.Reset();
        m_pre = Tex{}; m_mask = Tex{};
        m_sceneRes = nullptr;
        m_copyDone = false; m_maskReady = false;
    }

    // 動的解像度: pre / mask を今の段階の大きさへ替える（GPU を待たない。記述子は段階ごと）
    bool UseLevel(StageCtx& ctx, ID3D12Device* dev, u32 w, u32 h)
    {
        if (m_preLevels.Empty())   // 初回: 従来の確保を手放す
        {
            for (Tex* t : { &m_pre, &m_mask })
            {
                if (t->res) DeferredRelease::Defer(std::move(t->res), nullptr);
                if (t->srv != DescriptorHeap::kInvalidIndex) ctx.descriptors->Free(t->srv);
                if (t->uav != DescriptorHeap::kInvalidIndex) ctx.descriptors->Free(t->uav);
                *t = Tex{};
            }
        }
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        d.Width = w; d.Height = h; d.DepthOrArraySize = 1; d.MipLevels = 1; d.SampleDesc = {1, 0};
        d.Format = DXGI_FORMAT_R11G11B10_FLOAT; d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        bool newPre = false, newMask = false;
        LeveledTexture::Entry* p = m_preLevels.Use(dev, d, nullptr, D3D12_RESOURCE_STATE_COMMON, m_pre.state, ctx.descriptors, 2, newPre);
        d.Format = DXGI_FORMAT_R8_UNORM; d.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        D3D12_CLEAR_VALUE cv{}; cv.Format = DXGI_FORMAT_R8_UNORM;
        LeveledTexture::Entry* k = p ? m_maskLevels.Use(dev, d, &cv, D3D12_RESOURCE_STATE_COMMON, m_mask.state, ctx.descriptors, 1, newMask) : nullptr;
        if (!p || !k) return false;
        reslevel::Flush(ctx.cmd);
        m_pre.res = p->res;  m_pre.state = D3D12_RESOURCE_STATE_COMMON;  m_pre.srv = p->desc; m_pre.uav = p->desc + 1;
        m_mask.res = k->res; m_mask.state = D3D12_RESOURCE_STATE_COMMON; m_mask.srv = k->desc;
        D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
        sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D; sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; sv.Texture2D.MipLevels = 1;
        if (newPre)
        {
            sv.Format = DXGI_FORMAT_R11G11B10_FLOAT;
            dev->CreateShaderResourceView(m_pre.res.Get(), &sv, ctx.descriptors->GetCpuHandle(m_pre.srv));
            D3D12_UNORDERED_ACCESS_VIEW_DESC uv{}; uv.Format = DXGI_FORMAT_R11G11B10_FLOAT; uv.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
            dev->CreateUnorderedAccessView(m_pre.res.Get(), nullptr, &uv, ctx.descriptors->GetCpuHandle(m_pre.uav));
        }
        if (newMask)
        {
            sv.Format = DXGI_FORMAT_R8_UNORM;
            dev->CreateShaderResourceView(m_mask.res.Get(), &sv, ctx.descriptors->GetCpuHandle(m_mask.srv));
        }
        D3D12_RENDER_TARGET_VIEW_DESC rv{}; rv.Format = DXGI_FORMAT_R8_UNORM; rv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
        dev->CreateRenderTargetView(m_mask.res.Get(), &rv, m_rtv);
        m_maskGpu = ctx.descriptors->GetGpuHandle(m_mask.srv);
        m_w = w; m_h = h;
        m_sceneRes = nullptr;
        return true;
    }

    bool CreatePipelines(ID3D12Device* dev)
    {
        // RTV は専用の 1 つのヒープ（ctx に RTV ヒープは無い）
        if (!m_rtvHeap)
        {
            D3D12_DESCRIPTOR_HEAP_DESC hd{}; hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV; hd.NumDescriptors = 1;
            if (FAILED(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&m_rtvHeap)))) return false;
            m_rtv = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
        }
        auto serialize = [&](const D3D12_ROOT_SIGNATURE_DESC& d, ComPtr<ID3D12RootSignature>& out) -> bool
        {
            ComPtr<ID3DBlob> blob, err;
            if (FAILED(D3D12SerializeRootSignature(&d, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err))) return false;
            return SUCCEEDED(dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&out)));
        };
        const std::wstring dir = PathResolver::ShaderDirW();
        {   // copy: t0 SRV / u0 UAV / b0 (4)
            D3D12_DESCRIPTOR_RANGE r[2]{};
            r[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r[0].NumDescriptors = 1;
            r[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; r[1].NumDescriptors = 1;
            D3D12_ROOT_PARAMETER p[3]{};
            for (int i = 0; i < 2; ++i) { p[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; p[i].DescriptorTable.NumDescriptorRanges = 1; p[i].DescriptorTable.pDescriptorRanges = &r[i]; }
            p[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS; p[2].Constants.Num32BitValues = 4;
            D3D12_ROOT_SIGNATURE_DESC d{}; d.NumParameters = 3; d.pParameters = p;
            if (!serialize(d, m_copyRS)) return false;
            auto cs = ShaderCompiler::LoadFromFile(dir + L"ReactiveCopy_CS.cso");
            if (cs.GetSize() == 0) { Logger::Warn("ReactiveMask: ReactiveCopy_CS.cso が無い"); return false; }
            D3D12_COMPUTE_PIPELINE_STATE_DESC pd{}; pd.pRootSignature = m_copyRS.Get(); pd.CS = { cs.GetData(), cs.GetSize() };
            if (FAILED(dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&m_copyPso)))) return false;
        }
        {   // mask: t0 post / t1 pre / t2 distort / b0 (8)
            D3D12_DESCRIPTOR_RANGE r[3]{};
            D3D12_ROOT_PARAMETER p[4]{};
            for (u32 i = 0; i < 3; ++i)
            {
                r[i].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r[i].NumDescriptors = 1; r[i].BaseShaderRegister = i;
                p[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; p[i].DescriptorTable.NumDescriptorRanges = 1; p[i].DescriptorTable.pDescriptorRanges = &r[i];
                p[i].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            }
            p[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS; p[3].Constants.Num32BitValues = 8; p[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            D3D12_ROOT_SIGNATURE_DESC d{}; d.NumParameters = 4; d.pParameters = p;
            d.Flags = D3D12_ROOT_SIGNATURE_FLAG_DENY_HULL_SHADER_ROOT_ACCESS | D3D12_ROOT_SIGNATURE_FLAG_DENY_DOMAIN_SHADER_ROOT_ACCESS | D3D12_ROOT_SIGNATURE_FLAG_DENY_GEOMETRY_SHADER_ROOT_ACCESS;
            if (!serialize(d, m_maskRS)) return false;
            auto vs = ShaderCompiler::LoadFromFile(dir + L"PostProcess_VS.cso");
            auto ps = ShaderCompiler::LoadFromFile(dir + L"ReactiveMask_PS.cso");
            if (vs.GetSize() == 0 || ps.GetSize() == 0) { Logger::Warn("ReactiveMask: ReactiveMask_PS.cso / PostProcess_VS.cso が無い"); return false; }
            D3D12_GRAPHICS_PIPELINE_STATE_DESC g{};
            g.pRootSignature = m_maskRS.Get();
            g.VS = { vs.GetData(), vs.GetSize() }; g.PS = { ps.GetData(), ps.GetSize() };
            g.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID; g.RasterizerState.CullMode = D3D12_CULL_MODE_NONE; g.RasterizerState.DepthClipEnable = TRUE;
            g.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
            g.SampleMask = UINT_MAX; g.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
            g.NumRenderTargets = 1; g.RTVFormats[0] = DXGI_FORMAT_R8_UNORM; g.SampleDesc = {1, 0};
            if (FAILED(dev->CreateGraphicsPipelineState(&g, IID_PPV_ARGS(&m_maskPso)))) return false;
        }
        // 距離の無い歪みバッファの代わり（歪みが無いフレームは読まないが、有効な記述子は要る）は pre を束ねる。
        return true;
    }

    void RecordCopy(StageCtx& ctx)
    {
        if (!Ensure(ctx)) return;
        ctx.RequireSceneColor(kRead);
        Barrier(ctx.cmd, m_pre, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        DescriptorHeap* h = ctx.descriptors;
        ctx.cmd->SetComputeRootSignature(m_copyRS.Get());
        ctx.cmd->SetPipelineState(m_copyPso.Get());
        ctx.cmd->SetComputeRootDescriptorTable(0, h->GetGpuHandle(m_sceneSrvCur));
        ctx.cmd->SetComputeRootDescriptorTable(1, h->GetGpuHandle(m_pre.uav));
        const u32 sz[4] = { m_w, m_h, 0, 0 };
        ctx.cmd->SetComputeRoot32BitConstants(2, 4, sz, 0);
        ctx.cmd->Dispatch((m_w + 7) / 8, (m_h + 7) / 8, 1);
        Barrier(ctx.cmd, m_pre, kRead);
        m_copyDone = true;
        ++m_stats.copyRecorded;
    }

    void RecordMask(StageCtx& ctx, const ReactiveFrame& f)
    {
        if (!Ensure(ctx)) { m_copyDone = false; return; }
        ctx.RequireSceneColor(kRead);
        Barrier(ctx.cmd, m_mask, D3D12_RESOURCE_STATE_RENDER_TARGET);
        DescriptorHeap* h = ctx.descriptors;
        if (ctx.timer) ctx.timer->Begin(ctx.cmd, GpuTimer::Reactive);   // マスクの書き（pre のコピーは含まない。GpuTimer は 1 スコープ 1 区間）

        ctx.cmd->OMSetRenderTargets(1, &m_rtv, FALSE, nullptr);
        D3D12_VIEWPORT vp{0, 0, float(m_w), float(m_h), 0.0f, 1.0f};
        D3D12_RECT sc{0, 0, LONG(m_w), LONG(m_h)};
        ctx.cmd->RSSetViewports(1, &vp);
        ctx.cmd->RSSetScissorRects(1, &sc);
        ctx.cmd->SetGraphicsRootSignature(m_maskRS.Get());
        ctx.cmd->SetPipelineState(m_maskPso.Get());
        ctx.cmd->SetGraphicsRootDescriptorTable(0, h->GetGpuHandle(m_sceneSrvCur));
        ctx.cmd->SetGraphicsRootDescriptorTable(1, h->GetGpuHandle(m_pre.srv));
        const bool dist = f.distortDrawn && f.distortSrv.ptr != 0;
        ctx.cmd->SetGraphicsRootDescriptorTable(2, dist ? f.distortSrv : h->GetGpuHandle(m_pre.srv));
        const float cb[8] = { f.v2.reactiveScale, f.v2.reactiveThreshold, f.v2.reactiveMax, upscale::kReactiveDenomMin,
                              dist ? 1.0f : 0.0f, 0, 0, 0 };
        ctx.cmd->SetGraphicsRoot32BitConstants(3, 8, cb, 0);
        ctx.cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx.cmd->DrawInstanced(3, 1, 0, 0);
        // VFX の被覆（K8）。D3 が入る前は false を返して何もしない。
        m_stats.coverageDrawn = vfx::DrawReactiveCoverage(ctx, m_rtv, f.v2.reactiveScale);

        if (ctx.timer) ctx.timer->End(ctx.cmd, GpuTimer::Reactive);
        Barrier(ctx.cmd, m_mask, kRead);
        m_copyDone = false;
        m_maskReady = true;
        ++m_stats.recordedFrames;
    }

    ComPtr<ID3D12RootSignature> m_copyRS, m_maskRS;
    ComPtr<ID3D12PipelineState> m_copyPso, m_maskPso;
    ComPtr<ID3D12DescriptorHeap> m_rtvHeap;
    D3D12_CPU_DESCRIPTOR_HANDLE m_rtv{};
    Tex m_pre, m_mask;
    D3D12_GPU_DESCRIPTOR_HANDLE m_maskGpu{};
    u32 m_sceneSrv = DescriptorHeap::kInvalidIndex;
    u32 m_sceneSrvCur = DescriptorHeap::kInvalidIndex;   // 今使う番号（通常は m_sceneSrv、動的解像度の間は m_sceneRing の中）
    u32 m_sceneRing = DescriptorHeap::kInvalidIndex, m_sceneRingPos = 0;
    LeveledTexture m_preLevels, m_maskLevels;            // 動的解像度の間だけ
    reslevel::EndHook m_drsEnd{[this] { ReleaseLevels(); }};
    // SRV を張った相手。参照を持って比べる: 生ポインタだと、マスクの要らないフレームの間に scene が作り直され、新しい物が同じアドレスに
    // 来たとき「前と同じ」と誤り、解放済みの物を指す SRV を GPU が読む（MMU Fault で GPU が止まる）。
    ComPtr<ID3D12Resource> m_sceneRes;
    u32 m_w = 0, m_h = 0;
    bool m_copyDone = false;
    bool m_maskReady = false;
    ReactiveStats m_stats;
};
} // namespace

void SetReactiveHost(const ReactiveHost& h) { g_host = h; }

D3D12_GPU_DESCRIPTOR_HANDLE ReactiveMaskFeature::Srv()
{
    return g_instance ? g_instance->MaskGpu() : D3D12_GPU_DESCRIPTOR_HANDLE{};
}
ReactiveStats ReactiveMaskFeature::Stats()
{
    return g_instance ? g_instance->GetStats() : ReactiveStats{};
}

std::unique_ptr<IRenderFeature> MakeReactiveMaskFeature() { return std::make_unique<Impl>(); }

} // namespace dx12e
