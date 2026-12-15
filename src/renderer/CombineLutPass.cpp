#include "renderer/CombineLutPass.h"
#include "graphics/GraphicsDevice.h"
#include "graphics/DescriptorHeap.h"
#include "graphics/Buffer.h"
#include "graphics/GpuTimer.h"
#include "graphics/GpuMarker.h"
#include "resource/ShaderCompiler.h"
#include "core/Assert.h"
#include "core/Logger.h"
#include "renderer/ColorPipeline.h"

#include "renderer/UnoDrt.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <utility>

namespace dx12e
{
namespace
{
constexpr DXGI_FORMAT kLutFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;
constexpr u32 kLutSize = 48;   // shaders/post/ColorShaper.hlsli の COMBINE_LUT_SIZE / color::kLutSize と一致

Microsoft::WRL::ComPtr<ID3D12Resource> MakeVolume(ID3D12Device* dev, u32 size, D3D12_RESOURCE_FLAGS flags,
                                                  D3D12_RESOURCE_STATES state, const wchar_t* name)
{
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
    desc.Width            = size;
    desc.Height           = size;
    desc.DepthOrArraySize = static_cast<UINT16>(size);
    desc.MipLevels        = 1;
    desc.Format           = kLutFormat;
    desc.SampleDesc       = { 1, 0 };
    desc.Layout           = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    desc.Flags            = flags;
    Microsoft::WRL::ComPtr<ID3D12Resource> r;
    ThrowIfFailed(dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, IID_PPV_ARGS(&r)));
    r->SetName(name);
    return r;
}
} // namespace

CombineLutPass::CombineLutPass()  = default;
CombineLutPass::~CombineLutPass() = default;

bool CombineLutPass::Initialize(GraphicsDevice& device, DescriptorHeap* srvHeap, const std::wstring& shaderDir, u32 frameCount)
{
    auto* dev = device.GetDevice();
    m_srvHeap    = srvHeap;
    m_shaderDir  = shaderDir;
    m_frameCount = (frameCount > 0) ? frameCount : 3;
    if (!srvHeap) return false;

    // ルートシグネチャ: p0 = b0（CBV）/ p1 = t0（DRT の表）/ p2 = u0（出力）/ s0 linear clamp
    {
        D3D12_DESCRIPTOR_RANGE srvRange{};
        srvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        srvRange.NumDescriptors = 1;
        srvRange.BaseShaderRegister = 0;
        D3D12_DESCRIPTOR_RANGE uavRange{};
        uavRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
        uavRange.NumDescriptors = 1;
        uavRange.BaseShaderRegister = 0;

        D3D12_ROOT_PARAMETER params[3]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[0].Descriptor.ShaderRegister = 0;
        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[1].DescriptorTable.NumDescriptorRanges = 1;
        params[1].DescriptorTable.pDescriptorRanges = &srvRange;
        params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[2].DescriptorTable.NumDescriptorRanges = 1;
        params[2].DescriptorTable.pDescriptorRanges = &uavRange;

        D3D12_STATIC_SAMPLER_DESC samp{};
        samp.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        samp.AddressU = samp.AddressV = samp.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samp.ShaderRegister = 0;
        samp.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        D3D12_ROOT_SIGNATURE_DESC desc{};
        desc.NumParameters = 3;
        desc.pParameters = params;
        desc.NumStaticSamplers = 1;
        desc.pStaticSamplers = &samp;
        Microsoft::WRL::ComPtr<ID3DBlob> serialized, error;
        ThrowIfFailed(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &error));
        ThrowIfFailed(dev->CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&m_rootSig)));
    }

    m_cb = std::make_unique<ConstantBuffer>();
    m_cb->Initialize(device, sizeof(color::CombineLutCB), m_frameCount * kMaxPerFrame);

    m_lut = MakeVolume(dev, kLutSize, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, L"CombineLut");
    m_drtDummy = MakeVolume(dev, 1, D3D12_RESOURCE_FLAG_NONE,
                            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                            L"CombineLutDrtDummy");

    m_block = srvHeap->AllocateBlock(4);   // [0]=LUT SRV [1]=LUT UAV [2]=DRT ダミー SRV [3]=DRT の表の SRV（作ったとき 1 回だけ書く）
    if (m_block == DescriptorHeap::kInvalidIndex) { Logger::Warn("CombineLutPass: SRV ヒープが足りない"); return false; }
    D3D12_SHADER_RESOURCE_VIEW_DESC s{};
    s.Format = kLutFormat;
    s.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
    s.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    s.Texture3D.MipLevels = 1;
    dev->CreateShaderResourceView(m_lut.Get(), &s, srvHeap->GetCpuHandle(m_block + 0));
    dev->CreateShaderResourceView(m_drtDummy.Get(), &s, srvHeap->GetCpuHandle(m_block + 2));
    D3D12_UNORDERED_ACCESS_VIEW_DESC u{};
    u.Format = kLutFormat;
    u.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE3D;
    u.Texture3D.WSize = kLutSize;
    dev->CreateUnorderedAccessView(m_lut.Get(), nullptr, &u, srvHeap->GetCpuHandle(m_block + 1));

    RecreatePipelines(device);
    Logger::Info("CombineLutPass initialized");
    return m_pso != nullptr;
}

void CombineLutPass::RecreatePipelines(GraphicsDevice& device)
{
    if (!m_rootSig) return;
    auto cs = ShaderCompiler::LoadFromFile(m_shaderDir + L"CombineLut_CS.cso");
    D3D12_COMPUTE_PIPELINE_STATE_DESC pso{};
    pso.pRootSignature = m_rootSig.Get();
    pso.CS = { cs.GetData(), cs.GetSize() };
    Microsoft::WRL::ComPtr<ID3D12PipelineState> p;
    ThrowIfFailed(device.GetDevice()->CreateComputePipelineState(&pso, IID_PPV_ARGS(&p)));
    m_pso = p;
    m_valid = false;   // PSO が変わったら焼き直す
}

// ---- Uno DRT の表（65^3 RGBA16F）----
namespace
{
constexpr u32 kDrtCacheVersion = 1;   // ★UnoDrt.cpp の式を変えたら上げる（古いキャッシュを捨てる）
constexpr u32 kDrtCacheMagic = 0x54524455u;   // "UDRT"

std::filesystem::path DrtCachePath(double peak)
{
    char* base = nullptr;
    size_t len = 0;
    if (_dupenv_s(&base, &len, "LOCALAPPDATA") != 0 || !base || !*base) { std::free(base); return {}; }
    const std::filesystem::path root(base);
    std::free(base);
    char name[96];
    std::snprintf(name, sizeof(name), "drt_v%u_s%d_p%.3f.bin", kDrtCacheVersion, drt::kTableSize, peak);
    return root / "UnoEngine" / "drtcache" / name;
}
u64 Fnv(const void* p, size_t n)
{
    u64 h = 1469598103934665603ull;
    const auto* b = static_cast<const unsigned char*>(p);
    for (size_t i = 0; i < n; ++i) { h ^= b[i]; h *= 1099511628211ull; }
    return h;
}
bool LoadDrtCache(double peak, std::vector<float>& out)
{
    const auto path = DrtCachePath(peak);
    if (path.empty()) return false;
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    struct Hdr { u32 magic, version, size, pad; double peak; u64 hash; } h{};
    f.read(reinterpret_cast<char*>(&h), sizeof(h));
    const size_t count = static_cast<size_t>(drt::kTableSize) * drt::kTableSize * drt::kTableSize * 4;
    if (!f || h.magic != kDrtCacheMagic || h.version != kDrtCacheVersion || h.size != static_cast<u32>(drt::kTableSize) || h.peak != peak) return false;
    out.resize(count);
    f.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(count * sizeof(float)));
    if (!f || Fnv(out.data(), count * sizeof(float)) != h.hash) { out.clear(); return false; }   // 壊れたキャッシュは捨てて作り直す
    return true;
}
void SaveDrtCache(double peak, const std::vector<float>& t)
{
    const auto path = DrtCachePath(peak);
    if (path.empty()) return;
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) return;
    struct Hdr { u32 magic, version, size, pad; double peak; u64 hash; } h{ kDrtCacheMagic, kDrtCacheVersion, static_cast<u32>(drt::kTableSize), 0, peak, Fnv(t.data(), t.size() * sizeof(float)) };
    f.write(reinterpret_cast<const char*>(&h), sizeof(h));
    f.write(reinterpret_cast<const char*>(t.data()), static_cast<std::streamsize>(t.size() * sizeof(float)));
}
// キャッシュ → 無ければ作って保存
std::vector<float> ObtainDrtTable(double peak, bool& fromCache, double& ms)
{
    const auto t0 = std::chrono::steady_clock::now();
    std::vector<float> t;
    fromCache = LoadDrtCache(peak, t);
    if (!fromCache)
    {
        t = drt::BuildTable(peak);
        SaveDrtCache(peak, t);
    }
    ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return t;
}
} // namespace

void CombineLutPass::UploadDrt(ID3D12GraphicsCommandList* cmd, const std::vector<float>& table, u32 frameIndex)
{
    auto* dev = static_cast<ID3D12Device*>(nullptr);
    m_lut->GetDevice(IID_PPV_ARGS(&dev));
    constexpr u32 n = static_cast<u32>(drt::kTableSize);
    const u32 rowPitch = (n * 8 + 255u) & ~255u;
    const u64 bytes = static_cast<u64>(rowPitch) * n * n;
    if (!m_drtTex)
    {
        m_drtTex = MakeVolume(dev, n, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST, L"CombineLutDrtTable");
        D3D12_SHADER_RESOURCE_VIEW_DESC s{};
        s.Format = kLutFormat;
        s.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
        s.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        s.Texture3D.MipLevels = 1;
        dev->CreateShaderResourceView(m_drtTex.Get(), &s, m_srvHeap->GetCpuHandle(m_block + 3));
    }
    else
    {
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = m_drtTex.Get();
        b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        b.Transition.StateBefore = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
        cmd->ResourceBarrier(1, &b);
    }
    auto& up = m_drtUpload[frameIndex % 3];
    if (!up)
    {
        D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_UPLOAD;
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; rd.Width = bytes; rd.Height = 1; rd.DepthOrArraySize = 1; rd.MipLevels = 1;
        rd.SampleDesc = { 1, 0 }; rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ThrowIfFailed(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&up)));
    }
    {
        void* m = nullptr;
        D3D12_RANGE none{ 0, 0 };
        up->Map(0, &none, &m);
        auto* dst = static_cast<uint8_t*>(m);
        for (u32 z = 0; z < n; ++z)
            for (u32 y = 0; y < n; ++y)
            {
                auto* row = reinterpret_cast<uint16_t*>(dst + (static_cast<size_t>(z) * n + y) * rowPitch);
                const float* src = &table[(static_cast<size_t>(z) * n + y) * n * 4];
                for (u32 x = 0; x < n * 4; ++x) row[x] = drt::FloatToHalf(src[x]);
            }
        up->Unmap(0, nullptr);
    }
    D3D12_TEXTURE_COPY_LOCATION dstL{}; dstL.pResource = m_drtTex.Get(); dstL.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    D3D12_TEXTURE_COPY_LOCATION srcL{}; srcL.pResource = up.Get(); srcL.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    srcL.PlacedFootprint.Footprint = { kLutFormat, n, n, n, rowPitch };
    cmd->CopyTextureRegion(&dstL, 0, 0, 0, &srcL, nullptr);
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = m_drtTex.Get();
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    cmd->ResourceBarrier(1, &b);
    dev->Release();
}

bool CombineLutPass::UpdateDrt(ID3D12GraphicsCommandList* cmd, double peakNits, u32 frameIndex)
{
    const double peak = (std::max)(peakNits, 50.0);
    // 裏で作っていた表が出来上がった → 差し替える
    if (m_drtFuture.valid() && m_drtFuture.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
    {
        const std::vector<float> t = m_drtFuture.get();
        ++m_drtStats.builds;
        UploadDrt(cmd, t, frameIndex);
        m_drtHavePeak = m_drtBuildingPeak; m_drtBuildingPeak = 0.0; m_drtResident = true;
    }
    if (m_drtResident && m_drtHavePeak == peak) return true;
    if (m_drtBuildingPeak == peak) return m_drtResident;   // 作成中。出来るまでは古い表で描く（無ければ従来へ縮退）
    if (!m_drtResident)
    {
        // 最初の 1 枚だけは同期（決定論: 初回のフレームから正しい絵を出す。キャッシュがあれば読むだけ）
        if (m_drtFuture.valid()) m_drtFuture.wait();
        bool fromCache = false; double ms = 0.0;
        const std::vector<float> t = ObtainDrtTable(peak, fromCache, ms);
        ++m_drtStats.builds; if (fromCache) ++m_drtStats.cacheHits; m_drtStats.lastBuildMs = ms;
        UploadDrt(cmd, t, frameIndex);
        m_drtHavePeak = peak; m_drtBuildingPeak = 0.0; m_drtResident = true;
        return true;
    }
    // ピークが変わった → 裏で作る
    if (!m_drtFuture.valid())
    {
        m_drtBuildingPeak = peak;
        m_drtFuture = std::async(std::launch::async, [this, peak] {
            bool fromCache = false; double ms = 0.0;
            return ObtainDrtTable(peak, fromCache, ms);   // 統計はメインスレッドだけが触る（ここでは数えない）
        });
    }
    return true;
}

D3D12_GPU_DESCRIPTOR_HANDLE CombineLutPass::Update(ID3D12GraphicsCommandList* cmd, GpuTimer* timer,
                                                   const PostProcessSettings& s, u32 frameIndex)
{
    D3D12_GPU_DESCRIPTOR_HANDLE none{};
    if (!IsReady() || !cmd || !color::WantsCombineLut(s)) return none;

    const color::PipelineParams pp = color::MakePipelineParams(s);
    const u64 key = color::CombineLutKey(pp);
    bool drtOk = false;
    if (pp.tonemapper == color::kTmUnoDrt)
    {
        const bool had = m_drtResident;
        const double havePeak = m_drtHavePeak;
        drtOk = UpdateDrt(cmd, pp.drtPeakNits, frameIndex);
        if (!drtOk) return none;                               // 最初の表がまだ → 従来の ToneMapGamma へ縮退
        if (!had || havePeak != m_drtHavePeak) m_valid = false;   // 表が入れ替わった → LUT を焼き直す
    }
    if (!m_valid || key != m_key)
    {
        if (frameIndex != m_lastFrameIndex) { m_lastFrameIndex = frameIndex; m_applyIndex = 0; }
        const u32 slot = (frameIndex % m_frameCount) * kMaxPerFrame + (std::min)(m_applyIndex, kMaxPerFrame - 1);
        if (m_applyIndex < kMaxPerFrame) ++m_applyIndex;
        const color::CombineLutCB cb = color::MakeCombineLutCB(pp);
        m_cb->Update(&cb, sizeof(cb), slot);

        GpuMarker::Begin(cmd, timer, GpuTimer::ColorLut);
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = m_lut.Get();
        b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        b.Transition.StateBefore = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        b.Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        cmd->ResourceBarrier(1, &b);

        cmd->SetComputeRootSignature(m_rootSig.Get());
        cmd->SetPipelineState(m_pso.Get());
        cmd->SetComputeRootConstantBufferView(0, m_cb->GetGpuAddress(slot));
        cmd->SetComputeRootDescriptorTable(1, m_srvHeap->GetGpuHandle(m_block + (drtOk ? 3u : 2u)));
        cmd->SetComputeRootDescriptorTable(2, m_srvHeap->GetGpuHandle(m_block + 1));
        cmd->Dispatch(kLutSize / 4, kLutSize / 4, kLutSize / 4);

        std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
        cmd->ResourceBarrier(1, &b);
        GpuMarker::End(cmd, timer, GpuTimer::ColorLut);

        m_key = key;
        m_valid = true;
        ++m_regenCount;
    }
    return m_srvHeap->GetGpuHandle(m_block + 0);
}

} // namespace dx12e
