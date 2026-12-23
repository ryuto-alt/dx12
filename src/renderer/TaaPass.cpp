#include "renderer/TaaPass.h"
#include "renderer/TaaJitter.h"
#include "renderer/TaauMath.h"
#include "graphics/DeferredRelease.h"
#include "graphics/GraphicsDevice.h"
#include "graphics/DescriptorHeap.h"
#include "graphics/RenderTarget.h"
#include "graphics/ResolutionLevels.h"
#include "graphics/CommandList.h"
#include "resource/ShaderCompiler.h"
#include "core/Assert.h"
#include "core/Logger.h"

#include <algorithm>
#include <cstring>
#include <vector>

namespace dx12e
{
using namespace DirectX;

// HLSL の cbuffer TaaCB(b0) とバイト単位で一致させること（ルート定数 48 DWORD）。
struct TaaCB
{
    float invViewProj[16];   // offset  0
    float prevViewProj[16];  // offset 16
    float rectP[4];          // offset 32 : xy=UVオフセット, zw=UVスケール
    float texel[4];          // offset 36 : xy=1/RTW,1/RTH （zw は 16B 境界のための詰め物）
    float rtSize[4];         // offset 40 : xy=フルRTのpxサイズ（zw は詰め物）
    float params[4];         // offset 44 : x=historyValid y=feedbackMin z=feedbackMax w=varianceGamma
};
static_assert(sizeof(TaaCB) == 48 * sizeof(float), "TaaCB must be 48 DWORDs");
static constexpr UINT kTaaCBNum32 = 48;

// VelocityDebug.hlsl の cbuffer DbgCB(b0)（8 DWORD）。
struct TaaDebugCB
{
    float rectP[4];
    float scale[4];
};
static constexpr UINT kTaaDebugCBNum32 = 8;

// ---------------------------------------------------------------------------
// ハルトン列（実体は TaaJitter.h の純関数。tests/velocity_math_test.cpp で検証済み）
// ---------------------------------------------------------------------------
float TaaPass::Halton(u32 i, u32 b)
{
    return HaltonRadicalInverse(i, b);
}

XMFLOAT2 TaaPass::NextJitterNdc(u32 sampleCount, u32 vpW, u32 vpH, float jitterScale)
{
    const u32 n = std::clamp(sampleCount, 2u, 64u);
    m_jitterIndex = (m_jitterIndex + 1) % n;
    const TaaJitterNdc j = ComputeTaaJitterNdc(m_jitterIndex, vpW, vpH, jitterScale);
    m_lastJitterNdc = XMFLOAT2{j.x, j.y};   // W2-BD-B2: v2 の再構成がジッタを打ち消すのに使う
    return XMFLOAT2{j.x, j.y};
}

// ---------------------------------------------------------------------------
// 初期化
// ---------------------------------------------------------------------------
void TaaPass::CreateResolveRootSignature(GraphicsDevice& device)
{
    // t0=scene / t1=history / t2=velocity / t3=depth の 4 テーブル + b0(48 DWORD)
    // + s0(LINEAR CLAMP) / s1(POINT CLAMP)。ルートコスト 4 + 48 = 52 / 64 DWORD。
    D3D12_DESCRIPTOR_RANGE ranges[4]{};
    for (u32 i = 0; i < 4; ++i)
    {
        ranges[i].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        ranges[i].NumDescriptors     = 1;
        ranges[i].BaseShaderRegister = i;
    }

    D3D12_ROOT_PARAMETER params[5]{};
    for (u32 i = 0; i < 4; ++i)
    {
        params[i].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[i].DescriptorTable.NumDescriptorRanges = 1;
        params[i].DescriptorTable.pDescriptorRanges   = &ranges[i];
        params[i].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_PIXEL;
    }
    params[4].ParameterType            = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[4].Constants.ShaderRegister = 0;  // b0
    params[4].Constants.Num32BitValues = kTaaCBNum32;
    params[4].ShaderVisibility         = D3D12_SHADER_VISIBILITY_PIXEL;

    // ★2 本必要（履歴の Catmull-Rom は LINEAR、シーン/深度/速度の近傍統計は POINT）。
    //   既存パスをコピーすると 1 本だけになりがちなので注意。
    D3D12_STATIC_SAMPLER_DESC samps[2]{};
    samps[0].Filter           = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    samps[0].AddressU         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samps[0].AddressV         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samps[0].AddressW         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samps[0].MaxLOD           = D3D12_FLOAT32_MAX;
    samps[0].ShaderRegister   = 0;
    samps[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    samps[1]                  = samps[0];
    samps[1].Filter           = D3D12_FILTER_MIN_MAG_MIP_POINT;
    samps[1].ShaderRegister   = 1;

    D3D12_ROOT_SIGNATURE_DESC desc{};
    desc.NumParameters     = _countof(params);
    desc.pParameters       = params;
    desc.NumStaticSamplers = _countof(samps);
    desc.pStaticSamplers   = samps;
    desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_DENY_HULL_SHADER_ROOT_ACCESS
               | D3D12_ROOT_SIGNATURE_FLAG_DENY_DOMAIN_SHADER_ROOT_ACCESS
               | D3D12_ROOT_SIGNATURE_FLAG_DENY_GEOMETRY_SHADER_ROOT_ACCESS;

    Microsoft::WRL::ComPtr<ID3DBlob> serialized, error;
    ThrowIfFailed(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &error));
    ThrowIfFailed(device.GetDevice()->CreateRootSignature(0, serialized->GetBufferPointer(),
        serialized->GetBufferSize(), IID_PPV_ARGS(&m_resolveRootSig)));
}

void TaaPass::CreateDebugRootSignature(GraphicsDevice& device)
{
    D3D12_DESCRIPTOR_RANGE range{};
    range.RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    range.NumDescriptors     = 1;
    range.BaseShaderRegister = 0;  // t0

    D3D12_ROOT_PARAMETER params[2]{};
    params[0].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[0].DescriptorTable.NumDescriptorRanges = 1;
    params[0].DescriptorTable.pDescriptorRanges   = &range;
    params[0].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_PIXEL;
    params[1].ParameterType            = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[1].Constants.ShaderRegister = 0;
    params[1].Constants.Num32BitValues = kTaaDebugCBNum32;
    params[1].ShaderVisibility         = D3D12_SHADER_VISIBILITY_PIXEL;

    D3D12_STATIC_SAMPLER_DESC samp{};
    samp.Filter           = D3D12_FILTER_MIN_MAG_MIP_POINT;
    samp.AddressU         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samp.AddressV         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samp.AddressW         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samp.MaxLOD           = D3D12_FLOAT32_MAX;
    samp.ShaderRegister   = 0;
    samp.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

    D3D12_ROOT_SIGNATURE_DESC desc{};
    desc.NumParameters     = _countof(params);
    desc.pParameters       = params;
    desc.NumStaticSamplers = 1;
    desc.pStaticSamplers   = &samp;
    desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_DENY_HULL_SHADER_ROOT_ACCESS
               | D3D12_ROOT_SIGNATURE_FLAG_DENY_DOMAIN_SHADER_ROOT_ACCESS
               | D3D12_ROOT_SIGNATURE_FLAG_DENY_GEOMETRY_SHADER_ROOT_ACCESS;

    Microsoft::WRL::ComPtr<ID3DBlob> serialized, error;
    ThrowIfFailed(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &error));
    ThrowIfFailed(device.GetDevice()->CreateRootSignature(0, serialized->GetBufferPointer(),
        serialized->GetBufferSize(), IID_PPV_ARGS(&m_debugRootSig)));
}

void TaaPass::Initialize(GraphicsDevice& device, DescriptorHeap* rtvHeap, DescriptorHeap* srvHeap,
                         u32 width, u32 height, DXGI_FORMAT historyFormat, DXGI_FORMAT debugRtFormat,
                         const std::wstring& shaderDir)
{
    m_width  = (width  > 0) ? width  : 1;
    m_height = (height > 0) ? height : 1;
    m_historyFormat = historyFormat;
    m_debugRtFormat = debugRtFormat;
    m_shaderDir     = shaderDir;
    m_srvHeap       = srvHeap;
    m_dev           = device.GetDevice();

    CreateResolveRootSignature(device);
    CreateDebugRootSignature(device);
    RecreatePipelines(device);

    // 速度 RT（クリア = 0 = 速度なし）。m_distortRT が同じ RG16F で既に運用されている。
    const float zero[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    m_velocityRT = std::make_unique<RenderTarget>();
    m_velocityRT->Initialize(device, rtvHeap, srvHeap, m_width, m_height, kVelocityFormat, zero);

    // 履歴 RT ×2（ping-pong）。シーン RT と同じ HDR フォーマット。
    const float black[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    for (u32 i = 0; i < 2; ++i)
    {
        m_history[i] = std::make_unique<RenderTarget>();
        m_history[i]->Initialize(device, rtvHeap, srvHeap, m_width, m_height, m_historyFormat, black);
    }
    m_historyWrite = 0;
    m_historyValid = false;

    Logger::Info("TaaPass initialized ({}x{})", m_width, m_height);
}

void TaaPass::RecreatePipelines(GraphicsDevice& device)
{
    auto* dev = device.GetDevice();

    auto makePso = [&](ID3D12RootSignature* rs, const wchar_t* psName, DXGI_FORMAT rtFormat,
                       Microsoft::WRL::ComPtr<ID3D12PipelineState>& out)
    {
        auto vs = ShaderCompiler::LoadFromFile(m_shaderDir + L"PostProcess_VS.cso");
        auto ps = ShaderCompiler::LoadFromFile(m_shaderDir + psName);
        if (vs.GetSize() == 0 || ps.GetSize() == 0)
        {
            Logger::Warn("TaaPass: シェーダが見つかりません（この PSO は作らない）");
            return;
        }
        D3D12_GRAPHICS_PIPELINE_STATE_DESC pso{};
        pso.pRootSignature = rs;
        pso.VS = { vs.GetData(), vs.GetSize() };
        pso.PS = { ps.GetData(), ps.GetSize() };
        pso.InputLayout = { nullptr, 0 };
        pso.RasterizerState.FillMode        = D3D12_FILL_MODE_SOLID;
        pso.RasterizerState.CullMode        = D3D12_CULL_MODE_NONE;
        pso.RasterizerState.DepthClipEnable = TRUE;
        pso.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        pso.DepthStencilState.DepthEnable   = FALSE;
        pso.DepthStencilState.StencilEnable = FALSE;
        pso.SampleMask            = UINT_MAX;
        pso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pso.NumRenderTargets      = 1;
        pso.RTVFormats[0]         = rtFormat;
        pso.DSVFormat             = DXGI_FORMAT_UNKNOWN;
        pso.SampleDesc            = { 1, 0 };
        ThrowIfFailed(dev->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&out)));
    };

    makePso(m_resolveRootSig.Get(), L"TaaResolve_PS.cso",   m_historyFormat, m_resolvePso);
    makePso(m_debugRootSig.Get(),   L"VelocityDebug_PS.cso", m_debugRtFormat, m_debugPso);
    CreateV2Pipeline(device);
}

void TaaPass::Resize(GraphicsDevice& device, u32 width, u32 height)
{
    if (width == 0 || height == 0) return;
    m_width  = width;
    m_height = height;
    if (m_velocityRT) m_velocityRT->Resize(device, width, height);
    for (u32 i = 0; i < 2; ++i)
        if (m_history[i]) m_history[i]->Resize(device, width, height);
    m_historyValid = false;   // リサイズで履歴の座標系が変わる＝捨てる
    // 動的解像度の段階だけが変わったときは、TAAU の履歴（表示解像度・UV で引く）を残す。大きさが合わなければ EnsureV2Textures が作り直す。
    if (!reslevel::KeepHistory())
        ReleaseV2Textures();  // W2-BD-B2: v2 の履歴は次の ResolveV2 で作り直す
}

void TaaPass::Resize(GraphicsDevice& device, u32 renderW, u32 renderH, u32 outW, u32 outH)
{
    Resize(device, renderW, renderH);
    if (outW > 0 && outH > 0) { m_taauW = outW; m_taauH = outH; }
}

TaaPass::~TaaPass() { if (s_rcasOwner == this) s_rcasOwner = nullptr; }

void TaaPass::SetTaauOutput(u32 w, u32 h)
{
    if (w == 0 || h == 0 || (w == m_taauW && h == m_taauH)) return;
    m_taauW = w; m_taauH = h;
    ReleaseV2Textures();   // 履歴の大きさが変わる = 捨てる
}

// ---------------------------------------------------------------------------
// 速度バッファ
// ---------------------------------------------------------------------------
void TaaPass::BeginVelocity(CommandList& cmd, D3D12_CPU_DESCRIPTOR_HANDLE dsv,
                            D3D12_CPU_DESCRIPTOR_HANDLE gbufferRtv,
                            u32 vpLeft, u32 vpTop, u32 vpW, u32 vpH)
{
    if (!m_velocityRT) return;

    m_velocityRT->Transition(cmd, D3D12_RESOURCE_STATE_RENDER_TARGET);
    // 全面をクリアする（ビューポート矩形の外＝速度なし、空も 0 のまま）。
    constexpr float zero[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    cmd.ClearRenderTarget(m_velocityRT->GetRtv(), zero);

    // RTV0=速度 / RTV1=G-Buffer。PSO は常に 2 本で作られているので本数を分岐させない。
    D3D12_CPU_DESCRIPTOR_HANDLE rtvs[2] = { m_velocityRT->GetRtv(), gbufferRtv };
    cmd.GetNative()->OMSetRenderTargets(2, rtvs, FALSE, &dsv);
    cmd.SetViewportAndScissor(vpLeft, vpTop, vpW, vpH);
}

void TaaPass::EndVelocity(CommandList& cmd)
{
    if (!m_velocityRT) return;
    m_velocityRT->Transition(cmd, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

u32 TaaPass::GetVelocitySrvIndex() const
{
    return m_velocityRT ? m_velocityRT->GetSrvIndex() : DescriptorHeap::kInvalidIndex;
}

// ---------------------------------------------------------------------------
// 解決
// ---------------------------------------------------------------------------
u32 TaaPass::Resolve(CommandList& cmd,
                     D3D12_GPU_DESCRIPTOR_HANDLE sceneSrv,
                     D3D12_GPU_DESCRIPTOR_HANDLE depthSrv,
                     const XMFLOAT4X4& invViewProjT,
                     const XMFLOAT4X4& prevViewProjT,
                     u32 sceneW, u32 sceneH,
                     const TaaSettings& s)
{
    if (!m_resolvePso || !m_history[0] || !m_history[1] || !m_velocityRT || !m_srvHeap)
        return DescriptorHeap::kInvalidIndex;

    // W2-BD-B2: quality>=1 は compute の v2。使えない（深度の口が来ていない / PSO が無い）ときは下の V1 へ落ちる。
    // W2-BD-B7: TAAU（upscaler == Taau）は quality に依らず v2 の TAAU 版で解く（表示解像度の絵を返す）。
    m_lastTaau = false; m_lastRcas = false;
    const bool taau = s.upscaler == static_cast<int>(upscale::Kind::Taau) && m_taauPso && m_taauW > 0 && m_taauH > 0;
    if ((taau || (s.v2.quality >= 1 && m_v2Pso)) && m_v2Depth && sceneW == m_width && sceneH == m_height)
    {
        const u32 o = ResolveV2(cmd, sceneSrv, depthSrv, invViewProjT, prevViewProjT, s, taau);
        if (o != DescriptorHeap::kInvalidIndex) return o;
    }

    RenderTarget* dst = m_history[m_historyWrite].get();
    RenderTarget* src = m_history[m_historyWrite ^ 1].get();

    TaaCB cb{};
    std::memcpy(cb.invViewProj,  &invViewProjT,  sizeof(cb.invViewProj));
    std::memcpy(cb.prevViewProj, &prevViewProjT, sizeof(cb.prevViewProj));
    // ★#16: シーンは RT 全面。参照範囲は常に (0,0)-(1,1)。
    cb.rectP[0] = 0.0f; cb.rectP[1] = 0.0f; cb.rectP[2] = 1.0f; cb.rectP[3] = 1.0f;
    cb.texel[0] = 1.0f / static_cast<float>(m_width);
    cb.texel[1] = 1.0f / static_cast<float>(m_height);
    cb.rtSize[0] = static_cast<float>(m_width);
    cb.rtSize[1] = static_cast<float>(m_height);
    cb.params[0] = m_historyValid ? 1.0f : 0.0f;
    cb.params[1] = std::clamp(s.feedbackMin, 0.0f, 0.99f);
    cb.params[2] = std::clamp(s.feedbackMax, cb.params[1], 0.995f);
    cb.params[3] = std::clamp(s.varianceGamma, 0.1f, 4.0f);

    // 履歴が無効な初回（起動直後 / リサイズ直後 / シーン切替直後）は、まだ一度も書かれていない
    // 履歴 RT をサンプルすることになる。params.x=0 で寄与は 0 に掛け消されるが、
    // 未初期化メモリが NaN だと 0 * NaN = NaN が伝播しうる。素直にクリアしておく。
    if (!m_historyValid)
    {
        src->Transition(cmd, D3D12_RESOURCE_STATE_RENDER_TARGET);
        constexpr float black[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        cmd.ClearRenderTarget(src->GetRtv(), black);
    }

    src->Transition(cmd, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    dst->Transition(cmd, D3D12_RESOURCE_STATE_RENDER_TARGET);

    auto* native = cmd.GetNative();
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = dst->GetRtv();
    native->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    cmd.SetViewportAndScissor(sceneW, sceneH);

    native->SetGraphicsRootSignature(m_resolveRootSig.Get());
    native->SetPipelineState(m_resolvePso.Get());
    native->SetGraphicsRootDescriptorTable(0, sceneSrv);
    native->SetGraphicsRootDescriptorTable(1, m_srvHeap->GetGpuHandle(src->GetSrvIndex()));
    native->SetGraphicsRootDescriptorTable(2, m_srvHeap->GetGpuHandle(m_velocityRT->GetSrvIndex()));
    native->SetGraphicsRootDescriptorTable(3, depthSrv);
    native->SetGraphicsRoot32BitConstants(4, kTaaCBNum32, &cb, 0);
    native->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    native->IASetVertexBuffers(0, 0, nullptr);
    native->IASetIndexBuffer(nullptr);
    native->DrawInstanced(3, 1, 0, 0);

    // 後段（自動露出CS/ブルーム/uber）がシーンとして読むので複合読取状態へ
    dst->Transition(cmd, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE
                       | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

    const u32 outSrv = dst->GetSrvIndex();
    m_historyWrite ^= 1;      // 次フレームは反対側へ書く（今書いた方が次の履歴）
    m_historyValid = true;
    return outSrv;
}

// ---------------------------------------------------------------------------
// W2-BD-B2: TAA v2（compute）
// ---------------------------------------------------------------------------
namespace
{
// HLSL の cbuffer TaaV2CB(b0) とバイト単位で一致させること（48 DWORD）。
struct TaaV2CB
{
    float invViewProj[16];
    float prevViewProj[16];
    float sizeInv[4];      // xy = px サイズ, zw = 1/サイズ
    float jitterFlags[4];  // xy = ジッタ px, z = historyValid, w = reactiveValid
    float fb[4];           // feedbackMin, feedbackMax, varianceGamma, disoccRelDepth
    float st[4];           // velFeedbackPx, stableGammaMin, stableFrames, stableLumaRel
};
static_assert(sizeof(TaaV2CB) == 48 * sizeof(float), "TaaV2CB must be 48 DWORDs");
constexpr UINT kTaaV2CBNum32 = 48;
}

void TaaPass::CreateV2Pipeline(GraphicsDevice& device)
{
    auto* dev = device.GetDevice();
    if (!m_v2RootSig)
    {
        // t0 scene / t1 depth / t2 velocity / t3 history / t4 prevZ / t5 reactive（SRV 6 テーブル）+ u0 / u1（UAV 2 テーブル）+ b0（48 DWORD）
        // = 8 + 48 = 56 / 64 DWORD。
        D3D12_DESCRIPTOR_RANGE ranges[8]{};
        D3D12_ROOT_PARAMETER params[9]{};
        for (u32 i = 0; i < 8; ++i)
        {
            const bool uav = i >= 6;
            ranges[i].RangeType          = uav ? D3D12_DESCRIPTOR_RANGE_TYPE_UAV : D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            ranges[i].NumDescriptors     = 1;
            ranges[i].BaseShaderRegister = uav ? i - 6 : i;
            params[i].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[i].DescriptorTable.NumDescriptorRanges = 1;
            params[i].DescriptorTable.pDescriptorRanges   = &ranges[i];
        }
        params[8].ParameterType            = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[8].Constants.ShaderRegister = 0;
        params[8].Constants.Num32BitValues = kTaaV2CBNum32;

        D3D12_STATIC_SAMPLER_DESC samps[2]{};
        samps[0].Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        samps[0].AddressU = samps[0].AddressV = samps[0].AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samps[0].MaxLOD = D3D12_FLOAT32_MAX;
        samps[0].ShaderRegister = 0;
        samps[1] = samps[0];
        samps[1].Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
        samps[1].ShaderRegister = 1;

        D3D12_ROOT_SIGNATURE_DESC desc{};
        desc.NumParameters = _countof(params);
        desc.pParameters = params;
        desc.NumStaticSamplers = _countof(samps);
        desc.pStaticSamplers = samps;
        Microsoft::WRL::ComPtr<ID3DBlob> serialized, error;
        ThrowIfFailed(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &error));
        ThrowIfFailed(dev->CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&m_v2RootSig)));
    }
    auto cs = ShaderCompiler::LoadFromFile(m_shaderDir + L"TaaV2_CS.cso");
    m_v2Pso.Reset();
    m_taauPso.Reset();
    if (cs.GetSize() == 0) Logger::Warn("TaaPass: TaaV2_CS.cso が無い（v2 は使わず V1 で解決する）");
    else
    {
        D3D12_COMPUTE_PIPELINE_STATE_DESC pso{};
        pso.pRootSignature = m_v2RootSig.Get();
        pso.CS = { cs.GetData(), cs.GetSize() };
        ThrowIfFailed(dev->CreateComputePipelineState(&pso, IID_PPV_ARGS(&m_v2Pso)));
    }
    // W2-BD-B7: TAAU 版（同じルートシグネチャ）。無ければ TaauReady() が false のまま = TAAU を選んでも TAA で描く。
    auto csTaau = ShaderCompiler::LoadFromFile(m_shaderDir + L"TaaV2Taau_CS.cso");
    if (csTaau.GetSize() == 0) Logger::Warn("TaaPass: TaaV2Taau_CS.cso が無い（TAAU は使えない）");
    else
    {
        D3D12_COMPUTE_PIPELINE_STATE_DESC pso{};
        pso.pRootSignature = m_v2RootSig.Get();
        pso.CS = { csTaau.GetData(), csTaau.GetSize() };
        ThrowIfFailed(dev->CreateComputePipelineState(&pso, IID_PPV_ARGS(&m_taauPso)));
    }
    CreateRcasPipeline(device);
}

void TaaPass::CreateRcasPipeline(GraphicsDevice& device)
{
    auto* dev = device.GetDevice();
    m_rcasPso.Reset();
    if (!m_rcasRootSig)
    {
        // t0 入力 / u0 出力 / b0（8 DWORD: float4 params + uint4 size）
        D3D12_DESCRIPTOR_RANGE ranges[2]{};
        ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; ranges[0].NumDescriptors = 1;
        ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; ranges[1].NumDescriptors = 1;
        D3D12_ROOT_PARAMETER params[3]{};
        for (u32 i = 0; i < 2; ++i)
        {
            params[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[i].DescriptorTable.NumDescriptorRanges = 1;
            params[i].DescriptorTable.pDescriptorRanges = &ranges[i];
        }
        params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[2].Constants.Num32BitValues = 8;
        D3D12_ROOT_SIGNATURE_DESC desc{};
        desc.NumParameters = _countof(params);
        desc.pParameters = params;
        Microsoft::WRL::ComPtr<ID3DBlob> serialized, error;
        ThrowIfFailed(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &error));
        ThrowIfFailed(dev->CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&m_rcasRootSig)));
    }
    auto cs = ShaderCompiler::LoadFromFile(m_shaderDir + L"Rcas_CS.cso");
    if (cs.GetSize() == 0) { Logger::Warn("TaaPass: Rcas_CS.cso が無い（RCAS は掛けない）"); return; }
    D3D12_COMPUTE_PIPELINE_STATE_DESC pso{};
    pso.pRootSignature = m_rcasRootSig.Get();
    pso.CS = { cs.GetData(), cs.GetSize() };
    ThrowIfFailed(dev->CreateComputePipelineState(&pso, IID_PPV_ARGS(&m_rcasPso)));
}

void TaaPass::ReleaseV2Textures()
{
    m_rcasPending = false;
    if (s_rcasOwner == this) s_rcasOwner = nullptr;
    for (V2Tex* t : { &m_v2Hist[0], &m_v2Hist[1], &m_v2PrevZ[0], &m_v2PrevZ[1], &m_rcasOut })
    {
        if (t->res) DeferredRelease::Defer(std::move(t->res), nullptr);
        if (m_srvHeap)
        {
            if (t->srv != 0xFFFFFFFFu) m_srvHeap->Free(t->srv);
            if (t->uav != 0xFFFFFFFFu) m_srvHeap->Free(t->uav);
        }
        *t = V2Tex{};
    }
    m_v2Valid = false;
    m_v2W = m_v2H = 0;
}

u64 TaaPass::V2VramBytes() const
{
    if (!m_v2Hist[0].res) return 0;
    return upscale::TaaV2HistoryBytes(m_v2W, m_v2H) + (m_rcasOut.res ? u64(m_v2W) * m_v2H * 8u : 0u);
}

bool TaaPass::EnsureV2Textures(u32 texW, u32 texH)
{
    if (m_v2Hist[0].res && m_v2W == texW && m_v2H == texH) return true;
    if (!m_dev || !m_srvHeap) return false;
    ReleaseV2Textures();
    D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    auto make = [&](V2Tex& t, DXGI_FORMAT fmt) -> bool
    {
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        d.Width = texW; d.Height = texH; d.DepthOrArraySize = 1; d.MipLevels = 1;
        d.Format = fmt; d.SampleDesc = {1, 0};
        d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        if (FAILED(m_dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&t.res))))
            return false;
        t.state = D3D12_RESOURCE_STATE_COMMON;
        t.srv = m_srvHeap->AllocateIndex();
        t.uav = m_srvHeap->AllocateIndex();
        D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
        sv.Format = fmt; sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        sv.Texture2D.MipLevels = 1;
        m_dev->CreateShaderResourceView(t.res.Get(), &sv, m_srvHeap->GetCpuHandle(t.srv));
        D3D12_UNORDERED_ACCESS_VIEW_DESC uv{};
        uv.Format = fmt; uv.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        m_dev->CreateUnorderedAccessView(t.res.Get(), nullptr, &uv, m_srvHeap->GetCpuHandle(t.uav));
        return true;
    };
    for (u32 i = 0; i < 2; ++i)
        if (!make(m_v2Hist[i], DXGI_FORMAT_R16G16B16A16_FLOAT) || !make(m_v2PrevZ[i], DXGI_FORMAT_R16_FLOAT))
        {
            ReleaseV2Textures();
            return false;
        }
    m_v2W = texW; m_v2H = texH;
    m_v2Write = 0;
    m_v2Valid = false;
    return true;
}

// RCAS の出力（RGBA16F。表示解像度）。履歴ではないので ping-pong しない。
bool TaaPass::EnsureRcasOut()
{
    if (m_rcasOut.res) return true;
    if (!m_dev || !m_srvHeap || m_v2W == 0) return false;
    D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = m_v2W; d.Height = m_v2H; d.DepthOrArraySize = 1; d.MipLevels = 1;
    d.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; d.SampleDesc = {1, 0};
    d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    if (FAILED(m_dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&m_rcasOut.res))))
        return false;
    m_rcasOut.state = D3D12_RESOURCE_STATE_COMMON;
    m_rcasOut.srv = m_srvHeap->AllocateIndex();
    m_rcasOut.uav = m_srvHeap->AllocateIndex();
    D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
    sv.Format = d.Format; sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sv.Texture2D.MipLevels = 1;
    m_dev->CreateShaderResourceView(m_rcasOut.res.Get(), &sv, m_srvHeap->GetCpuHandle(m_rcasOut.srv));
    D3D12_UNORDERED_ACCESS_VIEW_DESC uv{};
    uv.Format = d.Format; uv.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    m_dev->CreateUnorderedAccessView(m_rcasOut.res.Get(), nullptr, &uv, m_srvHeap->GetCpuHandle(m_rcasOut.uav));
    return true;
}

// TAAU の出力（履歴の今フレームの側）を鮮鋭化して RCAS の出力へ書く。RcasFeature（AfterUpscale）か、Resolve の中から呼ばれる。
//   入力は「いま書いた履歴」= m_v2Hist[m_v2Write ^ 1]（Resolve が m_v2Write を反転した後）。
void TaaPass::RecordRcas(ID3D12GraphicsCommandList* cmd)
{
    if (!m_rcasPending) return;
    m_rcasPending = false;
    if (s_rcasOwner == this) s_rcasOwner = nullptr;
    if (!cmd || !m_rcasPso || !m_rcasOut.res || !m_v2Hist[0].res) return;
    V2Tex& in = m_v2Hist[m_v2Write ^ 1];
    const D3D12_RESOURCE_STATES kRead = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    auto bar = [&](V2Tex& t, D3D12_RESOURCE_STATES to)
    {
        if (t.state == to) return;
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = t.res.Get(); b.Transition.StateBefore = t.state; b.Transition.StateAfter = to;
        b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        cmd->ResourceBarrier(1, &b);
        t.state = to;
    };
    bar(in, kRead);
    bar(m_rcasOut, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    struct { float params[4]; u32 size[4]; } cb{};
    cb.params[0] = m_rcasCon; cb.params[1] = upscale::RcasLimit();
    cb.size[0] = m_v2W; cb.size[1] = m_v2H;
    cmd->SetComputeRootSignature(m_rcasRootSig.Get());
    cmd->SetPipelineState(m_rcasPso.Get());
    cmd->SetComputeRootDescriptorTable(0, m_srvHeap->GetGpuHandle(in.srv));
    cmd->SetComputeRootDescriptorTable(1, m_srvHeap->GetGpuHandle(m_rcasOut.uav));
    cmd->SetComputeRoot32BitConstants(2, 8, &cb, 0);
    cmd->Dispatch((m_v2W + 7) / 8, (m_v2H + 7) / 8, 1);
    bar(m_rcasOut, kRead);
}

u32 TaaPass::ResolveV2(CommandList& cmd,
                       D3D12_GPU_DESCRIPTOR_HANDLE sceneSrv,
                       D3D12_GPU_DESCRIPTOR_HANDLE depthSrv,
                       const XMFLOAT4X4& invViewProjT,
                       const XMFLOAT4X4& prevViewProjT,
                       const TaaSettings& s,
                       bool taau)
{
    // TAAU: 履歴・prevZ・出力は表示解像度、入力（色・深度・速度・リアクティブ）は内部解像度。native: すべて内部解像度。
    const u32 texW = taau ? m_taauW : m_width, texH = taau ? m_taauH : m_height;
    if (!EnsureV2Textures(texW, texH)) return DescriptorHeap::kInvalidIndex;

    V2Tex& dstH = m_v2Hist[m_v2Write];
    V2Tex& srcH = m_v2Hist[m_v2Write ^ 1];
    V2Tex& dstZ = m_v2PrevZ[m_v2Write];
    V2Tex& srcZ = m_v2PrevZ[m_v2Write ^ 1];
    const D3D12_RESOURCE_STATES kRead = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

    TaaV2CB cb{};
    std::memcpy(cb.invViewProj,  &invViewProjT,  sizeof(cb.invViewProj));
    std::memcpy(cb.prevViewProj, &prevViewProjT, sizeof(cb.prevViewProj));
    const float W = static_cast<float>(m_width), H = static_cast<float>(m_height);   // 内部解像度（ジッタの単位）
    const float TW = static_cast<float>(texW), TH = static_cast<float>(texH);        // 履歴 / 出力の解像度（native では W, H と同じ）
    cb.sizeInv[0] = TW; cb.sizeInv[1] = TH; cb.sizeInv[2] = 1.0f / TW; cb.sizeInv[3] = 1.0f / TH;
    // ジッタ（内部 px）。投影行列へ clip の平行移動 +ndc を足したので、内容は右 / 上へずれる。y は NDC が上向き・画素が下向き。
    cb.jitterFlags[0] = m_lastJitterNdc.x * 0.5f * W;
    cb.jitterFlags[1] = -m_lastJitterNdc.y * 0.5f * H;
    cb.jitterFlags[2] = m_v2Valid ? 1.0f : 0.0f;
    cb.jitterFlags[3] = (m_reactiveValid && s.v2.reactiveEnabled) ? 1.0f : 0.0f;
    cb.fb[0] = std::clamp(s.feedbackMin, 0.0f, 0.99f);
    cb.fb[1] = std::clamp(s.feedbackMax, cb.fb[0], 0.995f);
    cb.fb[2] = std::clamp(s.varianceGamma, 0.1f, 4.0f);
    cb.fb[3] = std::clamp(s.v2.disoccRelDepth, 0.0f, 1.0f);
    cb.st[0] = s.v2.velFeedbackPx;
    cb.st[1] = std::clamp(s.v2.stableGammaMin, 0.1f, 4.0f);
    cb.st[2] = s.v2.stableFrames;
    cb.st[3] = upscale::kStabilityLumaRel;

    auto* native = cmd.GetNative();
    std::vector<D3D12_RESOURCE_BARRIER> bars;
    auto addBar = [&](ID3D12Resource* r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to)
    {
        if (from == to) return;
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = r; b.Transition.StateBefore = from; b.Transition.StateAfter = to;
        b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        bars.push_back(b);
    };
    m_velocityRT->Transition(cmd, kRead);
    addBar(srcH.res.Get(), srcH.state, kRead);   srcH.state = kRead;
    addBar(srcZ.res.Get(), srcZ.state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE); srcZ.state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    addBar(dstH.res.Get(), dstH.state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS); dstH.state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    addBar(dstZ.res.Get(), dstZ.state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS); dstZ.state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    // 深度は呼び出し側の追跡で PIXEL_SHADER_RESOURCE のみ。compute で読むので NON_PIXEL を足し、終わったら戻す。
    addBar(m_v2Depth, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, kRead);
    native->ResourceBarrier(static_cast<UINT>(bars.size()), bars.data());

    native->SetComputeRootSignature(m_v2RootSig.Get());
    native->SetPipelineState(taau ? m_taauPso.Get() : m_v2Pso.Get());
    native->SetComputeRootDescriptorTable(0, sceneSrv);
    native->SetComputeRootDescriptorTable(1, depthSrv);
    native->SetComputeRootDescriptorTable(2, m_srvHeap->GetGpuHandle(m_velocityRT->GetSrvIndex()));
    native->SetComputeRootDescriptorTable(3, m_srvHeap->GetGpuHandle(srcH.srv));
    native->SetComputeRootDescriptorTable(4, m_srvHeap->GetGpuHandle(srcZ.srv));
    // リアクティブが無いフレームは prevZ（R16F）を代わりに束ねる（読まない。有効な記述子を張るだけ）。
    native->SetComputeRootDescriptorTable(5, (m_reactiveValid && m_reactiveSrv.ptr) ? m_reactiveSrv : m_srvHeap->GetGpuHandle(srcZ.srv));
    native->SetComputeRootDescriptorTable(6, m_srvHeap->GetGpuHandle(dstH.uav));
    native->SetComputeRootDescriptorTable(7, m_srvHeap->GetGpuHandle(dstZ.uav));
    native->SetComputeRoot32BitConstants(8, kTaaV2CBNum32, &cb, 0);
    native->Dispatch((texW + 7) / 8, (texH + 7) / 8, 1);

    bars.clear();
    addBar(dstH.res.Get(), dstH.state, kRead); dstH.state = kRead;
    addBar(dstZ.res.Get(), dstZ.state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE); dstZ.state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    addBar(m_v2Depth, kRead, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    native->ResourceBarrier(static_cast<UINT>(bars.size()), bars.data());

    u32 outSrv = dstH.srv;
    m_v2Write ^= 1;
    m_v2Valid = true;
    m_historyValid = false;   // V1 の履歴は更新していない。V1 へ戻ったときは新しく始める
    m_reactiveValid = false; m_v2Depth = nullptr; m_reactiveSrv = {};   // 1 フレーム限り
    m_lastTaau = taau;

    // ---- RCAS（TAAU のときだけ）。履歴は鮮鋭化しない。返すのは RCAS の出力 ----
    if (taau && s.v2.rcasEnabled && m_rcasPso && EnsureRcasOut())
    {
        m_rcasCon = upscale::RcasConstant(s.v2.rcasSharpness);
        m_rcasPending = true;
        m_lastRcas = true;
        outSrv = m_rcasOut.srv;
        if (s_rcasFeatureAlive)
            s_rcasOwner = this;   // AfterUpscale の RcasFeature が書く（GpuTimer::Upscale の区間は Taa と重ならない）
        else
            RecordRcas(native);   // 機能の無い環境（試験）: ここで書く
    }
    return outSrv;
}

// ---------------------------------------------------------------------------
// デバッグ可視化
// ---------------------------------------------------------------------------
void TaaPass::DrawVelocityDebug(CommandList& cmd,
                                D3D12_GPU_DESCRIPTOR_HANDLE velocitySrv,
                                u32 vpLeft, u32 vpTop, u32 vpW, u32 vpH, float scale)
{
    if (!m_debugPso) return;

    TaaDebugCB cb{};
    // ★#16: 速度バッファも RT 全面が有効領域（描く先だけが表示矩形）。
    cb.rectP[0] = 0.0f; cb.rectP[1] = 0.0f; cb.rectP[2] = 1.0f; cb.rectP[3] = 1.0f;
    cb.scale[0] = scale;

    auto* native = cmd.GetNative();
    cmd.SetViewportAndScissor(vpLeft, vpTop, vpW, vpH);
    native->SetGraphicsRootSignature(m_debugRootSig.Get());
    native->SetPipelineState(m_debugPso.Get());
    native->SetGraphicsRootDescriptorTable(0, velocitySrv);
    native->SetGraphicsRoot32BitConstants(1, kTaaDebugCBNum32, &cb, 0);
    native->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    native->IASetVertexBuffers(0, 0, nullptr);
    native->IASetIndexBuffer(nullptr);
    native->DrawInstanced(3, 1, 0, 0);
}

} // namespace dx12e
