#pragma once
// ===========================================================================
// PsoCache（W2-CF1）: PSO のディスクキャッシュ（ID3D12PipelineLibrary1）と、起動時 / シーンを開いたときの並列の事前生成。
//
//   ・鍵 = シェーダのバイトコード（VS/PS/DS/HS/GS/CS）のハッシュ + ポインタを除いた状態の全欄 + ルートシグネチャの blob のハッシュ
//     を FNV-1a 64 で畳んだもの。%016llx をライブラリの名前にする。ポインタの値は一切入れない（シェーダのホットリロードで
//     バイトコードが変われば鍵も変わる＝古い PSO を引かない）。
//   ・ファイルは <ローカルデータ>/psocache/<vendor>_<device>_<UMD の版>_<sdk>.plib。リポジトリには何も置かない。
//     自前のヘッダ（版・アダプタ・ハッシュ・鍵の一覧）を前置し、壊れていたら（切り詰め・乱数・UMD の版違い）空で作り直す。
//     ライブラリへは「自分が保存した鍵」だけを問い合わせる（無い名前の問い合わせがデバッグレイヤーのエラーにならないように）。
//   ・事前生成: PrewarmAndWait は起動時に並列で作って待つ。Prewarm は低優先度のワーカー 1 本（シーンを開いたとき）。
//     作った PSO はメモリ（m_ready）とライブラリの両方へ入れ、後から同じ鍵で CreateGraphics が来たら即座に返す。
//     完成前に要った PSO は同期で作る（まだ着手していない job は横取りし、実行中なら終わるのを待つ）。
//   ・ドライバのキャッシュは消さない。計測用に DX12E_PSO_DRIVER_CACHE=off で ShaderCacheControl(DISABLE) を
//     このデバイスにだけ掛けられる（%LOCALAPPDATA%\NVIDIA\DXCache などの共有フォルダへは触れない）。
//   ・--no-pso-cache / DX12E_NO_PSO_CACHE=1 は旧挙動（ディスクキャッシュも事前生成もしない）。--no-pso-prewarm は事前生成だけ止める。
// ===========================================================================
#include <Windows.h>

#include <directx/d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <nlohmann/json_fwd.hpp>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "core/Types.h"

namespace dx12e
{

struct AdapterKey
{
    u32 vendorId   = 0;
    u32 deviceId   = 0;
    u64 umdVersion = 0;   // IDXGIAdapter::CheckInterfaceSupport(IDXGIDevice) の値
    u32 sdkVersion = 0;   // D3D12_SDK_VERSION（Agility SDK の版）
    bool operator==(const AdapterKey& o) const
    {
        return vendorId == o.vendorId && deviceId == o.deviceId && umdVersion == o.umdVersion && sdkVersion == o.sdkVersion;
    }
    std::string FileName() const;   // <vendor>_<device>_<umd>_<sdk>.plib
};

struct PsoCacheStats
{
    bool   enabled        = false;   // ライブラリを使っている
    bool   supported      = false;   // D3D12_FEATURE_SHADER_CACHE が SUPPORT_LIBRARY
    bool   userDisabled   = false;   // --no-pso-cache / 環境変数
    bool   loadedFromFile = false;   // 既存のファイルから読めた
    bool   rebuilt        = false;   // 壊れ / 版違いで空から作り直した
    bool   driverCacheDisabled = false;   // ShaderCacheControl(DISABLE) を掛けた（計測用）
    u64    hits           = 0;       // ライブラリ / 事前生成から返した数
    u64    misses         = 0;       // 作った数
    u64    entries        = 0;       // ライブラリの PSO の数
    u64    bytes          = 0;       // 直近に保存したファイルの大きさ
    u64    prewarmQueued  = 0;
    u64    prewarmDone    = 0;
    u64    prewarmStolen  = 0;       // 要る側が先に同期で作った
    double createMsTotal  = 0.0;     // 実際に Create*PipelineState に掛かった時間の合計（全スレッドの合計）
    double hitMsTotal     = 0.0;     // ライブラリから引く時間の合計
    double prewarmWallMs  = 0.0;     // PrewarmAndWait の壁時計の合計
    u32    prewarmThreads = 0;
    double HitRate() const { const u64 n = hits + misses; return n ? static_cast<double>(hits) / static_cast<double>(n) : 0.0; }
};

// 事前生成の 1 本。ポインタ先（バイトコード / 入力レイアウトの名前）を自分で持つ（作った関数のスタックが消えても使える）。
struct PrewarmJob
{
    bool compute = false;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC gfx{};
    D3D12_COMPUTE_PIPELINE_STATE_DESC  cs{};
    std::vector<u8> bytecode[6];                 // VS PS DS HS GS CS
    std::vector<D3D12_INPUT_ELEMENT_DESC> elems;
    std::vector<std::string> semantics;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> rs;
    std::string name;
};

class PsoCache
{
public:
    static PsoCache* Active();             // ApplicationPipeline.cpp の lane-C:cf で 1 回設定する（GraphicsDevice.h を変えない）
    static void      SetActive(PsoCache* p);

    PsoCache();
    ~PsoCache();
    PsoCache(const PsoCache&) = delete;
    PsoCache& operator=(const PsoCache&) = delete;

    // dir / <AdapterKey::FileName()> を開く。版違い・破損なら空で作り直す。使える状態になれば true（ユーザーが止めた / 非対応は false。素通し）。
    bool Open(ID3D12Device1* dev, const std::filesystem::path& dir, const AdapterKey& key);
    bool OpenFile(ID3D12Device1* dev, const std::filesystem::path& file, const AdapterKey& key);   // テスト用
    static AdapterKey QueryAdapterKey(ID3D12Device* dev);

    Microsoft::WRL::ComPtr<ID3D12PipelineState> CreateGraphics(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc, std::string_view debugName);
    Microsoft::WRL::ComPtr<ID3D12PipelineState> CreateCompute(const D3D12_COMPUTE_PIPELINE_STATE_DESC& desc, std::string_view debugName);

    void Prewarm(std::vector<PrewarmJob> jobs);                                  // ワーカー 1 本、低優先度
    void PrewarmAndWait(std::vector<PrewarmJob> jobs, u32 threads = 0);          // 並列で作って待つ（起動時）
    bool PrewarmBusy() const { return m_pendingJobs.load() > 0; }

    void SerializeIfDirty();               // 終了時と、新しい PSO が 32 本たまるごと（ワーカーで）
    bool SerializeNow();                   // 同期で保存（テスト / デストラクタ）
    PsoCacheStats Stats() const;

    bool UserDisabled() const { return m_userDisabled; }
    bool PrewarmAllowed() const { return !m_userDisabled && !m_noPrewarm; }

    // ---- 鍵（テスト用に公開）----
    static u64 HashGraphics(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc);
    static u64 HashCompute(const D3D12_COMPUTE_PIPELINE_STATE_DESC& desc);

    // ---- キャプチャ（dry run）: PipelineStateBuilder::Build が PSO を作らず desc だけ記録するモード（このスレッドだけ）----
    static void BeginCapture();
    static std::vector<PrewarmJob> EndCapture();
    static bool Capturing();
    static bool CaptureGraphics(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc, std::string_view name);   // Capturing() のときだけ true

private:
    struct JobState { std::atomic<int> state{0}; };   // 0 待ち / 1 実行中 / 2 完了 / 3 横取りされた
    struct Pending { PrewarmJob job; u64 key = 0; std::shared_ptr<JobState> st; };

    bool Lookup(u64 key, Microsoft::WRL::ComPtr<ID3D12PipelineState>& out, bool graphics, const void* desc, bool consumeReady);
    void Remember(u64 key, ID3D12PipelineState* pso);
    void RunPending(const std::shared_ptr<Pending>& p, bool wait);
    void WorkerMain();
    void EnsureWorker();
    void MaybeSerializeAsync();
    bool WaitForInflight(u64 key);   // 実行中なら終わるのを待つ。横取りしたら false

    Microsoft::WRL::ComPtr<ID3D12Device1>          m_device;
    Microsoft::WRL::ComPtr<ID3D12PipelineLibrary1> m_lib1;
    Microsoft::WRL::ComPtr<ID3D12PipelineLibrary>  m_lib;
    std::vector<u8>                                m_blob;        // CreatePipelineLibrary へ渡したメモリ（ライブラリの寿命の間は保つ）
    std::filesystem::path                          m_file;
    AdapterKey                                     m_adapter;
    bool m_userDisabled = false;
    bool m_noPrewarm    = false;
    bool m_supported    = false;
    bool m_enabled      = false;
    bool m_loaded       = false;
    bool m_rebuilt      = false;
    bool m_driverCacheOff = false;
    std::atomic<bool> m_staleLib{false};   // Load が失敗した名前がある（保存時にファイルを捨てる）

    mutable std::mutex                       m_mu;          // ライブラリ / m_keys / m_ready / m_jobs
    std::condition_variable                  m_cv;
    std::unordered_set<u64>                  m_keys;        // ライブラリに入っている鍵
    std::unordered_map<u64, Microsoft::WRL::ComPtr<ID3D12PipelineState>> m_ready;   // 事前生成した PSO（取り出すと消える）
    std::unordered_map<u64, std::shared_ptr<Pending>> m_jobs;                       // 待ち / 実行中
    std::deque<std::shared_ptr<Pending>>     m_queue;
    std::thread                              m_worker;
    bool                                     m_stop = false;
    std::atomic<int>                         m_pendingJobs{0};

    std::mutex                               m_serMu;
    std::mutex                               m_serThreadMu;
    std::thread                              m_serThread;
    std::atomic<u32>                         m_dirty{0};
    std::atomic<bool>                        m_serInFlight{false};

    std::atomic<u64> m_hits{0}, m_misses{0}, m_bytes{0}, m_prewarmQueued{0}, m_prewarmDone{0}, m_prewarmStolen{0};
    std::atomic<u64> m_createUs{0}, m_hitUs{0}, m_prewarmWallUs{0};
    std::atomic<u32> m_prewarmThreads{0};
};

// ルートシグネチャの blob のハッシュをルートシグネチャへ付ける（RootSignature::Initialize が呼ぶ）。付いていなければ鍵には 0 が入る。
void PsoCacheTagRootSignature(ID3D12RootSignature* rs, const void* blob, size_t size);
u64  PsoCacheRootSignatureHash(ID3D12RootSignature* rs);

// perf_stats の psoCache の欄（AppAccess::AppendPerfStatsLaneC の lane-C:cf から呼ぶ）。Active が無ければ available:false。
nlohmann::json PsoCacheReport();

} // namespace dx12e
