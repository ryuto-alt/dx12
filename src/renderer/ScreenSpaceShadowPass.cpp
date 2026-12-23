#include "renderer/ScreenSpaceShadowPass.h"
#include "renderer/ScreenShadowMath.h"
#include "renderer/RenderStageHooks.h"
#include "renderer/StagePriority.h"
#include "graphics/GraphicsDevice.h"
#include "graphics/DescriptorHeap.h"
#include "graphics/ResolutionLevels.h"
#include "graphics/DeferredRelease.h"
#include "graphics/Buffer.h"
#include "graphics/FrameResources.h"
#include "resource/ShaderCompiler.h"
#include "core/Assert.h"
#include "core/Logger.h"

#include <algorithm>
#include <cmath>

namespace dx12e
{
using namespace DirectX;
namespace ssm = ScreenShadowMath;

namespace
{
// HLSL の cbuffer SweepLight(b1) とバイト単位で一致させること。
struct SweepLightCB
{
    i32   vp[4];       // x0, y0, x1, y1
    float proj[4];     // P00, P11, P22, 1/P32
    float lightVS[4];  // xyz + w(ローカル=1)
    float lightPx[4];  // xy = 投影点（画素番号の空間）/ z = reversed / w = range
    float params[4];   // 最大サンプル数 / surfaceThickness / bilinearThreshold / shadowContrast
    float params2[4];  // intensity / maxDistance / fadeDistance / ignoreEdgePixels
};
static_assert(sizeof(SweepLightCB) == 96, "layout mismatch with ScreenSpaceShadow.hlsl SweepLight");

// HLSL の cbuffer SweepDispatch(b0)（32bit 定数 8 個）
struct SweepDispatchConsts
{
    i32 lightX, lightY;
    u32 sector;
    i32 aMin, bMin;
    u32 pad[3];
};
static_assert(sizeof(SweepDispatchConsts) == 32, "layout mismatch with ScreenSpaceShadow.hlsl SweepDispatch");

// HLSL の cbuffer PackParams(b0)
struct PackConsts
{
    i32 vp[4];
    u32 flags;
    u32 pad[3];
};
static_assert(sizeof(PackConsts) == 32, "layout mismatch with ScreenSpaceShadow.hlsl PackParams");

constexpr DXGI_FORMAT kMaskFormat   = DXGI_FORMAT_R8_UNORM;
constexpr DXGI_FORMAT kPackedFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
constexpr u32 kWave = 64;   // HLSL の [numthreads(64,1,1)] と一致させること
// 1 フレームのサンプル総数の予算（灯数 x 画素数 x 実サンプル数）。計測（RTX 5060）で約 110G サンプル/s なので、
// 21M サンプル ≒ 0.19ms（PP §3 の ScreenShadow 葉 0.2ms）。超えるときは灯を減らし（最小 16 サンプルを保てる灯数まで。太陽が最優先）、
// 残った灯のサンプル数を予算に収まる値まで落とす。1280x720 では「太陽だけ・約 22 サンプル」になる。
// 960x540（エディタのビューポート）では「太陽 + ローカル 1 灯・各約 20 サンプル」。
// 波面の共有メモリ版（ブリーフの groupshared）は同機で直接読みより遅かった（0.6ms 対 0.34ms。ScreenSpaceShadow.hlsl 先頭）ので採らない。
// 太陽だけ 60 サンプルは 1175x547 で約 0.34ms で 0.2ms に届かないため、ブリーフの「縮退 = 太陽だけで 0.2ms 以下」をサンプル数の縮退で満たす（夜間の実測で kSampleBudget を確定する）。
constexpr double kSampleBudget = 21.0e6;
constexpr int    kMinSamples   = 16;
constexpr D3D12_RESOURCE_STATES kSrvState =
    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

// Run の結果の保留（フレームに 1 つ）。Application は 1 つしか描かない前提（ContactShadowPass と同じ）。
u32 g_pending = ScreenSpaceShadowPass::kInvalid;
} // namespace

ScreenSpaceShadowPass::ScreenSpaceShadowPass() = default;
ScreenSpaceShadowPass::~ScreenSpaceShadowPass()
{
    ReleaseTargets();
    ClearPending();
}

bool ScreenSpaceShadowPass::HasPending() { return g_pending != kInvalid; }
u32  ScreenSpaceShadowPass::TakePending() { const u32 v = g_pending; g_pending = kInvalid; return v; }
void ScreenSpaceShadowPass::ClearPending() { g_pending = kInvalid; }

void ScreenSpaceShadowPass::Initialize(GraphicsDevice& device, DescriptorHeap* srvHeap, u32 width, u32 height,
                                       const std::wstring& shaderDir)
{
    m_device    = &device;
    m_srvHeap   = srvHeap;
    m_shaderDir = shaderDir;
    auto* dev = device.GetDevice();

    // --- 掃引の RS: b0(32bit x8) + b1(CBV) + t0(深度) + u0(結果) ---
    {
        D3D12_DESCRIPTOR_RANGE srv{};  srv.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; srv.NumDescriptors = 1; srv.BaseShaderRegister = 0;
        D3D12_DESCRIPTOR_RANGE uav{};  uav.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; uav.NumDescriptors = 1; uav.BaseShaderRegister = 0;
        D3D12_ROOT_PARAMETER p[4]{};
        p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        p[0].Constants.ShaderRegister = 0; p[0].Constants.Num32BitValues = sizeof(SweepDispatchConsts) / 4;
        p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        p[1].Descriptor.ShaderRegister = 1;
        p[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        p[2].DescriptorTable.NumDescriptorRanges = 1; p[2].DescriptorTable.pDescriptorRanges = &srv;
        p[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        p[3].DescriptorTable.NumDescriptorRanges = 1; p[3].DescriptorTable.pDescriptorRanges = &uav;
        D3D12_ROOT_SIGNATURE_DESC desc{}; desc.NumParameters = 4; desc.pParameters = p;
        Microsoft::WRL::ComPtr<ID3DBlob> blob, err;
        ThrowIfFailed(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err));
        ThrowIfFailed(dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&m_rsSweep)));
    }
    // --- 詰めの RS: b0(32bit x8) + t0..t3(灯の結果) + t4(RT の太陽影) + u0(RGBA8) ---
    {
        D3D12_DESCRIPTOR_RANGE srv4{}; srv4.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; srv4.NumDescriptors = 4; srv4.BaseShaderRegister = 0;
        D3D12_DESCRIPTOR_RANGE srv1{}; srv1.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; srv1.NumDescriptors = 1; srv1.BaseShaderRegister = 4;
        D3D12_DESCRIPTOR_RANGE uav{};  uav.RangeType  = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; uav.NumDescriptors = 1;  uav.BaseShaderRegister = 0;
        D3D12_ROOT_PARAMETER p[4]{};
        p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        p[0].Constants.ShaderRegister = 0; p[0].Constants.Num32BitValues = sizeof(PackConsts) / 4;
        p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        p[1].DescriptorTable.NumDescriptorRanges = 1; p[1].DescriptorTable.pDescriptorRanges = &srv4;
        p[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        p[2].DescriptorTable.NumDescriptorRanges = 1; p[2].DescriptorTable.pDescriptorRanges = &srv1;
        p[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        p[3].DescriptorTable.NumDescriptorRanges = 1; p[3].DescriptorTable.pDescriptorRanges = &uav;
        D3D12_ROOT_SIGNATURE_DESC desc{}; desc.NumParameters = 4; desc.pParameters = p;
        Microsoft::WRL::ComPtr<ID3DBlob> blob, err;
        ThrowIfFailed(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err));
        ThrowIfFailed(dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&m_rsPack)));
    }

    RecreatePipelines(device);

    m_lightCB = std::make_unique<ConstantBuffer>();
    m_lightCB->Initialize(device, sizeof(SweepLightCB), FrameResources::kFrameCount * kLights);

    m_width  = std::max(width, 1u);
    m_height = std::max(height, 1u);
    CreateTargets(device);
    Logger::Info("ScreenSpaceShadowPass initialized ({}x{})", m_width, m_height);
}

void ScreenSpaceShadowPass::RecreatePipelines(GraphicsDevice& device)
{
    auto* dev = device.GetDevice();
    auto make = [&](const wchar_t* cso, ID3D12RootSignature* rs, Microsoft::WRL::ComPtr<ID3D12PipelineState>& out)
    {
        auto bc = ShaderCompiler::LoadFromFile(m_shaderDir + cso);
        D3D12_COMPUTE_PIPELINE_STATE_DESC d{};
        d.pRootSignature = rs;
        d.CS = { bc.GetData(), bc.GetSize() };
        ThrowIfFailed(dev->CreateComputePipelineState(&d, IID_PPV_ARGS(&out)));
    };
    make(L"ScreenSpaceShadowSweep_CS.cso", m_rsSweep.Get(), m_psoSweep);
    make(L"ScreenSpaceShadowPack_CS.cso",  m_rsPack.Get(),  m_psoPack);
}

void ScreenSpaceShadowPass::ReleaseTargets()
{
    if (m_levels[0])
    {
        if (!reslevel::InScope()) for (auto& l : m_levels) l.reset();   // 動的解像度をやめた（記述子は m_levels[0] が返す）
    }
    else if (m_srvHeap && m_block != 0xFFFFFFFFu) m_srvHeap->FreeBlock(m_block, 10);
    m_block = 0xFFFFFFFFu;
    if (reslevel::InScope())   // 動的解像度は GPU を待たずに替える: 飛行中のフレームがまだ読んでいる
    {
        for (auto& m : m_mask) if (m) DeferredRelease::Defer(std::move(m), nullptr);
        if (m_packed) DeferredRelease::Defer(std::move(m_packed), nullptr);
    }
    for (auto& m : m_mask) m.Reset();
    m_packed.Reset();
    m_resourcesOk = false;
}

void ScreenSpaceShadowPass::CreateTargets(GraphicsDevice& device)
{
    auto* dev = device.GetDevice();
    const bool leveled = reslevel::InScope();
    if (!leveled) m_block = m_srvHeap->AllocateBlock(10);
    if (!leveled && m_block == DescriptorHeap::kInvalidIndex)
    {
        Logger::Error("ScreenSpaceShadowPass: ディスクリプタブロックの確保に失敗した");
        m_block = 0xFFFFFFFFu;
        return;
    }
    D3D12_HEAP_PROPERTIES heap{}; heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    // 戻り値 = 新しく作った（記述子を書く）。leveled では既にあるレベルへ差し替えるだけのことがある。
    auto makeTex = [&](DXGI_FORMAT fmt, const wchar_t* name, Microsoft::WRL::ComPtr<ID3D12Resource>& out, u32 slot, D3D12_RESOURCE_STATES leaving) -> bool
    {
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = m_width; d.Height = m_height;
        d.DepthOrArraySize = 1; d.MipLevels = 1; d.Format = fmt; d.SampleDesc = {1, 0};
        d.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN; d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        if (leveled)
        {
            if (!m_levels[slot]) m_levels[slot] = std::make_unique<LeveledTexture>();
            bool created = false;
            LeveledTexture::Entry* e = m_levels[slot]->Use(dev, d, nullptr, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, leaving,
                                                           m_srvHeap, slot == 0 ? 10u : 0u, created);
            if (!e) ThrowIfFailed(E_OUTOFMEMORY);
            out = e->res;
            if (slot == 0) m_block = e->desc;
            if (created) out->SetName(name);
            return created;
        }
        ThrowIfFailed(dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d,
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&out)));
        out->SetName(name);
        return true;
    };
    auto makeViews = [&](ID3D12Resource* r, DXGI_FORMAT fmt, u32 uavIdx, u32 srvIdx)
    {
        D3D12_UNORDERED_ACCESS_VIEW_DESC u{}; u.Format = fmt; u.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        dev->CreateUnorderedAccessView(r, nullptr, &u, m_srvHeap->GetCpuHandle(uavIdx));   // 宛先へ直接作る（HiZPass と同じ理由）
        D3D12_SHADER_RESOURCE_VIEW_DESC s{}; s.Format = fmt; s.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        s.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; s.Texture2D.MipLevels = 1;
        dev->CreateShaderResourceView(r, &s, m_srvHeap->GetCpuHandle(srvIdx));
    };
    static const wchar_t* const kNames[kLights] = {L"ScreenShadowSun", L"ScreenShadowLocal0", L"ScreenShadowLocal1", L"ScreenShadowLocal2"};
    for (u32 i = 0; i < kLights; ++i)
    {
        if (makeTex(kMaskFormat, kNames[i], m_mask[i], i, m_maskState[i]))
            makeViews(m_mask[i].Get(), kMaskFormat, m_block + i, m_block + 4 + i);
        m_maskState[i] = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    }
    if (makeTex(kPackedFormat, L"ScreenShadowPacked", m_packed, kLights, m_packedState))
        makeViews(m_packed.Get(), kPackedFormat, m_block + 8, m_block + 9);
    m_packedState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    m_resourcesOk = true;
}

void ScreenSpaceShadowPass::Resize(GraphicsDevice& device, u32 width, u32 height)
{
    if (width == 0 || height == 0) return;
    if (width == m_width && height == m_height && m_resourcesOk && (m_levels[0] != nullptr) == reslevel::InScope()) return;   // 動的解像度の開始 / 終了では置き場所も替える
    m_width = width; m_height = height;
    ReleaseTargets();
    CreateTargets(device);
}

u64 ScreenSpaceShadowPass::VramBytes() const
{
    return m_resourcesOk ? static_cast<u64>(m_width) * m_height * (kLights * 1u + 4u) : 0ull;
}

void ScreenSpaceShadowPass::Stage(const Frame& f)
{
    ClearPending();
    m_frame = f;
    m_frame.valid = true;
}

void ScreenSpaceShadowPass::Transition(ID3D12GraphicsCommandList* cmd, ID3D12Resource* res,
                                       D3D12_RESOURCE_STATES& state, D3D12_RESOURCE_STATES next)
{
    if (state == next) return;
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = res; b.Transition.StateBefore = state; b.Transition.StateAfter = next;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    cmd->ResourceBarrier(1, &b);
    state = next;
}

u32 ScreenSpaceShadowPass::Run(ID3D12GraphicsCommandList* cmd, ID3D12Resource* depth, u32 rtSunSrv)
{
    ClearPending();
    const Frame f = m_frame;
    m_frame.valid = false;   // 1 回の Stage に 1 回の Run
    if (!f.valid || !cmd || !depth || !IsReady() || !m_srvHeap) return kInvalid;
    const XMMATRIX view = XMLoadFloat4x4(&f.view);
    const XMFLOAT4X4& pj = f.proj;
    if (std::fabs(pj._44 - 1.0f) < 1e-4f) return kInvalid;   // 正射は未対応（従来の白＝影なしへ縮退）
    if (f.vpW == 0 || f.vpH == 0 || std::fabs(pj._43) < 1e-12f) return kInvalid;

    const ssm::Rect rect{static_cast<int>(f.vpLeft), static_cast<int>(f.vpTop),
                         static_cast<int>(f.vpLeft + f.vpW), static_cast<int>(f.vpTop + f.vpH)};

    // ---- 縮退（時間の計測ではなく 画素数 x サンプル数 で決める＝撮影の決定論を壊さない）----
    //   灯の優先は 太陽 → ローカル 1 → 2 → 3。残す灯数は 予算 / (画素数 x 最小サンプル数)。実サンプル数は 予算 / (画素数 x 灯数)。
    const int    reqSamples = std::clamp(f.settings.ssSamples, 8, 256);
    const u32    requested  = (f.sunEnabled ? 1u : 0u) + std::min(f.localCount, 3u);
    const double pixels     = std::max(static_cast<double>(f.vpW) * f.vpH, 1.0);
    const u32    allowed    = static_cast<u32>(std::clamp(kSampleBudget / (pixels * kMinSamples), 1.0, 4.0));
    const u32    usable     = std::min(requested, allowed);
    const int    effSamples = std::clamp(static_cast<int>(kSampleBudget / (pixels * std::max(usable, 1u))), 8, reqSamples);
    u32 built = 0;
    // 灯 0 = 太陽 / 1..3 = ローカル。灯ごとの CB を詰める。
    struct Light { bool active = false; ssm::LightScreen screen; };
    Light lights[kLights];
    const XMMATRIX proj = XMLoadFloat4x4(&pj);
    auto fillCommon = [&](SweepLightCB& cb)
    {
        cb.vp[0] = rect.x0; cb.vp[1] = rect.y0; cb.vp[2] = rect.x1; cb.vp[3] = rect.y1;
        cb.proj[0] = pj._11; cb.proj[1] = pj._22; cb.proj[2] = pj._33; cb.proj[3] = 1.0f / pj._43;
        cb.params[0] = static_cast<float>(effSamples);
        cb.params[1] = f.settings.surfaceThickness;
        cb.params[2] = f.settings.bilinearThreshold;
        cb.params[3] = std::max(f.settings.shadowContrast, 0.01f);
        cb.params2[0] = f.settings.intensity;
        cb.params2[1] = f.settings.maxDistance;
        cb.params2[2] = std::max(f.settings.fadeDistance, 0.01f);
        cb.params2[3] = f.settings.ignoreEdgePixels ? 1.0f : 0.0f;
    };
    auto setLight = [&](u32 i, XMVECTOR vsPos /* w は 0（方向）か 1（位置） */, bool local, float range)
    {
        const XMVECTOR clip = XMVector4Transform(vsPos, proj);
        XMFLOAT4 c{}; XMStoreFloat4(&c, clip);
        if (built >= usable) return;   // 予算外の灯は掃かない
        lights[i].screen = ssm::ProjectLight(c.x, c.y, c.w, rect);
        if (!lights[i].screen.valid) return;
        SweepLightCB cb{};
        fillCommon(cb);
        XMFLOAT4 v{}; XMStoreFloat4(&v, vsPos);
        cb.lightVS[0] = v.x; cb.lightVS[1] = v.y; cb.lightVS[2] = v.z; cb.lightVS[3] = local ? 1.0f : 0.0f;
        cb.lightPx[0] = lights[i].screen.fx - 0.5f;   // 連続座標 → 画素番号の空間
        cb.lightPx[1] = lights[i].screen.fy - 0.5f;
        cb.lightPx[2] = lights[i].screen.reversed ? 1.0f : 0.0f;
        cb.lightPx[3] = range;
        m_lightCB->Update(&cb, sizeof(cb), f.frameIndex * kLights + i);
        lights[i].active = true;
        ++built;
    };
    if (f.sunEnabled)
    {
        // lightDir は進行方向。ライトへ向かう単位ベクトルをビュー空間へ（w = 0 の方向）。
        const XMVECTOR toLight = XMVector3Normalize(XMVectorNegate(XMLoadFloat3(&f.lightDir)));
        XMVECTOR vs = XMVector3Normalize(XMVector3TransformNormal(toLight, view));
        vs = XMVectorSetW(vs, 0.0f);
        setLight(0, vs, false, 0.0f);
    }
    const u32 nLocal = std::min(f.localCount, 3u);
    for (u32 li = 0; li < nLocal; ++li)
    {
        XMVECTOR p = XMVector3Transform(XMLoadFloat3(&f.locals[li].posWorld), view);
        p = XMVectorSetW(p, 1.0f);
        setLight(1 + li, p, true, f.locals[li].range);
    }

    m_lastLights   = built;
    m_lastDegraded = usable < requested || effSamples < reqSamples;

    // ---- 状態: 深度は PS のみ → PS|NON_PS（掃引が compute で読む）。マスク / 詰めは UAV へ ----
    D3D12_RESOURCE_STATES depthState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    Transition(cmd, depth, depthState, kSrvState);
    for (u32 i = 0; i < kLights; ++i) Transition(cmd, m_mask[i].Get(), m_maskState[i], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    Transition(cmd, m_packed.Get(), m_packedState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

    ID3D12DescriptorHeap* heaps[] = {m_srvHeap->GetHeap()};
    cmd->SetDescriptorHeaps(1, heaps);
    cmd->SetComputeRootSignature(m_rsSweep.Get());
    cmd->SetPipelineState(m_psoSweep.Get());
    cmd->SetComputeRootDescriptorTable(2, f.depthSrv);

    u32 flags = 0;
    for (u32 i = 0; i < kLights; ++i)
    {
        if (!lights[i].active) continue;
        flags |= 1u << i;
        cmd->SetComputeRootConstantBufferView(1, m_lightCB->GetGpuAddress(f.frameIndex * kLights + i));
        cmd->SetComputeRootDescriptorTable(3, m_srvHeap->GetGpuHandle(m_block + i));
        const auto list = ssm::BuildDispatchList(lights[i].screen, rect, static_cast<int>(kWave));
        for (const ssm::Dispatch& d : list)
        {
            if (d.Empty()) continue;
            SweepDispatchConsts c{};
            c.lightX = lights[i].screen.x; c.lightY = lights[i].screen.y;
            c.sector = d.sector; c.aMin = d.aMin; c.bMin = d.bMin;
            cmd->SetComputeRoot32BitConstants(0, sizeof(c) / 4, &c, 0);
            cmd->Dispatch(d.groupsX, d.groupsY, 1);
        }
    }

    // ---- 詰め: 灯ごとの結果 → RGBA8（t11 を作る唯一のパス）----
    for (u32 i = 0; i < kLights; ++i) Transition(cmd, m_mask[i].Get(), m_maskState[i], kSrvState);
    if (rtSunSrv != kInvalid) flags |= 16u;
    PackConsts pc{};
    pc.vp[0] = rect.x0; pc.vp[1] = rect.y0; pc.vp[2] = rect.x1; pc.vp[3] = rect.y1;
    pc.flags = flags;
    cmd->SetComputeRootSignature(m_rsPack.Get());
    cmd->SetPipelineState(m_psoPack.Get());
    cmd->SetComputeRoot32BitConstants(0, sizeof(pc) / 4, &pc, 0);
    cmd->SetComputeRootDescriptorTable(1, m_srvHeap->GetGpuHandle(m_block + 4));
    // RT の太陽影が無いときも有効な SRV を結ぶ（flags の bit4 が落ちているので読まれない）。
    cmd->SetComputeRootDescriptorTable(2, m_srvHeap->GetGpuHandle(rtSunSrv != kInvalid ? rtSunSrv : m_block + 4));
    cmd->SetComputeRootDescriptorTable(3, m_srvHeap->GetGpuHandle(m_block + 8));
    cmd->Dispatch((m_width + 7) / 8, (m_height + 7) / 8, 1);

    Transition(cmd, m_packed.Get(), m_packedState, kSrvState);
    Transition(cmd, depth, depthState, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

    g_pending = m_block + 9;
    return g_pending;
}

// ---------------------------------------------------------------------------------------------
// AfterDepthPrepass の機能: Run の結果（保留）を t11 の差し込み口へ渡すだけ（何も描かない）。
// ---------------------------------------------------------------------------------------------
namespace
{
class ScreenSpaceShadowFeature final : public IRenderFeature
{
public:
    const char* Name() const override { return "ScreenShadow"; }
    StageMask   Stages() const override { return StageBit(Stage::AfterDepthPrepass); }
    i32         Priority(Stage) const override { return stage_priority::kAfterDepthPrepass_C.lo; }
    bool        Active(Stage) const override { return ScreenSpaceShadowPass::HasPending(); }
    void        Record(Stage, StageCtx& ctx) override
    {
        const u32 srv = ScreenSpaceShadowPass::TakePending();
        if (srv != ScreenSpaceShadowPass::kInvalid && ctx.contactShadow) ctx.contactShadow->Provide(srv);
    }
};
} // namespace

std::unique_ptr<IRenderFeature> MakeScreenSpaceShadowFeature() { return std::make_unique<ScreenSpaceShadowFeature>(); }

} // namespace dx12e
