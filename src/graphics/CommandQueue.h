#pragma once

#include <Windows.h>

#include <directx/d3d12.h>
#include <wrl/client.h>

#include <source_location>
#include <vector>

#include "core/Types.h"

namespace dx12e
{

class GraphicsDevice;

class CommandQueue
{
public:
    CommandQueue() = default;
    ~CommandQueue();

    CommandQueue(const CommandQueue&) = delete;
    CommandQueue& operator=(const CommandQueue&) = delete;

    void Initialize(GraphicsDevice& device, D3D12_COMMAND_LIST_TYPE type);

    // DIRECT キューでは、実行の直前に UploadRing の Copy キューの転送（timeline フェンス）を GPU 側で待つ（W2-CF4。CPU は待たない）。
    void ExecuteCommandList(ID3D12GraphicsCommandList* cmdList);
    u64  Signal();
    void WaitForValue(u64 value);
    // loc は呼び出し元（既定引数で自動）。監査（BeginWaitIdleAudit〜EndWaitIdleAudit）の間だけ呼び出し元ごとに数える。
    void WaitIdle(std::source_location loc = std::source_location::current());
    // W2-CF4: GPU 側の待ち（このキューに積むコマンドを、fence が value に達するまで止める。CPU は待たない）。
    void GpuWait(ID3D12Fence* fence, u64 value);
    // W2-CF4: プロセス全体の WaitIdle の呼び出し回数（読み込みの経路で 0 回のままかを数える。受け入れのカウンタ）。
    static u64 WaitIdleCount();

    // シーン切替の計測（段 0 / 設計書 §4.4）: 監査中の WaitIdle を呼び出し元（ファイル・行・関数）ごとに数える。
    // 監査していないときの追加コストは atomic bool 1 回の読み取りだけ。メインスレッド以外からの呼び出しも数える（mutex）。
    struct WaitIdleSite
    {
        const char* file     = "";   // source_location の静的文字列（寿命は無期限）
        const char* function = "";
        u32         line     = 0;
        u32         count    = 0;
        double      totalMs  = 0.0;  // WaitIdle の中で待った時間の合計
        double      maxMs    = 0.0;
    };
    static void BeginWaitIdleAudit();                    // 前回の記録を捨てて監査を始める
    static std::vector<WaitIdleSite> EndWaitIdleAudit(); // 監査を止めて、呼び出し元ごとの集計（件数の多い順）を返す

    // 遅延解放(DeferredRelease)用: 最後に Signal した値 / GPU が完了した値
    u64  GetLastSignaledValue() const { return m_fenceValue; }
    u64  GetCompletedValue()    const { return m_fence->GetCompletedValue(); }

    ID3D12Fence*           GetFence() const { return m_fence.Get(); }
    ID3D12CommandQueue*    GetQueue() const { return m_queue.Get(); }
    // W2-CF4: UploadRing の転送のうち、この DIRECT キューが GPU 側の待ちを積み済みの fence 値。
    u64  UploadWaitedValue() const { return m_uploadWaited; }
    void SetUploadWaitedValue(u64 v) { m_uploadWaited = v; }
    D3D12_COMMAND_LIST_TYPE GetType()  const { return m_type; }

private:
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> m_queue;
    Microsoft::WRL::ComPtr<ID3D12Fence>        m_fence;
    u64                                        m_fenceValue = 0;
    HANDLE                                     m_fenceEvent = nullptr;
    u64                                        m_uploadWaited = 0;
    bool                                       m_uploadAttached = false;   // UploadRing へ DIRECT キューとして数えた
    D3D12_COMMAND_LIST_TYPE                    m_type = D3D12_COMMAND_LIST_TYPE_DIRECT;
};

} // namespace dx12e
