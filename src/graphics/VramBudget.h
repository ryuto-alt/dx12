#pragma once
// ===========================================================================
// VramBudget（W2-CF3）: VRAM の予算と使用量の毎フレームの問い合わせ、圧力（85% / 95%）、
//   SetResidencyPriority(HIGH)、GPU Upload Heap の確保の合計、Tight Alignment の切り替え。
//
//   ・GraphicsDevice::Initialize がアロケータを作った直後に Create し、デストラクタで Destroy する（所有は CF）。
//     Active() は今のデバイスの 1 個を返す（デバイスが無い / 破棄後は null）。
//   ・毎フレームの Tick は AppAccess::BackendFrameTick（Run ループの 1 行。RQ-B1）から呼ぶ。
//     QueryVideoMemoryInfo ×2（ローカル / 非ローカル）と D3D12MA::Allocator::GetBudget だけ。割り当てなし。
//     計測値（直近 / 平均 / 最大のマイクロ秒）を get_vram_budget の tickUs に出す。
//   ・予算の変化は RegisterVideoMemoryBudgetChangeNotificationEvent のイベントで数える（ポーリングで 0 待ち）。
//   ・縮退そのものはしない（MCP-09 / AS-2。ここは数字を出すだけ）。
//   ・「他のプロセスの使用量」は PDH の "GPU Adapter Memory" の合計 − このプロセスの使用量（on demand。1.5 秒キャッシュ）。
//     取れないときは unknown とし、計測の合否は Budget だけで判定する（perf_gate が source を見て判断できる）。
// ===========================================================================
#include <Windows.h>

#include <directx/d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <D3D12MemAlloc.h>

#include <nlohmann/json_fwd.hpp>

#include <atomic>
#include <mutex>
#include <string>

#include "core/Types.h"

namespace dx12e
{

// ---- 純ロジック（デバイス無しでテストできる）----------------------------------------------------------------

enum class VramPressure : u8 { Ok = 0, High = 1, Critical = 2 };   // High = 85% 超、Critical = 95% 超

constexpr double kVramPressureHigh     = 0.85;
constexpr double kVramPressureCritical = 0.95;
constexpr double kVramPressureHysteresis = 0.02;   // 下がるときは閾値 − 2% を下回るまで戻さない（ログのばたつき止め）
constexpr u64    kVramMeasureGateBytes = 6ull * 1024 * 1024 * 1024 + 512ull * 1024 * 1024;   // PP §3.3: 6.5 GiB

const char* VramPressureName(VramPressure p);
// usage / budget から圧力を決める。prev を渡すと下がるときだけヒステリシスが効く。budget==0 は Ok。
VramPressure VramPressureNext(VramPressure prev, u64 usage, u64 budget);
// |a − b| / max(b, 1) × 100。
double VramDiffPercent(u64 a, u64 b);

// PP §3.3 の実行時の確認: Budget − 他のプロセスの使用量が閾値（6.5 GiB）未満なら perf_gate と VRAM の計測は中止して記録する。
struct VramMeasureGate
{
    i64  availableBytes = 0;    // budget − otherProcesses（負になりうる）
    bool ok             = false;
};
VramMeasureGate VramMeasureGateFor(u64 budgetBytes, u64 otherProcessesBytes, u64 thresholdBytes = kVramMeasureGateBytes);

// 'gpu.tightAlignment' の読み取り（editor_state.json の "prefs" から。壊れた JSON / 型違い / 無し は fallback）。
bool VramReadTightAlignmentPref(const std::string& editorStateJson, bool fallback);
// 環境変数 DX12E_GPU_TIGHT_ALIGNMENT（1 / 0 / true / false / on / off）の解釈。解釈できなければ false を返し out は触らない。
bool VramParseBoolText(const char* text, bool& out);

// ---- 実体 -------------------------------------------------------------------------------------------------

struct VramSegment
{
    // DXGI（IDXGIAdapter3::QueryVideoMemoryInfo。このプロセスの値）
    u64 budget = 0, usage = 0, availableForReservation = 0, currentReservation = 0;
    // D3D12MA（GetBudget。Stats はライブラリが管理するブロック / 割り当て）
    u64 maBudget = 0, maUsage = 0, maBlockBytes = 0, maAllocationBytes = 0;
    u32 maBlockCount = 0, maAllocationCount = 0;
};

struct VramSnapshot
{
    bool         valid = false;          // 一度でも Tick が成功した
    VramSegment  local;
    VramSegment  nonLocal;
    VramPressure pressure = VramPressure::Ok;       // ローカルの DXGI usage / budget
    u64          dedicatedTotalBytes = 0;           // DXGI_ADAPTER_DESC::DedicatedVideoMemory
    u64          gpuUploadHeapBytes  = 0;           // CF4 の GPU Upload Heap の確保の合計（ローカルの VRAM の内数）
    u64          frames              = 0;           // Tick の回数
    u64          budgetChangeEvents  = 0;           // 予算の変化の通知の回数
    u64          pressureEvents      = 0;           // 圧力が上がった回数
    u64          residencyHighCount  = 0;           // SetResidencyHigh を呼んだ回数（成功のみ）
    double       tickUsLast = 0, tickUsAvg = 0, tickUsMax = 0;
};

struct VramOtherProcesses
{
    bool known = false;                  // PDH から取れた
    u64  bytes = 0;                      // アダプタ全体の Dedicated Usage − このプロセスの使用量（known のときだけ意味がある）
    u64  adapterUsageBytes = 0;          // アダプタ全体の Dedicated Usage
};

class VramBudget
{
public:
    // GraphicsDevice::Initialize（アロケータの作成の直後）が呼ぶ。Active() をこのインスタンスへ向ける。
    static VramBudget* Create(IDXGIAdapter1* adapter, ID3D12Device* device, D3D12MA::Allocator* allocator);
    // GraphicsDevice のデストラクタ（アロケータの解放の前）が呼ぶ。allocator が今の Active のものと一致するときだけ消す。
    static void Destroy(D3D12MA::Allocator* allocator);
    static VramBudget* Active();

    ~VramBudget();

    // 毎フレーム 1 回（AppAccess::BackendFrameTick）。失敗しても例外を投げない。
    void Tick();
    // 最新のスナップショット（コピー）。
    VramSnapshot Snapshot() const;
    // 今この瞬間の DXGI の値を直接取る（Tick を待たず、get_vram_budget の ±1% 比較に使う）。
    bool QueryDxgiNow(VramSegment& local, VramSegment& nonLocal) const;

    // 画面サイズの RT と深度などへ HIGH の residency priority を付ける（C が作成直後に呼ぶ。RQ-C15）。null は無視。
    // ID3D12Device1 が無い環境では何もしない。成功時 true。
    bool SetResidencyHigh(ID3D12Pageable* resource);

    // CF4: GPU Upload Heap の確保の合計（バイト）。確保で +、解放で − を渡す。0 を下回らない。
    void AddGpuUploadHeapBytes(i64 delta);

    // 他のプロセスの使用量（PDH）。1.5 秒キャッシュ。get_vram_budget の要求時だけ呼ぶ（毎フレームは呼ばない）。
    VramOtherProcesses QueryOtherProcesses();

    // Tight Alignment（D3D12MA 3.3 のタイトな配置）を使うか。アロケータの作成の前に GraphicsDevice が問い合わせる。
    //   優先順: 環境変数 DX12E_GPU_TIGHT_ALIGNMENT → エンジン設定 gpu.tightAlignment（editor_state.json の prefs）→ false。
    static bool TightAlignmentRequested();
    // 今のアロケータが Tight Alignment を有効にして作られたか（Create が記録）。
    //   実際に効いているか = 要求された && D3D12MA::Allocator::IsTightAlignmentSupported()（ドライバ / デバイスが非対応なら false）。
    bool TightAlignmentActive() const { return m_tightActive; }
    // ドライバ / デバイスが Tight Alignment に対応しているか（要求とは独立）。
    bool TightAlignmentSupported() const { return m_tightSupported; }
    // Create の前に GraphicsDevice が「これから有効にするか」を渡す（Create の引数を増やさないための 1 行）。
    static void NoteTightAlignment(bool active);

private:
    VramBudget() = default;
    VramBudget(const VramBudget&) = delete;
    VramBudget& operator=(const VramBudget&) = delete;

    void CloseNotification();
    bool QuerySegment(DXGI_MEMORY_SEGMENT_GROUP group, VramSegment& out) const;

    Microsoft::WRL::ComPtr<IDXGIAdapter3>  m_adapter3;
    Microsoft::WRL::ComPtr<ID3D12Device1>  m_device1;
    D3D12MA::Allocator*                    m_allocator = nullptr;   // 所有しない（GraphicsDevice が解放。Destroy が先に呼ばれる）
    LUID                                   m_luid{};
    u64                                    m_dedicatedTotal = 0;
    HANDLE                                 m_budgetEvent = nullptr;
    DWORD                                  m_budgetCookie = 0;
    bool                                   m_tightActive = false;
    bool                                   m_tightSupported = false;
    u32                                    m_frameIndex = 0;   // D3D12MA::SetCurrentFrameIndex へ渡す（予算のキャッシュを毎フレーム更新させる）

    mutable std::mutex                     m_mutex;
    VramSnapshot                           m_snap;
    double                                 m_tickUsSum = 0;
    std::atomic<u64>                       m_gpuUploadHeapBytes{0};
    bool                                   m_residencyWarned = false;

    // PDH（on demand）
    struct Pdh;
    Pdh*                                   m_pdh = nullptr;
    VramOtherProcesses                     m_other;
    u64                                    m_otherAtTickMs = 0;
};

// ---- AppAccess（lane-C:cf のブロック）から使う自由関数。C の所有ファイルへ VramBudget.h を include させないための窓口 ----
void VramBudgetFrameTick();                  // Active() があれば Tick()
nlohmann::json VramBudgetReport();           // get_vram_budget の result

} // namespace dx12e
