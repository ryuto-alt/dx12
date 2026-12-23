#pragma once
// ===========================================================================
// UploadRing（W2-CF4。F1-c）: アセット転送を Copy キューへ出し、Direct キューは GPU 側で待つ。
//
//   ・64MB のアップロードのリング（UPLOAD ヒープ。CPU の書き込み専用。作るのは最初の転送のとき）。リングに入らない物・空きが無いときは
//     専用の staging（その転送のフェンスが完了するまで保持）。CPU は GPU を待たない。
//   ・転送は Copy キューの timeline フェンス（このクラスの CommandQueue の fence）で完了を知らせる。リングの巻き戻し（RingAllocator::Reclaim）は
//     「GPU が完了したフェンスの値」だけを見る。
//   ・Direct キューは CommandQueue::ExecuteCommandList（と、フレーム先頭の RQ-C16）から WaitPendingOnDirect を呼び、
//     Wait(fence, 値)（GPU 側の待ち）を積む。続けて、転送した資源の COMMON → PIXEL_SHADER_RESOURCE の遷移を Direct で積む。
//   ・Copy キューで扱えない物（ミップの GPU 生成など）と UploadContext が無い呼び出しは、従来どおり Direct に残す（Texture::Initialize の同期の経路）。
//   ・GPU Upload Heap（ReBAR）: CPU が書くだけの定数バッファ用。合計 32MB まで（ReserveGpuUpload）。VramBudget の gpuUploadHeapBytes に出る。
//     CPU が読むバッファ（統計・readback）には使わない（書き込み結合のメモリで読みが極端に遅い）。
//
//   Active() は今のデバイスの 1 個（GraphicsDevice::Initialize が Create、デストラクタが Destroy。VramBudget と同じ作法）。
// ===========================================================================
#include <Windows.h>

#include <directx/d3d12.h>
#include <wrl/client.h>

#include <atomic>
#include <deque>
#include <memory>
#include <mutex>
#include <vector>

#include "core/Types.h"
#include "graphics/CommandQueue.h"

namespace dx12e
{

class GraphicsDevice;

// ---- 純ロジック: リングの割り当て（デバイス無しでテストできる）-----------------------------------------------------
//   割り当ては「区画（segment）」に積み、Seal(fence) で区画を閉じる。Reclaim(completed) は fence <= completed の区画だけを先頭から返す。
//   fence は 1 以上（0 = 開いている区画）。
class RingAllocator
{
public:
    explicit RingAllocator(u64 capacity) : m_capacity(capacity) {}

    // 連続した size バイト（align 揃え）を取る。取れなければ false（何も変えない）。size > capacity も false。
    bool Allocate(u64 size, u64 align, u64& offset);
    // 開いている区画を fence で閉じる（開いていなければ何もしない）。
    void Seal(u64 fence);
    // fence <= completed の閉じた区画を先頭から返す。開いている区画と、まだ完了していない区画は触らない。
    void Reclaim(u64 completed);

    u64  Used() const { return m_used; }
    u64  Capacity() const { return m_capacity; }
    u64  Head() const { return m_head; }
    bool HasOpen() const { return !m_segs.empty() && m_segs.back().fence == 0; }
    size_t SegmentCount() const { return m_segs.size(); }

private:
    struct Seg { u64 fence = 0; u64 bytes = 0; };
    std::deque<Seg> m_segs;
    u64 m_capacity = 0;
    u64 m_head = 0;
    u64 m_used = 0;
};

struct UploadRingStats
{
    u64 asyncTextures = 0;      // Copy キューで転送したテクスチャの数
    u64 asyncBuffers = 0;       // 同・バッファ（頂点 / インデックス）の数
    u64 asyncBytes = 0;         // 同・バイト数（フットプリントの合計）
    u64 copySubmits = 0;        // Copy キューへの Execute の回数
    u64 directWaits = 0;        // Direct キューへ積んだ GPU 側の待ちの回数
    u64 barrierBatches = 0;     // Direct で積んだ遷移のリストの数
    u64 dedicatedStaging = 0;   // リングに入らず専用の staging を使った回数
    u64 ringUsedBytes = 0;
    u64 ringPeakBytes = 0;
    u64 lastSubmitted = 0;      // Copy フェンスの最後の値
    u64 completed = 0;          // Copy フェンスの完了値
    u64 gpuUploadHeapBytes = 0; // ReserveGpuUpload の合計
};

class UploadRing
{
public:
    static constexpr u64 kRingBytes        = 64ull * 1024 * 1024;
    static constexpr u64 kGpuUploadBudget  = 32ull * 1024 * 1024;   // GPU Upload Heap の確保の合計の上限
    static constexpr u64 kFlushBytes       = 8ull * 1024 * 1024;    // 1 回の Copy の Execute にまとめる量の目安

    // GraphicsDevice::Initialize が呼ぶ。Active() をこのインスタンスへ向ける（前のがあれば先に壊す）。
    static UploadRing* Create(GraphicsDevice& device);
    // GraphicsDevice のデストラクタ（アロケータの解放の前）が呼ぶ。device が今の Active のものと一致するときだけ消す。
    static void Destroy(ID3D12Device* device);
    static UploadRing* Active();
    // DIRECT の CommandQueue が作られる / 壊れるたびに数える。1 本以上あるときだけ非同期を使う（実行の直前に待ちを積めるため）。
    static void NoteDirectQueue(int delta);

    ~UploadRing();

    // 非同期のアップロードを今使ってよいか（環境変数 DX12E_ASYNC_UPLOAD=0 で無効）。
    bool AsyncEnabled() const;

    // dst（DEFAULT ヒープ。COPY_DEST で作成済み）へ subresources をコピーする命令を Copy キューのバッチへ積む。
    // 成功すると dst は Direct 側で COMMON → PIXEL_SHADER_RESOURCE に遷移して使える（呼び出し側は m_currentState をそうする）。
    // false のときは何も積んでいない（同期の経路へ落とす）。
    bool UploadTexture(ID3D12Resource* dst, const D3D12_RESOURCE_DESC& desc, const D3D12_SUBRESOURCE_DATA* subresources,
                       u32 subresourceCount);

    // dst（DEFAULT ヒープのバッファ。COMMON で作成済み）へ bytes を写す命令を Copy キューのバッチへ積む。
    // 遷移は要らない: バッファは Copy の Execute の終わりに COMMON へ戻り、Direct で読むときに暗黙で読み取り状態へ上がる。
    // Direct は次の Execute の前に転送の完了を GPU 側で待つので、生成直後の描画と BLAS のビルドも転送後の中身を読む。
    // false のときは何も積んでいない。
    bool UploadBuffer(ID3D12Resource* dst, const void* data, u64 bytes);

    // 開いているバッチを Copy キューへ出す。出したフェンスの値（無ければ 0）。
    u64 Flush();

    // リングの空きバイト（返却済みを数え直した値。断片化は見ない目安）。呼び出し側のバックプレッシャー用:
    // 空きが足りないうちは次のフレームへ回し、専用の staging（dedicatedStaging）を増やさない。
    u64 FreeBytes();

    // Direct キューが、これまでの転送の完了を GPU 側で待つ（CPU は待たない）。未出のバッチは先に Flush する。
    // 積み済みなら何もしない（CommandQueue::ExecuteCommandList と、フレーム先頭の RQ-C16 の両方から呼ぶ）。
    void WaitPendingOnDirect(CommandQueue& direct);
    // 自前のキューで描く呼び出し側用: そのキューにも転送の完了を待たせる（遷移は積まない＝Direct の WaitPendingOnDirect を先に通すこと）。
    void WaitPendingOnQueue(ID3D12CommandQueue* queue);

    // テスト・終了処理用: 値が完了するまで CPU で待つ。
    void WaitCpu(u64 fenceValue);

    UploadRingStats Stats() const;

    // ---- GPU Upload Heap（ReBAR）----
    // 使える GPU か（caps と D3D12MA の両方。環境変数 DX12E_GPU_UPLOAD_HEAP=0 で無効）。
    bool GpuUploadSupported() const { return m_gpuUploadSupported; }
    // 合計 kGpuUploadBudget を超えない範囲で bytes を予約する（Active() が無い / 非対応 / 超過は false）。解放は ReleaseGpuUpload。
    static bool ReserveGpuUpload(u64 bytes);
    static void ReleaseGpuUpload(u64 bytes);

private:
    UploadRing() = default;
    UploadRing(const UploadRing&) = delete;
    UploadRing& operator=(const UploadRing&) = delete;

    struct CopyList
    {
        Microsoft::WRL::ComPtr<ID3D12CommandAllocator>    alloc;
        Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> list;
        u64 fence = 0;
    };
    struct Dedicated
    {
        Microsoft::WRL::ComPtr<ID3D12Resource> res;
        u64 fence = 0;   // 0 = まだバッチが出ていない
    };
    struct PendingBarrier
    {
        Microsoft::WRL::ComPtr<ID3D12Resource> res;
        u64 fence = 0;
    };
    struct DirectList
    {
        Microsoft::WRL::ComPtr<ID3D12CommandAllocator>    alloc;
        Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> list;
        u64 done = 0;    // m_directFence の値
    };

    bool Init(GraphicsDevice& device);
    bool EnsureRing();
    void ReclaimLocked();
    // staging を total バイト取る（リング。空かなければ専用の UPLOAD バッファ）。src + base へ書いてコピー元にする。
    bool StageLocked(u64 total, u64 align, ID3D12Resource*& src, u8*& cpu, u64& base);
    u64  FlushLocked();
    bool BeginBatchLocked();
    void BarrierBatchLocked(CommandQueue& direct);

    Microsoft::WRL::ComPtr<ID3D12Device> m_device;
    bool                                 m_gpuUploadSupported = false;
    bool                                 m_asyncDisabled = false;

    mutable std::mutex                   m_mutex;
    CommandQueue                         m_copyQueue;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_ring;
    u8*                                  m_ringMapped = nullptr;
    RingAllocator                        m_alloc{kRingBytes};
    std::vector<std::unique_ptr<CopyList>> m_copyLists;
    CopyList*                            m_open = nullptr;
    u64                                  m_openBytes = 0;
    std::vector<Dedicated>               m_dedicated;
    std::vector<PendingBarrier>          m_barriers;
    std::vector<PendingBarrier>          m_buffers;    // 転送中のバッファ（コピーが終わるまで参照を持つ。遷移は積まない）
    std::vector<std::unique_ptr<DirectList>> m_directLists;
    Microsoft::WRL::ComPtr<ID3D12Fence>  m_directFence;
    u64                                  m_directValue = 0;

    std::atomic<u64>                     m_lastSubmitted{0};
    std::atomic<bool>                    m_openHasData{false};
    std::atomic<u64>                     m_gpuUploadBytes{0};
    UploadRingStats                      m_stats;
};

// Texture::Initialize へ「この呼び出しは非同期でよい」と伝える。スレッドごとの入れ子可能な範囲。
// 渡されない（Current() が null の）ときは従来の同期の経路（1 件ずつの staging と Direct の cmdList）。
class UploadContext
{
public:
    UploadContext();
    ~UploadContext();
    UploadContext(const UploadContext&) = delete;
    UploadContext& operator=(const UploadContext&) = delete;

    // 今のスレッドの範囲が有効で、リングが非同期を使える間だけ非 null。
    static UploadRing* Ring();

private:
    UploadRing* m_ring = nullptr;
    UploadContext* m_prev = nullptr;
};

} // namespace dx12e
