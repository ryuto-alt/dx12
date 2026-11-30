// BarrierBatchTests（gpu）: W2-CF2。
//   ・純ロジック: legacy の状態 <-> Enhanced の sync / access の写像、テクスチャ layout の写像。
//   ・実デバイス: 同じ呼び出し列を Enhanced の経路と legacy（forceLegacy）の経路で実行し、コピー結果が一致すること、
//     API 呼び出しの数が数えられること、UAV バリアの重複 / 遷移との合流、デバッグレイヤーのエラーが 0 件であること。
#include <Windows.h>

#include <directx/d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "graphics/BarrierBatch.h"
#include "graphics/DeviceCaps.h"

using Microsoft::WRL::ComPtr;
using namespace dx12e;

static int g_fail = 0;
#define CHECK(cond, ...)                                  \
    do {                                                  \
        if (!(cond)) {                                    \
            std::printf("FAIL: " __VA_ARGS__);            \
            std::printf("\n");                            \
            ++g_fail;                                     \
        }                                                 \
    } while (0)

static void PureLogic()
{
    using B = BarrierBatch;
    // 状態 -> (sync, access) -> 状態 の往復
    const D3D12_RESOURCE_STATES states[] = {
        D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT,
        D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER,
        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,   // ピクセルだけの SRV は NON_PIXEL も含む状態へ広がる（バッファでは同じ意味）
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_INDEX_BUFFER};
    for (const D3D12_RESOURCE_STATES s : states)
    {
        D3D12_BARRIER_SYNC sy{};
        D3D12_BARRIER_ACCESS ac{};
        B::StateToSyncAccess(s, sy, ac);
        CHECK(B::AccessToState(ac, sy) == s, "状態 0x%X の往復が一致しない", static_cast<unsigned>(s));
    }
    D3D12_BARRIER_SYNC sy{};
    D3D12_BARRIER_ACCESS ac{};
    B::StateToSyncAccess(D3D12_RESOURCE_STATE_UNORDERED_ACCESS, sy, ac);
    CHECK(ac == D3D12_BARRIER_ACCESS_UNORDERED_ACCESS && (sy & D3D12_BARRIER_SYNC_ALL_SHADING), "UAV の写像");
    B::StateToSyncAccess(D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT, sy, ac);
    CHECK(ac == D3D12_BARRIER_ACCESS_INDIRECT_ARGUMENT && sy == D3D12_BARRIER_SYNC_EXECUTE_INDIRECT, "INDIRECT の写像");
    CHECK(B::AccessToState(D3D12_BARRIER_ACCESS_NO_ACCESS, D3D12_BARRIER_SYNC_NONE) == D3D12_RESOURCE_STATE_COMMON, "NO_ACCESS は COMMON");
    CHECK(B::AccessToState(D3D12_BARRIER_ACCESS_SHADER_RESOURCE, D3D12_BARRIER_SYNC_NON_PIXEL_SHADING) == D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, "SRV（非ピクセル）");
    CHECK(B::AccessToState(D3D12_BARRIER_ACCESS_SHADER_RESOURCE, D3D12_BARRIER_SYNC_PIXEL_SHADING)
              == (D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE), "SRV（ピクセル）は両方");
    CHECK(B::LayoutToState(D3D12_BARRIER_LAYOUT_RENDER_TARGET, D3D12_BARRIER_ACCESS_RENDER_TARGET, D3D12_BARRIER_SYNC_RENDER_TARGET) == D3D12_RESOURCE_STATE_RENDER_TARGET, "RT layout");
    CHECK(B::LayoutToState(D3D12_BARRIER_LAYOUT_UNORDERED_ACCESS, D3D12_BARRIER_ACCESS_UNORDERED_ACCESS, D3D12_BARRIER_SYNC_ALL_SHADING) == D3D12_RESOURCE_STATE_UNORDERED_ACCESS, "UAV layout");
    CHECK(B::LayoutToState(D3D12_BARRIER_LAYOUT_COMMON, D3D12_BARRIER_ACCESS_COMMON, D3D12_BARRIER_SYNC_ALL) == D3D12_RESOURCE_STATE_COMMON, "COMMON layout");
    CHECK(B::LayoutToState(D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_READ, D3D12_BARRIER_ACCESS_DEPTH_STENCIL_READ, D3D12_BARRIER_SYNC_DEPTH_STENCIL) == D3D12_RESOURCE_STATE_DEPTH_READ, "DSV read layout");

    // list が無い Batch は何もせず落ちない
    DeviceCaps none;
    BarrierBatch nb(nullptr, none);
    CHECK(!nb.IsEnhanced(), "list 無しは Enhanced ではない");
    nb.Uav(nullptr);
    nb.Flush();
}

struct Gpu
{
    ComPtr<ID3D12Device>              dev;
    ComPtr<ID3D12CommandQueue>        q;
    ComPtr<ID3D12CommandAllocator>    alloc;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence>               fence;
    UINT64                            fv = 0;
    ComPtr<ID3D12InfoQueue>           iq;
};

static ComPtr<ID3D12Resource> MakeBuf(ID3D12Device* d, UINT64 bytes, D3D12_HEAP_TYPE ht, D3D12_RESOURCE_FLAGS fl, D3D12_RESOURCE_STATES st)
{
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = ht;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; rd.Width = bytes; rd.Height = 1; rd.DepthOrArraySize = 1; rd.MipLevels = 1;
    rd.SampleDesc = {1, 0}; rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR; rd.Flags = fl;
    ComPtr<ID3D12Resource> r;
    d->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, st, nullptr, IID_PPV_ARGS(&r));
    return r;
}

static void Wait(Gpu& g)
{
    g.q->Signal(g.fence.Get(), ++g.fv);
    if (g.fence->GetCompletedValue() < g.fv)
    {
        HANDLE e = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        g.fence->SetEventOnCompletion(g.fv, e);
        WaitForSingleObject(e, 10000);
        CloseHandle(e);
    }
}

// 同じ呼び出し列を 1 つの経路で実行して、読み戻した値と統計を返す。
static bool RunSequence(Gpu& g, const DeviceCaps& caps, bool forceLegacy, std::vector<UINT>& result, BarrierBatch::Stats& st, bool& enhancedUsed)
{
    constexpr UINT N = 256;
    constexpr UINT64 bytes = N * 4;
    ComPtr<ID3D12Resource> up = MakeBuf(g.dev.Get(), bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
    ComPtr<ID3D12Resource> a = MakeBuf(g.dev.Get(), bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
    ComPtr<ID3D12Resource> b = MakeBuf(g.dev.Get(), bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
    ComPtr<ID3D12Resource> rb = MakeBuf(g.dev.Get(), bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
    if (!up || !a || !b || !rb) return false;
    void* m = nullptr;
    D3D12_RANGE none{0, 0};
    up->Map(0, &none, &m);
    for (UINT i = 0; i < N; ++i) static_cast<UINT*>(m)[i] = 0xC0DE0000u + i;
    up->Unmap(0, nullptr);

    g.alloc->Reset();
    g.list->Reset(g.alloc.Get(), nullptr);
    BarrierBatch::ResetStats();
    {
        BarrierBatch bb(g.list.Get(), caps, forceLegacy, BarrierBatch::Owner::Other);
        enhancedUsed = bb.IsEnhanced();
        g.list->CopyBufferRegion(a.Get(), 0, up.Get(), 0, bytes);                                   // COMMON -> COPY_DEST（暗黙の昇格）
        bb.BufferState(a.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);   // 1
        bb.Flush();
        g.list->CopyBufferRegion(b.Get(), 0, a.Get(), 0, bytes);                                    // b: COMMON -> COPY_DEST
        // a: COPY_SOURCE -> UAV と b: COPY_DEST -> COPY_SOURCE と UAV(全部) を 1 回の呼び出しへ。
        bb.BufferState(a.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        bb.BufferState(b.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
        bb.Uav(nullptr);
        bb.Uav(nullptr);        // 重複は足さない
        bb.Uav(a.Get());        // a の遷移が覆うので足さない
        CHECK(bb.Pending() == 3, "溜まった数は 3（重複と覆われた UAV は足さない）: %u", bb.Pending());
        bb.Flush();                                                                                    // 2
        g.list->CopyBufferRegion(rb.Get(), 0, b.Get(), 0, bytes);
        bb.Flush();                                                                                    // 空: 数えない
    }
    g.list->Close();
    ID3D12CommandList* ls[] = {g.list.Get()};
    g.q->ExecuteCommandLists(1, ls);
    Wait(g);
    st = BarrierBatch::GetStats(BarrierBatch::Owner::Other);

    result.assign(N, 0);
    D3D12_RANGE rr{0, bytes};
    void* p = nullptr;
    if (FAILED(rb->Map(0, &rr, &p))) return false;
    std::memcpy(result.data(), p, bytes);
    rb->Unmap(0, &none);
    return true;
}

int main()
{
    PureLogic();

    ComPtr<ID3D12Debug> dbg;
    char dbgEnv[8]{};
    size_t dbgLen = 0;
    const bool wantDebug = ::getenv_s(&dbgLen, dbgEnv, sizeof(dbgEnv), "DX12_D3D_DEBUG") == 0 && dbgLen > 1 && dbgEnv[0] == '1';
    if (wantDebug && SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&dbg)))) dbg->EnableDebugLayer();

    Gpu g;
    if (FAILED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&g.dev))))
    {
        std::printf("FAIL: D3D12CreateDevice\n");
        return 1;
    }
    if (wantDebug) g.dev.As(&g.iq);
    D3D12_COMMAND_QUEUE_DESC qd{};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    g.dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&g.q));
    g.dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&g.alloc));
    g.dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g.alloc.Get(), nullptr, IID_PPV_ARGS(&g.list));
    g.list->Close();
    g.dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g.fence));

    const DeviceCaps caps = QueryDeviceCaps(g.dev.Get());
    std::printf("enhancedBarriers=%d list7=%d\n", caps.enhancedBarriers ? 1 : 0, caps.list7 ? 1 : 0);

    std::vector<UINT> legacy, enh;
    BarrierBatch::Stats sl, se;
    bool eu = false;
    CHECK(RunSequence(g, caps, true, legacy, sl, eu), "legacy の実行");
    CHECK(!eu, "forceLegacy は legacy の経路");
    CHECK(sl.calls == 2, "legacy の API 呼び出しは 2 回 (%llu)", static_cast<unsigned long long>(sl.calls));
    CHECK(sl.barriers == 4, "legacy のバリア記述子は 4 (%llu)", static_cast<unsigned long long>(sl.barriers));   // 1 + 3
    for (UINT i = 0; i < legacy.size(); ++i)
        if (legacy[i] != 0xC0DE0000u + i) { CHECK(false, "legacy のコピー結果が違う [%u]", i); break; }

    if (caps.enhancedBarriers && caps.list7)
    {
        CHECK(RunSequence(g, caps, false, enh, se, eu), "Enhanced の実行");
        CHECK(eu, "既定は Enhanced の経路");
        CHECK(se.calls == 2, "Enhanced の API 呼び出しは 2 回 (%llu)", static_cast<unsigned long long>(se.calls));
        CHECK(se.barriers == 4, "Enhanced のバリア記述子は 4 (%llu)", static_cast<unsigned long long>(se.barriers));
        CHECK(enh == legacy, "Enhanced と legacy のコピー結果が一致しない");

        // グローバルの強制（--force-legacy-barriers）
        BarrierBatch::SetForceLegacyGlobal(true);
        CHECK(RunSequence(g, caps, false, enh, se, eu), "グローバル強制の実行");
        CHECK(!eu, "SetForceLegacyGlobal で legacy の経路");
        BarrierBatch::SetForceLegacyGlobal(false);
    }
    else
        std::printf("NOTE: Enhanced Barriers 非対応のため legacy の経路だけ確認\n");

    if (g.iq)
    {
        UINT64 errs = 0;
        const UINT64 n = g.iq->GetNumStoredMessages();
        for (UINT64 i = 0; i < n; ++i)
        {
            SIZE_T len = 0;
            g.iq->GetMessage(i, nullptr, &len);
            std::vector<char> buf(len);
            auto* msg = reinterpret_cast<D3D12_MESSAGE*>(buf.data());
            g.iq->GetMessage(i, msg, &len);
            if (msg->Severity <= D3D12_MESSAGE_SEVERITY_ERROR) { ++errs; std::printf("D3D12: %s\n", msg->pDescription); }
        }
        CHECK(errs == 0, "デバッグレイヤーのエラーが %llu 件", static_cast<unsigned long long>(errs));
    }

    if (g_fail == 0) std::printf("BarrierBatchTests: OK\n");
    return g_fail == 0 ? 0 : 1;
}
