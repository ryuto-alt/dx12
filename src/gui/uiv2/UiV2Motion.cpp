#include "gui/uiv2/UiV2Motion.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "editor/UiMotion.h"
#include "gui/UiClock.h"

namespace dx12e::ui::v2::motion
{

float BezierY(const tok::Bezier& b, float x)
{
    if (x <= 0.0f) return 0.0f;
    if (x >= 1.0f) return 1.0f;
    auto bx = [&](double s) { const double u = 1.0 - s; return 3.0 * u * u * s * b.x1 + 3.0 * u * s * s * b.x2 + s * s * s; };
    auto dbx = [&](double s) { const double u = 1.0 - s; return 3.0 * u * u * b.x1 + 6.0 * u * s * (b.x2 - b.x1) + 3.0 * s * s * (1.0 - b.x2); };
    auto by = [&](double s) { const double u = 1.0 - s; return 3.0 * u * u * s * b.y1 + 3.0 * u * s * s * b.y2 + s * s * s; };
    double s = x;
    for (int i = 0; i < 8; ++i)   // ニュートン法
    {
        const double err = bx(s) - x;
        if (std::fabs(err) < 1e-7) return static_cast<float>(by(s));
        const double d = dbx(s);
        if (std::fabs(d) < 1e-6) break;
        s -= err / d;
        if (s < 0.0 || s > 1.0) break;
    }
    double lo = 0.0, hi = 1.0;   // 二分法（x は s について単調）
    s = x;
    for (int i = 0; i < 40; ++i)
    {
        const double v = bx(s);
        if (std::fabs(v - x) < 1e-7) break;
        if (v < x) lo = s; else hi = s;
        s = 0.5 * (lo + hi);
    }
    return static_cast<float>(by(s));
}

float Apply(Ease e, float t)
{
    if (t <= 0.0f) return 0.0f;
    if (t >= 1.0f) return 1.0f;
    return BezierY(e == Ease::Exit ? tok::kEaseIn : tok::kEase, t);
}

float Store::Value(const State& s, double nowSec) const
{
    if (s.durSec <= 0.0f) return s.to;
    const float t = static_cast<float>((nowSec - s.startSec) / static_cast<double>(s.durSec));
    if (t >= 1.0f) return s.to;
    return s.from + (s.to - s.from) * Apply(s.ease, t);
}

float Store::Animate(uint32_t id, float target, float durMs, Ease e, double nowSec, uint64_t frame, bool instant, bool reduced)
{
    auto it = m_states.find(id);
    if (it == m_states.end())
    {
        State s;
        s.from = s.to = s.cur = target;
        s.startSec = s.lastSec = nowSec;
        s.ease = e;
        s.lastFrame = frame;
        m_states.emplace(id, s);
        return target;
    }
    State& s = it->second;
    s.lastFrame = frame;
    if (instant)
    {
        s.from = s.to = s.cur = target;
        s.durSec = 0.0f;
        return target;
    }
    if (target != s.to)
    {
        s.from = Value(s, nowSec);   // 現在値から再開
        s.to = target;
        s.startSec = nowSec;
        s.durSec = (reduced ? tok::kReducedMotionMs : durMs) * 0.001f;
        s.ease = e;
    }
    s.cur = Value(s, nowSec);
    return s.cur;
}

float Store::Follow(uint32_t id, float target, float tauMs, double nowSec, uint64_t frame, bool instant, float eps)
{
    auto it = m_states.find(id);
    if (it == m_states.end())
    {
        State s;
        s.from = s.to = s.cur = target;
        s.startSec = s.lastSec = nowSec;
        s.lastFrame = frame;
        m_states.emplace(id, s);
        return target;
    }
    State& s = it->second;
    s.lastFrame = frame;
    s.to = target;
    if (instant || tauMs <= 0.0f)
    {
        s.cur = target;
    }
    else
    {
        const double dt = std::max(0.0, nowSec - s.lastSec);
        const float k = 1.0f - static_cast<float>(std::exp(-dt * 1000.0 / static_cast<double>(tauMs)));
        s.cur += (target - s.cur) * k;
        if (std::fabs(target - s.cur) < eps) s.cur = target;
    }
    s.lastSec = nowSec;
    return s.cur;
}

bool Store::Active(uint32_t id, double nowSec) const
{
    const auto it = m_states.find(id);
    if (it == m_states.end()) return false;
    const State& s = it->second;
    return s.cur != s.to || (s.durSec > 0.0f && nowSec - s.startSec < static_cast<double>(s.durSec));
}

void Store::Collect(uint64_t frame, uint64_t maxAge)
{
    for (auto it = m_states.begin(); it != m_states.end();)
    {
        if (frame > it->second.lastFrame + maxAge) it = m_states.erase(it);
        else ++it;
    }
}

Store& GlobalStore()
{
    static Store s;
    return s;
}

float Animate(uint32_t id, float target, float durMs, Ease e)
{
    return GlobalStore().Animate(id, target, durMs, e, clock::Now(), clock::FrameIndex(), anim::Instant(), anim::ReduceMotion());
}

float Follow(uint32_t id, float target, float tauMs)
{
    return GlobalStore().Follow(id, target, tauMs, clock::Now(), clock::FrameIndex(), anim::Instant());
}

bool Active(uint32_t id) { return GlobalStore().Active(id, clock::Now()); }

void Collect() { GlobalStore().Collect(clock::FrameIndex()); }

} // namespace dx12e::ui::v2::motion
