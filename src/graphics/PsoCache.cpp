#include "graphics/PsoCache.h"

#include "core/Assert.h"
#include "core/Logger.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <fstream>

using Microsoft::WRL::ComPtr;

namespace dx12e
{

namespace
{
using Clock = std::chrono::steady_clock;
inline u64 UsSince(Clock::time_point t0)
{
    return static_cast<u64>(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - t0).count());
}

std::atomic<PsoCache*> g_active{nullptr};

// ---- FNV-1a 64 ----
struct Hasher
{
    u64 h = 1469598103934665603ull;
    void Bytes(const void* p, size_t n)
    {
        const u8* b = static_cast<const u8*>(p);
        for (size_t i = 0; i < n; ++i) { h ^= b[i]; h *= 1099511628211ull; }
    }
    template<typename T> void Pod(const T& v) { Bytes(&v, sizeof(T)); }
    void Str(const char* s) { if (s) Bytes(s, std::strlen(s)); Pod<u8>(0); }
    void Code(const D3D12_SHADER_BYTECODE& bc)
    {
        // バイトコードの中身だけを畳む（ポインタの値は入れない）。無い段は長さ 0。
        const u64 len = bc.pShaderBytecode ? bc.BytecodeLength : 0;
        Pod(len);
        if (len) Bytes(bc.pShaderBytecode, static_cast<size_t>(len));
    }
};

const GUID kRsHashGuid = { 0x6f3b5a40, 0x1c2d, 0x4e0b, { 0x9a, 0x1e, 0x55, 0x30, 0x7d, 0x21, 0xc4, 0x9b } };

// ---- 自前のファイルのヘッダ ----
constexpr char kMagic[8] = { 'U', 'N', 'O', 'P', 'S', 'O', '0', '1' };
constexpr u32  kFileVersion = 1;
struct FileHeader
{
    char magic[8];
    u32  version;
    u32  keyCount;
    u64  payloadSize;   // 鍵の一覧 + ライブラリの blob の合計
    u64  payloadHash;
    u32  vendorId;
    u32  deviceId;
    u64  umdVersion;
    u32  sdkVersion;
    u32  pad;
};

bool EnvOn(const char* name)
{
    char* v = nullptr; size_t n = 0;
    if (_dupenv_s(&v, &n, name) != 0 || !v) return false;
    const bool on = (v[0] != '\0' && v[0] != '0');
    free(v);
    return on;
}
bool EnvIs(const char* name, const char* want)
{
    char* v = nullptr; size_t n = 0;
    if (_dupenv_s(&v, &n, name) != 0 || !v) return false;
    const bool eq = (_stricmp(v, want) == 0);
    free(v);
    return eq;
}
bool CmdLineHas(const wchar_t* flag)
{
    const wchar_t* cl = GetCommandLineW();
    return cl && wcsstr(cl, flag) != nullptr;
}

thread_local bool                  t_capturing = false;
thread_local std::vector<PrewarmJob> t_captured;

void Copy(std::vector<u8>& dst, const D3D12_SHADER_BYTECODE& bc)
{
    dst.clear();
    if (bc.pShaderBytecode && bc.BytecodeLength)
    {
        const u8* p = static_cast<const u8*>(bc.pShaderBytecode);
        dst.assign(p, p + bc.BytecodeLength);
    }
}
} // namespace

// ---------------------------------------------------------------------------
// ルートシグネチャのタグ
// ---------------------------------------------------------------------------
void PsoCacheTagRootSignature(ID3D12RootSignature* rs, const void* blob, size_t size)
{
    if (!rs || !blob) return;
    Hasher h; h.Bytes(blob, size);
    rs->SetPrivateData(kRsHashGuid, sizeof(u64), &h.h);
}
u64 PsoCacheRootSignatureHash(ID3D12RootSignature* rs)
{
    if (!rs) return 0;
    u64 v = 0; UINT sz = sizeof(v);
    if (FAILED(rs->GetPrivateData(kRsHashGuid, &sz, &v)) || sz != sizeof(v)) return 0;
    return v;
}

std::string AdapterKey::FileName() const
{
    char buf[128];
    std::snprintf(buf, sizeof(buf), "%08x_%08x_%016llx_%u.plib", vendorId, deviceId,
                  static_cast<unsigned long long>(umdVersion), sdkVersion);
    return buf;
}

// ---------------------------------------------------------------------------
// 鍵
// ---------------------------------------------------------------------------
u64 PsoCache::HashGraphics(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& d)
{
    Hasher h;
    h.Pod<u8>('G');
    h.Pod(PsoCacheRootSignatureHash(d.pRootSignature));
    h.Code(d.VS); h.Code(d.PS); h.Code(d.DS); h.Code(d.HS); h.Code(d.GS);
    h.Pod(d.StreamOutput.NumEntries);
    h.Pod(d.StreamOutput.NumStrides);
    h.Pod(d.StreamOutput.RasterizedStream);
    const D3D12_BLEND_DESC& b = d.BlendState;
    h.Pod(b.AlphaToCoverageEnable); h.Pod(b.IndependentBlendEnable);
    for (int i = 0; i < 8; ++i)
    {
        const auto& r = b.RenderTarget[i];
        h.Pod(r.BlendEnable); h.Pod(r.LogicOpEnable); h.Pod(r.SrcBlend); h.Pod(r.DestBlend); h.Pod(r.BlendOp);
        h.Pod(r.SrcBlendAlpha); h.Pod(r.DestBlendAlpha); h.Pod(r.BlendOpAlpha); h.Pod(r.LogicOp); h.Pod(r.RenderTargetWriteMask);
    }
    h.Pod(d.SampleMask);
    const D3D12_RASTERIZER_DESC& r = d.RasterizerState;
    h.Pod(r.FillMode); h.Pod(r.CullMode); h.Pod(r.FrontCounterClockwise); h.Pod(r.DepthBias); h.Pod(r.DepthBiasClamp);
    h.Pod(r.SlopeScaledDepthBias); h.Pod(r.DepthClipEnable); h.Pod(r.MultisampleEnable); h.Pod(r.AntialiasedLineEnable);
    h.Pod(r.ForcedSampleCount); h.Pod(r.ConservativeRaster);
    const D3D12_DEPTH_STENCIL_DESC& s = d.DepthStencilState;
    h.Pod(s.DepthEnable); h.Pod(s.DepthWriteMask); h.Pod(s.DepthFunc); h.Pod(s.StencilEnable);
    h.Pod(s.StencilReadMask); h.Pod(s.StencilWriteMask);
    for (const D3D12_DEPTH_STENCILOP_DESC* op : { &s.FrontFace, &s.BackFace })
    { h.Pod(op->StencilFailOp); h.Pod(op->StencilDepthFailOp); h.Pod(op->StencilPassOp); h.Pod(op->StencilFunc); }
    h.Pod(d.InputLayout.NumElements);
    for (UINT i = 0; i < d.InputLayout.NumElements && d.InputLayout.pInputElementDescs; ++i)
    {
        const auto& e = d.InputLayout.pInputElementDescs[i];
        h.Str(e.SemanticName); h.Pod(e.SemanticIndex); h.Pod(e.Format); h.Pod(e.InputSlot);
        h.Pod(e.AlignedByteOffset); h.Pod(e.InputSlotClass); h.Pod(e.InstanceDataStepRate);
    }
    h.Pod(d.IBStripCutValue); h.Pod(d.PrimitiveTopologyType); h.Pod(d.NumRenderTargets);
    for (int i = 0; i < 8; ++i) h.Pod(d.RTVFormats[i]);
    h.Pod(d.DSVFormat); h.Pod(d.SampleDesc.Count); h.Pod(d.SampleDesc.Quality); h.Pod(d.NodeMask); h.Pod(d.Flags);
    return h.h;
}

u64 PsoCache::HashCompute(const D3D12_COMPUTE_PIPELINE_STATE_DESC& d)
{
    Hasher h;
    h.Pod<u8>('C');
    h.Pod(PsoCacheRootSignatureHash(d.pRootSignature));
    h.Code(d.CS);
    h.Pod(d.NodeMask); h.Pod(d.Flags);
    return h.h;
}

// ---------------------------------------------------------------------------
// キャプチャ
// ---------------------------------------------------------------------------
void PsoCache::BeginCapture() { t_capturing = true; t_captured.clear(); }
std::vector<PrewarmJob> PsoCache::EndCapture() { t_capturing = false; return std::move(t_captured); }
bool PsoCache::Capturing() { return t_capturing; }

bool PsoCache::CaptureGraphics(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& d, std::string_view name)
{
    if (!t_capturing) return false;
    PrewarmJob j;
    j.gfx = d;
    Copy(j.bytecode[0], d.VS); Copy(j.bytecode[1], d.PS); Copy(j.bytecode[2], d.DS); Copy(j.bytecode[3], d.HS); Copy(j.bytecode[4], d.GS);
    if (d.InputLayout.pInputElementDescs && d.InputLayout.NumElements)
    {
        j.elems.assign(d.InputLayout.pInputElementDescs, d.InputLayout.pInputElementDescs + d.InputLayout.NumElements);
        j.semantics.reserve(j.elems.size());
        for (auto& e : j.elems) j.semantics.emplace_back(e.SemanticName ? e.SemanticName : "");
    }
    j.rs = d.pRootSignature;
    j.name = std::string(name);
    t_captured.push_back(std::move(j));
    return true;
}

// ---------------------------------------------------------------------------
// 生成 / 破棄
// ---------------------------------------------------------------------------
PsoCache* PsoCache::Active() { return g_active.load(); }
void PsoCache::SetActive(PsoCache* p) { g_active.store(p); }

PsoCache::PsoCache() = default;

PsoCache::~PsoCache()
{
    {
        std::lock_guard<std::mutex> lk(m_mu);
        m_stop = true;
    }
    m_cv.notify_all();
    if (m_worker.joinable()) m_worker.join();
    {
        std::lock_guard<std::mutex> lk(m_serThreadMu);
        if (m_serThread.joinable()) m_serThread.join();
    }
    if (m_enabled && m_dirty.load() > 0) SerializeNow();
    {
        const PsoCacheStats s = Stats();
        Logger::Info("PsoCache 終了: hits={} misses={} hit率={:.1f}% 作成合計={:.0f}ms 引き合計={:.0f}ms 先作り={}本/{}スレッド/{:.0f}ms entries={} bytes={}",
                     s.hits, s.misses, s.HitRate() * 100.0, s.createMsTotal, s.hitMsTotal, s.prewarmDone, s.prewarmThreads, s.prewarmWallMs, s.entries, s.bytes);
    }
    PsoCache* self = this;
    g_active.compare_exchange_strong(self, nullptr);
}

AdapterKey PsoCache::QueryAdapterKey(ID3D12Device* dev)
{
    AdapterKey k;
    k.sdkVersion = D3D12_SDK_VERSION;
    if (!dev) return k;
    ComPtr<IDXGIFactory4> f;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&f)))) return k;
    ComPtr<IDXGIAdapter1> a;
    if (FAILED(f->EnumAdapterByLuid(dev->GetAdapterLuid(), IID_PPV_ARGS(&a)))) return k;
    DXGI_ADAPTER_DESC1 desc{};
    a->GetDesc1(&desc);
    k.vendorId = desc.VendorId;
    k.deviceId = desc.DeviceId;
    LARGE_INTEGER umd{};
    if (SUCCEEDED(a->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd))) k.umdVersion = static_cast<u64>(umd.QuadPart);
    return k;
}

bool PsoCache::Open(ID3D12Device1* dev, const std::filesystem::path& dir, const AdapterKey& key)
{
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return OpenFile(dev, dir / key.FileName(), key);
}

bool PsoCache::OpenFile(ID3D12Device1* dev, const std::filesystem::path& file, const AdapterKey& key)
{
    m_device = dev;
    m_file = file;
    m_adapter = key;
    m_userDisabled = EnvOn("DX12E_NO_PSO_CACHE") || CmdLineHas(L"--no-pso-cache");
    m_noPrewarm    = EnvOn("DX12E_NO_PSO_PREWARM") || CmdLineHas(L"--no-pso-prewarm");
    if (!dev) return false;

    // 計測用: このデバイスだけドライバのシェーダキャッシュを使わない（共有のキャッシュフォルダには触れない）。
    if (EnvIs("DX12E_PSO_DRIVER_CACHE", "off"))
    {
        ComPtr<ID3D12Device9> d9;
        if (SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&d9))))
        {
            const HRESULT hr = d9->ShaderCacheControl(
                D3D12_SHADER_CACHE_KIND_FLAG_IMPLICIT_D3D_CACHE_FOR_DRIVER | D3D12_SHADER_CACHE_KIND_FLAG_IMPLICIT_DRIVER_MANAGED,
                D3D12_SHADER_CACHE_CONTROL_FLAG_DISABLE);
            m_driverCacheOff = SUCCEEDED(hr);
            Logger::Info("PsoCache: ドライバのシェーダキャッシュを無効化（このデバイスのみ）hr=0x{:08X}", static_cast<u32>(hr));
        }
    }
    if (m_userDisabled)
    {
        Logger::Info("PsoCache: 無効（ユーザー指定。旧挙動: ディスクキャッシュも先作りもしない）");
        return false;
    }

    D3D12_FEATURE_DATA_SHADER_CACHE sc{};
    if (SUCCEEDED(dev->CheckFeatureSupport(D3D12_FEATURE_SHADER_CACHE, &sc, sizeof(sc))))
        m_supported = (sc.SupportFlags & D3D12_SHADER_CACHE_SUPPORT_LIBRARY) != 0;
    if (!m_supported)
    {
        Logger::Info("PsoCache: このデバイスは PipelineLibrary 非対応のため素通し");
        return false;
    }

    // ---- ファイルを読む（自前の検査を通ったものだけをライブラリへ渡す）----
    std::vector<u64> keys;
    bool haveBlob = false;
    {
        std::ifstream in(file, std::ios::binary);
        FileHeader hd{};
        if (in && in.read(reinterpret_cast<char*>(&hd), sizeof(hd)))
        {
            const bool headOk = std::memcmp(hd.magic, kMagic, 8) == 0 && hd.version == kFileVersion &&
                                hd.vendorId == key.vendorId && hd.deviceId == key.deviceId && hd.umdVersion == key.umdVersion &&
                                hd.sdkVersion == key.sdkVersion &&
                                hd.payloadSize >= static_cast<u64>(hd.keyCount) * 8 && hd.payloadSize < (1ull << 31);
            if (headOk)
            {
                std::vector<u8> payload(static_cast<size_t>(hd.payloadSize));
                in.read(reinterpret_cast<char*>(payload.data()), static_cast<std::streamsize>(payload.size()));
                if (static_cast<u64>(in.gcount()) == hd.payloadSize)
                {
                    Hasher h; h.Bytes(payload.data(), payload.size());
                    if (h.h == hd.payloadHash)
                    {
                        keys.resize(hd.keyCount);
                        std::memcpy(keys.data(), payload.data(), static_cast<size_t>(hd.keyCount) * 8);
                        m_blob.assign(payload.begin() + static_cast<std::ptrdiff_t>(hd.keyCount) * 8, payload.end());
                        haveBlob = true;
                    }
                }
            }
            if (!haveBlob) m_rebuilt = true;
        }
        else if (std::filesystem::exists(file)) m_rebuilt = true;   // 読めない / ヘッダに満たない
    }

    HRESULT hr = E_FAIL;
    if (haveBlob)
    {
        hr = dev->CreatePipelineLibrary(m_blob.data(), m_blob.size(), IID_PPV_ARGS(&m_lib1));
        if (FAILED(hr)) m_lib1.Reset();
        if (SUCCEEDED(hr)) m_loaded = true;
        else
        {
            // DRIVER_VERSION_MISMATCH / ADAPTER_NOT_FOUND / E_INVALIDARG ほか: 古いものは捨てて空で作り直す。
            Logger::Warn("PsoCache: 既存のライブラリを使えない（hr=0x{:08X}）。空で作り直します", static_cast<u32>(hr));
            m_rebuilt = true;
            keys.clear();
            m_blob.clear();
            std::error_code ec;
            std::filesystem::remove(file, ec);
        }
    }
    if (!m_lib1)
    {
        m_blob.clear();
        hr = dev->CreatePipelineLibrary(nullptr, 0, IID_PPV_ARGS(&m_lib1));
        if (FAILED(hr))
        {
            Logger::Warn("PsoCache: ライブラリを作れない（hr=0x{:08X}）。素通しにします", static_cast<u32>(hr));
            m_lib1.Reset();
            return false;
        }
    }
    m_lib = m_lib1;
    for (u64 k : keys) m_keys.insert(k);
    m_enabled = true;
    Logger::Info("PsoCache: {} を開きました（{}、{} 本{}）", file.filename().string(), m_loaded ? "既存" : "空", m_keys.size(),
                 m_rebuilt ? "、作り直し" : "");
    return true;
}

// ---------------------------------------------------------------------------
// 生成の本体
// ---------------------------------------------------------------------------
bool PsoCache::WaitForInflight(u64 key)
{
    // m_mu を持って呼ぶ前提ではない（中で取る）。戻り値 true = 取り込み済みの PSO が m_ready にある可能性。
    std::unique_lock<std::mutex> lk(m_mu);
    for (;;)
    {
        auto it = m_jobs.find(key);
        if (it == m_jobs.end()) return true;
        int expected = 0;
        if (it->second->st->state.compare_exchange_strong(expected, 3))
        {
            m_jobs.erase(it);          // 横取り: 要る側が自分で作る（job は着手されずに捨てる）
            m_prewarmStolen.fetch_add(1);
            m_pendingJobs.fetch_sub(1);
            return false;
        }
        m_cv.wait(lk);                 // 実行中: 終わるのを待つ
    }
}

ComPtr<ID3D12PipelineState> PsoCache::CreateGraphics(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc, std::string_view debugName)
{
    (void)debugName;
    ComPtr<ID3D12PipelineState> pso;
    const u64 key = HashGraphics(desc);
    // RS が RootSignature::Initialize 以外で作られ blob のハッシュが付いていない＝鍵に RS が入らない: ライブラリを使わない（素通し）
    const bool keyable = PsoCacheRootSignatureHash(desc.pRootSignature) != 0;
    if (!m_userDisabled && keyable)
    {
        WaitForInflight(key);
        std::lock_guard<std::mutex> lk(m_mu);
        auto it = m_ready.find(key);
        if (it != m_ready.end())
        {
            pso = std::move(it->second);
            m_ready.erase(it);
            m_hits.fetch_add(1);
            return pso;
        }
        if (m_enabled && m_keys.count(key))
        {
            const auto t0 = Clock::now();
            wchar_t name[20]; std::swprintf(name, 20, L"%016llx", static_cast<unsigned long long>(key));
            if (SUCCEEDED(m_lib->LoadGraphicsPipeline(name, &desc, IID_PPV_ARGS(&pso))))
            {
                m_hitUs.fetch_add(UsSince(t0));
                m_hits.fetch_add(1);
                return pso;
            }
            pso.Reset();   // 版違い等で引けない: 作り直す。古い名前は上書きできないので鍵から外し、保存時にファイルごと捨てる
            m_keys.erase(key); m_staleLib.store(true);
        }
    }
    const auto t0 = Clock::now();
    const HRESULT hr = m_device ? m_device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&pso)) : E_POINTER;
    if (!m_device)
    {
        // Open されていない（テスト以外では起きない）。呼び出し側が通常の経路を使う。
        return pso;
    }
    m_createUs.fetch_add(UsSince(t0));
    m_misses.fetch_add(1);
    ThrowIfFailed(hr);
    if (!m_userDisabled && keyable) Remember(key, pso.Get());
    return pso;
}

ComPtr<ID3D12PipelineState> PsoCache::CreateCompute(const D3D12_COMPUTE_PIPELINE_STATE_DESC& desc, std::string_view debugName)
{
    (void)debugName;
    ComPtr<ID3D12PipelineState> pso;
    const u64 key = HashCompute(desc);
    const bool keyable = PsoCacheRootSignatureHash(desc.pRootSignature) != 0;
    if (!m_userDisabled && keyable)
    {
        WaitForInflight(key);
        std::lock_guard<std::mutex> lk(m_mu);
        auto it = m_ready.find(key);
        if (it != m_ready.end())
        {
            pso = std::move(it->second);
            m_ready.erase(it);
            m_hits.fetch_add(1);
            return pso;
        }
        if (m_enabled && m_keys.count(key))
        {
            const auto t0 = Clock::now();
            wchar_t name[20]; std::swprintf(name, 20, L"%016llx", static_cast<unsigned long long>(key));
            if (SUCCEEDED(m_lib->LoadComputePipeline(name, &desc, IID_PPV_ARGS(&pso))))
            {
                m_hitUs.fetch_add(UsSince(t0));
                m_hits.fetch_add(1);
                return pso;
            }
            pso.Reset();
            m_keys.erase(key); m_staleLib.store(true);
        }
    }
    const auto t0 = Clock::now();
    const HRESULT hr = m_device ? m_device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&pso)) : E_POINTER;
    if (!m_device) return pso;
    m_createUs.fetch_add(UsSince(t0));
    m_misses.fetch_add(1);
    ThrowIfFailed(hr);
    if (!m_userDisabled && keyable) Remember(key, pso.Get());
    return pso;
}

void PsoCache::Remember(u64 key, ID3D12PipelineState* pso)
{
    if (!m_enabled || !pso) return;
    {
        std::lock_guard<std::mutex> lk(m_mu);
        if (m_keys.count(key)) return;
        wchar_t name[20]; std::swprintf(name, 20, L"%016llx", static_cast<unsigned long long>(key));
        if (FAILED(m_lib->StorePipeline(name, pso))) return;
        m_keys.insert(key);
    }
    if (m_dirty.fetch_add(1) + 1 >= 32) MaybeSerializeAsync();
}

// ---------------------------------------------------------------------------
// 事前生成
// ---------------------------------------------------------------------------
void PsoCache::RunPending(const std::shared_ptr<Pending>& p, bool /*wait*/)
{
    int expected = 0;
    if (!p->st->state.compare_exchange_strong(expected, 1)) return;   // 横取りされた
    PrewarmJob& j = p->job;
    ComPtr<ID3D12PipelineState> pso;
    bool created = false;
    // ライブラリに既にあるものは先作りしない（実測: ワーカー群で Load して m_ready へ積むと、その後の最初の GPU 作業が数百 ms 止まった。
    // 要る側が主スレッドで 1 本ずつ Load するほうが速い）。ここで作るのは「ライブラリに無い＝冷えている」ものだけ。
    {
        std::lock_guard<std::mutex> lk(m_mu);
        if (m_enabled && m_keys.count(p->key)) created = true;   // pso は空のまま（m_ready に積まない）
    }
    if (!created)
    {
        const auto t1 = Clock::now();
        HRESULT hr;
        if (!j.compute)
        {
            D3D12_GRAPHICS_PIPELINE_STATE_DESC d = j.gfx;
            D3D12_SHADER_BYTECODE* bcs[5] = { &d.VS, &d.PS, &d.DS, &d.HS, &d.GS };
            for (int i = 0; i < 5; ++i) { bcs[i]->pShaderBytecode = j.bytecode[i].empty() ? nullptr : j.bytecode[i].data(); bcs[i]->BytecodeLength = j.bytecode[i].size(); }
            for (size_t i = 0; i < j.elems.size(); ++i) j.elems[i].SemanticName = j.semantics[i].c_str();
            d.InputLayout.pInputElementDescs = j.elems.empty() ? nullptr : j.elems.data();
            d.pRootSignature = j.rs.Get();
            hr = m_device->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&pso));
        }
        else
        {
            D3D12_COMPUTE_PIPELINE_STATE_DESC d = j.cs;
            d.CS.pShaderBytecode = j.bytecode[5].empty() ? nullptr : j.bytecode[5].data();
            d.CS.BytecodeLength = j.bytecode[5].size();
            d.pRootSignature = j.rs.Get();
            hr = m_device->CreateComputePipelineState(&d, IID_PPV_ARGS(&pso));
        }
        m_createUs.fetch_add(UsSince(t1));
        m_misses.fetch_add(1);
        if (FAILED(hr)) pso.Reset();
        else Remember(p->key, pso.Get());
    }
    {
        std::lock_guard<std::mutex> lk(m_mu);
        if (pso) m_ready[p->key] = pso;
        p->st->state.store(2);
        m_jobs.erase(p->key);
    }
    m_prewarmDone.fetch_add(1);
    m_pendingJobs.fetch_sub(1);
    m_cv.notify_all();
}

static void BindJobPointers(PrewarmJob& j)
{
    // 事前に Pending へ移すとき、desc 内のポインタを job 自身のストレージへ向け直す（キーの計算用）。
    D3D12_SHADER_BYTECODE* bcs[5] = { &j.gfx.VS, &j.gfx.PS, &j.gfx.DS, &j.gfx.HS, &j.gfx.GS };
    for (int i = 0; i < 5; ++i)
    {
        bcs[i]->pShaderBytecode = j.bytecode[i].empty() ? nullptr : j.bytecode[i].data();
        bcs[i]->BytecodeLength = j.bytecode[i].size();
    }
    for (size_t i = 0; i < j.elems.size(); ++i) j.elems[i].SemanticName = j.semantics[i].c_str();
    j.gfx.InputLayout.pInputElementDescs = j.elems.empty() ? nullptr : j.elems.data();
    j.gfx.pRootSignature = j.rs.Get();
    j.cs.CS.pShaderBytecode = j.bytecode[5].empty() ? nullptr : j.bytecode[5].data();
    j.cs.CS.BytecodeLength = j.bytecode[5].size();
    j.cs.pRootSignature = j.rs.Get();
}

void PsoCache::Prewarm(std::vector<PrewarmJob> jobs)
{
    if (!m_device || !PrewarmAllowed() || jobs.empty()) return;
    {
        std::lock_guard<std::mutex> lk(m_mu);
        for (auto& j : jobs)
        {
            BindJobPointers(j);
            if (PsoCacheRootSignatureHash(j.rs.Get()) == 0) continue;   // 鍵に RS が入らない
            const u64 key = j.compute ? HashCompute(j.cs) : HashGraphics(j.gfx);
            if (m_jobs.count(key) || m_ready.count(key)) continue;
            auto p = std::make_shared<Pending>();
            p->key = key; p->st = std::make_shared<JobState>(); p->job = std::move(j);
            m_jobs[key] = p;
            m_queue.push_back(p);
            m_prewarmQueued.fetch_add(1);
            m_pendingJobs.fetch_add(1);
        }
    }
    EnsureWorker();
    m_cv.notify_all();
}

void PsoCache::EnsureWorker()
{
    std::lock_guard<std::mutex> lk(m_mu);
    if (m_worker.joinable()) return;
    m_worker = std::thread([this] { WorkerMain(); });
}

void PsoCache::WorkerMain()
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
    for (;;)
    {
        std::shared_ptr<Pending> p;
        {
            std::unique_lock<std::mutex> lk(m_mu);
            m_cv.wait(lk, [this] { return m_stop || !m_queue.empty(); });
            if (m_stop) return;
            p = std::move(m_queue.front());
            m_queue.pop_front();
        }
        RunPending(p, false);
    }
}

void PsoCache::PrewarmAndWait(std::vector<PrewarmJob> jobs, u32 threads)
{
    if (!m_device || !PrewarmAllowed() || jobs.empty()) return;
    const auto t0 = Clock::now();
    std::vector<std::shared_ptr<Pending>> list;
    {
        std::lock_guard<std::mutex> lk(m_mu);
        for (auto& j : jobs)
        {
            BindJobPointers(j);
            if (PsoCacheRootSignatureHash(j.rs.Get()) == 0) continue;   // 鍵に RS が入らない
            const u64 key = j.compute ? HashCompute(j.cs) : HashGraphics(j.gfx);
            if (m_jobs.count(key) || m_ready.count(key)) continue;
            auto p = std::make_shared<Pending>();
            p->key = key; p->st = std::make_shared<JobState>(); p->job = std::move(j);
            m_jobs[key] = p;
            list.push_back(p);
            m_prewarmQueued.fetch_add(1);
            m_pendingJobs.fetch_add(1);
        }
    }
    if (list.empty()) return;
    if (threads == 0)
    {
        const u32 hw = std::max(2u, std::thread::hardware_concurrency());
        threads = std::min<u32>(8, hw > 2 ? hw - 1 : 2);
    }
    threads = std::min<u32>(threads, static_cast<u32>(list.size()));
    m_prewarmThreads.store(threads);
    std::atomic<size_t> next{0};
    auto body = [&]
    {
        for (;;)
        {
            const size_t i = next.fetch_add(1);
            if (i >= list.size()) return;
            RunPending(list[i], true);
        }
    };
    std::vector<std::thread> pool;
    for (u32 t = 1; t < threads; ++t) pool.emplace_back(body);
    body();
    for (auto& t : pool) t.join();
    m_prewarmWallUs.fetch_add(UsSince(t0));
    // 先作りで増えた PSO は、強制終了されても次の起動で当たるよう、ここで（低優先度のワーカーで）保存しておく
    if (m_enabled && m_dirty.load() > 0) MaybeSerializeAsync();
}

// ---------------------------------------------------------------------------
// 保存
// ---------------------------------------------------------------------------
void PsoCache::MaybeSerializeAsync()
{
    bool exp = false;
    if (!m_serInFlight.compare_exchange_strong(exp, true)) return;
    std::lock_guard<std::mutex> lk(m_serThreadMu);
    if (m_serThread.joinable()) m_serThread.join();   // 前回の保存は終わっている（m_serInFlight が false だった）
    m_serThread = std::thread([this]
    {
        // 通常優先度で動かす。SerializeNow は m_mu を持つので、LOWEST だと CPU 飽和時に
        // メインスレッドが優先度逆転で長く待たされる（CreateGraphics/Remember も m_mu を取る）
        SerializeNow();
        m_serInFlight.store(false);
    });
}

void PsoCache::SerializeIfDirty()
{
    if (m_enabled && m_dirty.load() > 0) SerializeNow();
}

bool PsoCache::SerializeNow()
{
    if (!m_enabled) return false;
    std::lock_guard<std::mutex> sl(m_serMu);
    if (m_staleLib.load())
    {
        // ライブラリが古い名前を抱えたまま（上書き不可）: 保存せずファイルを捨て、次の起動で空から作り直す
        std::error_code ec; std::filesystem::remove(m_file, ec);
        return false;
    }
    std::vector<u8> payload;
    u32 keyCount = 0;
    const u32 dirtyAtStart = m_dirty.load();
    {
        std::lock_guard<std::mutex> lk(m_mu);
        const SIZE_T sz = m_lib->GetSerializedSize();
        std::vector<u64> keys(m_keys.begin(), m_keys.end());
        keyCount = static_cast<u32>(keys.size());
        payload.resize(keys.size() * 8 + sz);
        std::memcpy(payload.data(), keys.data(), keys.size() * 8);
        if (sz == 0 || FAILED(m_lib->Serialize(payload.data() + keys.size() * 8, sz))) return false;
    }
    FileHeader hd{};
    std::memcpy(hd.magic, kMagic, 8);
    hd.version = kFileVersion; hd.keyCount = keyCount; hd.payloadSize = payload.size();
    { Hasher h; h.Bytes(payload.data(), payload.size()); hd.payloadHash = h.h; }
    hd.vendorId = m_adapter.vendorId; hd.deviceId = m_adapter.deviceId; hd.umdVersion = m_adapter.umdVersion; hd.sdkVersion = m_adapter.sdkVersion;

    std::filesystem::path tmp = m_file; tmp += ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out.write(reinterpret_cast<const char*>(&hd), sizeof(hd));
        out.write(reinterpret_cast<const char*>(payload.data()), static_cast<std::streamsize>(payload.size()));
        if (!out) return false;
    }
    if (!MoveFileExW(tmp.c_str(), m_file.c_str(), MOVEFILE_REPLACE_EXISTING)) return false;
    m_bytes.store(sizeof(hd) + payload.size());
    m_dirty.fetch_sub(std::min(dirtyAtStart, m_dirty.load()));
    return true;
}

PsoCacheStats PsoCache::Stats() const
{
    PsoCacheStats s;
    s.enabled = m_enabled; s.supported = m_supported; s.userDisabled = m_userDisabled; s.loadedFromFile = m_loaded;
    s.rebuilt = m_rebuilt; s.driverCacheDisabled = m_driverCacheOff;
    s.hits = m_hits.load(); s.misses = m_misses.load(); s.bytes = m_bytes.load();
    s.prewarmQueued = m_prewarmQueued.load(); s.prewarmDone = m_prewarmDone.load(); s.prewarmStolen = m_prewarmStolen.load();
    s.createMsTotal = static_cast<double>(m_createUs.load()) / 1000.0;
    s.hitMsTotal = static_cast<double>(m_hitUs.load()) / 1000.0;
    s.prewarmWallMs = static_cast<double>(m_prewarmWallUs.load()) / 1000.0;
    s.prewarmThreads = m_prewarmThreads.load();
    { std::lock_guard<std::mutex> lk(m_mu); s.entries = m_keys.size(); }
    return s;
}

nlohmann::json PsoCacheReport()
{
    nlohmann::json j = nlohmann::json::object();
    PsoCache* c = PsoCache::Active();
    if (!c) { j["available"] = false; return j; }
    const PsoCacheStats s = c->Stats();
    j["available"]      = true;
    j["enabled"]        = s.enabled;
    j["supported"]      = s.supported;
    j["userDisabled"]   = s.userDisabled;
    j["loadedFromFile"] = s.loadedFromFile;
    j["rebuilt"]        = s.rebuilt;
    j["driverCacheDisabled"] = s.driverCacheDisabled;
    j["hits"]           = s.hits;
    j["misses"]         = s.misses;
    j["hitRate"]        = s.HitRate();
    j["entries"]        = s.entries;
    j["bytes"]          = s.bytes;
    j["createMsTotal"]  = s.createMsTotal;
    j["hitMsTotal"]     = s.hitMsTotal;
    j["prewarm"] = { {"queued", s.prewarmQueued}, {"done", s.prewarmDone}, {"stolen", s.prewarmStolen},
                     {"threads", s.prewarmThreads}, {"wallMs", s.prewarmWallMs} };
    return j;
}

} // namespace dx12e
