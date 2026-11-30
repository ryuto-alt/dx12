// UI 効果音の判定の純ロジック（src/editor/EditorSfxLogic.h）のテスト（W2-BD-B6）。デバイスも Application も要らない。
// 数値は EditorSfxCues.gen.h の表から読む（ここにも直書きしない）。
// 実行: ctest --output-on-failure -R EditorSfxLogic
#include "editor/EditorSfxLogic.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>

using namespace dx12e::ui::sfx;
using namespace dx12e::ui::sfx::logic;

namespace
{
int g_failures = 0;
int g_checks = 0;
void Check(bool cond, const char* label)
{
    ++g_checks;
    if (cond) return;
    ++g_failures;
    std::printf("  NG  %s\n", label);
}
bool Near(float a, float b, float eps = 1e-4f) { return std::fabs(a - b) <= eps; }

constexpr double kClip = 100.0;     // 既定の素材の長さ（ms）
constexpr double kLong = 10000.0;   // 同時発音の検査用（ずっと鳴っている）

Config Cfg(Mode m, bool playing = false)
{
    Config c;
    c.mode = m;
    c.gamePlaying = playing;
    return c;
}

// Detailed で、発音数に邪魔されないよう素材を短くして時刻だけ進める。
Decision At(State& st, const Config& c, Cue cue, double t, double clip = kClip) { return Decide(st, c, cue, t, clip); }

void TestTable()
{
    Check(kCueCount == 27, "cue は 27 種");
    int nA = 0, nB = 0, nC = 0;
    for (int i = 0; i < kCueCount; ++i)
    {
        const CueInfo& ci = kInfo[i];
        nA += ci.group == 'A'; nB += ci.group == 'B'; nC += ci.group == 'C';
        // 再生中に鳴らさない B / C は、減衰後が下限を割ること（表と規則の整合）
        if (ci.group != 'A' && !ci.preDuck)
            Check(ci.lufsM + gen::kPlayDuckDb < gen::kFloorLufsM, "B / C は減衰後に下限 -44 を割る");
        if (ci.hasRm) Check(ci.rmFile[0] != '\0', "hasRm には rmFile がある");
    }
    Check(nA > 0 && nB > 0 && nC > 0, "3 群ともある");
    Cue c{};
    Check(ParseCue("play.start", c) && c == Cue::PlayStart, "ID で引ける");
    Check(ParseCue("PlayStop", c) && c == Cue::PlayStop, "列挙子名で引ける");
    Check(!ParseCue("nope", c) && !ParseCue(nullptr, c), "未知は false");
    Mode m{};
    Check(ParseMode("standard", m) && m == Mode::Standard, "モード名");
    Check(!ParseMode("loud", m), "未知のモードは false");
}

void TestModeGroupMatrix()
{
    const Mode modes[] = {Mode::Off, Mode::Subtle, Mode::Standard, Mode::Detailed};
    for (Mode m : modes)
        for (int i = 0; i < kCueCount; ++i)
        {
            State st;
            const Decision d = At(st, Cfg(m), static_cast<Cue>(i), 1000.0);
            const char g = kInfo[i].group;
            bool want = false;
            switch (m)
            {
            case Mode::Off: want = false; break;
            case Mode::Subtle: want = g == 'A'; break;
            case Mode::Standard: want = g == 'A' || g == 'B'; break;
            case Mode::Detailed: want = true; break;
            }
            Check(d.play == want, "モード x 群の表");
            if (!want) Check(std::string(d.reason) == "mode", "モードで捨てた理由は mode");
        }
}

void TestGain()
{
    // 控えめは A に -6dB。標準・詳細では掛けない。
    for (int i = 0; i < kCueCount; ++i)
    {
        const CueInfo& ci = kInfo[i];
        if (ci.jitter) continue;   // 揺らぎは別の検査
        State s1, s2, s3;
        if (ci.group == 'A')
        {
            const Decision d = At(s1, Cfg(Mode::Subtle), static_cast<Cue>(i), 0.0);
            Check(Near(d.gainDb, ci.gainDb + gen::kQuietDb), "控えめの A は -6dB");
        }
        const Decision e = At(s2, Cfg(Mode::Standard), static_cast<Cue>(i), 0.0);
        if (e.play) Check(Near(e.gainDb, ci.gainDb), "標準は表の gainDb のまま");
        const Decision f = At(s3, Cfg(Mode::Detailed), static_cast<Cue>(i), 0.0);
        Check(f.play && Near(f.gainDb, ci.gainDb), "詳細は全部表の gainDb");
    }
    // 遅延の範囲
    State st;
    Config c = Cfg(Mode::Detailed);
    c.avDelayMs = 100;
    Check(At(st, c, Cue::ClickConfirm, 0.0).delayMs == kMaxAvDelayMs, "遅延は 60 までに丸める");
    c.avDelayMs = -5;
    Check(At(st, c, Cue::DetentOn, 0.0).delayMs == 0, "遅延は 0 以上");
    c.avDelayMs = 25;
    Check(At(st, c, Cue::DetentOff, 0.0).delayMs == 25, "既定の 25ms");
    // 素材が無い音は鳴らさない
    State s2;
    const Decision d = Decide(s2, Cfg(Mode::Detailed), Cue::ClickConfirm, 0.0, 0.0);
    Check(!d.play && std::string(d.reason) == "nopcm", "PCM が無い音は無音");
}

void TestDedupe()
{
    State st;
    const Config c = Cfg(Mode::Detailed);
    Check(At(st, c, Cue::ClickConfirm, 0.0).play, "最初は鳴る");
    Check(!At(st, c, Cue::ClickConfirm, 29.0).play, "30ms 以内は捨てる");
    Check(std::string(At(st, c, Cue::ClickConfirm, 29.5).reason) == "dedupe", "理由は dedupe");
    Check(At(st, c, Cue::ClickConfirm, 30.0).play, "30ms ちょうどは鳴る");
    // 別の ID は影響しない
    Check(At(st, c, Cue::DetentOn, 31.0).play, "別の ID は重ならない");
    // 捨てた要求は窓を延ばさない（連打でも 30ms おきには鳴る）
    int played = 0;
    State s2;
    for (int i = 0; i < 100; ++i) played += At(s2, c, Cue::SaveOk, i * 10.0).play ? 1 : 0;
    Check(played == 34, "10ms おきの 100 回（1 秒）は 30ms おきの 34 回");
}

void TestRateLimits()
{
    const Config c = Cfg(Mode::Detailed);
    const Cue limited[] = {Cue::Ratchet, Cue::BuildStep, Cue::HoverTick};
    for (Cue cue : limited)
    {
        State st;
        const int cap = Info(cue).maxPerSec;
        Check(cap > 0, "上限がある音");
        int played = 0;
        bool sawRate = false;
        for (double t = 0.0; t < 1000.0; t += 31.0)   // 31ms おき = 毎秒 32 回
        {
            const Decision d = At(st, c, cue, t, 5.0);
            played += d.play ? 1 : 0;
            if (std::string(d.reason) == "rate") sawRate = true;
        }
        Check(played == (cap < 33 ? cap : 33), "1 秒の中で上限ちょうどまで鳴る");
        Check(sawRate || cap >= 32, "上限を超えた分は rate で捨てる");
        // 1 秒たてばまた鳴る
        Check(At(st, c, cue, 2000.0, 5.0).play, "1 秒後にまた鳴る");
    }
    // 表の値が仕様どおり（gen.h の値であって C++ の直書きではない）
    Check(Info(Cue::Ratchet).maxPerSec == 30 && Info(Cue::BuildStep).maxPerSec == 12 && Info(Cue::HoverTick).maxPerSec == 20,
          "ratchet 30 / build.step 12 / hover.tick 20");
}

void TestMerge()
{
    State st;
    const Config c = Cfg(Mode::Subtle);
    const int ms = Info(Cue::NotifyError).mergeMs;
    Check(ms == 5000, "エラーは 5 秒でまとめる");
    Check(At(st, c, Cue::NotifyError, 0.0).play, "最初のエラーは鳴る");
    Check(std::string(At(st, c, Cue::NotifyError, 1000.0).reason) == "merged", "5 秒以内は 1 回にまとめる");
    Check(!At(st, c, Cue::NotifyError, 4999.0).play, "4999ms でもまとめる");
    Check(At(st, c, Cue::NotifyError, 5000.0).play, "5 秒たてば鳴る");
    // 別のエラー系（build.fail）は影響しない
    State s2;
    Check(At(s2, c, Cue::NotifyError, 0.0).play && At(s2, c, Cue::BuildFail, 100.0).play, "build.fail はまとめの対象外");
}

void TestVoiceLimit()
{
    const Config c = Cfg(Mode::Detailed);
    // C 4 + B 4 で 8 本埋める
    const Cue fillCB[] = {Cue::HoverTick, Cue::TabSelect, Cue::TreeOpen, Cue::TreeClose,
                          Cue::ClickConfirm, Cue::DetentOn, Cue::DetentOff, Cue::DropReject};
    State st;
    double t = 0.0;
    for (Cue cue : fillCB)
    {
        const Decision d = Decide(st, c, cue, t, kLong);
        Check(d.play, "8 本までは鳴る");
        t += 40.0;
    }
    // 9 本目の C は捨てる（同じ階級は B / C なら新しい方を捨てる）
    Decision d = Decide(st, c, Cue::TreeOpen, t, kLong);   // dedupe を避けるため時刻を進めてある
    Check(!d.play && std::string(d.reason) == "voices", "あふれた C は捨てる");
    t += 40.0;
    // A は C を奪う（一番古い C = 枠 0 の HoverTick）
    d = Decide(st, c, Cue::PlayPause, t, kLong);
    Check(d.play && d.stolenSlot == 0 && d.slot == 0, "A は一番古い C を奪う");
    t += 40.0;
    // B も C を奪う（次に古い C = 枠 1）
    d = Decide(st, c, Cue::SaveOk, t, kLong);
    Check(d.play && d.stolenSlot == 1, "B は C を奪う");
    t += 40.0;
    d = Decide(st, c, Cue::DragLift, t, kLong);
    Check(d.play && d.stolenSlot == 2, "次の C を奪う");
    t += 40.0;
    d = Decide(st, c, Cue::DropSettle, t, kLong);
    Check(d.play && d.stolenSlot == 3, "最後の C を奪う");
    t += 40.0;
    // C が無くなったので、B の要求は B の古いものを奪わずに捨てる
    d = Decide(st, c, Cue::PaletteOpen, t, kLong);
    Check(!d.play && std::string(d.reason) == "voices", "B は B を奪わず捨てる");
    t += 40.0;
    // A は B を奪う（B の一番古い = 枠 4 の ClickConfirm）
    d = Decide(st, c, Cue::BuildStart, t, kLong);
    Check(d.play && d.stolenSlot == 4, "A は B を奪う");

    // A だけで 8 本埋めると、9 本目の A は一番古い A を奪う（A は捨てない）
    State s2;
    const Cue as[] = {Cue::PlayStart, Cue::PlayPause, Cue::PlayResume, Cue::PlayStop,
                      Cue::FrameStep, Cue::BuildStart, Cue::BuildOk, Cue::NotifyWarn};
    t = 0.0;
    for (Cue cue : as) { Check(Decide(s2, c, cue, t, kLong).play, "A が 8 本"); t += 40.0; }
    d = Decide(s2, c, Cue::NotifyInfo, t, kLong);
    Check(d.play && d.stolenSlot == 0, "9 本目の A は一番古い A を奪う");
    t += 40.0;
    d = Decide(s2, c, Cue::ClickConfirm, t, kLong);
    Check(!d.play && std::string(d.reason) == "voices", "A で埋まっているときの B は捨てる");

    // 鳴り終わった枠は空く
    State s3;
    for (int i = 0; i < 8; ++i) Decide(s3, c, fillCB[i], i * 40.0, 100.0);
    d = Decide(s3, c, Cue::SaveOk, 1000.0, 100.0);
    Check(d.play && d.stolenSlot == -1, "鳴り終わった枠は奪わず使う");
}

void TestGamePlaying()
{
    for (Mode m : {Mode::Subtle, Mode::Standard, Mode::Detailed})
        for (int i = 0; i < kCueCount; ++i)
        {
            const CueInfo& ci = kInfo[i];
            if (ci.jitter) continue;
            State st;
            const Config c = Cfg(m, true);
            const Decision d = At(st, c, static_cast<Cue>(i), 0.0);
            if (!ModeAllowsGroup(m, ci.group)) continue;
            if (ci.group != 'A')
            {
                Check(!d.play && std::string(d.reason) == "playing", "再生中は B / C を鳴らさない");
                continue;
            }
            Check(d.play, "再生中も A は鳴る");
            float want = ci.gainDb + (m == Mode::Subtle ? gen::kQuietDb : 0.0f) + (ci.preDuck ? 0.0f : gen::kPlayDuckDb);
            Check(Near(d.gainDb, want), "再生中の A は -12dB（play.* は減衰の前の音量）");
        }
    // play.* は preDuck
    for (Cue cue : {Cue::PlayStart, Cue::PlayPause, Cue::PlayResume, Cue::PlayStop})
        Check(Info(cue).preDuck, "play.* は preDuck");
}

void TestJitter()
{
    const Config c = Cfg(Mode::Detailed);
    // 決定論: 同じ列なら同じ値
    State a, b;
    float pa[20], ga[20];
    bool varied = false;
    for (int i = 0; i < 20; ++i)
    {
        const double t = i * 100.0;
        const Decision x = At(a, c, Cue::Ratchet, t, 5.0);
        const Decision y = At(b, c, Cue::Ratchet, t, 5.0);
        Check(x.play && y.play, "ratchet が鳴る");
        Check(x.pitchCents == y.pitchCents && x.gainDb == y.gainDb, "揺らぎは決定論");
        Check(std::fabs(x.pitchCents) <= gen::kJitterCents + 1e-3f, "音程は ±40 cents");
        Check(std::fabs(x.gainDb - Info(Cue::Ratchet).gainDb) <= gen::kJitterDb + 1e-3f, "音量は ±0.5dB");
        pa[i] = x.pitchCents; ga[i] = x.gainDb;
        if (i > 0 && (pa[i] != pa[0] || ga[i] != ga[0])) varied = true;
    }
    Check(varied, "連番で値が変わる");
    // 音程のある音は揺らさない
    State s2;
    const Decision d = At(s2, c, Cue::SaveOk, 0.0);
    Check(d.pitchCents == 0.0f && Near(d.gainDb, Info(Cue::SaveOk).gainDb), "音程のある音は揺らさない");
    // 揺らぎがあるのは表の jitter だけ
    for (int i = 0; i < kCueCount; ++i)
    {
        if (kInfo[i].jitter) continue;
        State s;
        Check(At(s, c, static_cast<Cue>(i), 0.0).pitchCents == 0.0f, "jitter 無しの音は pitch 0");
    }
    // 乱数の偏り（平均がほぼ 0）
    double sum = 0.0;
    for (dx12e::u64 q = 1; q <= 4000; ++q) sum += SignedUnit(Cue::Ratchet, q, 0);
    Check(std::fabs(sum / 4000.0) < 0.05, "乱数は偏らない");
}

void TestReduceMotion()
{
    State st;
    Config c = Cfg(Mode::Detailed);
    c.reduceMotion = true;
    Check(At(st, c, Cue::PaletteOpen, 0.0).rm, "palette.open は Reduce Motion の版");
    Check(!At(st, c, Cue::ClickConfirm, 100.0).rm, "動きの無い音は同じ版");
    c.reduceMotion = false;
    Check(!At(st, c, Cue::PlayStart, 200.0).rm, "通常は _rm を使わない");
    int rmCount = 0;
    for (int i = 0; i < kCueCount; ++i) rmCount += kInfo[i].hasRm ? 1 : 0;
    Check(rmCount == 3, "_rm があるのは palette.open / play.start / play.stop の 3 つ");
}

// ---- Director とモック ----
struct MockBackend : IBackend
{
    bool ready = true;
    int submits = 0;
    int lastSlot = -1;
    bool Ready() const override { return ready; }
    void Submit(const SubmitCmd& c) override { ++submits; lastSlot = c.slot; }
};

void TestDirector()
{
    double now = 0.0;
    MockBackend be;
    Director dir([&now] { return now; }, &be);
    dir.Cfg().mode = Mode::Detailed;
    for (int i = 0; i < kCueCount; ++i) dir.SetClipMs(static_cast<Cue>(i), kClip);

    // 通常: 鳴らすと決めたら Submit する
    Decision d = dir.Play(Cue::ClickConfirm);
    Check(d.play && be.submits == 1 && dir.GetStats().submits == 1, "通常は Submit する");
    // 捨てたら Submit しない
    now += 5.0;
    d = dir.Play(Cue::ClickConfirm);
    Check(!d.play && be.submits == 1, "捨てたら Submit しない");
    // dryRun は状態もログも変えない
    const dx12e::u64 before = dir.LastSeq();
    now += 100.0;
    const Decision p = dir.Preview(Cue::ClickConfirm);
    Check(p.play && dir.LastSeq() == before && be.submits == 1, "Preview は状態を変えない");
    d = dir.Play(Cue::ClickConfirm);
    Check(d.play && d.slot == p.slot && d.gainDb == p.gainDb, "Preview と本番が一致");

    // headless: 判定は残るが Submit は 0
    MockBackend be2;
    double n2 = 0.0;
    Director h([&n2] { return n2; }, &be2);
    h.SetHeadless(true);
    h.Cfg().mode = Mode::Detailed;
    for (int i = 0; i < kCueCount; ++i) h.SetClipMs(static_cast<Cue>(i), kClip);
    for (int i = 0; i < 30; ++i) { h.Play(static_cast<Cue>(i % kCueCount)); n2 += 50.0; }
    Check(h.GetStats().played > 0 && h.GetStats().submits == 0 && be2.submits == 0, "headless は Submit が 0");
    std::vector<LogEntry> es;
    h.Since(0, es);
    Check(es.size() == 30 && !es[0].submitted, "headless でも判定のログは残る");
    // デバイスが無い（Ready=false）
    MockBackend be3; be3.ready = false;
    double n3 = 0.0;
    Director nd([&n3] { return n3; }, &be3);
    nd.SetClipMs(Cue::PlayStart, kClip);
    Check(nd.Play(Cue::PlayStart).play && be3.submits == 0, "デバイスが無ければ Submit しない");

    // リング: 512 件。古いものから落ちる。seq は単調増加
    double n4 = 0.0;
    Director r([&n4] { return n4; }, nullptr);
    r.Cfg().mode = Mode::Detailed;
    r.SetClipMs(Cue::ClickConfirm, 1.0);
    for (int i = 0; i < 700; ++i) { r.Play(Cue::ClickConfirm); n4 += 31.0; }
    es.clear();
    r.Since(0, es);
    Check(es.size() == static_cast<size_t>(kLogCapacity), "リングは 512 件");
    Check(es.front().seq == 700 - kLogCapacity + 1 && es.back().seq == 700, "古い順で、最新まで");
    es.clear();
    r.Since(695, es);
    Check(es.size() == 5 && es[0].seq == 696, "since 以降だけ返す");
    es.clear();
    r.Since(700, es);
    Check(es.empty(), "since が最新なら空");
}

void TestCpu()
{
    double now = 0.0;
    MockBackend be;
    Director dir([&now] { return now; }, &be);
    dir.Cfg().mode = Mode::Detailed;
    for (int i = 0; i < kCueCount; ++i) dir.SetClipMs(static_cast<Cue>(i), kClip);
    const int N = 10000;
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < N; ++i)
    {
        dir.Play(static_cast<Cue>(i % kCueCount));
        now += 7.0;   // モックの時計
    }
    const auto t1 = std::chrono::steady_clock::now();
    const double perMs = std::chrono::duration<double, std::milli>(t1 - t0).count() / N;
    std::printf("  Play 1 回 = %.5f ms（10000 回の平均）\n", perMs);
    Check(perMs <= 0.02, "Play の 1 回が 0.02ms 以下");
}

void TestAssets()
{
#ifdef SFX_TEST_ASSETS
    size_t total = 0;
    int loaded = 0;
    for (int i = 0; i < kCueCount; ++i)
    {
        for (int rm = 0; rm < 2; ++rm)
        {
            const char* rel = rm ? kInfo[i].rmFile : kInfo[i].file;
            if (rm && kInfo[i].rmFile[0] == '\0') continue;
            std::ifstream f(std::string(SFX_TEST_ASSETS) + "/" + rel, std::ios::binary);
            std::string bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            std::vector<dx12e::i16> pcm;
            dx12e::u32 rate = 0;
            const bool ok = ParseWavMono16(reinterpret_cast<const dx12e::u8*>(bytes.data()), bytes.size(), pcm, rate);
            Check(ok && rate == static_cast<dx12e::u32>(gen::kSampleRate) && !pcm.empty(), "素材は 48kHz / 16bit / モノラル");
            total += bytes.size();
            loaded += ok ? 1 : 0;
        }
    }
    Check(loaded == 27 + 3, "27 種 + _rm 3 本が読める");
    Check(total <= 600000, "素材の合計が 0.6MB 以下");
    // 壊れた入力は false（落ちない）
    std::vector<dx12e::i16> pcm; dx12e::u32 rate = 0;
    const dx12e::u8 junk[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    Check(!ParseWavMono16(junk, sizeof(junk), pcm, rate) && !ParseWavMono16(junk, 0, pcm, rate), "壊れた WAV は false");
#endif
}
} // namespace

int main()
{
    TestTable();
    TestModeGroupMatrix();
    TestGain();
    TestDedupe();
    TestRateLimits();
    TestMerge();
    TestVoiceLimit();
    TestGamePlaying();
    TestJitter();
    TestReduceMotion();
    TestDirector();
    TestCpu();
    TestAssets();
    std::printf("EditorSfxLogicTests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
