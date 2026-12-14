// JobSystem（core/jobs/JobSystem.h）のテスト。
//   順序（優先度）/ 結果と例外の伝播 / Then / WhenAll / 取り消し / 終了時の join / Background の同時本数の上限。
// ワーカーは 1 本にして順序を決定的にする（先頭のジョブでワーカーを塞ぎ、その間に残りを積む）。
#include "core/jobs/JobSystem.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <future>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace dx12e::jobs;

static int g_failed = 0, g_checks = 0;
#define CHECK(cond)                                                                    \
    do {                                                                               \
        ++g_checks;                                                                    \
        if (!(cond)) { std::printf("FAIL: %s (%s:%d)\n", #cond, __FILE__, __LINE__); ++g_failed; } \
    } while (0)

namespace
{
// 「ゲート」: 開くまで Submit したジョブを走らせない（ワーカーを塞ぐ）ための簡単なラッチ
struct Gate
{
    std::promise<void> p;
    std::shared_future<void> f = p.get_future().share();
    std::atomic<bool> entered{false};
    void Open() { p.set_value(); }
    void Block() { entered = true; f.wait(); }
};

bool WaitUntil(const std::function<bool()>& pred, int timeoutMs = 5000)
{
    const auto t0 = std::chrono::steady_clock::now();
    while (!pred())
    {
        if (std::chrono::steady_clock::now() - t0 > std::chrono::milliseconds(timeoutMs)) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

void TestOrder()
{
    JobSystem sys(1);
    Gate gate;
    auto blocker = sys.Submit([&] { gate.Block(); }, Priority::Critical);
    CHECK(WaitUntil([&] { return gate.entered.load(); }));

    std::mutex m;
    std::vector<std::string> order;
    auto push = [&](const char* s) { return [&, s] { std::lock_guard<std::mutex> lk(m); order.push_back(s); }; };
    auto bg  = sys.Submit(push("bg1"),   Priority::Background);
    auto bg2 = sys.Submit(push("bg2"),   Priority::Background);
    auto nm  = sys.Submit(push("normal"), Priority::Normal);
    auto cr  = sys.Submit(push("crit"),   Priority::Critical);
    auto cr2 = sys.Submit(push("crit2"),  Priority::Critical);
    CHECK(sys.PendingCount() == 5);
    gate.Open();
    bg.Wait(); bg2.Wait(); nm.Wait(); cr.Wait(); cr2.Wait(); blocker.Wait();
    // 同じ優先度では投入順、優先度は Critical > Normal > Background
    const std::vector<std::string> want = {"crit", "crit2", "normal", "bg1", "bg2"};
    CHECK(order == want);
}

void TestResultAndException()
{
    JobSystem sys(2);
    auto h = sys.Submit([] { return 41 + 1; });
    h.Wait();
    CHECK(h.IsDone() && h.Succeeded() && h.Get() == 42);

    auto v = sys.Submit([] {});
    v.Wait();
    CHECK(v.Succeeded());
    v.Get();   // void でも呼べる

    auto bad = sys.Submit([]() -> int { throw std::runtime_error("boom"); });
    bad.Wait();
    CHECK(bad.IsDone() && bad.Failed() && !bad.Succeeded());
    bool caught = false;
    try { bad.Get(); } catch (const std::runtime_error& e) { caught = std::string(e.what()) == "boom"; }
    CHECK(caught);
    caught = false;
    try { bad.Rethrow(); } catch (const std::runtime_error&) { caught = true; }
    CHECK(caught);
    CHECK(bad.Error() != nullptr);

    // 例外を投げた後もワーカーは生きている
    auto after = sys.Submit([] { return 7; });
    after.Wait();
    CHECK(after.Get() == 7);

    // 未完了の Get は logic_error
    Gate gate;
    JobSystem one(1);
    auto blk = one.Submit([&] { gate.Block(); });
    CHECK(WaitUntil([&] { return gate.entered.load(); }));
    auto pend = one.Submit([] { return 1; });
    bool logic = false;
    try { (void)pend.Get(); } catch (const std::logic_error&) { logic = true; }
    CHECK(logic);
    CHECK(!pend.IsDone());
    gate.Open();
    pend.Wait();
    CHECK(pend.Get() == 1);
}

void TestThen()
{
    JobSystem sys(2);
    auto a = sys.Submit([] { return 10; });
    auto b = a.Then([](const int& x) { return x * 2; });
    auto c = b.Then([](const int& x) { return std::to_string(x); });
    c.Wait();
    CHECK(c.Succeeded() && c.Get() == "20");

    // 前が失敗 → fn は走らず、失敗が伝わる
    std::atomic<int> ran{0};
    auto bad = sys.Submit([]() -> int { throw std::runtime_error("x"); });
    auto next = bad.Then([&](const int&) { ++ran; return 1; });
    next.Wait();
    CHECK(next.Failed() && ran == 0);

    // void → Then
    auto v = sys.Submit([] {});
    auto w = v.Then([&] { ++ran; return 5; });
    w.Wait();
    CHECK(w.Get() == 5 && ran == 1);

    // 完了済みのハンドルへの Then もすぐ走る
    auto done = sys.Submit([] { return 3; });
    done.Wait();
    auto late = done.Then([](const int& x) { return x + 1; });
    late.Wait();
    CHECK(late.Get() == 4);
}

void TestWhenAll()
{
    JobSystem sys(3);
    std::atomic<int> sum{0};
    std::vector<JobHandle<int>> hs;
    for (int i = 1; i <= 8; ++i) hs.push_back(sys.Submit([&sum, i] { sum += i; return i; }));
    auto all = sys.WhenAll(hs);
    all.Wait();
    CHECK(all.Succeeded() && sum == 36);

    std::vector<JobHandle<int>> empty;
    auto none = sys.WhenAll(empty);
    CHECK(none.IsDone() && none.Succeeded());

    // 1 つ失敗 → 失敗の例外を持つ
    std::vector<JobHandle<int>> mix;
    mix.push_back(sys.Submit([] { return 1; }));
    mix.push_back(sys.Submit([]() -> int { throw std::logic_error("first"); }));
    mix.push_back(sys.Submit([] { return 3; }));
    auto bad = sys.WhenAll(mix);
    bad.Wait();
    CHECK(bad.Failed());
    bool caught = false;
    try { bad.Rethrow(); } catch (const std::logic_error&) { caught = true; }
    CHECK(caught);
}

void TestCancel()
{
    JobSystem sys(1);
    Gate gate;
    auto blk = sys.Submit([&] { gate.Block(); }, Priority::Critical);
    CHECK(WaitUntil([&] { return gate.entered.load(); }));
    std::atomic<int> ran{0};
    auto a = sys.Submit([&] { ++ran; return 1; });
    auto b = a.Then([&](const int&) { ++ran; return 2; });
    a.Cancel();
    gate.Open();
    a.Wait(); b.Wait();
    CHECK(a.Cancelled() && b.Cancelled() && ran == 0);
    bool threw = false;
    try { (void)a.Get(); } catch (const std::runtime_error&) { threw = true; }
    CHECK(threw);
    // 走り終わったものを Cancel しても結果は変わらない
    auto c = sys.Submit([] { return 5; });
    c.Wait();
    c.Cancel();
    CHECK(c.Succeeded() && c.Get() == 5);
}

void TestShutdownJoins()
{
    std::atomic<bool> finished{false};
    JobHandle<void> running;
    JobHandle<int>  queued;
    {
        JobSystem sys(1);
        Gate gate;
        running = sys.Submit([&] {
            gate.Block();
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            finished = true;
        });
        CHECK(WaitUntil([&] { return gate.entered.load(); }));
        queued = sys.Submit([] { return 1; });
        std::thread opener([&] { std::this_thread::sleep_for(std::chrono::milliseconds(20)); gate.Open(); });
        sys.Shutdown();   // 走行中を待つ。未着手は取り消し
        opener.join();
    }
    CHECK(finished.load());
    CHECK(running.Succeeded());
    CHECK(queued.Cancelled());

    // 終了後の Submit は取り消し済みで返る
    JobSystem sys2(1);
    sys2.Shutdown();
    auto late = sys2.Submit([] { return 1; });
    CHECK(late.Cancelled());
}

void TestBackgroundThrottle()
{
    auto measure = [](bool userActive) {
        JobSystem sys(4);
        sys.SetUserActiveProbe([userActive] { return userActive; });
        std::atomic<int> cur{0}, peak{0};
        std::vector<JobHandle<void>> hs;
        for (int i = 0; i < 8; ++i)
            hs.push_back(sys.Submit([&] {
                const int n = ++cur;
                int p = peak.load();
                while (n > p && !peak.compare_exchange_weak(p, n)) {}
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
                --cur;
            }, Priority::Background));
        for (auto& h : hs) h.Wait();
        return peak.load();
    };
    CHECK(measure(true) == 1);    // 操作中: 1 本まで
    CHECK(measure(false) >= 2);   // 離席中: 並列に走る

    // Critical は操作中でも Background に塞がれない
    JobSystem sys(2);
    sys.SetUserActiveProbe([] { return true; });
    Gate gate;
    auto bg = sys.Submit([&] { gate.Block(); }, Priority::Background);
    CHECK(WaitUntil([&] { return gate.entered.load(); }));
    auto cr = sys.Submit([] { return 9; }, Priority::Critical);
    CHECK(WaitUntil([&] { return cr.IsDone(); }));
    CHECK(cr.Get() == 9);
    // 2 本目の Background は、1 本目が塞いでいる間は走らない
    std::atomic<bool> bg2ran{false};
    auto bg2 = sys.Submit([&] { bg2ran = true; }, Priority::Background);
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    CHECK(!bg2ran.load());
    gate.Open();
    bg.Wait(); bg2.Wait();
    CHECK(bg2ran.load());
}

void TestGlobal()
{
    auto& g = JobSystem::Global();
    auto h = g.Submit([] { return 123; });
    h.Wait();
    CHECK(h.Get() == 123);
    JobSystem::ShutdownGlobal();
    // 終了後にもう一度 Global() を呼ぶと作り直される
    auto h2 = JobSystem::Global().Submit([] { return 1; });
    h2.Wait();
    CHECK(h2.Succeeded());
    JobSystem::ShutdownGlobal();
}
} // namespace

int main()
{
    TestOrder();
    TestResultAndException();
    TestThen();
    TestWhenAll();
    TestCancel();
    TestShutdownJoins();
    TestBackgroundThrottle();
    TestGlobal();
    std::printf("jobs_test: %d checks, %d failures\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
