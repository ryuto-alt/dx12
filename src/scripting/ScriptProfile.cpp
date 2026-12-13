#include "scripting/ScriptProfile.h"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstring>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace dx12e::scriptprofile
{

namespace
{
struct Slot
{
    Entry         pub;
    double        curMs      = 0.0;   // このフレームの合計
    double        curMax     = 0.0;   // 現在の窓の最大
    double        prevMax    = 0.0;   // 1 つ前の窓の最大
    std::uint64_t lastFrame  = 0;     // 最後に呼ばれたフレーム
    bool          fresh      = true;  // avg / frameMs の初期化待ち
};

std::atomic<bool>                            g_enabled{ true };
std::vector<Slot>                            g_slots;
std::unordered_map<std::uint64_t, std::size_t> g_index;
std::uint64_t                                g_frame = 1;

constexpr double kAvgAlpha   = 0.10;   // 1 回あたりの平均の EMA
constexpr double kFrameAlpha = 0.10;   // フレームあたりの合計の EMA

// メインスレッドしか触らない約束の確認（デバッグビルドのみ）。最初に呼んだスレッドを持ち主にする。Reset で解除。
std::atomic<std::thread::id> g_owner{};
void AssertMainThread()
{
#ifndef NDEBUG
    std::thread::id none{};
    const std::thread::id me = std::this_thread::get_id();
    if (!g_owner.compare_exchange_strong(none, me)) assert(none == me && "scriptprofile はメイン（Lua を動かす）スレッドからだけ呼ぶ");
#endif
}

std::mutex                         g_internMu;
std::unordered_set<std::string>    g_interned;   // 要素への参照は rehash でも無効にならない

std::uint64_t Fnv(const char* s, std::size_t n, std::uint64_t h)
{
    for (std::size_t i = 0; i < n; ++i)
    {
        h ^= static_cast<unsigned char>(s[i]);
        h *= 1099511628211ull;
    }
    return h;
}

void Compact()
{
    std::vector<Slot> keep;
    keep.reserve(g_slots.size());
    for (auto& s : g_slots)
        if (g_frame - s.lastFrame <= static_cast<std::uint64_t>(kStaleFrames)) keep.push_back(std::move(s));
    g_slots.swap(keep);
    g_index.clear();
    for (std::size_t i = 0; i < g_slots.size(); ++i)
    {
        const auto& p = g_slots[i].pub;
        std::uint64_t h = Fnv(p.script.data(), p.script.size(), 1469598103934665603ull);
        h = Fnv("\x1f", 1, h);
        h = Fnv(p.callback.data(), p.callback.size(), h);
        g_index[h] = i;
    }
}
} // namespace

void SetEnabled(bool on) { g_enabled.store(on, std::memory_order_relaxed); }
bool Enabled() { return g_enabled.load(std::memory_order_relaxed); }

const std::string* Intern(const std::string& s)
{
    static const std::string kOverflow = "(多すぎる)";
    std::lock_guard<std::mutex> lk(g_internMu);
    const auto it = g_interned.find(s);
    if (it != g_interned.end()) return &*it;
    if (g_interned.size() >= static_cast<std::size_t>(kMaxInterned)) return &kOverflow;
    return &*g_interned.insert(s).first;
}

void Record(const std::string* script, const char* callback, double ms)
{
    if (!Enabled()) return;
    AssertMainThread();
    static const std::string kUnknown = "(unknown)";
    const std::string& sc = (script && !script->empty()) ? *script : kUnknown;
    const char* cb = callback ? callback : "other";

    std::uint64_t h = Fnv(sc.data(), sc.size(), 1469598103934665603ull);
    h = Fnv("\x1f", 1, h);
    h = Fnv(cb, std::strlen(cb), h);

    std::size_t idx;
    auto it = g_index.find(h);
    if (it != g_index.end())
    {
        idx = it->second;
    }
    else
    {
        if (g_slots.size() >= static_cast<std::size_t>(kMaxEntries))
        {
            // 満杯: frameMs がいちばん小さい項目を追い出して、その場所へ新しい項目を入れる
            std::size_t victim = 0;
            for (std::size_t i = 1; i < g_slots.size(); ++i)
                if (g_slots[i].pub.frameMs < g_slots[victim].pub.frameMs ||
                    (g_slots[i].pub.frameMs == g_slots[victim].pub.frameMs && g_slots[i].lastFrame < g_slots[victim].lastFrame))
                    victim = i;
            const auto& vp = g_slots[victim].pub;
            std::uint64_t vh = Fnv(vp.script.data(), vp.script.size(), 1469598103934665603ull);
            vh = Fnv("\x1f", 1, vh);
            vh = Fnv(vp.callback.data(), vp.callback.size(), vh);
            g_index.erase(vh);
            g_slots[victim] = Slot{};
            idx = victim;
        }
        else
        {
            idx = g_slots.size();
            g_slots.emplace_back();
        }
        g_slots[idx].pub.script   = sc;
        g_slots[idx].pub.callback = cb;
        g_index[h] = idx;
    }
    Slot& s = g_slots[idx];
    s.curMs += ms;
    if (ms > s.curMax) s.curMax = ms;
    s.lastFrame = g_frame;
    ++s.pub.calls;
    if (s.fresh) { s.pub.avgMs = ms; s.fresh = false; }
    else s.pub.avgMs += (ms - s.pub.avgMs) * kAvgAlpha;
}

void NextFrame()
{
    if (!Enabled()) return;
    AssertMainThread();
    ++g_frame;
    const bool rollWindow = (g_frame % static_cast<std::uint64_t>(kWindowFrames)) == 0;
    for (Slot& s : g_slots)
    {
        s.pub.frameMs += (s.curMs - s.pub.frameMs) * kFrameAlpha;
        s.curMs = 0.0;
        if (rollWindow) { s.prevMax = s.curMax; s.curMax = 0.0; }
        s.pub.maxMs = (std::max)(s.curMax, s.prevMax);
    }
    if ((g_frame % 300) == 0) Compact();
}

void Reset()
{
    g_owner.store(std::thread::id{});   // 持ち主の確認を解除（次に呼んだスレッドが新しい持ち主）
    g_slots.clear();
    g_index.clear();
    g_frame = 1;
}

std::vector<Entry> Top(int n)
{
    AssertMainThread();
    std::vector<const Slot*> v;
    v.reserve(g_slots.size());
    for (const Slot& s : g_slots) v.push_back(&s);
    std::sort(v.begin(), v.end(), [](const Slot* a, const Slot* b) {
        if (a->pub.frameMs != b->pub.frameMs) return a->pub.frameMs > b->pub.frameMs;
        return a->pub.avgMs > b->pub.avgMs;
    });
    std::vector<Entry> out;
    const std::size_t cnt = (std::min)(v.size(), static_cast<std::size_t>(n < 0 ? 0 : n));
    out.reserve(cnt);
    for (std::size_t i = 0; i < cnt; ++i)
    {
        Entry e = v[i]->pub;
        e.maxMs = (std::max)(v[i]->curMax, v[i]->prevMax);
        out.push_back(std::move(e));
    }
    return out;
}

double TotalFrameMs()
{
    AssertMainThread();
    double t = 0.0;
    for (const Slot& s : g_slots) t += s.pub.frameMs;
    return t;
}

} // namespace dx12e::scriptprofile
