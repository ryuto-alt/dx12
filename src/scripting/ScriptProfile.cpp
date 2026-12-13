#include "scripting/ScriptProfile.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <unordered_map>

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

void Record(const std::string* script, const char* callback, double ms)
{
    if (!Enabled()) return;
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
        if (g_slots.size() >= static_cast<std::size_t>(kMaxEntries)) return;
        idx = g_slots.size();
        g_slots.emplace_back();
        g_slots.back().pub.script   = sc;
        g_slots.back().pub.callback = cb;
        g_index.emplace(h, idx);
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
    g_slots.clear();
    g_index.clear();
    g_frame = 1;
}

std::vector<Entry> Top(int n)
{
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
    double t = 0.0;
    for (const Slot& s : g_slots) t += s.pub.frameMs;
    return t;
}

} // namespace dx12e::scriptprofile
