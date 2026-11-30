// UnoFX グローバルソートの GPU 試験（W2-D2 / VFX-04b）。窓なしの D3D12 デバイスで、本番と同じルートシグネチャ・同じ計画（VfxSortGpu.h）・同じ .cso で
//   重複キーを含む乱数の列を並べて読み戻し、std::sort の結果と一致することを確かめる（件数 1 / 2,047 / 2,049 / 40,000 / 65,536）。
//   詰め物（0xFFFFFFFF）が末尾へ来ること、CSSortArgs の DRAW の引数（頂点 6、インスタンス = 件数）と件数のリセットも見る。
//   64k 件のソートの GPU 時間をタイムスタンプで測って出力する（受け入れ: 0.12ms 以下。DX12E_TEST_SORT_BUDGET_MS で上書き、既定 0.12）。
//   GPU が無い / .cso が無い環境（CI）では「SKIP」を出して 0 で終わる。環境変数: DX12E_TEST_D3D_DEBUG=1（デバッグレイヤ。DX12E_TEST_D3D_GBV=1 で GPU ベース検証）。警告 / エラーが 1 件でもあれば失敗。
#include "renderer/vfx/VfxSortGpu.h"

#include <Windows.h>
#include <directx/d3d12.h>
#include <directx/d3d12sdklayers.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <vector>

using namespace dx12e;
using namespace dx12e::vfx;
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
double EnvDouble(const char* name, double def)
{
    char* buf = nullptr; size_t len = 0;
    double v = def;
    if (_dupenv_s(&buf, &len, name) == 0 && buf) v = std::atof(buf);
    std::free(buf);
    return v;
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
    std::wstring adapterName;
    ComPtr<ID3D12InfoQueue> info;

    bool Init()
    {
        if (EnvSet("DX12E_TEST_D3D_DEBUG"))
        {
            ComPtr<ID3D12Debug> dbg;
            if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&dbg))))
            {
                dbg->EnableDebugLayer();
                ComPtr<ID3D12Debug1> dbg1;
                if (EnvSet("DX12E_TEST_D3D_GBV") && SUCCEEDED(dbg.As(&dbg1))) dbg1->SetEnableGPUBasedValidation(TRUE);
            }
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
            adapterName = d.Description;
            break;
        }
        if (!dev) return false;
        if (EnvSet("DX12E_TEST_D3D_DEBUG")) dev.As(&info);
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
    u64 MessageCount()
    {
        if (!info) return 0;
        const UINT64 n = info->GetNumStoredMessages();
        UINT64 bad = 0;
        for (UINT64 i = 0; i < n; ++i)
        {
            SIZE_T len = 0;
            info->GetMessage(i, nullptr, &len);
            std::vector<uint8_t> buf(len);
            auto* m = reinterpret_cast<D3D12_MESSAGE*>(buf.data());
            if (SUCCEEDED(info->GetMessage(i, m, &len)))
            {
                std::printf("  [d3d12 sev=%d id=%d] %s\n", static_cast<int>(m->Severity), static_cast<int>(m->ID), m->pDescription);
                if (m->Severity <= D3D12_MESSAGE_SEVERITY_WARNING) ++bad;
            }
        }
        return bad;
    }
};

ComPtr<ID3D12Resource> MakeBuf(Gpu& g, u64 bytes, D3D12_HEAP_TYPE type, D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE)
{
    D3D12_HEAP_PROPERTIES hp{}; hp.Type = type;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; rd.Width = std::max<u64>(bytes, 256); rd.Height = 1; rd.DepthOrArraySize = 1;
    rd.MipLevels = 1; rd.SampleDesc = {1, 0}; rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR; rd.Flags = flags;
    const D3D12_RESOURCE_STATES st = type == D3D12_HEAP_TYPE_UPLOAD ? D3D12_RESOURCE_STATE_GENERIC_READ
                                   : type == D3D12_HEAP_TYPE_READBACK ? D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_COMMON;
    ComPtr<ID3D12Resource> r;
    g.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, st, nullptr, IID_PPV_ARGS(&r));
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

bool LoadCso(const std::wstring& dir, const wchar_t* name, std::vector<char>& out)
{
    std::ifstream f(dir + name, std::ios::binary);
    if (!f) return false;
    out.assign((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return !out.empty();
}

struct SortRig
{
    ComPtr<ID3D12RootSignature> rs;
    ComPtr<ID3D12PipelineState> pso[kSortPsoCount];
    ComPtr<ID3D12Resource> dummyInst, dummyPool, dummyView;   // 使わないが、束ねておく（GBV の未束縛を避ける）
};

bool MakeRig(Gpu& g, const std::wstring& dir, SortRig& rig)
{
    static const wchar_t* names[kSortPsoCount] = { L"VfxSortKeys_CS.cso", L"VfxSortLocal_CS.cso", L"VfxSortGlobal_CS.cso", L"VfxSortMerge_CS.cso", L"VfxSortArgs_CS.cso" };
    if (!CreateSortRootSignature(g.dev.Get(), rig.rs)) return false;
    for (u32 i = 0; i < kSortPsoCount; ++i)
    {
        std::vector<char> bc;
        if (!LoadCso(dir, names[i], bc)) { std::printf("SKIP vfx_sort_gpu_test: %ls が無い（Shaders ターゲットを先にビルド）\n", names[i]); return false; }
        D3D12_COMPUTE_PIPELINE_STATE_DESC pd{}; pd.pRootSignature = rig.rs.Get(); pd.CS = {bc.data(), bc.size()};
        if (FAILED(g.dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&rig.pso[i])))) return false;
    }
    rig.dummyInst = MakeBuf(g, 256, D3D12_HEAP_TYPE_UPLOAD);
    rig.dummyPool = MakeBuf(g, 256, D3D12_HEAP_TYPE_UPLOAD);
    rig.dummyView = MakeBuf(g, 256, D3D12_HEAP_TYPE_UPLOAD);
    return true;
}

// keys（count 件）を GPU で並べて読み戻す。N = SortCapacity(count)。戻り値: N 件（末尾は詰め物）。argsOut に CSSortArgs の結果（頂点, インスタンス, 0, 0）と、その後の件数
std::vector<SortKey> SortOnGpu(Gpu& g, SortRig& rig, const std::vector<SortKey>& keys, u32 argsOut[4], u32* countAfter, double* msPerSort = nullptr, u32 repeat = 1)
{
    const u32 count = static_cast<u32>(keys.size());
    const u32 N = SortCapacity(count);
    ComPtr<ID3D12Resource> upKeys = MakeBuf(g, u64(N) * 8, D3D12_HEAP_TYPE_UPLOAD);
    ComPtr<ID3D12Resource> upMeta = MakeBuf(g, kSortMetaBytes, D3D12_HEAP_TYPE_UPLOAD);
    {
        // 末尾（count..N）は古いごみを入れておく（Local が詰め物で上書きすること）
        std::vector<SortKey> init(N, SortKey{0x12345678u, 0x9ABCDEF0u});
        std::copy(keys.begin(), keys.end(), init.begin());
        void* m = nullptr; const D3D12_RANGE none{0, 0};
        upKeys->Map(0, &none, &m); std::memcpy(m, init.data(), u64(N) * 8); upKeys->Unmap(0, nullptr);
        u32 meta[8] = { count, 0, 0, 0, 0xDEADBEEFu, 0xDEADBEEFu, 0xDEADBEEFu, 0xDEADBEEFu };
        upMeta->Map(0, &none, &m); std::memcpy(m, meta, sizeof(meta)); upMeta->Unmap(0, nullptr);
    }
    ComPtr<ID3D12Resource> dKeys = MakeBuf(g, u64(kSortMax) * 8, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    ComPtr<ID3D12Resource> dMeta = MakeBuf(g, kSortMetaBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    ComPtr<ID3D12Resource> rbKeys = MakeBuf(g, u64(N) * 8, D3D12_HEAP_TYPE_READBACK);
    ComPtr<ID3D12Resource> rbMeta = MakeBuf(g, kSortMetaBytes, D3D12_HEAP_TYPE_READBACK);
    ComPtr<ID3D12Resource> rbTs;
    ComPtr<ID3D12QueryHeap> qh;
    if (msPerSort)
    {
        D3D12_QUERY_HEAP_DESC qd{}; qd.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP; qd.Count = 2;
        g.dev->CreateQueryHeap(&qd, IID_PPV_ARGS(&qh));
        rbTs = MakeBuf(g, 16, D3D12_HEAP_TYPE_READBACK);
    }
    ID3D12PipelineState* pso[kSortPsoCount];
    for (u32 i = 0; i < kSortPsoCount; ++i) pso[i] = rig.pso[i].Get();

    auto* c = g.Begin();
    Barrier(c, dKeys.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    Barrier(c, dMeta.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    c->CopyBufferRegion(dKeys.Get(), 0, upKeys.Get(), 0, u64(N) * 8);
    c->CopyBufferRegion(dMeta.Get(), 0, upMeta.Get(), 0, kSortMetaBytes);
    Barrier(c, dKeys.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    Barrier(c, dMeta.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    c->SetComputeRootSignature(rig.rs.Get());
    c->SetComputeRootShaderResourceView(kSortRootInst, rig.dummyInst->GetGPUVirtualAddress());
    c->SetComputeRootShaderResourceView(kSortRootPool, rig.dummyPool->GetGPUVirtualAddress());
    c->SetComputeRootUnorderedAccessView(kSortRootKeys, dKeys->GetGPUVirtualAddress());
    c->SetComputeRootUnorderedAccessView(kSortRootMeta, dMeta->GetGPUVirtualAddress());
    c->SetComputeRootConstantBufferView(kSortRootView, rig.dummyView->GetGPUVirtualAddress());
    if (qh) c->EndQuery(qh.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0);
    for (u32 r = 0; r < repeat; ++r) RecordBitonicPasses(c, pso, dKeys.Get(), N);   // 2 回目以降は並んだ列を並べ直す（Bitonic は列の値に依らず同じ仕事量）
    if (qh) c->EndQuery(qh.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 1);
    c->SetPipelineState(rig.pso[kPsoArgs].Get());
    SortCB cb{}; cb.a[0] = N;
    c->SetComputeRoot32BitConstants(kSortRootConsts, 8, &cb, 0);
    c->Dispatch(1, 1, 1);
    Barrier(c, dKeys.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    Barrier(c, dMeta.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    c->CopyBufferRegion(rbKeys.Get(), 0, dKeys.Get(), 0, u64(N) * 8);
    c->CopyBufferRegion(rbMeta.Get(), 0, dMeta.Get(), 0, kSortMetaBytes);
    if (qh) c->ResolveQueryData(qh.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, rbTs.Get(), 0);
    g.Submit();

    std::vector<SortKey> out(N);
    void* m = nullptr;
    rbKeys->Map(0, nullptr, &m); std::memcpy(out.data(), m, u64(N) * 8); rbKeys->Unmap(0, nullptr);
    u32 meta[8] = {};
    rbMeta->Map(0, nullptr, &m); std::memcpy(meta, m, sizeof(meta)); rbMeta->Unmap(0, nullptr);
    for (int i = 0; i < 4; ++i) argsOut[i] = meta[4 + i];
    if (countAfter) *countAfter = meta[0];
    if (msPerSort && qh)
    {
        UINT64 ts[2] = {};
        rbTs->Map(0, nullptr, &m); std::memcpy(ts, m, sizeof(ts)); rbTs->Unmap(0, nullptr);
        UINT64 freq = 0; g.q->GetTimestampFrequency(&freq);
        *msPerSort = double(ts[1] - ts[0]) / double(freq) * 1000.0 / double(repeat);
    }
    return out;
}

std::vector<SortKey> MakeKeys(u32 n, u32 seed, bool manyDup)
{
    std::mt19937 rng(seed);
    std::vector<SortKey> k(n);
    for (u32 i = 0; i < n; ++i)
    {
        if (manyDup) k[i] = { (rng() % 5u) << 28, rng() % 7u };
        else k[i] = { rng(), rng() };
        if (rng() % 11u == 0u && i > 0) k[i] = k[rng() % i];   // 完全に同じキーも混ぜる
    }
    return k;
}

void RunSortCases(Gpu& g, SortRig& rig)
{
    for (u32 n : { 1u, 2u, 2047u, 2048u, 2049u, 4097u, 40000u, 65536u })
    {
        for (int variant = 0; variant < 2; ++variant)
        {
            std::vector<SortKey> keys = MakeKeys(n, 100u + n + variant, variant == 1);
            u32 args[4] = {}; u32 countAfter = 99;
            const std::vector<SortKey> got = SortOnGpu(g, rig, keys, args, &countAfter);
            std::vector<SortKey> expect = keys;
            std::sort(expect.begin(), expect.end(), SortKeyLess);
            const u32 N = SortCapacity(n);
            CHECK(got.size() == N);
            bool same = true;
            for (u32 i = 0; i < n && same; ++i) same = (got[i] == expect[i]);
            CHECK(same);
            bool padOk = true;
            for (u32 i = n; i < N && padOk; ++i) padOk = (got[i] == kSortPad);
            CHECK(padOk);
            // CSSortArgs: DRAW の引数 = {頂点 6, インスタンス = 件数, 0, 0}。件数は次のフレームのために 0 へ戻る
            CHECK(args[0] == 6u && args[1] == n && args[2] == 0u && args[3] == 0u);
            CHECK(countAfter == 0u);
            if (!same || !padOk) std::printf("  (n=%u variant=%d)\n", n, variant);
        }
    }
}
} // namespace

int main(int argc, char** argv)
{
    (void)argc; (void)argv;
#ifdef DX12E_SHADER_DIR
    const std::wstring shaderDir = std::wstring(L"" DX12E_SHADER_DIR);
#else
    const std::wstring shaderDir = L"";
#endif
    Gpu g;
    if (!g.Init()) { std::printf("SKIP vfx_sort_gpu_test: D3D12 デバイスを作れない\n"); return 0; }
    std::wprintf(L"vfx_sort_gpu_test: adapter = %ls\n", g.adapterName.c_str());
    SortRig rig;
    if (!MakeRig(g, shaderDir, rig)) return 0;

    RunSortCases(g, rig);

    // 性能（64k 件。Keys の追記は含めない。並べ替えの 21 回の dispatch だけ）。最初の 1 回はウォームアップ
    {
        std::vector<SortKey> keys = MakeKeys(65536, 5, false);
        u32 args[4] = {};
        double warm = 0.0, ms = 0.0;
        SortOnGpu(g, rig, keys, args, nullptr, &warm, 8);
        SortOnGpu(g, rig, keys, args, nullptr, &ms, 64);
        const double budget = EnvDouble("DX12E_TEST_SORT_BUDGET_MS", 0.12);
        std::printf("vfx_sort_gpu_test: sort 64k = %.4f ms/sort (budget %.2f ms, warmup %.4f)\n", ms, budget, warm);
        // デバッグレイヤ / GBV 下は遅いので、時間の検査は通常の実行（環境変数なし）でだけ行う
        if (!EnvSet("DX12E_TEST_D3D_DEBUG")) CHECK(ms > 0.0 && ms <= budget);
    }

    if (g.info)
    {
        const u64 bad = g.MessageCount();
        CHECK(bad == 0);
    }
    std::printf("vfx_sort_gpu_test: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
