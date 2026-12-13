#include "graphics/PipelineState.h"
#include "graphics/GraphicsDevice.h"
#include "graphics/PsoCache.h"
#include "core/Assert.h"
#include "core/Logger.h"

#include <algorithm>
#include <atomic>
#include <exception>
#include <mutex>
#include <thread>

namespace dx12e
{

// ===========================================================================
// PipelineStateBuilder
// ===========================================================================
PipelineStateBuilder::PipelineStateBuilder()
{
    // BlendState デフォルト（不透明）
    D3D12_BLEND_DESC& blend = m_desc.BlendState;
    blend.AlphaToCoverageEnable  = FALSE;
    blend.IndependentBlendEnable = FALSE;
    blend.RenderTarget[0].BlendEnable           = FALSE;
    blend.RenderTarget[0].LogicOpEnable         = FALSE;
    blend.RenderTarget[0].SrcBlend              = D3D12_BLEND_ONE;
    blend.RenderTarget[0].DestBlend             = D3D12_BLEND_ZERO;
    blend.RenderTarget[0].BlendOp               = D3D12_BLEND_OP_ADD;
    blend.RenderTarget[0].SrcBlendAlpha         = D3D12_BLEND_ONE;
    blend.RenderTarget[0].DestBlendAlpha        = D3D12_BLEND_ZERO;
    blend.RenderTarget[0].BlendOpAlpha          = D3D12_BLEND_OP_ADD;
    blend.RenderTarget[0].LogicOp               = D3D12_LOGIC_OP_NOOP;
    blend.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;

    // RasterizerState
    D3D12_RASTERIZER_DESC& raster = m_desc.RasterizerState;
    raster.FillMode              = D3D12_FILL_MODE_SOLID;
    raster.CullMode              = D3D12_CULL_MODE_BACK;
    raster.FrontCounterClockwise = FALSE;
    raster.DepthBias             = D3D12_DEFAULT_DEPTH_BIAS;
    raster.DepthBiasClamp        = D3D12_DEFAULT_DEPTH_BIAS_CLAMP;
    raster.SlopeScaledDepthBias  = D3D12_DEFAULT_SLOPE_SCALED_DEPTH_BIAS;
    raster.DepthClipEnable       = TRUE;
    raster.MultisampleEnable     = FALSE;
    raster.AntialiasedLineEnable = FALSE;
    raster.ForcedSampleCount     = 0;
    raster.ConservativeRaster    = D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF;

    // DepthStencilState
    D3D12_DEPTH_STENCIL_DESC& depth = m_desc.DepthStencilState;
    depth.DepthEnable      = TRUE;
    depth.DepthWriteMask   = D3D12_DEPTH_WRITE_MASK_ALL;
    depth.DepthFunc        = D3D12_COMPARISON_FUNC_LESS;
    depth.StencilEnable    = FALSE;
    depth.StencilReadMask  = D3D12_DEFAULT_STENCIL_READ_MASK;
    depth.StencilWriteMask = D3D12_DEFAULT_STENCIL_WRITE_MASK;

    depth.FrontFace.StencilFailOp      = D3D12_STENCIL_OP_KEEP;
    depth.FrontFace.StencilDepthFailOp = D3D12_STENCIL_OP_KEEP;
    depth.FrontFace.StencilPassOp      = D3D12_STENCIL_OP_KEEP;
    depth.FrontFace.StencilFunc        = D3D12_COMPARISON_FUNC_ALWAYS;
    depth.BackFace = depth.FrontFace;

    // その他デフォルト
    m_desc.SampleMask            = UINT_MAX;
    m_desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    m_desc.NumRenderTargets      = 1;
    m_desc.RTVFormats[0]         = DXGI_FORMAT_R8G8B8A8_UNORM;
    m_desc.DSVFormat             = DXGI_FORMAT_D32_FLOAT;
    m_desc.SampleDesc.Count      = 1;
    m_desc.SampleDesc.Quality    = 0;
}

PipelineStateBuilder& PipelineStateBuilder::SetRootSignature(ID3D12RootSignature* rs)
{
    m_desc.pRootSignature = rs;
    return *this;
}

PipelineStateBuilder& PipelineStateBuilder::SetVertexShader(const void* bytecode, SIZE_T size)
{
    m_desc.VS.pShaderBytecode = bytecode;
    m_desc.VS.BytecodeLength  = size;
    return *this;
}

PipelineStateBuilder& PipelineStateBuilder::SetPixelShader(const void* bytecode, SIZE_T size)
{
    m_desc.PS.pShaderBytecode = bytecode;
    m_desc.PS.BytecodeLength  = size;
    return *this;
}

PipelineStateBuilder& PipelineStateBuilder::SetInputLayout(const D3D12_INPUT_ELEMENT_DESC* elements, u32 count)
{
    m_desc.InputLayout.pInputElementDescs = elements;
    m_desc.InputLayout.NumElements        = count;
    return *this;
}

PipelineStateBuilder& PipelineStateBuilder::SetRenderTargetFormat(DXGI_FORMAT format)
{
    m_desc.RTVFormats[0] = format;
    m_desc.NumRenderTargets = (format == DXGI_FORMAT_UNKNOWN) ? 0 : 1;
    return *this;
}

PipelineStateBuilder& PipelineStateBuilder::SetRenderTargetFormats(u32 count, const DXGI_FORMAT* formats)
{
    if (count > D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT)
        count = D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT;
    m_desc.NumRenderTargets = count;
    for (u32 i = 0; i < D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i)
        m_desc.RTVFormats[i] = (i < count && formats) ? formats[i] : DXGI_FORMAT_UNKNOWN;
    return *this;
}

PipelineStateBuilder& PipelineStateBuilder::SetDepthStencilFormat(DXGI_FORMAT format)
{
    m_desc.DSVFormat = format;
    return *this;
}

PipelineStateBuilder& PipelineStateBuilder::SetDepthEnabled(bool enabled)
{
    m_desc.DepthStencilState.DepthEnable = enabled ? TRUE : FALSE;
    return *this;
}

PipelineStateBuilder& PipelineStateBuilder::SetDepthWrite(bool enabled)
{
    m_desc.DepthStencilState.DepthWriteMask =
        enabled ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
    return *this;
}

PipelineStateBuilder& PipelineStateBuilder::SetAlphaBlendEnabled(bool enabled)
{
    auto& rt = m_desc.BlendState.RenderTarget[0];
    rt.BlendEnable    = enabled ? TRUE : FALSE;
    rt.SrcBlend       = D3D12_BLEND_SRC_ALPHA;
    rt.DestBlend      = D3D12_BLEND_INV_SRC_ALPHA;
    rt.BlendOp        = D3D12_BLEND_OP_ADD;
    rt.SrcBlendAlpha  = D3D12_BLEND_ONE;
    rt.DestBlendAlpha = D3D12_BLEND_ZERO;
    rt.BlendOpAlpha   = D3D12_BLEND_OP_ADD;
    return *this;
}

PipelineStateBuilder& PipelineStateBuilder::SetAdditiveBlendEnabled(bool enabled)
{
    auto& rt = m_desc.BlendState.RenderTarget[0];
    rt.BlendEnable    = enabled ? TRUE : FALSE;
    rt.SrcBlend       = D3D12_BLEND_ONE;
    rt.DestBlend      = D3D12_BLEND_ONE;       // 加算: src + dst
    rt.BlendOp        = D3D12_BLEND_OP_ADD;
    rt.SrcBlendAlpha  = D3D12_BLEND_ONE;
    rt.DestBlendAlpha = D3D12_BLEND_ONE;
    rt.BlendOpAlpha   = D3D12_BLEND_OP_ADD;
    return *this;
}

PipelineStateBuilder& PipelineStateBuilder::SetCullMode(D3D12_CULL_MODE mode)
{
    m_desc.RasterizerState.CullMode = mode;
    return *this;
}

PipelineStateBuilder& PipelineStateBuilder::SetDepthBias(i32 bias, f32 slopeScaledBias)
{
    m_desc.RasterizerState.DepthBias = bias;
    m_desc.RasterizerState.SlopeScaledDepthBias = slopeScaledBias;
    m_desc.RasterizerState.DepthBiasClamp = 0.0f;
    return *this;
}

PipelineStateBuilder& PipelineStateBuilder::SetDepthFunc(D3D12_COMPARISON_FUNC func)
{
    m_desc.DepthStencilState.DepthFunc = func;
    return *this;
}

PipelineStateBuilder& PipelineStateBuilder::SetDepthClip(bool enabled)
{
    m_desc.RasterizerState.DepthClipEnable = enabled ? TRUE : FALSE;
    return *this;
}

Microsoft::WRL::ComPtr<ID3D12PipelineState> PipelineStateBuilder::Build(GraphicsDevice& device)
{
    DX_ASSERT(m_desc.pRootSignature, "Root signature must be set before building PSO");

    Microsoft::WRL::ComPtr<ID3D12PipelineState> pso;
    // W2-CF1: dry run（事前生成のための desc の収集）では PSO を作らず記録だけする。
    if (PsoCache::CaptureGraphics(m_desc, "PipelineStateBuilder")) return pso;
    // W2-CF1: PsoCache があればディスクのライブラリ / 事前生成を通す（無ければ従来どおり直接作る）。
    if (PsoCache* cache = PsoCache::Active())
        pso = cache->CreateGraphics(m_desc, "PipelineStateBuilder");
    if (!pso)
        ThrowIfFailed(device.GetDevice()->CreateGraphicsPipelineState(&m_desc, IID_PPV_ARGS(&pso)));

    Logger::Info("PipelineState created");
    return pso;
}

// ===========================================================================
// PipelineState
// ===========================================================================
void PipelineState::Initialize(GraphicsDevice& device, PipelineStateBuilder& builder)
{
    auto built = builder.Build(device);
    if (PsoCache::Capturing()) return;   // W2-CF1: dry run。今の PSO は触らない
    m_pso = std::move(built);
}

// ===========================================================================
// PipelineStateBatch
// ===========================================================================
void PipelineStateBatch::Add(PipelineState& dst, const PipelineStateBuilder& builder)
{
    m_jobs.push_back(Job{ &dst, builder, {}, {} });
    Job& j = m_jobs.back();
    auto own = [](D3D12_SHADER_BYTECODE& bc, std::vector<uint8_t>& store) {
        if (!bc.pShaderBytecode || bc.BytecodeLength == 0) return;
        const auto* p = static_cast<const uint8_t*>(bc.pShaderBytecode);
        store.assign(p, p + bc.BytecodeLength);
        bc.pShaderBytecode = store.data();
    };
    own(j.builder.m_desc.VS, j.vs);
    own(j.builder.m_desc.PS, j.ps);
    // 他のステージ（GS / DS / HS）はこのエンジンの PSO には使っていない。使うなら呼び出し側が生かしておくこと。
}

void PipelineStateBatch::Run(GraphicsDevice& device)
{
    if (m_jobs.empty()) return;
    std::atomic<size_t> next{0};
    std::mutex errMutex;
    std::exception_ptr firstError;
    auto work = [&] {
        for (;;)
        {
            const size_t i = next.fetch_add(1);
            if (i >= m_jobs.size()) return;
            try { m_jobs[i].dst->Set(m_jobs[i].builder.Build(device)); }
            catch (...) { std::lock_guard<std::mutex> lk(errMutex); if (!firstError) firstError = std::current_exception(); }
        }
    };
    const size_t hc = std::max<size_t>(2, std::thread::hardware_concurrency());
    const size_t n  = std::min<size_t>({ m_jobs.size(), hc > 2 ? hc - 2 : size_t{2}, size_t{8} });
    std::vector<std::thread> ths;
    for (size_t t = 1; t < n; ++t) ths.emplace_back(work);
    work();   // 呼んだスレッドも 1 本として働く
    for (auto& t : ths) t.join();
    m_jobs.clear();
    if (firstError) std::rethrow_exception(firstError);
}

} // namespace dx12e
