#pragma once
// ===========================================================================
// UnoFX の PSO を裏で作る列。初めて出すエフェクトで主スレッドを止めないためのもの（1 本 20〜700ms かかることがある）。
//   * Submit で積み、Done() になったら使う。Wait は、まだ着手していなければ呼んだスレッドで作り、作っている途中なら終わりを待つ。
//   * 作るのは MakePso。PsoCache があれば通すので、2 回目の起動からはディスクから引く。無ければ・止めてあれば素の作成。
//   * PsoCache とデバイスより先に Stop() する（Application の終了処理と ~VfxSystem）。Stop の後に積むと、また動きだす。
// ===========================================================================
#include <directx/d3d12.h>
#include <wrl/client.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "core/Types.h"

namespace dx12e::vfx
{

class PsoQueue
{
public:
    struct Job
    {
        bool Done() const { return m_state.load(std::memory_order_acquire) == 2; }
    private:
        friend class PsoQueue;
        std::function<void()> m_run;
        std::atomic<int>      m_state{0};   // 0 待ち / 1 作っている / 2 終わった（Stop で捨てたときも 2。結果は空のまま）
    };
    using Handle = std::shared_ptr<Job>;

    static PsoQueue& Get();
    PsoQueue() = default;
    ~PsoQueue() { Stop(); }
    PsoQueue(const PsoQueue&) = delete;
    PsoQueue& operator=(const PsoQueue&) = delete;

    // front = 今すぐ要るもの（先読みより先に作る）。run の例外は飲む（作れなかった扱い）
    Handle Submit(std::function<void()> run, bool front = false);
    void   Wait(const Handle& job);
    void   Hurry(const Handle& job);   // 待っているだけなら列の先頭へ
    u32    Pending() const { return m_pending.load(); }   // 待ち + 作っている途中
    void   Stop();

private:
    void Run(Job& job);
    void Worker();

    mutable std::mutex       m_mu;
    std::condition_variable  m_work, m_done;
    std::deque<Handle>       m_queue;
    std::vector<std::thread> m_threads;
    std::atomic<u32>         m_pending{0};
    bool                     m_stop = false;
};

// どのスレッドからでもよい。作れなければ null
Microsoft::WRL::ComPtr<ID3D12PipelineState> MakePso(ID3D12Device* dev, const D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc, const char* name);
Microsoft::WRL::ComPtr<ID3D12PipelineState> MakePso(ID3D12Device* dev, const D3D12_COMPUTE_PIPELINE_STATE_DESC& desc, const char* name);
// ルートシグネチャを作り、PsoCache の鍵に入るように印を付ける（印が無いと PsoCache は素通しになる）
bool MakeRootSignature(ID3D12Device* dev, const D3D12_ROOT_SIGNATURE_DESC& desc, Microsoft::WRL::ComPtr<ID3D12RootSignature>& out);

} // namespace dx12e::vfx
