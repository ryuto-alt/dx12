// PsoCacheTests（gpu）: W2-CF1。
//   ・鍵: シェーダのバイトコードの違いで変わる / ポインタ（バイトコードの置き場・RS のポインタ）が違っても同じ / 状態の違いで変わる。
//   ・ディスクのライブラリ: 1 回目は miss、保存して開き直すと hit（作成時間は 0）。
//   ・破損（切り詰め・乱数のバイト・ヘッダだけ）と UMD の版違いは、落ちずに空で作り直す。
//   ・事前生成（PrewarmAndWait / Capture）: 作った PSO が hit で返る。
#include <Windows.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>

#include <directx/d3d12.h>
#include <wrl/client.h>

#include "graphics/PsoCache.h"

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

static ComPtr<ID3DBlob> Compile(const char* src, const char* entry, const char* target)
{
    ComPtr<ID3DBlob> code, err;
    D3DCompile(src, std::strlen(src), nullptr, nullptr, nullptr, entry, target, 0, 0, &code, &err);
    return code;
}

struct Fixture
{
    ComPtr<ID3D12Device1> dev;
    ComPtr<ID3D12InfoQueue> iq;
    bool debugLayer = false;
    ComPtr<ID3D12RootSignature> rs;
    ComPtr<ID3D12RootSignature> rsUntagged;   // RootSignature::Initialize 以外で作った RS（blob のハッシュが付かない）
    ComPtr<ID3DBlob> vs, ps, vs2;
    std::vector<u8> vsCopy;   // 同じ中身の別のメモリ
    D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};

    bool Init()
    {
        {
            ComPtr<ID3D12Debug> dbg;   // デバッグレイヤー（無い環境では素通し）。ライブラリの誤用は InfoQueue のエラーになる
            if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&dbg)))) { dbg->EnableDebugLayer(); debugLayer = true; }
        }
        ComPtr<ID3D12Device> d;
        if (FAILED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&d)))) return false;
        d.As(&dev);
        if (!dev) return false;
        dev.As(&iq);
        D3D12_ROOT_SIGNATURE_DESC rd{};
        rd.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
        ComPtr<ID3DBlob> blob, err;
        if (FAILED(D3D12SerializeRootSignature(&rd, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err))) return false;
        if (FAILED(dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&rs)))) return false;
        PsoCacheTagRootSignature(rs.Get(), blob->GetBufferPointer(), blob->GetBufferSize());
        {
            // 同じ blob だとランタイムが同じ RS を返しうる（タグも共有）ので、別の blob（フラグ違い）で作る
            D3D12_ROOT_SIGNATURE_DESC rd2 = rd;
            rd2.Flags |= D3D12_ROOT_SIGNATURE_FLAG_DENY_HULL_SHADER_ROOT_ACCESS;
            ComPtr<ID3DBlob> blob2, err2;
            if (FAILED(D3D12SerializeRootSignature(&rd2, D3D_ROOT_SIGNATURE_VERSION_1, &blob2, &err2))) return false;
            if (FAILED(dev->CreateRootSignature(0, blob2->GetBufferPointer(), blob2->GetBufferSize(), IID_PPV_ARGS(&rsUntagged)))) return false;
        }
        vs = Compile("float4 main(float3 p:POSITION):SV_Position{return float4(p,1);}", "main", "vs_5_0");
        vs2 = Compile("float4 main(float3 p:POSITION):SV_Position{return float4(p*2,1);}", "main", "vs_5_0");
        ps = Compile("float4 main():SV_Target{return float4(1,0,0,1);}", "main", "ps_5_0");
        if (!vs || !vs2 || !ps) return false;
        vsCopy.assign(static_cast<u8*>(vs->GetBufferPointer()), static_cast<u8*>(vs->GetBufferPointer()) + vs->GetBufferSize());
        MakeDesc(vs.Get());
        return true;
    }
    void MakeDesc(ID3DBlob* v)
    {
        static const D3D12_INPUT_ELEMENT_DESC el[1] = { { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 } };
        desc = {};
        desc.pRootSignature = rs.Get();
        desc.VS = { v->GetBufferPointer(), v->GetBufferSize() };
        desc.PS = { ps->GetBufferPointer(), ps->GetBufferSize() };
        desc.InputLayout = { el, 1 };
        desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        desc.RasterizerState.DepthClipEnable = TRUE;
        desc.SampleMask = UINT_MAX;
        desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        desc.NumRenderTargets = 1;
        desc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
    }
};

static void KeyTests(Fixture& f)
{
    const u64 a = PsoCache::HashGraphics(f.desc);
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d2 = f.desc;
    d2.VS = { f.vsCopy.data(), f.vsCopy.size() };   // 別のメモリ・同じ中身
    CHECK(PsoCache::HashGraphics(d2) == a, "バイトコードの置き場所が違っても鍵は同じ");
    f.MakeDesc(f.vs2.Get());
    CHECK(PsoCache::HashGraphics(f.desc) != a, "バイトコードが違えば鍵が違う（ホットリロードで古い PSO を引かない）");
    f.MakeDesc(f.vs.Get());
    f.desc.RasterizerState.CullMode = D3D12_CULL_MODE_BACK;
    CHECK(PsoCache::HashGraphics(f.desc) != a, "状態が違えば鍵が違う");
    f.MakeDesc(f.vs.Get());
    CHECK(PsoCache::HashGraphics(f.desc) == a, "同じ desc は同じ鍵");
}

static std::filesystem::path TempFile(const char* leaf)
{
    auto dir = std::filesystem::temp_directory_path() / "dx12e_pso_cache_test";
    std::filesystem::create_directories(dir);
    return dir / leaf;
}

static void RoundTrip(Fixture& f)
{
    const auto file = TempFile("rt.plib");
    std::filesystem::remove(file);
    const AdapterKey key = PsoCache::QueryAdapterKey(f.dev.Get());
    {
        PsoCache c;
        if (!c.OpenFile(f.dev.Get(), file, key)) { std::printf("SKIP: PipelineLibrary 非対応\n"); return; }
        auto p1 = c.CreateGraphics(f.desc, "t");
        CHECK(p1, "1 回目の作成");
        CHECK(c.Stats().misses == 1 && c.Stats().hits == 0, "1 回目は miss");
        auto p2 = c.CreateGraphics(f.desc, "t");
        CHECK(p2, "同じ desc の 2 回目");
        CHECK(c.Stats().hits == 1, "2 回目は hit");
        CHECK(c.SerializeNow(), "保存できる");
    }
    {
        PsoCache c;
        CHECK(c.OpenFile(f.dev.Get(), file, key), "開き直せる");
        CHECK(c.Stats().loadedFromFile && !c.Stats().rebuilt, "既存のファイルを使う");
        auto p = c.CreateGraphics(f.desc, "t");
        CHECK(p, "開き直した後の取得");
        const PsoCacheStats s = c.Stats();
        CHECK(s.hits == 1 && s.misses == 0, "開き直すと全て hit（hits=%llu misses=%llu）", static_cast<unsigned long long>(s.hits), static_cast<unsigned long long>(s.misses));
        CHECK(s.HitRate() >= 0.95, "hit 率 95%% 以上");
    }
}

static void Corruption(Fixture& f)
{
    const auto file = TempFile("corrupt.plib");
    const AdapterKey key = PsoCache::QueryAdapterKey(f.dev.Get());
    auto makeGood = [&]
    {
        std::filesystem::remove(file);
        PsoCache c;
        if (!c.OpenFile(f.dev.Get(), file, key)) return false;
        c.CreateGraphics(f.desc, "t");
        return c.SerializeNow();
    };
    auto reopenOk = [&](const char* what, const AdapterKey& k)
    {
        PsoCache c;
        const bool ok = c.OpenFile(f.dev.Get(), file, k);
        CHECK(ok, "%s: 落ちずに開ける", what);
        CHECK(c.Stats().rebuilt, "%s: 作り直し扱い", what);
        CHECK(!c.Stats().loadedFromFile, "%s: 古い中身は使わない", what);
        auto p = c.CreateGraphics(f.desc, "t");
        CHECK(p, "%s: 作り直し後も PSO が作れる", what);
        CHECK(c.Stats().misses == 1, "%s: miss で作る", what);
    };
    if (!makeGood()) { std::printf("SKIP: 破損テスト（ライブラリ非対応）\n"); return; }
    const auto size = std::filesystem::file_size(file);
    std::filesystem::resize_file(file, size / 2);
    reopenOk("切り詰め", key);

    if (!makeGood()) return;
    {
        std::mt19937 rng(1234);
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        for (int i = 0; i < 4096; ++i) { const char c = static_cast<char>(rng()); out.write(&c, 1); }
    }
    reopenOk("乱数のバイト", key);

    if (!makeGood()) return;
    {
        std::fstream io(file, std::ios::binary | std::ios::in | std::ios::out);
        io.seekp(static_cast<std::streamoff>(size / 2));
        const char junk[16] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 };
        io.write(junk, sizeof(junk));
    }
    reopenOk("中身の 1 か所の書き換え", key);

    if (!makeGood()) return;
    AdapterKey other = key; other.umdVersion += 1;
    reopenOk("UMD の版違い", other);

    if (!makeGood()) return;
    {
        std::ofstream out(file, std::ios::binary | std::ios::trunc);   // 空ファイル
    }
    reopenOk("空ファイル", key);
}

static void Prewarm(Fixture& f)
{
    const auto file = TempFile("prewarm.plib");
    std::filesystem::remove(file);
    const AdapterKey key = PsoCache::QueryAdapterKey(f.dev.Get());
    PsoCache c;
    if (!c.OpenFile(f.dev.Get(), file, key)) { std::printf("SKIP: 事前生成（ライブラリ非対応）\n"); return; }
    PsoCache::BeginCapture();
    CHECK(PsoCache::CaptureGraphics(f.desc, "a"), "Capturing 中は記録する");
    f.MakeDesc(f.vs2.Get());
    PsoCache::CaptureGraphics(f.desc, "b");
    auto jobs = PsoCache::EndCapture();
    CHECK(!PsoCache::Capturing(), "EndCapture で戻る");
    CHECK(jobs.size() == 2, "2 本記録 (%zu)", jobs.size());
    f.MakeDesc(f.vs.Get());
    c.PrewarmAndWait(std::move(jobs), 2);
    CHECK(c.Stats().prewarmDone == 2, "2 本作る");
    const u64 missesAfterPrewarm = c.Stats().misses;
    auto p = c.CreateGraphics(f.desc, "a");
    CHECK(p, "先作りした PSO を受け取る");
    CHECK(c.Stats().misses == missesAfterPrewarm, "受け取りは miss ではない");
    // 非同期
    f.MakeDesc(f.vs.Get());
    f.desc.RasterizerState.CullMode = D3D12_CULL_MODE_FRONT;
    PsoCache::BeginCapture();
    PsoCache::CaptureGraphics(f.desc, "c");
    c.Prewarm(PsoCache::EndCapture());
    auto q = c.CreateGraphics(f.desc, "c");   // 横取り or 待ちのどちらでも PSO が返る
    CHECK(q, "非同期の先作り中に要っても返る");
}

// RS のハッシュが付いていない PSO は、ライブラリを通さず素通しで作る（鍵に RS が入らないので、保存も引きもしない）。
static void Untagged(Fixture& f)
{
    const auto file = TempFile("untagged.plib");
    std::filesystem::remove(file);
    PsoCache c;
    if (!c.OpenFile(f.dev.Get(), file, PsoCache::QueryAdapterKey(f.dev.Get()))) { std::printf("SKIP: untagged（ライブラリ非対応）\n"); return; }
    f.MakeDesc(f.vs.Get());
    f.desc.pRootSignature = f.rsUntagged.Get();
    CHECK(PsoCacheRootSignatureHash(f.rsUntagged.Get()) == 0, "未タグの RS のハッシュは 0");
    auto a = c.CreateGraphics(f.desc, "u");
    auto b = c.CreateGraphics(f.desc, "u");
    CHECK(a && b, "未タグの RS でも PSO は作れる");
    CHECK(c.Stats().hits == 0 && c.Stats().entries == 0, "未タグはライブラリへ入れない / 引かない（hits=%llu）", static_cast<unsigned long long>(c.Stats().hits));
    f.MakeDesc(f.vs.Get());
}

// --bench: ドライバのキャッシュが冷えた状態の PSO 作成を、直列と並列で比べる（ctest では走らない）。
//   ドライバのキャッシュのフォルダは消さない。代わりに「毎回違う定数を埋めたシェーダ」を使い、ドライバが初めて見るバイトコードにする。
static void Bench(Fixture& f)
{
    const int kN = 32;
    const unsigned salt = static_cast<unsigned>(GetTickCount64() & 0xFFFFF);
    auto makeJobs = [&](int phase)
    {
        std::vector<PrewarmJob> jobs;
        PsoCache::BeginCapture();
        for (int i = 0; i < kN; ++i)
        {
            char src[1024];
            std::snprintf(src, sizeof(src),
                "float4 main(float4 p:SV_Position):SV_Target{float x=p.x*%d.%d;float4 r=0;"
                "[loop]for(int i=0;i<64;++i){x=sin(x*1.37+i)+cos(x*0.71)*%d.0;r+=float4(x,x*2,x*3,x*4)*rcp(1+abs(x));}return r;}",
                static_cast<int>(salt % 97) + i + phase * 1000, i, static_cast<int>(salt % 13) + i);
            ComPtr<ID3DBlob> ps = Compile(src, "main", "ps_5_0");
            if (!ps) { std::printf("BENCH: シェーダのコンパイルに失敗\n%s\n", src); std::exit(1); }
            D3D12_GRAPHICS_PIPELINE_STATE_DESC d = f.desc;
            d.PS = { ps->GetBufferPointer(), ps->GetBufferSize() };
            PsoCache::CaptureGraphics(d, "bench");
        }
        auto j = PsoCache::EndCapture();
        return j;
    };
    for (int phase = 0; phase < 2; ++phase)
    {
        auto jobs = makeJobs(phase);
        const auto file = TempFile("bench.plib");
        std::filesystem::remove(file);
        PsoCache c;
        c.OpenFile(f.dev.Get(), file, PsoCache::QueryAdapterKey(f.dev.Get()));
        const auto t0 = GetTickCount64();
        if (phase == 0)
        {
            for (auto& j : jobs)
            {
                // 直列: 主スレッドで 1 本ずつ（PrewarmAndWait の threads=1）
                std::vector<PrewarmJob> one; one.push_back(std::move(j));
                c.PrewarmAndWait(std::move(one), 1);
            }
        }
        else c.PrewarmAndWait(std::move(jobs), 0);
        std::printf("BENCH %s: %d 本 %llu ms（createMsTotal=%.0f ms）\n", phase == 0 ? "直列" : "並列", kN,
                    static_cast<unsigned long long>(GetTickCount64() - t0), c.Stats().createMsTotal);
    }
}

int main(int argc, char** argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    Fixture f;
    if (!f.Init()) { std::printf("SKIP: D3D12 デバイスを作れない\n"); return 0; }
    if (argc > 1 && std::strcmp(argv[1], "--bench") == 0) { Bench(f); return 0; }
    KeyTests(f);
    RoundTrip(f);
    Corruption(f);
    Prewarm(f);
    Untagged(f);
    if (f.iq)
    {
        const UINT64 n = f.iq->GetNumStoredMessagesAllowedByRetrievalFilter();
        int errs = 0;
        for (UINT64 i = 0; i < n; ++i)
        {
            SIZE_T len = 0;
            if (FAILED(f.iq->GetMessage(i, nullptr, &len))) continue;
            std::vector<char> buf(len);
            auto* m = reinterpret_cast<D3D12_MESSAGE*>(buf.data());
            if (FAILED(f.iq->GetMessage(i, m, &len))) continue;
            if (m->Severity == D3D12_MESSAGE_SEVERITY_ERROR || m->Severity == D3D12_MESSAGE_SEVERITY_CORRUPTION)
            { ++errs; std::printf("D3D12 %s\n", m->pDescription); }
        }
        CHECK(errs == 0, "デバッグレイヤーのエラー 0 件（%d 件）", errs);
        std::printf("debugLayer=%d messages=%llu errors=%d\n", f.debugLayer ? 1 : 0, static_cast<unsigned long long>(n), errs);
    }
    if (g_fail) { std::printf("PsoCacheTests: %d 件失敗\n", g_fail); return 1; }
    std::printf("PsoCacheTests: OK\n");
    return 0;
}
