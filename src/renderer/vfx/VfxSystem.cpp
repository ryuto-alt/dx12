#include "graphics/PsoCache.h"
#include "renderer/vfx/VfxSystem.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include <DirectXPackedVector.h>

#include "core/Logger.h"
#include "core/PathResolver.h"
#include "core/vfs/Vfs.h"
#include "ecs/EditorFlags.h"
#include "ecs/components/Lights.h"
#include "ecs/components/NameTag.h"
#include "ecs/components/Transform.h"
#include <entt/entt.hpp>
#include "ecs/components/VfxComponent.h"
#include "graphics/DescriptorHeap.h"
#include "graphics/DeferredRelease.h"
#include "graphics/GpuMarker.h"
#include "graphics/GpuTimer.h"
#include "renderer/LightBudget.h"
#include "renderer/ViewDesc.h"
#include "renderer/vfx/VfxCurl.h"
#include "renderer/vfx/VfxFlipbook.h"
#include "renderer/vfx/VfxLightShadow.h"
#include "renderer/FrameConstants.h"
#include "renderer/vfx/VfxRuntime.h"
#include "renderer/vfx/VfxScreenMath.h"
#include "renderer/vfx/VfxSort.h"
#include "resource/ShaderCompiler.h"

using Microsoft::WRL::ComPtr;

namespace dx12e::vfx
{

namespace
{
// HLSL の SimCB / DrawCB と一致（36 DWORD）
struct SimCB
{
    float wRow[3][4];
    float prev[4];
    u32   uA[4];   // base, cap, firstId, count
    u32   uB[4];   // initStart, initCount, updStart, updCount
    float fA[4];   // simTime, stepDt
    u32   uC[4];   // seed, statIdx, simCount, flags
    u32   uD[4];   // curlSrv
};
static_assert(sizeof(SimCB) == 36 * 4, "SimCB は 36 DWORD");

// HLSL の SimViewCB（VfxCollision.hlsli の b1）と一致（52 DWORD = 208B。ルート CBV なので 64 DWORD の枠には数えない）。
//   EXEC D1 の「40 DWORD」は欄の数え漏れ（viewProj 16 + invViewProj 16 + 4 + 4 + スカラー 7 + camPos 3 = 50 → float4 に詰めて 52）。
struct SimViewCB
{
    float viewProj[16];      // ジッタ無し。転置済み
    float invViewProj[16];
    float viewRowZ[4];
    float screen[4];         // W, H, 1/W, 1/H
    u32   u[4];              // x = 深度の SRV 番号, y = bit0: 深度あり, bit1: 正射
    float nf[4];             // near, far, projA, projB
    float cam[4];            // xyz = カメラ位置, w = sortFar
};
static_assert(sizeof(SimViewCB) == 52 * 4, "SimViewCB は 52 DWORD");
constexpr u32 kSimViewSlot = 256;   // リング 1 本の大きさ（CBV の 256B 境界）

struct DrawCB
{
    float viewProj[16];
    float camRight[4];
    float camUp[4];
    float params[4];
    float params2[4];
    u32   uP[4];
};
static_assert(sizeof(DrawCB) == 36 * 4, "DrawCB は 36 DWORD");

// ソート済みの描画のインスタンスの表（gInst。shaders/vfx/VfxSortedDraw.hlsl と一致）: 先頭 256B の共通の欄 + 240B x 最大 256 件（DrawCB 144B + FlipCB 96B）
constexpr u32 kInstHeaderBytes = 256;   // CBV の境界（先頭の共通の欄は 48B 使う）
constexpr u32 kInstStride = 240;
constexpr u32 kDrawInstSlot = kInstHeaderBytes + kInstStride * kSortMaxInstances;   // 61,696。リング 1 本（256B 境界へ丸めて使う）
constexpr u32 kDrawInstSlotAligned = (kDrawInstSlot + 255u) & ~255u;
constexpr u32 kSortInstSlot = sizeof(SortInstGpu) * kSortMaxInstances;              // 8,192

constexpr DXGI_FORMAT kSceneColorFmt = DXGI_FORMAT_R16G16B16A16_FLOAT;   // kSceneColorFormat と同じ
constexpr u32 kNone = 0xFFFFFFFFu;

u32 Groups(u32 n) { return (n + kSimThreads - 1) / kSimThreads; }

D3D12_HEAP_PROPERTIES HeapProps(D3D12_HEAP_TYPE t)
{
    D3D12_HEAP_PROPERTIES h{};
    h.Type = t;
    return h;
}

bool CreateBuffer(ID3D12Device* dev, D3D12_HEAP_TYPE type, u64 size, D3D12_RESOURCE_FLAGS flags,
                  D3D12_RESOURCE_STATES state, ComPtr<ID3D12Resource>& out)
{
    const D3D12_HEAP_PROPERTIES hp = HeapProps(type);
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Width = size; d.Height = 1; d.DepthOrArraySize = 1; d.MipLevels = 1;
    d.Format = DXGI_FORMAT_UNKNOWN;
    d.SampleDesc = {1, 0};
    d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    d.Flags = flags;
    return SUCCEEDED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, state, nullptr, IID_PPV_ARGS(&out)));
}

void MatrixRows(const DirectX::XMMATRIX& m, float rows[12])
{
    DirectX::XMFLOAT4X4 f;
    DirectX::XMStoreFloat4x4(&f, m);
    // 行ベクトル規約 p' = p * M → 列形式の行 j = (M_0j, M_1j, M_2j, M_3j)
    rows[0] = f._11; rows[1] = f._21; rows[2]  = f._31; rows[3]  = f._41;
    rows[4] = f._12; rows[5] = f._22; rows[6]  = f._32; rows[7]  = f._42;
    rows[8] = f._13; rows[9] = f._23; rows[10] = f._33; rows[11] = f._43;
}
} // namespace

namespace { VfxSystem* g_activeSystem = nullptr; }
VfxSystem* VfxSystem::Active() { return g_activeSystem; }

VfxSystem::VfxSystem() { g_activeSystem = this; }
VfxSystem::~VfxSystem()
{
    if (g_activeSystem == this) g_activeSystem = nullptr;
    PsoQueue::Get().Stop();   // 裏の仕事は、このオブジェクトの中へ書く
    if (m_opsMapped && m_opsUpload) m_opsUpload->Unmap(0, nullptr);
    if (m_simViewMapped && m_simViewUpload) m_simViewUpload->Unmap(0, nullptr);
    if (m_sortInstMapped && m_sortInstUpload) m_sortInstUpload->Unmap(0, nullptr);
    if (m_drawInstMapped && m_drawInstUpload) m_drawInstUpload->Unmap(0, nullptr);
    for (int i = 0; i < 4; ++i)
        if (m_readbackMapped[i] && m_readback[i]) m_readback[i]->Unmap(0, nullptr);
    // GPU がまだ使っているかもしれないものは、フェンスを待つ DeferredRelease へ渡す（無効のときは即時解放）。
    // 記述子（m_curlSrv / m_dummyDepthSrv）は返さない: VfxSystem は FeatureRegistry の最後のメンバで、SRV ヒープは
    // Application の終了処理で先に破棄済み。VfxSystem は 1 つだけで再確保もしないので、ヒープごと消えるのが正。
    ComPtr<ID3D12Resource>* const owned[] = { &m_pool, &m_stats, &m_opsUpload, &m_curl, &m_dummyDepth, &m_simViewUpload, &m_sortKeys, &m_sortMeta, &m_sortInstUpload, &m_drawInstUpload, &m_probeRb, &m_readback[0], &m_readback[1], &m_readback[2], &m_readback[3] };
    for (ComPtr<ID3D12Resource>* r : owned)
        if (*r) DeferredRelease::Defer(std::move(*r), nullptr);
    for (auto& kv : m_flipTex)
        if (kv.second.res) DeferredRelease::Defer(std::move(kv.second.res), nullptr);
}

// ===========================================================================
// 初期化
// ===========================================================================
bool VfxSystem::CreatePipelines(ID3D12Device* dev)
{
    {
        D3D12_ROOT_PARAMETER p[5]{};
        p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        p[0].Constants.ShaderRegister = 0; p[0].Constants.Num32BitValues = 36;
        p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;   p[1].Descriptor.ShaderRegister = 0;   // t0 = ops
        p[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;   p[2].Descriptor.ShaderRegister = 0;   // u0 = pool
        p[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;   p[3].Descriptor.ShaderRegister = 1;   // u1 = stats
        p[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;   p[4].Descriptor.ShaderRegister = 1;   // b1 = SimViewCB（W2-D1。36 + 6 + 2 = 44 DWORD）
        D3D12_STATIC_SAMPLER_DESC s{};
        s.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        s.AddressU = s.AddressV = s.AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
        s.MaxLOD = D3D12_FLOAT32_MAX;
        s.ShaderRegister = 0;
        s.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        D3D12_ROOT_SIGNATURE_DESC d{};
        d.NumParameters = 5; d.pParameters = p; d.NumStaticSamplers = 1; d.pStaticSamplers = &s;
        d.Flags = D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED;
        if (!MakeRootSignature(dev, d, m_simRS)) return false;
    }
    {
        D3D12_ROOT_PARAMETER p[3]{};
        p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        p[0].Constants.ShaderRegister = 0; p[0].Constants.Num32BitValues = 36;
        p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; p[1].Descriptor.ShaderRegister = 0;
        p[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
        // b1 = FlipCB（フリップブック。VfxSpriteDraw.hlsl）。36 + 2 + 24 = 62 DWORD（上限 64）
        p[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        p[2].Constants.ShaderRegister = 1; p[2].Constants.Num32BitValues = 24;
        D3D12_STATIC_SAMPLER_DESC ss{};   // s0 = 線形・クランプ（フリップブックは枠の半テクセル内側へ自前でクランプする）
        ss.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        ss.AddressU = ss.AddressV = ss.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        ss.MaxLOD = D3D12_FLOAT32_MAX;
        ss.ShaderRegister = 0;
        ss.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        ss.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        D3D12_ROOT_SIGNATURE_DESC d{};
        d.NumParameters = 3; d.pParameters = p; d.NumStaticSamplers = 1; d.pStaticSamplers = &ss;
        d.Flags = D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED
                | D3D12_ROOT_SIGNATURE_FLAG_DENY_HULL_SHADER_ROOT_ACCESS
                | D3D12_ROOT_SIGNATURE_FLAG_DENY_DOMAIN_SHADER_ROOT_ACCESS
                | D3D12_ROOT_SIGNATURE_FLAG_DENY_GEOMETRY_SHADER_ROOT_ACCESS;
        if (!MakeRootSignature(dev, d, m_drawRS)) return false;
    }
    const std::wstring dir = PathResolver::ShaderDirW();
    auto cs = [&](const wchar_t* name, ComPtr<ID3D12PipelineState>& out) -> bool
    {
        auto bc = ShaderCompiler::LoadFromFile(dir + name);
        if (bc.GetSize() == 0) { Logger::Error("UnoFX: コンピュートシェーダを読めない（ビルドの Shaders を確認）");
            (void)name; return false; }
        D3D12_COMPUTE_PIPELINE_STATE_DESC pso{};
        pso.pRootSignature = m_simRS.Get();
        pso.CS = { bc.GetData(), bc.GetSize() };
        return (out = MakePso(dev, pso, "VfxSim")) != nullptr;
    };
    if (!cs(L"VfxEmit_CS.cso", m_psoEmit) || !cs(L"VfxSim_CS.cso", m_psoSim) ||
        !cs(L"VfxClear_CS.cso", m_psoClear) || !cs(L"VfxStatClear_CS.cso", m_psoStatClear)) return false;

    auto vs = ShaderCompiler::LoadFromFile(dir + L"VfxDraw_VS.cso");
    auto ps = ShaderCompiler::LoadFromFile(dir + L"VfxDraw_PS.cso");
    if (vs.GetSize() == 0 || ps.GetSize() == 0) { Logger::Error("UnoFX: 描画シェーダを読めない"); return false; }
    D3D12_GRAPHICS_PIPELINE_STATE_DESC g{};
    g.pRootSignature = m_drawRS.Get();
    g.VS = { vs.GetData(), vs.GetSize() };
    g.PS = { ps.GetData(), ps.GetSize() };
    g.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    g.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    g.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    g.RasterizerState.DepthClipEnable = TRUE;
    auto& rt = g.BlendState.RenderTarget[0];
    rt.BlendEnable = TRUE;
    rt.SrcBlend = D3D12_BLEND_ONE;  rt.DestBlend = D3D12_BLEND_INV_SRC_ALPHA; rt.BlendOp = D3D12_BLEND_OP_ADD;
    rt.SrcBlendAlpha = D3D12_BLEND_ZERO; rt.DestBlendAlpha = D3D12_BLEND_ONE; rt.BlendOpAlpha = D3D12_BLEND_OP_ADD;   // シーンの α は変えない
    rt.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    g.DepthStencilState.DepthEnable = FALSE;
    g.SampleMask = UINT_MAX;
    g.NumRenderTargets = 1;
    g.RTVFormats[0] = kSceneColorFmt;
    g.SampleDesc = {1, 0};
    if (!(m_psoDraw = MakePso(dev, g, "VfxDraw"))) return false;
    // フリップブック（BD7）。無くても UnoFX は動く（flipbook はスプライトへ縮退する）
    auto fvs = ShaderCompiler::LoadFromFile(dir + L"VfxSpriteDraw_VS.cso");
    auto fps = ShaderCompiler::LoadFromFile(dir + L"VfxSpriteDraw_PS.cso");
    if (fvs.GetSize() == 0 || fps.GetSize() == 0) { Logger::Warn("UnoFX: フリップブックの描画シェーダを読めない（Shaders を先にビルド）。flipbook はスプライトで描く"); return true; }
    g.VS = { fvs.GetData(), fvs.GetSize() };
    g.PS = { fps.GetData(), fps.GetSize() };
    if (!(m_psoFlip = MakePso(dev, g, "VfxFlip"))) Logger::Warn("UnoFX: フリップブックの PSO を作れない。flipbook はスプライトで描く");
    return true;
}

bool VfxSystem::CreateBuffers(ID3D12Device* dev, StageCtx& ctx)
{
    // バッファは COMMON で作られる（初期状態の指定は無視される）。最初の使用の前に明示の遷移を入れる
    if (!CreateBuffer(dev, D3D12_HEAP_TYPE_DEFAULT, u64(kPoolCapacity) * sizeof(GPart), D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                      D3D12_RESOURCE_STATE_COMMON, m_pool)) return false;
    m_poolState = D3D12_RESOURCE_STATE_COMMON;
    if (!CreateBuffer(dev, D3D12_HEAP_TYPE_DEFAULT, kMaxStatSlots * sizeof(u32), D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                      D3D12_RESOURCE_STATE_COMMON, m_stats)) return false;
    m_statsState = D3D12_RESOURCE_STATE_COMMON;
    if (!CreateBuffer(dev, D3D12_HEAP_TYPE_UPLOAD, u64(kMaxOpsTotal) * sizeof(GOp), D3D12_RESOURCE_FLAG_NONE,
                      D3D12_RESOURCE_STATE_GENERIC_READ, m_opsUpload)) return false;
    void* mapped = nullptr;
    const D3D12_RANGE none{0, 0};
    if (FAILED(m_opsUpload->Map(0, &none, &mapped))) return false;
    m_opsMapped = static_cast<GOp*>(mapped);
    if (!CreateBuffer(dev, D3D12_HEAP_TYPE_UPLOAD, u64(kSimViewSlot) * 3, D3D12_RESOURCE_FLAG_NONE,
                      D3D12_RESOURCE_STATE_GENERIC_READ, m_simViewUpload)) return false;
    {
        void* vm = nullptr;
        if (FAILED(m_simViewUpload->Map(0, &none, &vm))) return false;
        m_simViewMapped = static_cast<u8*>(vm);
        std::memset(vm, 0, u64(kSimViewSlot) * 3);
    }
    for (int i = 0; i < 4; ++i)
    {
        if (!CreateBuffer(dev, D3D12_HEAP_TYPE_READBACK, kMaxStatSlots * sizeof(u32), D3D12_RESOURCE_FLAG_NONE,
                          D3D12_RESOURCE_STATE_COPY_DEST, m_readback[i])) return false;
        void* rm = nullptr;
        if (FAILED(m_readback[i]->Map(0, nullptr, &rm))) return false;
        m_readbackMapped[i] = static_cast<u32*>(rm);
        std::memset(rm, 0, kMaxStatSlots * sizeof(u32));
    }
    // 深度が無いビュー用のダミー SRV（GBV: 未使用でも有効な記述子を張っておく）
    {
        const D3D12_HEAP_PROPERTIES hp = HeapProps(D3D12_HEAP_TYPE_DEFAULT);
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        d.Width = 1; d.Height = 1; d.DepthOrArraySize = 1; d.MipLevels = 1;
        d.Format = DXGI_FORMAT_R32_FLOAT; d.SampleDesc = {1, 0};
        if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr,
                                                IID_PPV_ARGS(&m_dummyDepth)))) return false;
        m_dummyDepthSrv = ctx.descriptors->AllocateIndex();
        if (m_dummyDepthSrv == kNone) return false;
        D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
        sv.Format = DXGI_FORMAT_R32_FLOAT; sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        sv.Texture2D.MipLevels = 1;
        dev->CreateShaderResourceView(m_dummyDepth.Get(), &sv, ctx.descriptors->GetCpuHandle(m_dummyDepthSrv));
    }
    m_vram = u64(kPoolCapacity) * sizeof(GPart) + kMaxStatSlots * 4 + u64(kMaxOpsTotal) * sizeof(GOp)
           + u64(kCurlRes) * kCurlRes * kCurlRes * 8;
    return true;
}

bool VfxSystem::CreateCurlField(ID3D12Device* dev, ID3D12GraphicsCommandList* cmd, StageCtx& ctx, const std::vector<u16>& half)
{
    const D3D12_HEAP_PROPERTIES hp = HeapProps(D3D12_HEAP_TYPE_DEFAULT);
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
    d.Width = kCurlRes; d.Height = kCurlRes; d.DepthOrArraySize = static_cast<UINT16>(kCurlRes); d.MipLevels = 1;
    d.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; d.SampleDesc = {1, 0};
    if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&m_curl)))) return false;

    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
    UINT rows = 0; UINT64 rowSize = 0, total = 0;
    dev->GetCopyableFootprints(&d, 0, 1, 0, &fp, &rows, &rowSize, &total);
    ComPtr<ID3D12Resource> upload;
    if (!CreateBuffer(dev, D3D12_HEAP_TYPE_UPLOAD, total, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ, upload)) return false;
    u8* p = nullptr;
    const D3D12_RANGE none{0, 0};
    if (FAILED(upload->Map(0, &none, reinterpret_cast<void**>(&p)))) return false;
    for (u32 z = 0; z < kCurlRes; ++z)
        for (u32 y = 0; y < kCurlRes; ++y)
        {
            u8* dst = p + u64(z) * fp.Footprint.RowPitch * kCurlRes + u64(y) * fp.Footprint.RowPitch;
            const u16* src = &half[(u64(z) * kCurlRes * kCurlRes + u64(y) * kCurlRes) * 4];
            std::memcpy(dst, src, kCurlRes * 8);
        }
    upload->Unmap(0, nullptr);

    D3D12_TEXTURE_COPY_LOCATION dstLoc{}, srcLoc{};
    dstLoc.pResource = m_curl.Get(); dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; dstLoc.SubresourceIndex = 0;
    srcLoc.pResource = upload.Get(); srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; srcLoc.PlacedFootprint = fp;
    cmd->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);
    Transition(cmd, m_curl.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    DeferredRelease::Defer(std::move(upload), nullptr);

    m_curlSrv = ctx.descriptors->AllocateIndex();
    if (m_curlSrv == kNone) return false;
    D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
    sv.Format = d.Format; sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
    sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sv.Texture3D.MipLevels = 1;
    dev->CreateShaderResourceView(m_curl.Get(), &sv, ctx.descriptors->GetCpuHandle(m_curlSrv));
    return true;
}

void VfxSystem::FailGpu(const std::string& reason)
{
    if (m_gpuFailed) return;
    m_gpuFailed = true;
    m_gpuError = reason;
    Logger::Error("{}。UnoFX を無効にします（以後 VFX は描かれません。vfx_stats の gpuFailed / lastError で確認できます）", reason);
    Runtime::Get().ReportGpuFailure(reason);
    Runtime::Get().TakeSeeks();   // 失敗後は消化されないので捨てる
}

bool VfxSystem::EnsureGpu(StageCtx& ctx, bool wait)
{
    if (m_gpuReady) return true;
    if (m_gpuFailed) return false;
    ComPtr<ID3D12Device> dev;
    if (!ctx.cmd || !ctx.descriptors || FAILED(ctx.cmd->GetDevice(IID_PPV_ARGS(&dev))))
    {
        FailGpu("UnoFX: コマンドリストかデスクリプタヒープが無い");
        return false;
    }
    if (!m_gpuBase)
    {
        if (!m_pipeJob)
        {
            m_pipeJob = PsoQueue::Get().Submit([this, dev] { m_pipeOk = CreatePipelines(dev.Get()); }, true);
            m_sortJob = PsoQueue::Get().Submit([this, dev] { m_sortOk = CreateSortResources(dev.Get()); }, true);
            // 64^3 のカール場の生成（約 240 万回のノイズ評価）も別スレッドへ。出来るまで今フレームは見送る
            m_curlFuture = std::async(std::launch::async, [] { return GenerateCurlFieldHalf(); });
        }
        if (wait) { PsoQueue::Get().Wait(m_pipeJob); PsoQueue::Get().Wait(m_sortJob); }
        if (!m_pipeJob->Done() || !m_sortJob->Done()) return false;
        if (!m_pipeOk || !CreateBuffers(dev.Get(), ctx))
        {
            FailGpu("UnoFX: GPU リソース / パイプラインを作れなかった（ログとシェーダの .cso を確認）");
            return false;
        }
        m_sortAvail = m_sortOk;
        if (!m_sortAvail) Logger::Warn("UnoFX: ソート用のシェーダ / バッファを作れない（Shaders を先にビルド）。alpha の粒子はソートなしで描く");
        m_gpuBase = true;
    }
    if (!wait && m_curlFuture.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
    const std::vector<u16> half = m_curlFuture.get();
    if (!CreateCurlField(dev.Get(), ctx.cmd, ctx, half))
    {
        FailGpu("UnoFX: カール場のテクスチャを作れなかった");
        return false;
    }
    m_ranges.clear();
    m_ranges.push_back({0, kPoolCapacity, false});
    m_gpuReady = true;
    Logger::Info("UnoFX: 初期化（プール {} 粒子 x {}B、カール場 {}^3）", kPoolCapacity, sizeof(GPart), kCurlRes);
    return true;
}

// ===========================================================================
// フリップブックのテクスチャ（BD7）
// ===========================================================================
VfxSystem::FlipTex* VfxSystem::GetFlipTex(StageCtx& ctx, const std::string& path)
{
    auto it = m_flipTex.find(path);
    if (it != m_flipTex.end() && (it->second.ok || it->second.gen == m_assetGen)) return it->second.ok ? &it->second : nullptr;
    FlipTex& t = m_flipTex[path];
    t.gen = m_assetGen; t.ok = false; t.error.clear();
    const Host& host = Runtime::Get().GetHost();
    const std::vector<u8> bytes = host.readAsset ? host.readAsset(host.user, path) : vfs::ReadAsset(path);
    if (bytes.empty()) { t.error = "ファイルが無い / 読めない: " + path; Logger::Warn("UnoFX: {}", t.error); return nullptr; }
    flip::DdsInfo info; std::string err;
    if (!flip::ParseDdsHeader(bytes.data(), bytes.size(), info, err)) { t.error = path + ": " + err; Logger::Warn("UnoFX: {}", t.error); return nullptr; }
    ComPtr<ID3D12Device> dev;
    if (!ctx.cmd || !ctx.descriptors || FAILED(ctx.cmd->GetDevice(IID_PPV_ARGS(&dev)))) { t.error = "コマンドリストが無い"; return nullptr; }

    const D3D12_HEAP_PROPERTIES hp = HeapProps(D3D12_HEAP_TYPE_DEFAULT);
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = info.w; d.Height = info.h; d.DepthOrArraySize = 1; d.MipLevels = 1;
    d.Format = static_cast<DXGI_FORMAT>(info.dxgi); d.SampleDesc = {1, 0};
    ComPtr<ID3D12Resource> res;
    if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&res))))
    { t.error = path + ": テクスチャを作れない"; Logger::Warn("UnoFX: {}", t.error); return nullptr; }
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
    UINT rows = 0; UINT64 rowSize = 0, total = 0;
    dev->GetCopyableFootprints(&d, 0, 1, 0, &fp, &rows, &rowSize, &total);
    {   // DRED / デバッグレイヤーの報告に出る名前（アセットのパス）
        const std::wstring wn = L"UnoFX Flipbook " + PathResolver::Utf8ToWide(path);
        res->SetName(wn.c_str());
    }
    ComPtr<ID3D12Resource> upload;
    if (!CreateBuffer(dev.Get(), D3D12_HEAP_TYPE_UPLOAD, total, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ, upload))
    { t.error = path + ": アップロード用バッファを作れない"; return nullptr; }
    u8* mapped = nullptr;
    const D3D12_RANGE none{0, 0};
    if (FAILED(upload->Map(0, &none, reinterpret_cast<void**>(&mapped)))) { t.error = path + ": アップロード用バッファを開けない"; return nullptr; }
    const u8* src = bytes.data() + info.dataOffset;
    for (u32 y = 0; y < info.h; ++y)
        std::memcpy(mapped + u64(y) * fp.Footprint.RowPitch, src + u64(y) * info.w * info.bpp, u64(info.w) * info.bpp);
    upload->Unmap(0, nullptr);
    // SRV を先に確保する（コピーを記録したあとで失敗すると、記録済みのコマンドが参照する res がすぐ解放される）
    const u32 srv = ctx.descriptors->AllocateIndex();
    if (srv == kNone) { t.error = "SRV ヒープが一杯"; Logger::Warn("UnoFX: {}", t.error); return nullptr; }
    D3D12_TEXTURE_COPY_LOCATION dstLoc{}, srcLoc{};
    dstLoc.pResource = res.Get(); dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    srcLoc.pResource = upload.Get(); srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; srcLoc.PlacedFootprint = fp;
    ctx.cmd->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);
    Transition(ctx.cmd, res.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    DeferredRelease::Defer(std::move(upload), nullptr);

    D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
    sv.Format = d.Format; sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sv.Texture2D.MipLevels = 1;
    dev->CreateShaderResourceView(res.Get(), &sv, ctx.descriptors->GetCpuHandle(srv));
    // 読めたテクスチャは再読込しない（ok の間は上の早期 return）。DDS を焼き直したときはエンジンの再起動が要る
    t.res = std::move(res); t.srv = srv; t.w = info.w; t.h = info.h; t.bpp = info.bpp; t.dxgi = info.dxgi; t.ok = true;
    m_vram += u64(info.w) * info.h * info.bpp;
    Logger::Info("UnoFX: フリップブックのテクスチャ {}（{}x{}）", path, info.w, info.h);
    return &t;
}

void VfxSystem::PrepareFlipbook(StageCtx& ctx, const RenderDesc& r)
{
    if (r.kind != RenderKind::Flipbook || r.texture.empty()) return;
    GetFlipTex(ctx, r.texture);
    if (!r.flipDbf.empty()) GetFlipTex(ctx, r.flipDbf);
    if (!r.flipMv.empty()) GetFlipTex(ctx, r.flipMv);
}

const VfxSystem::FlipTex* VfxSystem::FindFlipTex(const std::string& path) const
{
    auto it = m_flipTex.find(path);
    return it != m_flipTex.end() && it->second.ok ? &it->second : nullptr;
}

// FlipCB（24 DWORD。VfxSpriteDraw.hlsl の b1）を組む。テクスチャが足りなければ false。
bool VfxSystem::BindFlipbook(const RenderDesc& r, bool lit, u32 out[24], const StageCtx& ctx) const
{
    if (!m_psoFlip || r.kind != RenderKind::Flipbook) return false;
    const FlipTex* t0 = FindFlipTex(r.texture);
    if (!t0) return false;
    // 役割と形式の検査（間違った入力が黙って変な絵になるのを防ぐ。理由は 1 回だけ警告）
    auto bad = [&](const FlipTex* t, const std::string& path, flip::TexRole role) -> bool
    {
        std::string why = flip::CheckTex(role, t->dxgi, t->w, t->h, r.flipCols, r.flipRows);
        if (why.empty() && role != flip::TexRole::Color) why = flip::CheckSameGrid(role, t0->w, t0->h, t->w, t->h);
        if (why.empty()) return false;
        if (m_flipWarned.insert("check|" + path).second) Logger::Warn("UnoFX: フリップブック {}: {}", path, why);
        return true;
    };
    if (bad(t0, r.texture, flip::TexRole::Color)) return false;
    const bool smoke = r.flipChannels == "smoke6way";
    const FlipTex* t1 = smoke ? FindFlipTex(r.flipDbf) : nullptr;
    if (smoke && (!t1 || bad(t1, r.flipDbf, flip::TexRole::Dbf))) return false;
    const FlipTex* tm = r.flipMv.empty() ? nullptr : FindFlipTex(r.flipMv);   // MV が読めない / 合わなければ補間なし（絵は出す）
    if (tm && bad(tm, r.flipMv, flip::TexRole::Mv)) tm = nullptr;
    const u32 channel = smoke ? 1u : (r.flipChannels == "color" ? 2u : 0u);
    const u32 frames = r.flipFrames ? r.flipFrames : r.flipCols * r.flipRows;
    // 光: 太陽（表面から光へ = 進む向きの逆）、環境光は灰色のスカラー（IBL の色味は使わない仮置き。W2 の VFX-05 で TLV に置き換える）
    float L[3] = {0.0f, 1.0f, 0.0f}, sun[3] = {0, 0, 0}, amb[3] = {0.3f, 0.3f, 0.3f};
    if (const FrameConstantsData* fc = ctx.perFrameCpu)
    {
        L[0] = -fc->lightDir.x; L[1] = -fc->lightDir.y; L[2] = -fc->lightDir.z;
        sun[0] = fc->lightColor.x; sun[1] = fc->lightColor.y; sun[2] = fc->lightColor.z;
        const float a = fc->ambientStrength * (fc->hasIBL ? fc->iblIntensity : 1.0f);
        amb[0] = amb[1] = amb[2] = a;
    }
    const float f[16] = {
        r.flipFps, r.flipMvRange, r.flipErodeStart, r.flipErodeWidth,
        L[0], L[1], L[2], r.flipTempMin,
        sun[0], sun[1], sun[2], r.flipTempMax,
        amb[0], amb[1], amb[2], r.flipEmission };
    out[0] = t0->srv; out[1] = t1 ? t1->srv : kNone; out[2] = tm ? tm->srv : kNone;
    out[3] = channel | (r.AnchorBottom() ? 16u : 0u);
    out[4] = r.flipCols; out[5] = r.flipRows; out[6] = frames;
    const float rootFade = lit && r.flipRootFadeLit >= 0.0f ? r.flipRootFadeLit : r.flipRootFade;
    std::memcpy(out + 7, &rootFade, sizeof(float));
    std::memcpy(out + 8, f, sizeof(f));
    return true;
}

// ===========================================================================
// アセット / インスタンス
// ===========================================================================
VfxSystem::AssetEntry* VfxSystem::GetAsset(const std::string& path)
{
    auto it = m_assets.find(path);
    if (it != m_assets.end() && it->second.gen == m_assetGen) return it->second.ok ? &it->second : nullptr;
    // 初回、またはアセット世代が進んだ（置き直した）: 内容を読む。同じ内容なら作り直さない
    AssetEntry& e = m_assets[path];
    const bool had = it != m_assets.end();
    e.gen = m_assetGen;
    const Host& host = Runtime::Get().GetHost();
    const std::vector<u8> bytes = host.readAsset ? host.readAsset(host.user, path) : vfs::ReadAsset(path);
    if (bytes.empty())
    {
        if (e.ok) return &e;   // 一時的に読めないだけなら、動いているものは止めない
        e.error = "ファイルが無い / 読めない: " + path; Logger::Warn("UnoFX: {}", e.error); return nullptr;
    }
    u64 h = 1469598103934665603ull;   // FNV-1a
    for (u8 c : bytes) { h ^= c; h *= 1099511628211ull; }
    if (had && e.hash == h) return e.ok ? &e : nullptr;   // 同じ内容（失敗していたものも同じ理由で失敗するので再試行しない）
    e.ok = false; e.hash = h; e.error.clear();
    ParseResult pr = ParseUvfx(std::string(bytes.begin(), bytes.end()));
    if (!pr.ok) { e.error = path + ": " + pr.error; Logger::Warn("UnoFX: {}", e.error); return nullptr; }
    for (const std::string& w : pr.warnings) Logger::Warn("UnoFX: {}: {}", path, w);
    if (std::string serr; !m_layers.LoadShaders(pr.asset, serr)) { e.error = path + ": " + serr; Logger::Warn("UnoFX: {}", e.error); return nullptr; }
    e.psoReady = false;
    // 命令列をアップロード用バッファへ追記する（追記のみ。使用中のフレームが読む領域は書き換えない）
    std::vector<CompiledEmitter> compiled;
    u32 need = 0;
    for (const EmitterDesc& em : pr.asset.emitters)
    {
        CompiledEmitter ce; std::string err;
        if (!CompileEmitter(em, ce, err)) { e.error = path + ": " + err; Logger::Warn("UnoFX: {}", e.error); return nullptr; }
        need += static_cast<u32>(ce.init.size() + ce.update.size());
        compiled.push_back(std::move(ce));
    }
    if (m_opsUsed + need > kMaxOpsTotal)
    {
        e.error = path + ": 命令の置き場が足りない（" + std::to_string(kMaxOpsTotal) + " 命令。再起動で戻る）";
        if (!m_opsFullWarned) { m_opsFullWarned = true; Logger::Warn("UnoFX: {}", e.error); }
        return nullptr;
    }
    e.asset = std::move(pr.asset);
    e.em.clear();
    for (const CompiledEmitter& ce : compiled)
    {
        AssetEntry::Em em;
        em.initStart = m_opsUsed; em.initCount = static_cast<u32>(ce.init.size());
        std::memcpy(m_opsMapped + m_opsUsed, ce.init.data(), ce.init.size() * sizeof(GOp));
        m_opsUsed += em.initCount;
        em.updStart = m_opsUsed; em.updCount = static_cast<u32>(ce.update.size());
        std::memcpy(m_opsMapped + m_opsUsed, ce.update.data(), ce.update.size() * sizeof(GOp));
        m_opsUsed += em.updCount;
        em.maxLife = ce.maxLife;
        em.endSize = EmitterEndSize(e.asset.emitters[e.em.size()]);
        e.em.push_back(em);
    }
    e.ok = true;
    return &e;
}

bool VfxSystem::AllocRange(u32 size, u32& base)
{
    for (size_t i = 0; i < m_ranges.size(); ++i)
    {
        Range& r = m_ranges[i];
        if (r.used || r.size < size) continue;
        base = r.base;
        if (r.size > size) m_ranges.insert(m_ranges.begin() + static_cast<ptrdiff_t>(i) + 1, Range{r.base + size, r.size - size, false});
        m_ranges[i].size = size; m_ranges[i].used = true;
        return true;
    }
    return false;
}

void VfxSystem::FreeRange(u32 base, u32 size)
{
    for (size_t i = 0; i < m_ranges.size(); ++i)
        if (m_ranges[i].base == base && m_ranges[i].used && m_ranges[i].size == size)
        {
            m_ranges[i].used = false;
            if (i + 1 < m_ranges.size() && !m_ranges[i + 1].used) { m_ranges[i].size += m_ranges[i + 1].size; m_ranges.erase(m_ranges.begin() + static_cast<ptrdiff_t>(i) + 1); }
            if (i > 0 && !m_ranges[i - 1].used) { m_ranges[i - 1].size += m_ranges[i].size; m_ranges.erase(m_ranges.begin() + static_cast<ptrdiff_t>(i)); }
            return;
        }
}

void VfxSystem::Release(Instance& inst)
{
    FreeRange(inst.base, inst.cap);
    if (inst.statSlot < kMaxStatSlots) m_statUsed[inst.statSlot] = false;
}

VfxSystem::Instance* VfxSystem::FindOrCreate(entt::entity e, u32 emitter, const std::string& assetPath, u32 cap, u32 seed, bool autoplay)
{
    const u64 key = (u64(entt::to_integral(e)) << 8) | emitter;
    auto it = m_instances.find(key);
    if (it != m_instances.end())
    {
        Instance& in = it->second;
        if (in.assetPath == assetPath && in.cap == cap && in.seed == seed) return &in;
        Release(in);
        m_instances.erase(it);
    }
    Instance in;
    in.entity = e; in.emitter = emitter; in.assetPath = assetPath; in.cap = cap; in.seed = seed;
    if (!AllocRange(cap, in.base))
    {
        if (!m_poolWarned) { m_poolWarned = true; Logger::Warn("UnoFX: 粒子プールが足りない（{} 個）", cap); }   // 毎フレームは出さない
        return nullptr;
    }
    in.statSlot = kMaxStatSlots;
    for (u32 s = 0; s < kMaxStatSlots; ++s) if (!m_statUsed[s]) { in.statSlot = s; m_statUsed[s] = true; break; }
    if (in.statSlot == kMaxStatSlots)
    {
        FreeRange(in.base, cap);
        if (!m_poolWarned) { m_poolWarned = true; Logger::Warn("UnoFX: 統計のスロットが足りない（{} 個まで）", kMaxStatSlots); }
        return nullptr;
    }
    m_poolWarned = false;
    in.paused = !autoplay;
    in.fresh = true;
    auto res = m_instances.emplace(key, std::move(in));
    return &res.first->second;
}

// ===========================================================================
// 記録
// ===========================================================================
void VfxSystem::UavBarrier(ID3D12GraphicsCommandList* cmd, ID3D12Resource* r)
{
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    b.UAV.pResource = r;
    cmd->ResourceBarrier(1, &b);
}

void VfxSystem::Transition(ID3D12GraphicsCommandList* cmd, ID3D12Resource* r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to)
{
    if (from == to) return;
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = r;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = from; b.Transition.StateAfter = to;
    cmd->ResourceBarrier(1, &b);
}

void VfxSystem::BeginCompute(StageCtx& ctx)
{
    if (m_computeBound) return;
    m_computeBound = true;
    ID3D12GraphicsCommandList* cmd = ctx.cmd;
    Transition(cmd, m_pool.Get(), m_poolState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    m_poolState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    Transition(cmd, m_stats.Get(), m_statsState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    m_statsState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    ID3D12DescriptorHeap* heaps[] = { ctx.descriptors->GetHeap() };
    cmd->SetDescriptorHeaps(1, heaps);
    cmd->SetComputeRootSignature(m_simRS.Get());
    cmd->SetComputeRootShaderResourceView(1, m_opsUpload->GetGPUVirtualAddress());
    cmd->SetComputeRootUnorderedAccessView(2, m_pool->GetGPUVirtualAddress());
    cmd->SetComputeRootUnorderedAccessView(3, m_stats->GetGPUVirtualAddress());
    cmd->SetComputeRootConstantBufferView(4, m_simViewVa);
}

void VfxSystem::UploadSimView(StageCtx& ctx, bool withDepth)
{
    using namespace DirectX;
    SimViewCB cb{};
    const ViewDesc* v = ctx.view;
    u32 depthIdx = m_dummyDepthSrv;
    bool hasDepth = false;
    if (withDepth && v && ctx.depth && ctx.depthSrv.ptr != 0 && ctx.internalW > 0 && ctx.internalH > 0)
    {
        // 深度を SRV として読む: DEPTH_READ を含む状態へ（入口は DEPTH_WRITE。出口で呼び出し側が戻す）
        if (ctx.RequireDepth(D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE))
        {
            const u64 start = ctx.descriptors->GetGpuHandle(0).ptr;
            depthIdx = static_cast<u32>((ctx.depthSrv.ptr - start) / ctx.descriptors->GetDescriptorSize());
            hasDepth = true;
        }
    }
    if (v)
    {
        const XMMATRIX vp = XMLoadFloat4x4(&v->viewProj);
        XMFLOAT4X4 t;
        XMStoreFloat4x4(&t, XMMatrixTranspose(vp));
        std::memcpy(cb.viewProj, &t, sizeof(cb.viewProj));
        XMStoreFloat4x4(&t, XMMatrixTranspose(XMMatrixInverse(nullptr, vp)));
        std::memcpy(cb.invViewProj, &t, sizeof(cb.invViewProj));
        cb.viewRowZ[0] = v->view._13; cb.viewRowZ[1] = v->view._23; cb.viewRowZ[2] = v->view._33; cb.viewRowZ[3] = v->view._43;
        cb.nf[0] = v->nearZ; cb.nf[1] = v->farZ; cb.nf[2] = v->proj._33; cb.nf[3] = v->proj._43;
        cb.cam[0] = v->position.x; cb.cam[1] = v->position.y; cb.cam[2] = v->position.z;
        cb.cam[3] = std::min(v->farZ, 2000.0f);   // sortFar（D2 のソートの深度の範囲）
    }
    cb.screen[0] = float(ctx.internalW); cb.screen[1] = float(ctx.internalH);
    cb.screen[2] = ctx.internalW ? 1.0f / float(ctx.internalW) : 0.0f;
    cb.screen[3] = ctx.internalH ? 1.0f / float(ctx.internalH) : 0.0f;
    cb.u[0] = depthIdx;
    cb.u[1] = (hasDepth ? 1u : 0u) | ((v && v->orthographic) ? 2u : 0u);
    const u32 slot = m_simViewRing++ % 3u;
    std::memcpy(m_simViewMapped + u64(slot) * kSimViewSlot, &cb, sizeof(cb));
    m_simViewVa = m_simViewUpload->GetGPUVirtualAddress() + u64(slot) * kSimViewSlot;
}

void VfxSystem::RecordProbeCopy(ID3D12GraphicsCommandList* cmd)
{
    ComPtr<ID3D12Device> dev;
    if (!cmd || !m_gpuReady || FAILED(cmd->GetDevice(IID_PPV_ARGS(&dev)))) return;
    m_probeRanges.clear();
    u64 total = 0;
    for (const auto& kv : m_instances)
    {
        const Instance& in = kv.second;
        ProbeRange r;
        r.entity = static_cast<u32>(entt::to_integral(in.entity)); r.emitter = in.emitter; r.cap = in.cap;
        r.count = std::min(in.cap, kProbeMaxParticles);
        r.offset = total;
        total += u64(r.count) * sizeof(GPart);
        m_probeRanges.push_back(r);
    }
    if (total == 0) return;
    if (m_probeRb) DeferredRelease::Defer(std::move(m_probeRb), nullptr);
    if (!CreateBuffer(dev.Get(), D3D12_HEAP_TYPE_READBACK, total, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST, m_probeRb))
    { m_probeRanges.clear(); return; }
    const D3D12_RESOURCE_STATES prev = m_poolState;
    Transition(cmd, m_pool.Get(), prev, D3D12_RESOURCE_STATE_COPY_SOURCE);
    size_t idx = 0;
    for (const auto& kv : m_instances)
    {
        const ProbeRange& r = m_probeRanges[idx++];
        cmd->CopyBufferRegion(m_probeRb.Get(), r.offset, m_pool.Get(), u64(kv.second.base) * sizeof(GPart), u64(r.count) * sizeof(GPart));
    }
    Transition(cmd, m_pool.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, prev);
    m_probeCopyFrame = m_frame;
    m_probeSerial = m_computeSerial;
    m_probePending = true;
}

void VfxSystem::PollProbe()
{
    // 4 フレーム待てば、フレーム N-3 のフェンスで読み戻しが済んでいる（PublishStats と同じ理屈）
    if (!m_probePending || !m_probeRb || m_frame < m_probeCopyFrame + 4) return;
    m_probePending = false;
    u64 total = 0;
    for (const ProbeRange& r : m_probeRanges) total = std::max(total, r.offset + u64(r.count) * sizeof(GPart));
    const D3D12_RANGE rd{0, static_cast<SIZE_T>(total)};
    void* mapped = nullptr;
    if (FAILED(m_probeRb->Map(0, &rd, &mapped)) || !mapped) return;
    ProbeSnapshot snap;
    snap.valid = true;
    snap.computeSerial = m_probeSerial;
    for (const ProbeRange& r : m_probeRanges)
    {
        ProbeInstance pi;
        pi.entity = r.entity; pi.emitter = r.emitter; pi.cap = r.cap; pi.truncated = r.cap > r.count;
        const GPart* src = reinterpret_cast<const GPart*>(static_cast<const u8*>(mapped) + r.offset);
        for (u32 i = 0; i < r.count; ++i)
        {
            const GPart& g = src[i];
            if (!(g.life > 0.0f)) continue;
            ProbeParticle pp;
            std::memcpy(pp.pos, g.pos, sizeof(pp.pos)); std::memcpy(pp.vel, g.vel, sizeof(pp.vel));
            pp.age = g.age; pp.life = g.life; pp.id = g.id; pp.flags = g.flags;
            pi.alive.push_back(pp);
        }
        snap.list.push_back(std::move(pi));
    }
    const D3D12_RANGE none{0, 0};
    m_probeRb->Unmap(0, &none);
    Runtime::Get().PublishProbe(std::move(snap));
}

VfxSystem::PendingStep VfxSystem::PlanStep(Instance& inst, const AssetEntry& a, const EmitterDesc& em, const AssetEntry::Em& aem,
                                           const float rows[12], const float curPos[3], double stepDt, bool isLast, float emissionMul)
{
    const double t0 = inst.clk.time;
    const SpawnStep plan = PlanSpawnStep(em.spawn, a.asset.loop, a.asset.duration, stepDt, emissionMul, inst.cap, inst.clk);
    PendingStep ps;
    ps.simCount = std::min(plan.firstId, inst.cap);
    ps.emitCount = plan.count;
    ps.statClear = isLast;

    SimCB cb{};
    std::memcpy(cb.wRow, rows, sizeof(cb.wRow));
    cb.prev[0] = inst.havePrev ? inst.prevPos[0] : curPos[0];
    cb.prev[1] = inst.havePrev ? inst.prevPos[1] : curPos[1];
    cb.prev[2] = inst.havePrev ? inst.prevPos[2] : curPos[2];
    cb.uA[0] = inst.base; cb.uA[1] = inst.cap; cb.uA[2] = plan.firstId; cb.uA[3] = plan.count;
    cb.uB[0] = aem.initStart; cb.uB[1] = aem.initCount; cb.uB[2] = aem.updStart; cb.uB[3] = aem.updCount;
    cb.fA[0] = static_cast<float>(t0); cb.fA[1] = static_cast<float>(stepDt);
    cb.uC[0] = inst.seed; cb.uC[1] = inst.statSlot; cb.uC[2] = ps.simCount; cb.uC[3] = isLast ? 1u : 0u;
    cb.uD[0] = m_curlSrv;
    static_assert(sizeof(ps.cb) == sizeof(cb), "PendingStep::cb は SimCB と同じ大きさ");
    std::memcpy(ps.cb, &cb, sizeof(cb));
    return ps;
}

// 計画した全インスタンスのステップを、フェーズごとにまとめて記録する。
//   インスタンスのプール区間は互いに素なので、同じフェーズの中ではバリアが要らない。
//   フェーズの境目（統計クリア -> sim -> emit）にだけフルのバリアを 1 つ入れる。seek の多段は「ラウンド」で全インスタンスを同時に進める。
void VfxSystem::Execute(StageCtx& ctx, std::vector<Work>& work)
{
    bool any = false;
    for (const Work& w : work) if (w.clear || !w.steps.empty()) { any = true; break; }
    if (!any) return;   // 何も走らせない: 遷移もバリアも記録しない
    ID3D12GraphicsCommandList* cmd = ctx.cmd;
    BeginCompute(ctx);
    m_statsDirty = 4;

    bool anyClear = false;
    for (const Work& w : work)
    {
        if (!w.clear) continue;
        if (!anyClear) { cmd->SetPipelineState(m_psoClear.Get()); anyClear = true; }
        SimCB cb{};
        cb.uA[0] = w.in->base; cb.uA[1] = w.in->cap;
        cmd->SetComputeRoot32BitConstants(0, 36, &cb, 0);
        cmd->Dispatch(Groups(w.in->cap), 1, 1);
    }
    if (anyClear) UavBarrier(cmd, m_pool.Get());

    size_t rounds = 0;
    for (const Work& w : work) rounds = std::max(rounds, w.steps.size());
    for (size_t r = 0; r < rounds; ++r)
    {
        bool did = false;
        for (const Work& w : work)
        {
            if (r >= w.steps.size() || !w.steps[r].statClear) continue;
            if (!did) { cmd->SetPipelineState(m_psoStatClear.Get()); did = true; }
            cmd->SetComputeRoot32BitConstants(0, 36, w.steps[r].cb, 0);
            cmd->Dispatch(1, 1, 1);
        }
        if (did) UavBarrier(cmd, m_stats.Get());

        did = false;
        for (const Work& w : work)
        {
            if (r >= w.steps.size() || w.steps[r].simCount == 0) continue;
            if (!did) { cmd->SetPipelineState(m_psoSim.Get()); did = true; }
            cmd->SetComputeRoot32BitConstants(0, 36, w.steps[r].cb, 0);
            cmd->Dispatch(Groups(w.steps[r].simCount), 1, 1);
        }
        if (did) UavBarrier(cmd, m_pool.Get());

        did = false;
        for (const Work& w : work)
        {
            if (r >= w.steps.size() || w.steps[r].emitCount == 0) continue;
            if (!did) { cmd->SetPipelineState(m_psoEmit.Get()); did = true; }
            cmd->SetComputeRoot32BitConstants(0, 36, w.steps[r].cb, 0);
            cmd->Dispatch(Groups(w.steps[r].emitCount), 1, 1);
        }
        if (did) UavBarrier(cmd, m_pool.Get());
    }
}

void VfxSystem::PublishStats(ID3D12GraphicsCommandList* cmd)
{
    // GPU の統計（生存数）を読み戻しリングへ。インクリメント後に (written - 4) % 4 を読む = 3 コピー前に書いた分。
    // 安全性は BeginFrame がフレーム N-3 のフェンスを待つこと（多重化 3）に依る。多重化数を増やすならここでフェンスを明示すること。
    // 計算が走ったフレームから 4 フレームだけコピーを続ける（止まっている間は何も記録しない）。
    if (cmd && m_gpuReady && !m_instances.empty() && m_statsDirty > 0)
    {
        --m_statsDirty;
        const u32 w = m_readbackWritten % 4;
        Transition(cmd, m_stats.Get(), m_statsState, D3D12_RESOURCE_STATE_COPY_SOURCE);
        cmd->CopyBufferRegion(m_readback[w].Get(), 0, m_stats.Get(), 0, kMaxStatSlots * sizeof(u32));
        Transition(cmd, m_stats.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        m_statsState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        ++m_readbackWritten;
        if (m_readbackWritten >= 4)
            std::memcpy(m_alive, m_readbackMapped[(m_readbackWritten - 4) % 4], sizeof(m_alive));
    }
    Stats st;
    st.computeSerial = m_computeSerial;
    st.gpuReady = m_gpuReady;
    st.gpuFailed = m_gpuFailed;
    st.poolCapacity = kPoolCapacity;
    st.vramBytes = m_gpuReady ? m_vram : 0;
    st.sorted = static_cast<u32>(m_sortedKeys.size());
    st.sortOverflow = m_sortOverflow;
    st.sortCapacity = m_sortN;
    st.halfInstances = m_statHalf;
    st.velocityInstances = m_statVelocity;
    st.lowResActive = m_statLowResActive;
    st.lowResFallback = m_statLowResFallback;
    st.lowResEdgePct = m_statEdgePct;
    st.lowResWidth = m_lowRes.Ready() ? m_lowRes.Width() : 0;
    st.lowResHeight = m_lowRes.Ready() ? m_lowRes.Height() : 0;
    for (const auto& kv : m_instances)
    {
        const Instance& in = kv.second;
        InstanceStat s;
        s.entity = static_cast<u32>(entt::to_integral(in.entity));
        s.emitter = in.emitter; s.cap = in.cap; s.spawned = in.clk.spawned;
        s.alive = m_alive[in.statSlot]; s.time = in.clk.time; s.paused = in.paused; s.finished = in.finished;
        st.list.push_back(s);
        st.poolUsed += in.cap;
    }
    st.instances = static_cast<u32>(m_instances.size());
    st.layersDrawn = m_statLayersDrawn;
    st.layersActive = CountActiveLayers();
    st.volumeQuality = m_layers.VolumeQuality();
    st.psoPending = PsoQueue::Get().Pending(); st.layersWaiting = m_layers.Waiting();
    st.layersHalf = m_statLayersDrawn > 0 && m_layers.HalfActive();
    st.vramBytes += m_gpuReady ? m_layers.VramBytes() : 0;
    for (const auto& kv : m_fx)
        st.fx.push_back(FxStat{ kv.first, kv.second.time, kv.second.paused, kv.second.finished });
    for (const auto& kv : m_assets) if (!kv.second.ok && !kv.second.error.empty()) st.lastError = kv.second.error;
    if (const std::string ve = m_layers.VolumeError(); !ve.empty()) st.lastError = ve;
    if (!m_gpuError.empty()) st.lastError = m_gpuError;
    Runtime::Get().PublishStats(std::move(st));
}

bool VfxSystem::WantsUpdate() const
{
    Runtime& rt = Runtime::Get();
    if (!rt.HasHost()) return false;
    if (m_gpuFailed) return false;   // 失敗は統計に出し済み（Active が配線されれば、以後このステージを空回りしない。今は Update が EnsureGpu で即戻る）
    if (!m_instances.empty() || !m_fx.empty() || rt.HasSeeks() || rt.HasPreload() || !m_preload.empty()) return true;
    const Host& host = rt.GetHost();
    entt::registry* reg = host.registry(host.user);
    return reg && !reg->view<VfxComponent>().empty();
}

bool VfxSystem::WantsDraw() const { return m_gpuReady && (!m_instances.empty() || !m_fx.empty()); }

VfxSystem::FxInstance& VfxSystem::TouchFx(entt::entity e, const std::string& path, const VfxAsset& a, u32 seed, bool autoplay, const std::string& name, const DirectX::XMMATRIX& world)
{
    const auto [it, added] = m_fx.try_emplace(static_cast<u32>(entt::to_integral(e)));
    FxInstance& fx = it->second;
    if (added || fx.assetPath != path || fx.seed != seed)   // 粒子の FindOrCreate と同じ条件で作り直す
    {
        fx = FxInstance{};
        fx.assetPath = path; fx.seed = seed; fx.paused = !autoplay;
        DirectX::XMFLOAT3 p;
        DirectX::XMStoreFloat3(&p, world.r[3]);
        const float pos[3] = { p.x, p.y, p.z };
        fx.lookSeed = LookSeed(seed, name, pos);
    }
    fx.touched = true;
    fx.finished = !a.loop && a.duration > 0.0f && fx.time >= a.duration;
    DirectX::XMStoreFloat4x4(&fx.world, world);
    return fx;
}

std::vector<ClusterLight> VfxSystem::ActiveLights(const FxInstance& fx, const VfxAsset& a, u32 shadowBase)
{
    std::vector<ClusterLight> out;
    if (!fx.lit || fx.finished) return out;
    const DirectX::XMMATRIX w = DirectX::XMLoadFloat4x4(&fx.world);
    const float scale = std::cbrt(std::fabs(DirectX::XMVectorGetX(DirectX::XMMatrixDeterminant(w))));
    for (size_t i = 0; i < a.lights.size(); ++i)
    {
        const LightDesc& l = a.lights[i];
        const LayerTime t = ResolveLayerTime(fx.time, a.loop, a.duration, l.start, l.duration);
        if (!t.active) continue;
        ClusterLight c;
        c.intensity = l.intensity * SampleEnvelope(l.envelope, t.t01) * Flicker(l.flickerAmount, l.flickerSpeed, fx.time, fx.lookSeed + static_cast<u32>(i)) * LightRise(l.rise, fx.time - l.start);
        if (c.intensity <= 1.0e-4f) continue;
        DirectX::XMStoreFloat3(&c.position, DirectX::XMVector3Transform(DirectX::XMVectorSet(l.offset[0], l.offset[1], l.offset[2], 1.0f), w));
        c.range = l.range * scale;
        c.sourceRadius = l.radius * scale;
        c.specular = l.specular;
        c.color = { l.color[0], l.color[1], l.color[2] };
        if (l.castShadow) { c.shadow = 1.0f; c.shadowId = shadowBase + static_cast<u32>(i); }
        out.push_back(c);
    }
    return out;
}

void VfxSystem::AppendLights(StageCtx& ctx) const
{
    if (!ctx.AppendClusterLights || !ctx.view) return;
    std::vector<ClusterLight> all;
    for (const auto& kv : m_fx)
    {
        const FxInstance& fx = kv.second;
        const auto ai = m_assets.find(fx.assetPath);
        if (ai == m_assets.end() || !ai->second.ok) continue;
        const std::vector<ClusterLight> lights = ActiveLights(fx, ai->second.asset, kv.first * kMaxLightsPerAsset + 1u);
        all.insert(all.end(), lights.begin(), lights.end());
    }
    if (all.empty()) return;
    // 影を持てるのは、明るい順に数個だけ
    std::vector<ShadowCandidate> cand;
    for (size_t i = 0; i < all.size(); ++i)
    {
        ClusterLight& c = all[i];
        if (c.shadow <= 0.0f) continue;
        c.shadow = 0.0f;
        const float dx = c.position.x - ctx.view->position.x, dy = c.position.y - ctx.view->position.y, dz = c.position.z - ctx.view->position.z;
        cand.push_back({ ShadowScore(c.intensity * (std::max)({ c.color.x, c.color.y, c.color.z }), c.range, std::sqrt(dx * dx + dy * dy + dz * dz)), c.shadowId, i, 0.0f });
    }
    PickShadowLights(cand);
    for (const ShadowCandidate& s : cand) all[s.light].shadow = s.strength;
    ctx.AppendClusterLights(ctx.self, all.data(), static_cast<u32>(all.size()));
}

std::vector<AroundLight> VfxSystem::CollectAround() const
{
    std::vector<AroundLight> out;
    for (const auto& kv : m_fx)
    {
        const auto ai = m_assets.find(kv.second.assetPath);
        if (ai == m_assets.end() || !ai->second.ok) continue;
        for (const ClusterLight& c : ActiveLights(kv.second, ai->second.asset))
        {
            AroundLight l;
            l.pos[0] = c.position.x; l.pos[1] = c.position.y; l.pos[2] = c.position.z; l.range = c.range;
            l.col[0] = c.color.x * c.intensity; l.col[1] = c.color.y * c.intensity; l.col[2] = c.color.z * c.intensity;
            l.owner = kv.first;
            out.push_back(l);
        }
    }
    const Host& host = Runtime::Get().GetHost();
    entt::registry* reg = host.registry ? host.registry(host.user) : nullptr;
    if (!reg) return out;
    const auto add = [&](entt::entity e, const Transform& tf, const DirectX::XMFLOAT3& color, float intensity, float range) -> AroundLight*   // CollectLightsAndDecals と同じ条件
    {
        if (eflags::IsDisabled(*reg, e) || !lightbudget::IsLightEffective(color.x, color.y, color.z, intensity, range)) return nullptr;
        const DirectX::XMMATRIX w = tf.parent != entt::null ? ComputeWorldMatrix(*reg, e) : tf.GetWorldMatrix();
        AroundLight& l = out.emplace_back();
        DirectX::XMFLOAT3 p;
        DirectX::XMStoreFloat3(&p, w.r[3]);
        l.pos[0] = p.x; l.pos[1] = p.y; l.pos[2] = p.z; l.range = range;
        l.col[0] = color.x * intensity; l.col[1] = color.y * intensity; l.col[2] = color.z * intensity;
        return &l;
    };
    for (auto [e, pl, tf] : reg->view<const PointLight, const Transform>().each()) add(e, tf, pl.color, pl.intensity, pl.range);
    for (auto [e, sl, tf] : reg->view<const SpotLight, const Transform>().each())
        if (AroundLight* l = add(e, tf, sl.color, sl.intensity, sl.range))
        {
            DirectX::XMFLOAT3 d;
            DirectX::XMStoreFloat3(&d, DirectX::XMVector3Normalize(DirectX::XMLoadFloat3(&sl.direction)));
            l->dir[0] = d.x; l->dir[1] = d.y; l->dir[2] = d.z;
            l->cosInner = std::cos(DirectX::XMConvertToRadians(sl.innerConeDeg));
            l->cosOuter = std::cos(DirectX::XMConvertToRadians((std::max)(sl.outerConeDeg, sl.innerConeDeg)));
        }
    return out;
}

ScreenState VfxSystem::EvaluateScreen(const ViewDesc& v) const
{
    using namespace DirectX;
    ScreenState out;
    const float amount = Runtime::Get().ScreenAmount();
    for (const auto& kv : m_fx)
    {
        const FxInstance& fx = kv.second;
        const auto ai = m_assets.find(fx.assetPath);
        if (!fx.screen || fx.finished || ai == m_assets.end() || !ai->second.ok) continue;
        const VfxAsset& a = ai->second.asset;
        const XMMATRIX w = XMLoadFloat4x4(&fx.world);
        const float scale = std::cbrt(std::fabs(XMVectorGetX(XMMatrixDeterminant(w))));
        for (size_t i = 0; i < a.screen.size(); ++i)
        {
            const ScreenDesc& d = a.screen[i];
            const LayerTime t = ResolveLayerTime(fx.time, a.loop, a.duration, d.t, d.duration);
            if (!t.active) continue;
            const XMVECTOR p = XMVector3Transform(XMVectorSet(d.offset[0], d.offset[1], d.offset[2], 1.0f), w);
            const float dist = XMVectorGetX(XMVector3Length(p - XMLoadFloat3(&v.position)));
            XMFLOAT4 c;
            XMStoreFloat4(&c, XMVector4Transform(XMVectorSetW(p, 1.0f), XMLoadFloat4x4(&v.viewProj)));
            const bool front = c.w > 0.01f;
            const float center[2] = { front ? c.x / c.w * 0.5f + 0.5f : 0.5f, front ? 0.5f - c.y / c.w * 0.5f : 0.5f };
            AddScreen(out, d, t, ScreenFalloff(dist, d.radius * scale), center, front, fx.lookSeed + static_cast<u32>(i) * 7919u, amount);
        }
    }
    return out;
}

bool VfxSystem::WantsScreen() const { return Runtime::Get().Screen().Visible(); }

void VfxSystem::DrawScreen(StageCtx& ctx) { m_screenPass.Draw(ctx, Runtime::Get().Screen()); }

u32 VfxSystem::CountActiveLayers() const
{
    u32 n = 0;
    for (const auto& kv : m_fx)
    {
        const FxInstance& fx = kv.second;
        const auto ai = m_assets.find(fx.assetPath);
        if (fx.finished || ai == m_assets.end() || !ai->second.ok) continue;
        const VfxAsset& a = ai->second.asset;
        for (const LayerDesc& l : a.layers)
            if (ResolveLayerTime(fx.time, a.loop, a.duration, l.start, l.duration).active) ++n;
    }
    return n;
}

std::vector<LayerItem> VfxSystem::CollectLayers(const ViewDesc& v) const
{
    using namespace DirectX;
    std::vector<LayerItem> items;
    for (const auto& kv : m_fx)
    {
        const FxInstance& fx = kv.second;
        const auto ai = m_assets.find(fx.assetPath);
        if (fx.finished || ai == m_assets.end() || !ai->second.ok) continue;
        const VfxAsset& a = ai->second.asset;
        if (a.layers.empty()) continue;
        std::vector<ClusterLight> own = ActiveLights(fx, a);
        const auto power = [](const ClusterLight& c) { return c.intensity * (std::max)({ c.color.x, c.color.y, c.color.z }); };
        std::stable_sort(own.begin(), own.end(), [&](const ClusterLight& x, const ClusterLight& y) { return power(x) > power(y); });
        for (size_t i = 0; i < a.layers.size(); ++i)
        {
            const LayerDesc& l = a.layers[i];
            LayerItem it;
            for (size_t k = 0; k < own.size() && k < l.ownLights; ++k)
            {
                const ClusterLight& c = own[k];
                it.ownPos[k][0] = c.position.x; it.ownPos[k][1] = c.position.y; it.ownPos[k][2] = c.position.z; it.ownPos[k][3] = c.range;
                it.ownCol[k][0] = c.color.x * c.intensity; it.ownCol[k][1] = c.color.y * c.intensity; it.ownCol[k][2] = c.color.z * c.intensity;
            }
            it.time = ResolveLayerTime(fx.time, a.loop, a.duration, l.start, l.duration);
            if (!it.time.active) continue;
            it.envelope = SampleEnvelope(l.envelope, it.time.t01);
            if (l.intensity * it.envelope <= 0.0f && (l.blend == LayerBlend::Add || l.blend == LayerBlend::Distort)) continue;   // 加算とゆがみは、0 なら見えない
            it.desc = &l;
            it.mirror = a.mirrorStrength; it.mirrorHeight = a.mirrorHeight;
            it.key = (u64(kv.first) << 8) | static_cast<u32>(i & 0xFFu);
            it.fxTime = static_cast<float>(fx.time);
            it.seed01 = Hash01(fx.lookSeed, static_cast<u32>(i), 0xF1u);
            // Transform と同じ規約（拡大 → 回転（度。x = pitch, y = yaw, z = roll）→ 移動）
            const XMMATRIX local = XMMatrixScaling(l.scale[0], l.scale[1], l.scale[2])
                                 * XMMatrixRotationRollPitchYaw(XMConvertToRadians(l.rotate[0]), XMConvertToRadians(l.rotate[1]), XMConvertToRadians(l.rotate[2]))
                                 * XMMatrixTranslation(l.offset[0], l.offset[1], l.offset[2]);
            const XMMATRIX w = local * XMLoadFloat4x4(&fx.world);
            if (std::fabs(XMVectorGetX(XMMatrixDeterminant(w))) < 1.0e-12f) continue;   // つぶれた行列（エンティティの拡大率 0）
            XMStoreFloat4x4(&it.world, w);
            items.push_back(it);
        }
    }
    if (!items.empty()) LayerRenderer::CullAndSort(items, v);
    return items;
}

void VfxSystem::Preload(StageCtx& ctx)
{
    Runtime& rt = Runtime::Get();
    if (rt.HasPreload())
    {
        if (m_preload.empty()) { m_preloadStart = std::chrono::steady_clock::now(); m_preloadCount = 0; }
        for (PreloadRequest& r : rt.TakePreload())
        {
            const auto had = std::find_if(m_preload.begin(), m_preload.end(), [&](const PreloadRequest& p) { return p.asset == r.asset; });
            if (had == m_preload.end()) { m_preload.push_back(std::move(r)); ++m_preloadCount; }
            else had->volumes = had->volumes || r.volumes;
        }
    }
    if (m_preload.empty()) { rt.SetPreloadBusy(false); return; }
    if (m_gpuFailed) { m_preload.clear(); rt.SetPreloadBusy(false); return; }
    if (!EnsureGpu(ctx, false)) return;
    ComPtr<ID3D12Device> dev;
    ctx.cmd->GetDevice(IID_PPV_ARGS(&dev));
    m_assetGen = rt.AssetGeneration();
    // .uvfx と .cso を読むのは主スレッドなので、1 コマに 3ms まで。PSO と立体は裏で進む
    const auto t0 = std::chrono::steady_clock::now();
    const bool noise = m_layers.EnsureReady(ctx, false) || m_layers.Failed();
    m_lowRes.Create(dev.Get(), ctx.descriptors);
    const bool low = m_layers.PrepareLow(dev.Get(), ctx.descriptors) && !m_lowRes.Pending();
    std::erase_if(m_preload, [&](const PreloadRequest& r)
    {
        const auto known = m_assets.find(r.asset);
        const bool read = known != m_assets.end() && known->second.gen == m_assetGen;
        if (!read && std::chrono::steady_clock::now() - t0 > std::chrono::milliseconds(3)) return false;
        const AssetEntry* a = GetAsset(r.asset);
        if (!a) return true;   // 読めない（警告は出し済み）
        if (!a->asset.screen.empty()) m_screenPass.Prepare(dev.Get(), DXGI_FORMAT_R8G8B8A8_UNORM);
        const bool volumes = !r.volumes || m_layers.PrepareVolumes(ctx, a->asset, m_assetGen, false);
        return m_layers.PreparePsos(ctx.cmd, a->asset, false) && volumes && low && (noise || a->asset.layers.empty());
    });
    if (m_preload.empty())
    {
        PsoQueue::Get().Submit([] { if (PsoCache* c = PsoCache::Active()) c->SerializeIfDirty(); });   // 途中で落ちても、次の起動で当たるように
        Logger::Info("UnoFX: エフェクト {} 種を先に用意した（{:.2f} 秒）", m_preloadCount, std::chrono::duration<double>(std::chrono::steady_clock::now() - m_preloadStart).count());
    }
    rt.SetPreloadBusy(!m_preload.empty());
}

void VfxSystem::Update(StageCtx& ctx)
{
    Runtime& rt = Runtime::Get();
    m_cov.valid = false;   // W2-D3: 被覆の記録は、同じフレームの Draw が作ったものだけ使う
    rt.SetScreen(ScreenState{});
    if (!rt.HasHost()) return;
    const Host& host = rt.GetHost();
    // 保留中の配置: アプリの毎フレームの更新（VfxTick）が消化する。結線されていない間だけ、ここで消化する（従来の道）
    if (!rt.TickDriven() && host.pollPending) host.pollPending(host.user);
    entt::registry* reg = host.registry(host.user);
    if (!reg) return;

    const float dtHost = host.frameDt ? host.frameDt(host.user) : 0.0f;
    // 決定論の経路（seek 待ち / dt = 0 のキャプチャ / 撮影の最中）では、カール場や PSO の生成を待ってでも今フレームで始める
    const ShotSample& shot = rt.Shot();
    const bool waitAsync = shot.active || rt.HasSeeks() || dtHost <= 0.0f || (host.mustWait && host.mustWait(host.user));
    rt.SetWaitGpu(waitAsync);

    auto view = reg->view<VfxComponent, Transform>();
    const bool any = view.begin() != view.end();
    Preload(ctx);
    if (!any && m_instances.empty() && m_fx.empty())   // 何も無い: コマンドは 1 つも記録しない
    {
        Stats s; s.gpuReady = m_gpuReady; s.gpuFailed = m_gpuFailed; s.lastError = m_gpuError;
        s.poolCapacity = m_gpuReady ? kPoolCapacity : 0; s.vramBytes = m_gpuReady ? m_vram : 0;
        rt.PublishStats(std::move(s));
        rt.TakeSeeks();
        if (!m_preload.empty()) m_layers.BeginFrame();   // 先読みの立体は、1 コマに少しずつ写す
        return;
    }

    if (!EnsureGpu(ctx, waitAsync)) return;
    m_layers.BeginFrame();
    std::vector<SeekRequest> seeks = rt.TakeSeeks();
    m_assetGen = rt.AssetGeneration();

    float emissionMul = 1.0f; u32 qualityCap = 0;
    if (host.quality) host.quality(host.user, emissionMul, qualityCap);
    {
        QualityEx qx;   // W2-D3: vfx.halfRes（無ければ半解像度にしない）
        if (host.qualityEx) host.qualityEx(host.user, qx);
        m_halfRes = qx.halfRes;
        m_physicalLights = qx.physicalLights;
        m_lastDt = dtHost;
    }

    m_computeBound = false;
    bool anySeek = false;
    for (auto& kv : m_instances) kv.second.touched = false;
    for (auto& kv : m_fx) kv.second.touched = false;

    {
        GpuScope scope(ctx.cmd, ctx.timer, GpuTimer::VfxSim);
        std::vector<Work> work;
        // 品質プリセットの maxParticles は「シーン全体」の予算。エンティティ順に確保し、尽きたエミッターは出さない
        u64 budgetLeft = qualityCap > 0 ? qualityCap : ~0ull;
        for (entt::entity e : view)
        {
            const VfxComponent& comp = view.get<VfxComponent>(e);
            if (comp.asset.empty()) continue;
            AssetEntry* a = GetAsset(comp.asset);
            if (!a) continue;
            const DirectX::XMMATRIX world = ComputeWorldMatrix(*reg, e);
            float rows[12]; MatrixRows(world, rows);
            const float curPos[3] = { rows[3], rows[7], rows[11] };
            const SeekRequest* sk = nullptr;
            for (const SeekRequest& s : seeks)
                if (s.entity == entt::null || s.entity == e) sk = &s;
            // 時間をかけて描く撮影: 撮り始めの時刻のまわりへ、枚数ごとに巻き戻して描き直す。終わったら元の時刻へ戻す
            SeekRequest shotSeek;
            const u32 eid = static_cast<u32>(entt::to_integral(e));
            if (shot.active || m_shotBase.count(eid))
            {
                auto b = m_shotBase.find(eid);
                if (b == m_shotBase.end())
                {
                    ShotBase base;
                    if (const auto f = m_fx.find(eid); f != m_fx.end()) base = { f->second.time, f->second.paused };
                    else for (const auto& kv : m_instances) if (kv.second.entity == e) { base = { kv.second.clk.time, kv.second.paused }; break; }
                    if (sk) base = { sk->t, !sk->resume };
                    b = m_shotBase.emplace(eid, base).first;
                }
                shotSeek.entity = e; shotSeek.t = b->second.t + (shot.active ? shot.time : 0.0);
                shotSeek.resume = !shot.active && !b->second.paused;
                sk = &shotSeek;
                if (!shot.active) m_shotBase.erase(b);
            }

            if (a->asset.HasExtras())
            {
                // 3D ノイズと焼いた立体が出来るまでは、このエフェクト全体（粒子も）を始めない。時刻がずれないように
                const bool volumesReady = m_layers.PrepareVolumes(ctx, a->asset, m_assetGen, waitAsync);
                if (!a->asset.layers.empty() && !m_layers.EnsureReady(ctx, waitAsync) && !m_layers.Failed()) continue;
                if (!a->psoReady) a->psoReady = m_layers.PreparePsos(ctx.cmd, a->asset, waitAsync) && volumesReady;
                if (!volumesReady) continue;
                const NameTag* tag = reg->try_get<NameTag>(e);
                FxInstance& fx = TouchFx(e, comp.asset, a->asset, comp.seed, comp.autoplay, tag ? tag->name : std::string(), world);
                fx.lit = comp.lights;
                fx.screen = comp.screen;
                if (sk) { fx.time = std::max(0.0, sk->t); fx.paused = !sk->resume; }
                else if (!fx.paused && !fx.finished && dtHost > 0.0f)
                    fx.time += std::min(double(dtHost) * std::max(0.0f, comp.timeScale), double(kMaxLiveDt));
                fx.finished = !a->asset.loop && a->asset.duration > 0.0f && fx.time >= a->asset.duration;
            }

            for (u32 ei = 0; ei < a->asset.emitters.size(); ++ei)
            {
                const EmitterDesc& em = a->asset.emitters[ei];
                const u32 cap = static_cast<u32>(std::min<u64>(em.maxParticles, budgetLeft));
                if (cap == 0) continue;   // 予算切れ（このエミッターは出ない）
                const u32 seed = comp.seed * 0x9E3779B1u + ei * 7919u + 1u;
                Instance* in = FindOrCreate(e, ei, comp.asset, cap, seed, comp.autoplay);
                if (!in) continue;
                budgetLeft -= cap;
                in->touched = true;
                in->lit = comp.lights;
                const AssetEntry::Em& aem = a->em[ei];
                PrepareFlipbook(ctx, em.render);

                Work w; w.in = in;
                if (in->fresh) { w.clear = true; in->fresh = false; }   // 確保の直後: 再利用した範囲に残る前の粒子を消す
                if (sk)
                {
                    anySeek = true;
                    // 決定論の seek: 巻き戻して、固定ステップで t まで再シミュレーションする（放出体は今の位置に固定）
                    w.clear = true;
                    in->clk = SpawnClock{};
                    in->finished = false;
                    in->havePrev = true;
                    std::memcpy(in->prevPos, curPos, sizeof(curPos));
                    const double t = std::max(0.0, sk->t);
                    u32 n = static_cast<u32>(std::floor(t / kSeekStepDt + 1.0e-6));
                    if (n > kMaxSeekSteps) { Logger::Warn("UnoFX: seek が長すぎる（{} 秒まで）", kMaxSeekSteps / 60); n = kMaxSeekSteps; }
                    const double rem = t - double(n) * kSeekStepDt;
                    const bool hasRem = rem > 1.0e-6 && n < kMaxSeekSteps;
                    w.steps.reserve(n + 1);
                    for (u32 i = 0; i < n; ++i)
                        w.steps.push_back(PlanStep(*in, *a, em, aem, rows, curPos, kSeekStepDt, !hasRem && i + 1 == n, emissionMul));
                    if (hasRem) w.steps.push_back(PlanStep(*in, *a, em, aem, rows, curPos, rem, true, emissionMul));
                    in->paused = !sk->resume;
                }
                else if (!in->paused && !in->finished && dtHost > 0.0f)
                {
                    const double dt = std::min(double(dtHost) * std::max(0.0f, comp.timeScale), double(kMaxLiveDt));
                    if (dt > 0.0) w.steps.push_back(PlanStep(*in, *a, em, aem, rows, curPos, dt, true, emissionMul));
                }
                if (w.clear || !w.steps.empty()) work.push_back(std::move(w));
                std::memcpy(in->prevPos, curPos, sizeof(curPos));
                in->havePrev = true;
                if (!a->asset.loop && a->asset.duration > 0.0f &&
                    in->clk.time >= double(a->asset.duration) + double(em.spawn.startDelay) + double(aem.maxLife))
                    in->finished = true;
            }
        }
        const bool simViewReady = !work.empty();
        if (simViewReady)
        {
            UploadSimView(ctx);   // 深度は 1 フレームの値。seek の全ステップが同じ深度で進む（決定論）
            ++m_computeSerial;
        }
        Execute(ctx, work);
        RecordSort(ctx, simViewReady);   // W2-D2: sim の後、同じ VfxSim のスコープの中（主ビューだけ）
    }
    // vfx_probe: seek の直後と、要求があったときだけ、プールの範囲を読み戻しへ積む（毎フレームは読まない）
    if (rt.TakeProbeWanted() || anySeek) RecordProbeCopy(ctx.cmd);
    PollProbe();

    // 消えたエンティティ / コンポーネントのインスタンスを返す
    for (auto it = m_instances.begin(); it != m_instances.end();)
    {
        if (!it->second.touched) { Release(it->second); it = m_instances.erase(it); }
        else ++it;
    }
    std::erase_if(m_fx, [](const auto& kv) { return !kv.second.touched; });
    if (!shot.active) m_shotBase.clear();
    AppendLights(ctx);
    if (ctx.view) rt.SetScreen(EvaluateScreen(*ctx.view));
    ++m_frame;
    PublishStats(ctx.cmd);
}

bool VfxSystem::CreateSortResources(ID3D12Device* dev)
{
    const std::wstring dir = PathResolver::ShaderDirW();
    if (!CreateSortRootSignature(dev, m_sortRS)) return false;
    static const wchar_t* kSortCso[kSortPsoCount] = { L"VfxSortKeys_CS.cso", L"VfxSortLocal_CS.cso", L"VfxSortGlobal_CS.cso", L"VfxSortMerge_CS.cso", L"VfxSortArgs_CS.cso" };
    for (u32 i = 0; i < kSortPsoCount; ++i)
    {
        auto bc = ShaderCompiler::LoadFromFile(dir + kSortCso[i]);
        if (bc.GetSize() == 0) return false;
        D3D12_COMPUTE_PIPELINE_STATE_DESC pso{};
        pso.pRootSignature = m_sortRS.Get();
        pso.CS = { bc.GetData(), bc.GetSize() };
        if (!(m_psoSort[i] = MakePso(dev, pso, "VfxSort"))) return false;
    }
    {
        // 描画: t0 = プール、t1 = ソート済みのキー、t2 = インスタンスの表（root SRV）、b0 = 全件共通の ViewCB、b1 = 先頭の共通の欄（root CBV。VS だけ）。s0 = 線形クランプ
        D3D12_ROOT_PARAMETER p[6]{};
        for (u32 i = 0; i < 3; ++i) { p[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; p[i].Descriptor.ShaderRegister = i; }
        for (u32 i = 3; i < 5; ++i)
        {
            p[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; p[i].Descriptor.ShaderRegister = i - 3;
            p[i].ShaderVisibility = i == 3 ? D3D12_SHADER_VISIBILITY_VERTEX : D3D12_SHADER_VISIBILITY_ALL;   // b0（ViewCB）は VS だけ。b1（HdrCB）は PS も読む
        }
        // W2-D3: b2 = GroupCB（4 DWORD。x = 組、y = 半解像度の最小 / 最大の深度の SRV、z = 被覆の倍率）
        p[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS; p[5].Constants.ShaderRegister = 2; p[5].Constants.Num32BitValues = 4;
        D3D12_STATIC_SAMPLER_DESC ss{};
        ss.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        ss.AddressU = ss.AddressV = ss.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        ss.MaxLOD = D3D12_FLOAT32_MAX;
        ss.ShaderRegister = 0;
        ss.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        ss.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        D3D12_ROOT_SIGNATURE_DESC d{};
        d.NumParameters = 6; d.pParameters = p; d.NumStaticSamplers = 1; d.pStaticSamplers = &ss;
        d.Flags = D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED
                | D3D12_ROOT_SIGNATURE_FLAG_DENY_HULL_SHADER_ROOT_ACCESS
                | D3D12_ROOT_SIGNATURE_FLAG_DENY_DOMAIN_SHADER_ROOT_ACCESS
                | D3D12_ROOT_SIGNATURE_FLAG_DENY_GEOMETRY_SHADER_ROOT_ACCESS;
        if (!MakeRootSignature(dev, d, m_sortedDrawRS)) return false;
    }
    auto vs = ShaderCompiler::LoadFromFile(dir + L"VfxSortedDraw_VS.cso");
    auto ps = ShaderCompiler::LoadFromFile(dir + L"VfxSortedDraw_PS.cso");
    if (vs.GetSize() == 0 || ps.GetSize() == 0) return false;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC g{};
    g.pRootSignature = m_sortedDrawRS.Get();
    g.VS = { vs.GetData(), vs.GetSize() };
    g.PS = { ps.GetData(), ps.GetSize() };
    g.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    g.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    g.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    g.RasterizerState.DepthClipEnable = TRUE;
    auto& rt = g.BlendState.RenderTarget[0];
    rt.BlendEnable = TRUE;
    rt.SrcBlend = D3D12_BLEND_ONE;  rt.DestBlend = D3D12_BLEND_INV_SRC_ALPHA; rt.BlendOp = D3D12_BLEND_OP_ADD;
    rt.SrcBlendAlpha = D3D12_BLEND_ZERO; rt.DestBlendAlpha = D3D12_BLEND_ONE; rt.BlendOpAlpha = D3D12_BLEND_OP_ADD;   // シーンの α は変えない（従来と同じ）
    rt.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    g.DepthStencilState.DepthEnable = FALSE;
    g.SampleMask = UINT_MAX;
    g.NumRenderTargets = 1;
    g.RTVFormats[0] = kSceneColorFmt;
    g.SampleDesc = {1, 0};
    if (!(m_psoSorted = MakePso(dev, g, "VfxSorted"))) return false;
    // 読み取り専用の DSV でテストする版（LESS_EQUAL・書き込みなし）。隠れた四角形をハードウェアで捨てる
    g.DepthStencilState.DepthEnable = TRUE;
    g.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
    g.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
    g.DSVFormat = DXGI_FORMAT_D32_FLOAT;
    if (!(m_psoSortedDepth = MakePso(dev, g, "VfxSorted"))) return false;

    // ---- W2-D3: 半解像度の RT（RGBA16F）へ描く版。色は ONE / INV_SRC_ALPHA、α（透過率）は ZERO / INV_SRC_ALPHA。
    //   (0,0,0,1) からのブレンドで、RGB = 前乗算の色、A = 透過率の積が残る。深度は半解像度の D32（最大の深度）を読み取り専用で LESS_EQUAL。
    //   この 3 本が作れなくても UnoFX は動く（半解像度 / 速度 / 被覆を使わない）。
    {
        D3D12_GRAPHICS_PIPELINE_STATE_DESC h = g;
        h.RTVFormats[0] = LowRes::kColorFormat;
        h.DSVFormat = LowRes::kDepthFormat;
        h.BlendState.RenderTarget[0].SrcBlendAlpha = D3D12_BLEND_ZERO;
        h.BlendState.RenderTarget[0].DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
        if (!(m_psoSortedHalf = MakePso(dev, h, "VfxSorted"))) { Logger::Warn("UnoFX: 半解像度の描画の PSO を作れない。全解像度で描く"); }
        // 速度（R16G16_FLOAT。ブレンドなし。VfxVelocity_VS / PS。深度は読み取り専用の DSV）
        auto vvs = ShaderCompiler::LoadFromFile(dir + L"VfxVelocity_VS.cso");
        auto vps = ShaderCompiler::LoadFromFile(dir + L"VfxVelocity_PS.cso");
        if (vvs.GetSize() > 0 && vps.GetSize() > 0)
        {
            D3D12_GRAPHICS_PIPELINE_STATE_DESC v = g;
            v.VS = { vvs.GetData(), vvs.GetSize() }; v.PS = { vps.GetData(), vps.GetSize() };
            v.RTVFormats[0] = DXGI_FORMAT_R16G16_FLOAT;   // TaaPass::kVelocityFormat
            v.BlendState.RenderTarget[0].BlendEnable = FALSE;
            m_psoVelocity = MakePso(dev, v, "VfxVelocity");
        }
        // 反応マスクの被覆（R8_UNORM。MAX のブレンド。深度は PS が読んで手動で比べる = 読み取り専用 DSV の無い後段のステージから呼ぶため）
        auto cps = ShaderCompiler::LoadFromFile(dir + L"VfxCoverage_PS.cso");
        if (cps.GetSize() > 0)
        {
            D3D12_GRAPHICS_PIPELINE_STATE_DESC c = g;
            c.PS = { cps.GetData(), cps.GetSize() };
            c.RTVFormats[0] = DXGI_FORMAT_R8_UNORM;
            c.DSVFormat = DXGI_FORMAT_UNKNOWN;
            c.DepthStencilState.DepthEnable = FALSE;
            auto& rt2 = c.BlendState.RenderTarget[0];
            rt2.SrcBlend = D3D12_BLEND_ONE; rt2.DestBlend = D3D12_BLEND_ONE; rt2.BlendOp = D3D12_BLEND_OP_MAX;
            rt2.SrcBlendAlpha = D3D12_BLEND_ONE; rt2.DestBlendAlpha = D3D12_BLEND_ONE; rt2.BlendOpAlpha = D3D12_BLEND_OP_MAX;
            m_psoCoverage = MakePso(dev, c, "VfxCoverage");
        }
    }

    D3D12_INDIRECT_ARGUMENT_DESC arg{};
    arg.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW;
    D3D12_COMMAND_SIGNATURE_DESC cs{};
    cs.ByteStride = sizeof(D3D12_DRAW_ARGUMENTS); cs.NumArgumentDescs = 1; cs.pArgumentDescs = &arg;
    if (FAILED(dev->CreateCommandSignature(&cs, nullptr, IID_PPV_ARGS(&m_drawSig)))) return false;

    // バッファ（COMMON で作る。最初の使用の前に明示の遷移を入れる）。メタは 0 初期化（件数 0）
    if (!CreateBuffer(dev, D3D12_HEAP_TYPE_DEFAULT, u64(kSortMax) * 8, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON, m_sortKeys)) return false;
    if (!CreateBuffer(dev, D3D12_HEAP_TYPE_DEFAULT, kSortMetaBytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON, m_sortMeta)) return false;
    m_keysState = m_metaState = D3D12_RESOURCE_STATE_COMMON;
    const D3D12_RANGE none{0, 0};
    if (!CreateBuffer(dev, D3D12_HEAP_TYPE_UPLOAD, u64(kSortInstSlot) * 3, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ, m_sortInstUpload)) return false;
    if (!CreateBuffer(dev, D3D12_HEAP_TYPE_UPLOAD, u64(kDrawInstSlotAligned) * 3, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ, m_drawInstUpload)) return false;
    void* m1 = nullptr; void* m2 = nullptr;
    if (FAILED(m_sortInstUpload->Map(0, &none, &m1)) || FAILED(m_drawInstUpload->Map(0, &none, &m2))) return false;
    m_sortInstMapped = static_cast<u8*>(m1); m_drawInstMapped = static_cast<u8*>(m2);
    std::memset(m1, 0, u64(kSortInstSlot) * 3); std::memset(m2, 0, u64(kDrawInstSlotAligned) * 3);
    m_vram += u64(kSortMax) * 8 + kSortMetaBytes + u64(kSortInstSlot) * 3 + u64(kDrawInstSlotAligned) * 3;
    return true;
}

// Update（主ビュー）の VfxSim のスコープの中、sim の後: ソートの対象のインスタンスを選び、キー列を作って並べる。
//   追記（CSSortKeys）→ 並べ替え（Local / Global / MergeLocal）→ DRAW の引数（CSSortArgs）。キーとメタは UAV、プールは SRV の状態で読む。
//   描画（DrawSorted）が同じフレームの AfterTranslucent で、キーを SRV、メタを INDIRECT_ARGUMENT の状態にして使う。
void VfxSystem::RecordSort(StageCtx& ctx, bool simViewReady)
{
    m_sortRecorded = false;
    m_sortedKeys.clear();
    m_sortN = 0;
    m_sortOverflow = 0;
    if (!m_sortAvail || !ctx.primary || !ctx.view || !ctx.cmd) return;

    struct Item { u64 key; u32 base, limit, priority, mode; };
    std::vector<Item> items;
    std::vector<SortCandidate> cands;
    const ViewDesc& v = *ctx.view;
    // W2-D3: 反応マスクの被覆（直近 3 フレームのうちに PI-03 が呼んだ）か velocity.write のあるエミッタは、ソートなし（加算・sort:none）でも
    //   group の経路（ソート済みの 1 回の描画。キーは並べ替えない = 加算・none は優先度 0・深度 0 で先頭へ）に入れる。被覆・速度・合成後の描画がそこだけを対象にするため。
    //   どちらも要らないフレームは従来の経路のまま（既定の絵はビット一致）。
    const bool covWanted = m_covAge < 3u;
    if (m_covAge < 1000u) ++m_covAge;
    for (const auto& kv : m_instances)
    {
        const Instance& in = kv.second;
        if (!in.touched || in.finished || in.clk.spawned == 0) continue;
        auto ai = m_assets.find(in.assetPath);
        if (ai == m_assets.end() || !ai->second.ok || in.emitter >= ai->second.asset.emitters.size()) continue;
        const RenderDesc& r = ai->second.asset.emitters[in.emitter].render;
        SortKeyMode mode;
        u32 prio = r.sortPriority;
        u32 modeU = 0;
        if (ResolveSortMode(r.blend, r.sort, mode)) modeU = static_cast<u32>(mode);
        else if (covWanted || r.velocityWrite) { modeU = 3u; prio = 0u; }   // ソートなしの group 経路
        else continue;
        Item it{ kv.first, in.base, std::min(in.clk.spawned, in.cap), prio, modeU };
        SortCandidate c;
        c.id = static_cast<u32>(items.size());
        c.cap = in.cap;
        const float dx = in.prevPos[0] - v.position.x, dy = in.prevPos[1] - v.position.y, dz = in.prevPos[2] - v.position.z;
        c.distSq = dx * dx + dy * dy + dz * dz;
        items.push_back(it);
        cands.push_back(c);
    }
    if (items.empty()) return;

    const SortSelection sel = SelectSortInstances(cands);
    m_sortOverflow = static_cast<u32>(sel.overflow.size());
    if (m_sortOverflow > 0 && !m_sortOverflowWarned)
    {
        m_sortOverflowWarned = true;
        Logger::Warn("UnoFX: ソート対象の粒子の上限（{}）を超えた。{} 個のインスタンスは、ソートなしの従来の経路で描く（カメラに近いものを優先してソート）", kSortMax, m_sortOverflow);
    }
    if (sel.sorted.empty()) return;

    m_sortSlot = m_sortRing++ % 3u;
    SortInstGpu* tbl = reinterpret_cast<SortInstGpu*>(m_sortInstMapped + u64(m_sortSlot) * kSortInstSlot);
    u32 cum = 0;
    for (u32 idx = 0; idx < sel.sorted.size(); ++idx)
    {
        const Item& it = items[sel.sorted[idx]];
        tbl[idx] = SortInstGpu{ cum, it.base, it.limit, idx, it.priority, it.mode, 0, 0 };
        cum += it.limit;
        m_sortedKeys.push_back(it.key);
    }
    if (cum == 0) { m_sortedKeys.clear(); return; }
    const u32 N = SortCapacity(sel.totalCap);
    m_sortN = N;

    ID3D12GraphicsCommandList* cmd = ctx.cmd;
    if (!simViewReady) UploadSimView(ctx, false);   // 深度は読まない（カメラの行列と near / sortFar だけ）
    Transition(cmd, m_pool.Get(), m_poolState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    m_poolState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    Transition(cmd, m_sortKeys.Get(), m_keysState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    m_keysState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    Transition(cmd, m_sortMeta.Get(), m_metaState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);   // INDIRECT_ARGUMENT -> UAV
    m_metaState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

    cmd->SetComputeRootSignature(m_sortRS.Get());
    m_computeBound = false;   // sim のルートシグネチャではなくなった
    cmd->SetComputeRootShaderResourceView(kSortRootInst, m_sortInstUpload->GetGPUVirtualAddress() + u64(m_sortSlot) * kSortInstSlot);
    cmd->SetComputeRootShaderResourceView(kSortRootPool, m_pool->GetGPUVirtualAddress());
    cmd->SetComputeRootUnorderedAccessView(kSortRootKeys, m_sortKeys->GetGPUVirtualAddress());
    cmd->SetComputeRootUnorderedAccessView(kSortRootMeta, m_sortMeta->GetGPUVirtualAddress());
    cmd->SetComputeRootConstantBufferView(kSortRootView, m_simViewVa);

    SortCB cb{};
    cb.a[0] = N; cb.a[3] = static_cast<u32>(sel.sorted.size()); cb.b[0] = cum;
    cmd->SetPipelineState(m_psoSort[kPsoKeys].Get());
    cmd->SetComputeRoot32BitConstants(kSortRootConsts, 8, &cb, 0);
    cmd->Dispatch((cum + 127u) / 128u, 1, 1);
    {
        D3D12_RESOURCE_BARRIER b[2]{};
        b[0].Type = b[1].Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        b[0].UAV.pResource = m_sortKeys.Get(); b[1].UAV.pResource = m_sortMeta.Get();
        cmd->ResourceBarrier(2, b);
    }
    ID3D12PipelineState* pso[kSortPsoCount];
    for (u32 i = 0; i < kSortPsoCount; ++i) pso[i] = m_psoSort[i].Get();
    RecordBitonicPasses(cmd, pso, m_sortKeys.Get(), N);
    cmd->SetPipelineState(m_psoSort[kPsoArgs].Get());
    cmd->SetComputeRoot32BitConstants(kSortRootConsts, 8, &cb, 0);
    cmd->Dispatch(1, 1, 1);
    m_sortRecorded = true;
}

// Draw（主ビュー）: ソート済みの 1 回の描画。インスタンスの表（gInst）をフレームに 1 回アップロードして、ExecuteIndirect で描く。
void VfxSystem::DrawSorted(StageCtx& ctx, bool hasDepth, u32 depthIdx)
{
    ID3D12GraphicsCommandList* cmd = ctx.cmd;
    const ViewDesc& v = *ctx.view;
    u8* const tbl = m_drawInstMapped + u64(m_sortSlot) * kDrawInstSlotAligned;
    std::memset(tbl, 0, kDrawInstSlot);

    // 先頭の共通の欄（VFX-05: StageCtx::tlv。無い / valid=false のフレームは 0 のまま＝仮の値で描く）
    {
        // HdrCB（16 DWORD）: tlvSrv[4] / gridParams[4] / hdr（x = tlv が有効, y = 深度の SRV 番号）/ proj（A, B）
        u32 hdr[16] = {};
        if (ctx.tlv && ctx.tlv->valid)
        {
            std::memcpy(hdr + 0, ctx.tlv->srvIndex, sizeof(u32) * 4);
            std::memcpy(hdr + 4, ctx.tlv->gridParams, sizeof(float) * 4);
            hdr[8] = 1u;
        }
        hdr[9] = depthIdx;
        std::memcpy(hdr + 12, &v.proj._33, sizeof(float));
        std::memcpy(hdr + 13, &v.proj._43, sizeof(float));
        std::memcpy(tbl, hdr, sizeof(hdr));
    }
    // 共通の DrawCB（従来の経路と同じ）
    DrawCB cbBase{};
    DirectX::XMFLOAT4X4 vpT;
    DirectX::XMStoreFloat4x4(&vpT, DirectX::XMMatrixTranspose(DirectX::XMLoadFloat4x4(&v.viewProjJittered)));
    std::memcpy(cbBase.viewProj, &vpT, sizeof(cbBase.viewProj));
    cbBase.camRight[0] = v.view._11; cbBase.camRight[1] = v.view._21; cbBase.camRight[2] = v.view._31;
    cbBase.camUp[0]    = v.view._12; cbBase.camUp[1]    = v.view._22; cbBase.camUp[2]    = v.view._32;
    cbBase.params2[0] = v.proj._33; cbBase.params2[1] = v.proj._43;
    cbBase.uP[1] = depthIdx;
    std::memcpy(tbl + kInstHeaderBytes, &cbBase, sizeof(cbBase));   // 1 件目の欄は ViewCB（ルート CBV）が読む。1 件目の粒子が無くても共通の値が入るよう、先に書いておく

    // W2-D3: 半解像度の組・速度の組の決定。半解像度の RT が作れない / 深度が無いビューは全解像度で描く（作れなかったときはログに 1 回）
    m_lowRes.NewFrame();
    m_cov = CoverageFrame{};
    const bool lowOk = hasDepth && m_psoSortedHalf && EnsureLowRes(ctx);
    const bool velOk = ctx.velocityRtv.ptr != 0 && ctx.TransitionVelocityFn && m_psoVelocity && ctx.depthDsvReadOnly.ptr != 0;
    u32 nHalf = 0, nFull = 0, nVel = 0;
    bool wantedHalfButNo = false;
    for (u32 idx = 0; idx < m_sortedKeys.size(); ++idx)
    {
        auto ii = m_instances.find(m_sortedKeys[idx]);
        if (ii == m_instances.end()) continue;
        const Instance& in = ii->second;
        auto ai = m_assets.find(in.assetPath);
        if (ai == m_assets.end() || !ai->second.ok || in.emitter >= ai->second.asset.emitters.size()) continue;
        const RenderDesc& r = ai->second.asset.emitters[in.emitter].render;
        DrawCB cb = cbBase;
        float fade = 3.0f;
        switch (r.fade) { case Fade::None: fade = 0.0f; break; case Fade::Linear: fade = 1.0f; break; case Fade::Quad: fade = 2.0f; break; default: break; }
        cb.params[0] = r.intensity; cb.params[1] = r.softDistance; cb.params[2] = fade; cb.params[3] = r.stretch;
        cb.uP[0] = 0;   // 粒子の位置はキーが持つ（プールの添字）
        cb.params2[2] = r.nearFadeStart; cb.params2[3] = r.nearFadeLen;
        // uP.z: bit0 alpha, bit1 正射, bit2..3 softMode, bit4 フリップブック（ソート済みの描画だけ）。uP.w: bit0 実深度あり, 上位 16bit = softContrast（half）
        u32 flipCb[24] = {};
        const bool flipbook = BindFlipbook(r, in.lit, flipCb, ctx);
        if (r.kind == RenderKind::Flipbook && !flipbook && m_flipWarned.insert(in.assetPath + "|" + r.texture).second)
            Logger::Warn("UnoFX: flipbook のテクスチャ / シェーダが無いので、スプライトで描く（{}）", in.assetPath);
        cb.uP[2] = (r.blend == Blend::Alpha ? 1u : 0u) | (v.orthographic ? 2u : 0u) | (static_cast<u32>(r.softMode) << 2) | (flipbook ? 16u : 0u);
        cb.uP[3] = (hasDepth ? 1u : 0u) | (static_cast<u32>(DirectX::PackedVector::XMConvertFloatToHalf(r.softContrast)) << 16);
        {
            // uP.z bit5 = 半解像度の組、bit6 = 速度を書く組（全解像度のものだけ）。camUp.w = velocity.alphaMin
            lowres::HalfResInput hi;
            hi.resolution = r.resolution; hi.alphaBlend = r.blend == Blend::Alpha; hi.endSize = ai->second.em[in.emitter].endSize;
            hi.qualityHalfRes = m_halfRes && !(Runtime::Get().Shot().active && Runtime::Get().Shot().full); hi.haveDepth = hasDepth; hi.lowResAvailable = true;
            const bool wantHalf = lowres::ResolveHalfRes(hi);
            const bool half = wantHalf && lowOk;
            if (wantHalf && !lowOk) wantedHalfButNo = true;
            if (half) { cb.uP[2] |= 32u; ++nHalf; } else ++nFull;
            if (!half && r.velocityWrite && velOk) { cb.uP[2] |= 64u; cb.camUp[3] = r.velocityAlphaMin; ++nVel; }
        }
        u8* e = tbl + kInstHeaderBytes + u64(idx) * kInstStride;
        std::memcpy(e, &cb, sizeof(cb));
        if (flipbook) std::memcpy(e + sizeof(cb), flipCb, sizeof(flipCb));
    }

    Transition(cmd, m_sortKeys.Get(), m_keysState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    m_keysState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    Transition(cmd, m_sortMeta.Get(), m_metaState, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
    m_metaState = D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;

    // W2-D3: 速度の組のための、ジッタなしの viewProj と前フレームの viewProj（HdrCB の proj の後ろ。VfxSortedDraw.hlsl の cvp0..3 / pvp0..3 / velP）
    {
        using namespace DirectX;
        float velHdr[36] = {};
        XMFLOAT4X4 t;
        XMStoreFloat4x4(&t, XMMatrixTranspose(XMLoadFloat4x4(&v.viewProj)));
        std::memcpy(velHdr + 0, &t, sizeof(float) * 16);
        XMStoreFloat4x4(&t, XMMatrixTranspose(XMLoadFloat4x4(m_havePrevViewProj ? &m_prevViewProj : &v.viewProj)));
        std::memcpy(velHdr + 16, &t, sizeof(float) * 16);
        velHdr[32] = m_lastDt;
        std::memcpy(tbl + 64, velHdr, sizeof(velHdr));
        m_prevViewProj = v.viewProj;
        m_havePrevViewProj = true;
    }
    if (wantedHalfButNo && !m_lowResWarned && !m_lowRes.Pending())
    {
        m_lowResWarned = true;
        Logger::Warn("UnoFX: 半解像度の RT / PSO を用意できない（または深度が無いビュー）ので、全解像度で描く");
    }
    m_statHalf = nHalf; m_statVelocity = nVel;
    m_statLowResFallback = wantedHalfButNo;

    const bool dsv = ctx.depthDsvReadOnly.ptr != 0 && m_psoSortedDepth;
    const D3D12_GPU_VIRTUAL_ADDRESS instVa = m_drawInstUpload->GetGPUVirtualAddress() + u64(m_sortSlot) * kDrawInstSlotAligned;
    ID3D12DescriptorHeap* heaps[] = { ctx.descriptors->GetHeap() };
    cmd->SetDescriptorHeaps(1, heaps);
    BindSortedCommon(ctx, instVa);
    const D3D12_VIEWPORT vp{0.0f, 0.0f, float(ctx.internalW), float(ctx.internalH), 0.0f, 1.0f};
    const D3D12_RECT sc{0, 0, LONG(ctx.internalW), LONG(ctx.internalH)};

    LowRes::Params lp;
    lp.projA = v.proj._33; lp.projB = v.proj._43; lp.ortho = v.orthographic;
    lp.fullW = ctx.internalW; lp.fullH = ctx.internalH; lp.fullDepthSrv = depthIdx; lp.countEdges = true;
    const bool useHalf = nHalf > 0;
    m_statLowResActive = useHalf;
    if (useHalf)
    {
        // 1) 半解像度の組（煙、ほこり、霧）: 深度の縮小 -> 半解像度の RT へ描く -> 全解像度のシーンへ合成。順序は VfxDraw の機能の中で閉じる
        m_lowRes.ReduceDepth(cmd, ctx.descriptors, lp);
        BindSortedCommon(ctx, instVa);   // ReduceDepth がルートシグネチャを替えたので束ね直す
        m_lowRes.BeginHalf(cmd);
        cmd->SetPipelineState(m_psoSortedHalf.Get());
        ExecSortedGroup(cmd, 1, m_lowRes.MinMaxSrvIndex(), 0.0f);
        m_lowRes.EndHalf(cmd);
        m_lowRes.Composite(cmd, ctx.descriptors, ctx.sceneRtv, lp);
        BindSortedCommon(ctx, instVa);
    }
    if (nFull > 0 || !useHalf)
    {
        // 2) 全解像度の組（火花、炎。半解像度の組が無いときは全部）
        cmd->SetPipelineState(dsv ? m_psoSortedDepth.Get() : m_psoSorted.Get());
        cmd->OMSetRenderTargets(1, &ctx.sceneRtv, FALSE, dsv ? &ctx.depthDsvReadOnly : nullptr);
        cmd->RSSetViewports(1, &vp);
        cmd->RSSetScissorRects(1, &sc);
        ExecSortedGroup(cmd, useHalf ? 0u : 2u, m_lowRes.MinMaxSrvIndex(), 0.0f);
    }
    if (nVel > 0 && ctx.RequireVelocity(D3D12_RESOURCE_STATE_RENDER_TARGET))
    {
        // 3) 速度（velocity.write の全解像度の組）: 不透明度が alphaMin を超える画素だけ速度の RT を上書きする。出口の状態は呼び出し側が戻す
        cmd->SetPipelineState(m_psoVelocity.Get());
        cmd->OMSetRenderTargets(1, &ctx.velocityRtv, FALSE, &ctx.depthDsvReadOnly);
        cmd->RSSetViewports(1, &vp);
        cmd->RSSetScissorRects(1, &sc);
        ExecSortedGroup(cmd, 3u, m_lowRes.MinMaxSrvIndex(), 0.0f);
    }
    if (useHalf) m_statEdgePct = m_lowRes.PollEdgePct();

    // 被覆の口（PI-03）が、この表とソート済みのキーを使って、後段（BeforeTemporal）で描き直せるようにする
    m_cov.valid = true;
    m_cov.instVa = instVa;
    m_cov.anyFull = nFull > 0; m_cov.anyHalf = useHalf;
    m_cov.projA = lp.projA; m_cov.projB = lp.projB; m_cov.ortho = lp.ortho;
    m_cov.fullW = ctx.internalW; m_cov.fullH = ctx.internalH;
}

void VfxSystem::BindSortedCommon(StageCtx& ctx, D3D12_GPU_VIRTUAL_ADDRESS instVa)
{
    ID3D12GraphicsCommandList* cmd = ctx.cmd;
    cmd->SetGraphicsRootSignature(m_sortedDrawRS.Get());
    cmd->SetGraphicsRootShaderResourceView(0, m_pool->GetGPUVirtualAddress());
    cmd->SetGraphicsRootShaderResourceView(1, m_sortKeys->GetGPUVirtualAddress());
    cmd->SetGraphicsRootShaderResourceView(2, instVa);
    cmd->SetGraphicsRootConstantBufferView(3, instVa + kInstHeaderBytes);   // ViewCB: 1 件目の DrawCB の先頭（viewProj / camRight / camUp。どの件も同じ値）
    cmd->SetGraphicsRootConstantBufferView(4, instVa);                      // HdrCB: 先頭の共通の欄（tlv ほか）
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
}

void VfxSystem::ExecSortedGroup(ID3D12GraphicsCommandList* cmd, u32 group, u32 minmaxSrv, float covScale)
{
    u32 c[4] = { group, minmaxSrv, 0, 0 };
    std::memcpy(&c[2], &covScale, sizeof(float));
    cmd->SetGraphicsRoot32BitConstants(5, 4, c, 0);
    cmd->ExecuteIndirect(m_drawSig.Get(), 1, m_sortMeta.Get(), kSortMetaArgsOffset, nullptr, 0);
}

bool VfxSystem::EnsureLowRes(StageCtx& ctx)
{
    if (ctx.internalW == 0 || ctx.internalH == 0) return false;
    ComPtr<ID3D12Device> dev;
    if (FAILED(ctx.cmd->GetDevice(IID_PPV_ARGS(&dev)))) return false;
    const u64 before = m_lowRes.VramBytes();
    if (!m_lowRes.Resize(dev.Get(), ctx.descriptors, ctx.internalW, ctx.internalH, Runtime::Get().WaitGpu())) return false;
    reslevel::Flush(ctx.cmd);   // 動的解像度の段階が変わった直後だけ（ふだんは何もしない）
    m_vram += m_lowRes.VramBytes() - before;   // 作り直しのときは差分だけ
    return true;
}

// ---- W2-D3: 速度プリパスの要求と、反応マスクの被覆 ----
bool VfxSystem::WantsVelocity() const
{
    if (!m_gpuReady || !m_psoVelocity) return false;
    for (const auto& kv : m_instances)
    {
        const Instance& in = kv.second;
        if (in.finished || in.clk.spawned == 0) continue;
        auto ai = m_assets.find(in.assetPath);
        if (ai == m_assets.end() || !ai->second.ok || in.emitter >= ai->second.asset.emitters.size()) continue;
        if (ai->second.asset.emitters[in.emitter].render.velocityWrite) return true;
    }
    return false;
}

void VfxSystem::RequestVelocity(StageCtx& ctx)
{
    if (ctx.primary && WantsVelocity()) ctx.RequestVelocityPrepass();   // BeforeShadows。書くエミッタが 1 つ以上あるときだけ
}

bool VfxSystem::DrawCoverage(StageCtx& ctx, D3D12_CPU_DESCRIPTOR_HANDLE r8Rtv, float reactiveScale)
{
    // opt-in（既定 OFF。set_taa_v2 vfxCoverage:true）。OFF のときは何も覚えず描かない = TAA v2 quality=1 でも従来の挙動
    if (!Runtime::Get().ReactiveCoverage()) return false;
    m_covAge = 0;   // 呼ばれたことを覚える（次の RecordSort が、加算 / sort:none も group の経路へ入れる）
    if (!m_cov.valid || m_instances.empty() || !m_psoCoverage || !m_gpuReady || !ctx.cmd || !ctx.descriptors || r8Rtv.ptr == 0) return false;
    if (!ctx.depth || ctx.depthSrv.ptr == 0) return false;
    // 全解像度の組の深度テストは PS が深度の SRV を読んで手動で行う（この段階は読み取り専用の DSV を持たない）。状態を整えられなければ描かない
    if (!ctx.RequireDepth(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE)) return false;
    ID3D12GraphicsCommandList* cmd = ctx.cmd;
    const u32 w = m_cov.fullW, h = m_cov.fullH;
    ID3D12DescriptorHeap* heaps[] = { ctx.descriptors->GetHeap() };
    cmd->SetDescriptorHeaps(1, heaps);
    cmd->OMSetRenderTargets(1, &r8Rtv, FALSE, nullptr);
    const D3D12_VIEWPORT vp{0.0f, 0.0f, float(w), float(h), 0.0f, 1.0f};
    const D3D12_RECT sc{0, 0, LONG(w), LONG(h)};
    cmd->RSSetViewports(1, &vp);
    cmd->RSSetScissorRects(1, &sc);
    bool drew = false;
    if (m_cov.anyFull)
    {
        BindSortedCommon(ctx, m_cov.instVa);
        cmd->SetPipelineState(m_psoCoverage.Get());
        ExecSortedGroup(cmd, m_cov.anyHalf ? 0u : 2u, m_lowRes.MinMaxSrvIndex(), reactiveScale);
        drew = true;
    }
    if (m_cov.anyHalf && m_lowRes.HasFrame())
    {
        const u64 start = ctx.descriptors->GetGpuHandle(0).ptr;
        LowRes::Params lp;
        lp.projA = m_cov.projA; lp.projB = m_cov.projB; lp.ortho = m_cov.ortho; lp.coverageScale = reactiveScale;
        lp.fullW = w; lp.fullH = h;
        lp.fullDepthSrv = static_cast<u32>((ctx.depthSrv.ptr - start) / ctx.descriptors->GetDescriptorSize());
        m_lowRes.CoverageUpsample(cmd, ctx.descriptors, r8Rtv, lp);
        drew = true;
    }
    return drew;
}

void VfxSystem::Draw(StageCtx& ctx)
{
    if (ctx.primary) m_statLayersDrawn = 0;
    if (!m_gpuReady || (m_instances.empty() && m_fx.empty()) || !ctx.view || ctx.sceneRtv.ptr == 0 || !ctx.cmd || !ctx.descriptors) return;
    // 粒子を描かないビュー（反射プローブの撮影面など）には出さない。従来の粒子経路（kViewParticles）と同じ判定
    if (!ctx.view->Has(kViewParticles)) return;
    bool anyDraw = false;
    for (const auto& kv : m_instances) if (!kv.second.finished && kv.second.clk.spawned > 0) { anyDraw = true; break; }
    const std::vector<LayerItem> layers = m_fx.empty() ? std::vector<LayerItem>{} : CollectLayers(*ctx.view);
    if (!anyDraw && layers.empty() && !(ctx.primary && !m_fx.empty())) return;

    if (!layers.empty())
    {
        const bool lit = std::any_of(layers.begin(), layers.end(), [](const LayerItem& i) { return i.desc->light.res > 0; });
        m_layers.BuildLight(ctx, layers, lit ? CollectAround() : std::vector<AroundLight>{}, m_physicalLights);
    }
    GpuScope scope(ctx.cmd, ctx.timer, GpuTimer::VfxDraw);
    // 濡れた床への映り込み（floorMirror を書いた .uvfx があるときだけ。エフェクト本体より先に、床へ足す）
    if (ctx.primary)
    {
        float h = 0.0f;
        bool any = false;
        for (const auto& kv : m_fx)
            if (const auto ai = m_assets.find(kv.second.assetPath); !kv.second.finished && ai != m_assets.end() && ai->second.ok && ai->second.asset.mirrorStrength > 0.0f)
            { any = true; h = ai->second.asset.mirrorHeight; }
        if (any)
        {
            const ViewDesc mv = LayerRenderer::MirrorView(*ctx.view, h);
            std::vector<LayerItem> mir = CollectLayers(mv);
            std::erase_if(mir, [&](const LayerItem& it) { return it.mirror <= 0.0f || it.mirrorHeight != h; });
            m_layers.DrawMirror(ctx, mv, mir);
        }
    }
    // 不透明 → 奥のレイヤー → 粒子 → 手前のレイヤー（order >= kLayerOrderFront）
    u32 drawn = layers.empty() ? 0 : m_layers.Draw(ctx, layers, false);
    if (anyDraw) DrawParticles(ctx);
    if (!layers.empty()) drawn += m_layers.Draw(ctx, layers, true);
    if (ctx.primary) m_statLayersDrawn = drawn;
}

void VfxSystem::DrawParticles(StageCtx& ctx)
{
    ID3D12GraphicsCommandList* cmd = ctx.cmd;
    Transition(cmd, m_pool.Get(), m_poolState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    m_poolState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

    // 深度（奥の断片の破棄とソフトパーティクル）。無いビューではダミー SRV を渡し、uP.w = 0 で読ませない
    u32 depthIdx = m_dummyDepthSrv;
    bool hasDepth = false;
    // W2-D2: ソート済みの描画は読み取り専用の DSV でテストするので、深度は DEPTH_READ を含む状態にする（SRV としても読める）。従来の経路だけのフレームは今のまま
    const bool useSorted = m_sortRecorded && ctx.primary && !m_sortedKeys.empty() && m_psoSorted;
    if (ctx.depth && ctx.depthSrv.ptr != 0)
    {
        ctx.RequireDepth(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE |
                         (useSorted && ctx.depthDsvReadOnly.ptr != 0 ? D3D12_RESOURCE_STATE_DEPTH_READ : D3D12_RESOURCE_STATES(0)));
        const u64 start = ctx.descriptors->GetGpuHandle(0).ptr;
        depthIdx = static_cast<u32>((ctx.depthSrv.ptr - start) / ctx.descriptors->GetDescriptorSize());
        hasDepth = true;
    }

    ID3D12DescriptorHeap* heaps[] = { ctx.descriptors->GetHeap() };
    cmd->SetDescriptorHeaps(1, heaps);
    cmd->SetGraphicsRootSignature(m_drawRS.Get());
    cmd->SetPipelineState(m_psoDraw.Get());
    cmd->SetGraphicsRootShaderResourceView(1, m_pool->GetGPUVirtualAddress());
    cmd->OMSetRenderTargets(1, &ctx.sceneRtv, FALSE, nullptr);
    const D3D12_VIEWPORT vp{0.0f, 0.0f, float(ctx.internalW), float(ctx.internalH), 0.0f, 1.0f};
    const D3D12_RECT sc{0, 0, LONG(ctx.internalW), LONG(ctx.internalH)};
    cmd->RSSetViewports(1, &vp);
    cmd->RSSetScissorRects(1, &sc);
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    const ViewDesc& v = *ctx.view;
    DrawCB cb{};
    DirectX::XMFLOAT4X4 vpT;
    DirectX::XMStoreFloat4x4(&vpT, DirectX::XMMatrixTranspose(DirectX::XMLoadFloat4x4(&v.viewProjJittered)));
    std::memcpy(cb.viewProj, &vpT, sizeof(cb.viewProj));
    // カメラの右 / 上（view 行列の回転の列）
    cb.camRight[0] = v.view._11; cb.camRight[1] = v.view._21; cb.camRight[2] = v.view._31;
    cb.camUp[0]    = v.view._12; cb.camUp[1]    = v.view._22; cb.camUp[2]    = v.view._32;
    cb.params2[0] = v.proj._33; cb.params2[1] = v.proj._43;
    // params2.zw は nearFade（開始 m, 長さ m）。以前の 1/W, 1/H はシェーダが使っていなかった（CB の大きさは 36 DWORD のまま）
    cb.uP[1] = depthIdx;

    bool curFlip = false;
    for (auto& kv : m_instances)
    {
        const Instance& in = kv.second;
        if (in.finished || in.clk.spawned == 0) continue;
        // ソート済みの描画へ入ったインスタンスは、最後の 1 回の描画で描く（m_sortedKeys は m_instances の鍵の昇順）
        if (useSorted && std::binary_search(m_sortedKeys.begin(), m_sortedKeys.end(), kv.first)) continue;
        auto ai = m_assets.find(in.assetPath);
        if (ai == m_assets.end() || !ai->second.ok || in.emitter >= ai->second.asset.emitters.size()) continue;
        const RenderDesc& r = ai->second.asset.emitters[in.emitter].render;
        float fade = 3.0f;
        switch (r.fade) { case Fade::None: fade = 0.0f; break; case Fade::Linear: fade = 1.0f; break; case Fade::Quad: fade = 2.0f; break; default: break; }
        cb.params[0] = r.intensity; cb.params[1] = r.softDistance; cb.params[2] = fade; cb.params[3] = r.stretch;
        cb.uP[0] = in.base;
        cb.params2[2] = r.nearFadeStart; cb.params2[3] = r.nearFadeLen;
        // uP.z: bit0 alpha, bit1 正射, bit2..3 softMode。uP.w: bit0 実深度あり, 上位 16bit = softContrast（half）
        cb.uP[2] = (r.blend == Blend::Alpha ? 1u : 0u) | (v.orthographic ? 2u : 0u) | (static_cast<u32>(r.softMode) << 2);
        cb.uP[3] = (hasDepth ? 1u : 0u) | (static_cast<u32>(DirectX::PackedVector::XMConvertFloatToHalf(r.softContrast)) << 16);
        u32 flipCb[24];
        const bool flipbook = BindFlipbook(r, in.lit, flipCb, ctx);
        if (r.kind == RenderKind::Flipbook && !flipbook && m_flipWarned.insert(in.assetPath + "|" + r.texture).second)
        {
            Logger::Warn("UnoFX: flipbook のテクスチャ / シェーダが無いので、スプライトで描く（{}）", in.assetPath);
        }
        if (flipbook != curFlip)
        {
            cmd->SetPipelineState(flipbook ? m_psoFlip.Get() : m_psoDraw.Get());
            curFlip = flipbook;
        }
        if (flipbook) cmd->SetGraphicsRoot32BitConstants(2, 24, flipCb, 0);
        cmd->SetGraphicsRoot32BitConstants(0, 36, &cb, 0);
        cmd->DrawInstanced(6, std::min(in.clk.spawned, in.cap), 0, 0);
    }
    // ソート済みの 1 回の描画（従来の経路で描くもの［additive・ソートなし・上限を超えたもの］の後）
    if (useSorted)
    {
        DrawSorted(ctx, hasDepth, depthIdx);
        m_sortRecorded = false;   // 主ビューで 1 回だけ使う
    }
}

} // namespace dx12e::vfx
