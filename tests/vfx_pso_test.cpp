// UnoFX の PSO を裏で作る仕組みの試験（VfxPsoQueue / LayerRenderer）。
//   前半は GPU 不要（列の順番・待ち・横取り・停止）。後半は窓なしの D3D12 で、先読みと「出来るまで描かない」と PsoCache を確かめる。
#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <future>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "core/Logger.h"
#include "core/PathResolver.h"
#include "core/Window.h"
#include "graphics/DescriptorHeap.h"
#include "graphics/GraphicsDevice.h"
#include "graphics/PsoCache.h"
#include "renderer/ViewDesc.h"
#include "renderer/vfx/VfxAsset.h"
#include "renderer/vfx/VfxAssetPath.h"
#include "renderer/vfx/VfxLayers.h"
#include "renderer/vfx/VfxPsoQueue.h"
#include "renderer/vfx/VfxRuntime.h"

using namespace dx12e;
using namespace dx12e::vfx;
using Microsoft::WRL::ComPtr;

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; } } while (0)

namespace
{
// 裏のスレッドを全部ふさぐ（PSO が「まだ出来ていない」状態を作る）
struct Block
{
    std::promise<void> open;
    std::shared_future<void> gate = open.get_future().share();
    std::vector<PsoQueue::Handle> jobs;
    std::atomic<u32> in{0};
    Block()
    {
        for (int i = 0; i < 8; ++i) jobs.push_back(PsoQueue::Get().Submit([this, g = gate] { ++in; g.wait(); }, true));
        while (in < std::clamp(std::thread::hardware_concurrency() / 2, 2u, 8u)) Sleep(1);   // スレッドの数は VfxPsoQueue と同じ式
    }
    ~Block() { open.set_value(); for (const auto& j : jobs) PsoQueue::Get().Wait(j); }
};

void Queue()
{
    PsoQueue& q = PsoQueue::Get();
    std::vector<int> order;
    std::atomic<bool> ran{false};
    {
        Block block;
        const auto a = q.Submit([&] { order.push_back(1); });
        const auto b = q.Submit([&] { order.push_back(2); });
        const auto c = q.Submit([&] { order.push_back(3); });
        CHECK(!a->Done() && !b->Done());
        CHECK(q.Pending() >= 3);
        q.Wait(c);                       // 着手前なら、呼んだスレッドで作る（ふさがれていても固まらない）
        CHECK(c->Done() && order.size() == 1 && order[0] == 3);
        CHECK(!a->Done());
        const auto bad = q.Submit([] { throw std::runtime_error("試験"); });
        q.Wait(bad);
        CHECK(bad->Done());              // 例外は飲んで、終わったことにする
        q.Wait(b); q.Wait(a);
        CHECK(a->Done() && b->Done() && order.size() == 3);
    }
    const auto d = q.Submit([&] { ran = true; });
    q.Wait(d);
    CHECK(ran);
    q.Stop();
    CHECK(q.Pending() == 0);
    const auto e = q.Submit([&] { ran = false; });   // 止めた後に積むと、また動く
    q.Wait(e);
    CHECK(!ran);
    q.Stop();
}

void Names()
{
    const std::vector<std::string> n = ScriptEffects(
        "local A = \"fx/a.uvfx\" -- \"fx/comment.uvfx\"\n"
        "fx:spawn{ asset = 'p_torch', name = \"Torch\" }\nfx:spawn{asset=\"p_beam\"}\nlocal myasset = 'no'\n"
        "say(\"it's\") B = { \"fx/a.uvfx\", 'fx/b.uvfx' }\n");
    CHECK((n == std::vector<std::string>{ "fx/a.uvfx", "p_torch", "p_beam", "fx/b.uvfx" }));
    CHECK(ScriptEffects("").empty());
    CHECK(ScriptEffects("x = \"閉じていない").empty());
}

double Ms(std::chrono::steady_clock::time_point t) { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count(); }

void Gpu(GraphicsDevice& device)
{
    ID3D12Device5* dev = device.GetDevice();
    DescriptorHeap heap;
    heap.Initialize(device, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 4096, true);
    ComPtr<ID3D12CommandAllocator> alloc;
    ComPtr<ID3D12GraphicsCommandList> list;
    CHECK(SUCCEEDED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc))));
    CHECK(SUCCEEDED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr, IID_PPV_ARGS(&list))));
    if (!list) return;
    // 描画先（記録だけして、実行はしない）
    ComPtr<ID3D12Resource> rt;
    ComPtr<ID3D12DescriptorHeap> rtv;
    D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; rd.Width = 64; rd.Height = 64; rd.DepthOrArraySize = 1; rd.MipLevels = 1;
    rd.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; rd.SampleDesc = {1, 0}; rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    CHECK(SUCCEEDED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, IID_PPV_ARGS(&rt))));
    D3D12_DESCRIPTOR_HEAP_DESC hd{}; hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV; hd.NumDescriptors = 1;
    CHECK(SUCCEEDED(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&rtv))));
    if (!rt || !rtv) return;
    dev->CreateRenderTargetView(rt.Get(), nullptr, rtv->GetCPUDescriptorHandleForHeapStart());

    ParseResult pr = ParseUvfx(R"({"uvfx":1,"name":"t","duration":1,"loop":true,"layers":[{"shader":"ShockRing"}]})");
    CHECK(pr.ok && pr.asset.layers.size() == 1);
    ViewDesc view;
    DirectX::XMStoreFloat4x4(&view.view, DirectX::XMMatrixIdentity());
    view.proj = view.viewProj = view.viewProjJittered = view.view;
    StageCtx ctx;
    ctx.cmd = list.Get(); ctx.view = &view; ctx.internalW = ctx.internalH = 64; ctx.sceneColor = rt.Get();
    ctx.sceneRtv = rtv->GetCPUDescriptorHandleForHeapStart(); ctx.descriptors = &heap;
    LayerItem item;
    item.desc = &pr.asset.layers[0]; item.time.t = 0.2f; item.time.duration = 1.0f;
    DirectX::XMStoreFloat4x4(&item.world, DirectX::XMMatrixIdentity());
    const std::vector<LayerItem> items{ item };

    // 記録した命令は実行しない。描画の持ち物（PSO など）を捨てる前に、リストを空にする
    const auto clear = [&] { CHECK(SUCCEEDED(list->Close())); CHECK(SUCCEEDED(alloc->Reset())); CHECK(SUCCEEDED(list->Reset(alloc.Get(), nullptr))); };

    Runtime& run = Runtime::Get();
    run.SetWaitGpu(false);
    {
        LayerRenderer r;
        std::string err;
        CHECK(r.LoadShaders(pr.asset, err));
        CHECK(r.EnsureReady(ctx, true));
        {
            Block block;
            const auto t0 = std::chrono::steady_clock::now();
            CHECK(!r.PreparePsos(list.Get(), pr.asset, false));   // 先読み: 裏で始めるだけ
            r.BeginFrame();
            CHECK(r.Draw(ctx, items, false) == 0);                // 出来るまで、そのレイヤーだけ描かない
            CHECK(r.Waiting() == 1);
            CHECK(Ms(t0) < 50.0);                                 // 主スレッドは止まらない
            run.SetWaitGpu(true);                                 // 撮影: 出来るまで待って、必ず描く
            r.BeginFrame();
            CHECK(r.Draw(ctx, items, false) == 1);
            CHECK(r.Waiting() == 0);
            run.SetWaitGpu(false);
        }
        for (int i = 0; i < 2000 && !r.PreparePsos(list.Get(), pr.asset, false); ++i) Sleep(5);
        CHECK(r.PreparePsos(list.Get(), pr.asset, false));
        r.BeginFrame();
        CHECK(r.Draw(ctx, items, false) == 1);
        clear();
    }
    {
        // 止めた後（終了処理）でも、待ちで固まらない
        LayerRenderer r;
        std::string err;
        CHECK(r.LoadShaders(pr.asset, err));
        r.PreparePsos(list.Get(), pr.asset, false);
        PsoQueue::Get().Stop();
    }

    // PsoCache を通す: 1 回目は作り、開き直した 2 回目はディスクから引く。使えない設定でも作れる
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / ("vfx_pso_test_" + std::to_string(GetCurrentProcessId()));
    std::filesystem::create_directories(dir);
    const AdapterKey key = PsoCache::QueryAdapterKey(dev);
    run.SetWaitGpu(true);
    const auto once = [&](const char* off) -> PsoCacheStats
    {
        _putenv_s("DX12E_NO_PSO_CACHE", off);
        PsoCache cache;
        cache.OpenFile(dev, dir / "t.plib", key);
        PsoCache::SetActive(&cache);
        {
            LayerRenderer r;
            std::string err;
            CHECK(r.LoadShaders(pr.asset, err));
            CHECK(r.EnsureReady(ctx, true));
            CHECK(r.PreparePsos(list.Get(), pr.asset, true));
            r.BeginFrame();
            CHECK(r.Draw(ctx, items, false) == 1);
            clear();
        }
        PsoQueue::Get().Stop();
        cache.SerializeNow();
        const PsoCacheStats s = cache.Stats();
        PsoCache::SetActive(nullptr);
        return s;
    };
    const PsoCacheStats a = once("");
    const PsoCacheStats b = once("");
    const PsoCacheStats c = once("1");
    _putenv_s("DX12E_NO_PSO_CACHE", "");
    if (a.supported)
    {
        CHECK(a.misses >= 1 && a.hits == 0);
        CHECK(b.hits >= a.misses && b.misses == 0);
    }
    CHECK(c.userDisabled && c.hits == 0);
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    list->Close();
}
} // namespace

int main()
{
    Logger::Init();
    PathResolver::Initialize(false);
    Queue();
    Names();
    Window window;
    GraphicsDevice device;
    bool ok = false;
    try { device.Initialize(window); ok = true; }
    catch (const std::exception& e) { std::printf("SKIP（GPU の部分）: D3D12 デバイスを作れない: %s\n", e.what()); }
    if (ok) Gpu(device);
    PsoQueue::Get().Stop();
    std::printf("vfx_pso_test: %d failures\n", g_fail);
    return g_fail ? 1 : 0;
}
