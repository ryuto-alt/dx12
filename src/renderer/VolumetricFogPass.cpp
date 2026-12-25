#include "renderer/VolumetricFogPass.h"

#include "graphics/GraphicsDevice.h"
#include "graphics/DescriptorHeap.h"
#include "graphics/Buffer.h"
#include "graphics/FrameResources.h"
#include "graphics/Texture.h"
#include "graphics/DeferredRelease.h"
#include "graphics/PsoCache.h"   // W2-RQ-C12
#include "resource/ShaderCompiler.h"
#include "renderer/VolumetricFogMath.h"
#include "core/PathResolver.h"
#include "core/vfs/Vfs.h"
#include "core/Assert.h"
#include "core/Logger.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>

namespace dx12e
{
using namespace DirectX;

namespace
{

// shaders/fog/FogCommon.hlsli の cbuffer FogParams(b0) とバイト単位で一致させること。
struct FogParamsCB
{
    XMFLOAT4X4 invView;            //   0
    XMFLOAT4X4 prevViewProj;       //  64
    XMFLOAT4X4 cascadeViewProj[4]; // 128
    XMFLOAT4   cascadeSplits;      // 384
    XMFLOAT4   shadowParams;       // 400
    XMFLOAT3   cameraPos; float fogFar;        // 416
    XMFLOAT3   sunDir;    float depthPower;    // 432
    XMFLOAT3   sunColor;  float anisotropy;    // 448
    XMFLOAT3   albedo;    float density;       // 464
    XMFLOAT3   ambient;   float heightFalloff; // 480
    XMFLOAT4   jitter;        // 496
    XMFLOAT4   misc;          // 512
    XMFLOAT4   projParams;    // 528
    XMFLOAT4   clusterParams; // 544
    XMFLOAT4   clusterGrid;   // 560
    XMFLOAT4   rect;          // 576
    XMFLOAT4   depthLin;      // 592
    XMFLOAT4   extend;        // 608
    XMFLOAT4   lightCounts;   // 624
    XMFLOAT4X4 spotShadowMatrix[4]; // 640（転置済み）
};
static_assert(sizeof(FogParamsCB) == 896, "FogParamsCB must match shaders/fog/FogCommon.hlsli");
static_assert(sizeof(FogParamsCB) % 16 == 0, "FogParamsCB must be 16B aligned");

constexpr DXGI_FORMAT kVolumeFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;

// SRV ブロック（8 本）。compute のレンジ (t1,t2) を組み替えるためペアを複製してある。
//   [0]=media [1]=scatter0 | [2]=media [3]=scatter1 | [4]=scatter0 [5]=scatter1 | [6]=integrated [7]=integrated
constexpr u32 kSrvBlockSize = 8;
// UAV ブロック（4 本）: [0]=media [1]=scatter0 [2]=scatter1 [3]=integrated
constexpr u32 kUavBlockSize = 4;

// Halton 列（サブ froxel ジッタ用）。base 2/3/5 の 16 周期。
float Halton(u32 index, u32 base)
{
    float f = 1.0f, r = 0.0f;
    u32   i = index;
    while (i > 0)
    {
        f /= static_cast<float>(base);
        r += f * static_cast<float>(i % base);
        i /= base;
    }
    return r;
}

} // namespace

void VolumetricFogPass::Initialize(GraphicsDevice& device, DescriptorHeap* srvHeap,
                                   const std::wstring& shaderDir)
{
    auto* dev  = device.GetDevice();
    m_srvHeap  = srvHeap;
    m_shaderDir = shaderDir;

    // --- compute ルートシグネチャ ---
    //   [0] CBV b0        : FogParams
    //   [1] SRV t0        : CSM シャドウマップ（Texture2DArray）
    //   [2] SRV t1,t2     : media / history（scatter）または scatter / 未使用（integrate）
    //   [3] UAV u0        : 出力ボリューム（パスごとに差し替え）
    //   [4] SRV t3,t4,t5  : クラスタライト / インデックスリスト / カウント（Step F5）
    //   [5] SRV t6,t7     : スポット影配列 / ポイント影キューブ配列（Step F5）
    //   s0 = 影用の比較サンプラ（RootSignature.cpp の s1 と同一設定）/ s1 = LINEAR CLAMP
    //   DWORD: 2 + 1*5 = 7 / 64
    {
        D3D12_DESCRIPTOR_RANGE ranges[5]{};
        auto setRange = [](D3D12_DESCRIPTOR_RANGE& r, u32 baseReg, u32 count)
        {
            r.RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            r.NumDescriptors     = count;
            r.BaseShaderRegister = baseReg;
            r.RegisterSpace      = 0;
            r.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;
        };
        setRange(ranges[0], 0, 1);   // t0
        setRange(ranges[1], 1, 2);   // t1,t2
        setRange(ranges[3], 3, 3);   // t3,t4,t5
        setRange(ranges[4], 6, 2);   // t6,t7

        ranges[2].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;   // u0
        ranges[2].NumDescriptors     = 1;
        ranges[2].BaseShaderRegister = 0;
        ranges[2].RegisterSpace      = 0;
        ranges[2].OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

        D3D12_ROOT_PARAMETER params[6]{};
        params[0].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[0].Descriptor.ShaderRegister = 0;   // b0
        params[0].ShaderVisibility          = D3D12_SHADER_VISIBILITY_ALL;

        for (u32 i = 0; i < 5; ++i)
        {
            params[1 + i].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[1 + i].DescriptorTable.NumDescriptorRanges = 1;
            params[1 + i].DescriptorTable.pDescriptorRanges   = &ranges[i];
            params[1 + i].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_ALL;
        }

        D3D12_STATIC_SAMPLER_DESC samp[2]{};
        // s0 - 影の比較サンプラ（RootSignature.cpp の s1 を複製）
        samp[0].Filter           = D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;
        samp[0].AddressU         = D3D12_TEXTURE_ADDRESS_MODE_BORDER;
        samp[0].AddressV         = D3D12_TEXTURE_ADDRESS_MODE_BORDER;
        samp[0].AddressW         = D3D12_TEXTURE_ADDRESS_MODE_BORDER;
        samp[0].ComparisonFunc   = D3D12_COMPARISON_FUNC_LESS_EQUAL;
        samp[0].BorderColor      = D3D12_STATIC_BORDER_COLOR_OPAQUE_WHITE;
        samp[0].MaxLOD           = D3D12_FLOAT32_MAX;
        samp[0].ShaderRegister   = 0;
        samp[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        // s1 - LINEAR CLAMP（3D ボリュームのトライリニアサンプル）
        samp[1].Filter           = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        samp[1].AddressU         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samp[1].AddressV         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samp[1].AddressW         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samp[1].ComparisonFunc   = D3D12_COMPARISON_FUNC_NEVER;
        samp[1].BorderColor      = D3D12_STATIC_BORDER_COLOR_TRANSPARENT_BLACK;
        samp[1].MaxLOD           = D3D12_FLOAT32_MAX;
        samp[1].ShaderRegister   = 1;
        samp[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        D3D12_ROOT_SIGNATURE_DESC desc{};
        desc.NumParameters     = _countof(params);
        desc.pParameters       = params;
        desc.NumStaticSamplers = _countof(samp);
        desc.pStaticSamplers   = samp;

        Microsoft::WRL::ComPtr<ID3DBlob> serialized, error;
        ThrowIfFailed(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1,
                                                  &serialized, &error));
        ThrowIfFailed(dev->CreateRootSignature(0, serialized->GetBufferPointer(),
            serialized->GetBufferSize(), IID_PPV_ARGS(&m_computeRS)));
        PsoCacheTagRootSignature(m_computeRS.Get(), serialized->GetBufferPointer(), serialized->GetBufferSize());   // W2-RQ-C12
    }

    // --- 合成ルートシグネチャ（ContactShadowPass と同形）---
    //   [0] CBV b0     : FogParams（ViewZToFroxelW 等を共用するので同じ CB）
    //   [1] SRV t0     : 深度（R32_FLOAT）
    //   [2] SRV t1     : 積分済みボリューム（Texture3D）
    //   s1 = LINEAR CLAMP
    {
        D3D12_DESCRIPTOR_RANGE ranges[2]{};
        for (u32 i = 0; i < 2; ++i)
        {
            ranges[i].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            ranges[i].NumDescriptors     = 1;
            ranges[i].BaseShaderRegister = i;   // t0 / t1
            ranges[i].OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;
        }

        D3D12_ROOT_PARAMETER params[3]{};
        params[0].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[0].Descriptor.ShaderRegister = 0;
        params[0].ShaderVisibility          = D3D12_SHADER_VISIBILITY_PIXEL;
        for (u32 i = 0; i < 2; ++i)
        {
            params[1 + i].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[1 + i].DescriptorTable.NumDescriptorRanges = 1;
            params[1 + i].DescriptorTable.pDescriptorRanges   = &ranges[i];
            params[1 + i].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_PIXEL;
        }

        D3D12_STATIC_SAMPLER_DESC samp{};
        samp.Filter           = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        samp.AddressU         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samp.AddressV         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samp.AddressW         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samp.ComparisonFunc   = D3D12_COMPARISON_FUNC_NEVER;
        samp.BorderColor      = D3D12_STATIC_BORDER_COLOR_TRANSPARENT_BLACK;
        samp.MaxLOD           = D3D12_FLOAT32_MAX;
        samp.ShaderRegister   = 1;   // s1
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
        ThrowIfFailed(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1,
                                                  &serialized, &error));
        ThrowIfFailed(dev->CreateRootSignature(0, serialized->GetBufferPointer(),
            serialized->GetBufferSize(), IID_PPV_ARGS(&m_compositeRS)));
        PsoCacheTagRootSignature(m_compositeRS.Get(), serialized->GetBufferPointer(), serialized->GetBufferSize());   // W2-RQ-C12
    }

    RecreatePipelines(device);

    // ★ディスクリプタは「断片化する前」に確保しておく（AllocateBlock は連続範囲が取れないと throw する）。
    //   ビューの生成はボリュームを遅延確保する EnsureVolumes 側で行う。
    m_srvBlock = m_srvHeap->AllocateBlock(kSrvBlockSize);
    m_uavBlock = m_srvHeap->AllocateBlock(kUavBlockSize);
    // W2-C7: V2 のディスクリプタ（世代 2 組。ボリュームの作り直しで飛行中のフレームが読む方を壊さないため）
    m_v2Block[0] = m_srvHeap->AllocateBlock(kV2BlockSize);
    m_v2Block[1] = m_srvHeap->AllocateBlock(kV2BlockSize);

    m_fogCB = std::make_unique<ConstantBuffer>();
    m_fogCB->Initialize(device, sizeof(FogParamsCB), FrameResources::kFrameCount);
    m_fogCBV2 = std::make_unique<ConstantBuffer>();
    m_fogCBV2->Initialize(device, 576u /* sizeof(FogV2ParamsCB) */, FrameResources::kFrameCount);

    Logger::Info("VolumetricFogPass initialized (froxel {}x{}x{}, volumes are allocated on first use)",
                 kFroxelX, kFroxelY, kFroxelZ);
}

void VolumetricFogPass::Shutdown()
{
    if (m_srvHeap)
    {
        if (m_srvBlock != DescriptorHeap::kInvalidIndex) m_srvHeap->FreeBlock(m_srvBlock, kSrvBlockSize);
        if (m_uavBlock != DescriptorHeap::kInvalidIndex) m_srvHeap->FreeBlock(m_uavBlock, kUavBlockSize);
        for (u32 g = 0; g < 2; ++g)
            if (m_v2Block[g] != DescriptorHeap::kInvalidIndex) m_srvHeap->FreeBlock(m_v2Block[g], kV2BlockSize);
    }
    m_v2Block[0] = m_v2Block[1] = DescriptorHeap::kInvalidIndex;
    m_v2X.Reset(); m_v2H[0].Reset(); m_v2H[1].Reset(); m_v2Sh.Reset(); m_v2Stbn.reset();
    m_v2PsoScatter.Reset(); m_v2PsoTemporal.Reset(); m_v2PsoIntegrate.Reset(); m_v2PsoSh.Reset(); m_v2RS.Reset();
    m_fogCBV2.reset();
    m_v2Active = false;
    m_srvBlock = DescriptorHeap::kInvalidIndex;
    m_uavBlock = DescriptorHeap::kInvalidIndex;
    m_media.Reset();
    m_scatter[0].Reset();
    m_scatter[1].Reset();
    m_integrated.Reset();
    m_fogCB.reset();
    m_psoInject.Reset();
    m_psoScatter.Reset();
    m_psoIntegrate.Reset();
    m_psoComposite.Reset();
    m_computeRS.Reset();
    m_compositeRS.Reset();
    m_srvHeap = nullptr;
}

void VolumetricFogPass::RecreatePipelines(GraphicsDevice& device)
{
    auto* dev = device.GetDevice();

    auto makeCS = [&](const std::wstring& cso, Microsoft::WRL::ComPtr<ID3D12PipelineState>& out)
    {
        auto bc = ShaderCompiler::LoadFromFile(m_shaderDir + cso);
        D3D12_COMPUTE_PIPELINE_STATE_DESC pso{};
        pso.pRootSignature = m_computeRS.Get();
        pso.CS = { bc.GetData(), bc.GetSize() };
        if (PsoCache* pc = PsoCache::Active()) out = pc->CreateCompute(pso, "VolumetricFog");   // W2-RQ-C12
        else ThrowIfFailed(dev->CreateComputePipelineState(&pso, IID_PPV_ARGS(&out)));
    };
    makeCS(L"FogInject_CS.cso",    m_psoInject);
    makeCS(L"FogScatter_CS.cso",   m_psoScatter);
    makeCS(L"FogIntegrate_CS.cso", m_psoIntegrate);

    // 合成 PSO。ブレンド: dst.rgb = src.rgb + dst.rgb * src.a / dst.a はそのまま保存。
    {
        auto vs = ShaderCompiler::LoadFromFile(m_shaderDir + L"FogComposite_VS.cso");
        auto ps = ShaderCompiler::LoadFromFile(m_shaderDir + L"FogComposite_PS.cso");

        D3D12_GRAPHICS_PIPELINE_STATE_DESC pso{};
        pso.pRootSignature = m_compositeRS.Get();
        pso.VS = { vs.GetData(), vs.GetSize() };
        pso.PS = { ps.GetData(), ps.GetSize() };
        pso.InputLayout = { nullptr, 0 };

        pso.RasterizerState.FillMode        = D3D12_FILL_MODE_SOLID;
        pso.RasterizerState.CullMode        = D3D12_CULL_MODE_NONE;
        pso.RasterizerState.DepthClipEnable = TRUE;

        auto& rt = pso.BlendState.RenderTarget[0];
        rt.BlendEnable           = TRUE;
        rt.SrcBlend              = D3D12_BLEND_ONE;
        rt.DestBlend             = D3D12_BLEND_SRC_ALPHA;
        rt.BlendOp               = D3D12_BLEND_OP_ADD;
        rt.SrcBlendAlpha         = D3D12_BLEND_ZERO;
        rt.DestBlendAlpha        = D3D12_BLEND_ONE;
        rt.BlendOpAlpha          = D3D12_BLEND_OP_ADD;
        rt.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;

        pso.DepthStencilState.DepthEnable   = FALSE;
        pso.DepthStencilState.StencilEnable = FALSE;

        pso.SampleMask            = UINT_MAX;
        pso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pso.NumRenderTargets      = 1;
        pso.RTVFormats[0]         = DXGI_FORMAT_R16G16B16A16_FLOAT;   // kSceneColorFormat
        pso.DSVFormat             = DXGI_FORMAT_UNKNOWN;
        pso.SampleDesc            = { 1, 0 };

        if (PsoCache* pc = PsoCache::Active()) m_psoComposite = pc->CreateGraphics(pso, "VolumetricFogComposite");   // W2-RQ-C12
        else ThrowIfFailed(dev->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&m_psoComposite)));
    }
}

bool VolumetricFogPass::EnsureVolumes(GraphicsDevice& device)
{
    if (m_integrated) return true;
    if (m_srvBlock == DescriptorHeap::kInvalidIndex || m_uavBlock == DescriptorHeap::kInvalidIndex)
        return false;

    auto* dev = device.GetDevice();

    // ★このリポジトリに Texture3D の前例は無い（Texture / RenderTarget はどちらも 2D 決め打ち）。
    //   汎用クラスは作らず、ここのローカルラムダで作る（IBLBaker の makeTex と同形で
    //   Dimension と DepthOrArraySize だけが違う）。
    auto makeVolume = [&](Microsoft::WRL::ComPtr<ID3D12Resource>& out, const wchar_t* name)
    {
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;

        D3D12_RESOURCE_DESC desc{};
        desc.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
        desc.Width            = kFroxelX;
        desc.Height           = kFroxelY;
        desc.DepthOrArraySize = static_cast<UINT16>(kFroxelZ);
        desc.MipLevels        = 1;
        desc.Format           = kVolumeFormat;
        desc.SampleDesc       = {1, 0};
        desc.Layout           = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        desc.Flags            = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

        ThrowIfFailed(dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&out)));
        out->SetName(name);
    };

    makeVolume(m_media,       L"FogMediaVolume");
    makeVolume(m_scatter[0],  L"FogScatterVolume0");
    makeVolume(m_scatter[1],  L"FogScatterVolume1");
    makeVolume(m_integrated,  L"FogIntegratedVolume");

    m_mediaState      = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    m_scatterState[0] = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    m_scatterState[1] = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    m_integratedState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

    // SRV（Texture3D）
    {
        D3D12_SHADER_RESOURCE_VIEW_DESC s{};
        s.Format                    = kVolumeFormat;
        s.ViewDimension             = D3D12_SRV_DIMENSION_TEXTURE3D;
        s.Shader4ComponentMapping   = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        s.Texture3D.MostDetailedMip = 0;
        s.Texture3D.MipLevels       = 1;
        s.Texture3D.ResourceMinLODClamp = 0.0f;

        ID3D12Resource* order[kSrvBlockSize] = {
            m_media.Get(),      m_scatter[0].Get(),
            m_media.Get(),      m_scatter[1].Get(),
            m_scatter[0].Get(), m_scatter[1].Get(),
            m_integrated.Get(), m_integrated.Get(),
        };
        for (u32 i = 0; i < kSrvBlockSize; ++i)
            dev->CreateShaderResourceView(order[i], &s, m_srvHeap->GetCpuHandle(m_srvBlock + i));
    }

    // UAV（Texture3D）
    {
        D3D12_UNORDERED_ACCESS_VIEW_DESC u{};
        u.Format                 = kVolumeFormat;
        u.ViewDimension          = D3D12_UAV_DIMENSION_TEXTURE3D;
        u.Texture3D.MipSlice     = 0;
        u.Texture3D.FirstWSlice  = 0;
        u.Texture3D.WSize        = kFroxelZ;

        ID3D12Resource* order[kUavBlockSize] = {
            m_media.Get(), m_scatter[0].Get(), m_scatter[1].Get(), m_integrated.Get(),
        };
        for (u32 i = 0; i < kUavBlockSize; ++i)
            dev->CreateUnorderedAccessView(order[i], nullptr, &u,
                                           m_srvHeap->GetCpuHandle(m_uavBlock + i));
    }

    // 未初期化の履歴を読まないように、最初の 2 フレームは時間再投影を切る
    // （ピンポンの両スロットが 1 回ずつ書かれるまで）。
    m_warmup = 2;

    const double mb = 4.0 * static_cast<double>(kFroxelX) * kFroxelY * kFroxelZ * 8.0 / (1024.0 * 1024.0);
    Logger::Info("VolumetricFogPass: froxel ボリュームを確保しました（{}x{}x{} x4 = {:.1f} MB）",
                 kFroxelX, kFroxelY, kFroxelZ, mb);
    return true;
}

void VolumetricFogPass::Transition(ID3D12GraphicsCommandList* cmd, ID3D12Resource* res,
                                   D3D12_RESOURCE_STATES& state, D3D12_RESOURCE_STATES next)
{
    if (!res || state == next) return;
    D3D12_RESOURCE_BARRIER b{};
    b.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource   = res;
    b.Transition.StateBefore = state;
    b.Transition.StateAfter  = next;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    cmd->ResourceBarrier(1, &b);
    state = next;
}

void VolumetricFogPass::BuildVolumes(ID3D12GraphicsCommandList* cmd, GraphicsDevice& device,
                                     const VolumetricFogSettings& s, const ViewParams& v,
                                     u32 frameIndex)
{
    if (!cmd || !IsReady()) return;
    // W2-C7: version=2 は別経路（V1 の .cso・定数バッファ・3D テクスチャには触れない）。作れなければ V1 へ戻す。
    m_v2Active = false;
    if (s.version == 2 && !m_v2PsoFailed && EnsureV2(device, v.sliceCount, cmd))
    {
        BuildVolumesV2(cmd, device, s, v, frameIndex);
        return;
    }
    if (!EnsureVolumes(device)) return;

    const u32 cur  = m_cur;
    const u32 prev = 1u - m_cur;

    // --- 定数バッファを埋める ---
    FogParamsCB cb{};
    // HLSL は mul(row, mat) 規約なので全行列を転置して入れる。
    // ★view の逆行列は「回転+平行移動だけ」という前提の transpose 近似ではなく、
    //   ちゃんと XMMatrixInverse で作る（スケール付きビュー行列でも壊れない）。
    XMStoreFloat4x4(&cb.invView, XMMatrixTranspose(XMMatrixInverse(nullptr, v.view)));
    XMStoreFloat4x4(&cb.prevViewProj, XMMatrixTranspose(v.prevViewProj));
    for (u32 i = 0; i < 4; ++i)
    {
        XMMATRIX c = v.cascadeViewProj ? XMLoadFloat4x4(&v.cascadeViewProj[i]) : XMMatrixIdentity();
        XMStoreFloat4x4(&cb.cascadeViewProj[i], XMMatrixTranspose(c));
    }
    cb.cascadeSplits = v.cascadeSplits;
    cb.shadowParams  = v.shadowParams;

    const float fogFar = (std::max)(s.distance, 1.0f);
    cb.cameraPos  = v.cameraPos;
    cb.fogFar     = fogFar;
    cb.sunDir     = v.sunDir;
    cb.depthPower = (std::min)((std::max)(s.depthDistribution, 1.0f), 4.0f);
    cb.sunColor   = v.sunColor;
    cb.anisotropy = (std::min)((std::max)(s.anisotropy, -0.9f), 0.9f);
    cb.albedo     = s.albedo;
    cb.density    = (std::max)(s.density, 0.0f);
    cb.ambient    = s.ambient;
    cb.heightFalloff = (std::max)(s.heightFalloff, 0.0f);

    // サブ froxel ジッタ（Halton(2,3,5) 16 周期）。
    // ★時間再投影が無効なときはジッタも 0 にする。回しっぱなしだとフォグがチラつくだけになる。
    const bool useTemporal = s.temporal && (m_warmup == 0);
    if (s.temporal)
    {
        const u32 j = static_cast<u32>(m_frameCounter % 16) + 1;
        cb.jitter = {Halton(j, 2) - 0.5f, Halton(j, 3) - 0.5f, Halton(j, 5) - 0.5f, 1.0f};
    }
    else
    {
        cb.jitter = {0.0f, 0.0f, 0.0f, 1.0f};
    }
    // .w = 現フレームの比率。1.0 = 履歴を使わない。
    cb.jitter.w = useTemporal
                ? (std::min)((std::max)(s.temporalBlend, 0.01f), 1.0f)
                : 1.0f;

    cb.misc = {s.heightRef,
               s.extendBeyondRange ? 1.0f : 0.0f,
               static_cast<float>(s.debugMode),
               (std::max)(s.sunIntensity, 0.0f)};
    cb.projParams = {1.0f / ((v.proj11 != 0.0f) ? v.proj11 : 1.0f),
                     1.0f / ((v.proj22 != 0.0f) ? v.proj22 : 1.0f),
                     v.spotShadowTexel, v.pointShadowNear};
    cb.clusterParams = v.clusterParams;
    cb.clusterGrid   = v.clusterGrid;
    // クラスタライトの散乱を使わない設定なら .w を落として compute 側の分岐を切る。
    if (!s.lightScattering) cb.clusterGrid.w = 0.0f;
    cb.lightCounts = {static_cast<float>(v.numLights),
                      static_cast<float>(v.maxPerCluster), v.physicalUnits ? 1.0f : 0.0f, 0.0f};
    for (u32 i = 0; i < 4; ++i)
    {
        if (v.spotShadowMatrixTransposed) cb.spotShadowMatrix[i] = v.spotShadowMatrixTransposed[i];
        else                              XMStoreFloat4x4(&cb.spotShadowMatrix[i], XMMatrixIdentity());
    }
    cb.rect     = {static_cast<float>(v.vpLeft), static_cast<float>(v.vpTop),
                   static_cast<float>(v.vpW),    static_cast<float>(v.vpH)};
    cb.depthLin = {v.nearZ, v.farZ, 0.0f, 0.0f};
    // フォグ距離の外側を延長する解析フォグ（§2.1.4）。
    // 均質媒質の閉形式は ∫S·T = Lin·albedo·(1-T) なので、gExtend.xyz には
    // 「等方近似した in-scattered radiance × 散乱アルベド」を入れる（方向依存は捨てる。
    // 遠景なので位相関数の差は見えない）。σ_t は高さ減衰を無視した基準密度を使う。
    if (s.extendBeyondRange)
    {
        const float iso = 1.0f / (4.0f * 3.14159265359f);
        const float sx  = (s.ambient.x + v.sunColor.x * cb.misc.w) * iso * s.albedo.x;
        const float sy  = (s.ambient.y + v.sunColor.y * cb.misc.w) * iso * s.albedo.y;
        const float sz  = (s.ambient.z + v.sunColor.z * cb.misc.w) * iso * s.albedo.z;
        cb.extend = {sx, sy, sz, cb.density};
    }
    else
    {
        cb.extend = {0.0f, 0.0f, 0.0f, 0.0f};
    }

    m_fogCB->Update(&cb, sizeof(cb), frameIndex);

    auto uavBarrier = [&](ID3D12Resource* res)
    {
        D3D12_RESOURCE_BARRIER b{};
        b.Type          = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        b.UAV.pResource = res;
        cmd->ResourceBarrier(1, &b);
    };

    cmd->SetComputeRootSignature(m_computeRS.Get());
    cmd->SetComputeRootConstantBufferView(0, m_fogCB->GetGpuAddress(frameIndex));

    constexpr u32 kGx = (kFroxelX + 7) / 8;   // 20
    constexpr u32 kGy = (kFroxelY + 7) / 8;   // 12（90 は 8 の倍数ではないのでシェーダ側で境界チェック）

    // ---- ① 注入 ----
    Transition(cmd, m_media.Get(), m_mediaState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    cmd->SetComputeRootDescriptorTable(3, m_srvHeap->GetGpuHandle(m_uavBlock + 0));
    cmd->SetPipelineState(m_psoInject.Get());
    cmd->Dispatch(kGx, kGy, kFroxelZ);
    uavBarrier(m_media.Get());

    // ---- ② 散乱 + 時間再投影 ----
    Transition(cmd, m_media.Get(), m_mediaState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    Transition(cmd, m_scatter[prev].Get(), m_scatterState[prev],
               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    Transition(cmd, m_scatter[cur].Get(), m_scatterState[cur],
               D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

    if (v.csmSrv.ptr) cmd->SetComputeRootDescriptorTable(1, v.csmSrv);
    // SRV レンジ (t1,t2) は「media, history」のペアを指す必要がある。
    // ブロックは [0]=media [1]=scatter0 / [2]=media [3]=scatter1 の並びなので、
    // 履歴が scatter0 なら +0、scatter1 なら +2。
    cmd->SetComputeRootDescriptorTable(2, m_srvHeap->GetGpuHandle(m_srvBlock + (prev == 0 ? 0u : 2u)));
    cmd->SetComputeRootDescriptorTable(3, m_srvHeap->GetGpuHandle(m_uavBlock + 1 + cur));
    if (v.clusterSrv.ptr)        cmd->SetComputeRootDescriptorTable(4, v.clusterSrv);
    if (v.punctualShadowSrv.ptr) cmd->SetComputeRootDescriptorTable(5, v.punctualShadowSrv);
    cmd->SetPipelineState(m_psoScatter.Get());
    cmd->Dispatch(kGx, kGy, kFroxelZ);
    uavBarrier(m_scatter[cur].Get());

    // ---- ③ Z 積分 ----
    Transition(cmd, m_scatter[cur].Get(), m_scatterState[cur],
               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    Transition(cmd, m_integrated.Get(), m_integratedState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    // レンジ (t1,t2) の t1 に scatter[cur] が来るペア: [4]=scatter0 [5]=scatter1。
    cmd->SetComputeRootDescriptorTable(2, m_srvHeap->GetGpuHandle(m_srvBlock + 4 + cur));
    cmd->SetComputeRootDescriptorTable(3, m_srvHeap->GetGpuHandle(m_uavBlock + 3));
    cmd->SetPipelineState(m_psoIntegrate.Get());
    cmd->Dispatch(kGx, kGy, 1);

    Transition(cmd, m_integrated.Get(), m_integratedState,
               D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

    m_cur = prev;
    ++m_frameCounter;
    if (m_warmup > 0) --m_warmup;
}

void VolumetricFogPass::Composite(ID3D12GraphicsCommandList* cmd,
                                  D3D12_GPU_DESCRIPTOR_HANDLE depthSrvGpu,
                                  u32 vpLeft, u32 vpTop, u32 vpW, u32 vpH, u32 frameIndex)
{
    if (!cmd || !m_psoComposite || !(m_v2Active ? m_v2X != nullptr : m_integrated != nullptr)) return;
    if (vpW == 0 || vpH == 0) return;

    // ★ビューポートをシーンのサブ矩形に合わせる。こうすると FSTriVS の uv がそのまま
    //   ビューポートローカル UV になり、RT 座標との差分補正が要らない
    //   （＝「エディタでだけフォグが横にずれる」罠が原理的に起きない）。
    D3D12_VIEWPORT vp{static_cast<float>(vpLeft), static_cast<float>(vpTop),
                      static_cast<float>(vpW),    static_cast<float>(vpH), 0.0f, 1.0f};
    D3D12_RECT     sc{static_cast<LONG>(vpLeft), static_cast<LONG>(vpTop),
                      static_cast<LONG>(vpLeft + vpW), static_cast<LONG>(vpTop + vpH)};

    cmd->SetGraphicsRootSignature(m_compositeRS.Get());
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    cmd->IASetVertexBuffers(0, 0, nullptr);
    cmd->IASetIndexBuffer(nullptr);
    cmd->RSSetViewports(1, &vp);
    cmd->RSSetScissorRects(1, &sc);

    cmd->SetPipelineState(m_psoComposite.Get());
    cmd->SetGraphicsRootConstantBufferView(0, m_fogCB->GetGpuAddress(frameIndex));
    cmd->SetGraphicsRootDescriptorTable(1, depthSrvGpu);
    cmd->SetGraphicsRootDescriptorTable(2, IntegratedSrvGpu());   // V1: m_srvBlock + 6（従来と同じ）/ V2: X の SRV
    cmd->DrawInstanced(3, 1, 0, 0);
}

// ===========================================================================
// W2-C7 LS-05a: フォグ V2（volumetricFog.version=2）。V1 の経路・.cso・定数バッファには 1 バイトも触れない。
//   3D テクスチャは 3 枚（スライス数 Z、160x90xZ の RGBA16F）:
//     X       … 散乱の出力（CSScatter）→ 時間フィルタが読む → 積分の出力（CSIntegrate）。X は時間フィルタの後は読まれないので別名で使い回せる。
//     H0 / H1 … 履歴のピンポン（前 = 再投影で読む / 次 = 時間フィルタが書く）。同じテクスチャを読みながら書かない
//               （隣のタイルの書き込みの有無で結果が変わる非決定を避ける。D3D12 は 1 つのサブリソースを SRV と UAV で同時に張れない）。
//   バインドレス（ルートシグネチャは CBV b0 / b1 と静的サンプラだけ）。
// ===========================================================================
namespace
{

// shaders/fog/FogV2.hlsli の cbuffer FogV2Params(b1) とバイト単位で一致させること。
struct FogV2ParamsCB
{
    u32 idxA[4];          //   0
    u32 idxB[4];          //  16
    u32 idxC[4];          //  32
    u32 vol[4];           //  48
    u32 vol2[4];          //  64
    u32 dims[4];          //  80
    XMFLOAT4 phaseA;      //  96
    XMFLOAT4 cloud;       // 112
    XMFLOAT4 temporal;    // 128
    XMFLOAT4 ddgi[10];    // 144
    XMFLOAT4 ddgiBias;    // 304
    XMFLOAT4X4 staticVP[3];   // 320
    XMFLOAT4 staticWrap[3];   // 512
    XMFLOAT4 sh;          // 560
};
static_assert(sizeof(FogV2ParamsCB) == 576, "FogV2ParamsCB must match shaders/fog/FogV2.hlsli");

constexpr u32 kV2FlagStbn = 1u, kV2FlagVarClip = 2u, kV2FlagCloud = 4u, kV2FlagAtmos = 8u, kV2FlagDdgi = 16u,
              kV2FlagStaticCsm = 32u, kV2FlagSkySh = 64u, kV2FlagSpatial = 128u;
constexpr u32 kNone = VolumetricFogPass::ViewParams::kNoIndex;

// STBN（tools/gen/blue_noise.py の出力。DX10 ヘッダ付き DDS の R8_UNORM Texture2DArray 64x64x32）を読む。失敗なら空。
std::vector<u8> LoadStbnDds()
{
    // ★vfs 経由（配布ゲームでは assets が game.unopak の中。ifstream で直に開くと必ず失敗して、フォグがジッタに落ちていた）
    std::vector<u8> all = vfs::ReadEngineAsset("engine/noise/stbn_scalar_64x64x32.dds");
    if (all.empty()) return {};
    constexpr size_t kHeader = 4 + 124 + 20, kBytes = 64u * 64u * 32u;
    if (all.size() < kHeader + kBytes) return {};
    auto rd = [&](size_t off) { u32 v; std::memcpy(&v, all.data() + off, 4); return v; };
    //   DDS_HEADER: dwSize@4 / dwHeight@12 / dwWidth@16 / ddspf.dwFourCC@84。DDS_HEADER_DXT10（@128）: dxgiFormat@128 / arraySize@140。
    if (rd(0) != 0x20534444u /* 'DDS ' */ || rd(4) != 124u || rd(84) != 0x30315844u /* 'DX10' */) return {};
    if (rd(12) != 64u || rd(16) != 64u) return {};
    if (rd(128) != static_cast<u32>(DXGI_FORMAT_R8_UNORM) || rd(140) != 32u) return {};
    return std::vector<u8>(all.begin() + static_cast<std::ptrdiff_t>(kHeader),
                           all.begin() + static_cast<std::ptrdiff_t>(kHeader + kBytes));
}

} // namespace

VolumetricFogPass::VolumetricFogPass() = default;
VolumetricFogPass::~VolumetricFogPass() = default;

bool VolumetricFogPass::CreateV2Pipelines(GraphicsDevice& device)
{
    if (m_v2PsoScatter && m_v2PsoTemporal && m_v2PsoIntegrate && m_v2PsoSh) return true;
    if (m_v2PsoFailed) return false;
    auto* dev = device.GetDevice();
    try
    {
        if (!m_v2RS)
        {
            D3D12_ROOT_PARAMETER params[2]{};
            for (u32 i = 0; i < 2; ++i)
            {
                params[i].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
                params[i].Descriptor.ShaderRegister = i;   // b0 = FogParams / b1 = FogV2Params
                params[i].ShaderVisibility          = D3D12_SHADER_VISIBILITY_ALL;
            }
            D3D12_STATIC_SAMPLER_DESC samp[2]{};
            samp[0].Filter           = D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;   // s0: 影の比較（バイリニア = 2x2 PCF）
            samp[0].AddressU = samp[0].AddressV = samp[0].AddressW = D3D12_TEXTURE_ADDRESS_MODE_BORDER;
            samp[0].ComparisonFunc   = D3D12_COMPARISON_FUNC_LESS_EQUAL;
            samp[0].BorderColor      = D3D12_STATIC_BORDER_COLOR_OPAQUE_WHITE;
            samp[0].MaxLOD           = D3D12_FLOAT32_MAX;
            samp[0].ShaderRegister   = 0;
            samp[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            samp[1].Filter           = D3D12_FILTER_MIN_MAG_MIP_LINEAR;                    // s1: LINEAR CLAMP
            samp[1].AddressU = samp[1].AddressV = samp[1].AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            samp[1].ComparisonFunc   = D3D12_COMPARISON_FUNC_NEVER;
            samp[1].BorderColor      = D3D12_STATIC_BORDER_COLOR_TRANSPARENT_BLACK;
            samp[1].MaxLOD           = D3D12_FLOAT32_MAX;
            samp[1].ShaderRegister   = 1;
            samp[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

            D3D12_ROOT_SIGNATURE_DESC desc{};
            desc.NumParameters     = _countof(params);
            desc.pParameters       = params;
            desc.NumStaticSamplers = _countof(samp);
            desc.pStaticSamplers   = samp;
            desc.Flags             = D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED;
            Microsoft::WRL::ComPtr<ID3DBlob> serialized, error;
            ThrowIfFailed(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &error));
            ThrowIfFailed(dev->CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(),
                                                   IID_PPV_ARGS(&m_v2RS)));
            PsoCacheTagRootSignature(m_v2RS.Get(), serialized->GetBufferPointer(), serialized->GetBufferSize());   // W2-RQ-C12
        }
        auto makeCS = [&](const wchar_t* cso, Microsoft::WRL::ComPtr<ID3D12PipelineState>& out)
        {
            auto bc = ShaderCompiler::LoadFromFile(m_shaderDir + cso);
            D3D12_COMPUTE_PIPELINE_STATE_DESC pso{};
            pso.pRootSignature = m_v2RS.Get();
            pso.CS = { bc.GetData(), bc.GetSize() };
            if (PsoCache* pc = PsoCache::Active()) out = pc->CreateCompute(pso, "VolumetricFogV2");   // W2-RQ-C12
            else ThrowIfFailed(dev->CreateComputePipelineState(&pso, IID_PPV_ARGS(&out)));
        };
        makeCS(L"FogScatterV2_CS.cso",   m_v2PsoScatter);
        makeCS(L"FogTemporalV2_CS.cso",  m_v2PsoTemporal);
        makeCS(L"FogIntegrateV2_CS.cso", m_v2PsoIntegrate);
        makeCS(L"FogSkyShV2_CS.cso",     m_v2PsoSh);
    }
    catch (const std::exception& e)
    {
        Logger::Warn("VolumetricFogPass: フォグ V2 のシェーダを用意できませんでした（{}）。V1 の経路へ戻します", e.what());
        m_v2PsoScatter.Reset(); m_v2PsoTemporal.Reset(); m_v2PsoIntegrate.Reset(); m_v2PsoSh.Reset();
        m_v2PsoFailed = true;
        return false;
    }
    return true;
}

bool VolumetricFogPass::EnsureV2(GraphicsDevice& device, u32 sliceCount, ID3D12GraphicsCommandList* cmd)
{
    if (!CreateV2Pipelines(device)) return false;
    if (m_v2Block[0] == DescriptorHeap::kInvalidIndex || m_v2Block[1] == DescriptorHeap::kInvalidIndex) return false;
    sliceCount = (std::min)((std::max)(sliceCount, 8u), 128u);
    auto* dev = device.GetDevice();

    const bool needVolumes = !m_v2X || m_v2Z != sliceCount;
    if (!needVolumes && m_v2Sh && m_v2StbnTried) return true;

    if (needVolumes)
    {
        // 作り直し: 古いテクスチャは GPU が使い終わるまで遅延解放。ディスクリプタは別の世代のブロックへ書く
        // （飛行中のフレームが読んでいる方は触らない）。
        const bool regen = (m_v2X != nullptr);
        if (regen)
        {
            DeferredRelease::Defer(std::move(m_v2X), nullptr);
            DeferredRelease::Defer(std::move(m_v2H[0]), nullptr);
            DeferredRelease::Defer(std::move(m_v2H[1]), nullptr);
            m_v2Gen ^= 1u;
        }
        auto makeVolume = [&](Microsoft::WRL::ComPtr<ID3D12Resource>& out, const wchar_t* name)
        {
            D3D12_HEAP_PROPERTIES heap{};
            heap.Type = D3D12_HEAP_TYPE_DEFAULT;
            D3D12_RESOURCE_DESC desc{};
            desc.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
            desc.Width            = kFroxelX;
            desc.Height           = kFroxelY;
            desc.DepthOrArraySize = static_cast<UINT16>(sliceCount);
            desc.MipLevels        = 1;
            desc.Format           = kVolumeFormat;
            desc.SampleDesc       = {1, 0};
            desc.Layout           = D3D12_TEXTURE_LAYOUT_UNKNOWN;
            desc.Flags            = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
            ThrowIfFailed(dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&out)));
            out->SetName(name);
        };
        makeVolume(m_v2X,    L"FogV2Scatter");
        makeVolume(m_v2H[0], L"FogV2History0");
        makeVolume(m_v2H[1], L"FogV2History1");
        m_v2XState = m_v2HState[0] = m_v2HState[1] = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        m_v2Z = sliceCount;
        m_v2Warmup = 2;
        m_v2Cur = 0;

        D3D12_SHADER_RESOURCE_VIEW_DESC s{};
        s.Format = kVolumeFormat; s.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
        s.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        s.Texture3D.MipLevels = 1;
        D3D12_UNORDERED_ACCESS_VIEW_DESC u{};
        u.Format = kVolumeFormat; u.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE3D;
        u.Texture3D.WSize = sliceCount;
        ID3D12Resource* vols[3] = { m_v2X.Get(), m_v2H[0].Get(), m_v2H[1].Get() };
        const u32 b = m_v2Block[m_v2Gen];
        for (u32 i = 0; i < 3; ++i)
        {
            dev->CreateShaderResourceView(vols[i], &s, m_srvHeap->GetCpuHandle(b + i * 2));
            dev->CreateUnorderedAccessView(vols[i], nullptr, &u, m_srvHeap->GetCpuHandle(b + i * 2 + 1));
        }
        const double mib = 3.0 * kFroxelX * kFroxelY * sliceCount * 8.0 / (1024.0 * 1024.0);
        Logger::Info("VolumetricFogPass: フォグ V2 のボリュームを確保しました（{}x{}x{} x3 = {:.1f} MiB）", kFroxelX, kFroxelY, sliceCount, mib);
    }

    // 空の SH（64B。RWByteAddressBuffer + 生の SRV）と STBN は 1 度だけ作る。
    if (!m_v2Sh)
    {
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; d.Width = 64; d.Height = 1; d.DepthOrArraySize = 1; d.MipLevels = 1;
        d.SampleDesc = {1, 0}; d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR; d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        ThrowIfFailed(dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                                   IID_PPV_ARGS(&m_v2Sh)));
        m_v2Sh->SetName(L"FogV2SkySh");
        m_v2ShState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    }
    if (!m_v2StbnTried && cmd)
    {
        m_v2StbnTried = true;
        const std::vector<u8> data = LoadStbnDds();
        if (!data.empty())
        {
            D3D12_RESOURCE_DESC d{};
            d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = 64; d.Height = 64; d.DepthOrArraySize = 32; d.MipLevels = 1;
            d.Format = DXGI_FORMAT_R8_UNORM; d.SampleDesc = {1, 0}; d.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
            std::vector<D3D12_SUBRESOURCE_DATA> sub(32);
            for (u32 i = 0; i < 32; ++i)
            {
                sub[i].pData = data.data() + static_cast<size_t>(i) * 4096u;
                sub[i].RowPitch = 64;
                sub[i].SlicePitch = 4096;
            }
            m_v2Stbn = std::make_unique<Texture>();
            m_v2Stbn->Initialize(device, cmd, d, sub.data(), 32);
            m_v2Stbn->FinishUpload();
            // 計算から引くので PIXEL に NON_PIXEL を足した読み取り状態に置く（以後ずっとこの状態）
            D3D12_RESOURCE_BARRIER b{};
            b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b.Transition.pResource = m_v2Stbn->GetResource();
            b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            b.Transition.StateBefore = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
            b.Transition.StateAfter  = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            cmd->ResourceBarrier(1, &b);
            m_v2StbnReady = true;
        }
        else
            Logger::Warn("VolumetricFogPass: STBN（assets/engine/noise/stbn_scalar_64x64x32.dds）を読めません。stbnJitter は Halton のジッタのままです");
    }
    // 世代ごとのディスクリプタ（SH / STBN）。
    {
        const u32 b = m_v2Block[m_v2Gen];
        D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
        sv.Format = DXGI_FORMAT_R32_TYPELESS; sv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        sv.Buffer.NumElements = 16; sv.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
        dev->CreateShaderResourceView(m_v2Sh.Get(), &sv, m_srvHeap->GetCpuHandle(b + 7));
        D3D12_UNORDERED_ACCESS_VIEW_DESC uv{};
        uv.Format = DXGI_FORMAT_R32_TYPELESS; uv.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        uv.Buffer.NumElements = 16; uv.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
        dev->CreateUnorderedAccessView(m_v2Sh.Get(), nullptr, &uv, m_srvHeap->GetCpuHandle(b + 8));
        if (m_v2Stbn) m_v2Stbn->CreateArraySRV(device, m_srvHeap->GetCpuHandle(b + 6));
    }
    return true;
}

D3D12_GPU_DESCRIPTOR_HANDLE VolumetricFogPass::IntegratedSrvGpu() const
{
    if (m_v2Active && m_srvHeap) return m_srvHeap->GetGpuHandle(m_v2Block[m_v2Gen] + 0);
    if (m_srvHeap && m_srvBlock != DescriptorHeap::kInvalidIndex) return m_srvHeap->GetGpuHandle(m_srvBlock + 6);
    return {};
}

u32 VolumetricFogPass::IntegratedSrvIndex() const
{
    if (m_v2Active) return m_v2Block[m_v2Gen] + 0;
    if (m_integrated && m_srvBlock != DescriptorHeap::kInvalidIndex) return m_srvBlock + 6;
    return DescriptorHeap::kInvalidIndex;
}

u64 VolumetricFogPass::V2VolumeBytes() const
{
    return m_v2X ? 3ull * kFroxelX * kFroxelY * m_v2Z * 8ull : 0ull;
}

void VolumetricFogPass::BuildVolumesV2(ID3D12GraphicsCommandList* cmd, GraphicsDevice& device,
                                       const VolumetricFogSettings& s, const ViewParams& v, u32 frameIndex)
{
    (void)device;
    const u32 Z    = m_v2Z;
    const u32 prev = 1u - m_v2Cur;   // 履歴（前）
    const u32 next = m_v2Cur;        // 履歴（次）
    const u32 blk  = m_v2Block[m_v2Gen];

    // --- b0（FogParams。V1 と同じ配置）---
    FogParamsCB cb{};
    XMStoreFloat4x4(&cb.invView, XMMatrixTranspose(XMMatrixInverse(nullptr, v.view)));
    XMStoreFloat4x4(&cb.prevViewProj, XMMatrixTranspose(v.prevViewProj));
    for (u32 i = 0; i < 4; ++i)
    {
        XMMATRIX c = v.cascadeViewProj ? XMLoadFloat4x4(&v.cascadeViewProj[i]) : XMMatrixIdentity();
        XMStoreFloat4x4(&cb.cascadeViewProj[i], XMMatrixTranspose(c));
    }
    cb.cascadeSplits = v.cascadeSplits;
    cb.shadowParams  = v.shadowParams;
    const float fogFar = (std::max)(s.distance, 1.0f);
    cb.cameraPos  = v.cameraPos;
    cb.fogFar     = fogFar;
    cb.sunDir     = v.sunDir;
    cb.depthPower = (std::min)((std::max)(s.depthDistribution, 1.0f), 4.0f);
    cb.sunColor   = v.sunColor;
    cb.anisotropy = (std::min)((std::max)(s.anisotropy, -0.9f), 0.9f);   // V2 のシェーダは位相関数に使わない（HG + Draine）
    cb.albedo     = s.albedo;
    cb.density    = (std::max)(s.density, 0.0f);
    cb.ambient    = s.ambient;
    cb.heightFalloff = (std::max)(s.heightFalloff, 0.0f);

    const bool temporalOn = s.temporal;
    const bool resetHist  = v.deterministic || m_v2Warmup > 0 || !temporalOn;
    const u64  frame      = v.deterministic ? 0u : m_frameCounter;
    if (temporalOn)
    {
        const u32 j = static_cast<u32>(frame % 16) + 1;   // 決定論の撮影は位相 0 に固定される
        cb.jitter = {Halton(j, 2) - 0.5f, Halton(j, 3) - 0.5f, Halton(j, 5) - 0.5f, 1.0f};
    }
    else
        cb.jitter = {0.0f, 0.0f, 0.0f, 1.0f};
    cb.jitter.w = 1.0f;   // V2 の時間フィルタの比率は FogV2Params の temporal を読む
    cb.misc = {s.heightRef, s.extendBeyondRange ? 1.0f : 0.0f, static_cast<float>(s.debugMode), (std::max)(s.sunIntensity, 0.0f)};
    cb.projParams = {1.0f / ((v.proj11 != 0.0f) ? v.proj11 : 1.0f), 1.0f / ((v.proj22 != 0.0f) ? v.proj22 : 1.0f),
                     v.spotShadowTexel, v.pointShadowNear};
    cb.clusterParams = v.clusterParams;
    cb.clusterGrid   = v.clusterGrid;
    if (!s.lightScattering) cb.clusterGrid.w = 0.0f;
    cb.lightCounts = {static_cast<float>(v.numLights), static_cast<float>(v.maxPerCluster), v.physicalUnits ? 1.0f : 0.0f, s.localLightRadius};
    for (u32 i = 0; i < 4; ++i)
    {
        if (v.spotShadowMatrixTransposed) cb.spotShadowMatrix[i] = v.spotShadowMatrixTransposed[i];
        else                              XMStoreFloat4x4(&cb.spotShadowMatrix[i], XMMatrixIdentity());
    }
    cb.rect     = {static_cast<float>(v.vpLeft), static_cast<float>(v.vpTop), static_cast<float>(v.vpW), static_cast<float>(v.vpH)};
    cb.depthLin = {v.nearZ, v.farZ, s.spatialFilter ? 1.0f : 0.0f, 0.0f};
    // 大気が ON のとき extendBeyondRange は自動で切る（遠景は AP に任せる。二重に霞まない）
    if (s.extendBeyondRange && !v.atmosphereOn)
    {
        const float iso = 1.0f / (4.0f * 3.14159265359f);
        cb.extend = {(s.ambient.x + v.sunColor.x * cb.misc.w) * iso * s.albedo.x,
                     (s.ambient.y + v.sunColor.y * cb.misc.w) * iso * s.albedo.y,
                     (s.ambient.z + v.sunColor.z * cb.misc.w) * iso * s.albedo.z, cb.density};
    }
    else cb.extend = {0.0f, 0.0f, 0.0f, 0.0f};
    m_fogCB->Update(&cb, sizeof(cb), frameIndex);

    // --- 時間フィルタの混ぜ率: 太陽が 0.5° 以上動いた / 色が 5% 以上変わったら 4 フレームだけ 0.5 ---
    {
        if (m_haveLastSun)
        {
            const XMVECTOR a = XMVector3Normalize(XMLoadFloat3(&v.sunDir));
            const XMVECTOR b = XMVector3Normalize(XMLoadFloat3(&m_lastSunDir));
            const float c = (std::min)((std::max)(XMVectorGetX(XMVector3Dot(a, b)), -1.0f), 1.0f);
            const float ang = std::acos(c) * 180.0f / 3.14159265f;
            const XMVECTOR c0 = XMLoadFloat3(&m_lastSunColor), c1 = XMLoadFloat3(&v.sunColor);
            const float denom = (std::max)(XMVectorGetX(XMVector3Length(c0)), 1.0e-4f);
            const float dc = XMVectorGetX(XMVector3Length(XMVectorSubtract(c1, c0))) / denom;
            if (ang >= fogmath::kSunMoveDegrees || dc >= fogmath::kSunColorChange)
                m_v2Burst = static_cast<u32>(fogmath::kTemporalBurstFrames);
        }
        m_lastSunDir = v.sunDir; m_lastSunColor = v.sunColor; m_haveLastSun = true;
    }
    float blendBase = (std::min)((std::max)(s.temporalBlend, 0.01f), 1.0f);
    if (s.varianceClip) blendBase = (std::min)(blendBase, 0.05f);   // 分散クリップがあるので履歴を長く効かせてよい（Epic 0.05）
    const float alpha = resetHist ? 1.0f : fogmath::TemporalBlend(blendBase, static_cast<int>(m_v2Burst));

    // --- b1（FogV2Params）---
    const bool skyShOn = s.ambientMode >= 1 && v.skyCubeSrvIndex != kNone;
    FogV2ParamsCB c2{};
    const bool staticOn = v.staticCsmValid && v.csmStaticSrvIndex != kNone;
    c2.idxA[0] = v.csmSrvIndex; c2.idxA[1] = staticOn ? v.csmStaticSrvIndex : kNone;
    c2.idxA[2] = v.clusterSrvIndex; c2.idxA[3] = v.punctualSrvIndex;
    const bool cloudOn = s.cloudShadow && v.cloudShadowSrvIndex != kNone && v.atmosphereSrvBase != kNone;
    c2.idxB[0] = cloudOn ? v.cloudShadowSrvIndex : kNone;
    const bool stbnOn = s.stbnJitter && temporalOn && m_v2StbnReady;
    c2.idxB[1] = stbnOn ? blk + 6 : kNone;
    c2.idxB[2] = skyShOn ? blk + 7 : kNone;
    c2.idxB[3] = v.atmosphereSrvBase;
    const bool ddgiOn = s.ambientMode == 2 && v.ddgiActive && v.ddgiIrradianceIndex != kNone
                     && v.ddgiDistanceIndex != kNone && v.ddgiProbeDataIndex != kNone;
    c2.idxC[0] = v.ddgiIrradianceIndex; c2.idxC[1] = v.ddgiDistanceIndex; c2.idxC[2] = v.ddgiProbeDataIndex; c2.idxC[3] = 0;
    c2.vol[0] = blk + 1;                        // X の UAV
    c2.vol[1] = blk + 0;                        // X の SRV
    c2.vol[2] = blk + 2 + 2 * prev;             // 履歴（前）の SRV
    c2.vol[3] = blk + 3 + 2 * next;             // 履歴（次）の UAV
    c2.vol2[0] = blk + 2 + 2 * next;            // 履歴（次）の SRV
    c2.vol2[1] = v.skyCubeSrvIndex;
    c2.vol2[2] = blk + 8;                       // SH の UAV
    u32 flags = 0;
    if (stbnOn) flags |= kV2FlagStbn;
    if (s.varianceClip) flags |= kV2FlagVarClip;
    if (cloudOn) flags |= kV2FlagCloud;
    if (v.atmosphereOn && v.atmosphereSrvBase != kNone) flags |= kV2FlagAtmos;
    if (ddgiOn) flags |= kV2FlagDdgi;
    if (staticOn) flags |= kV2FlagStaticCsm;
    if (skyShOn) flags |= kV2FlagSkySh;
    if (s.spatialFilter) flags |= kV2FlagSpatial;
    c2.dims[0] = Z; c2.dims[1] = static_cast<u32>(frame & 0xFFFFFFFFu); c2.dims[2] = flags;
    c2.dims[3] = static_cast<u32>((std::min)((std::max)(s.ambientMode, 0), 2));
    const fogmath::MiePhaseParams ph = fogmath::MiePhaseFromDiameter(s.dropletDiameterUm);
    c2.phaseA = {ph.gHg, ph.gD, ph.alpha, ph.w};
    c2.cloud = {v.cloudBaseKm, v.cloudThickKm, v.cloudShadowStrength, 0.0f};
    c2.temporal = {alpha, 1.25f, resetHist ? 1.0f : 0.0f, 0.0f};
    for (u32 i = 0; i < 10; ++i) c2.ddgi[i] = v.ddgi[i];
    c2.ddgiBias = {v.ddgiViewBias, v.ddgiNormalBias, v.skyIblIntensity, v.ddgiUnitScale};
    for (u32 i = 0; i < 3; ++i)
    {
        XMStoreFloat4x4(&c2.staticVP[i], XMMatrixTranspose(XMLoadFloat4x4(&v.staticViewProj[i])));
        c2.staticWrap[i] = v.staticWrap[i];
    }
    c2.sh = {v.skyCubeMip, 0.0f, 0.0f, 0.0f};
    m_fogCBV2->Update(&c2, sizeof(c2), frameIndex);

    // --- バリア: 外部のリソース（影 / 雲の影 / DDGI / 空キューブ）は計算から読むので NON_PIXEL を足す ---
    auto externalBarriers = [&](bool toCompute)
    {
        D3D12_RESOURCE_BARRIER b[8]{};
        u32 n = 0;
        for (u32 i = 0; i < v.extraCount; ++i)
        {
            const auto& e = v.extra[i];
            if (!e.res || (e.state & D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)) continue;
            b[n].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b[n].Transition.pResource = e.res;
            b[n].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            b[n].Transition.StateBefore = toCompute ? e.state : (e.state | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            b[n].Transition.StateAfter  = toCompute ? (e.state | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) : e.state;
            ++n;
        }
        if (n) cmd->ResourceBarrier(n, b);
    };
    externalBarriers(true);

    constexpr u32 kGx = (kFroxelX + 7) / 8;
    constexpr u32 kGy = (kFroxelY + 7) / 8;
    cmd->SetComputeRootSignature(m_v2RS.Get());
    cmd->SetComputeRootConstantBufferView(0, m_fogCB->GetGpuAddress(frameIndex));
    cmd->SetComputeRootConstantBufferView(1, m_fogCBV2->GetGpuAddress(frameIndex));

    // ① 空の SH L1（ambientMode >= 1）
    if (skyShOn)
    {
        Transition(cmd, m_v2Sh.Get(), m_v2ShState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        cmd->SetPipelineState(m_v2PsoSh.Get());
        cmd->Dispatch(1, 1, 1);
        Transition(cmd, m_v2Sh.Get(), m_v2ShState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    // ② 注入 + 散乱（X へ書く）
    Transition(cmd, m_v2X.Get(), m_v2XState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    cmd->SetPipelineState(m_v2PsoScatter.Get());
    cmd->Dispatch(kGx, kGy, Z);
    // ③ 時間フィルタ（X の 3x3x3 近傍へ履歴（前）をクリップ → 履歴（次））
    Transition(cmd, m_v2X.Get(), m_v2XState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    Transition(cmd, m_v2H[prev].Get(), m_v2HState[prev], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    Transition(cmd, m_v2H[next].Get(), m_v2HState[next], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    cmd->SetPipelineState(m_v2PsoTemporal.Get());
    cmd->Dispatch(kGx, kGy, 1);
    // ④ Z 積分（履歴（次）を読んで X へ書く）
    Transition(cmd, m_v2H[next].Get(), m_v2HState[next], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    Transition(cmd, m_v2X.Get(), m_v2XState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    cmd->SetPipelineState(m_v2PsoIntegrate.Get());
    cmd->Dispatch(kGx, kGy, 1);
    Transition(cmd, m_v2X.Get(), m_v2XState,
               D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

    externalBarriers(false);

    m_v2Cur = prev;            // 次のフレームでは今の「次」が「前」になる
    ++m_frameCounter;
    if (m_v2Warmup > 0) --m_v2Warmup;
    if (m_v2Burst > 0) --m_v2Burst;
    m_v2Active = true;
    // 3D テクスチャの読み書き（froxel 全体 1 回 = 1。時間フィルタの暈は 10x10 / 8x8 = 1.5625 倍で読む）
    m_v2Stats.texWrites = 3.0f;                       // 散乱 / 履歴（次）/ 積分
    m_v2Stats.texReads  = 1.5625f + 1.0f + 1.0f;      // 近傍の暈 / 履歴の再投影 / 積分の読み
    m_v2Stats.slices = Z; m_v2Stats.varianceClip = s.varianceClip; m_v2Stats.stbn = stbnOn;
    m_v2Stats.burstLeft = m_v2Burst; m_v2Stats.historyReset = resetHist;
}

} // namespace dx12e
