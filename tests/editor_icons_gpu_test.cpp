// ビューポートのアイコン（SDF）と補助線（W2-A6）の GPU テスト。窓なしの D3D12 デバイスで EditorIconsDraw を直接呼ぶ（Application は作らない）。
//   使い方: EditorIconsGpuTests
//   検査:
//     (a) アトラス（assets/editor/icons/viewport_sdf.dds）が読め、セルの中心線の上で SDF が「縁より内側」の値になる（CPU）
//     (b) DPI 2.0 でアイコンの線の縁の 10〜90% の幅が 1.5 物理 px 以下（箱の水平の辺の断面で測る）
//     (c) 補助線: 実線の縁の 10〜90% が 1.5px 以下、破線は周期どおりに欠ける
//     (d) 遮蔽: 手前に面があるアイコンは α 35%（± 許容）、無ければ 100%。描かない設定（0 個）で何も変わらない
//     (e) 性能: アイコン 256 個 + 範囲の円 32 個を 1280x720 へ重ねる GPU 時間（中央値）が 0.3ms 以下
//   GPU が無い / .cso が無い環境では「SKIP」を出して 0 で終わる。環境変数 DX12E_TEST_D3D_DEBUG=1 でデバッグレイヤ（警告 / エラーが 1 件でもあれば失敗）。
#include "editor/viewport/EditorIconsDraw.h"
#include "editor/viewport/ViewportIconAtlas.h"
#include "editor/viewport/ViewportIcons.gen.h"

#include <Windows.h>
#include <directx/d3d12.h>
#include <directx/d3d12sdklayers.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace dx12e::editoricons;
using namespace DirectX;
using Microsoft::WRL::ComPtr;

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
bool EnvSet(const char* name)
{
    char* buf = nullptr; size_t len = 0;
    const bool set = (_dupenv_s(&buf, &len, name) == 0 && buf != nullptr);
    std::free(buf);
    return set;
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
            if (info)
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

struct Image { int w = 0, h = 0; std::vector<float> r, g, b; };   // 0..1

struct Rig
{
    Gpu& g;
    UINT W, H;
    ComPtr<ID3D12Resource> rt, depth, readback, tsReadback;
    ComPtr<ID3D12DescriptorHeap> rtvHeap, srvHeap, dsvRtvHeap;
    ComPtr<ID3D12QueryHeap> qh;
    EditorIconsDraw draw;
    UINT rowPitch = 0;
    UINT64 rbBytes = 0;
    bool ok = false;

    Rig(Gpu& gg, UINT w, UINT h) : g(gg), W(w), H(h) {}

    ComPtr<ID3D12Resource> MakeTex(UINT w, UINT h, DXGI_FORMAT fmt)
    {
        D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = w; d.Height = h; d.DepthOrArraySize = 1; d.MipLevels = 1;
        d.Format = fmt; d.SampleDesc = {1, 0}; d.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        ComPtr<ID3D12Resource> r;
        if (FAILED(g.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, IID_PPV_ARGS(&r)))) return nullptr;
        return r;
    }

    bool Init(const std::wstring& shaderDir, const dx12e::vpicons::AtlasImage& atlas)
    {
        rt = MakeTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM);
        depth = MakeTex(W, H, DXGI_FORMAT_R32_FLOAT);
        if (!rt || !depth) return false;
        D3D12_DESCRIPTOR_HEAP_DESC hd{};
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV; hd.NumDescriptors = 2;
        if (FAILED(g.dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&rtvHeap)))) return false;
        const UINT inc = g.dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        D3D12_CPU_DESCRIPTOR_HANDLE h = rtvHeap->GetCPUDescriptorHandleForHeapStart();
        g.dev->CreateRenderTargetView(rt.Get(), nullptr, h);
        h.ptr += inc;
        g.dev->CreateRenderTargetView(depth.Get(), nullptr, h);
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV; hd.NumDescriptors = 2; hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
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
        bd.Width = 64;
        if (FAILED(g.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&tsReadback)))) return false;
        D3D12_QUERY_HEAP_DESC qd{}; qd.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP; qd.Count = 2;
        if (FAILED(g.dev->CreateQueryHeap(&qd, IID_PPV_ARGS(&qh)))) return false;
        if (!draw.Init(g.dev.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, shaderDir)) return false;

        auto* cl = g.Begin();
        if (!draw.CreateAtlas(g.dev.Get(), cl, atlas.r8.data(), atlas.w, atlas.h)) return false;
        g.Submit();
        draw.ReleaseUpload();
        D3D12_CPU_DESCRIPTOR_HANDLE c = srvHeap->GetCPUDescriptorHandleForHeapStart();
        const UINT sinc = g.dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
        sv.Format = DXGI_FORMAT_R8_UNORM; sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; sv.Texture2D.MipLevels = 1;
        g.dev->CreateShaderResourceView(draw.Atlas(), &sv, c);
        c.ptr += sinc;
        sv.Format = DXGI_FORMAT_R32_FLOAT;
        g.dev->CreateShaderResourceView(depth.Get(), &sv, c);
        ok = true;
        return true;
    }

    // depthZ: 画面全体の深度の値（R32_FLOAT）。bg: 背景色。timestamp が非 null のときは描画の GPU 時間（ms）を返す。
    bool Render(const OverlayParams& p, const std::vector<IconInstance>& icons, const std::vector<LineInstance>& lines,
                float depthZ, const float bg[4], Image& out, double* gpuMs = nullptr, int repeat = 1)
    {
        auto* cl = g.Begin();
        const UINT inc = g.dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        const D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtvHeap->GetCPUDescriptorHandleForHeapStart();
        D3D12_CPU_DESCRIPTOR_HANDLE drtv = rtv; drtv.ptr += inc;
        cl->ClearRenderTargetView(rtv, bg, 0, nullptr);
        const float dz[4] = {depthZ, 0, 0, 0};
        cl->ClearRenderTargetView(drtv, dz, 0, nullptr);
        const D3D12_RESOURCE_BARRIER b0 = Trans(depth.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        cl->ResourceBarrier(1, &b0);
        ID3D12DescriptorHeap* heaps[] = {srvHeap.Get()};
        cl->SetDescriptorHeaps(1, heaps);
        const D3D12_GPU_DESCRIPTOR_HANDLE a = srvHeap->GetGPUDescriptorHandleForHeapStart();
        D3D12_GPU_DESCRIPTOR_HANDLE d = a; d.ptr += g.dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        if (gpuMs) cl->EndQuery(qh.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0);
        for (int i = 0; i < repeat; ++i)
            draw.Record(cl, static_cast<unsigned>(i), rtv, a, d, p, icons.data(), static_cast<unsigned>(icons.size()), lines.data(), static_cast<unsigned>(lines.size()));
        if (gpuMs) { cl->EndQuery(qh.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 1); cl->ResolveQueryData(qh.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, tsReadback.Get(), 0); }
        const D3D12_RESOURCE_BARRIER b1 = Trans(rt.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
        cl->ResourceBarrier(1, &b1);
        D3D12_TEXTURE_COPY_LOCATION dst{}, src{};
        dst.pResource = readback.Get(); dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst.PlacedFootprint.Footprint = {DXGI_FORMAT_R8G8B8A8_UNORM, W, H, 1, rowPitch};
        src.pResource = rt.Get(); src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; src.SubresourceIndex = 0;
        cl->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        const D3D12_RESOURCE_BARRIER b2 = Trans(rt.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
        const D3D12_RESOURCE_BARRIER b3 = Trans(depth.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
        const D3D12_RESOURCE_BARRIER bs[2] = {b2, b3};
        cl->ResourceBarrier(2, bs);
        g.Submit();

        if (gpuMs)
        {
            UINT64 freq = 0; g.q->GetTimestampFrequency(&freq);
            void* tp = nullptr; D3D12_RANGE r{0, 16};
            if (SUCCEEDED(tsReadback->Map(0, &r, &tp)))
            {
                const UINT64* t = static_cast<const UINT64*>(tp);
                *gpuMs = static_cast<double>(t[1] - t[0]) * 1000.0 / static_cast<double>(freq);
                D3D12_RANGE none{0, 0}; tsReadback->Unmap(0, &none);
            }
        }
        void* mp = nullptr;
        D3D12_RANGE r{0, static_cast<SIZE_T>(rbBytes)};
        if (FAILED(readback->Map(0, &r, &mp))) return false;
        out.w = static_cast<int>(W); out.h = static_cast<int>(H);
        out.r.resize(static_cast<size_t>(W) * H); out.g = out.r; out.b = out.r;
        for (UINT y = 0; y < H; ++y)
            for (UINT x = 0; x < W; ++x)
            {
                const auto* s = static_cast<const std::uint8_t*>(mp) + static_cast<size_t>(y) * rowPitch + x * 4;
                const size_t i = static_cast<size_t>(y) * W + x;
                out.r[i] = s[0] / 255.0f; out.g[i] = s[1] / 255.0f; out.b[i] = s[2] / 255.0f;
            }
        D3D12_RANGE none{0, 0};
        readback->Unmap(0, &none);
        return true;
    }
};

OverlayParams MakeParams(UINT W, UINT H, float dpi, float eyeZ = -10.0f)
{
    const XMMATRIX view = XMMatrixLookAtLH(XMVectorSet(0, 0, eyeZ, 1), XMVectorSet(0, 0, 0, 1), XMVectorSet(0, 1, 0, 0));
    const XMMATRIX proj = XMMatrixPerspectiveFovLH(XM_PIDIV4, static_cast<float>(W) / H, 0.1f, 1000.0f);
    XMFLOAT4X4 pf; XMStoreFloat4x4(&pf, proj);
    OverlayParams p;
    XMStoreFloat4x4(&p.viewProj, view * proj);
    p.proj33 = pf._33; p.proj43 = pf._43;
    p.camPos = {0, 0, eyeZ};
    p.camFwd = {0, 0, 1};
    p.vpLeft = 0; p.vpTop = 0; p.vpW = W; p.vpH = H; p.internalW = W; p.internalH = H;
    p.dpi = dpi;
    p.hasDepth = true;
    p.colHalo[0] = 0.04f; p.colHalo[1] = 0.04f; p.colHalo[2] = 0.035f; p.colHalo[3] = 0.6f;
    p.colRing[0] = p.colRing[1] = p.colRing[2] = 0.96f; p.colRing[3] = 0.85f;
    p.colHover[0] = p.colHover[1] = p.colHover[2] = 0.9f; p.colHover[3] = 0.55f;
    return p;
}

IconInstance Icon(float x, float y, float z, int cell, float a = 1.0f, uint32_t flags = 0)
{
    IconInstance i{};
    i.center[0] = x; i.center[1] = y; i.center[2] = z;
    i.cell = static_cast<uint32_t>(cell);
    i.color = PackColor(1.0f, 1.0f, 1.0f, a);
    i.flags = flags; i.scale = 1.0f;
    return i;
}

// 縁の 10〜90% の幅（px）。profile は 0..peak に正規化済みの 1 次元の断面（昇順の立ち上がりを 1 つ含む区間）。
// 1 画素の幅の線形な傾き（長さ L）の 10〜90% の幅は 0.8 L、∫ v (1 - v) dx = L / 6 なので、10〜90% の幅 = 4.8 × Σ v (1 - v)。
// 画素の標本から線形補間で 10% / 90% の交点を取ると、標本の位相で最大 1.6 倍ほど膨らむ（0, 0.5, 1 の 3 点で 1.6）ので、位相に依らないこの推定を使う。
// 立ち上がりの区間 [from, to] だけを渡すこと（単調な縁 1 つ）。ぼかしが無い硬い縁は 0 になる（≤ 1.5 を満たす。ギザギザは別に見る）。
double EdgeWidth10to90(const std::vector<double>& prof, size_t from, size_t to)
{
    // 立ち上がりの縁だけ: 最大値の最初の位置までを使う（そこから先は線の中と、反対側の縁）。
    size_t top = from;
    for (size_t i = from; i <= to && i < prof.size(); ++i) if (prof[i] > prof[top] + 1e-9) top = i;
    double sum = 0;
    // 暗い縁（光輪。黒の上で 0.02 ほどの灰色）は縁ではないので、5% 未満は背景として 0 に丸める。
    for (size_t i = from; i <= top; ++i) { const double v = prof[i] < 0.05 ? 0.0 : prof[i]; sum += v * (1.0 - v); }
    return 4.8 * sum;
}
} // namespace

int main()
{
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    // (a) アトラス
    dx12e::vpicons::AtlasImage atlas;
    const std::wstring atlasPath = std::wstring(L"" DX12E_ATLAS_PATH);
    if (!dx12e::vpicons::LoadAtlasFile(atlasPath, atlas)) { std::printf("FAIL: アトラスを読めない\n"); return 1; }
    CHECK(atlas.w == static_cast<unsigned>(dx12e::vpicons::kAtlasW) && atlas.h == static_cast<unsigned>(dx12e::vpicons::kAtlasH));
    {
        // vp-decal の箱の上の辺 y = 2.4 単位 の中心線の上（x = 8）で、縁の内側（< 128）。線から 2 単位離れた所は縁の外（> 128）。
        const int cell = dx12e::vpicons::kVpIcon_vp_decal;
        const int cx = (cell % dx12e::vpicons::kAtlasCols) * dx12e::vpicons::kCellPx, cy = (cell / dx12e::vpicons::kAtlasCols) * dx12e::vpicons::kCellPx;
        auto at = [&](float ux, float uy) {
            const int tx = static_cast<int>((ux + 2.0f) * dx12e::vpicons::kTexelsPerUnit), ty = static_cast<int>((uy + 2.0f) * dx12e::vpicons::kTexelsPerUnit);
            return atlas.r8[static_cast<size_t>(cy + ty) * atlas.w + (cx + tx)];
        };
        CHECK(at(5.0f, 2.4f) < 128);
        CHECK(at(5.0f, 5.0f) > 128);
        CHECK(at(-1.0f, -1.0f) > 200);   // セルの余白は遠い
    }

    Gpu gpu;
    if (!gpu.Init()) { std::printf("SKIP: D3D12 のデバイスを作れない\n"); return 0; }
    const std::wstring shaderDir = std::wstring(L"" DX12E_SHADER_DIR);
    const float black[4] = {0, 0, 0, 1};

    // ---- 小さい RT: 縁の幅・遮蔽 ----
    {
        Rig rig(gpu, 256, 256);
        if (!rig.Init(shaderDir, atlas)) { std::printf("SKIP: IconSdf / EditorLines の .cso か PSO を用意できない（Shaders をビルドしたか）\n"); return 0; }

        // (b) DPI 2.0: 箱（vp-decal）の水平の辺の断面。原点に置く（画面の中心 = 128, 128）。
        {
            OverlayParams p = MakeParams(256, 256, 2.0f);
            Image im;
            CHECK(rig.Render(p, {Icon(0, 0, 0, dx12e::vpicons::kVpIcon_vp_decal)}, {}, 1.0f, black, im));
            if (!im.r.empty())
            {
                // 16 単位の枠 = 40px（DPI 2）→ 2.5 px / 単位。箱の上の辺は y = 2.4 単位 → 中心から (2.4 - 8) * 2.5 = -14 px 上。x = 11 単位（中心から +7.5px）の列。
                const int x0 = 128 + static_cast<int>(std::lround((11.0 - 8.0) * 2.5));
                std::vector<double> prof;
                double peak = 0;
                for (int y = 128 - 24; y < 128 + 2; ++y) { const double v = im.r[static_cast<size_t>(y) * 256 + x0]; prof.push_back(v); peak = std::max(peak, v); }
                CHECK(peak > 0.6);   // 線が出ている（白 1.0 の被覆。1.35 論理 px × 2 = 2.7px の線なので、ほぼ 1）
                for (double& v : prof) v /= std::max(peak, 1e-3);
                const double w = EdgeWidth10to90(prof, 0, prof.size() - 1);
                std::printf("アイコンの縁 10-90%% 幅（DPI 2.0）= %.3f px（断面:", w);
                for (double v : prof) std::printf(" %.2f", v);
                std::printf("）\n");
                CHECK(w <= 1.5);
            }
        }

        // (c) 補助線: 水平の実線（幅 2.7px）と破線（周期 1m・duty 0.5）。カメラ z = -10 / fov 45° / 高さ 256px → 1m ≒ 30.9px。
        {
            OverlayParams p = MakeParams(256, 256, 1.0f);
            LineInstance solid{}; solid.p0[0] = -3.0f; solid.p0[1] = 1.0f; solid.p1[0] = 3.0f; solid.p1[1] = 1.0f; solid.s1 = 6.0f;
            solid.color = PackColor(1, 1, 1, 1); solid.widthPx = 2.7f;
            LineInstance dashed = solid; dashed.p0[1] = dashed.p1[1] = -1.0f; dashed.period = 1.0f; dashed.duty = 0.5f;
            Image im;
            CHECK(rig.Render(p, {}, {solid, dashed}, 1.0f, black, im));
            if (!im.r.empty())
            {
                const double pxPerM = 256.0 / (2.0 * 10.0 * std::tan(XM_PIDIV4 * 0.5));
                const int xs = 128, ys = 128 - static_cast<int>(std::lround(1.0 * pxPerM)), yd = 128 + static_cast<int>(std::lround(1.0 * pxPerM));
                std::vector<double> prof; double peak = 0;
                for (int y = ys - 6; y <= ys + 0; ++y) { const double v = im.r[static_cast<size_t>(y) * 256 + xs]; prof.push_back(v); peak = std::max(peak, v); }
                CHECK(peak > 0.9);
                for (double& v : prof) v /= std::max(peak, 1e-3);
                const double w = EdgeWidth10to90(prof, 0, prof.size() - 1);
                std::printf("補助線の縁 10-90%% 幅 = %.3f px\n", w);
                CHECK(w <= 1.5);
                // 破線: 1m ≒ 31px の周期で、半分が点灯 → 中心の 1 行に点灯と消灯の両方がある
                int on = 0, off = 0;
                for (int x = 128 - 60; x < 128 + 60; ++x)
                {
                    int best = 0;
                    for (int y = yd - 3; y <= yd + 3; ++y) best = std::max(best, static_cast<int>(im.r[static_cast<size_t>(y) * 256 + x] * 255.0f));
                    (best > 200 ? on : off)++;
                }
                std::printf("破線: 点灯 %d / 消灯 %d\n", on, off);
                CHECK(on > 20 && off > 20);
            }
        }

        // (d) 遮蔽: 画面全体の深度を手前（3m）にすると α 35%。奥（1.0 = 無限遠）なら α 100%。
        {
            OverlayParams p = MakeParams(256, 256, 2.0f);
            const float sceneZ = 3.0f;   // カメラから 3m（アイコンは 10m）
            const float zNdc = p.proj33 + p.proj43 / sceneZ;
            auto peakOf = [&](float z) {
                Image im;
                rig.Render(p, {Icon(0, 0, 0, dx12e::vpicons::kVpIcon_vp_decal)}, {}, z, black, im);
                double pk = 0;
                for (float v : im.r) pk = std::max(pk, static_cast<double>(v));
                return pk;
            };
            const double open = peakOf(1.0f), hidden = peakOf(zNdc);
            std::printf("遮蔽: 見える %.3f / 隠れる %.3f\n", open, hidden);
            CHECK(open > 0.8);
            CHECK(std::fabs(hidden - 0.35 * open) < 0.08);
            // 0 個: 何も変わらない（背景のまま）
            Image im;
            rig.Render(p, {}, {}, 1.0f, black, im);
            double mx = 0;
            for (float v : im.r) mx = std::max(mx, static_cast<double>(v));
            CHECK(mx == 0.0);
        }

        // 選択の輪: 光輪の半径（13 論理 px）に白い輪が出る（DPI 1.0 の画面の中心から 13px の円周上）
        {
            OverlayParams p = MakeParams(256, 256, 1.0f);
            Image im;
            rig.Render(p, {Icon(0, 0, 0, dx12e::vpicons::kVpIcon_i_light, 1.0f, IconInstance::kFlagSelected)}, {}, 1.0f, black, im);
            const size_t i = static_cast<size_t>(128) * 256 + (128 + 12);   // 輪の内側の縁の少し内側（13 - 1）
            CHECK(im.r[i] > 0.4);
            const size_t o = static_cast<size_t>(128) * 256 + (128 + 16);
            CHECK(im.r[o] < 0.05);
        }
    }

    // ---- (e) 性能: 1280x720 にアイコン 256 個 + 範囲の円 32 個 ----
    {
        Rig rig(gpu, 1280, 720);
        if (!rig.Init(shaderDir, atlas)) { std::printf("FAIL: 1280x720 の用意\n"); ++g_failures; }
        else
        {
            OverlayParams p = MakeParams(1280, 720, 1.0f);
            std::vector<IconInstance> icons;
            for (int i = 0; i < 256; ++i) icons.push_back(Icon(-9.0f + 18.0f * static_cast<float>(i % 16) / 15.0f, -4.0f + 8.0f * static_cast<float>(i / 16) / 15.0f, 0.0f, i % dx12e::vpicons::kIconCount, 0.9f));
            std::vector<LineInstance> lines;
            for (int c = 0; c < 32; ++c)
            {
                const float cx = -8.0f + 16.0f * static_cast<float>(c % 8) / 7.0f, cz = static_cast<float>(c / 8) * 2.0f, r = 1.2f;
                for (int s = 0; s < 64; ++s)
                {
                    const float a0 = XM_2PI * s / 64.0f, a1 = XM_2PI * (s + 1) / 64.0f;
                    LineInstance l{};
                    l.p0[0] = cx + std::cos(a0) * r; l.p0[1] = -3.0f; l.p0[2] = cz + std::sin(a0) * r;
                    l.p1[0] = cx + std::cos(a1) * r; l.p1[1] = -3.0f; l.p1[2] = cz + std::sin(a1) * r;
                    l.s0 = r * a0; l.s1 = r * a1; l.color = PackColor(0.9f, 0.9f, 0.8f, 0.7f); l.widthPx = 1.35f; l.period = 0.5f; l.duty = 0.6f;
                    lines.push_back(l);
                }
            }
            std::vector<double> ms;
            Image im;
            for (int it = 0; it < 12; ++it)
            {
                double t = 0;
                if (rig.Render(p, icons, lines, 1.0f, black, im, &t, 1) && it >= 2) ms.push_back(t);
            }
            std::sort(ms.begin(), ms.end());
            const double med = ms.empty() ? 1e9 : ms[ms.size() / 2];
            std::printf("性能: アイコン 256 + 円 32（%zu 線分）の GPU 時間の中央値 = %.4f ms\n", lines.size(), med);
            CHECK(med <= 0.3);
        }
    }

    if (const UINT64 bad = gpu.BadMessages()) { std::printf("D3D12 の警告 / エラー %llu 件\n", bad); ++g_failures; }
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
