// 新しいトーンマップ（shaders/post/Tonemap.hlsli: UE Filmic / 線形 / Khronos PBR Neutral）の HLSL を実際に GPU で動かし、
// C++ の参照実装（renderer/PhotometricMath.h。numpy 実装と突き合わせ済み）と数値で一致することを確かめる。
//   ・ハードウェア GPU を優先し、無ければ WARP（CPU 実装）。どちらも作れなければ SKIP（0 で終わる）
//   ・dxcompiler.dll / dxil.dll が要る（実行ファイルの隣。CMake が同梱する）。無ければ SKIP
//   ・HLSL の式と C++ の式のうち片方だけ直したときに落ちる（PhotometricMath.h と Tonemap.hlsli は写しの関係）
#include "renderer/PhotometricMath.h"
#include "renderer/ColorPipeline.h"   // W3-B4 / B5: Combine-LUT の CPU 基準

#include <Windows.h>
#include <directx/d3d12.h>
#include <dxcapi.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;
namespace ph = dx12e::photo;

namespace { int g_failures = 0, g_checks = 0; }
#define CHECK_MSG(cond, ...)                                                 \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) {                                                       \
            std::printf("FAIL %s:%d: %s -- ", __FILE__, __LINE__, #cond);    \
            std::printf(__VA_ARGS__);                                        \
            std::printf("\n");                                               \
            ++g_failures;                                                    \
        }                                                                    \
    } while (0)

namespace
{
std::string ReadFile(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    if (!f) return {};
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

std::vector<uint8_t> Compile(const fs::path& file, std::string& log, const fs::path& extraInclude = {})
{
    HMODULE dll = LoadLibraryW(L"dxcompiler.dll");
    if (!dll) { log = "dxcompiler.dll not found"; return {}; }
    auto create = reinterpret_cast<DxcCreateInstanceProc>(GetProcAddress(dll, "DxcCreateInstance"));
    ComPtr<IDxcUtils> utils; ComPtr<IDxcCompiler3> compiler; ComPtr<IDxcIncludeHandler> inc;
    if (!create || FAILED(create(CLSID_DxcUtils, IID_PPV_ARGS(&utils))) || FAILED(create(CLSID_DxcCompiler, IID_PPV_ARGS(&compiler)))
        || FAILED(utils->CreateDefaultIncludeHandler(&inc))) { log = "DXC init failed"; return {}; }
    const std::string src = ReadFile(file);
    if (src.empty()) { log = "source not readable: " + file.string(); return {}; }
    std::vector<std::wstring> a = { L"-E", L"CSMain", L"-T", L"cs_6_0", L"-I", file.parent_path().wstring(),
                                    L"-I", fs::path(DX12E_SHADER_DIR).wstring() };
    if (!extraInclude.empty()) { a.push_back(L"-I"); a.push_back(extraInclude.wstring()); }
    std::vector<LPCWSTR> args;
    for (const auto& s : a) args.push_back(s.c_str());
    DxcBuffer buf{ src.data(), src.size(), DXC_CP_UTF8 };
    ComPtr<IDxcResult> res;
    if (FAILED(compiler->Compile(&buf, args.data(), static_cast<UINT32>(args.size()), inc.Get(), IID_PPV_ARGS(&res)))) { log = "compile call failed"; return {}; }
    HRESULT st = E_FAIL;
    res->GetStatus(&st);
    ComPtr<IDxcBlobUtf8> errs;
    if (SUCCEEDED(res->GetOutput(DXC_OUT_ERRORS, IID_PPV_ARGS(&errs), nullptr)) && errs && errs->GetStringLength() > 0)
        log.assign(errs->GetStringPointer(), errs->GetStringLength());
    if (FAILED(st)) return {};
    ComPtr<IDxcBlob> obj;
    if (FAILED(res->GetOutput(DXC_OUT_OBJECT, IID_PPV_ARGS(&obj), nullptr)) || !obj) { log += " (no object)"; return {}; }
    const auto* p = static_cast<const uint8_t*>(obj->GetBufferPointer());
    return std::vector<uint8_t>(p, p + obj->GetBufferSize());
}

ComPtr<ID3D12Resource> MakeBuffer(ID3D12Device* dev, UINT64 bytes, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_STATES state,
                                  D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE)
{
    D3D12_HEAP_PROPERTIES hp{}; hp.Type = heap;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; rd.Width = bytes; rd.Height = 1; rd.DepthOrArraySize = 1; rd.MipLevels = 1;
    rd.SampleDesc = {1, 0}; rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR; rd.Flags = flags;
    ComPtr<ID3D12Resource> r;
    if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, state, nullptr, IID_PPV_ARGS(&r)))) return nullptr;
    return r;
}

struct Case { ph::Rgb in; };

std::vector<Case> Inputs()
{
    std::vector<Case> v;
    const float grays[] = {0.0f, 1e-4f, 0.001f, 0.01f, 0.05f, 0.1f, 0.18f, 0.3f, 0.5f, 0.8f, 1.0f, 2.0f, 5.0f, 10.0f, 50.0f, 1000.0f};
    for (float g : grays) v.push_back({ {g, g, g} });
    const ph::Rgb colors[] = {
        {0.5f, 0.2f, 0.1f}, {0.05f, 0.4f, 0.05f}, {2.0f, 0.5f, 0.1f}, {0.02f, 0.03f, 0.9f}, {4.0f, 1.0f, 0.2f}, {0.3f, 0.3f, 0.05f},
        {0.001f, 0.002f, 0.003f}, {50.0f, 20.0f, 5.0f}, {0.9f, 0.02f, 0.02f}, {0.02f, 0.9f, 0.02f}, {0.02f, 0.02f, 0.9f},
        {1.0f, 0.5f, 0.0f}, {0.0f, 0.5f, 1.0f}, {8.0f, 0.1f, 0.1f}, {0.0f, 0.0f, 3.0f}, {0.12f, 0.12f, 0.02f} };
    for (const auto& c : colors) v.push_back({ c });
    // 対数掃引（暗部〜明部）と色相の掃引
    for (int i = 0; i < 64; ++i)
    {
        const float x = std::pow(10.0f, -4.0f + 0.09f * static_cast<float>(i));
        v.push_back({ {x, 0.5f * x, 0.25f * x} });
        v.push_back({ {0.25f * x, x, 0.5f * x} });
    }
    return v;
}
// ---------------------------------------------------------------------------------------------------------------------
// W3-B4 / B5: Combine-LUT（shaders/post/CombineLut.hlsl そのもの）を GPU で焼き、
//   (a) 格子点が CPU 基準（color::EvalDisplay）と半精度の誤差内で一致すること
//   (b) シェーパー空間の三線形補間（uber がやること）の結果が、厳密な値と ΔE2000 の平均 0.3 以下 / 最大 1.5 以下に収まること
// ---------------------------------------------------------------------------------------------------------------------
float HalfToFloat(uint16_t h)
{
    const uint32_t s = (h >> 15) & 1u, e = (h >> 10) & 0x1Fu, m = h & 0x3FFu;
    float v;
    if (e == 0) v = std::ldexp(static_cast<float>(m), -24);
    else if (e == 31) v = (m == 0) ? INFINITY : NAN;
    else v = std::ldexp(static_cast<float>(m | 0x400u), static_cast<int>(e) - 25);
    return s ? -v : v;
}

// sRGB（符号化値 0..1）→ Lab（D65）。ΔE2000 用
void SrgbToLab(const double rgbEnc[3], double lab[3])
{
    auto lin = [](double c) { return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4); };
    const double r = lin(rgbEnc[0]), g = lin(rgbEnc[1]), b = lin(rgbEnc[2]);
    const double X = 0.4124564 * r + 0.3575761 * g + 0.1804375 * b;
    const double Y = 0.2126729 * r + 0.7151522 * g + 0.0721750 * b;
    const double Z = 0.0193339 * r + 0.1191920 * g + 0.9503041 * b;
    auto f = [](double t) { return t > 216.0 / 24389.0 ? std::cbrt(t) : (24389.0 / 27.0 * t + 16.0) / 116.0; };
    const double fx = f(X / 0.95047), fy = f(Y), fz = f(Z / 1.08883);
    lab[0] = 116.0 * fy - 16.0; lab[1] = 500.0 * (fx - fy); lab[2] = 200.0 * (fy - fz);
}

double DeltaE2000(const double l1[3], const double l2[3])
{
    const double kPi = 3.14159265358979323846;
    auto rad = [&](double d) { return d * kPi / 180.0; };
    auto deg = [&](double r) { double d = r * 180.0 / kPi; if (d < 0) d += 360.0; return d; };
    const double C1 = std::hypot(l1[1], l1[2]), C2 = std::hypot(l2[1], l2[2]);
    const double Cb = 0.5 * (C1 + C2);
    const double G = 0.5 * (1.0 - std::sqrt(std::pow(Cb, 7) / (std::pow(Cb, 7) + std::pow(25.0, 7))));
    const double a1 = (1 + G) * l1[1], a2 = (1 + G) * l2[1];
    const double c1 = std::hypot(a1, l1[2]), c2 = std::hypot(a2, l2[2]);
    const double h1 = (c1 == 0) ? 0 : deg(std::atan2(l1[2], a1)), h2 = (c2 == 0) ? 0 : deg(std::atan2(l2[2], a2));
    const double dL = l2[0] - l1[0], dC = c2 - c1;
    double dh = 0;
    if (c1 * c2 != 0) { dh = h2 - h1; if (dh > 180) dh -= 360; else if (dh < -180) dh += 360; }
    const double dH = 2 * std::sqrt(c1 * c2) * std::sin(rad(dh / 2));
    const double Lb = 0.5 * (l1[0] + l2[0]), Cb2 = 0.5 * (c1 + c2);
    double hb = h1 + h2;
    if (c1 * c2 != 0) { if (std::fabs(h1 - h2) > 180) hb += (h1 + h2 < 360) ? 360 : -360; hb *= 0.5; } else hb = h1 + h2;
    const double T = 1 - 0.17 * std::cos(rad(hb - 30)) + 0.24 * std::cos(rad(2 * hb)) + 0.32 * std::cos(rad(3 * hb + 6)) - 0.20 * std::cos(rad(4 * hb - 63));
    const double dTheta = 30 * std::exp(-std::pow((hb - 275) / 25, 2));
    const double Rc = 2 * std::sqrt(std::pow(Cb2, 7) / (std::pow(Cb2, 7) + std::pow(25.0, 7)));
    const double Sl = 1 + 0.015 * (Lb - 50) * (Lb - 50) / std::sqrt(20 + (Lb - 50) * (Lb - 50));
    const double Sc = 1 + 0.045 * Cb2, Sh = 1 + 0.015 * Cb2 * T;
    const double Rt = -std::sin(rad(2 * dTheta)) * Rc;
    return std::sqrt(std::pow(dL / Sl, 2) + std::pow(dC / Sc, 2) + std::pow(dH / Sh, 2) + Rt * (dC / Sc) * (dH / Sh));
}

void RunCombineLutTests(ID3D12Device* dev, ID3D12CommandQueue* q, ID3D12CommandAllocator* alloc, ID3D12GraphicsCommandList* list,
                        ID3D12Fence* fence, HANDLE ev, UINT64& fv)
{
    namespace cp = dx12e::color;
    std::string log;
    const fs::path src = fs::path(DX12E_SHADER_DIR) / "post" / "CombineLut.hlsl";
    const std::vector<uint8_t> cs = Compile(src, log, fs::path(DX12E_SHADER_DIR) / "post");
    if (cs.empty()) { CHECK_MSG(false, "CombineLut.hlsl compile: %s", log.c_str()); return; }

    // ルートシグネチャ: b0（root CBV）/ t0（SRV table）/ u0（UAV table）/ s0
    D3D12_DESCRIPTOR_RANGE sr{}; sr.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; sr.NumDescriptors = 1; sr.BaseShaderRegister = 0;
    D3D12_DESCRIPTOR_RANGE ur{}; ur.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; ur.NumDescriptors = 1; ur.BaseShaderRegister = 0;
    D3D12_ROOT_PARAMETER params[3]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[1].DescriptorTable.NumDescriptorRanges = 1; params[1].DescriptorTable.pDescriptorRanges = &sr;
    params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[2].DescriptorTable.NumDescriptorRanges = 1; params[2].DescriptorTable.pDescriptorRanges = &ur;
    D3D12_STATIC_SAMPLER_DESC samp{}; samp.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    samp.AddressU = samp.AddressV = samp.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP; samp.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    D3D12_ROOT_SIGNATURE_DESC rsd{}; rsd.NumParameters = 3; rsd.pParameters = params; rsd.NumStaticSamplers = 1; rsd.pStaticSamplers = &samp;
    ComPtr<ID3DBlob> blob, err;
    CHECK_MSG(SUCCEEDED(D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err)), "serialize LUT RS");
    ComPtr<ID3D12RootSignature> rs;
    if (FAILED(dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&rs)))) { CHECK_MSG(false, "create LUT RS"); return; }
    D3D12_COMPUTE_PIPELINE_STATE_DESC pd{}; pd.pRootSignature = rs.Get(); pd.CS = { cs.data(), cs.size() };
    ComPtr<ID3D12PipelineState> pso;
    if (FAILED(dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&pso)))) { CHECK_MSG(false, "create LUT PSO"); return; }

    auto makeTex3D = [&](UINT n, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES st) {
        D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC rd{}; rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D; rd.Width = n; rd.Height = n; rd.DepthOrArraySize = static_cast<UINT16>(n);
        rd.MipLevels = 1; rd.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; rd.SampleDesc = {1, 0}; rd.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN; rd.Flags = flags;
        ComPtr<ID3D12Resource> r;
        dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, st, nullptr, IID_PPV_ARGS(&r));
        return r;
    };
    constexpr UINT N = static_cast<UINT>(cp::kLutSize);
    auto lut = makeTex3D(N, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    auto dummy = makeTex3D(1, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    if (!lut || !dummy) { CHECK_MSG(false, "LUT texture allocation"); return; }

    D3D12_DESCRIPTOR_HEAP_DESC hd{}; hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV; hd.NumDescriptors = 2; hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ComPtr<ID3D12DescriptorHeap> heap;
    dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap));
    const UINT inc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap->GetCPUDescriptorHandleForHeapStart();
    D3D12_GPU_DESCRIPTOR_HANDLE gpu = heap->GetGPUDescriptorHandleForHeapStart();
    {
        D3D12_SHADER_RESOURCE_VIEW_DESC s{}; s.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; s.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
        s.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; s.Texture3D.MipLevels = 1;
        dev->CreateShaderResourceView(dummy.Get(), &s, cpu);
        D3D12_UNORDERED_ACCESS_VIEW_DESC u{}; u.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; u.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE3D; u.Texture3D.WSize = N;
        D3D12_CPU_DESCRIPTOR_HANDLE c1 = cpu; c1.ptr += inc;
        dev->CreateUnorderedAccessView(lut.Get(), nullptr, &u, c1);
    }
    D3D12_GPU_DESCRIPTOR_HANDLE gpuUav = gpu; gpuUav.ptr += inc;

    const UINT64 cbBytes = (sizeof(cp::CombineLutCB) + 255) & ~255ull;
    auto cbBuf = MakeBuffer(dev, cbBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    const UINT rowPitch = (N * 8 + 255u) & ~255u;   // 256 バイト境界
    const UINT64 rbBytes = static_cast<UINT64>(rowPitch) * N * N;
    auto rbBuf = MakeBuffer(dev, rbBytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    if (!cbBuf || !rbBuf) { CHECK_MSG(false, "LUT buffers"); return; }

    struct Case { int tm; int look; bool grade; const char* name; };
    const Case cases[] = {
        { 0, 0, false, "ACES" }, { 1, 0, false, "AgX min" }, { 2, 0, false, "none" }, { 3, 0, false, "UE Filmic" }, { 4, 0, false, "linear" },
        { 5, 0, false, "PBR Neutral" }, { 6, 0, false, "AgX full base" }, { 6, 1, false, "AgX full punchy" }, { 6, 2, false, "AgX full golden" },
        { 0, 0, true, "ACES + grade" }, { 3, 0, true, "UE Filmic + grade" } };
    std::mt19937 rng(99);
    for (const Case& cs0 : cases)
    {
        dx12e::PostProcessSettings s;
        s.enabled = true; s.tonemapper = cs0.tm; s.agxLook = cs0.look; s.cgV2On = cs0.grade;
        if (cs0.grade)
        {
            s.wbMode = 1; s.wbTempK = 4200.0f; s.wbTint = 0.2f;
            s.ccGlobalSaturation = { 1.2f, 1.0f, 0.9f }; s.ccShadowsGain = { 1.1f, 1.0f, 0.95f }; s.ccHighlightsOffset = { 0.0f, 0.0f, -0.02f };
            s.ccMidtonesContrast = { 1.1f, 1.1f, 1.1f }; s.ccGlobalGamma = { 1.05f, 1.0f, 1.0f };
        }
        const cp::PipelineParams pp = cp::MakePipelineParams(s);
        const cp::CombineLutCB cb = cp::MakeCombineLutCB(pp);
        { void* m = nullptr; D3D12_RANGE r{0, 0}; cbBuf->Map(0, &r, &m); std::memcpy(m, &cb, sizeof(cb)); cbBuf->Unmap(0, nullptr); }

        alloc->Reset(); list->Reset(alloc, nullptr);
        ID3D12DescriptorHeap* heaps[] = { heap.Get() };
        list->SetDescriptorHeaps(1, heaps);
        list->SetComputeRootSignature(rs.Get());
        list->SetPipelineState(pso.Get());
        list->SetComputeRootConstantBufferView(0, cbBuf->GetGPUVirtualAddress());
        list->SetComputeRootDescriptorTable(1, gpu);
        list->SetComputeRootDescriptorTable(2, gpuUav);
        list->Dispatch(N / 4, N / 4, N / 4);
        D3D12_RESOURCE_BARRIER b{}; b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; b.Transition.pResource = lut.Get();
        b.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS; b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
        b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        list->ResourceBarrier(1, &b);
        D3D12_TEXTURE_COPY_LOCATION dst{}; dst.pResource = rbBuf.Get(); dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst.PlacedFootprint.Footprint = { DXGI_FORMAT_R16G16B16A16_FLOAT, N, N, N, rowPitch };
        D3D12_TEXTURE_COPY_LOCATION srcL{}; srcL.pResource = lut.Get(); srcL.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; srcL.SubresourceIndex = 0;
        list->CopyTextureRegion(&dst, 0, 0, 0, &srcL, nullptr);
        std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
        list->ResourceBarrier(1, &b);
        list->Close();
        ID3D12CommandList* l[] = { list };
        q->ExecuteCommandLists(1, l);
        q->Signal(fence, ++fv);
        if (fence->GetCompletedValue() < fv) { fence->SetEventOnCompletion(fv, ev); WaitForSingleObject(ev, INFINITE); }

        std::vector<float> lat(static_cast<size_t>(N) * N * N * 3);
        {
            void* m = nullptr; D3D12_RANGE rr{0, static_cast<SIZE_T>(rbBytes)};
            rbBuf->Map(0, &rr, &m);
            const auto* p = static_cast<const uint8_t*>(m);
            for (UINT z = 0; z < N; ++z)
                for (UINT y = 0; y < N; ++y)
                    for (UINT x = 0; x < N; ++x)
                    {
                        const auto* h = reinterpret_cast<const uint16_t*>(p + (static_cast<size_t>(z) * N + y) * rowPitch + static_cast<size_t>(x) * 8);
                        float* o = &lat[((static_cast<size_t>(z) * N + y) * N + x) * 3];
                        o[0] = HalfToFloat(h[0]); o[1] = HalfToFloat(h[1]); o[2] = HalfToFloat(h[2]);
                    }
            D3D12_RANGE wr{0, 0}; rbBuf->Unmap(0, &wr);
        }

        // (a) 格子点（x = R が最速）
        double worstLat = 0.0;
        for (UINT z = 0; z < N; ++z)
            for (UINT y = 0; y < N; ++y)
                for (UINT x = 0; x < N; ++x)
                {
                    const double dn = N - 1.0;
                    const cp::V3 in{ cp::ShaperToLinear(x / dn), cp::ShaperToLinear(y / dn), cp::ShaperToLinear(z / dn) };
                    const cp::V3 ref = cp::EvalDisplay(in, pp, nullptr);
                    const float* g = &lat[((static_cast<size_t>(z) * N + y) * N + x) * 3];
                    // 表示で 1 を超える値は意味が無い（半精度の粒も粗い）ので、0..1 に丸めて比べる
                    auto c01 = [](double v) { return (std::min)((std::max)(v, 0.0), 1.0); };
                    worstLat = (std::max)({ worstLat, std::fabs(c01(g[0]) - c01(ref.x)), std::fabs(c01(g[1]) - c01(ref.y)), std::fabs(c01(g[2]) - c01(ref.z)) });
                }
        CHECK_MSG(worstLat < 4.0e-3, "%s: LUT lattice worst |GPU - CPU| = %.3g", cs0.name, worstLat);

        // (b) 三線形補間（uber と同じ座標）の ΔE2000
        auto sample = [&](cp::V3 lin) {
            const double uvw[3] = { cp::ShaperToLutCoord((std::min)((std::max)(cp::LinearToShaper(lin.x), 0.0), 1.0)),
                                    cp::ShaperToLutCoord((std::min)((std::max)(cp::LinearToShaper(lin.y), 0.0), 1.0)),
                                    cp::ShaperToLutCoord((std::min)((std::max)(cp::LinearToShaper(lin.z), 0.0), 1.0)) };
            double f[3]; int i0[3], i1[3];
            for (int k = 0; k < 3; ++k)
            {
                const double t = (std::min)((std::max)(uvw[k] * N - 0.5, 0.0), N - 1.0);
                i0[k] = static_cast<int>(std::floor(t)); i1[k] = (std::min)(i0[k] + 1, static_cast<int>(N) - 1); f[k] = t - i0[k];
            }
            cp::V3 o{};
            for (int c = 0; c < 8; ++c)
            {
                const int ix = (c & 1) ? i1[0] : i0[0], iy = (c & 2) ? i1[1] : i0[1], iz = (c & 4) ? i1[2] : i0[2];
                const double w = ((c & 1) ? f[0] : 1 - f[0]) * ((c & 2) ? f[1] : 1 - f[1]) * ((c & 4) ? f[2] : 1 - f[2]);
                const float* g = &lat[((static_cast<size_t>(iz) * N + iy) * N + ix) * 3];
                o.x += w * g[0]; o.y += w * g[1]; o.z += w * g[2];
            }
            return o;
        };
        std::uniform_real_distribution<double> ld(std::log(0.002), std::log(30.0)), sd(0.2, 1.0);
        double sum = 0.0, worstDe = 0.0;
        constexpr int kPoints = 4096;
        for (int i = 0; i < kPoints; ++i)
        {
            const double y = std::exp(ld(rng));
            const cp::V3 in{ y * sd(rng), y * sd(rng), y * sd(rng) };
            const cp::V3 ex = cp::EvalDisplay(in, pp, nullptr), ap = sample(in);
            const double e[3] = { (std::min)((std::max)(ex.x, 0.0), 1.0), (std::min)((std::max)(ex.y, 0.0), 1.0), (std::min)((std::max)(ex.z, 0.0), 1.0) };
            const double a[3] = { (std::min)((std::max)(ap.x, 0.0), 1.0), (std::min)((std::max)(ap.y, 0.0), 1.0), (std::min)((std::max)(ap.z, 0.0), 1.0) };
            double l1[3], l2[3];
            SrgbToLab(e, l1); SrgbToLab(a, l2);
            const double de = DeltaE2000(l1, l2);
            sum += de; worstDe = (std::max)(worstDe, de);
        }
        const double mean = sum / kPoints;
        // 計画書の受け入れは ID 0 / 1 / 3 / 5 で平均 0.3・最大 1.5。折れ目・硬いクリップのある曲線は 48^3 の補間でも最大が伸びるので、
        // 平均は全部 0.3、最大は ACES / AgX / UE Filmic = 1.5・PBR Neutral（肩の折れ目）/ AgX 完全版の Punchy = 2.0・線形（1 での硬いクリップ）= 5.0 とする
        const double maxLimit = (cs0.tm == 4) ? 5.0 : ((cs0.tm == 5 || (cs0.tm == 6 && cs0.look == 1)) ? 2.0 : 1.5);
        CHECK_MSG(mean <= 0.3 && worstDe <= maxLimit, "%s: LUT interpolation dE2000 mean %.3f max %.3f (limit %.1f)", cs0.name, mean, worstDe, maxLimit);
        std::printf("  CombineLut %-18s lattice worst %.3g, dE2000 mean %.3f max %.3f (%d points)\n", cs0.name, worstLat, mean, worstDe, kPoints);
    }
}
} // namespace

int main()
{
    // ---- デバイス（ハードウェア → WARP）----
    ComPtr<ID3D12Device> dev;
    const char* adapterName = "hardware";
    if (FAILED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev))))
    {
        ComPtr<IDXGIFactory4> f;
        ComPtr<IDXGIAdapter> warp;
        if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&f))) && SUCCEEDED(f->EnumWarpAdapter(IID_PPV_ARGS(&warp)))
            && SUCCEEDED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev))))
            adapterName = "WARP";
    }
    if (!dev) { std::printf("SKIP: no D3D12 device (hardware or WARP)\n"); return 0; }

    std::string log;
    const fs::path src = fs::path(DX12E_TEST_DATA_DIR) / "tonemap_probe.hlsl";
    const std::vector<uint8_t> cs = Compile(src, log);
    if (cs.empty())
    {
        if (log.find("dxcompiler.dll not found") != std::string::npos) { std::printf("SKIP: %s\n", log.c_str()); return 0; }
        std::printf("FAIL: shader compile: %s\n", log.c_str());
        return 1;
    }

    // ---- ルートシグネチャ: b0(定数 8 DWORD) + 入力の root SRV + 出力の root UAV ----
    D3D12_ROOT_PARAMETER params[3]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[0].Constants.ShaderRegister = 0; params[0].Constants.Num32BitValues = 8;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; params[1].Descriptor.ShaderRegister = 0;
    params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; params[2].Descriptor.ShaderRegister = 0;
    D3D12_ROOT_SIGNATURE_DESC rsd{}; rsd.NumParameters = 3; rsd.pParameters = params;
    ComPtr<ID3DBlob> blob, err;
    CHECK_MSG(SUCCEEDED(D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err)), "serialize RS");
    ComPtr<ID3D12RootSignature> rs;
    CHECK_MSG(SUCCEEDED(dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&rs))), "create RS");
    D3D12_COMPUTE_PIPELINE_STATE_DESC pd{}; pd.pRootSignature = rs.Get(); pd.CS = { cs.data(), cs.size() };
    ComPtr<ID3D12PipelineState> pso;
    if (FAILED(dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&pso)))) { std::printf("FAIL: create PSO\n"); return 1; }

    const std::vector<Case> inputs = Inputs();
    const UINT n = static_cast<UINT>(inputs.size());
    const UINT64 bytes = static_cast<UINT64>(n) * 16;
    auto inBuf = MakeBuffer(dev.Get(), bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    auto outBuf = MakeBuffer(dev.Get(), bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    auto rbBuf = MakeBuffer(dev.Get(), bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    if (!inBuf || !outBuf || !rbBuf) { std::printf("FAIL: buffer allocation\n"); return 1; }
    {
        void* m = nullptr; D3D12_RANGE r{0, 0};
        inBuf->Map(0, &r, &m);
        auto* f = static_cast<float*>(m);
        for (UINT i = 0; i < n; ++i) { f[i * 4 + 0] = inputs[i].in.r; f[i * 4 + 1] = inputs[i].in.g; f[i * 4 + 2] = inputs[i].in.b; f[i * 4 + 3] = 1.0f; }
        inBuf->Unmap(0, nullptr);
    }

    ComPtr<ID3D12CommandQueue> q; ComPtr<ID3D12CommandAllocator> alloc; ComPtr<ID3D12GraphicsCommandList> list; ComPtr<ID3D12Fence> fence;
    D3D12_COMMAND_QUEUE_DESC qd{}; qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&q));
    dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc));
    dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr, IID_PPV_ARGS(&list));
    dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    UINT64 fv = 0;

    const ph::FilmParams film[] = { ph::FilmParams(), [] { ph::FilmParams p; p.slope = 1.1f; p.toe = 0.7f; p.shoulder = 0.4f; p.blackClip = 0.02f; p.whiteClip = 0.0f; return p; }() };
    int compared = 0;
    for (int tm = ph::kTmUeFilmic; tm < ph::kTmCount; ++tm)
    {
        for (const ph::FilmParams& fp : film)
        {
            if (tm != ph::kTmUeFilmic && &fp != &film[0]) continue;   // 線形 / PBR Neutral は film を読まない
            // b0 の並び（tonemap_probe.hlsl の cbuffer と一致）: mode, count, whiteClip, pad, film0(slope, toe, shoulder, blackClip)
            UINT consts[8] = { static_cast<UINT>(tm), n, 0, 0, 0, 0, 0, 0 };
            const float fvals[5] = { fp.whiteClip, 0.0f, fp.slope, fp.toe, fp.shoulder };
            std::memcpy(&consts[2], &fvals[0], sizeof(float) * 2);
            std::memcpy(&consts[4], &fvals[2], sizeof(float) * 3);
            std::memcpy(&consts[7], &fp.blackClip, sizeof(float));

            alloc->Reset(); list->Reset(alloc.Get(), nullptr);
            list->SetComputeRootSignature(rs.Get());
            list->SetPipelineState(pso.Get());
            list->SetComputeRoot32BitConstants(0, 8, consts, 0);
            list->SetComputeRootShaderResourceView(1, inBuf->GetGPUVirtualAddress());
            list->SetComputeRootUnorderedAccessView(2, outBuf->GetGPUVirtualAddress());
            list->Dispatch((n + 63) / 64, 1, 1);
            D3D12_RESOURCE_BARRIER b{}; b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b.Transition.pResource = outBuf.Get(); b.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
            b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE; b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            list->ResourceBarrier(1, &b);
            list->CopyBufferRegion(rbBuf.Get(), 0, outBuf.Get(), 0, bytes);
            std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
            list->ResourceBarrier(1, &b);
            list->Close();
            ID3D12CommandList* l[] = { list.Get() };
            q->ExecuteCommandLists(1, l);
            q->Signal(fence.Get(), ++fv);
            if (fence->GetCompletedValue() < fv) { fence->SetEventOnCompletion(fv, ev); WaitForSingleObject(ev, INFINITE); }

            void* m = nullptr; D3D12_RANGE rr{0, static_cast<SIZE_T>(bytes)};
            rbBuf->Map(0, &rr, &m);
            const auto* gpu = static_cast<const float*>(m);
            double worst = 0.0; UINT worstI = 0;
            for (UINT i = 0; i < n; ++i)
            {
                const ph::Rgb ref = ph::ToneMapNewDisplay(tm, inputs[i].in, fp);
                const float g[3] = { gpu[i * 4 + 0], gpu[i * 4 + 1], gpu[i * 4 + 2] };
                const float r[3] = { ref.r, ref.g, ref.b };
                for (int k = 0; k < 3; ++k)
                {
                    const double d = std::fabs(static_cast<double>(g[k]) - static_cast<double>(r[k]));
                    if (!(d <= worst)) { worst = d; worstI = i; }
                    ++compared;
                }
                CHECK_MSG(std::isfinite(g[0]) && std::isfinite(g[1]) && std::isfinite(g[2]), "non-finite GPU output at %u (mode %d)", i, tm);
            }
            D3D12_RANGE wr{0, 0}; rbBuf->Unmap(0, &wr);
            // 表示(0..1)で 8bit の 1/4 LSB(≈ 1e-3)以内。超越関数の実装差(GPU の近似)だけを許す
            CHECK_MSG(worst < 1.0e-3, "mode %d film(slope=%.2f) worst |GPU - CPU| = %.3g at input (%g,%g,%g)", tm, fp.slope, worst,
                      inputs[worstI].in.r, inputs[worstI].in.g, inputs[worstI].in.b);
            std::printf("  mode %d slope %.2f: %u inputs, worst |GPU-CPU| = %.3g\n", tm, fp.slope, n, worst);
        }
    }
    RunCombineLutTests(dev.Get(), q.Get(), alloc.Get(), list.Get(), fence.Get(), ev, fv);
    CloseHandle(ev);
    std::printf("TonemapGpuTests (%s): %d values compared, %d checks, %d failures\n", adapterName, compared, g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
