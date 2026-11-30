// 床グリッド（W2-A5）の GPU テスト。窓なしの D3D12 デバイスで EditorGridDraw を直接呼ぶ（Application は作らない）。
//   使い方: EditorGridGpuTests <ゴールデンのフォルダ> [--update-golden]
//   ゴールデン: 固定カメラ 3 視点（俯瞰・斜め 30°・地平線すれすれの 5°）で、暗い灰色の RT へグリッドだけを描いた 256x144。
//     平均差 0.25/255 以下、8x8 ブロックの平均差 6/255 以下で一致（実測はビット一致。GPU 間の導関数の差だけを許す）。
//   そのほか: (a) 地平線すれすれで 32 フレームのサブピクセルのジッタ（固定シード）を掛けても、遠方の画素の時間方向の標準偏差が 0.02 以下
//            (b) 深度の遮蔽: 左半分を最前面の深度にすると左半分に線が出ない（native と DLSS の Q = 0.67 の内部解像度の両方）
//            (c) 深度へ書かない（DSV を束ねない）・描かない設定（opacity 0）で何も変わらない
//   GPU が無い / .cso が無い環境では「SKIP」を出して 0 で終わる。
//   環境変数: DX12E_TEST_D3D_DEBUG=1 でデバッグレイヤ。警告 / エラーが 1 件でもあれば失敗。
#include "editor/viewport/EditorGridDraw.h"
#include "editor/viewport/GridMath.h"

#include <Windows.h>
#include <directx/d3d12.h>
#include <directx/d3d12sdklayers.h>
#include <dxgi1_6.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <random>
#include <string>
#include <vector>

#pragma comment(lib, "windowscodecs.lib")

using namespace dx12e::editorgrid;
using namespace DirectX;
using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

namespace { int g_failures = 0, g_checks = 0; }
#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) {                                                       \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            ++g_failures;                                                    \
        }                                                                    \
    } while (0)

namespace
{
constexpr UINT kW = 256, kH = 144;

bool EnvSet(const char* name)
{
    char* buf = nullptr; size_t len = 0;
    const bool set = (_dupenv_s(&buf, &len, name) == 0 && buf != nullptr);
    std::free(buf);
    return set;
}

struct Image { int w = 0, h = 0; std::vector<std::uint8_t> bgra; };

bool ReadPng(const fs::path& path, Image& out)
{
    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) return false;
    ComPtr<IWICBitmapDecoder> dec;
    if (FAILED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec))) return false;
    ComPtr<IWICBitmapFrameDecode> fr;
    if (FAILED(dec->GetFrame(0, &fr))) return false;
    ComPtr<IWICFormatConverter> conv;
    if (FAILED(wic->CreateFormatConverter(&conv))) return false;
    if (FAILED(conv->Initialize(fr.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) return false;
    UINT w = 0, h = 0;
    conv->GetSize(&w, &h);
    out.w = static_cast<int>(w); out.h = static_cast<int>(h);
    out.bgra.resize(static_cast<size_t>(w) * h * 4);
    return SUCCEEDED(conv->CopyPixels(nullptr, w * 4, static_cast<UINT>(out.bgra.size()), out.bgra.data()));
}

bool WritePng(const fs::path& path, const Image& im)
{
    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) return false;
    ComPtr<IWICStream> stream;
    if (FAILED(wic->CreateStream(&stream)) || FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE))) return false;
    ComPtr<IWICBitmapEncoder> enc;
    if (FAILED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) || FAILED(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache))) return false;
    ComPtr<IWICBitmapFrameEncode> fr;
    ComPtr<IPropertyBag2> props;
    if (FAILED(enc->CreateNewFrame(&fr, &props))) return false;
    if (FAILED(fr->Initialize(props.Get()))) return false;
    if (FAILED(fr->SetSize(static_cast<UINT>(im.w), static_cast<UINT>(im.h)))) return false;
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    if (FAILED(fr->SetPixelFormat(&fmt))) return false;
    if (FAILED(fr->WritePixels(static_cast<UINT>(im.h), static_cast<UINT>(im.w * 4), static_cast<UINT>(im.bgra.size()), const_cast<BYTE*>(im.bgra.data())))) return false;
    return SUCCEEDED(fr->Commit()) && SUCCEEDED(enc->Commit());
}

void Compare(const Image& a, const Image& b, double& mean, double& maxBlock)
{
    mean = 0; maxBlock = 0;
    if (a.w != b.w || a.h != b.h) { mean = maxBlock = 1e9; return; }
    double sum = 0;
    for (size_t i = 0; i < a.bgra.size(); i += 4)
        sum += (std::abs(a.bgra[i] - b.bgra[i]) + std::abs(a.bgra[i + 1] - b.bgra[i + 1]) + std::abs(a.bgra[i + 2] - b.bgra[i + 2])) / 3.0;
    mean = sum / (static_cast<double>(a.bgra.size()) / 4.0);
    for (int by = 0; by + 8 <= a.h; by += 8)
        for (int bx = 0; bx + 8 <= a.w; bx += 8)
        {
            double s = 0;
            for (int y = 0; y < 8; ++y)
                for (int x = 0; x < 8; ++x)
                {
                    const size_t i = (static_cast<size_t>(by + y) * a.w + (bx + x)) * 4;
                    s += (std::abs(a.bgra[i] - b.bgra[i]) + std::abs(a.bgra[i + 1] - b.bgra[i + 1]) + std::abs(a.bgra[i + 2] - b.bgra[i + 2])) / 3.0;
                }
            maxBlock = (std::max)(maxBlock, s / 64.0);
        }
}

struct Gpu
{
    ComPtr<ID3D12Device> dev;
    ComPtr<ID3D12CommandQueue> q;
    ComPtr<ID3D12CommandAllocator> alloc;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence;
    ComPtr<ID3D12InfoQueue> info;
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
        if (EnvSet("DX12E_TEST_D3D_DEBUG"))
        {
            dev.As(&info);
            if (info)   // 色を変えて何度も塗るので、クリア値の最適化の警告は対象外にする
            {
                D3D12_MESSAGE_ID deny[] = {D3D12_MESSAGE_ID_CLEARRENDERTARGETVIEW_MISMATCHINGCLEARVALUE};
                D3D12_INFO_QUEUE_FILTER f{};
                f.DenyList.NumIDs = 1; f.DenyList.pIDList = deny;
                info->AddRetrievalFilterEntries(&f);
                info->AddStorageFilterEntries(&f);
            }
        }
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
    UINT64 BadMessages()
    {
        if (!info) return 0;
        const UINT64 n = info->GetNumStoredMessages();
        UINT64 bad = 0;
        for (UINT64 i = 0; i < n; ++i)
        {
            SIZE_T sz = 0;
            info->GetMessage(i, nullptr, &sz);
            std::vector<char> buf(sz);
            auto* m = reinterpret_cast<D3D12_MESSAGE*>(buf.data());
            if (SUCCEEDED(info->GetMessage(i, m, &sz)) && m->Severity <= D3D12_MESSAGE_SEVERITY_WARNING)
            {
                std::printf("D3D12: %s\n", m->pDescription);
                ++bad;
            }
        }
        return bad;
    }
};

D3D12_RESOURCE_BARRIER Trans(ID3D12Resource* r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b)
{
    D3D12_RESOURCE_BARRIER x{};
    x.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    x.Transition.pResource = r; x.Transition.StateBefore = a; x.Transition.StateAfter = b;
    x.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    return x;
}

struct Rig
{
    Gpu& g;
    ComPtr<ID3D12Resource> rt, readback;
    ComPtr<ID3D12DescriptorHeap> rtvHeap, srvHeap, depthRtvHeap;
    EditorGridDraw draw;
    UINT64 rbBytes = 0;
    UINT rowPitch = 0;
    explicit Rig(Gpu& gg) : g(gg) {}

    ComPtr<ID3D12Resource> MakeTex(UINT w, UINT h, DXGI_FORMAT fmt)
    {
        D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = w; d.Height = h; d.DepthOrArraySize = 1; d.MipLevels = 1;
        d.Format = fmt; d.SampleDesc = {1, 0}; d.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        ComPtr<ID3D12Resource> r;   // 最適化クリア値は付けない（色を変えて何度も塗るので、一致の警告が出ないように）
        if (FAILED(g.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, IID_PPV_ARGS(&r)))) return nullptr;
        return r;
    }

    bool Init(const std::wstring& shaderDir)
    {
        rt = MakeTex(kW, kH, DXGI_FORMAT_R8G8B8A8_UNORM);
        if (!rt) return false;
        D3D12_DESCRIPTOR_HEAP_DESC hd{};
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV; hd.NumDescriptors = 2;
        if (FAILED(g.dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&rtvHeap)))) return false;
        g.dev->CreateRenderTargetView(rt.Get(), nullptr, rtvHeap->GetCPUDescriptorHandleForHeapStart());
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV; hd.NumDescriptors = 1; hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        if (FAILED(g.dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&srvHeap)))) return false;
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{}; UINT rows = 0; UINT64 rowBytes = 0;
        D3D12_RESOURCE_DESC rd = rt->GetDesc();
        g.dev->GetCopyableFootprints(&rd, 0, 1, 0, &fp, &rows, &rowBytes, &rbBytes);
        rowPitch = fp.Footprint.RowPitch;
        D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC bd{};
        bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; bd.Width = rbBytes; bd.Height = 1; bd.DepthOrArraySize = 1; bd.MipLevels = 1;
        bd.SampleDesc = {1, 0}; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (FAILED(g.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback)))) return false;
        return draw.Init(g.dev.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, shaderDir);
    }

    // 深度（R32_FLOAT）。leftZ を左半分（出力解像度の uv で）の値、rightZ を右半分の値で塗る。
    // 1 枚描いて画像（BGRA）を返す。
    bool Render(const GridDrawParams& p, UINT depthW, UINT depthH, float leftZ, float rightZ, Image& out, unsigned ring = 0)
    {
        ComPtr<ID3D12Resource> depth = MakeTex(depthW, depthH, DXGI_FORMAT_R32_FLOAT);
        if (!depth) return false;
        D3D12_DESCRIPTOR_HEAP_DESC hd{};
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV; hd.NumDescriptors = 1;
        ComPtr<ID3D12DescriptorHeap> dh;
        if (FAILED(g.dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&dh)))) return false;
        g.dev->CreateRenderTargetView(depth.Get(), nullptr, dh->GetCPUDescriptorHandleForHeapStart());
        D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
        sv.Format = DXGI_FORMAT_R32_FLOAT; sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; sv.Texture2D.MipLevels = 1;
        g.dev->CreateShaderResourceView(depth.Get(), &sv, srvHeap->GetCPUDescriptorHandleForHeapStart());

        auto* cl = g.Begin();
        const D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtvHeap->GetCPUDescriptorHandleForHeapStart();
        const float bg[4] = {0.15f, 0.15f, 0.16f, 1.0f};
        cl->ClearRenderTargetView(rtv, bg, 0, nullptr);
        const float lz[4] = {leftZ, 0, 0, 0}, rz[4] = {rightZ, 0, 0, 0};
        D3D12_RECT lr{0, 0, static_cast<LONG>(depthW / 2), static_cast<LONG>(depthH)};
        D3D12_RECT rr{static_cast<LONG>(depthW / 2), 0, static_cast<LONG>(depthW), static_cast<LONG>(depthH)};
        cl->ClearRenderTargetView(dh->GetCPUDescriptorHandleForHeapStart(), lz, 1, &lr);
        cl->ClearRenderTargetView(dh->GetCPUDescriptorHandleForHeapStart(), rz, 1, &rr);
        const D3D12_RESOURCE_BARRIER b0 = Trans(depth.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        cl->ResourceBarrier(1, &b0);
        ID3D12DescriptorHeap* heaps[] = {srvHeap.Get()};
        cl->SetDescriptorHeaps(1, heaps);
        draw.Record(cl, ring, rtv, srvHeap->GetGPUDescriptorHandleForHeapStart(), p);
        const D3D12_RESOURCE_BARRIER b1 = Trans(rt.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
        cl->ResourceBarrier(1, &b1);
        D3D12_TEXTURE_COPY_LOCATION dst{}, src{};
        dst.pResource = readback.Get(); dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst.PlacedFootprint.Footprint = {DXGI_FORMAT_R8G8B8A8_UNORM, kW, kH, 1, rowPitch};
        src.pResource = rt.Get(); src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; src.SubresourceIndex = 0;
        cl->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        const D3D12_RESOURCE_BARRIER b2 = Trans(rt.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
        cl->ResourceBarrier(1, &b2);
        g.Submit();

        void* mp = nullptr;
        D3D12_RANGE r{0, static_cast<SIZE_T>(rbBytes)};
        if (FAILED(readback->Map(0, &r, &mp))) return false;
        out.w = kW; out.h = kH; out.bgra.resize(static_cast<size_t>(kW) * kH * 4);
        for (UINT y = 0; y < kH; ++y)
            for (UINT x = 0; x < kW; ++x)
            {
                const auto* s = static_cast<const std::uint8_t*>(mp) + static_cast<size_t>(y) * rowPitch + x * 4;
                std::uint8_t* d = &out.bgra[(static_cast<size_t>(y) * kW + x) * 4];
                d[0] = s[2]; d[1] = s[1]; d[2] = s[0]; d[3] = 255;   // RGBA → BGRA
            }
        D3D12_RANGE none{0, 0};
        readback->Unmap(0, &none);
        return true;
    }
};

struct Cam { XMFLOAT3 eye; XMFLOAT3 at; };

GridDrawParams MakeParams(const Cam& c, float jx = 0.0f, float jy = 0.0f, bool jitterProj = false)
{
    const XMMATRIX view = XMMatrixLookAtLH(XMLoadFloat3(&c.eye), XMLoadFloat3(&c.at), XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f));
    // 俯瞰（真下）は up と平行になるので、少し傾けた目標で呼ぶこと
    XMMATRIX proj = XMMatrixPerspectiveFovLH(XM_PIDIV4, static_cast<float>(kW) / kH, 0.1f, 1000.0f);
    XMFLOAT4X4 pf; XMStoreFloat4x4(&pf, proj);
    GridDrawParams p;
    XMStoreFloat4x4(&p.proj, proj);
    if (jitterProj)   // 画素の端数だけ投影をずらす（サブピクセルのジッタ。NDC は 2 / 画素数）
    {
        pf._31 += jx * 2.0f / kW; pf._32 += jy * 2.0f / kH;
        proj = XMLoadFloat4x4(&pf);
    }
    XMStoreFloat4x4(&p.viewProj, view * proj);
    p.camPos = c.eye;
    XMFLOAT4X4 vf; XMStoreFloat4x4(&vf, view);
    p.camFwd = XMFLOAT3(vf._13, vf._23, vf._33);
    p.vpLeft = 0; p.vpTop = 0; p.vpW = kW; p.vpH = kH; p.internalW = kW; p.internalH = kH;
    p.minorSpacing = 0.5f; p.hairPx = 1.0f; p.accentPx = 2.0f; p.opacity = 1.0f; p.hasDepth = true;
    // GG の viewport.gridMinor / gridMajor / gridOrigin（E6E2DA の 14 / 33 / 66 / 255）
    const float c0 = 0xE6 / 255.0f, c1 = 0xE2 / 255.0f, c2 = 0xDA / 255.0f;
    const float cols[3][4] = {{c0, c1, c2, 14.0f / 255.0f}, {c0, c1, c2, 33.0f / 255.0f}, {c0, c1, c2, 66.0f / 255.0f}};
    std::memcpy(p.colMinor, cols[0], 16); std::memcpy(p.colMajor, cols[1], 16);
    std::memcpy(p.colAxisX, cols[2], 16); std::memcpy(p.colAxisZ, cols[2], 16);
    return p;
}

// 線の画素（背景より明るい）の数
int CountLinePixels(const Image& im, int x0, int y0, int x1, int y1)
{
    int n = 0;
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x)
            if (im.bgra[(static_cast<size_t>(y) * im.w + x) * 4 + 1] > 46) ++n;   // 背景 G = 0.15 * 255 = 38
    return n;
}
} // namespace

int main(int argc, char** argv)
{
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    fs::path goldenDir = argc > 1 ? fs::path(argv[1]) : fs::path("tests/golden/editor_grid");
    bool update = false;
    for (int i = 2; i < argc; ++i) if (std::string(argv[i]) == "--update-golden") update = true;

    Gpu gpu;
    if (!gpu.Init()) { std::printf("SKIP: D3D12 のデバイスを作れない\n"); return 0; }
    Rig rig(gpu);
    const std::wstring shaderDir = std::wstring(L"" DX12E_SHADER_DIR);
    if (!rig.Init(shaderDir)) { std::printf("SKIP: EditorGrid の .cso か PSO を用意できない（Shaders をビルドしたか）\n"); return 0; }

    struct View { const char* name; Cam cam; };
    const View views[3] = {
        {"top",     {{0.0f, 14.0f, -0.5f}, {0.0f, 0.0f, 0.0f}}},                 // 俯瞰
        {"oblique", {{4.0f, 5.0f, -8.66f}, {0.0f, 0.0f, 0.0f}}},                 // 斜め 30°（仰角 ≒ 30°）
        {"grazing", {{0.0f, 1.5f, -17.15f}, {0.0f, 0.0f, 0.0f}}},                // 地平線すれすれ（仰角 ≒ 5°）
    };
    for (const View& v : views)
    {
        Image im;
        CHECK(rig.Render(MakeParams(v.cam), kW, kH, 1.0f, 1.0f, im));
        if (im.bgra.empty()) continue;
        const int lines = CountLinePixels(im, 0, 0, kW, kH);
        CHECK(lines > 100);   // 何も描けていない（真っ暗 / 描画の失敗）ではない
        const fs::path gp = goldenDir / (std::string("grid_") + v.name + ".png");
        if (update) { fs::create_directories(goldenDir); CHECK(WritePng(gp, im)); continue; }
        Image gold;
        if (!ReadPng(gp, gold)) { std::printf("FAIL: ゴールデンが読めない: %s（--update-golden で作る）\n", gp.string().c_str()); ++g_failures; continue; }
        double mean = 0, maxBlock = 0;
        Compare(im, gold, mean, maxBlock);
        std::printf("%s: lines=%d meanDiff=%.3f maxBlockDiff=%.3f\n", v.name, lines, mean, maxBlock);
        CHECK(mean <= 0.25);       // 実測 0.000（ビット一致）。GPU 間の導関数の差だけを許す
        CHECK(maxBlock <= 6.0);
    }

    // (a) 地平線すれすぎ + 32 フレームのサブピクセルのジッタ: 遠方の時間方向の標準偏差
    {
        const Cam& cam = views[2].cam;
        std::mt19937 rng(20261127u);   // 固定のシード
        std::uniform_real_distribution<float> uni(-0.5f, 0.5f);
        const int N = 32;
        std::vector<Image> frames(N);
        bool ok = true;
        for (int i = 0; i < N; ++i)
            ok = ok && rig.Render(MakeParams(cam, uni(rng), uni(rng), true), kW, kH, 1.0f, 1.0f, frames[i], static_cast<unsigned>(i));
        CHECK(ok);
        if (ok)
        {
            // 遠方の領域 = 地平線の少し下から 1/4 の高さ（距離 24m 以遠の細線・主線のフェード帯を含む）
            const GridDrawParams p0 = MakeParams(cam);
            const XMMATRIX ivp = XMMatrixInverse(nullptr, XMLoadFloat4x4(&p0.viewProj));
            int horizonRow = 0;
            for (int y = 0; y < static_cast<int>(kH); ++y)
            {
                const float ndcY = 1.0f - (y + 0.5f) * 2.0f / kH;
                const XMVECTOR nearP = XMVector3TransformCoord(XMVectorSet(0.0f, ndcY, 0.0f, 1.0f), ivp);
                const XMVECTOR dir = XMVector3Normalize(nearP - XMLoadFloat3(&cam.eye));
                if (XMVectorGetY(dir) < -0.02f) { horizonRow = y; break; }
            }
            const int y0 = horizonRow, y1 = (std::min)(static_cast<int>(kH), horizonRow + static_cast<int>(kH) / 4);
            double sumStd = 0.0, maxStd = 0.0; int cnt = 0;
            for (int y = y0; y < y1; ++y)
                for (int x = 0; x < static_cast<int>(kW); ++x)
                {
                    double m = 0.0, m2 = 0.0;
                    for (int i = 0; i < N; ++i)
                    {
                        const double v = frames[i].bgra[(static_cast<size_t>(y) * kW + x) * 4 + 1] / 255.0;
                        m += v; m2 += v * v;
                    }
                    m /= N; m2 /= N;
                    const double sd = std::sqrt((std::max)(0.0, m2 - m * m));
                    sumStd += sd; maxStd = (std::max)(maxStd, sd); ++cnt;
                }
            const double meanStd = cnt ? sumStd / cnt : 0.0;
            std::printf("grazing jitter x32: rows %d..%d meanStd=%.4f maxStd=%.4f\n", y0, y1, meanStd, maxStd);
            CHECK(cnt > 0);
            CHECK(meanStd <= 0.02);
        }
    }

    // (b) 遮蔽: 左半分を最前面（z = 0）にすると左半分に線が出ない。native と DLSS の Q（内部 0.67）の両方
    // 内部解像度 = native（1.0）/ DLSS の Q（0.67）/ TAAU（0.77）。出力解像度との換算を 3 通りで確かめる
    for (const float scale : {1.0f, 0.67f, 0.77f})
    {
        const UINT dw = static_cast<UINT>(kW * scale), dh = static_cast<UINT>(kH * scale);
        GridDrawParams p = MakeParams(views[1].cam);
        p.internalW = dw; p.internalH = dh;
        Image im;
        CHECK(rig.Render(p, dw, dh, 0.0f, 1.0f, im));
        if (im.bgra.empty()) continue;
        const int left  = CountLinePixels(im, 0, 0, kW / 2 - 3, kH);
        const int right = CountLinePixels(im, kW / 2 + 3, 0, kW, kH);
        std::printf("occlusion scale=%.2f: left=%d right=%d\n", scale, left, right);
        CHECK(left == 0);
        CHECK(right > 50);
    }

    // (d) BUG-17: 露出・自動露出・DoF は入力に無い（GridDrawParams に露出の項が無い）ので、HDR の明るさに依らず線が出る。
    //     原点線（俯瞰の中央列）の画素が背景より明るい。同じ入力を別のリング番号で描いたグリッドだけのマスクがビット一致
    {
        Image a, b;
        CHECK(rig.Render(MakeParams(views[0].cam), kW, kH, 1.0f, 1.0f, a, 0));
        CHECK(rig.Render(MakeParams(views[0].cam), kW, kH, 1.0f, 1.0f, b, 2));
        if (!a.bgra.empty() && !b.bgra.empty())
        {
            CHECK(a.bgra == b.bgra);
            int brighter = 0;
            for (int y = 0; y < static_cast<int>(kH); ++y)
                for (int x = kW / 2 - 2; x <= kW / 2 + 2; ++x)
                    if (a.bgra[(static_cast<size_t>(y) * kW + x) * 4 + 1] > 38 + 6) { ++brighter; break; }
            std::printf("origin line: %d / %d rows brighter than background\n", brighter, static_cast<int>(kH));
            CHECK(brighter * 2 > static_cast<int>(kH));
        }
    }

    // (c) 濃さ 0 では何も描かない（背景のまま）
    {
        GridDrawParams p = MakeParams(views[1].cam);
        p.opacity = 0.0f;
        Image im;
        CHECK(rig.Render(p, kW, kH, 1.0f, 1.0f, im));
        if (!im.bgra.empty()) CHECK(CountLinePixels(im, 0, 0, kW, kH) == 0);
    }

    if (const UINT64 bad = gpu.BadMessages()) { std::printf("FAIL: D3D12 の警告 / エラー %llu 件\n", bad); ++g_failures; }
    std::printf("editor_grid_gpu_test: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
