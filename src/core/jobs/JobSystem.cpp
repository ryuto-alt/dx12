#include "core/jobs/JobSystem.h"

#include <algorithm>
#include <chrono>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

namespace dx12e::jobs
{

namespace
{
std::mutex                  g_globalM;
std::unique_ptr<JobSystem>  g_global;

// 最後の入力からの秒数。取れなければ「離席中」とみなさず大きな値にはしない（0 = 操作中）。
double SecondsSinceLastInput()
{
    LASTINPUTINFO li{};
    li.cbSize = sizeof(li);
    if (!GetLastInputInfo(&li)) return 0.0;
    const DWORD now = GetTickCount();
    return static_cast<double>(static_cast<DWORD>(now - li.dwTime)) / 1000.0;   // DWORD の差で一周（49 日）に強い
}
} // namespace

JobSystem::JobSystem(unsigned workers)
{
    if (workers == 0)
    {
        const unsigned hc = std::max(1u, std::thread::hardware_concurrency());
        workers = hc > 4 ? hc - 2 : 2u;
    }
    m_threads.reserve(workers);
    for (unsigned i = 0; i < workers; ++i)
        m_threads.emplace_back([this] { WorkerMain(); });
}

JobSystem::~JobSystem() { Shutdown(); }

JobSystem& JobSystem::Global()
{
    std::lock_guard<std::mutex> lk(g_globalM);
    if (!g_global) g_global = std::make_unique<JobSystem>();
    return *g_global;
}

void JobSystem::ShutdownGlobal()
{
    std::unique_ptr<JobSystem> sys;
    {
        std::lock_guard<std::mutex> lk(g_globalM);
        sys = std::move(g_global);
    }
    // デストラクタ（= Shutdown）は mutex の外で
}

void JobSystem::SetUserActiveProbe(std::function<bool()> probe)
{
    std::lock_guard<std::mutex> lk(m_m);
    m_probe = std::move(probe);
    m_cv.notify_all();   // 上限が変わるので待っているワーカーを起こす
}

bool JobSystem::UserActive() const
{
    // m_m を持った状態で呼ばれる（m_probe の読み取りのため）。プローブはロックを取らない関数であること。
    if (m_probe) return m_probe();
    return SecondsSinceLastInput() < kUserActiveWindowSec;
}

unsigned JobSystem::BackgroundLimit() const
{
    std::lock_guard<std::mutex> lk(m_m);
    return UserActive() ? 1u : static_cast<unsigned>(m_threads.size());
}

size_t JobSystem::PendingCount() const
{
    std::lock_guard<std::mutex> lk(m_m);
    return m_q[0].size() + m_q[1].size() + m_q[2].size();
}

size_t JobSystem::RunningCount() const
{
    std::lock_guard<std::mutex> lk(m_m);
    return m_running;
}

void JobSystem::Enqueue(Priority prio, std::function<void()> run, std::function<void()> cancelled,
                        std::shared_ptr<detail::StateBase> state)
{
    bool rejected = false;
    {
        std::lock_guard<std::mutex> lk(m_m);
        if (m_stop) rejected = true;
        else m_q[static_cast<size_t>(prio)].push_back(Item{std::move(run), cancelled, std::move(state)});
    }
    if (rejected) { cancelled(); return; }   // 終了処理中に来たものは走らせず取り消し済みにする
    m_cv.notify_one();
}

bool JobSystem::PopLocked(Item& out)
{
    // Critical → Normal → Background。Background は同時本数の上限つき。
    for (size_t p = 0; p < 3; ++p)
    {
        auto& q = m_q[p];
        if (q.empty()) continue;
        if (p == static_cast<size_t>(Priority::Background))
        {
            const unsigned limit = UserActive() ? 1u : static_cast<unsigned>(m_threads.size());
            if (m_runningBackground >= limit) continue;
            ++m_runningBackground;
        }
        out = std::move(q.front());
        q.pop_front();
        // 取り出したのが Background かどうかは worker 側が優先度で覚える（下の isBg）
        return true;
    }
    return false;
}

void JobSystem::WorkerMain()
{
    for (;;)
    {
        Item item;
        bool isBg = false;
        {
            std::unique_lock<std::mutex> lk(m_m);
            for (;;)
            {
                if (m_stop) return;
                const unsigned bgBefore = m_runningBackground;
                if (PopLocked(item)) { isBg = (m_runningBackground != bgBefore); break; }
                // Background が上限で待たされているだけのときは、操作中 → 離席の変化を拾うため時々起きる
                if (!m_q[2].empty()) m_cv.wait_for(lk, std::chrono::milliseconds(250));
                else m_cv.wait(lk);
            }
            ++m_running;
        }
        item.run();
        {
            std::lock_guard<std::mutex> lk(m_m);
            --m_running;
            if (isBg) --m_runningBackground;
        }
        // 上限で待っていた Background を次に進める / Shutdown の待ちを起こす
        m_cv.notify_all();
    }
}

void JobSystem::Shutdown()
{
    std::vector<Item> cancelled;
    std::vector<std::thread> threads;
    {
        std::lock_guard<std::mutex> lk(m_m);
        if (m_stop && m_threads.empty()) return;
        m_stop = true;
        for (auto& q : m_q)
        {
            for (auto& it : q) cancelled.push_back(std::move(it));
            q.clear();
        }
        threads.swap(m_threads);
    }
    m_cv.notify_all();
    for (auto& t : threads)
        if (t.joinable()) t.join();
    // 着手していなかったものは取り消し済みで完了させる（継続・待っている側を起こす）
    for (auto& it : cancelled)
        if (it.onCancel) it.onCancel();
}

} // namespace dx12e::jobs
