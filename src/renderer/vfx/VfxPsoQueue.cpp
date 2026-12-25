#include "renderer/vfx/VfxPsoQueue.h"

#include <Windows.h>

#include <algorithm>
#include <exception>

#include "core/Logger.h"
#include "graphics/PsoCache.h"

using Microsoft::WRL::ComPtr;

namespace dx12e::vfx
{

PsoQueue& PsoQueue::Get()
{
    static PsoQueue q;
    return q;
}

PsoQueue::Handle PsoQueue::Submit(std::function<void()> run, bool front)
{
    auto job = std::make_shared<Job>();
    job->m_run = std::move(run);
    {
        std::lock_guard<std::mutex> lk(m_mu);
        m_stop = false;
        if (front) m_queue.push_front(job);
        else       m_queue.push_back(job);
        m_pending.fetch_add(1);
        // 半分のコアで、主スレッドより低い優先度。描画と物理を遅らせない
        const u32 most = std::clamp(std::thread::hardware_concurrency() / 2, 2u, 8u);
        if (m_threads.size() < most) m_threads.emplace_back([this] { Worker(); });
    }
    m_work.notify_one();
    return job;
}

void PsoQueue::Run(Job& job)
{
    try { job.m_run(); }
    catch (const std::exception& e) { Logger::Warn("UnoFX: PSO を作る途中で失敗: {}", e.what()); }
    job.m_run = nullptr;
    {
        std::lock_guard<std::mutex> lk(m_mu);
        job.m_state.store(2, std::memory_order_release);
        m_pending.fetch_sub(1);
    }
    m_done.notify_all();
}

void PsoQueue::Worker()
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    for (;;)
    {
        Handle job;
        {
            std::unique_lock<std::mutex> lk(m_mu);
            m_work.wait(lk, [this] { return m_stop || !m_queue.empty(); });
            if (m_stop) return;
            job = std::move(m_queue.front());
            m_queue.pop_front();
            job->m_state.store(1);
        }
        Run(*job);
    }
}

void PsoQueue::Wait(const Handle& job)
{
    if (!job || job->Done()) return;
    {
        std::unique_lock<std::mutex> lk(m_mu);
        const auto it = std::find(m_queue.begin(), m_queue.end(), job);
        if (it == m_queue.end())
        {
            m_done.wait(lk, [&] { return job->Done(); });
            return;
        }
        m_queue.erase(it);
        job->m_state.store(1);
    }
    Run(*job);
}

void PsoQueue::Hurry(const Handle& job)
{
    if (!job || job->Done()) return;
    std::lock_guard<std::mutex> lk(m_mu);
    const auto it = std::find(m_queue.begin(), m_queue.end(), job);
    if (it == m_queue.end() || it == m_queue.begin()) return;
    Handle h = std::move(*it);
    m_queue.erase(it);
    m_queue.push_front(std::move(h));
}

void PsoQueue::Stop()
{
    std::vector<std::thread> threads;
    std::deque<Handle> dropped;
    {
        std::lock_guard<std::mutex> lk(m_mu);
        m_stop = true;
        threads.swap(m_threads);
        dropped.swap(m_queue);
        for (const Handle& j : dropped) { j->m_state.store(2, std::memory_order_release); m_pending.fetch_sub(1); }
    }
    m_work.notify_all();
    m_done.notify_all();
    for (std::thread& t : threads) t.join();
}

namespace
{
template <class Desc, class Cached, class Raw>
ComPtr<ID3D12PipelineState> Make(const Desc& desc, const char* name, Cached cached, Raw raw)
{
    if (PsoCache* c = PsoCache::Active())
    {
        try { if (ComPtr<ID3D12PipelineState> p = cached(*c, desc, name)) return p; }   // 空 = まだ開いていない
        catch (const std::exception&) { return nullptr; }
    }
    ComPtr<ID3D12PipelineState> p;
    if (FAILED(raw(desc, p))) p.Reset();
    return p;
}
} // namespace

ComPtr<ID3D12PipelineState> MakePso(ID3D12Device* dev, const D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc, const char* name)
{
    return Make(desc, name, [](PsoCache& c, const auto& d, const char* n) { return c.CreateGraphics(d, n); },
                [dev](const auto& d, ComPtr<ID3D12PipelineState>& p) { return dev->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&p)); });
}

ComPtr<ID3D12PipelineState> MakePso(ID3D12Device* dev, const D3D12_COMPUTE_PIPELINE_STATE_DESC& desc, const char* name)
{
    return Make(desc, name, [](PsoCache& c, const auto& d, const char* n) { return c.CreateCompute(d, n); },
                [dev](const auto& d, ComPtr<ID3D12PipelineState>& p) { return dev->CreateComputePipelineState(&d, IID_PPV_ARGS(&p)); });
}

bool MakeRootSignature(ID3D12Device* dev, const D3D12_ROOT_SIGNATURE_DESC& desc, ComPtr<ID3D12RootSignature>& out)
{
    ComPtr<ID3DBlob> blob, err;
    if (FAILED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err))) return false;
    if (FAILED(dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&out)))) return false;
    PsoCacheTagRootSignature(out.Get(), blob->GetBufferPointer(), blob->GetBufferSize());
    return true;
}

} // namespace dx12e::vfx
