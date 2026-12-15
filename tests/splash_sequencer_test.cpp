// 起動音 Calibrate の「音を主時計にする」純ロジック（core/SplashSequencer.h。W1-BD5）の単体テスト。
// 音デバイスは一切使わない（モックの時計と、メモリ上のオフライン描画だけ）。素材は assets/editor/sounds/calibrate/ を読む。
//   SplashSequencerTests <repo-root>
#include "core/SplashSequencer.h"

#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace sp = dx12e::splash;

namespace
{
int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); ++g_fail; } } while (0)
#define CHECK_MSG(cond, ...) do { if (!(cond)) { std::printf("FAIL %s:%d  %s  ", __FILE__, __LINE__, #cond); std::printf(__VA_ARGS__); std::printf("\n"); ++g_fail; } } while (0)

std::string g_root;

std::vector<std::uint8_t> ReadAll(const std::string& rel)
{
    std::ifstream f(g_root + "/assets/editor/sounds/calibrate/" + rel, std::ios::binary);
    return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

struct Files
{
    std::vector<std::uint8_t> full, rm, bed, tail, click[24];
};

std::shared_ptr<const sp::CalibrateBank> LoadBank(Files& fl)
{
    fl.full = ReadAll("graphite_1.wav");
    fl.rm = ReadAll("graphite_1_rm.wav");
    fl.bed = ReadAll("stems/bed.wav");
    fl.tail = ReadAll("stems/lock_tail.wav");
    sp::CalibrateBlobs b;
    auto v = [](const std::vector<std::uint8_t>& x) { return sp::BlobView{ x.data(), x.size() }; };
    b.full = v(fl.full); b.rm = v(fl.rm); b.bed = v(fl.bed); b.lockTail = v(fl.tail);
    for (int i = 0; i < 24; ++i)
    {
        char n[40];
        std::snprintf(n, sizeof(n), "stems/click_%02d.wav", i);
        fl.click[i] = ReadAll(n);
        b.click[i] = v(fl.click[i]);
    }
    auto bank = std::make_shared<sp::CalibrateBank>();
    if (!sp::BuildCalibrateBank(b, *bank)) return nullptr;
    return bank;
}

std::vector<float> RenderAll(sp::CalibrateSequencer& s, std::int64_t frames, int chunk = 441)
{
    std::vector<float> out;
    std::vector<float> tmp(static_cast<size_t>(chunk) * 2);
    while (static_cast<std::int64_t>(out.size() / 2) < frames)
    {
        s.Render(tmp.data(), chunk);
        out.insert(out.end(), tmp.begin(), tmp.end());
    }
    return out;
}

bool EqualRange(const std::vector<float>& a, std::int64_t aFrom, const std::vector<float>& b, std::int64_t bFrom, std::int64_t n)
{
    if (aFrom < 0 || bFrom < 0 || (aFrom + n) * 2 > static_cast<std::int64_t>(a.size()) || (bFrom + n) * 2 > static_cast<std::int64_t>(b.size())) return false;
    for (std::int64_t i = 0; i < n * 2; ++i)
        if (a[static_cast<size_t>(aFrom * 2 + i)] != b[static_cast<size_t>(bFrom * 2 + i)]) return false;
    return true;
}

// ---- 実機の音のスレッド + スプラッシュのスレッドの模擬（60fps。音は aheadFrames 先まで描き置く。時計は「聞こえている時刻」）
// 持ち替えとスキップは SplashScreen.cpp と同じ手順: 持ち替えは音が先（手遅れならドライバも速い経路のまま）、スキップは音が決めた時刻でドライバも飛ぶ。
struct Sim
{
    std::vector<float> out;
    std::int64_t tailFrame = -1;
    int lateCues = 0;
    double lockWallMs = std::nan("");
    bool handed = false;
    bool vetoed = false;
    std::int64_t handFrame = -1, handLen = 0;
    bool skipped = false;
    double skipWall = std::nan("");
    int cues = 0, cancelled = 0;
    std::size_t maxVoices = 0;
};

Sim Run(const std::shared_ptr<const sp::CalibrateBank>& bank, bool reduce, double finishMs, const std::vector<double>& skipsMs, double endMs,
        std::int64_t aheadFrames = 882)
{
    sp::CalibrateSequencer seq(bank, reduce);
    sp::GaugeFastDriver drv;
    Sim r;
    std::vector<float> tmp(441 * 2);
    auto fill = [&](std::int64_t target) {
        while (static_cast<std::int64_t>(r.out.size() / 2) < target)
        {
            seq.Render(tmp.data(), 441);
            r.out.insert(r.out.end(), tmp.begin(), tmp.end());
            r.maxVoices = std::max(r.maxVoices, seq.VoiceCount());
        }
    };
    seq.Begin();
    fill(aheadFrames);
    size_t nextSkip = 0;
    for (int k = 0;; ++k)
    {
        const double t = k * 1000.0 / 60.0;
        if (t > endMs) break;
        const bool fin = !std::isnan(finishMs) && t >= finishMs;
        const float prog = std::isnan(finishMs) ? 0.2f : static_cast<float>(std::min(0.99, t / finishMs));
        if (!reduce)
        {
            if (drv.HandOverPending(t, fin))
            {
                if (seq.HandOver(t)) { r.handed = true; r.handFrame = seq.HandOverFrame(); r.handLen = seq.HandOverLen(); }
                else { drv.VetoHandOver(); r.vetoed = true; }
            }
            drv.Update(t, prog, fin);
        }
        while (nextSkip < skipsMs.size() && skipsMs[nextSkip] <= t)
        {
            ++nextSkip;
            const bool first = !r.skipped;
            double used = t;
            const bool eff = seq.Skip(t, &used);
            if (!reduce) drv.Skip(used);
            if (!reduce && first) CHECK_MSG(eff == drv.Skipped(), "audio/driver skip disagree at %.1f (audio %d, driver %d)", t, eff, drv.Skipped());
            if (eff && first) { r.skipped = true; r.skipWall = used; }
        }
        if (!reduce)
        {
            for (std::uint32_t id : drv.TakeCancelledCueIds()) { seq.CancelCue(id); ++r.cancelled; }
            for (const sp::GaugeCue& c : drv.TakeCues()) { seq.AddCue(c); ++r.cues; }
        }
        fill(sp::seq::MsToFrame(t) + aheadFrames);
    }
    while (!seq.Idle() && r.out.size() / 2 < 20u * 44100u) fill(static_cast<std::int64_t>(r.out.size() / 2) + 441);
    r.tailFrame = seq.TailStartFrame();
    r.lateCues = seq.LateCues();
    r.lockWallMs = drv.LockWallMs();
    return r;
}

float MaxStep(const std::vector<float>& v, std::int64_t from, std::int64_t to)
{
    return sp::MaxStepDiff(v, static_cast<size_t>(from), static_cast<size_t>(to));
}

// ----------------------------------------------------------------

void TestBankAndFast(const std::shared_ptr<const sp::CalibrateBank>& bank, const Files& fl)
{
    CHECK(bank && bank->Valid());
    if (!bank) return;
    // 速い経路: 1 ボイスで鳴らしたオフライン描画が graphite_1.wav とビット一致（float でも PCM16 のバイトでも）
    {
        sp::CalibrateSequencer s(bank, false);
        s.Begin();
        const std::vector<float> out = RenderAll(s, bank->FullFrames());
        CHECK(EqualRange(out, 0, bank->full, 0, bank->FullFrames()));
        std::vector<std::uint8_t> pcm;
        for (std::int64_t i = 0; i < bank->FullFrames() * 2; ++i)
        {
            const std::int16_t q = sp::seq::FloatToPcm16(out[static_cast<size_t>(i)]);
            pcm.push_back(static_cast<std::uint8_t>(q & 0xff));
            pcm.push_back(static_cast<std::uint8_t>((q >> 8) & 0xff));
        }
        CHECK(fl.full.size() == 44 + pcm.size());
        CHECK(std::equal(pcm.begin(), pcm.end(), fl.full.begin() + 44));
        RenderAll(s, 441);
        CHECK(s.Idle());                 // 鳴り終えたら空になる
    }
    // Reduce Motion: rm を 1 ボイスで
    {
        sp::CalibrateSequencer s(bank, true);
        s.Begin();
        const std::vector<float> out = RenderAll(s, bank->FullFrames());
        CHECK(EqualRange(out, 0, bank->rm, 0, bank->FullFrames()));
        CHECK(!EqualRange(out, 0, bank->full, 0, bank->FullFrames()));   // 風切りの層が無い別の版
    }
    // lock_tail は full の T_lock 以降とサンプル単位で一致
    CHECK(EqualRange(bank->full, sp::calibrate::kLockSample, bank->lockTail, 0, bank->FullFrames() - sp::calibrate::kLockSample));
    // 1 チャンクの大きさを変えても同じ（チャンク境界で継ぎ目が出ない）
    for (int chunk : { 1, 7, 128, 512, 1024 })
    {
        sp::CalibrateSequencer s(bank, false);
        s.Begin();
        const std::vector<float> out = RenderAll(s, 20000, chunk);
        CHECK(EqualRange(out, 0, bank->full, 0, 20000));
    }
}

// ステムからの再構築（ベッド + クリックのパン・Haas）が master に近い（ロック前、ベッドがループに入る手前まで）
void TestStemReconstruction(const std::shared_ptr<const sp::CalibrateBank>& bank)
{
    // 実機と同じく、予約は発音の 50ms 前に出す（一度に全部入れるとボイスの上限 8 に当たる）
    sp::CalibrateSequencer s(bank, false);
    s.BeginSlow();
    int next = 0;
    std::vector<float> out, tmp(441 * 2);
    const std::int64_t n = sp::seq::MsToFrame(1500.0);
    while (static_cast<std::int64_t>(out.size() / 2) < n)
    {
        const double nowMs = sp::seq::FrameToMs(static_cast<double>(s.OutFrame()));
        while (next < 24 && sp::calibrate::kClickMs[next] <= nowMs + 50.0)
        {
            sp::GaugeCue c;
            c.kind = sp::GaugeCueKind::Click;
            c.index = next;
            c.playAtMs = sp::calibrate::kClickMs[next];
            c.pan = static_cast<float>(sp::DefaultCalibrateEvents().clickPan[next]);
            c.id = static_cast<std::uint32_t>(next + 1);
            s.AddCue(c);
            ++next;
        }
        s.Render(tmp.data(), 441);
        out.insert(out.end(), tmp.begin(), tmp.end());
    }
    CHECK(s.DroppedCues() == 0 && s.LateCues() == 0);
    double se = 0, sr = 0;
    for (std::int64_t i = 0; i < n * 2; ++i)
    {
        const double d = static_cast<double>(out[static_cast<size_t>(i)]) - static_cast<double>(bank->full[static_cast<size_t>(i)]);
        se += d * d;
        sr += static_cast<double>(bank->full[static_cast<size_t>(i)]) * bank->full[static_cast<size_t>(i)];
    }
    const double rmsDb = 10.0 * std::log10(se / static_cast<double>(n * 2) + 1e-30);
    std::printf("stem reconstruction residual RMS %.3f dBFS (signal %.1f)\n", rmsDb, 10.0 * std::log10(sr / static_cast<double>(n * 2)));
    // 受け入れの -60 dBFS（BD1: ステムを足し戻した残差）。以前の -59.965 はボイスの上限を超えた全予約の一括投入でクリックを外していたための誤差だった
    CHECK_MSG(rmsDb <= -60.0, "residual %.3f dBFS", rmsDb);
}

void TestSlowScenarios(const std::shared_ptr<const sp::CalibrateBank>& bank)
{
    const float srcMax = MaxStep(bank->full, 0, bank->FullFrames());
    // 遅い経路の 6 シナリオ: 完了要求の時刻（持ち替え 1,475 より後）
    const double finishes[] = { 1500, 1800, 2300, 3200, 5000, 9000 };
    for (double fin : finishes)
    {
        const Sim r = Run(bank, false, fin, {}, fin + 3000);
        CHECK(r.handed);
        CHECK_MSG(r.tailFrame > 0, "fin=%.0f no tail", fin);
        CHECK(r.lateCues == 0);
        // ロックの音の位置: ドライバが決めた T_lock' にサンプル単位
        CHECK_MSG(r.tailFrame == sp::seq::MsToFrame(r.lockWallMs), "fin=%.0f tail %lld vs lock %.3f", fin, static_cast<long long>(r.tailFrame), r.lockWallMs);
        // ロック以降の出力が lock_tail とサンプル単位で一致（最後まで）
        const std::int64_t tl = static_cast<std::int64_t>(bank->lockTail.size() / 2);
        CHECK_MSG(EqualRange(r.out, r.tailFrame, bank->lockTail, 0, std::min<std::int64_t>(tl, static_cast<std::int64_t>(r.out.size() / 2) - r.tailFrame)),
                  "fin=%.0f tail mismatch", fin);
        CHECK(static_cast<std::int64_t>(r.out.size() / 2) - r.tailFrame >= tl);
        // 継ぎ目が無い: 全体の最大段差が master の最大段差の 1.6 倍以内
        const float m = MaxStep(r.out, 0, static_cast<std::int64_t>(r.out.size() / 2));
        std::printf("slow fin=%.0f  lock@%.2fms  maxStep %.5f (master %.5f)\n", fin, r.lockWallMs, m, srcMax);
        CHECK_MSG(m <= srcMax * 1.6f, "fin=%.0f maxStep %.5f > %.5f", fin, m, srcMax * 1.6f);
        // 持ち替え前は master そのまま
        CHECK(EqualRange(r.out, 0, bank->full, 0, sp::seq::MsToFrame(1475.0)));
        CHECK(r.handFrame >= sp::seq::MsToFrame(1475.0) && r.handLen >= sp::seq::MsToFrame(sp::seq::kHandoverMinFadeMs));
        // 持ち替えの区間: master の落ち（等パワーでない raised-cosine）とベッドの上がりの和になっている（包絡）。段差も細かい（master の同じ区間は 0.04 を超える）
        {
            double worstEnv = 0;
            for (std::int64_t i = 0; i < r.handLen; ++i)
            {
                const double eo = 0.5 * (1.0 + std::cos(3.14159265358979323846 * static_cast<double>(i) / static_cast<double>(r.handLen)));
                for (int ch = 0; ch < 2; ++ch)
                {
                    const size_t idx = static_cast<size_t>((r.handFrame + i) * 2 + ch);
                    const double want = bank->full[idx] * eo + bank->bed[idx] * (1.0 - eo);
                    worstEnv = std::max(worstEnv, std::fabs(static_cast<double>(r.out[idx]) - want));
                }
            }
            const float mh = MaxStep(r.out, r.handFrame - 2, r.handFrame + r.handLen + 2);
            std::printf("  handover@%lld len %lld  envelope err %.2e  maxStep %.5f\n", static_cast<long long>(r.handFrame), static_cast<long long>(r.handLen), worstEnv, mh);
            CHECK_MSG(worstEnv < 1e-3, "fin=%.0f handover envelope err %.2e", fin, worstEnv);
            CHECK_MSG(mh < 0.01f, "fin=%.0f handover step %.5f", fin, mh);
            // 持ち替えは master の C23 の頭（1,543ms）までに終わる
            CHECK(r.handFrame + r.handLen < sp::seq::MsToFrame(sp::calibrate::kClickMs[sp::calibrate::kClickCount - 1]));
        }
        if (r.tailFrame > sp::seq::MsToFrame(2500.0))
        {
            // ベッドのループ継ぎ目（2,000ms = 1,600 + 400）と、ロック直前の 20ms のカット
            const std::int64_t seam = sp::seq::MsToFrame(sp::calibrate::kBedLoopEndMs + (sp::calibrate::kBedLoopEndMs - sp::calibrate::kBedLoopStartMs));
            const float ms = MaxStep(r.out, seam - 64, seam + 64);
            const float mc = MaxStep(r.out, r.tailFrame - sp::seq::MsToFrame(sp::seq::kTailCutFadeMs) - 2, r.tailFrame);
            std::printf("  loop seam %.5f  pre-lock cut %.5f\n", ms, mc);
            CHECK_MSG(ms < 0.01f, "fin=%.0f loop seam step %.5f", fin, ms);
            CHECK_MSG(mc < 0.01f, "fin=%.0f pre-lock cut step %.5f", fin, mc);
            // ロックの直前（クリックもベッドも）は 0 になっている
            CHECK(std::fabs(r.out[static_cast<size_t>((r.tailFrame - 1) * 2)]) < 1e-3f);
        }
    }
    // 完了が持ち替えの前なら速い経路のまま、全体が master と一致
    {
        const Sim r = Run(bank, false, 1200, {}, 5000);
        CHECK(!r.handed);
        CHECK(EqualRange(r.out, 0, bank->full, 0, bank->FullFrames()));
    }
}

// 持ち替えが遅れた（音が先まで描き置いている）とき: master の C23 とロックが二重に鳴らない。音は master のまま最後まで、絵も速い経路のまま
void TestLateHandover(const std::shared_ptr<const sp::CalibrateBank>& bank)
{
    for (std::int64_t aheadMs : { 20, 40, 60, 100, 150, 400 })
    {
        const std::int64_t ahead = sp::seq::MsToFrame(static_cast<double>(aheadMs));
        const Sim r = Run(bank, false, 5000, {}, 8000, ahead);
        std::printf("late handover: ahead %lldms -> %s%s (handFrame %lld len %lld)\n", static_cast<long long>(aheadMs), r.handed ? "handed" : "", r.vetoed ? "vetoed" : "",
                    static_cast<long long>(r.handFrame), static_cast<long long>(r.handLen));
        CHECK(r.handed != r.vetoed);
        if (r.vetoed)
        {
            // master のまま最後まで（C23 もロックも 1 回だけ）。ロックの音の予約も出ない
            CHECK_MSG(EqualRange(r.out, 0, bank->full, 0, bank->FullFrames()), "ahead %lld vetoed but output differs from master", static_cast<long long>(aheadMs));
            CHECK(r.cues == 0 && r.tailFrame < 0 && r.lateCues == 0);
        }
        else
        {
            CHECK(r.handFrame + r.handLen < sp::seq::MsToFrame(sp::calibrate::kClickMs[sp::calibrate::kClickCount - 1]));
            CHECK(r.tailFrame > 0);
        }
        CHECK(r.maxVoices <= 8);
    }
    // 60ms: 持ち替えるが、フェードは短くなり C23 の頭までに終わる。100ms 以上は断る（描き置きが C23 の頭に掛かる）。20ms は通常のフェード（30ms）
    {
        const Sim r60 = Run(bank, false, 5000, {}, 3000, sp::seq::MsToFrame(60.0));
        CHECK(r60.handed && r60.handLen < sp::seq::MsToFrame(sp::seq::kHandoverFadeMs));
        CHECK(Run(bank, false, 5000, {}, 3000, sp::seq::MsToFrame(100.0)).vetoed);
        CHECK(Run(bank, false, 5000, {}, 3000, sp::seq::MsToFrame(150.0)).vetoed);
        const Sim r20 = Run(bank, false, 5000, {}, 3000, sp::seq::MsToFrame(20.0));
        CHECK(r20.handed && r20.handLen == sp::seq::MsToFrame(sp::seq::kHandoverFadeMs));
    }
}

void TestSkip(const std::shared_ptr<const sp::CalibrateBank>& bank)
{
    const float srcMax = MaxStep(bank->full, 0, bank->FullFrames());
    const std::int64_t tl = static_cast<std::int64_t>(bank->lockTail.size() / 2);
    // 6 時刻（持ち替え前: 300/800/1300、境: 1480、持ち替え後でロードが続いている: 1700/2500）
    const double skips[] = { 300, 800, 1300, 1480, 1700, 2500 };
    for (double sk : skips)
    {
        const Sim r = Run(bank, false, std::nan(""), { sk }, sk + 4500);
        CHECK_MSG(r.skipped, "skip %.0f not effective", sk);
        const std::int64_t f = sp::seq::MsToFrame(r.skipWall);
        CHECK_MSG(r.tailFrame == f, "skip %.0f tail %lld vs %lld", sk, static_cast<long long>(r.tailFrame), static_cast<long long>(f));
        const std::int64_t fade = sp::seq::MsToFrame(sp::seq::kSkipFadeMs);
        // フェード（30ms）が終わったあとは lock_tail とサンプル単位で一致
        CHECK_MSG(EqualRange(r.out, f + fade, bank->lockTail, fade, tl - fade), "skip %.0f tail mismatch", sk);
        // スキップ前は master（持ち替え前）のまま
        if (sk < 1400) CHECK(EqualRange(r.out, 0, bank->full, 0, f));
        // クリックノイズ無し: 全体で最大段差が master の 1.6 倍以内。フェードの区間でも同じ
        const float m = MaxStep(r.out, 0, static_cast<std::int64_t>(r.out.size() / 2));
        std::printf("skip %.0f  tail@%lld  maxStep %.5f (master %.5f)\n", sk, static_cast<long long>(f), m, srcMax);
        CHECK_MSG(m <= srcMax * 1.6f, "skip %.0f maxStep %.5f", sk, m);
        // フェードの区間: lock_tail の頭の打撃を引いた残り（落ちていく音）が滑らか。master の同じ区間は 0.04 を超える
        {
            std::vector<float> d;
            for (std::int64_t i = -2; i <= fade + 2; ++i)
                for (int ch = 0; ch < 2; ++ch)
                {
                    const size_t idx = static_cast<size_t>((f + i) * 2 + ch);
                    d.push_back(r.out[idx] - (i >= 0 ? bank->lockTail[static_cast<size_t>(i * 2 + ch)] : 0.0f));
                }
            const float mf = MaxStep(d, 0, d.size() / 2);
            std::printf("   fade region step %.5f\n", mf);
            CHECK_MSG(mf < 0.01f, "skip %.0f fade region step %.5f", sk, mf);
            // 包絡: master だけが鳴っている時刻（持ち替え前）は out - lock_tail = master * raised-cosine
            if (sk < 1400)
            {
                double worst = 0;
                for (std::int64_t i = 0; i < fade; ++i)
                {
                    const double env = 0.5 * (1.0 + std::cos(3.14159265358979323846 * static_cast<double>(i) / static_cast<double>(fade)));
                    for (int ch = 0; ch < 2; ++ch)
                    {
                        const double got = d[static_cast<size_t>((i + 2) * 2 + ch)];
                        worst = std::max(worst, std::fabs(got - bank->full[static_cast<size_t>((f + i) * 2 + ch)] * env));
                    }
                }
                CHECK_MSG(worst < 1e-5, "skip %.0f fade envelope err %.2e", sk, worst);
            }
        }
    }
    // 2 回目のスキップは音に何もしない
    {
        const Sim r = Run(bank, false, std::nan(""), { 800, 900 }, 6000);
        const std::int64_t f = sp::seq::MsToFrame(r.skipWall);
        CHECK(r.tailFrame == f);
        CHECK(EqualRange(r.out, f + 1323, bank->lockTail, 1323, tl - 1323));
    }
    // ロック以降のスキップは何もしない（ロック音を重ねない）
    {
        const Sim r = Run(bank, false, 1200, { 1700 }, 5000);
        CHECK(!r.skipped);
        CHECK(EqualRange(r.out, 0, bank->full, 0, bank->FullFrames()));
    }
    // Reduce Motion のスキップ（音だけ）
    {
        sp::CalibrateSequencer s(bank, true);
        s.Begin();
        std::vector<float> out = RenderAll(s, 441 * 40);
        const std::int64_t f = static_cast<std::int64_t>(out.size() / 2);
        double used = 0;
        CHECK(s.Skip(sp::seq::FrameToMs(static_cast<double>(f)), &used));
        std::vector<float> more = RenderAll(s, tl + 100);
        out.insert(out.end(), more.begin(), more.end());
        CHECK(EqualRange(out, f + 1323, bank->lockTail, 1323, tl - 1323));
    }
    // Reduce Motion / 速い経路のままロック（1,628ms）を過ぎたあとのスキップは何もしない（master の続きがそのまま鳴る。lock_tail を頭から重ねない）
    for (bool reduce : { true, false })
    {
        for (double late : { 1700.0, 2500.0, 3000.0 })
        {
            sp::CalibrateSequencer s(bank, reduce);
            s.Begin();
            const std::vector<float>& ref = reduce ? bank->rm : bank->full;
            std::vector<float> out = RenderAll(s, sp::seq::MsToFrame(late));
            double used = 0;
            CHECK_MSG(!s.Skip(late, &used), "late skip %.0f reduce=%d must be a no-op", late, reduce);
            CHECK(!s.Skipped() && !s.TailStarted());
            std::vector<float> more = RenderAll(s, bank->FullFrames());
            out.insert(out.end(), more.begin(), more.end());
            CHECK_MSG(EqualRange(out, 0, ref, 0, bank->FullFrames()), "late skip %.0f reduce=%d changed the output", late, reduce);
        }
    }
    // 持ち替えを断った速い経路（手遅れ）でも、ロック以降のスキップはドライバ・音の両方が何もしない
    {
        const Sim r = Run(bank, false, std::nan(""), { 2500 }, 4000, 6615);
        CHECK(r.vetoed);
        CHECK(!r.skipped);
        CHECK(EqualRange(r.out, 0, bank->full, 0, bank->FullFrames()));
    }
}

void TestCancelAndSteal(const std::shared_ptr<const sp::CalibrateBank>& bank)
{
    sp::GaugeCue c;
    c.kind = sp::GaugeCueKind::Click; c.index = 3; c.playAtMs = 500; c.pan = 0.f; c.id = 7;
    {
        sp::CalibrateSequencer s(bank, false);
        s.BeginSlow();
        s.AddCue(c);
        CHECK(s.CountKind(sp::VoiceKind::Click) == 1);
        s.CancelCue(7);
        CHECK(s.CountKind(sp::VoiceKind::Click) == 0);
    }
    // 同時 8 本が上限。Render と Render の間に予約が重なっても、数は 8 を超えない（フェード中で残っているものも数える）
    {
        sp::CalibrateSequencer s(bank, false);
        s.BeginSlow();                                       // ベッド 1 本
        std::size_t worst = 0;
        for (int i = 0; i < 40; ++i)
        {
            c.index = i % 24; c.id = static_cast<std::uint32_t>(100 + i); c.playAtMs = 600.0 + i;
            s.AddCue(c);
            worst = std::max(worst, s.VoiceCount());
            CHECK_MSG(s.VoiceCount() <= 8, "voices %zu after cue %d", s.VoiceCount(), i);
        }
        CHECK(s.DroppedCues() >= 33);                        // ベッド + 7 本だけ受け付ける
        std::vector<float> tmp(441 * 2);
        std::vector<float> out;
        for (int k = 0; k < 90; ++k)
        {
            s.Render(tmp.data(), 441);
            out.insert(out.end(), tmp.begin(), tmp.end());
            CHECK_MSG(s.VoiceCount() <= 8, "voices %zu after render %d", s.VoiceCount(), k);
            worst = std::max(worst, s.VoiceCount());
        }
        std::printf("voice cap: worst %zu, dropped %d, evicted %d\n", worst, s.DroppedCues(), s.StolenVoices());
        CHECK(worst <= 8);
        CHECK(MaxStep(out, 0, static_cast<std::int64_t>(out.size() / 2)) < 0.5f);
    }
    // 満杯のときに LockTail / スキップが来ても、ロックの音は必ず鳴り、数は 8 を超えない
    {
        sp::CalibrateSequencer s(bank, false);
        s.BeginSlow();
        for (int i = 0; i < 12; ++i)
        {
            c.index = i; c.id = static_cast<std::uint32_t>(200 + i); c.playAtMs = 600.0;
            s.AddCue(c);
        }
        sp::GaugeCue lk;
        lk.kind = sp::GaugeCueKind::LockTail; lk.playAtMs = 650.0; lk.id = 999;
        s.AddCue(lk);
        CHECK(s.TailStarted());
        CHECK(s.VoiceCount() <= 8);
        CHECK(s.StolenVoices() >= 1);
        std::vector<float> out = RenderAll(s, sp::seq::MsToFrame(650) + 4000);
        const std::int64_t f = sp::seq::MsToFrame(650);
        CHECK(EqualRange(out, f, bank->lockTail, 0, 4000));
    }
    {
        sp::CalibrateSequencer s(bank, false);
        s.BeginSlow();
        for (int i = 0; i < 12; ++i)
        {
            c.index = i; c.id = static_cast<std::uint32_t>(300 + i); c.playAtMs = 100.0;
            s.AddCue(c);
        }
        RenderAll(s, 441 * 20);                              // 全部鳴っている
        CHECK(s.VoiceCount() <= 8);
        CHECK(s.Skip(300.0));
        CHECK(s.VoiceCount() <= 8);
        CHECK(s.TailStarted());
    }
}

void TestClockMap()
{
    // モックのデバイス 2 種。実際のストリームの開始は 123.4567ms（QPC）。
    //  (a) 位置は 10ms 単位に切り捨て、QPC はその位置を測った時刻（整合した組。IAudioClock::GetPosition の想定）。QPC にジッタ +-0.3ms
    //  (b) 位置は 10ms 単位に切り捨て、QPC は「報告した時刻」（組が整合しない側）。報告周期が 9.37ms で量子化の位相が回る
    const double start = 123.4567;
    unsigned seed = 12345;
    auto rnd = [&]() { seed = seed * 1664525u + 1013904223u; return (static_cast<double>(seed >> 8) / 16777216.0) * 2.0 - 1.0; };
    for (int model = 0; model < 2; ++model)
    {
        sp::AudioClockMap m;
        double worst = 0;
        for (int k = 0; k < 600; ++k)
        {
            const double period = model == 0 ? 10.0 : 9.37;
            const double reportAt = 140.0 + k * period;
            const double trueMs = reportAt - start;
            const double quant = std::floor(trueMs / 10.0) * 10.0;
            const std::int64_t frames = static_cast<std::int64_t>(quant * 44.1);
            const double stamp = model == 0 ? start + quant + rnd() * 0.3 : reportAt;
            m.Report(frames, stamp);
            if (!m.Valid() || k < 100) continue;                     // 窓が埋まるまでは対象外
            for (int j = 0; j < 10; ++j)                              // 報告と報告の間の任意の時刻で換算
            {
                const double now = reportAt + j;
                worst = std::max(worst, std::fabs(m.TimelineMsAt(now) - (now - start)));
            }
        }
        std::printf("clock map model %c worst error %.3f ms\n", 'a' + model, worst);
        CHECK_MSG(worst <= 0.5, "model %d worst %.3f", model, worst);
    }
    sp::AudioClockMap m2;
    m2.Report(0, 100.0);
    CHECK(!m2.Valid());                                             // frames == 0 は無視（まだ動いていない）
    for (double ms : { 268.0045, 1628.0045, 2148.0, 3749.99 })
    {
        const double back = sp::seq::FrameToMs(static_cast<double>(sp::seq::MsToFrame(ms)));
        CHECK(std::fabs(back - ms) <= 0.5 * 1000.0 / 44100.0 + 1e-9);
    }
}

void TestAudioDrives()
{
    // この表示で音なし（Start しない）: 前の表示の音の状態が残っていても、持ち替え・スキップ・予約を音へ渡さない
    sp::TimelineClock none;
    none.Begin(0.0, false);
    CHECK(!sp::AudioDrivesPicture(false, true, none));
    CHECK(!sp::AudioDrivesPicture(true, true, none));          // 時計が QPC（音が期待されていても落ちている）
    sp::TimelineClock live;
    live.Begin(0.0, true);
    CHECK(sp::AudioDrivesPicture(true, true, live));
    CHECK(!sp::AudioDrivesPicture(true, false, live));         // Start 前
    live.Now(800.0, -1.0);                                     // 猶予 700ms を過ぎても動かない → QPC へ
    CHECK(!live.UsingAudio());
    CHECK(!sp::AudioDrivesPicture(true, true, live));          // 絵が落ちたら音へ渡さない（あとから始まる音とずれない）
}

void TestTimelineClock()
{
    {
        sp::TimelineClock c;
        c.Begin(1000.0, false);
        CHECK(std::fabs(c.Now(1000.0, -1.0)) < 1e-9);
        CHECK(std::fabs(c.Now(1500.0, -1.0) - 500.0) < 1e-9);
    }
    {
        sp::TimelineClock c;
        c.Begin(1000.0, true);
        CHECK(c.Now(1100.0, -1.0) == 0.0);
        CHECK(std::fabs(c.Now(1200.0, 90.0) - 90.0) < 1e-9);
        CHECK(std::fabs(c.Now(1300.0, 190.0) - 190.0) < 1e-9);
        CHECK(c.UsingAudio());
        CHECK(c.Now(1400.0, 150.0) >= 190.0);              // 単調
    }
    {
        sp::TimelineClock c;                                // 開けなかった: 猶予のあとに QPC で完走
        c.Begin(0.0, true);
        double t = 0;
        for (int k = 1; k <= 60; ++k) t = c.Now(k * 16.7, -1.0);
        CHECK(!c.UsingAudio());
        CHECK(t > 250.0);   // 猶予（700ms）の間は 0 で待ち、そこから QPC で進む
    }
    {
        sp::TimelineClock c;                                // デバイスを開くのが遅い（400ms）。音が動き出した時点を基準に停止判定する（止まったと誤判定しない）
        c.Begin(0.0, true);
        double last = 0;
        for (int k = 1; k <= 180; ++k)
        {
            const double wall = k * 16.7;
            const double audio = wall < 400.0 ? -1.0 : wall - 400.0;
            const double t = c.Now(wall, audio);
            CHECK(t >= last);
            last = t;
        }
        CHECK(c.UsingAudio());
        CHECK(std::fabs(last - (180 * 16.7 - 400.0)) < 1e-6);
    }
    {
        sp::TimelineClock c;                                // 止まった: 飛ばない・戻らない
        c.Begin(0.0, true);
        double last = 0;
        for (int k = 1; k <= 120; ++k)
        {
            const double wall = k * 16.7;
            const double audio = wall < 1000.0 ? wall - 20.0 : 980.0;
            const double t = c.Now(wall, audio);
            CHECK(t >= last);
            CHECK(t - last < 40.0);
            last = t;
        }
        CHECK(!c.UsingAudio());
        CHECK(last > 1500.0);
    }
}

void TestGate()
{
    int opens = 0;
    auto open = [&]() { ++opens; return true; };
    sp::SoundGate g;
    CHECK(!sp::SoundGate{}.Allowed());                 // 既定は Off（鳴らさない）
    CHECK(!sp::OpenIfAllowed(g, open));
    CHECK(opens == 0);
    g.mode = sp::StartupSoundMode::Full;               // 明示したときだけ開く
    CHECK(sp::OpenIfAllowed(g, open));
    CHECK(opens == 1);

    // 3 モード × 鳴らさない条件（--no-splash-sound / UNO_NO_SPLASH_SOUND / ヘッドレス・--background・selftest / RDP）の表（W2-BD-B4）。
    // 条件のどれかが立てばモードに関わらず開かない。モードは Off のときだけ単独で止める。Always でも条件は優先する。
    const sp::StartupSoundMode modes[3] = { sp::StartupSoundMode::Full, sp::StartupSoundMode::Always, sp::StartupSoundMode::Off };
    for (sp::StartupSoundMode m : modes)
    {
        sp::SoundGate c[6];
        for (sp::SoundGate& x : c) x.mode = m;
        c[0].argOn = false;
        c[1].envOff = true;
        c[2].headless = true;          // --headless / --background / --splash-selftest はどれも headless に畳まれる
        c[3].remoteSession = true;
        // c[4] = 条件なし、c[5] = 全部
        c[5].argOn = false; c[5].envOff = true; c[5].headless = true; c[5].remoteSession = true;
        for (int i = 0; i < 4; ++i) CHECK(!c[i].Allowed());
        CHECK(c[4].Allowed() == (m != sp::StartupSoundMode::Off));
        CHECK(!c[5].Allowed());
        const int before = opens;
        for (const sp::SoundGate& x : c) sp::OpenIfAllowed(x, open);
        CHECK(opens - before == (m != sp::StartupSoundMode::Off ? 1 : 0));   // 開くのは「条件なし」の Full / Always だけ
    }
    { sp::SoundGate f; f.mode = sp::StartupSoundMode::Full; CHECK(f.MayCompressRepeat() && f.Allowed()); }
    { sp::SoundGate a2; a2.mode = sp::StartupSoundMode::Always; CHECK(!a2.MayCompressRepeat() && a2.Allowed()); }
    { sp::SoundGate o; o.mode = sp::StartupSoundMode::Off; CHECK(!o.Allowed()); }
}

void TestStartupSoundMode()
{
    using M = sp::StartupSoundMode;
    // 名前の往復
    for (M m : { M::Full, M::Always, M::Off })
    {
        M back = M::Full;
        CHECK(sp::ParseStartupSoundMode(sp::StartupSoundModeName(m), back) && back == m);
    }
    M x = M::Always;
    CHECK(!sp::ParseStartupSoundMode("FULL", x) && !sp::ParseStartupSoundMode("", x) && !sp::ParseStartupSoundMode(nullptr, x));
    CHECK(x == M::Always);                                      // 失敗では触らない
    // 既定は Off。古い設定ファイル（startupSound だけ）も、キーが無いときも鳴らさない
    CHECK(sp::ResolveStartupSoundMode(nullptr, 0) == M::Off);
    CHECK(sp::ResolveStartupSoundMode(nullptr, 1) == M::Off);   // 過去にオンだった人も黙らせる
    CHECK(sp::ResolveStartupSoundMode(nullptr, -1) == M::Off);  // どちらも無い
    // 新しいキー: 明示した full / always だけ鳴る
    CHECK(sp::ResolveStartupSoundMode("full", -1) == M::Full);
    CHECK(sp::ResolveStartupSoundMode("always", -1) == M::Always);
    CHECK(sp::ResolveStartupSoundMode("off", -1) == M::Off);
    CHECK(sp::ResolveStartupSoundMode("bogus", -1) == M::Off);  // 知らない名前は Off
    CHECK(sp::ResolveStartupSoundMode("bogus", 1) == M::Off);
    CHECK(sp::ResolveStartupSoundMode("bogus", 0) == M::Off);
    // 両方（新しいビルドの書き出し）: 整合しているならモードのまま
    CHECK(sp::ResolveStartupSoundMode("always", 1) == M::Always);
    CHECK(sp::ResolveStartupSoundMode("full", 1) == M::Full);
    CHECK(sp::ResolveStartupSoundMode("off", 0) == M::Off);
    // 古いビルドが startupSound=false に切り替えた → Off。モードが off なら startupSound=true が残っても Off
    CHECK(sp::ResolveStartupSoundMode("always", 0) == M::Off);
    CHECK(sp::ResolveStartupSoundMode("full", 0) == M::Off);
    CHECK(sp::ResolveStartupSoundMode("off", 1) == M::Off);
}

void TestPanLaw()
{
    const sp::seq::PanLaw c = sp::seq::MakePanLaw(0.0);
    CHECK(std::fabs(c.gainL - 0.70710678f) < 1e-6f && std::fabs(c.gainR - 0.70710678f) < 1e-6f);
    CHECK(c.delayL == 0 && c.delayR == 0);
    const sp::seq::PanLaw r = sp::seq::MakePanLaw(0.6);
    CHECK(r.gainR > r.gainL);
    CHECK(r.delayL > 0 && r.delayR == 0);             // pan > 0 は L を遅らせる
    CHECK(r.delayL == static_cast<std::int64_t>(std::llround(0.6 * 0.35e-3 * 44100.0)));
    const sp::seq::PanLaw l = sp::seq::MakePanLaw(-1.0);
    CHECK(l.delayR > 0 && l.delayL == 0);
    for (double p : { -1.0, -0.4, 0.0, 0.3, 1.0 })
    {
        const sp::seq::PanLaw x = sp::seq::MakePanLaw(p);
        CHECK(std::fabs(x.gainL * x.gainL + x.gainR * x.gainR - 1.0f) < 1e-5f);
    }
}
// ---- W2 BD-B5: 遅着の引き継ぎの音。素材（graphite_1_noping.wav / stems/ping.wav）はまだ無いので、実の full から合成する:
//   noping = 実の full、ping = 4,000 フレームのバースト、full' = noping + ping（ピンのフレームに足す）。
void TestHandoffAudio(const std::shared_ptr<const sp::CalibrateBank>& real)
{
    const std::int64_t pingFrame = sp::calibrate::kEvents[sp::calibrate::kEventCount - 2].sample;   // Ping（2,148.0045ms）
    CHECK(sp::calibrate::kEvents[sp::calibrate::kEventCount - 2].kind == sp::calibrate::EventKind::Ping);
    auto bank = std::make_shared<sp::CalibrateBank>(*real);
    CHECK(!bank->HasHandoffAudio());   // 素材が無いときは何もしない
    {
        sp::CalibrateSequencer s(bank);
        s.Begin();
        CHECK(!s.SwapToNoPing(1698.0));
        CHECK(!s.SchedulePing(2148.0));
        const std::vector<float> out = RenderAll(s, bank->FullFrames());
        CHECK(EqualRange(out, 0, bank->full, 0, bank->FullFrames()));   // 持ち替えも予約も効かず、master のまま（ビット一致）
    }
    const std::int64_t burstLen = 4000;
    std::vector<float> burst(static_cast<size_t>(burstLen) * 2);
    for (std::int64_t i = 0; i < burstLen; ++i)
    {
        const float v = 0.25f * static_cast<float>(std::sin(i * 0.2)) * static_cast<float>(std::exp(-static_cast<double>(i) / 900.0));
        burst[static_cast<size_t>(i) * 2] = v;
        burst[static_cast<size_t>(i) * 2 + 1] = v;
    }
    bank->noping = real->full;
    bank->ping = burst;
    for (std::int64_t i = 0; i < burstLen; ++i)
    {
        bank->full[static_cast<size_t>(pingFrame + i) * 2] += burst[static_cast<size_t>(i) * 2];
        bank->full[static_cast<size_t>(pingFrame + i) * 2 + 1] += burst[static_cast<size_t>(i) * 2 + 1];
    }
    CHECK(bank->HasHandoffAudio());

    // 速い経路（目標が T_dec までに来た）: 何も持ち替えない。master のピンのまま
    {
        sp::CalibrateSequencer s(bank);
        s.Begin();
        const std::vector<float> out = RenderAll(s, bank->FullFrames());
        CHECK(EqualRange(out, 0, bank->full, 0, bank->FullFrames()));
    }
    // 遅着: T_dec（1,698ms）で持ち替え、着地（2,148 と 2,300）にピンの stem をサンプル単位で予約
    for (double landMs : { 2148.0045, 2300.0, 2500.0 })
    {
        sp::CalibrateSequencer s(bank);
        s.Begin();
        std::vector<float> out;
        std::vector<float> tmp(441 * 2);
        auto fillTo = [&](std::int64_t frames) { while (static_cast<std::int64_t>(out.size() / 2) < frames) { s.Render(tmp.data(), 441); out.insert(out.end(), tmp.begin(), tmp.end()); } };
        fillTo(sp::seq::MsToFrame(1698.0));          // 音は T_dec まで描き置き
        CHECK(s.SwapToNoPing(1698.0));
        CHECK(!s.SwapToNoPing(1700.0));               // 2 回目は何もしない
        fillTo(sp::seq::MsToFrame(1900.0));
        CHECK(s.SchedulePing(landMs));
        const std::int64_t want = sp::seq::MsToFrame(landMs);
        CHECK(s.PingFrame() == want);                // サンプル単位（絵のピンと同じフレーム）
        fillTo(bank->FullFrames());
        // ピンの前: 持ち替えのクロスフェードを含めて noping と一致（等ゲイン。重みの和が 1 なので同じ信号はそのまま）。差は -60dBFS よりずっと小さい
        double maxd = 0.0;
        for (std::int64_t i = 0; i < want * 2; ++i)
            maxd = std::max(maxd, std::fabs(static_cast<double>(out[static_cast<size_t>(i)]) - static_cast<double>(bank->noping[static_cast<size_t>(i)])));
        CHECK_MSG(maxd < 1e-6, "pre-ping diff %.3g (land %.1f)", maxd, landMs);
        // ピン: noping + ping が want から（立ち上がりのフレームが予約と一致）
        double maxp = 0.0;
        for (std::int64_t i = 0; i < burstLen; ++i)
            for (int c = 0; c < 2; ++c)
                maxp = std::max(maxp, std::fabs(static_cast<double>(out[static_cast<size_t>((want + i) * 2 + c)]) -
                                                 (static_cast<double>(bank->noping[static_cast<size_t>((want + i) * 2 + c)]) + static_cast<double>(burst[static_cast<size_t>(i) * 2 + c]))));
        CHECK_MSG(maxp < 1e-6, "ping mismatch %.3g (land %.1f)", maxp, landMs);
        // クリックノイズが無い: 持ち替えの区間（1,698〜1,728ms）の隣り合うサンプルの差が、noping 自身の最大の差を超えない
        const float srcStep = MaxStep(bank->noping, sp::seq::MsToFrame(1690.0), sp::seq::MsToFrame(1740.0));
        const float outStep = MaxStep(out, sp::seq::MsToFrame(1690.0), sp::seq::MsToFrame(1740.0));
        CHECK_MSG(outStep <= srcStep * 1.0001f + 1e-7f, "crossfade click: out %.6g src %.6g", outStep, srcStep);
        CHECK(s.NoPingSwapped());
    }
    // ピンを予約しない（縮退）: 持ち替えのあと、noping のまま最後まで（ピンは鳴らない）
    {
        sp::CalibrateSequencer s(bank);
        s.Begin();
        std::vector<float> out;
        std::vector<float> tmp(441 * 2);
        while (static_cast<std::int64_t>(out.size() / 2) < sp::seq::MsToFrame(1698.0)) { s.Render(tmp.data(), 441); out.insert(out.end(), tmp.begin(), tmp.end()); }
        CHECK(s.SwapToNoPing(1698.0));
        while (static_cast<std::int64_t>(out.size() / 2) < bank->FullFrames()) { s.Render(tmp.data(), 441); out.insert(out.end(), tmp.begin(), tmp.end()); }
        CHECK(EqualRange(out, sp::seq::MsToFrame(1800.0), bank->noping, sp::seq::MsToFrame(1800.0), bank->FullFrames() - sp::seq::MsToFrame(1800.0)));
    }
    // Reduce Motion は持ち替えない
    {
        sp::CalibrateSequencer s(bank, true);
        s.Begin();
        CHECK(!s.SwapToNoPing(1698.0));
    }
}
} // namespace

int main(int argc, char** argv)
{
    if (argc < 2) { std::printf("usage: SplashSequencerTests <repo-root>\n"); return 2; }
    g_root = argv[1];
    Files fl;
    auto bank = LoadBank(fl);
    CHECK(bank != nullptr);
    if (bank)
    {
        TestBankAndFast(bank, fl);
        TestStemReconstruction(bank);
        TestSlowScenarios(bank);
        TestLateHandover(bank);
        TestSkip(bank);
        TestCancelAndSteal(bank);
        TestHandoffAudio(bank);
    }
    TestClockMap();
    TestTimelineClock();
    TestAudioDrives();
    TestGate();
    TestStartupSoundMode();
    TestPanLaw();
    std::printf(g_fail ? "SplashSequencerTests: %d FAILED\n" : "SplashSequencerTests: ALL PASS\n", g_fail);
    return g_fail ? 1 : 0;
}
