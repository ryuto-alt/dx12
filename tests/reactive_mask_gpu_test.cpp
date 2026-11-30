// リアクティブマスクの GPU 試験（W2-BD-B2）。窓なしの D3D12 デバイスで、本番と同じ ReactiveCopy_CS / ReactiveMask_PS を走らせ、
//   (1) 粒子 0 個（pre == post）のフレームでマスクが全面 0
//   (2) 加算の粒子 1 つ（正方形）で、マスクの被覆が粒子の面積の ±20%
//   (3) フォグの濃いシーン（全面が明るい。LS-E 相当）で、粒子が無い領域のマスクが 0（BeforeParticles の位置が正しいことの確認）
//   (4) 歪みを描いた画素が reactiveMax になる
//   を確かめる。「粒子 0 個のフレームで Reactive のスコープが記録されない」は ReactiveMaskFeature::Active の条件（Wanted: 粒子 0 個で false）で
//   作っている（GPU の記録そのものを数える試験は、エンジンを起動する UI 試験の領分）。
//   GPU が無い / .cso が無い環境（CI）では「SKIP」を出して 0 で終わる。
//   環境変数: DX12E_TEST_D3D_DEBUG=1 でデバッグレイヤ。
#include "renderer/TaaSettings.h"
#include "renderer/TaauMath.h"

#include <Windows.h>
#include <directx/d3d12.h>
#include <directx/d3d12sdklayers.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <DirectXPackedVector.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace dx12e;
using Microsoft::WRL::ComPtr;

namespace { int g_failures = 0, g_checks = 0; }
#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_failures; } \
    } while (0)

namespace
{
constexpr u32 W = 128, H = 128;

bool EnvSet(const char* name)
{
    char* buf = nullptr; size_t len = 0;
    const bool set = (_dupenv_s(&buf, &len, name) == 0 && buf != nullptr);
    std::free(buf);
    return set;
}

std::vector<char> ReadFile(const std::wstring& p)
{
    std::ifstream f(p, std::ios::binary);
    if (!f) return {};
    return std::vector<char>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

struct Gpu
{
    ComPtr<ID3D12Device> dev;
    ComPtr<ID3D12CommandQueue> q;
    ComPtr<ID3D12CommandAllocator> alloc;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence;
    HANDLE ev = nullptr;
    UINT64 fv = 0;

    bool Init()
    {
        if (EnvSet("DX12E_TEST_D3D_DEBUG"))
        {
            ComPtr<ID3D12Debug> dbg;
            if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&dbg)))) dbg->EnableDebugLayer();
        }
        ComPtr<IDXGIFactory6> fac;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&fac)))) return false;
        for (UINT i = 0;; ++i)
        {
            ComPtr<IDXGIAdapter1> ad;
            if (FAILED(fac->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&ad)))) break;
            DXGI_ADAPTER_DESC1 d{};
            ad->GetDesc1(&d);
            if (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
            if (FAILED(D3D12CreateDevice(ad.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&dev)))) continue;
            break;
        }
        if (!dev) return false;
        D3D12_COMMAND_QUEUE_DESC qd{};
        qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        if (FAILED(dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&q)))) return false;
        if (FAILED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc)))) return false;
        if (FAILED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr, IID_PPV_ARGS(&list)))) return false;
        list->Close();
        if (FAILED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) return false;
        ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        return true;
    }
    void Wait()
    {
        ++fv;
        q->Signal(fence.Get(), fv);
        if (fence->GetCompletedValue() < fv) { fence->SetEventOnCompletion(fv, ev); WaitForSingleObject(ev, INFINITE); }
    }
    ID3D12GraphicsCommandList* Begin() { alloc->Reset(); list->Reset(alloc.Get(), nullptr); return list.Get(); }
    void Submit()
    {
        list->Close();
        ID3D12CommandList* l[] = {list.Get()};
        q->ExecuteCommandLists(1, l);
        Wait();
    }
};

ComPtr<ID3D12Resource> MakeBuf(Gpu& g, u64 bytes, D3D12_HEAP_TYPE type)
{
    D3D12_HEAP_PROPERTIES hp{}; hp.Type = type;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; rd.Width = std::max<u64>(bytes, 16); rd.Height = 1; rd.DepthOrArraySize = 1;
    rd.MipLevels = 1; rd.SampleDesc = {1, 0}; rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    const D3D12_RESOURCE_STATES st = type == D3D12_HEAP_TYPE_UPLOAD ? D3D12_RESOURCE_STATE_GENERIC_READ : D3D12_RESOURCE_STATE_COPY_DEST;
    ComPtr<ID3D12Resource> r;
    g.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, st, nullptr, IID_PPV_ARGS(&r));
    return r;
}

ComPtr<ID3D12Resource> MakeTex(Gpu& g, DXGI_FORMAT fmt, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES st, const D3D12_CLEAR_VALUE* cv = nullptr)
{
    D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = W; d.Height = H; d.DepthOrArraySize = 1; d.MipLevels = 1;
    d.Format = fmt; d.SampleDesc = {1, 0}; d.Flags = flags;
    ComPtr<ID3D12Resource> r;
    g.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, st, cv, IID_PPV_ARGS(&r));
    return r;
}

void Barrier(ID3D12GraphicsCommandList* c, ID3D12Resource* r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b)
{
    D3D12_RESOURCE_BARRIER br{};
    br.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    br.Transition.pResource = r; br.Transition.StateBefore = a; br.Transition.StateAfter = b;
    br.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    c->ResourceBarrier(1, &br);
}

// 画素の並び（W x H の float4 / float2）を DEFAULT のテクスチャへ上げる。bytesPerPixel は 8（RGBA16F）か 4（RG16F）。
void Upload(Gpu& g, ID3D12Resource* tex, const std::vector<u8>& pixels, u32 bpp)
{
    D3D12_RESOURCE_DESC td = tex->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
    UINT rows = 0; UINT64 rowSize = 0, total = 0;
    g.dev->GetCopyableFootprints(&td, 0, 1, 0, &fp, &rows, &rowSize, &total);
    ComPtr<ID3D12Resource> up = MakeBuf(g, total, D3D12_HEAP_TYPE_UPLOAD);
    u8* p = nullptr; const D3D12_RANGE none{0, 0};
    up->Map(0, &none, reinterpret_cast<void**>(&p));
    for (u32 y = 0; y < H; ++y) std::memcpy(p + u64(y) * fp.Footprint.RowPitch, &pixels[u64(y) * W * bpp], W * bpp);
    up->Unmap(0, nullptr);
    auto* c = g.Begin();
    D3D12_TEXTURE_COPY_LOCATION dst{}, src{};
    dst.pResource = tex; dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    src.pResource = up.Get(); src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; src.PlacedFootprint = fp;
    c->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    Barrier(c, tex, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    g.Submit();
}

struct Scene
{
    std::vector<float> rgb;   // W*H*3
    std::vector<float> dist;  // W*H（歪みのある画素 = 1）
    Scene() : rgb(W * H * 3, 0.0f), dist(W * H, 0.0f) {}
    void Fill(float r, float gg, float b) { for (u32 i = 0; i < W * H; ++i) { rgb[i * 3] = r; rgb[i * 3 + 1] = gg; rgb[i * 3 + 2] = b; } }
    void AddSquare(u32 x0, u32 y0, u32 n, float v)
    {
        for (u32 y = y0; y < y0 + n; ++y) for (u32 x = x0; x < x0 + n; ++x)
            for (int c = 0; c < 3; ++c) rgb[(y * W + x) * 3 + c] += v;
    }
    void Distort(u32 x0, u32 y0, u32 n) { for (u32 y = y0; y < y0 + n; ++y) for (u32 x = x0; x < x0 + n; ++x) dist[y * W + x] = 1.0f; }
    std::vector<u8> Rgba16() const
    {
        std::vector<u8> o(W * H * 8);
        auto* h = reinterpret_cast<u16*>(o.data());
        for (u32 i = 0; i < W * H; ++i)
        {
            h[i * 4 + 0] = DirectX::PackedVector::XMConvertFloatToHalf(rgb[i * 3]);
            h[i * 4 + 1] = DirectX::PackedVector::XMConvertFloatToHalf(rgb[i * 3 + 1]);
            h[i * 4 + 2] = DirectX::PackedVector::XMConvertFloatToHalf(rgb[i * 3 + 2]);
            h[i * 4 + 3] = DirectX::PackedVector::XMConvertFloatToHalf(1.0f);
        }
        return o;
    }
    std::vector<u8> Rg16() const
    {
        std::vector<u8> o(W * H * 4);
        auto* h = reinterpret_cast<u16*>(o.data());
        for (u32 i = 0; i < W * H; ++i) { h[i * 2] = DirectX::PackedVector::XMConvertFloatToHalf(dist[i]); h[i * 2 + 1] = 0; }
        return o;
    }
};

struct Pipelines
{
    ComPtr<ID3D12RootSignature> copyRS, maskRS;
    ComPtr<ID3D12PipelineState> copyPso, maskPso;
};

bool MakePipelines(Gpu& g, const std::wstring& dir, Pipelines& p)
{
    auto cs = ReadFile(dir + L"ReactiveCopy_CS.cso");
    auto ps = ReadFile(dir + L"ReactiveMask_PS.cso");
    auto vs = ReadFile(dir + L"PostProcess_VS.cso");
    if (cs.empty() || ps.empty() || vs.empty()) return false;
    auto serialize = [&](const D3D12_ROOT_SIGNATURE_DESC& d, ComPtr<ID3D12RootSignature>& out)
    {
        ComPtr<ID3DBlob> blob, err;
        if (FAILED(D3D12SerializeRootSignature(&d, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err))) return false;
        return SUCCEEDED(g.dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&out)));
    };
    {   // ReactiveMaskFeature.cpp と同じ形
        D3D12_DESCRIPTOR_RANGE r[2]{};
        r[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r[0].NumDescriptors = 1;
        r[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; r[1].NumDescriptors = 1;
        D3D12_ROOT_PARAMETER pr[3]{};
        for (int i = 0; i < 2; ++i) { pr[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; pr[i].DescriptorTable.NumDescriptorRanges = 1; pr[i].DescriptorTable.pDescriptorRanges = &r[i]; }
        pr[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS; pr[2].Constants.Num32BitValues = 4;
        D3D12_ROOT_SIGNATURE_DESC d{}; d.NumParameters = 3; d.pParameters = pr;
        if (!serialize(d, p.copyRS)) return false;
        D3D12_COMPUTE_PIPELINE_STATE_DESC pd{}; pd.pRootSignature = p.copyRS.Get(); pd.CS = { cs.data(), cs.size() };
        if (FAILED(g.dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&p.copyPso)))) return false;
    }
    {
        D3D12_DESCRIPTOR_RANGE r[3]{};
        D3D12_ROOT_PARAMETER pr[4]{};
        for (u32 i = 0; i < 3; ++i)
        {
            r[i].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r[i].NumDescriptors = 1; r[i].BaseShaderRegister = i;
            pr[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; pr[i].DescriptorTable.NumDescriptorRanges = 1; pr[i].DescriptorTable.pDescriptorRanges = &r[i];
            pr[i].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        }
        pr[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS; pr[3].Constants.Num32BitValues = 8; pr[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        D3D12_ROOT_SIGNATURE_DESC d{}; d.NumParameters = 4; d.pParameters = pr;
        if (!serialize(d, p.maskRS)) return false;
        D3D12_GRAPHICS_PIPELINE_STATE_DESC gd{};
        gd.pRootSignature = p.maskRS.Get();
        gd.VS = { vs.data(), vs.size() }; gd.PS = { ps.data(), ps.size() };
        gd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID; gd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE; gd.RasterizerState.DepthClipEnable = TRUE;
        gd.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        gd.SampleMask = UINT_MAX; gd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        gd.NumRenderTargets = 1; gd.RTVFormats[0] = DXGI_FORMAT_R8_UNORM; gd.SampleDesc = {1, 0};
        if (FAILED(g.dev->CreateGraphicsPipelineState(&gd, IID_PPV_ARGS(&p.maskPso)))) return false;
    }
    return true;
}

// pre の絵と post の絵から、本番と同じ手順でマスク（R8）を作って読み戻す。
std::vector<u8> RunMask(Gpu& g, const Pipelines& p, const Scene& pre, const Scene& post, const TaaV2& v, bool useDistort)
{
    const D3D12_RESOURCE_STATES kRead = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    auto preScene = MakeTex(g, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
    auto postTex  = MakeTex(g, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
    auto distTex  = MakeTex(g, DXGI_FORMAT_R16G16_FLOAT, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
    auto preTex   = MakeTex(g, DXGI_FORMAT_R11G11B10_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
    D3D12_CLEAR_VALUE cv{}; cv.Format = DXGI_FORMAT_R8_UNORM;
    auto mask = MakeTex(g, DXGI_FORMAT_R8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_COMMON, &cv);
    if (!preScene || !postTex || !distTex || !preTex || !mask) return {};
    Upload(g, preScene.Get(), pre.Rgba16(), 8);
    Upload(g, postTex.Get(), post.Rgba16(), 8);
    Upload(g, distTex.Get(), post.Rg16(), 4);

    D3D12_DESCRIPTOR_HEAP_DESC hd{}; hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV; hd.NumDescriptors = 8; hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ComPtr<ID3D12DescriptorHeap> heap;
    D3D12_DESCRIPTOR_HEAP_DESC rd{}; rd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV; rd.NumDescriptors = 1;
    ComPtr<ID3D12DescriptorHeap> rtvHeap;
    g.dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap));
    g.dev->CreateDescriptorHeap(&rd, IID_PPV_ARGS(&rtvHeap));
    const UINT inc = g.dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    auto cpu = [&](u32 i) { auto h = heap->GetCPUDescriptorHandleForHeapStart(); h.ptr += SIZE_T(inc) * i; return h; };
    auto gpu = [&](u32 i) { auto h = heap->GetGPUDescriptorHandleForHeapStart(); h.ptr += UINT64(inc) * i; return h; };
    D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
    sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D; sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; sv.Texture2D.MipLevels = 1;
    sv.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; g.dev->CreateShaderResourceView(preScene.Get(), &sv, cpu(0));
    D3D12_UNORDERED_ACCESS_VIEW_DESC uv{}; uv.Format = DXGI_FORMAT_R11G11B10_FLOAT; uv.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    g.dev->CreateUnorderedAccessView(preTex.Get(), nullptr, &uv, cpu(1));
    sv.Format = DXGI_FORMAT_R11G11B10_FLOAT; g.dev->CreateShaderResourceView(preTex.Get(), &sv, cpu(2));
    sv.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; g.dev->CreateShaderResourceView(postTex.Get(), &sv, cpu(3));
    sv.Format = DXGI_FORMAT_R16G16_FLOAT; g.dev->CreateShaderResourceView(distTex.Get(), &sv, cpu(4));
    D3D12_RENDER_TARGET_VIEW_DESC rv{}; rv.Format = DXGI_FORMAT_R8_UNORM; rv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    auto rtv = rtvHeap->GetCPUDescriptorHandleForHeapStart();
    g.dev->CreateRenderTargetView(mask.Get(), &rv, rtv);

    // 読み戻し
    D3D12_RESOURCE_DESC md = mask->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{}; UINT rows = 0; UINT64 rowSize = 0, total = 0;
    g.dev->GetCopyableFootprints(&md, 0, 1, 0, &fp, &rows, &rowSize, &total);
    D3D12_HEAP_PROPERTIES rhp{}; rhp.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC bd{}; bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; bd.Width = total; bd.Height = 1; bd.DepthOrArraySize = 1; bd.MipLevels = 1;
    bd.SampleDesc = {1, 0}; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ComPtr<ID3D12Resource> rb;
    g.dev->CreateCommittedResource(&rhp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&rb));

    auto* c = g.Begin();
    ID3D12DescriptorHeap* heaps[] = { heap.Get() };
    c->SetDescriptorHeaps(1, heaps);
    // BeforeParticles: pre のコピー
    Barrier(c, preTex.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    c->SetComputeRootSignature(p.copyRS.Get());
    c->SetPipelineState(p.copyPso.Get());
    c->SetComputeRootDescriptorTable(0, gpu(0));
    c->SetComputeRootDescriptorTable(1, gpu(1));
    const u32 sz[4] = { W, H, 0, 0 };
    c->SetComputeRoot32BitConstants(2, 4, sz, 0);
    c->Dispatch((W + 7) / 8, (H + 7) / 8, 1);
    Barrier(c, preTex.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kRead);
    // AfterTranslucent: マスク
    Barrier(c, mask.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_RENDER_TARGET);
    c->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    D3D12_VIEWPORT vp{0, 0, float(W), float(H), 0, 1}; D3D12_RECT sc{0, 0, LONG(W), LONG(H)};
    c->RSSetViewports(1, &vp); c->RSSetScissorRects(1, &sc);
    c->SetGraphicsRootSignature(p.maskRS.Get());
    c->SetPipelineState(p.maskPso.Get());
    c->SetGraphicsRootDescriptorTable(0, gpu(3));
    c->SetGraphicsRootDescriptorTable(1, gpu(2));
    c->SetGraphicsRootDescriptorTable(2, useDistort ? gpu(4) : gpu(2));
    const float cb[8] = { v.reactiveScale, v.reactiveThreshold, v.reactiveMax, upscale::kReactiveDenomMin, useDistort ? 1.0f : 0.0f, 0, 0, 0 };
    c->SetGraphicsRoot32BitConstants(3, 8, cb, 0);
    c->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->DrawInstanced(3, 1, 0, 0);
    Barrier(c, mask.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
    D3D12_TEXTURE_COPY_LOCATION dst{}, src{};
    dst.pResource = rb.Get(); dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; dst.PlacedFootprint = fp;
    src.pResource = mask.Get(); src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    c->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    g.Submit();

    std::vector<u8> out(W * H);
    u8* mp = nullptr; D3D12_RANGE rr{0, size_t(total)};
    rb->Map(0, &rr, reinterpret_cast<void**>(&mp));
    for (u32 y = 0; y < H; ++y) std::memcpy(&out[y * W], mp + u64(y) * fp.Footprint.RowPitch, W);
    rb->Unmap(0, nullptr);
    return out;
}

u32 CountAbove(const std::vector<u8>& m, u8 th, u32 x0, u32 y0, u32 x1, u32 y1)
{
    u32 n = 0;
    for (u32 y = y0; y < y1; ++y) for (u32 x = x0; x < x1; ++x) if (m[y * W + x] > th) ++n;
    return n;
}
} // namespace

int main()
{
    Gpu g;
    if (!g.Init()) { std::printf("SKIP reactive_mask_gpu_test: GPU が無い\n"); return 0; }
    const std::wstring dir = std::wstring(L"" DX12E_SHADER_DIR);
    Pipelines p;
    if (!MakePipelines(g, dir, p)) { std::printf("SKIP reactive_mask_gpu_test: .cso が無い / パイプラインを作れない（Shaders ターゲットを先にビルド）\n"); return 0; }
    const TaaV2 v{};

    // (1) 粒子 0 個: pre == post（被写体は壁と床の明るさのばらつきだけ）→ 全面 0
    {
        Scene a; a.Fill(0.2f, 0.25f, 0.3f);
        for (u32 x = 0; x < W; ++x) for (u32 y = 0; y < H; ++y) a.rgb[(y * W + x) * 3] += 0.001f * x;
        auto m = RunMask(g, p, a, a, v, false);
        CHECK(m.size() == W * H);
        CHECK(!m.empty() && CountAbove(m, 0, 0, 0, W, H) == 0);
    }
    // (2) 加算の粒子 1 つ（40x40）: 被覆が面積の ±20%
    {
        Scene pre; pre.Fill(0.1f, 0.1f, 0.1f);
        Scene post = pre; post.AddSquare(40, 40, 40, 2.0f);
        auto m = RunMask(g, p, pre, post, v, false);
        const u32 cover = m.empty() ? 0 : CountAbove(m, 0, 0, 0, W, H);
        const float area = 40.0f * 40.0f;
        CHECK(cover >= area * 0.8f && cover <= area * 1.2f);
        // 外側は 0
        CHECK(!m.empty() && CountAbove(m, 0, 0, 0, W, 38) == 0);
        // 粒子の中央は reactiveMax（0.9）に収まる
        CHECK(!m.empty() && std::abs(int(m[60 * W + 60]) - int(v.reactiveMax * 255.0f + 0.5f)) <= 2);
    }
    // (3) フォグの濃い（全面が明るい）シーン: 粒子が無い領域は 0。フォグは「粒子の前」に合成済みなので pre / post の両方に入っている。
    {
        Scene pre; pre.Fill(0.7f, 0.72f, 0.75f);   // 濃いフォグ
        Scene post = pre; post.AddSquare(20, 20, 30, 0.5f);
        auto m = RunMask(g, p, pre, post, v, false);
        CHECK(!m.empty() && CountAbove(m, 0, 60, 0, W, H) == 0);   // 粒子の右下の広い領域は 0
        CHECK(!m.empty() && CountAbove(m, 0, 20, 20, 50, 50) > 0);
    }
    // (4) 歪みの画素は reactiveMax（差分が無くても）
    {
        Scene a; a.Fill(0.3f, 0.3f, 0.3f);
        Scene post = a; post.Distort(10, 10, 20);
        auto m = RunMask(g, p, a, post, v, true);
        const int mx = int(v.reactiveMax * 255.0f + 0.5f);
        CHECK(!m.empty() && std::abs(int(m[20 * W + 20]) - mx) <= 2);
        CHECK(!m.empty() && m[80 * W + 80] == 0);
    }

    std::printf("reactive_mask_gpu_test: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
