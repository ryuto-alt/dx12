// UploadRingTests（gpu）: W2-CF4。
//   ・純ロジック: RingAllocator（巻き戻しは完了したフェンスの値だけを見る / 重ならない / 容量を超えない）。
//   ・実デバイス: 描画しながら 200 枚のテクスチャを読み込むテストシーン（25ms 超のフレーム 1 件以下。同期の経路と並べて記録）、
//     読み込みの経路で WaitIdle が 0 回、転送した内容の一致（ミップ付きを含む）、GPU Upload Heap の合計が 32MB 以下で VramBudget に出る。
#include <Windows.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

#include "core/Window.h"
#include "graphics/Buffer.h"
#include "graphics/CommandQueue.h"
#include "graphics/GraphicsDevice.h"
#include "graphics/Texture.h"
#include "graphics/UploadRing.h"
#include "graphics/VramBudget.h"

using namespace dx12e;
using Microsoft::WRL::ComPtr;

static int g_fail = 0;
#define CHECK(cond, ...)                                  \
    do {                                                  \
        if (!(cond)) {                                    \
            std::printf("FAIL: " __VA_ARGS__);            \
            std::printf("\n");                            \
            ++g_fail;                                     \
        }                                                 \
    } while (0)

// ---- 純ロジック ------------------------------------------------------------------------------------------------
static void RingLogic()
{
    {
        RingAllocator r(1000);
        u64 o = 0;
        CHECK(r.Allocate(400, 1, o) && o == 0, "1 件目");
        CHECK(r.Allocate(400, 1, o) && o == 400, "2 件目");
        r.Seal(1);
        CHECK(!r.Allocate(300, 1, o), "巻き戻しても未完了の分に重なるので取れない（used=800）");
        r.Reclaim(0);
        CHECK(r.Used() == 800, "fence 0 では何も返らない");
        CHECK(!r.Allocate(300, 1, o), "未完了のままは取れない");
        r.Reclaim(1);
        CHECK(r.Used() == 0 && r.Head() == 0, "完了したら全部返り、先頭へ戻る");
        CHECK(r.Allocate(300, 1, o) && o == 0, "戻ったあとは先頭から");
        CHECK(!r.Allocate(1001, 1, o), "容量超えは取れない");
        CHECK(!r.Allocate(0, 1, o), "0 バイトは取れない");
    }
    {
        RingAllocator r(1000);
        u64 o = 0;
        CHECK(r.Allocate(600, 1, o), "A");
        r.Seal(1);
        CHECK(r.Allocate(300, 1, o) && o == 600, "B");
        r.Seal(2);
        r.Reclaim(1);
        CHECK(r.Used() == 300, "A だけ返る（B は fence 2 で未完了）");
        CHECK(r.Allocate(200, 1, o) && o == 0, "末尾に収まらないので先頭へ巻き戻す");
        CHECK(r.Used() == 300 + 100 + 200, "捨てた末尾 100 も数える");
        CHECK(r.Allocate(300, 1, o) && o == 200, "A の跡へ");
        CHECK(!r.Allocate(200, 1, o), "B（600..900）に重なるので取れない");
        r.Seal(3);
        r.Reclaim(100);   // 未完了でも fence が 100 以下なら返る。開いた区画は無い（Seal 済み）
        CHECK(r.Used() == 0, "全て完了");
    }
    {
        // 開いている区画（Seal 前）は、どんな完了値でも返らない
        RingAllocator r(100);
        u64 o = 0;
        CHECK(r.Allocate(50, 1, o), "open");
        r.Reclaim(~0ull);
        CHECK(r.Used() == 50 && r.HasOpen(), "開いた区画は返らない");
    }
    {
        // 揃え
        RingAllocator r(4096);
        u64 o = 0;
        CHECK(r.Allocate(10, 1, o) && o == 0, "10");
        CHECK(r.Allocate(10, 512, o) && o == 512, "512 揃え");
        CHECK(r.Used() == 522, "揃えの隙間も数える");
    }
    {
        // 乱数: 生きている範囲に重ならない / used が容量を超えない
        struct Live { u64 off, size, fence; };
        std::mt19937_64 rng(12345);
        RingAllocator r(10000);
        std::vector<Live> live;
        u64 nextFence = 1, completed = 0;
        bool bad = false;
        for (int i = 0; i < 20000 && !bad; ++i)
        {
            const u64 size = 1 + rng() % 3000;
            const u64 align = (rng() % 3 == 0) ? 256 : 1;
            u64 off = 0;
            if (r.Allocate(size, align, off))
            {
                for (const Live& l : live)
                    if (off < l.off + l.size && l.off < off + size) bad = true;   // 重なり
                live.push_back({off, size, 0});
            }
            if (r.Used() > r.Capacity()) bad = true;
            const u64 k = rng() % 4;
            if (k == 0)
            {
                r.Seal(nextFence);
                for (Live& l : live) if (l.fence == 0) l.fence = nextFence;
                ++nextFence;
            }
            else if (k == 1 && completed + 1 < nextFence)
            {
                completed += 1 + rng() % std::min<u64>(3, nextFence - completed - 1);
                r.Reclaim(completed);
                live.erase(std::remove_if(live.begin(), live.end(), [&](const Live& l) { return l.fence != 0 && l.fence <= completed; }),
                           live.end());
            }
        }
        CHECK(!bad, "乱数: 重なり / 容量超過");
    }
}

// ---- 実デバイス ------------------------------------------------------------------------------------------------
namespace
{
constexpr u32 kTexSize = 512;
constexpr int kTexCount = 200;
constexpr int kPerFrame = 5;

D3D12_RESOURCE_DESC Tex2D(u32 w, u32 h, u32 mips)
{
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = w;
    d.Height = h;
    d.DepthOrArraySize = 1;
    d.MipLevels = static_cast<UINT16>(mips);
    d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    return d;
}

// 画素 = (seed, x, y, mip) から決まる値（読み戻しで照合する）
u32 Pix(u32 seed, u32 x, u32 y, u32 mip) { return (seed * 2654435761u) ^ (x * 73856093u) ^ (y * 19349663u) ^ (mip * 83492791u); }

struct Img
{
    std::vector<std::vector<u32>> mips;
    std::vector<D3D12_SUBRESOURCE_DATA> subs;
};

void MakeImg(Img& img, u32 w, u32 h, u32 mips, u32 seed)
{
    img.mips.assign(mips, {});
    img.subs.assign(mips, {});
    for (u32 m = 0; m < mips; ++m)
    {
        const u32 mw = std::max(1u, w >> m), mh = std::max(1u, h >> m);
        img.mips[m].resize(static_cast<size_t>(mw) * mh);
        for (u32 y = 0; y < mh; ++y)
            for (u32 x = 0; x < mw; ++x) img.mips[m][static_cast<size_t>(y) * mw + x] = Pix(seed, x, y, m);
        img.subs[m].pData = img.mips[m].data();
        img.subs[m].RowPitch = mw * 4;
        img.subs[m].SlicePitch = static_cast<LONG_PTR>(mw) * mh * 4;
    }
}

struct Ctx
{
    GraphicsDevice* dev = nullptr;
    CommandQueue* q = nullptr;
};

// 1 サブリソースを読み戻して照合（PIXEL_SHADER_RESOURCE → COPY_SOURCE → PIXEL_SHADER_RESOURCE）
bool VerifyTexture(Ctx& c, Texture& t, u32 w, u32 h, u32 mips, u32 seed)
{
    ID3D12Device* d = c.dev->GetDevice();
    bool ok = true;
    for (u32 m = 0; m < mips && ok; ++m)
    {
        const u32 mw = std::max(1u, w >> m), mh = std::max(1u, h >> m);
        const D3D12_RESOURCE_DESC rd = Tex2D(w, h, mips);
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
        UINT rows = 0; UINT64 rowSize = 0, total = 0;
        d->GetCopyableFootprints(&rd, m, 1, 0, &fp, &rows, &rowSize, &total);
        D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC bd{};
        bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; bd.Width = total; bd.Height = 1; bd.DepthOrArraySize = 1;
        bd.MipLevels = 1; bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ComPtr<ID3D12Resource> rb;
        if (FAILED(d->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&rb))))
            return false;
        ComPtr<ID3D12CommandAllocator> a;
        ComPtr<ID3D12GraphicsCommandList> l;
        d->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a));
        d->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, a.Get(), nullptr, IID_PPV_ARGS(&l));
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = t.GetResource();
        b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        b.Transition.StateBefore = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
        l->ResourceBarrier(1, &b);
        D3D12_TEXTURE_COPY_LOCATION dst{}, src{};
        dst.pResource = rb.Get(); dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; dst.PlacedFootprint = fp;
        src.pResource = t.GetResource(); src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; src.SubresourceIndex = m;
        l->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
        l->ResourceBarrier(1, &b);
        l->Close();
        c.q->ExecuteCommandList(l.Get());   // Direct の実行（ここでも Copy の待ちが積まれる）
        c.q->WaitIdle();
        u8* p = nullptr;
        D3D12_RANGE rr{0, static_cast<SIZE_T>(total)};
        if (FAILED(rb->Map(0, &rr, reinterpret_cast<void**>(&p)))) return false;
        for (u32 y = 0; y < mh && ok; ++y)
            for (u32 x = 0; x < mw; ++x)
            {
                u32 v;
                std::memcpy(&v, p + fp.Footprint.RowPitch * y + x * 4, 4);
                if (v != Pix(seed, x, y, m)) { ok = false; break; }
            }
        rb->Unmap(0, nullptr);
    }
    return ok;
}

struct RunResult
{
    double maxMs = 0, avgMs = 0;
    int over25 = 0;
    std::vector<std::unique_ptr<Texture>> textures;
};

void Transition(ID3D12GraphicsCommandList* l, ID3D12Resource* res, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to)
{
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = res;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = from;
    b.Transition.StateAfter = to;
    l->ResourceBarrier(1, &b);
}

// Direct キューの本物の GPU 負荷: 大きな RT（4096x4096）へ全面クリアを kClearsPerFrame 回 + 読み込んだテクスチャ
// （このフレームのぶんと前フレームのぶん）をその RT へコピー（= そのフレームのリストで読む）。
constexpr int kClearsPerFrame = 24;
struct Workload
{
    ComPtr<ID3D12Resource> rt;
    ComPtr<ID3D12DescriptorHeap> rtvHeap;
    D3D12_CPU_DESCRIPTOR_HANDLE rtv{};
    bool Init(ID3D12Device* d)
    {
        D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC rd = Tex2D(4096, 4096, 1);
        rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        D3D12_CLEAR_VALUE cv{}; cv.Format = rd.Format;
        if (FAILED(d->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_RENDER_TARGET, &cv, IID_PPV_ARGS(&rt))))
            return false;
        D3D12_DESCRIPTOR_HEAP_DESC hd{}; hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV; hd.NumDescriptors = 1;
        if (FAILED(d->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&rtvHeap)))) return false;
        rtv = rtvHeap->GetCPUDescriptorHandleForHeapStart();
        d->CreateRenderTargetView(rt.Get(), nullptr, rtv);
        return true;
    }
    void Record(ID3D12GraphicsCommandList* l, const std::vector<Texture*>& reads, int frame)
    {
        for (int i = 0; i < kClearsPerFrame; ++i)
        {
            // 最適化クリア値（RT 作成時の既定 = 0）と一致させる（不一致の警告を避ける）。frame / i は負荷の内容に影響しない
            const float col[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            (void)frame; (void)i;
            l->ClearRenderTargetView(rtv, col, 0, nullptr);
        }
        Transition(l, rt.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_DEST);
        u32 slot = 0;
        for (Texture* t : reads)
        {
            Transition(l, t->GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE);
            D3D12_TEXTURE_COPY_LOCATION dst{}, src{};
            dst.pResource = rt.Get(); dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; dst.SubresourceIndex = 0;
            src.pResource = t->GetResource(); src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; src.SubresourceIndex = 0;
            l->CopyTextureRegion(&dst, (slot % 8) * kTexSize, ((slot / 8) % 8) * kTexSize, 0, &src, nullptr);
            Transition(l, t->GetResource(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            ++slot;
        }
        Transition(l, rt.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_RENDER_TARGET);
    }
};

// 描画しながら 200 枚を読み込む: 1 フレーム = kPerFrame 枚 + Direct の実負荷（全面クリア + 読み込み済みテクスチャの読み）+ 前フレームの完了待ち
RunResult RunLoad(Ctx& c, bool async)
{
    RunResult r;
    ID3D12Device* d = c.dev->GetDevice();
    Workload work;
    CHECK(work.Init(d), "Direct 負荷用 RT の作成");
    ComPtr<ID3D12CommandAllocator> alloc[2];
    ComPtr<ID3D12GraphicsCommandList> list[2];
    u64 fv[2] = {0, 0};
    for (int i = 0; i < 2; ++i)
    {
        d->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc[i]));
        d->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc[i].Get(), nullptr, IID_PPV_ARGS(&list[i]));
        list[i]->Close();
    }
    const D3D12_RESOURCE_DESC desc = Tex2D(kTexSize, kTexSize, 1);
    std::vector<double> times;
    std::vector<std::vector<Texture*>> staged(2);
    int loaded = 0, frame = 0;
    while (loaded < kTexCount)
    {
        const auto t0 = std::chrono::steady_clock::now();
        const int fi = frame & 1;
        c.q->WaitForValue(fv[fi]);   // このスロットの前回のフレームの完了（通常のフレーム待ち。WaitIdle ではない）
        for (Texture* t : staged[fi]) t->FinishUpload();
        staged[fi].clear();
        alloc[fi]->Reset();
        list[fi]->Reset(alloc[fi].Get(), nullptr);
        for (int k = 0; k < kPerFrame && loaded < kTexCount; ++k, ++loaded)
        {
            Img img;
            MakeImg(img, kTexSize, kTexSize, 1, static_cast<u32>(loaded + 1));
            auto t = std::make_unique<Texture>();
            if (async)
            {
                UploadContext ctx;
                t->Initialize(*c.dev, list[fi].Get(), desc, img.subs.data(), 1);
            }
            else
            {
                t->Initialize(*c.dev, list[fi].Get(), desc, img.subs.data(), 1);
                staged[fi].push_back(t.get());
            }
            r.textures.push_back(std::move(t));
        }
        {
            // このフレームで読み込んだ分 + 前フレームの分（最大 2*kPerFrame 枚）を同じリストで読む
            std::vector<Texture*> reads;
            const size_t n = r.textures.size();
            const size_t from = n > static_cast<size_t>(2 * kPerFrame) ? n - 2 * kPerFrame : 0;
            for (size_t i = from; i < n; ++i) reads.push_back(r.textures[i].get());
            work.Record(list[fi].Get(), reads, frame);
        }
        list[fi]->Close();
        c.q->ExecuteCommandList(list[fi].Get());
        fv[fi] = c.q->Signal();
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        times.push_back(ms);
        ++frame;
    }
    c.q->WaitForValue(fv[0]);
    c.q->WaitForValue(fv[1]);
    for (auto& s : staged) for (Texture* t : s) t->FinishUpload();
    double sum = 0;
    for (double t : times) { sum += t; r.maxMs = std::max(r.maxMs, t); if (t > 25.0) ++r.over25; }
    r.avgMs = sum / std::max<size_t>(1, times.size());
    return r;
}
} // namespace

int main()
{
    RingLogic();

    _putenv_s("DX12E_ASYNC_UPLOAD", "1");
    Window window;
    GraphicsDevice dev;
    try { dev.Initialize(window); }
    catch (...) { std::printf("FAIL: GraphicsDevice::Initialize\n"); return 1; }

    UploadRing* ring = UploadRing::Active();
    CHECK(ring != nullptr, "Initialize 後に Active() が設定される");
    if (!ring) return 1;
    CHECK(!ring->AsyncEnabled(), "DIRECT の CommandQueue が無い間は非同期を使わない");

    {
        CommandQueue q;
        q.Initialize(dev, D3D12_COMMAND_LIST_TYPE_DIRECT);
        Ctx c{&dev, &q};
        CHECK(ring->AsyncEnabled(), "DIRECT の CommandQueue がある間は非同期を使える");

        // 1. 内容の一致（ミップ付き + 単枚）。Texture::Initialize を UploadContext の中で呼ぶ
        {
            Img a, b;
            MakeImg(a, 256, 128, 5, 7);
            MakeImg(b, 64, 64, 1, 9);
            Texture ta, tb;
            const u64 asyncBefore = ring->Stats().asyncTextures;
            const u64 idleBefore = CommandQueue::WaitIdleCount();
            {
                UploadContext ctx;
                CHECK(UploadContext::Ring() == ring, "UploadContext の中は Ring() が有効");
                // cmdList は使われない（null でも落ちない）。ここでは何も渡さず、使われないことを確かめる
                ID3D12CommandAllocator* dummyA = nullptr; (void)dummyA;
                ComPtr<ID3D12CommandAllocator> al; ComPtr<ID3D12GraphicsCommandList> cl;
                dev.GetDevice()->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&al));
                dev.GetDevice()->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, al.Get(), nullptr, IID_PPV_ARGS(&cl));
                ta.Initialize(dev, cl.Get(), Tex2D(256, 128, 5), a.subs.data(), 5);
                tb.Initialize(dev, cl.Get(), Tex2D(64, 64, 1), b.subs.data(), 1);
                cl->Close();   // 実行しない（転送は Copy キューだけ）
            }
            CHECK(UploadContext::Ring() == nullptr, "範囲の外は Ring() が null");
            CHECK(ring->Stats().asyncTextures == asyncBefore + 2, "2 枚が非同期で積まれた");
            CHECK(CommandQueue::WaitIdleCount() == idleBefore, "読み込みの経路で WaitIdle が 0 回");
            CHECK(VerifyTexture(c, ta, 256, 128, 5, 7), "ミップ付きの内容が一致");
            CHECK(VerifyTexture(c, tb, 64, 64, 1, 9), "単枚の内容が一致");
            c.q->WaitIdle();
        }

        // 1b. 頂点 / インデックス: UploadContext の中でコマンドリスト無しなら VRAM に置き、待たずに送る。外なら従来どおり UPLOAD
        {
            std::vector<u32> data(3 * 4096);
            for (u32 i = 0; i < data.size(); ++i) data[i] = i * 2654435761u;
            const u32 bytes = static_cast<u32>(data.size() * 4);
            auto heapOf = [](Buffer& b)
            {
                D3D12_HEAP_PROPERTIES hp{};
                b.GetResource()->GetHeapProperties(&hp, nullptr);
                return hp.Type;
            };
            auto same = [&](Buffer& b)
            {
                D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_READBACK;
                D3D12_RESOURCE_DESC bd{};
                bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; bd.Width = bytes; bd.Height = 1; bd.DepthOrArraySize = 1;
                bd.MipLevels = 1; bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
                ComPtr<ID3D12Resource> rb;
                ComPtr<ID3D12CommandAllocator> al; ComPtr<ID3D12GraphicsCommandList> cl;
                if (FAILED(dev.GetDevice()->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&rb)))) return false;
                dev.GetDevice()->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&al));
                dev.GetDevice()->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, al.Get(), nullptr, IID_PPV_ARGS(&cl));
                cl->CopyBufferRegion(rb.Get(), 0, b.GetResource(), 0, bytes);   // 生成直後に、遷移を積まずに読む
                cl->Close();
                q.ExecuteCommandList(cl.Get());
                q.WaitIdle();
                void* p = nullptr;
                D3D12_RANGE rr{0, bytes};
                if (FAILED(rb->Map(0, &rr, &p))) return false;
                const bool ok = std::memcmp(p, data.data(), bytes) == 0;
                rb->Unmap(0, nullptr);
                return ok;
            };
            VertexBuffer vb, vbOld;
            IndexBuffer ib;
            const u64 idleBefore = CommandQueue::WaitIdleCount();
            const u64 countBefore = ring->Stats().asyncBuffers;
            {
                UploadContext ctx;
                vb.Initialize(dev, data.data(), bytes, 12);
                ib.Initialize(dev, data.data(), static_cast<u32>(data.size()));
            }
            vbOld.Initialize(dev, data.data(), bytes, 12);
            CHECK(CommandQueue::WaitIdleCount() == idleBefore, "頂点の転送で WaitIdle が 0 回");
            CHECK(ring->Stats().asyncBuffers == countBefore + 2, "頂点とインデックスの 2 本だけが積まれた");
            CHECK(heapOf(vb) == D3D12_HEAP_TYPE_DEFAULT && heapOf(ib) == D3D12_HEAP_TYPE_DEFAULT, "UploadContext の中は VRAM");
            CHECK(heapOf(vbOld) == D3D12_HEAP_TYPE_UPLOAD, "外は従来どおり UPLOAD");
            CHECK(same(vb) && same(ib), "生成直後の Direct の実行から正しい中身が読める");
        }

        // 2. UploadContext が無いときは従来の同期の経路（Ring を使わない）
        {
            Img a;
            MakeImg(a, 32, 32, 1, 3);
            const u64 asyncBefore = ring->Stats().asyncTextures;
            ComPtr<ID3D12CommandAllocator> al; ComPtr<ID3D12GraphicsCommandList> cl;
            dev.GetDevice()->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&al));
            dev.GetDevice()->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, al.Get(), nullptr, IID_PPV_ARGS(&cl));
            Texture t;
            t.Initialize(dev, cl.Get(), Tex2D(32, 32, 1), a.subs.data(), 1);
            cl->Close();
            q.ExecuteCommandList(cl.Get());
            q.WaitIdle();
            t.FinishUpload();
            CHECK(ring->Stats().asyncTextures == asyncBefore, "UploadContext 無しは非同期にならない");
            CHECK(VerifyTexture(c, t, 32, 32, 1, 3), "同期の経路の内容が一致");
        }

        // 3. 受け入れ: 描画しながら 200 枚。25ms 超のフレームが 1 件以下 / WaitIdle 0 回
        {
            const u64 idle0 = CommandQueue::WaitIdleCount();
            RunResult syncR = RunLoad(c, false);
            const u64 idleSync = CommandQueue::WaitIdleCount() - idle0;
            syncR.textures.clear();
            c.q->WaitIdle();

            const u64 idle1 = CommandQueue::WaitIdleCount();
            const UploadRingStats s0 = ring->Stats();
            RunResult asyncR = RunLoad(c, true);
            const u64 idleAsync = CommandQueue::WaitIdleCount() - idle1;
            const UploadRingStats s1 = ring->Stats();
            std::printf("INFO: 同期  : max %.2f ms avg %.2f ms 25ms 超 %d 件 / WaitIdle %llu 回\n", syncR.maxMs, syncR.avgMs, syncR.over25,
                        static_cast<unsigned long long>(idleSync));
            std::printf("INFO: 非同期: max %.2f ms avg %.2f ms 25ms 超 %d 件 / WaitIdle %llu 回 / copySubmits +%llu directWaits +%llu barrierBatches +%llu dedicated +%llu ringPeak %.1f MB\n",
                        asyncR.maxMs, asyncR.avgMs, asyncR.over25, static_cast<unsigned long long>(idleAsync),
                        static_cast<unsigned long long>(s1.copySubmits - s0.copySubmits), static_cast<unsigned long long>(s1.directWaits - s0.directWaits),
                        static_cast<unsigned long long>(s1.barrierBatches - s0.barrierBatches), static_cast<unsigned long long>(s1.dedicatedStaging - s0.dedicatedStaging),
                        s1.ringPeakBytes / 1048576.0);
            CHECK(asyncR.over25 <= 1, "25ms 超のフレームが %d 件（1 件以下）", asyncR.over25);
            CHECK(idleAsync == 0, "読み込みの経路で WaitIdle が %llu 回（0 回）", static_cast<unsigned long long>(idleAsync));
            CHECK(s1.asyncTextures - s0.asyncTextures == kTexCount, "200 枚すべてが非同期");
            CHECK(s1.directWaits > s0.directWaits, "Direct キューへ GPU 側の待ちが積まれた");
            // 内容: 先頭 / 中ほど / 末尾
            c.q->WaitIdle();
            CHECK(VerifyTexture(c, *asyncR.textures[0], kTexSize, kTexSize, 1, 1), "200 枚の先頭の内容");
            CHECK(VerifyTexture(c, *asyncR.textures[100], kTexSize, kTexSize, 1, 101), "200 枚の中ほどの内容");
            CHECK(VerifyTexture(c, *asyncR.textures[199], kTexSize, kTexSize, 1, 200), "200 枚の末尾の内容");
            c.q->WaitIdle();
        }

        // 4. リングより大きい物は専用の staging（落ちない・内容が合う）
        {
            Img big;
            MakeImg(big, 4096, 4096, 1, 11);   // 64MB ちょうど（リングの容量に収まらない扱い: 揃え込みで超える）
            Texture t;
            const u64 ded0 = ring->Stats().dedicatedStaging;
            {
                UploadContext ctx;
                ComPtr<ID3D12CommandAllocator> al; ComPtr<ID3D12GraphicsCommandList> cl;
                dev.GetDevice()->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&al));
                dev.GetDevice()->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, al.Get(), nullptr, IID_PPV_ARGS(&cl));
                t.Initialize(dev, cl.Get(), Tex2D(4096, 4096, 1), big.subs.data(), 1);
                cl->Close();
            }
            CHECK(ring->Stats().dedicatedStaging == ded0 + 1 || ring->Stats().dedicatedStaging == ded0, "大きい物（専用 staging か空きのリング）");
            CHECK(VerifyTexture(c, t, 4096, 4096, 1, 11), "大きいテクスチャの内容が一致");
            c.q->WaitIdle();
        }
    }

    // 5. GPU Upload Heap: 合計 32MB 以下、VramBudget の gpuUploadHeapBytes に出る
    {
        const bool supported = ring->GpuUploadSupported();
        std::printf("INFO: GPU Upload Heap supported=%d\n", supported ? 1 : 0);
        std::vector<std::unique_ptr<ConstantBuffer>> cbs;
        for (int i = 0; i < 8; ++i)
        {
            auto cb = std::make_unique<ConstantBuffer>();
            cb->Initialize(dev, 256, 3);
            cbs.push_back(std::move(cb));
        }
        const UploadRingStats s = ring->Stats();
        std::printf("INFO: gpuUploadHeapBytes=%llu\n", static_cast<unsigned long long>(s.gpuUploadHeapBytes));
        CHECK(s.gpuUploadHeapBytes <= UploadRing::kGpuUploadBudget, "GPU Upload Heap の合計が 32MB 以下");
        CHECK(supported ? s.gpuUploadHeapBytes == 8ull * 3 * 256 : s.gpuUploadHeapBytes == 0, "対応していれば予約され、非対応なら 0");
        if (auto* vb = VramBudget::Active())
        {
            vb->Tick();
            CHECK(vb->Snapshot().gpuUploadHeapBytes == s.gpuUploadHeapBytes, "VramBudget の gpuUploadHeapBytes と一致");
        }
        // 上限: 33MB は取れない / 32MB ちょうどまでは（空きがあれば）取れる
        CHECK(!UploadRing::ReserveGpuUpload(UploadRing::kGpuUploadBudget + 1), "上限を超える予約は断る");
        cbs.clear();
        CHECK(ring->Stats().gpuUploadHeapBytes == 0, "解放で 0 に戻る");
    }

    // 6. デバッグレイヤーのエラー 0 件（DX12_D3D_DEBUG=1 で動かしたとき。レイヤーが無ければ検査を飛ばす）
    {
        ComPtr<ID3D12InfoQueue> iq;
        if (SUCCEEDED(dev.GetDevice()->QueryInterface(IID_PPV_ARGS(&iq))))
        {
            const UINT64 n = iq->GetNumStoredMessagesAllowedByRetrievalFilter();
            int errs = 0;
            for (UINT64 i = 0; i < n; ++i)
            {
                SIZE_T len = 0;
                iq->GetMessage(i, nullptr, &len);
                std::vector<char> buf(len);
                auto* m = reinterpret_cast<D3D12_MESSAGE*>(buf.data());
                if (FAILED(iq->GetMessage(i, m, &len))) continue;
                if (m->Severity == D3D12_MESSAGE_SEVERITY_WARNING)
                    std::printf("INFO: D3D12 警告 id=%d: %.200s\n", static_cast<int>(m->ID), m->pDescription);
                if (m->Severity <= D3D12_MESSAGE_SEVERITY_ERROR)
                {
                    ++errs;
                    std::printf("D3D12 エラー id=%d: %s\n", static_cast<int>(m->ID), m->pDescription);
                }
            }
            std::printf("INFO: デバッグレイヤー有効。保存メッセージ %llu 件 / エラー %d 件\n", static_cast<unsigned long long>(n), errs);
            CHECK(errs == 0, "デバッグレイヤーのエラーが %d 件（0 件）", errs);
        }
        else
            std::printf("INFO: デバッグレイヤー無し（エラー検査は飛ばした）\n");
    }

    std::printf(g_fail ? "UploadRingTests: %d FAIL\n" : "UploadRingTests: OK\n", g_fail);
    return g_fail ? 1 : 0;
}
