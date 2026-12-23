#include "renderer/ScreenSpaceLightingPass.h"
#include "renderer/UpscalerMath.h"
#include "graphics/Buffer.h"
#include "graphics/CommandList.h"
#include "graphics/DeferredRelease.h"
#include "graphics/DescriptorHeap.h"
#include "graphics/FrameResources.h"
#include "graphics/GraphicsDevice.h"
#include "graphics/PsoCache.h"
#include "graphics/RenderTarget.h"
#include "graphics/Texture.h"
#include "resource/ShaderCompiler.h"
#include "core/Assert.h"
#include "core/Logger.h"
#include "core/vfs/Vfs.h"

#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace dx12e
{
using namespace DirectX;

namespace
{
constexpr D3D12_RESOURCE_STATES kRead =
    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
constexpr D3D12_RESOURCE_STATES kWrite = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
constexpr u32 kMips = 4;   // SSILVB.hlsl の LVB_MIPS
constexpr u32 kDescriptors = 35u;   // SRV 13 + UAV 22（ミップの無い 10 枚 + 4 段の 3 枚）

// SSILVB.hlsl の cbuffer LvbParams とバイト単位で一致させること。
struct LvbParamsCB
{
    XMFLOAT4X4 viewToPrevClip;   // 転置済み（mul(row, M)）
    XMFLOAT4X4 view;             // 転置済み
    float proj[4];
    float depthLin[4];
    i32   size[4];
    float thick[4];
    u32   cfg[4];
    u32   in0[4], in1[4], in2[4], in3[4], in4[4];
    u32   out0[4], out1[4], out2[4], out3[4];
    i32   prevSize[4];
};
static_assert(sizeof(LvbParamsCB) == 368, "layout mismatch with SSILVB.hlsl LvbParams");

// STBN vec2（tools/gen/blue_noise.py の出力。DX10 ヘッダ付き DDS の R8G8_UNORM 64x64x32）。失敗なら空。
std::vector<u8> LoadStbn()
{
    std::vector<u8> all = vfs::ReadEngineAsset("engine/noise/stbn_vec2_64x64x32.dds");
    constexpr size_t kHeader = 4 + 124 + 20, kBytes = 64u * 64u * 32u * 2u;
    if (all.size() < kHeader + kBytes) return {};
    auto rd = [&](size_t off) { u32 v; std::memcpy(&v, all.data() + off, 4); return v; };
    if (rd(0) != 0x20534444u || rd(84) != 0x30315844u || rd(12) != 64u || rd(16) != 64u) return {};
    if (rd(128) != static_cast<u32>(DXGI_FORMAT_R8G8_UNORM) || rd(140) != 32u) return {};
    return std::vector<u8>(all.begin() + static_cast<std::ptrdiff_t>(kHeader),
                           all.begin() + static_cast<std::ptrdiff_t>(kHeader + kBytes));
}
} // namespace

ScreenSpaceLightingPass::ScreenSpaceLightingPass() = default;
ScreenSpaceLightingPass::~ScreenSpaceLightingPass() { ReleaseTargets(); }

void ScreenSpaceLightingPass::Initialize(GraphicsDevice& device, DescriptorHeap* srvHeap, u32 width, u32 height,
                                         const std::wstring& shaderDir)
{
    m_device = &device; m_srvHeap = srvHeap; m_shaderDir = shaderDir;
    m_width = std::max(width, 1u); m_height = std::max(height, 1u);
}

void ScreenSpaceLightingPass::Resize(u32 width, u32 height)
{
    if (width == 0 || height == 0) return;
    if (reslevel::InScope())
    {
        m_width = width; m_height = height;
        m_halfW = (m_width + 1u) / 2u; m_halfH = (m_height + 1u) / 2u;
        if (m_used)
        {
            if (!m_leveled) { ReleaseTargets(); m_leveled = true; }   // 開始: 従来の確保を手放す
            bool ok = m_halfW >= 16u && m_halfH >= 16u;
            const bool keep = m_targetsOk && reslevel::KeepHistory();
            for (u32 i = 0; i < TexCount && ok; ++i)
                if (!(keep && IsHistory(i))) ok = UseLevel(i);
            if (ok) m_targetsOk = true;
            else { ReleaseTargets(); InvalidateHistory(); }
        }
        else if (m_targetsOk) { ReleaseTargets(); InvalidateHistory(); }   // 画像だけ作って一度も走っていない: 古い大きさのまま残さない（次の Prepare が作る）
        if (!reslevel::KeepHistory()) InvalidateHistory();
        return;
    }
    if (width == m_width && height == m_height && !m_leveled) return;
    m_width = width; m_height = height;
    ReleaseTargets();
    InvalidateHistory();
}

void ScreenSpaceLightingPass::RecreatePipelines()
{
    if (!m_rs) return;   // まだ使っていない
    for (auto& p : m_pso) p.Reset();
    m_psoFailed = false;
    CreatePipelines();
}

void ScreenSpaceLightingPass::InvalidateHistory()
{
    m_histValid = false;
    m_colorValid = false;
    m_phase = 0;
}

void ScreenSpaceLightingPass::MarkIdle()
{
    m_ran = false;
    m_histValid = false;
    m_colorValid = false;
}

bool ScreenSpaceLightingPass::CreatePipelines()
{
    if (m_pso[PsoCount - 1]) return true;
    if (m_psoFailed || !m_device) return false;
    auto* dev = m_device->GetDevice();
    try
    {
        if (!m_device->SupportsDynamicResources()) throw std::runtime_error("SM 6.6 のバインドレスが使えない GPU");
        if (!m_rs)
        {
            D3D12_ROOT_PARAMETER p{};
            p.ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;   // b0。テクスチャはヒープを直接引く
            D3D12_STATIC_SAMPLER_DESC s{};
            s.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
            s.AddressU = s.AddressV = s.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            s.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
            s.MaxLOD = D3D12_FLOAT32_MAX;
            D3D12_ROOT_SIGNATURE_DESC d{};
            d.NumParameters = 1; d.pParameters = &p;
            d.NumStaticSamplers = 1; d.pStaticSamplers = &s;
            d.Flags = D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED;
            Microsoft::WRL::ComPtr<ID3DBlob> blob, err;
            ThrowIfFailed(D3D12SerializeRootSignature(&d, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err));
            ThrowIfFailed(dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&m_rs)));
            PsoCacheTagRootSignature(m_rs.Get(), blob->GetBufferPointer(), blob->GetBufferSize());
        }
        static const wchar_t* const kCso[PsoCount] = {L"SsilvbCapture_CS.cso", L"SsilvbPrep_CS.cso", L"SsilvbTrace_CS.cso",
                                                      L"SsilvbTemporal_CS.cso", L"SsilvbSpatial_CS.cso", L"SsilvbUpsample_CS.cso"};
        for (u32 i = 0; i < PsoCount; ++i)
        {
            auto bc = ShaderCompiler::LoadFromFile(m_shaderDir + kCso[i]);
            D3D12_COMPUTE_PIPELINE_STATE_DESC d{};
            d.pRootSignature = m_rs.Get();
            d.CS = {bc.GetData(), bc.GetSize()};
            if (PsoCache* pc = PsoCache::Active()) m_pso[i] = pc->CreateCompute(d, "Ssilvb");
            else ThrowIfFailed(dev->CreateComputePipelineState(&d, IID_PPV_ARGS(&m_pso[i])));
        }
        if (!m_cb)
        {
            m_cb = std::make_unique<ConstantBuffer>();
            m_cb->Initialize(*m_device, sizeof(LvbParamsCB), FrameResources::kFrameCount * 2u);
        }
    }
    catch (const std::exception& e)
    {
        Logger::Warn("SSILVB を用意できませんでした（{}）。従来の SSAO / SSGI で描きます", e.what());
        for (auto& p : m_pso) p.Reset();
        m_psoFailed = true;
        return false;
    }
    return true;
}

bool ScreenSpaceLightingPass::EnsureStbn(ID3D12GraphicsCommandList* cmd)
{
    if (m_stbn) return true;
    if (m_stbnFailed) return false;
    const std::vector<u8> data = LoadStbn();
    m_stbnSrv = data.empty() ? kInvalid : m_srvHeap->AllocateIndex();
    if (data.empty() || m_stbnSrv == DescriptorHeap::kInvalidIndex)
    {
        Logger::Warn("SSILVB: STBN（assets/engine/noise/stbn_vec2_64x64x32.dds）を読めません。従来の SSAO / SSGI で描きます");
        m_stbnFailed = true;
        return false;
    }
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = 64; d.Height = 64; d.DepthOrArraySize = 32; d.MipLevels = 1;
    d.Format = DXGI_FORMAT_R8G8_UNORM; d.SampleDesc = {1, 0}; d.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    std::vector<D3D12_SUBRESOURCE_DATA> sub(32);
    for (u32 i = 0; i < 32; ++i)
    {
        sub[i].pData = data.data() + static_cast<size_t>(i) * 8192u;
        sub[i].RowPitch = 128; sub[i].SlicePitch = 8192;
    }
    auto tex = std::make_unique<Texture>();
    tex->Initialize(*m_device, cmd, d, sub.data(), 32);
    tex->FinishUpload();
    tex->CreateArraySRV(*m_device, m_srvHeap->GetCpuHandle(m_stbnSrv));
    // Texture はピクセルシェーダ用の状態で終わる。compute から読むので広げておく（以後は遷移しない）。
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = tex->GetResource();
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    b.Transition.StateAfter = kRead;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    cmd->ResourceBarrier(1, &b);
    m_stbn = std::move(tex);
    return true;
}

void ScreenSpaceLightingPass::ReleaseTargets()
{
    if (m_srvHeap && m_block != kInvalid) m_srvHeap->FreeBlock(m_block, kDescriptors);
    m_block = kInvalid;
    for (u32 i = 0; i < TexCount; ++i)
    {
        // 前のフレームがまだ使っているかもしれない（GPU を待たずに Resize が来る）
        if (m_leveled) { m_levels[i].Reset(); m_tex[i].res.Reset(); }   // 段階の組が遅延解放する（記述子も）
        else if (m_tex[i].res) DeferredRelease::Defer(std::move(m_tex[i].res), nullptr);
        m_tex[i] = Tex{};
    }
    m_leveled = false;
    m_targetsOk = false;
    m_ran = false;
    m_vram = 0;
}

D3D12_RESOURCE_DESC ScreenSpaceLightingPass::TexDesc(u32 id, const wchar_t*& name) const
{
    struct Def { DXGI_FORMAT fmt; bool full; u32 mips; const wchar_t* name; };
    static const Def kDefs[TexCount] = {
        {DXGI_FORMAT_R11G11B10_FLOAT,    false, 1,     L"SsilvbPrevColor"},
        {DXGI_FORMAT_R32_FLOAT,          false, kMips, L"SsilvbViewZ0"},
        {DXGI_FORMAT_R32_FLOAT,          false, kMips, L"SsilvbViewZ1"},
        {DXGI_FORMAT_R16G16B16A16_FLOAT, false, kMips, L"SsilvbColorMips"},
        {DXGI_FORMAT_R10G10B10A2_UNORM,  false, 1,     L"SsilvbNormal"},
        {DXGI_FORMAT_R16G16B16A16_FLOAT, false, 1,     L"SsilvbTraceA"},   // トレースの結果。平滑化の結果も同じ画像へ書く
        {DXGI_FORMAT_R16G16B16A16_FLOAT, false, 1,     L"SsilvbTraceB"},
        {DXGI_FORMAT_R16G16B16A16_FLOAT, false, 1,     L"SsilvbHistA0"},
        {DXGI_FORMAT_R16G16B16A16_FLOAT, false, 1,     L"SsilvbHistA1"},
        {DXGI_FORMAT_R16G16B16A16_FLOAT, false, 1,     L"SsilvbHistB0"},
        {DXGI_FORMAT_R16G16B16A16_FLOAT, false, 1,     L"SsilvbHistB1"},
        {DXGI_FORMAT_R8G8B8A8_UNORM,     true,  1,     L"SsilvbAo"},
        {DXGI_FORMAT_R16G16B16A16_FLOAT, true,  1,     L"SsilvbGi"},
    };
    const Def& f = kDefs[id];
    name = f.name;
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = f.full ? m_width : m_halfW; d.Height = f.full ? m_height : m_halfH;
    d.DepthOrArraySize = 1; d.MipLevels = static_cast<u16>(f.mips); d.Format = f.fmt; d.SampleDesc = {1, 0};
    d.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN; d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    return d;
}

void ScreenSpaceLightingPass::WriteViews(u32 id)
{
    auto* dev = m_device->GetDevice();
    const Tex& t = m_tex[id];
    const D3D12_RESOURCE_DESC d = t.res->GetDesc();
    D3D12_SHADER_RESOURCE_VIEW_DESC s{};
    s.Format = d.Format; s.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    s.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; s.Texture2D.MipLevels = d.MipLevels;
    dev->CreateShaderResourceView(t.res.Get(), &s, m_srvHeap->GetCpuHandle(t.srv));
    for (u32 m = 0; m < d.MipLevels; ++m)
    {
        D3D12_UNORDERED_ACCESS_VIEW_DESC u{};
        u.Format = d.Format; u.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D; u.Texture2D.MipSlice = m;
        dev->CreateUnorderedAccessView(t.res.Get(), nullptr, &u, m_srvHeap->GetCpuHandle(t.uav + m));
    }
}

bool ScreenSpaceLightingPass::UseLevel(u32 id)
{
    const wchar_t* name = nullptr;
    const D3D12_RESOURCE_DESC d = TexDesc(id, name);
    Tex& t = m_tex[id];
    if (t.res && t.w == d.Width && t.h == d.Height) return true;
    auto* dev = m_device->GetDevice();
    const bool first = m_levels[id].Empty();
    bool created = false;
    LeveledTexture::Entry* e = m_levels[id].Use(dev, d, nullptr, kWrite, t.state, m_srvHeap, 1u + d.MipLevels, created);
    if (!e) return false;
    t.res = e->res; t.state = kWrite;
    t.srv = e->desc; t.uav = e->desc + 1u;
    t.w = static_cast<u32>(d.Width); t.h = d.Height;
    if (created) { t.res->SetName(name); WriteViews(id); }
    if (first) m_vram += dev->GetResourceAllocationInfo(0, 1, &d).SizeInBytes;
    return true;
}

bool ScreenSpaceLightingPass::CreateTargets()
{
    if (m_targetsOk) return true;
    m_halfW = (m_width + 1u) / 2u;
    m_halfH = (m_height + 1u) / 2u;
    if (m_halfW < 16u || m_halfH < 16u) return false;   // ミップ 4 段を持てない大きさ（最小化の途中など）
    if (reslevel::Active())   // 動的解像度の途中で使い始めた。ほかの段階は、InUse が変わったのを見て準備し直される
    {
        m_leveled = true;
        for (u32 i = 0; i < TexCount; ++i)
            if (!UseLevel(i)) { ReleaseTargets(); return false; }
        m_targetsOk = true;
        return true;
    }
    m_block = m_srvHeap->AllocateBlock(kDescriptors);
    if (m_block == DescriptorHeap::kInvalidIndex)
    {
        Logger::Error("SSILVB: ディスクリプタブロックの確保に失敗した");
        m_block = kInvalid;
        return false;
    }
    auto* dev = m_device->GetDevice();
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    u32 nextUav = TexCount;   // 0..12 = SRV、その後ろに UAV
    m_vram = 0;
    for (u32 i = 0; i < TexCount; ++i)
    {
        const wchar_t* name = nullptr;
        const D3D12_RESOURCE_DESC d = TexDesc(i, name);
        Tex& t = m_tex[i];
        ThrowIfFailed(dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, kWrite, nullptr, IID_PPV_ARGS(&t.res)));
        t.res->SetName(name);
        t.state = kWrite;
        t.w = static_cast<u32>(d.Width); t.h = d.Height;
        m_vram += dev->GetResourceAllocationInfo(0, 1, &d).SizeInBytes;
        t.srv = m_block + i;
        t.uav = m_block + nextUav;
        nextUav += d.MipLevels;
        WriteViews(i);
    }
    DX_ASSERT(nextUav == kDescriptors, "SSILVB: ディスクリプタの数が足りない");
    m_targetsOk = true;
    Logger::Info("SSILVB: {}x{}（ハーフ {}x{}）、VRAM {:.1f} MB", m_width, m_height, m_halfW, m_halfH,
                 static_cast<double>(m_vram) / 1048576.0);
    return true;
}

bool ScreenSpaceLightingPass::Prepare(ID3D12GraphicsCommandList* cmd)
{
    if (!m_srvHeap || !cmd || !CreatePipelines() || !EnsureStbn(cmd) || !CreateTargets()) return false;
    if (m_leveled) reslevel::Flush(cmd);
    return true;
}

u32 ScreenSpaceLightingPass::Srv(u32 id) const { return m_tex[id].srv; }
u32 ScreenSpaceLightingPass::Uav(u32 id, u32 mip) const { return m_tex[id].uav + mip; }
u32 ScreenSpaceLightingPass::AoSrv() const { return m_ran ? Srv(OutAo) : kInvalid; }
u32 ScreenSpaceLightingPass::GiSrv() const { return m_ran ? Srv(OutGi) : kInvalid; }

void ScreenSpaceLightingPass::To(ID3D12GraphicsCommandList* cmd, std::initializer_list<u32> ids, D3D12_RESOURCE_STATES next)
{
    D3D12_RESOURCE_BARRIER b[TexCount]{};
    u32 n = 0;
    for (const u32 id : ids)
    {
        Tex& t = m_tex[id];
        if (t.state == next) continue;
        b[n].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b[n].Transition.pResource = t.res.Get();
        b[n].Transition.StateBefore = t.state;
        b[n].Transition.StateAfter = next;
        b[n].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        t.state = next;
        ++n;
    }
    if (n) cmd->ResourceBarrier(n, b);
}

u32 ScreenSpaceLightingPass::FillConstants(const Desc& d, u32 slot)
{
    const SsgiSettings& s = *d.settings;
    const u32 w = m_write, r = w ^ 1u;
    LvbParamsCB cb{};
    const XMMATRIX view = XMLoadFloat4x4(&d.view);
    const XMMATRIX toPrev = XMMatrixMultiply(XMMatrixInverse(nullptr, view), XMLoadFloat4x4(&m_prevViewProj));
    XMStoreFloat4x4(&cb.viewToPrevClip, XMMatrixTranspose(toPrev));
    XMStoreFloat4x4(&cb.view, XMMatrixTranspose(view));
    cb.proj[0] = d.proj._11; cb.proj[1] = d.proj._22; cb.proj[2] = d.proj._31; cb.proj[3] = d.proj._32;
    cb.depthLin[0] = d.proj._33; cb.depthLin[1] = d.proj._43;
    cb.depthLin[2] = std::clamp(s.radius, 0.05f, 100.0f);
    cb.depthLin[3] = std::max(s.lvbIntensity, 0.0f);
    cb.size[0] = static_cast<i32>(m_width);  cb.size[1] = static_cast<i32>(m_height);
    cb.size[2] = static_cast<i32>(m_halfW);  cb.size[3] = static_cast<i32>(m_halfH);
    for (u32 i = 0; i < 4; ++i) cb.prevSize[i] = m_histValid ? m_histSize[i] : cb.size[i];
    cb.thick[0] = s.thicknessNear; cb.thick[1] = s.thicknessScale;
    cb.thick[2] = std::max(s.clampValue, 0.01f) * d.clampScale;
    cb.thick[3] = std::clamp(s.feedback, 0.0f, 0.98f);
    cb.cfg[0] = static_cast<u32>(std::clamp(s.sliceCount, 1, 4));
    cb.cfg[1] = static_cast<u32>(std::clamp((s.sliceSteps + 1) / 2, 2, 16));
    cb.cfg[2] = m_phase;
    cb.cfg[3] = (m_histValid && !m_cut ? 1u : 0u) | (m_colorValid ? 2u : 0u);
    auto set = [](u32 (&v)[4], u32 a, u32 b, u32 c, u32 e) { v[0] = a; v[1] = b; v[2] = c; v[3] = e; };
    set(cb.in0, d.depthSrv, d.gbufferSrv, d.velocitySrv, m_stbnSrv);
    set(cb.in1, Srv(PrevColor), m_sceneSrv, Srv(ViewZ0 + w), Srv(ViewZ0 + r));
    set(cb.in2, Srv(Normal), Srv(ColorMips), Srv(TraceA), Srv(TraceB));
    set(cb.in3, Srv(HistA0 + r), Srv(HistB0 + r), Srv(HistA0 + w), Srv(HistB0 + w));
    set(cb.in4, Srv(TraceA), Srv(TraceB), Uav(PrevColor), Uav(Normal));
    set(cb.out0, Uav(ViewZ0 + w, 0), Uav(ViewZ0 + w, 1), Uav(ViewZ0 + w, 2), Uav(ViewZ0 + w, 3));
    set(cb.out1, Uav(ColorMips, 0), Uav(ColorMips, 1), Uav(ColorMips, 2), Uav(ColorMips, 3));
    set(cb.out2, Uav(TraceA), Uav(TraceB), Uav(HistA0 + w), Uav(HistB0 + w));
    set(cb.out3, Uav(TraceA), Uav(TraceB), Uav(OutAo), Uav(OutGi));
    const u32 index = d.frameIndex * 2u + slot;
    m_cb->Update(&cb, sizeof(cb), index);
    return index;
}

void ScreenSpaceLightingPass::Bind(ID3D12GraphicsCommandList* cmd, u32 cbIndex)
{
    ID3D12DescriptorHeap* heaps[] = {m_srvHeap->GetHeap()};
    cmd->SetDescriptorHeaps(1, heaps);   // ★バインドレスの RS はヒープを張った後に張る
    cmd->SetComputeRootSignature(m_rs.Get());
    cmd->SetComputeRootConstantBufferView(0, m_cb->GetGpuAddress(cbIndex));
}

bool ScreenSpaceLightingPass::Generate(ID3D12GraphicsCommandList* cmd, const Desc& d)
{
    m_ran = false;
    if (!d.settings || d.depthSrv == kInvalid || d.gbufferSrv == kInvalid || d.velocitySrv == kInvalid || !Prepare(cmd)) return false;
    if (m_histValid && m_lastSerial + 1 != d.frameSerial) m_histValid = false;
    // 再投影の深度の照合に前フレームの視深度を使うので、色も「履歴が続いている」ときだけ使える
    if (!m_histValid || m_colorSerial + 1 != d.frameSerial) m_colorValid = false;
    const XMMATRIX viewProj = XMMatrixMultiply(XMLoadFloat4x4(&d.view), XMLoadFloat4x4(&d.proj));
    if (!m_histValid) XMStoreFloat4x4(&m_prevViewProj, viewProj);
    XMFLOAT3 eye, fwd;
    {
        const XMMATRIX inv = XMMatrixInverse(nullptr, XMLoadFloat4x4(&d.view));
        XMStoreFloat3(&eye, inv.r[3]);
        XMStoreFloat3(&fwd, XMVector3Normalize(inv.r[2]));
    }
    m_cut = m_histValid && upscale::IsCameraCut(&m_prevEye.x, &m_prevFwd.x, &eye.x, &fwd.x);   // 判定は DLSS と同じ式
    m_write ^= 1u;
    const u32 w = m_write, r = w ^ 1u;
    if (m_leveled)   // 書く側の履歴を今の大きさへ（読む側は前フレームの大きさのまま。シェーダは g_prevSize で引く）
    {
        if (!UseLevel(ViewZ0 + w) || !UseLevel(HistA0 + w) || !UseLevel(HistB0 + w)) { m_histValid = m_colorValid = false; return false; }
        reslevel::Flush(cmd);
    }
    Bind(cmd, FillConstants(d, 0));
    const u32 gx = (m_halfW + 7u) / 8u, gy = (m_halfH + 7u) / 8u;

    To(cmd, {PrevColor, ViewZ0 + r, HistA0 + r, HistB0 + r}, kRead);
    To(cmd, {ViewZ0 + w, ColorMips, Normal, TraceA, TraceB, HistA0 + w, HistB0 + w, OutAo, OutGi}, kWrite);
    cmd->SetPipelineState(m_pso[PsoPrep].Get());
    cmd->Dispatch(gx, gy, 1);
    To(cmd, {ViewZ0 + w, ColorMips, Normal}, kRead);
    cmd->SetPipelineState(m_pso[PsoTrace].Get());
    cmd->Dispatch(gx, gy, 1);
    To(cmd, {TraceA, TraceB}, kRead);
    cmd->SetPipelineState(m_pso[PsoTemporal].Get());
    cmd->Dispatch(gx, gy, 1);
    To(cmd, {HistA0 + w, HistB0 + w}, kRead);
    To(cmd, {TraceA, TraceB}, kWrite);
    cmd->SetPipelineState(m_pso[PsoSpatial].Get());
    cmd->Dispatch(gx, gy, 1);
    To(cmd, {TraceA, TraceB}, kRead);
    cmd->SetPipelineState(m_pso[PsoUpsample].Get());
    cmd->Dispatch((m_width + 7u) / 8u, (m_height + 7u) / 8u, 1);
    To(cmd, {OutAo, OutGi}, kRead);

    XMStoreFloat4x4(&m_prevViewProj, viewProj);
    m_prevEye   = eye;
    m_prevFwd   = fwd;
    m_histValid = true;
    m_histSize  = {static_cast<i32>(m_width), static_cast<i32>(m_height), static_cast<i32>(m_halfW), static_cast<i32>(m_halfH)};
    m_lastSerial = d.frameSerial;
    m_phase = (m_phase + 1u) & 0xFFFFu;
    m_ran = m_used = true;
    return true;
}

void ScreenSpaceLightingPass::Capture(CommandList& cmd, RenderTarget& sceneRT, const Desc& d)
{
    if (!m_ran || !d.settings) return;
    m_sceneSrv = sceneRT.GetSrvIndex();
    sceneRT.Transition(cmd, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    ID3D12GraphicsCommandList* c = cmd.GetNative();
    if (m_leveled)
    {
        if (!UseLevel(PrevColor)) { m_colorValid = false; return; }
        reslevel::Flush(c);
    }
    To(c, {PrevColor}, kWrite);
    Bind(c, FillConstants(d, 1));
    c->SetPipelineState(m_pso[PsoCapture].Get());
    c->Dispatch((m_halfW + 7u) / 8u, (m_halfH + 7u) / 8u, 1);
    m_colorValid = true;
    m_colorSerial = d.frameSerial;
}

} // namespace dx12e
