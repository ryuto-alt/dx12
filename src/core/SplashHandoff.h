#pragma once

// ===========================================================================
// 起動画面 → エディタの引き継ぎ（W2 BD-B5 / BA-7）の純ロジック。ヘッダオンリー。Windows・GPU・音デバイスに依存しない。
// ---------------------------------------------------------------------------
// 起動画面の中央のロゴ（U）が、ロックのあと、エディタのタイトルバー（またはランチャーの左の帯）のロゴへ画面座標で飛び、ピンで重なる。
//
//   TargetCell … メインスレッド（SetHandoffTarget）→ 起動画面のスレッドへ目標を渡す seqlock（ロック無しの 1 書き込み）。
//   Trajectory … 飛行の軌道。ease-in-out cubic（400ms）。途中で目標が補正されたら、いまの位置と速度から Hermite でつなぐ（C1）。
//   Driver     … 1 フレームごとの状態機械。速い経路 / 遅着 / 縮退 / Reduce Motion の判定、目盛りのリング単位のフェード、ピンと窓のフェード。
//
// 時刻はすべて「ロックの絵からの経過 ms」（sinceLock）。Calibrate のキュー表（SplashCalibrateEvents.h）から導く:
//   1,698ms（ベルの 3 音目）… 飛行の開始の判定 T_dec。目標がここまでに来ていれば速い経路（graphite_1.wav のピンのまま）。
//   1,748ms（ベルの 5 音目）… 速い経路の飛行の開始。目盛りのフェードと U の飛行が 400ms。
//   2,148ms（ピン）          … ロゴが目標と同じ位置・同じ寸法で重なる（phase = 2）。続く 160ms で窓をフェードアウト。
//   遅着（T_dec のあとに目標が来た）… ロゴはハブで静止して待ち、目標が来た時刻 F から 400ms で飛ぶ。音は T_dec で「ピン無しの master」へ持ち替え、
//                                      ピンの stem は着地の時刻（F + 400）にサンプル単位で予約する。
//   ロックから 372ms（= Calibrate の開始から 2.0s）を過ぎても来なければ縮退（phase = -1。今の窓のフェード。ピンは鳴らさない）。
//
// ロゴの箱（LogoBox）は EditorChrome の DrawGgLogoMark と同じ規約: 正方形 sz。マーク座標 (mx, my)（100 グリッド）は、
//   画面 (x + sz/2 + (mx - 50) k, y + my k)、k = sz / 94。起動画面の U は同じ規約で、ハブ（50, 60）が文字盤の中心、k = K * 表示倍率。
// ===========================================================================

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>

#include "core/SplashCalibrateEvents.h"
#include "core/SplashControl.h"
#include "core/SplashGaugeMotion.h"

namespace dx12e::splash::handoff
{

// ---------------------------------------------------------------- 時刻（キュー表から導く）

namespace detail
{
// 時刻表から (kind, index) のイベントの時刻を引く（コンパイル時）。無ければ NaN。
constexpr double EventMs(calibrate::EventKind kind, int index)
{
    for (const calibrate::Event& e : calibrate::kEvents)
        if (e.kind == kind && e.index == index) return e.tMs;
    return std::numeric_limits<double>::quiet_NaN();
}
} // namespace detail

inline constexpr double kLockMs = calibrate::kLockMs;
inline constexpr double kDecisionSinceLockMs = detail::EventMs(calibrate::EventKind::Bell, 2) - kLockMs;       // 70（1,698ms）
inline constexpr double kFlightStartSinceLockMs = detail::EventMs(calibrate::EventKind::Bell, 4) - kLockMs;    // 120（1,748ms）
inline constexpr double kPinSinceLockMs = detail::EventMs(calibrate::EventKind::Ping, 0) - kLockMs;            // 520（2,148ms）
inline constexpr double kFlightMs = kPinSinceLockMs - kFlightStartSinceLockMs;                                 // 400
inline constexpr double kGiveUpMs = 2000.0 - kLockMs;                                                          // 372（Calibrate の開始から 2.0s）
inline constexpr double kFadeMs = 160.0;                                                                       // ピンのあとの窓と飛行窓のフェード（W1 の 180ms を置き換える）
inline constexpr double kPinStampMs = 120.0;                                                                   // 図番の刻印（SplashGaugeMotion.h の kPinStampMs と同じ）
inline constexpr int kRingCount = 4;                                                                           // 目盛りのリング（外周から）
inline constexpr double kRingStaggerMs = 80.0;                                                                 // リングごとのずらし
inline constexpr double kRingFadeMs = kFlightMs - (kRingCount - 1) * kRingStaggerMs;                           // 各リングのフェード 160ms（最後のリングが飛行の終わりに消える）
// 縮退（飛行窓が作れない・大きすぎる）の上限: 飛行窓の面積。2560x1440 を 2 枚のバッファで約 30MB（PP §3.4 の「引き継ぎの 0.4 秒だけ +30MB」）
inline constexpr double kMaxFlightAreaPx = 2560.0 * 1440.0;
inline constexpr double kFlightMarginPx = 8.0;      // 飛行窓の余白（アンチエイリアスの縁と、補正の余裕）

static_assert(kDecisionSinceLockMs > 69.9 && kDecisionSinceLockMs < 70.1, "T_dec = 1,698ms");
static_assert(kFlightStartSinceLockMs > 119.9 && kFlightStartSinceLockMs < 120.1, "飛行の開始 = 1,748ms");
static_assert(kPinSinceLockMs > 519.9 && kPinSinceLockMs < 520.1, "ピン = 2,148ms");
static_assert(kFlightMs > 399.9 && kFlightMs < 400.1, "飛行は 400ms");
static_assert(kRingFadeMs > 0.0, "リングのフェード");

// ---------------------------------------------------------------- 小さな数学

inline double Clamp01(double v) { return v < 0.0 ? 0.0 : (v > 1.0 ? 1.0 : v); }
inline double Lerp(double a, double b, double t) { return a + (b - a) * t; }
// ease-in-out cubic と、その p による微分
inline double EaseInOutCubic(double p)
{
    p = Clamp01(p);
    if (p < 0.5) return 4.0 * p * p * p;
    const double q = -2.0 * p + 2.0;
    return 1.0 - q * q * q * 0.5;
}
inline double EaseInOutCubicSlope(double p)
{
    if (p <= 0.0 || p >= 1.0) return 0.0;
    if (p < 0.5) return 12.0 * p * p;
    const double q = -2.0 * p + 2.0;
    return 3.0 * q * q;
}
inline double EaseOutCubic(double p)
{
    p = Clamp01(p);
    const double q = 1.0 - p;
    return 1.0 - q * q * q;
}

// リング k（0 = 外周）の濃さ 0..1。handoffT = 飛行の進み 0..1（時間に対して線形）。k 番目は 80ms ずつ遅れて始まり、160ms で消える。
inline double RingAlpha(double handoffT, int ring)
{
    if (ring < 0 || ring >= kRingCount) return 1.0;
    const double ms = Clamp01(handoffT) * kFlightMs - ring * kRingStaggerMs;
    return 1.0 - Clamp01(ms / kRingFadeMs);
}

// ---------------------------------------------------------------- ロゴの箱

struct LogoBox
{
    double x = 0.0, y = 0.0, sz = 0.0;   // 左上と一辺（同じ座標系の px）
    double Cx() const { return x + sz * 0.5; }
    double Cy() const { return y + sz * 0.5; }
    bool operator==(const LogoBox&) const = default;
};

// 起動画面の U の箱: ハブ（マーク座標 (50, 60)）が (hubX, hubY)、マークの倍率が markScale（= K * 表示倍率）
inline LogoBox StartBoxFromHub(double hubX, double hubY, double markScale)
{
    LogoBox b;
    b.sz = 94.0 * markScale;
    b.x = hubX - b.sz * 0.5;
    b.y = hubY - 60.0 * markScale;
    return b;
}
// 目標（スクリーン座標の矩形 x, y, w, h）→ 箱。タイトルバーのロゴは正方形（w == h）。違うときは平均を一辺にする。
inline LogoBox BoxFromRect(double x, double y, double w, double h)
{
    LogoBox b;
    b.sz = std::max(1.0, (w + h) * 0.5);
    b.x = x + (w - b.sz) * 0.5;
    b.y = y + (h - b.sz) * 0.5;
    return b;
}
// 2 つの箱（と余白）を含む窓の矩形。飛行中の箱は両端の箱の凸結合なので、これに収まる（補正の余裕は余白）。
struct IRect { int x = 0, y = 0, w = 0, h = 0; };
inline IRect FlightWindowRect(const LogoBox& a, const LogoBox& b, double margin = kFlightMarginPx)
{
    const double x0 = std::min(a.x, b.x) - margin, y0 = std::min(a.y, b.y) - margin;
    const double x1 = std::max(a.x + a.sz, b.x + b.sz) + margin, y1 = std::max(a.y + a.sz, b.y + b.sz) + margin;
    IRect r;
    r.x = static_cast<int>(std::floor(x0));
    r.y = static_cast<int>(std::floor(y0));
    r.w = static_cast<int>(std::ceil(x1)) - r.x;
    r.h = static_cast<int>(std::ceil(y1)) - r.y;
    return r;
}
inline bool FlightWindowFits(const IRect& r)
{
    return r.w > 0 && r.h > 0 && static_cast<double>(r.w) * static_cast<double>(r.h) <= kMaxFlightAreaPx && r.w <= 16384 && r.h <= 16384;
}

// ---------------------------------------------------------------- 目標の受け渡し（メインスレッド → 起動画面のスレッド）

// 1 つのライター（メインスレッド。SetHandoffTarget）と、複数のリーダー（起動画面のスレッド）。ロックを取らない。
// seqlock: 偶数 = 安定、奇数 = 書き込み中。Load は書き込み中・途中で変わったら数回やり直し、それでも取れなければ false（前の値を使う）。
class TargetCell
{
public:
    void Store(const HandoffTarget& t)
    {
        const std::uint32_t s = m_seq.load(std::memory_order_relaxed);
        m_seq.store(s + 1, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        m_hwnd.store(static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(t.mainHwnd)), std::memory_order_relaxed);
        m_x.store(t.x, std::memory_order_relaxed);
        m_y.store(t.y, std::memory_order_relaxed);
        m_w.store(t.w, std::memory_order_relaxed);
        m_h.store(t.h, std::memory_order_relaxed);
        m_dpi.store(std::bit_cast<std::uint32_t>(t.dpi), std::memory_order_relaxed);
        m_launcher.store(t.launcher ? 1u : 0u, std::memory_order_relaxed);
        m_seq.store(s + 2, std::memory_order_release);
    }
    // 取れたら true。gen = 書き込みの通し番号（0 = まだ一度も書かれていない → false）
    bool Load(HandoffTarget& out, std::uint32_t& gen) const
    {
        for (int tries = 0; tries < 16; ++tries)
        {
            const std::uint32_t s1 = m_seq.load(std::memory_order_acquire);
            if (s1 == 0) return false;
            if (s1 & 1u) continue;
            HandoffTarget t;
            t.mainHwnd = reinterpret_cast<void*>(static_cast<std::uintptr_t>(m_hwnd.load(std::memory_order_relaxed)));
            t.x = m_x.load(std::memory_order_relaxed);
            t.y = m_y.load(std::memory_order_relaxed);
            t.w = m_w.load(std::memory_order_relaxed);
            t.h = m_h.load(std::memory_order_relaxed);
            t.dpi = std::bit_cast<float>(m_dpi.load(std::memory_order_relaxed));
            t.launcher = m_launcher.load(std::memory_order_relaxed) != 0;
            std::atomic_thread_fence(std::memory_order_acquire);
            if (m_seq.load(std::memory_order_relaxed) != s1) continue;
            out = t;
            gen = s1 / 2;
            return true;
        }
        return false;
    }
    void Reset() { m_seq.store(0, std::memory_order_release); }   // 起動画面の表示のはじめ（スレッドが居ないとき）にだけ呼ぶ

private:
    std::atomic<std::uint32_t> m_seq{0};
    std::atomic<std::uint64_t> m_hwnd{0};
    std::atomic<std::int32_t> m_x{0}, m_y{0}, m_w{0}, m_h{0};
    std::atomic<std::uint32_t> m_dpi{0x3f800000u};   // 1.0f
    std::atomic<std::uint32_t> m_launcher{0};
};

// ---------------------------------------------------------------- 軌道

// 箱の 3 成分（x, y, sz）を同じカーブで動かす。最初は ease-in-out cubic（始点・終点の傾きが 0）。
// 飛行中に目標が補正されたら、その時刻の位置と速度から、元の着地の時刻に傾き 0 で着く Hermite へ張り替える（位置と速度が連続）。
class Trajectory
{
public:
    void Begin(const LogoBox& from, const LogoBox& to, double t0Ms, double durMs)
    {
        m_t0 = t0Ms;
        m_dur = std::max(1.0, durMs);
        const double f[3] = { from.x, from.y, from.sz }, t[3] = { to.x, to.y, to.sz };
        for (int i = 0; i < 3; ++i) { m_seg[i] = Seg{}; m_seg[i].p0 = f[i]; m_seg[i].p1 = t[i]; }
        m_final = to;
        m_started = true;
        m_retargets = 0;
    }
    bool Started() const { return m_started; }
    double EndMs() const { return m_t0 + m_dur; }
    const LogoBox& FinalBox() const { return m_final; }
    int Retargets() const { return m_retargets; }
    bool Clamped() const { return m_clamped; }   // 補正の Hermite で、単調にするために速度を抑えた（C1 が崩れた）ことがある

    LogoBox At(double s) const
    {
        LogoBox b;
        if (!m_started) return b;
        if (s >= EndMs()) return m_final;
        b.x = Eval(0, s); b.y = Eval(1, s); b.sz = Eval(2, s);
        return b;
    }
    // 1 ms あたりの変化（テスト用）。成分 0 = x, 1 = y, 2 = sz
    double SlopePerMs(int comp, double s) const { return m_started && s < EndMs() ? Slope(comp, s) : 0.0; }

    // s は飛行の途中（t0 <= s < 終わり）。それ以外（着地後）は最後の目標を置き換えるだけ（箱は目標に追従する）。
    void Retarget(double s, const LogoBox& to)
    {
        if (!m_started) return;
        ++m_retargets;
        if (s >= EndMs() || s < m_t0) { if (s >= EndMs()) m_final = to; else Begin(At(m_t0), to, m_t0, m_dur); return; }
        const double t[3] = { to.x, to.y, to.sz };
        const double h = EndMs() - s;
        for (int i = 0; i < 3; ++i)
        {
            Seg n;
            n.hermite = true;
            n.ts = s;
            n.h = h;
            n.p0 = Eval(i, s);
            double v = Slope(i, s);
            n.p1 = t[i];
            const double d = n.p1 - n.p0;
            // 単調（Fritsch-Carlson）: 速度は、残りの区間の割線の向きで、割線の 3 倍まで
            if (std::fabs(d) < 1e-12) { if (v != 0.0) m_clamped = true; v = 0.0; }
            else
            {
                const double lim = 3.0 * d / h;
                const double lo = d > 0.0 ? 0.0 : lim, hi = d > 0.0 ? lim : 0.0;
                const double cv = std::clamp(v, lo, hi);
                if (cv != v) m_clamped = true;
                v = cv;
            }
            n.v0 = v;
            m_seg[i] = n;
        }
        m_final = to;
    }

private:
    struct Seg
    {
        bool hermite = false;
        double p0 = 0.0, p1 = 0.0;      // 始点・終点の値
        double ts = 0.0, h = 1.0, v0 = 0.0;   // Hermite: 区間の始点の時刻・長さ・始点の傾き（/ms）。終点の傾きは 0
    };
    double Eval(int c, double s) const
    {
        const Seg& g = m_seg[c];
        if (!g.hermite) return Lerp(g.p0, g.p1, EaseInOutCubic((s - m_t0) / m_dur));
        const double u = Clamp01((s - g.ts) / g.h);
        const double u2 = u * u, u3 = u2 * u;
        return (2 * u3 - 3 * u2 + 1) * g.p0 + (u3 - 2 * u2 + u) * g.h * g.v0 + (-2 * u3 + 3 * u2) * g.p1;
    }
    double Slope(int c, double s) const
    {
        const Seg& g = m_seg[c];
        if (!g.hermite) return (g.p1 - g.p0) * EaseInOutCubicSlope((s - m_t0) / m_dur) / m_dur;
        const double u = Clamp01((s - g.ts) / g.h);
        const double u2 = u * u;
        return ((6 * u2 - 6 * u) * g.p0 + (3 * u2 - 4 * u + 1) * g.h * g.v0 + (-6 * u2 + 6 * u) * g.p1) / g.h;
    }

    Seg m_seg[3];
    LogoBox m_final;
    double m_t0 = 0.0, m_dur = 1.0;
    bool m_started = false, m_clamped = false;
    int m_retargets = 0;
};

// ---------------------------------------------------------------- 状態機械

enum class Path : int
{
    Undecided = 0,   // T_dec の前
    Fast = 1,        // 目標が T_dec までに来た（graphite_1.wav のピンのまま）
    Late = 2,        // T_dec のあとに来る（来た）。ピン無しの master へ持ち替え、ピンの stem を着地に予約
    LateWait = 3,    // T_dec を過ぎて、まだ目標が来ない（ロゴはハブで待つ）
    Degraded = 4,    // 縮退（phase = -1）: 今の窓のフェード
    Reduce = 5,      // Reduce Motion: 飛ばない。phase = 2 を即時
};

enum class DegradeReason : int { None = 0, NoFlightWindow, NoTarget, TooLarge };

struct DriverInput
{
    double sinceLockMs = 0.0;         // ロックの絵からの経過（負は 0 に丸める）
    bool hasTarget = false;           // 目標が一度でも届いている
    std::uint32_t targetGen = 0;      // 目標の世代（変われば補正）
    LogoBox target;                   // 画面座標（物理 px）
    bool startValid = false;          // 起動画面の U の箱が分かる（窓の位置が取れた）
    LogoBox start;                    // 画面座標
    bool flightAvailable = true;      // 表示器が飛行窓を載せられる（DComp）
};

struct DriverOutput
{
    int phase = 0;                    // PollHandoff().phase と同じ値（-1 / 0 / 1 / 2 / 3）
    double handoffT = 0.0;            // 飛行の進み 0..1（時間に対して線形。リングのフェードの元）
    bool boxValid = false;            // box が有効（phase 1〜3）
    LogoBox box;                      // いまのロゴの箱（画面座標）
    bool overrideExit = false;        // pinT / fadeOutT をこの出力で置き換える（縮退・Reduce は置き換えない）
    double pinT = 0.0;                // 図番の刻印 0..1
    double fadeOutT = 0.0;            // 窓のフェードアウト 0..1（160ms）
    bool swapToNoPing = false;        // このフレームで、音を「ピン無しの master」へ持ち替える（T_dec で目標が無い）。1 回だけ立つ
    bool schedulePing = false;        // このフレームで、ピンの stem を予約する（遅着の飛行の開始）。1 回だけ立つ
    double pingSinceLockMs = 0.0;     // schedulePing のときの着地の時刻（ロックからの ms）
    bool enteredOverlap = false;      // このフレームで phase が 2 になった（1 回だけ）
};

class Driver
{
public:
    explicit Driver(bool reduceMotion = false) : m_reduce(reduceMotion) { if (reduceMotion) m_path = Path::Reduce; }

    DriverOutput Update(const DriverInput& in)
    {
        DriverOutput o;
        const double s = std::max(0.0, in.sinceLockMs);
        if (in.hasTarget && !m_seen)
        {
            m_seen = true;
            m_arrival = s;
        }
        if (m_path == Path::Reduce)
        {
            o.phase = 2;
            if (!m_overlapped) { m_overlapped = true; o.enteredOverlap = true; }
            return o;
        }
        if (m_path == Path::Degraded) { o.phase = -1; return o; }

        // ---- 判定
        if (m_path == Path::Undecided)
        {
            if (!in.flightAvailable || !in.startValid) Degrade(DegradeReason::NoFlightWindow);
            else if (s >= kDecisionSinceLockMs)
            {
                if (m_seen && m_arrival <= kDecisionSinceLockMs + 1e-9) { m_path = Path::Fast; m_flightStart = kFlightStartSinceLockMs; }
                else { m_path = Path::LateWait; o.swapToNoPing = true; m_swapped = true; }
            }
        }
        if (m_path == Path::LateWait)
        {
            if (m_seen && m_arrival <= kGiveUpMs + 1e-9)
            {
                m_path = Path::Late;
                m_flightStart = std::max(m_arrival, kFlightStartSinceLockMs);
                o.schedulePing = true;
                o.pingSinceLockMs = m_flightStart + kFlightMs;
                m_pingScheduled = true;
            }
            else if (s >= kGiveUpMs) Degrade(DegradeReason::NoTarget);
        }
        if (m_path == Path::Degraded) { o.phase = -1; return o; }
        if (m_path == Path::Undecided || m_path == Path::LateWait) return o;   // phase 0: ハブで静止（リングもそのまま）

        // ---- 飛行（Fast / Late）
        if (!m_traj.Started())
        {
            // 窓に収まるかは、飛ぶと決めたとき（Fast は T_dec、Late は目標が来たとき）の目標で確かめる。収まらなければ縮退
            if (!FlightWindowFits(FlightWindowRect(in.start, in.target)))
            {
                // Late のときは、ピンの予約を取り消せないので、予約済みなら通知する（呼び側が stem を鳴らさない）
                Degrade(DegradeReason::TooLarge);
                o.phase = -1;
                o.schedulePing = false;
                m_pingScheduled = false;
                return o;
            }
            m_start = in.start;
            m_traj.Begin(in.start, in.target, m_flightStart, kFlightMs);
            m_gen = in.targetGen;
        }
        else if (in.hasTarget && in.targetGen != m_gen)
        {
            m_traj.Retarget(s, in.target);
            m_gen = in.targetGen;
        }
        const double pin = m_flightStart + kFlightMs;
        o.overrideExit = true;
        if (s < m_flightStart)
        {
            o.phase = 0;
            o.boxValid = false;
            return o;
        }
        o.handoffT = Clamp01((s - m_flightStart) / kFlightMs);
        o.boxValid = true;
        o.box = m_traj.At(s);
        if (s < pin) o.phase = 1;
        else
        {
            o.pinT = EaseOutCubic((s - pin) / kPinStampMs);
            o.fadeOutT = Clamp01((s - pin) / kFadeMs);
            o.phase = s >= pin + kFadeMs ? 3 : 2;
            if (!m_overlapped) { m_overlapped = true; o.enteredOverlap = true; }
        }
        return o;
    }

    // 飛行窓を作れなかった（呼び側の失敗）。飛行の前（phase 0 まで）なら縮退へ。次の Update から phase = -1。
    void ForceDegrade(DegradeReason r = DegradeReason::NoFlightWindow) { if (m_path != Path::Reduce) { Degrade(r); m_pingScheduled = false; } }
    Path GetPath() const { return m_path; }
    DegradeReason Reason() const { return m_reason; }
    bool Reduce() const { return m_reduce; }
    double FlightStartSinceLockMs() const { return m_path == Path::Fast || m_path == Path::Late ? m_flightStart : std::numeric_limits<double>::quiet_NaN(); }
    double PinSinceLockMs() const { return m_path == Path::Fast || m_path == Path::Late ? m_flightStart + kFlightMs : std::numeric_limits<double>::quiet_NaN(); }
    bool SwappedToNoPing() const { return m_swapped; }
    bool PingScheduled() const { return m_pingScheduled; }
    const Trajectory& Traj() const { return m_traj; }
    const LogoBox& StartBox() const { return m_start; }

private:
    void Degrade(DegradeReason r) { m_path = Path::Degraded; m_reason = r; }

    bool m_reduce = false;
    Path m_path = Path::Undecided;
    DegradeReason m_reason = DegradeReason::None;
    bool m_seen = false, m_overlapped = false, m_swapped = false, m_pingScheduled = false;
    double m_arrival = 0.0, m_flightStart = 0.0;
    std::uint32_t m_gen = 0;
    LogoBox m_start;
    Trajectory m_traj;
};

// Driver の出力を GaugeFrame へ反映する（実窓と --splash-dump が同じ関数を通る）。origin = スプラッシュの窓の左上（画面座標）。
// 縮退・Reduce Motion（overrideExit が偽）は、ピンと窓のフェードを従来の絵のまま残す。
inline void ApplyToFrame(const DriverOutput& ho, GaugeFrame& f, double originX, double originY)
{
    f.handoffPhase = ho.phase;
    f.handoffT = static_cast<float>(ho.handoffT);
    if (ho.overrideExit)
    {
        f.pinT = static_cast<float>(ho.pinT);
        f.fadeOutT = static_cast<float>(ho.fadeOutT);
    }
    if (ho.boxValid)
        f.logoRectPx = { static_cast<float>(ho.box.x - originX), static_cast<float>(ho.box.y - originY), static_cast<float>(ho.box.sz), static_cast<float>(ho.box.sz) };
}

// ---------------------------------------------------------------- 統計（--splash-selftest が JSON に出す）

struct HandoffStats
{
    int path = 0;                          // Path の値
    int degradeReason = 0;
    int finalPhase = 0;
    bool reduceMotion = false;
    bool flightWindowCreated = false;
    bool noPingSwapped = false;
    bool pingScheduled = false;
    double lockTimelineMs = -1.0;          // ロックの絵の時刻（タイムライン ms）。無ければ負
    double decisionTimelineMs = -1.0;
    double flightStartTimelineMs = -1.0;   // phase 1 の最初のフレーム
    double overlapTimelineMs = -1.0;       // phase 2 の最初のフレーム（ピン）
    double doneTimelineMs = -1.0;          // phase 3 の最初のフレーム
    double overlapErrorPx = -1.0;          // ピンの時刻の箱と目標の箱の差（中心と一辺の最大）
    int phaseSequence[4] = {0, 0, 0, 0};   // phase 1 / 2 / 3 / -1 を観測した順（1 = 観測した順番。0 = 観測していない）
    double vramBeforeMb = -1.0, vramPeakMb = -1.0, vramAfterMb = -1.0;
    int flightW = 0, flightH = 0;
    int retargets = 0;
    bool targetSeen = false;
    double targetSeenSinceLockMs = -1.0;
};
HandoffStats GetHandoffStats();   // 本体は SplashScreen.cpp

} // namespace dx12e::splash::handoff
