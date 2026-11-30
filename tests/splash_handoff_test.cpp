// 起動画面 → エディタの引き継ぎ（core/SplashHandoff.h。W2 BD-B5 / BA-7）の純ロジックのテスト。窓・GPU・音デバイスは使わない。
//   (1) 時刻の定数（キュー表から導いた値）
//   (2) 目標の受け渡し（seqlock）: 1 ライター + 複数リーダーで、書きかけの値（x, y, w, h が食い違う）を一度も読まない
//   (3) 軌道: 目標を与えたとき 2,148ms でロゴの中心と大きさが目標と 0.5px 以内 / 単調 / C1 / 補正（Retarget）でも位置と速度が連続
//   (4) 状態機械: 速い経路・遅着（T_dec の前後・2.0s の後）・負の座標・DPI の混在（1.0 と 1.5）・縮退・Reduce Motion
//   (5) リングのフェード、GaugeFrame の既定値（従来の絵が変わらない）
#include "core/SplashHandoff.h"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <thread>
#include <vector>

namespace sp = dx12e::splash;
namespace ho = dx12e::splash::handoff;

namespace
{
int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); ++g_fail; } } while (0)
#define CHECK_MSG(cond, ...) do { if (!(cond)) { std::printf("FAIL %s:%d  %s  ", __FILE__, __LINE__, #cond); std::printf(__VA_ARGS__); std::printf("\n"); ++g_fail; } } while (0)

bool Near(double a, double b, double e) { return std::fabs(a - b) <= e; }

// ---------------------------------------------------------------- 1. 定数

void TestConstants()
{
    CHECK(Near(ho::kDecisionSinceLockMs, 70.0, 1e-9));
    CHECK(Near(ho::kFlightStartSinceLockMs, 120.0, 1e-9));
    CHECK(Near(ho::kPinSinceLockMs, 520.0, 1e-9));
    CHECK(Near(ho::kFlightMs, 400.0, 1e-9));
    CHECK(Near(ho::kGiveUpMs, 372.0, 0.01));   // Calibrate の開始から 2.0s = ロック 1,628.0045 から 371.9955
    CHECK(Near(ho::kFadeMs, 160.0, 1e-9));
    // ロック 1,628 + 70 = T_dec 1,698 / + 120 = 1,748 / + 520 = ピン 2,148
    CHECK(Near(sp::calibrate::kLockMs + ho::kDecisionSinceLockMs, 1698.0045, 1e-6));
    CHECK(Near(sp::calibrate::kLockMs + ho::kFlightStartSinceLockMs, 1748.0045, 1e-6));
    CHECK(Near(sp::calibrate::kLockMs + ho::kPinSinceLockMs, 2148.0045, 1e-6));
    // リング: 4 本、80ms ずつずらして 160ms で消える。最後のリングが飛行の終わり（400ms）に消える
    CHECK(ho::kRingCount == 4);
    CHECK(Near(ho::kRingStaggerMs * (ho::kRingCount - 1) + ho::kRingFadeMs, ho::kFlightMs, 1e-9));
}

// ---------------------------------------------------------------- 2. seqlock

void TestTargetCell()
{
    ho::TargetCell c;
    sp::HandoffTarget t;
    std::uint32_t gen = 0;
    CHECK(!c.Load(t, gen));                // まだ書かれていない
    sp::HandoffTarget w;
    w.x = -1892; w.y = 4; w.w = 16; w.h = 16; w.dpi = 1.5f; w.launcher = true;
    c.Store(w);
    CHECK(c.Load(t, gen));
    CHECK(t.x == -1892 && t.y == 4 && t.w == 16 && t.h == 16 && t.dpi == 1.5f && t.launcher);
    CHECK(gen == 1);
    w.x = 8; c.Store(w);
    CHECK(c.Load(t, gen) && t.x == 8 && gen == 2);
    c.Reset();
    CHECK(!c.Load(t, gen));

    // 1 ライター + 2 リーダー: x == y == w == h を毎回の書き込みで揃える。リーダーが食い違いを 1 度でも読んだら失敗
    ho::TargetCell cell;
    std::atomic<bool> stop{false};
    std::atomic<int> torn{0}, reads{0};
    auto reader = [&] {
        while (!stop.load())
        {
            sp::HandoffTarget r;
            std::uint32_t g = 0;
            if (cell.Load(r, g))
            {
                ++reads;
                if (!(r.x == r.y && r.y == r.w && r.w == r.h && static_cast<int>(r.dpi) == r.x % 7)) ++torn;
            }
        }
    };
    std::thread r1(reader), r2(reader);
    for (int i = 1; i <= 5000000 && (i <= 200000 || reads.load() < 1000); ++i)
    {
        sp::HandoffTarget s;
        s.x = s.y = s.w = s.h = i;
        s.dpi = static_cast<float>(i % 7);
        cell.Store(s);
        // 書き込みの合間（seq が偶数のとき）に時々譲る。ctest.ps1 が E コアへ固定して並列に回すと、ライターが書きかけ（奇数）のまま
        // 切り替わり続けてリーダーが 1 度も読めないことがある（reads == 0 で赤）。食い違いの検出は他のコアの並走で引き続き効く。
        if ((i & 1023) == 0) std::this_thread::yield();
    }
    stop = true;
    r1.join(); r2.join();
    CHECK_MSG(torn.load() == 0, "torn reads = %d (of %d)", torn.load(), reads.load());
    CHECK(reads.load() > 0);
}

// ---------------------------------------------------------------- 3. 軌道

// 各成分の差分から、単調（符号が変わらない）と C1（速度が飛ばない）を確かめる
struct PathStats
{
    bool monotone = true;
    double maxVelJump = 0.0, peakVel = 0.0;
};
PathStats Analyse(const ho::Trajectory& tr, double t0, double t1, double step, bool allowRetargetClamp = false)
{
    PathStats s;
    (void)allowRetargetClamp;
    double prev[3] = {0, 0, 0}, prevV[3] = {0, 0, 0};
    bool havePrev = false, haveV = false;
    int dir[3] = {0, 0, 0};
    for (double t = t0; t <= t1 + 1e-9; t += step)
    {
        const ho::LogoBox b = tr.At(t);
        const double cur[3] = { b.x, b.y, b.sz };
        if (havePrev)
        {
            double v[3];
            for (int i = 0; i < 3; ++i)
            {
                v[i] = (cur[i] - prev[i]) / step;
                const int sgn = v[i] > 1e-9 ? 1 : (v[i] < -1e-9 ? -1 : 0);
                if (sgn != 0)
                {
                    if (dir[i] != 0 && sgn != dir[i]) s.monotone = false;
                    dir[i] = sgn;
                }
                s.peakVel = std::max(s.peakVel, std::fabs(v[i]));
                if (haveV) s.maxVelJump = std::max(s.maxVelJump, std::fabs(v[i] - prevV[i]));
                prevV[i] = v[i];
            }
            haveV = true;
        }
        for (int i = 0; i < 3; ++i) prev[i] = cur[i];
        havePrev = true;
    }
    return s;
}

void TestTrajectory()
{
    ho::Trajectory tr;
    ho::LogoBox from; from.x = 700; from.y = 300; from.sz = 94.0 * 2.1 * 1.5;
    ho::LogoBox to; to.x = 8; to.y = 4; to.sz = 24.0;
    tr.Begin(from, to, 120.0, 400.0);
    // 端点
    CHECK(tr.At(0.0) == from && tr.At(120.0) == from);
    const ho::LogoBox e = tr.At(520.0);
    CHECK(Near(e.x, to.x, 1e-9) && Near(e.y, to.y, 1e-9) && Near(e.sz, to.sz, 1e-9));
    CHECK(tr.At(900.0) == to);
    // 単調で C1（0.25ms 刻み。加速度の最大は 24 d / T^2 なので、1 刻みの速度差は 6 d / T^2 * step の程度）
    const PathStats s = Analyse(tr, 0.0, 800.0, 0.25);
    CHECK(s.monotone);
    CHECK_MSG(s.maxVelJump < 0.03 * s.peakVel, "velocity jump %.5g vs peak %.5g", s.maxVelJump, s.peakVel);
    // 始点と終点の速度は 0（ease-in-out）
    CHECK(std::fabs(tr.SlopePerMs(0, 120.0)) < 1e-12);
    CHECK(std::fabs(tr.SlopePerMs(0, 519.999)) < 1e-3);
    // 解析的な傾きが差分と合う
    {
        const double h = 1e-3;
        for (double t : { 150.0, 250.0, 320.0, 450.0, 500.0 })
        {
            const double num = (tr.At(t + h).x - tr.At(t - h).x) / (2 * h);
            CHECK_MSG(Near(num, tr.SlopePerMs(0, t), 1e-5 * std::fabs(from.x - to.x)), "slope at %.0f: %.6g vs %.6g", t, num, tr.SlopePerMs(0, t));
        }
    }
    // 飛行の途中で目標が補正されても、位置と速度が連続で、着地に目標へ着く
    for (double rt : { 200.0, 300.0, 400.0, 480.0 })
    {
        ho::Trajectory r;
        r.Begin(from, to, 120.0, 400.0);
        const ho::LogoBox before = r.At(rt);
        const double vx = r.SlopePerMs(0, rt), vy = r.SlopePerMs(1, rt);
        ho::LogoBox to2 = to; to2.x = 14; to2.y = 9;
        r.Retarget(rt, to2);
        const ho::LogoBox after = r.At(rt);
        CHECK(Near(before.x, after.x, 1e-9) && Near(before.y, after.y, 1e-9) && Near(before.sz, after.sz, 1e-9));
        if (!r.Clamped())
        {
            CHECK_MSG(Near(vx, r.SlopePerMs(0, rt), 1e-9) && Near(vy, r.SlopePerMs(1, rt), 1e-9), "retarget velocity at %.0f", rt);
            const PathStats rs = Analyse(r, rt, 800.0, 0.25);   // 補正のあとの区間（補正より前の履歴は評価しない）
            CHECK_MSG(rs.maxVelJump < 0.05 * rs.peakVel, "retarget@%.0f velocity jump %.5g vs peak %.5g", rt, rs.maxVelJump, rs.peakVel);
        }
        const ho::LogoBox end = r.At(520.0);
        CHECK(Near(end.x, to2.x, 1e-9) && Near(end.y, to2.y, 1e-9));
        // 補正の方向が飛行の向きと同じなら、単調のまま
        ho::Trajectory m;
        m.Begin(from, to, 120.0, 400.0);
        ho::LogoBox to3 = to; to3.x = 2; to3.y = 1;   // さらに先（同じ向き）
        m.Retarget(rt, to3);
        CHECK_MSG(Analyse(m, rt, 800.0, 0.25).monotone, "retarget(same direction)@%.0f monotone", rt);
    }
    // 着地後の補正は箱が目標に追従する（ジャンプで構わない）
    {
        ho::Trajectory r;
        r.Begin(from, to, 120.0, 400.0);
        ho::LogoBox to2 = to; to2.x = 30;
        r.Retarget(700.0, to2);
        CHECK(Near(r.At(710.0).x, 30.0, 1e-12));
    }
}

// ---------------------------------------------------------------- 4. 状態機械

ho::LogoBox StartBox(double dpi) { return ho::StartBoxFromHub(1280.0, 720.0, 2.1 * dpi); }
ho::DriverInput Base(double s, bool hasTarget, const ho::LogoBox& target, const ho::LogoBox& start, std::uint32_t gen = 1)
{
    ho::DriverInput in;
    in.sinceLockMs = s;
    in.hasTarget = hasTarget;
    in.targetGen = gen;
    in.target = target;
    in.startValid = true;
    in.start = start;
    in.flightAvailable = true;
    return in;
}

struct Run
{
    int firstPhase1 = -1, firstPhase2 = -1, firstPhase3 = -1;
    double overlapErr = -1.0;
    bool swapped = false, scheduled = false;
    double pingSL = -1.0;
    double lastSwapAt = -1.0, schedAt = -1.0;
    int degradedAt = -1;
    bool phaseMonotone = true;
    bool boxMonotone = true;
    double maxJump = 0.0;
    ho::Path path = ho::Path::Undecided;
    ho::DegradeReason reason = ho::DegradeReason::None;
};

// 60Hz（16.667ms 刻み）で回す。arriveAtMs < 0 = 最初から届いている、NaN 相当（>= 1e9）= 届かない
Run Drive(const ho::LogoBox& target, const ho::LogoBox& start, double arriveAtMs, bool reduce = false, double endMs = 1000.0)
{
    Run r;
    ho::Driver d(reduce);
    int lastPhase = 0;
    bool haveBox = false;
    ho::LogoBox lastBox;
    int frame = 0;
    for (double s = 0.0; s <= endMs; s += 1000.0 / 60.0, ++frame)
    {
        const bool has = arriveAtMs < 0.0 || s >= arriveAtMs;
        const ho::DriverOutput o = d.Update(Base(s, has, target, start));
        if (o.swapToNoPing) { r.swapped = true; r.lastSwapAt = s; }
        if (o.schedulePing) { r.scheduled = true; r.pingSL = o.pingSinceLockMs; r.schedAt = s; }
        if (o.phase == 1 && r.firstPhase1 < 0) r.firstPhase1 = frame;
        if (o.phase == 2 && r.firstPhase2 < 0)
        {
            r.firstPhase2 = frame;
            if (o.boxValid) r.overlapErr = std::max({ std::fabs(o.box.Cx() - target.Cx()), std::fabs(o.box.Cy() - target.Cy()), std::fabs(o.box.sz - target.sz) });
        }
        if (o.phase == 3 && r.firstPhase3 < 0) r.firstPhase3 = frame;
        if (o.phase == -1 && r.degradedAt < 0) r.degradedAt = frame;
        // phase は 0 → 1 → 2 → 3 の順にだけ進む（-1 と Reduce の 0 → 2 を除く）
        if (o.phase > 0 && lastPhase > 0 && o.phase < lastPhase) r.phaseMonotone = false;
        if (o.phase > 0) lastPhase = o.phase;
        if (o.boxValid)
        {
            if (haveBox)
            {
                // 箱は目標へ向かって動く（着地後は目標に居る）
                const double dPrev = std::fabs(lastBox.x - target.x), dNow = std::fabs(o.box.x - target.x);
                if (dNow > dPrev + 1e-9) r.boxMonotone = false;
                r.maxJump = std::max(r.maxJump, std::fabs(o.box.x - lastBox.x));
            }
            lastBox = o.box;
            haveBox = true;
        }
    }
    r.path = d.GetPath();
    r.reason = d.Reason();
    return r;
}

void TestFastPath()
{
    const ho::LogoBox target = ho::BoxFromRect(8, 4, 16, 16);
    const ho::LogoBox start = StartBox(1.0);
    const Run r = Drive(target, start, -1.0);
    CHECK(r.path == ho::Path::Fast);
    CHECK(!r.swapped && !r.scheduled);                          // 音は master のピンのまま
    CHECK(r.firstPhase1 > 0 && r.firstPhase2 > r.firstPhase1 && r.firstPhase3 > r.firstPhase2);
    CHECK(r.phaseMonotone && r.boxMonotone);
    CHECK_MSG(r.overlapErr >= 0.0 && r.overlapErr <= 0.5, "overlap error %.4f px", r.overlapErr);
    // フレームの粒度（16.7ms）: phase 1 は 120ms 以降の最初のフレーム（frame 8 = 133ms）、phase 2 は 520ms 以降（frame 32 = 533ms）
    CHECK(r.firstPhase1 == 8);
    CHECK(r.firstPhase2 == 32);
    CHECK(r.firstPhase3 == 41);                                  // 520 + 160 = 680 → frame 41（683.3ms）
}

void TestExactTimes()
{
    // 目標を与えたとき 2,148ms（ロックから 520ms）でロゴの中心と大きさが目標と 0.5px 以内。DPI の混在（起動画面 1.0 / 1.5、目標 1.0 / 1.5）
    struct C { double splashDpi, targetDpi; double x, y; };
    const C cases[] = { {1.0, 1.0, 8, 4}, {1.5, 1.0, 8, 4}, {1.0, 1.5, 12, 6}, {1.5, 1.5, 12, 6}, {1.0, 1.0, -1892, 4}, {1.5, 1.25, -2000, -100}, {1.0, 1.0, 5000, 900} };
    for (const C& c : cases)
    {
        const double sz = 16.0 * c.targetDpi;
        const ho::LogoBox target = ho::BoxFromRect(c.x, c.y, sz, sz);
        const ho::LogoBox start = StartBox(c.splashDpi);
        ho::Driver d;
        ho::DriverOutput o = d.Update(Base(0.0, true, target, start));
        o = d.Update(Base(ho::kDecisionSinceLockMs, true, target, start));
        o = d.Update(Base(ho::kPinSinceLockMs, true, target, start));
        CHECK_MSG(o.phase == 2 && o.boxValid, "phase %d at the pin (target %.0f,%.0f dpi %.2f/%.2f)", o.phase, c.x, c.y, c.splashDpi, c.targetDpi);
        CHECK(Near(o.box.Cx(), target.Cx(), 0.5) && Near(o.box.Cy(), target.Cy(), 0.5) && Near(o.box.sz, target.sz, 0.5));
        CHECK(d.GetPath() == ho::Path::Fast);
        // 軌道は全体で単調かつ C1
        const PathStats s = Analyse(d.Traj(), 0.0, 800.0, 0.25);
        CHECK_MSG(s.monotone, "monotone (target %.0f,%.0f)", c.x, c.y);
        CHECK_MSG(s.maxVelJump < 0.03 * s.peakVel, "C1 (target %.0f,%.0f): %.5g vs %.5g", c.x, c.y, s.maxVelJump, s.peakVel);
        // 窓の矩形は両端の箱を含み、面積の上限内（5000 の例は 2 枚目のモニタ越えで大きいが上限内）
        const ho::IRect r = ho::FlightWindowRect(start, target);
        CHECK(r.x <= std::min(start.x, target.x) && r.y <= std::min(start.y, target.y));
        CHECK(r.x + r.w >= std::max(start.x + start.sz, target.x + target.sz));
        CHECK(ho::FlightWindowFits(r));
    }
}

void TestLate()
{
    const ho::LogoBox target = ho::BoxFromRect(8, 4, 16, 16);
    const ho::LogoBox start = StartBox(1.0);
    // T_dec（70ms）の前: 速い経路。後: 遅着。2.0s（ロックから 372ms）の後: 縮退
    {
        const Run r = Drive(target, start, 60.0);   // 60ms = 4 フレーム目で届く（T_dec の前）
        CHECK(r.path == ho::Path::Fast && !r.swapped);
    }
    {
        const Run r = Drive(target, start, 100.0);  // T_dec のあと。フレームの粒度で 100ms 以降の最初のフレーム（116.7ms）
        CHECK(r.path == ho::Path::Late);
        CHECK(r.swapped && r.scheduled);
        CHECK_MSG(r.lastSwapAt >= ho::kDecisionSinceLockMs && r.lastSwapAt < ho::kDecisionSinceLockMs + 17.0, "swap at %.1f", r.lastSwapAt);
        // 飛行の開始 = max(到着, 120)。着地 = 開始 + 400。ピンの stem はその時刻に予約（遅着の経路のピン時刻と、絵の重なりが同じ）
        CHECK_MSG(Near(r.pingSL, std::max(116.667, ho::kFlightStartSinceLockMs) + 400.0, 1.0), "ping at %.2f", r.pingSL);
        CHECK(r.phaseMonotone && r.boxMonotone);
        CHECK(r.overlapErr >= 0.0 && r.overlapErr <= 0.5);
    }
    {
        const Run r = Drive(target, start, 290.0, false, 1500.0);   // 到着は 290ms 以降の最初のフレーム（300ms）→ そこから 400ms
        CHECK(r.path == ho::Path::Late && r.swapped && r.scheduled);
        CHECK_MSG(Near(r.pingSL, 300.0 + 400.0, 0.01), "ping at %.3f", r.pingSL);
        CHECK(r.overlapErr >= 0.0 && r.overlapErr <= 0.5);
        CHECK(r.phaseMonotone && r.boxMonotone);
    }
    {
        const Run r = Drive(target, start, 1e9, false, 1500.0);   // 届かない: ロックから 372ms で縮退。ピンは鳴らさない（予約しない）
        CHECK(r.path == ho::Path::Degraded && r.reason == ho::DegradeReason::NoTarget);
        CHECK(r.swapped && !r.scheduled);                           // T_dec で持ち替え済み（noping）。ピンの stem は予約しない
        CHECK(r.degradedAt >= 0);
        CHECK(r.firstPhase1 < 0 && r.firstPhase2 < 0);
    }
    {
        const Run r = Drive(target, start, 400.0, false, 1500.0);  // 2.0s のあとに届いても、もう飛ばない
        CHECK(r.path == ho::Path::Degraded && r.reason == ho::DegradeReason::NoTarget);
        CHECK(!r.scheduled);
    }
    // 遅着の待ち（T_dec と 372ms のあいだ）: ロゴはハブで静止（phase 0・箱なし・リングはそのまま）
    {
        ho::Driver d;
        d.Update(Base(0.0, false, target, start));
        CHECK(d.Update(Base(80.0, false, target, start)).swapToNoPing);   // T_dec のあと最初の更新で、1 回だけ立つ
        const ho::DriverOutput o = d.Update(Base(200.0, false, target, start));
        CHECK(d.GetPath() == ho::Path::LateWait);
        CHECK(o.phase == 0 && !o.boxValid && o.handoffT == 0.0 && !o.overrideExit);
        CHECK(!o.swapToNoPing);                                      // 1 回だけ立つ
    }
    // 遅着でも、軌道は単調で C1（飛行の開始が後ろへずれても同じカーブ）
    for (double arrive : { 130.0, 200.0, 300.0, 350.0 })
    {
        ho::Driver d;
        for (double s = 0.0; s <= 900.0; s += 1000.0 / 60.0) d.Update(Base(s, s >= arrive, target, start));
        const PathStats ps = Analyse(d.Traj(), 0.0, 1200.0, 0.25);
        CHECK_MSG(ps.monotone && ps.maxVelJump < 0.03 * ps.peakVel, "late arrival %.0f: monotone=%d jump %.5g peak %.5g", arrive, ps.monotone, ps.maxVelJump, ps.peakVel);
    }
}

void TestDegrade()
{
    const ho::LogoBox target = ho::BoxFromRect(8, 4, 16, 16);
    const ho::LogoBox start = StartBox(1.0);
    {   // 飛行窓が載せられない表示器（ULW など）: 最初の更新で縮退（音は変えない）
        ho::DriverInput in = Base(0.0, true, target, start);
        in.flightAvailable = false;
        ho::Driver d;
        const ho::DriverOutput o = d.Update(in);
        CHECK(o.phase == -1 && !o.overrideExit && !o.swapToNoPing && d.Reason() == ho::DegradeReason::NoFlightWindow);
        CHECK(d.Update(Base(600.0, true, target, start)).phase == -1);   // 縮退は戻らない
    }
    {   // 窓の位置が取れない
        ho::DriverInput in = Base(0.0, true, target, start);
        in.startValid = false;
        ho::Driver d;
        CHECK(d.Update(in).phase == -1);
    }
    {   // 目標が遠すぎて飛行窓が上限（2560x1440）を超える
        const ho::LogoBox far = ho::BoxFromRect(-100000, 4, 16, 16);
        ho::Driver d;
        d.Update(Base(0.0, true, far, start));
        const ho::DriverOutput o = d.Update(Base(ho::kDecisionSinceLockMs, true, far, start));
        CHECK(o.phase == -1 && d.Reason() == ho::DegradeReason::TooLarge && !o.schedulePing);
    }
    {   // 呼び側が飛行窓を作れなかった
        ho::Driver d;
        d.Update(Base(0.0, true, target, start));
        d.ForceDegrade();
        CHECK(d.Update(Base(100.0, true, target, start)).phase == -1);
    }
}

void TestReduce()
{
    const ho::LogoBox target = ho::BoxFromRect(8, 4, 16, 16);
    const ho::LogoBox start = StartBox(1.0);
    ho::Driver d(true);
    const ho::DriverOutput o0 = d.Update(Base(0.0, false, target, start));   // 目標が無くても、1 フレーム目で phase 2（飛ばない）
    CHECK(o0.phase == 2 && o0.enteredOverlap && !o0.boxValid && !o0.overrideExit);
    const ho::DriverOutput o1 = d.Update(Base(16.7, true, target, start));
    CHECK(o1.phase == 2 && !o1.enteredOverlap && !o1.swapToNoPing && !o1.schedulePing);
    const Run r = Drive(target, start, -1.0, true);
    CHECK(r.path == ho::Path::Reduce && r.firstPhase2 == 0 && r.firstPhase1 < 0);
}

// ---------------------------------------------------------------- 5. リングと GaugeFrame

void TestRings()
{
    for (int k = 0; k < ho::kRingCount; ++k)
    {
        CHECK(Near(ho::RingAlpha(0.0, k), 1.0, 1e-12));
        CHECK(Near(ho::RingAlpha(1.0, k), 0.0, 1e-12));
        double prev = 1.0;
        for (double t = 0.0; t <= 1.0; t += 0.01)
        {
            const double a = ho::RingAlpha(t, k);
            CHECK(a <= prev + 1e-12);
            prev = a;
        }
        // k 番目は 80ms * k 遅れて始まり、160ms で消える（飛行の進み t = ms / 400）
        const double startMs = k * 80.0;
        CHECK(Near(ho::RingAlpha(startMs / 400.0, k), 1.0, 1e-9));
        CHECK(Near(ho::RingAlpha((startMs + 160.0) / 400.0, k), 0.0, 1e-9));
    }
    // 外周（0）が先に消え始め、内側ほど遅い
    CHECK(ho::RingAlpha(0.3, 0) < ho::RingAlpha(0.3, 1) && ho::RingAlpha(0.3, 1) < ho::RingAlpha(0.3, 2));
    CHECK(ho::RingAlpha(0.5, 4) == 1.0 && ho::RingAlpha(0.5, -1) == 1.0);   // 範囲外のリングは触らない
    // GaugeFrame の既定値: 引き継ぎなしの絵は従来と同じ（比較が default のまま）
    sp::GaugeFrame a, b;
    CHECK(a == b && a.handoffPhase == 0 && a.handoffT == 0.f && a.logoRectPx[2] == 0.f);
    b.handoffPhase = 1;
    CHECK(!(a == b));
    // ApplyToFrame: 縮退・Reduce（overrideExit が偽）は、ピンと窓のフェードを触らない
    sp::GaugeFrame f;
    f.pinT = 0.3f; f.fadeOutT = 0.4f;
    ho::DriverOutput o;
    o.phase = -1;
    ho::ApplyToFrame(o, f, 100.0, 50.0);
    CHECK(f.handoffPhase == -1 && f.pinT == 0.3f && f.fadeOutT == 0.4f && f.logoRectPx[2] == 0.f);
    o.phase = 1; o.overrideExit = true; o.pinT = 0.f; o.fadeOutT = 0.f; o.boxValid = true; o.box = ho::LogoBox{ 300.0, 200.0, 94.0 }; o.handoffT = 0.5;
    ho::ApplyToFrame(o, f, 100.0, 50.0);
    CHECK(f.handoffPhase == 1 && f.fadeOutT == 0.f && f.handoffT == 0.5f);
    CHECK(f.logoRectPx[0] == 200.f && f.logoRectPx[1] == 150.f && f.logoRectPx[2] == 94.f && f.logoRectPx[3] == 94.f);
}

// 起動画面の U の箱とタイトルバーのロゴの規約が一致する（マーク座標 → 画面）
void TestBoxConvention()
{
    const double k = 2.1 * 1.5;
    const ho::LogoBox b = ho::StartBoxFromHub(1000.0, 500.0, k);
    // ハブ（50, 60）→ 箱の規約で (x + sz/2, y + 60 sz/94)
    CHECK(Near(b.x + b.sz * 0.5, 1000.0, 1e-9));
    CHECK(Near(b.y + 60.0 * (b.sz / 94.0), 500.0, 1e-9));
    CHECK(Near(b.sz / 94.0, k, 1e-12));
    const ho::LogoBox t = ho::BoxFromRect(8.0, 4.0, 16.0, 16.0);
    CHECK(t.x == 8.0 && t.y == 4.0 && t.sz == 16.0);
}
} // namespace

int main()
{
    TestConstants();
    TestTargetCell();
    TestTrajectory();
    TestFastPath();
    TestExactTimes();
    TestLate();
    TestDegrade();
    TestReduce();
    TestRings();
    TestBoxConvention();
    std::printf(g_fail ? "SplashHandoffTests: %d FAILED\n" : "SplashHandoffTests: ALL PASS\n", g_fail);
    return g_fail ? 1 : 0;
}
