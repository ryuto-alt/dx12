#pragma once
// ===========================================================================
// 動的解像度（DRS）の制御。GPU 時間 → 内部解像度の段階。GPU もエンジンも要らない純関数（tests/dynamic_resolution_test.cpp）。
//
// 考え方:
//   ・GPU 時間の計測は約 3 フレーム遅れで届く。段階を変えた直後に届く値は「前の段階の時間」なので、今の段階で描いたフレームの値だけを使う。
//   ・下げるのは速く: 目標超えが 2 フレーム続いたら、収まる見込みの段階まで一度に下げる（負荷が増えてから 5〜6 フレーム）。
//   ・たまに超えるだけのときは 1 段だけ下げる（直近 60 フレームの 5% 超 = p95 が目標を超えた）。
//   ・上げるのは慎重に: 上げた後の時間を画素数から見積もり、目標に余裕を残して収まるときだけ。
//   ・発振防止: 上げてすぐ（90 フレーム以内に）下げる羽目になったら、次に上げるまでの待ちを倍にする（30 → 最大 600 フレーム）。
//     シーンが明らかに軽くなったとき（見積もりが目標の 7 割以下）は待たない。
// ===========================================================================
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace dx12e::drs
{
struct Params
{
    bool  enabled  = false;   // ★既定 OFF
    float targetMs = 15.5f;   // GPU 1 フレームの目標（60fps の 16.67ms に CPU 側と計測の揺れの余裕を引いた値）
    float minScale = 0.5f;    // 出力に対する 1 辺の倍率の下限
    float maxScale = 0.0f;    // 上限。0 = 自動（既定）: OFF のときに使う内部解像度まで = ON にしても OFF より細かくは描かない。明示すると、余った時間をそこまで画質に回す
    float step     = 0.05f;   // 段階の刻み
};

inline Params Sanitize(Params p)
{
    auto fix = [](float v, float def, float lo, float hi) { return std::isfinite(v) ? std::clamp(v, lo, hi) : def; };
    p.targetMs = fix(p.targetMs, 15.5f, 2.0f, 100.0f);
    p.minScale = fix(p.minScale, 0.5f, 0.33f, 1.0f);
    p.maxScale = (std::isfinite(p.maxScale) && p.maxScale > 0.0f) ? std::clamp(p.maxScale, 0.33f, 1.0f) : 0.0f;
    p.step     = fix(p.step, 0.05f, 0.02f, 0.25f);
    if (p.maxScale > 0.0f && p.minScale > p.maxScale) p.minScale = p.maxScale;
    return p;
}

// 自動の上限を実際の倍率にする。offScale = OFF のときの内部解像度 / 出力（DLSS は品質モード、TAAU は taauScale、それ以外は render_scale）
inline Params Resolve(const Params& in, float offScale)
{
    Params p = Sanitize(in);
    if (p.maxScale > 0.0f) return p;
    p.maxScale = std::isfinite(offScale) ? std::clamp(offScale, 0.25f, 1.0f) : 1.0f;
    p.minScale = std::min(p.minScale, p.maxScale);   // OFF がもともと下限より粗ければ、その 1 段だけ
    return p;
}

// 段階の倍率（小さい順。必ず min と max を含む）。上限が自動のままなら 1.0 とみなす（先に Resolve で決める）
inline std::vector<float> MakeLevels(const Params& in)
{
    const Params p = Resolve(in, 1.0f);
    std::vector<float> v;
    const int n = static_cast<int>(std::floor((p.maxScale - p.minScale) / p.step + 1e-3f));
    for (int i = n; i >= 0; --i) v.push_back(p.maxScale - p.step * static_cast<float>(i));
    if (v.front() > p.minScale + 0.5f * p.step) v.insert(v.begin(), p.minScale);
    else v.front() = p.minScale;
    v.back() = p.maxScale;
    return v;
}

// 出力の 1 辺 × 倍率。偶数へ丸める（半解像度のパスが割り切れるように）。1.0 はそのまま。
inline unsigned ScaledDim(unsigned out, float scale)
{
    if (scale >= 0.9999f) return std::max(out, 16u);
    const unsigned v = static_cast<unsigned>(std::lround(static_cast<double>(out) * scale * 0.5)) * 2u;
    return std::clamp(v, 16u, std::max(out, 16u));
}
// 偶数への丸めで cap（OFF の大きさ）を 1 画素超えないようにする。cap = 0 は制限なし
inline unsigned CappedDim(unsigned out, float scale, unsigned cap)
{
    const unsigned v = ScaledDim(out, scale);
    return (cap >= 16u && v > cap) ? std::max(cap & ~1u, 16u) : v;
}

enum class Reason : int { None = 0, FastDown, SlowDown, Up };
inline const char* ReasonName(Reason r)
{
    switch (r) { case Reason::FastDown: return "fastDown"; case Reason::SlowDown: return "slowDown"; case Reason::Up: return "up"; default: return "none"; }
}

class Controller
{
public:
    static constexpr int   kWindow       = 60;     // 今の段階で覚えておくフレーム数
    static constexpr int   kFastOver     = 2;      // 急な下げに要る連続超過
    static constexpr int   kSlowOver     = 4;      // 窓の中でこの数以上の超過 = p95 が目標を超えた
    static constexpr int   kUpSamples    = 30;     // 上げる判断に要るフレーム数
    static constexpr int   kFailedUp     = 90;     // 上げてからこのフレーム数以内に下げたら「失敗」
    static constexpr int   kWaitBase     = 30;
    static constexpr int   kWaitMax      = 600;
    static constexpr float kDownPixelPart = 0.65f; // 下げるとき: GPU 時間のうち画素数に比例すると見込む割合（控えめ = 多めに下げる）
    static constexpr float kUpPixelPart   = 0.85f; // 上げるとき: 同（多めに見積もる = 上げすぎない）
    static constexpr float kDownFill      = 0.95f; // 急な下げは目標の 95% に収める
    static constexpr float kUpFill        = 0.93f; // 上げた後の p95 の見積もりがこれ以下なら 1 段上げる
    static constexpr float kUpFillMulti   = 0.85f; // 2 段以上まとめて上げるときの余裕
    static constexpr float kClearlyLight  = 0.70f; // 見積もりがこれ以下 = 場面が軽くなった（失敗の待ちを無視する）

    // 段階の表を渡して初期化する。level は始めの段階（負なら上限）。
    void Reset(std::vector<float> levels, float targetMs, int level = -1)
    {
        m_levels = std::move(levels);
        if (m_levels.empty()) m_levels.push_back(1.0f);
        m_target = targetMs;
        m_level  = (level < 0) ? Top() : std::min(level, Top());
        m_wait = 0; m_backoff = kWaitBase; m_sinceUp = 1 << 20;
        m_last = Reason::None;
        ClearSamples();
    }
    void SetTarget(float ms) { if (ms != m_target) { m_target = ms; ClearSamples(); m_wait = 0; m_backoff = kWaitBase; } }

    int   Level() const { return m_level; }
    int   Top() const { return static_cast<int>(m_levels.size()) - 1; }
    float Scale() const { return m_levels[static_cast<size_t>(m_level)]; }
    float Target() const { return m_target; }
    int   Wait() const { return m_wait; }
    Reason LastReason() const { return m_last; }
    const std::vector<float>& Levels() const { return m_levels; }

    // 1 フレームに 1 回。gpuMs = 届いた計測、sampleLevel = その計測のフレームを描いた段階（負 = 計測なし）。戻り値 = 次のフレームの段階。
    int Update(float gpuMs, int sampleLevel)
    {
        if (m_wait > 0) --m_wait;
        if (m_sinceUp < (1 << 20)) ++m_sinceUp;
        if (m_sinceUp == 4 * kFailedUp) m_backoff = kWaitBase;   // 上げた段階で長く保てた = 待ちを元に戻す
        if (sampleLevel != m_level || !std::isfinite(gpuMs) || gpuMs <= 0.0f) return m_level;

        Push(gpuMs);
        const bool over = gpuMs > m_target;
        m_streak = over ? m_streak + 1 : 0;

        if (m_level > 0)
        {
            if (m_streak >= kFastOver)
            {
                // 続いた超過のうち小さい方で見積もる（1 フレームだけの跳ねに引っ張られない）
                const float ms = std::min(Recent(0), Recent(1));
                int to = m_level - 1;
                while (to > 0 && Predict(ms, to, kDownPixelPart) > m_target * kDownFill) --to;
                return Change(to, Reason::FastDown);
            }
            if (CountOver() >= kSlowOver) return Change(m_level - 1, Reason::SlowDown);
        }
        if (m_level < Top() && m_count >= kUpSamples && !over)
        {
            const float p95 = P95(kUpSamples);
            const float one = Predict(p95, m_level + 1, kUpPixelPart);
            const bool  light = one <= m_target * kClearlyLight;
            if (one <= m_target * kUpFill && (m_wait == 0 || light))
            {
                int to = m_level + 1;
                while (to < Top() && Predict(p95, to + 1, kUpPixelPart) <= m_target * kUpFillMulti) ++to;
                return Change(to, Reason::Up);
            }
        }
        return m_level;
    }

    // 段階 to で描いたときの時間の見積もり（画素数に比例する部分 + 変わらない部分）
    float Predict(float ms, int to, float pixelPart) const
    {
        const float a = m_levels[static_cast<size_t>(m_level)], b = m_levels[static_cast<size_t>(to)];
        return ms * ((1.0f - pixelPart) + pixelPart * (b * b) / (a * a));
    }

private:
    void ClearSamples() { m_count = 0; m_head = 0; m_streak = 0; }
    void Push(float ms)
    {
        m_ring[static_cast<size_t>(m_head)] = ms;
        m_head = (m_head + 1) % kWindow;
        m_count = std::min(m_count + 1, kWindow);
    }
    float Recent(int back) const { return m_ring[static_cast<size_t>((m_head - 1 - back + 2 * kWindow) % kWindow)]; }
    int CountOver() const
    {
        int n = 0;
        for (int i = 0; i < m_count; ++i) if (Recent(i) > m_target) ++n;
        return n;
    }
    float P95(int n) const
    {
        std::array<float, kWindow> t{};
        n = std::min(n, m_count);
        for (int i = 0; i < n; ++i) t[static_cast<size_t>(i)] = Recent(i);
        std::sort(t.begin(), t.begin() + n);
        return t[static_cast<size_t>(std::min(n - 1, static_cast<int>(std::ceil(0.95 * n)) - 1))];
    }
    int Change(int to, Reason why)
    {
        if (to == m_level) return m_level;
        if (why == Reason::Up) m_sinceUp = 0;
        else
        {
            if (m_sinceUp <= kFailedUp) m_backoff = std::min(m_backoff * 2, kWaitMax);
            m_wait = m_backoff;
            m_sinceUp = 1 << 20;
        }
        m_level = to;
        m_last  = why;
        ClearSamples();
        return m_level;
    }

    std::vector<float> m_levels{1.0f};
    std::array<float, kWindow> m_ring{};
    float  m_target = 15.5f;
    int    m_level = 0, m_count = 0, m_head = 0, m_streak = 0;
    int    m_wait = 0, m_backoff = kWaitBase, m_sinceUp = 1 << 20;
    Reason m_last = Reason::None;
};
} // namespace dx12e::drs
