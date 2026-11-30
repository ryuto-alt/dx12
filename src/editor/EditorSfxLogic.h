#pragma once
// ============================================================================================================
// UI 効果音の判定の純ロジック（W2-BD-B6。GG motion/sfx_spec.md v4 §2 / §4 / §6）。
// ----------------------------------------------------------------------------------------------------------
// XAudio2 も Application も要らない（tests/editor_sfx_logic_test.cpp が単体で回す）。時計は注入する。
//   Decide()   … 1 件の要求を「鳴らす / 捨てる」へ決める純関数（状態は State に持つ）。
//   Director   … Decide + 判定のリング（512 件）+ 統計 + バックエンドへの Submit。headless / --background では Submit しない。
// 数値（群・gainDb・回数の上限・まとめる時間・preDuck・揺らぎ）は EditorSfxCues.gen.h（cues.json から生成）が正で、ここには書かない。
// 呼び出しはメインスレッドだけ（ロックは持たない）。
// ============================================================================================================
#include "core/Types.h"
#include "editor/EditorSfx.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace dx12e::ui::sfx::logic
{
inline constexpr int kCueCount     = static_cast<int>(Cue::Count);
inline constexpr int kLogCapacity  = 512;     // 判定のリング
inline constexpr int kMaxAvDelayMs = 60;      // sfxAvSyncDelayMs の範囲（0〜60）
inline constexpr int kDefaultAvDelayMs = 25;
inline constexpr int kRateRing     = 32;      // 1 秒あたりの回数の上限（最大 30）を数える履歴の長さ
inline constexpr double kTailMs    = 2.0;     // 鳴り終わりの見積りに足す余裕
static_assert(kCueCount == gen::kCueCount, "gen.h の cue 数と Cue::Count が食い違っている");

// ---- 表（EditorSfxCues.gen.h の UNO_EDITOR_SFX_CUE_TABLE から作る。値は書かない）----
struct CueInfo
{
    const char* name;      // 列挙子名（"PlayStart"）
    const char* id;        // "play.start"
    char  group;           // 'A' / 'B' / 'C'
    float gainDb;
    float lufsM;
    bool  preDuck;         // ゲーム再生中の減衰より前の音量で鳴らす
    int   maxPerSec;       // 0 = 上限なし
    int   mergeMs;         // 0 = まとめない
    bool  jitter;
    bool  hasRm;
    float rmGainDb;
    const char* file;      // assets/editor/sounds/ 相対
    const char* rmFile;    // "" = 無し
};
inline constexpr CueInfo kInfo[] = {
#define UNO_SFX_CUE_ROW(en, id, grp, gdb, lufs, pre, maxps, mrg, jit, hasrm, rmgdb, file, rmfile) \
    { #en, id, grp, gdb, lufs, (pre) != 0, maxps, mrg, (jit) != 0, (hasrm) != 0, rmgdb, file, rmfile },
    UNO_EDITOR_SFX_CUE_TABLE(UNO_SFX_CUE_ROW)
#undef UNO_SFX_CUE_ROW
};
static_assert(sizeof(kInfo) / sizeof(kInfo[0]) == static_cast<size_t>(kCueCount), "cue の表の行数が合わない");

inline const CueInfo& Info(Cue c) { return kInfo[static_cast<int>(c)]; }

inline int GroupRank(char g) { return g == 'A' ? 2 : (g == 'B' ? 1 : 0); }   // 大きいほど捨てない

inline const char* ModeName(Mode m)
{
    switch (m)
    {
    case Mode::Off:      return "off";
    case Mode::Subtle:   return "subtle";
    case Mode::Standard: return "standard";
    case Mode::Detailed: return "detailed";
    }
    return "subtle";
}
inline bool ParseMode(const char* s, Mode& out)
{
    if (!s) return false;
    for (int i = 0; i < 4; ++i)
        if (std::strcmp(s, ModeName(static_cast<Mode>(i))) == 0) { out = static_cast<Mode>(i); return true; }
    return false;
}
// "play.start" か "PlayStart" のどちらでも引ける。
inline bool ParseCue(const char* s, Cue& out)
{
    if (!s) return false;
    for (int i = 0; i < kCueCount; ++i)
        if (std::strcmp(s, kInfo[i].id) == 0 || std::strcmp(s, kInfo[i].name) == 0) { out = static_cast<Cue>(i); return true; }
    return false;
}
// そのモードで鳴らす群か（切 = 無し / 控えめ = A / 標準 = A+B / 詳細 = A+B+C）。
inline bool ModeAllowsGroup(Mode m, char g)
{
    switch (m)
    {
    case Mode::Off:      return false;
    case Mode::Subtle:   return g == 'A';
    case Mode::Standard: return g == 'A' || g == 'B';
    case Mode::Detailed: return true;
    }
    return false;
}

// ---- 決定論の揺らぎ（Cue と連番のハッシュ。splitmix64）----
inline u64 Mix64(u64 x)
{
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}
// 返り値は [-1, 1]。which が違えば別の乱数（0 = 音程、1 = 音量）。
inline float SignedUnit(Cue c, u64 seq, int which)
{
    const u64 h = Mix64((static_cast<u64>(static_cast<u8>(c)) << 56) ^ (seq * 2u + static_cast<u64>(which)));
    return static_cast<float>(static_cast<double>(h >> 11) * (1.0 / 9007199254740992.0)) * 2.0f - 1.0f;
}
inline float PitchRatio(float cents) { return std::exp2(cents / 1200.0f); }
inline float DbToLinear(float db) { return std::pow(10.0f, db / 20.0f); }

// ---- 状態と判定 ----
struct Config
{
    Mode mode          = Mode::Subtle;      // 既定は控えめ（O5）
    bool gamePlaying   = false;             // エディタで Play 中（editor バスを減衰・B/C は鳴らさない）
    bool reduceMotion  = false;             // スイープ層を外した版（_rm）を使う
    int  avDelayMs     = kDefaultAvDelayMs; // 0〜60
};

struct Slot
{
    bool   used = false;
    Cue    cue  = Cue::HoverTick;
    char   group = 'C';
    double endMs = 0.0;      // 鳴り終わる見積り（遅延 + 長さ ÷ ピッチ）
    u64    order = 0;        // 鳴らし始めた順（同じ群の中で古い方を先に捨てる）
};

struct State
{
    Slot   slots[gen::kMaxVoices];
    double lastMs[kCueCount];                // 最後に「鳴らす」と決めた時刻
    bool   hasLast[kCueCount];
    double ring[kCueCount][kRateRing];       // 鳴らすと決めた時刻の履歴（1 秒あたりの回数）
    u8     ringHead[kCueCount];
    u8     ringCount[kCueCount];
    u64    seq   = 0;                        // 鳴らすと決めた通し番号（揺らぎの乱数に使う）
    u64    order = 0;
    State() { Reset(); }
    void Reset()
    {
        for (auto& s : slots) s = Slot{};
        for (int i = 0; i < kCueCount; ++i)
        {
            lastMs[i] = 0.0; hasLast[i] = false; ringHead[i] = 0; ringCount[i] = 0;
            for (double& t : ring[i]) t = 0.0;
        }
        seq = 0; order = 0;
    }
};

struct Decision
{
    bool        play       = false;
    float       gainDb     = 0.0f;   // 素材（ピーク -1 dBFS）に掛ける dB（群・モード・減衰・揺らぎ込み）
    int         delayMs    = 0;      // sfxAvSyncDelayMs
    float       pitchCents = 0.0f;
    const char* reason     = "ok";   // ok / mode / playing / dedupe / merged / rate / voices / nopcm
    int         slot       = -1;     // 使う同時発音の枠（0..kMaxVoices-1）
    int         stolenSlot = -1;     // 奪った枠（-1 = 空きを使った）
    bool        rm         = false;  // Reduce Motion の版を使う
};

// clipMs = その素材の長さ（PCM を読めなかった音は 0 → 鳴らさない）。副作用は State だけ（play=true のときに更新）。
inline Decision Decide(State& st, const Config& cfg, Cue cue, double nowMs, double clipMs)
{
    Decision d;
    const CueInfo& ci = Info(cue);
    const int ic = static_cast<int>(cue);
    const char grp = ci.group;
    if (clipMs <= 0.0) { d.reason = "nopcm"; return d; }
    if (!ModeAllowsGroup(cfg.mode, grp)) { d.reason = "mode"; return d; }
    // ゲームの再生中は B / C を鳴らさない（A は -42 LUFS-M のまま鳴る。B / C は下限 -44 を割る）。
    if (cfg.gamePlaying && grp != 'A') { d.reason = "playing"; return d; }
    // 重なり: 同じ ID が 30ms 以内なら捨てる。
    if (st.hasLast[ic] && nowMs - st.lastMs[ic] < static_cast<double>(gen::kDedupeMs)) { d.reason = "dedupe"; return d; }
    // まとめる（エラーは 5 秒以内を 1 回に）。
    if (ci.mergeMs > 0 && st.hasLast[ic] && nowMs - st.lastMs[ic] < static_cast<double>(ci.mergeMs)) { d.reason = "merged"; return d; }
    // 1 秒あたりの回数の上限。
    if (ci.maxPerSec > 0)
    {
        int n = 0;
        for (int i = 0; i < st.ringCount[ic]; ++i)
            if (nowMs - st.ring[ic][i] < 1000.0) ++n;
        if (n >= ci.maxPerSec) { d.reason = "rate"; return d; }
    }
    // 同時発音: 空き（鳴り終わった枠を含む）→ なければ C → B → A の順に奪う。A は捨てない（A の要求は同じ A の一番古いものを奪う）。
    for (auto& s : st.slots)
        if (s.used && s.endMs <= nowMs) s.used = false;
    int slot = -1, stolen = -1;
    for (int i = 0; i < gen::kMaxVoices; ++i)
        if (!st.slots[i].used) { slot = i; break; }
    if (slot < 0)
    {
        int victim = -1;
        for (int i = 0; i < gen::kMaxVoices; ++i)
        {
            const Slot& s = st.slots[i];
            if (victim < 0) { victim = i; continue; }
            const Slot& v = st.slots[victim];
            const int rs = GroupRank(s.group), rv = GroupRank(v.group);
            if (rs < rv || (rs == rv && s.order < v.order)) victim = i;
        }
        const int rv = GroupRank(st.slots[victim].group);
        const int rn = GroupRank(grp);
        if (rv < rn || (rv == rn && grp == 'A')) { slot = victim; stolen = victim; }
        else { d.reason = "voices"; return d; }
    }

    // ---- 鳴らす ----
    ++st.seq;
    float cents = 0.0f, jdb = 0.0f;
    if (ci.jitter)
    {
        cents = SignedUnit(cue, st.seq, 0) * gen::kJitterCents;
        jdb   = SignedUnit(cue, st.seq, 1) * gen::kJitterDb;
    }
    d.rm = cfg.reduceMotion && ci.hasRm;
    float gain = d.rm ? ci.rmGainDb : ci.gainDb;
    if (cfg.mode == Mode::Subtle && grp == 'A') gain += gen::kQuietDb;
    if (cfg.gamePlaying && !ci.preDuck) gain += gen::kPlayDuckDb;
    d.gainDb     = gain + jdb;
    d.pitchCents = cents;
    d.delayMs    = cfg.avDelayMs < 0 ? 0 : (cfg.avDelayMs > kMaxAvDelayMs ? kMaxAvDelayMs : cfg.avDelayMs);
    d.slot       = slot;
    d.stolenSlot = stolen;
    d.play       = true;
    d.reason     = "ok";

    Slot& s = st.slots[slot];
    s.used  = true;
    s.cue   = cue;
    s.group = grp;
    s.order = ++st.order;
    s.endMs = nowMs + static_cast<double>(d.delayMs) + clipMs / static_cast<double>(PitchRatio(cents)) + kTailMs;
    st.lastMs[ic] = nowMs;
    st.hasLast[ic] = true;
    if (ci.maxPerSec > 0)
    {
        st.ring[ic][st.ringHead[ic]] = nowMs;
        st.ringHead[ic] = static_cast<u8>((st.ringHead[ic] + 1) % kRateRing);
        if (st.ringCount[ic] < kRateRing) ++st.ringCount[ic];
    }
    return d;
}

// ---- バックエンド（本番は AudioSystem の editor バス。テストは数えるだけのモック）----
struct SubmitCmd
{
    int   slot       = 0;
    Cue   cue        = Cue::HoverTick;
    bool  rm         = false;
    int   delayMs    = 0;
    float gainDb     = 0.0f;
    float pitchCents = 0.0f;
};
class IBackend
{
public:
    virtual ~IBackend() = default;
    virtual bool Ready() const = 0;                 // デバイスが開いていて editor バスがある
    virtual void Submit(const SubmitCmd&) = 0;      // 同じ枠が鳴っていれば止めて差し替える
};

struct LogEntry
{
    u64         seq = 0;
    double      tMs = 0.0;
    Cue         cue = Cue::HoverTick;
    Mode        mode = Mode::Subtle;
    bool        play = false;
    bool        submitted = false;
    const char* reason = "ok";
    float       gainDb = 0.0f;
    int         delayMs = 0;
    float       pitchCents = 0.0f;
    int         slot = -1;
    bool        rm = false;
    bool        gamePlaying = false;
};

struct Stats
{
    u64 requested = 0;
    u64 played    = 0;     // 鳴らすと決めた
    u64 dropped   = 0;
    u64 submits   = 0;     // バックエンドへ渡した回数（headless は常に 0）
};

class Director
{
public:
    using Clock = std::function<double()>;   // ミリ秒
    explicit Director(Clock clock, IBackend* backend = nullptr) : m_clock(std::move(clock)), m_backend(backend) { m_log.resize(kLogCapacity); }

    Config&       Cfg()       { return m_cfg; }
    const Config& Cfg() const { return m_cfg; }
    void SetBackend(IBackend* b) { m_backend = b; }
    void SetHeadless(bool on) { m_headless = on; }
    bool Headless() const { return m_headless; }
    void SetClipMs(Cue c, double ms, bool rm = false) { (rm ? m_clipRmMs : m_clipMs)[static_cast<int>(c)] = ms; }
    double ClipMs(Cue c, bool rm) const { return (rm ? m_clipRmMs : m_clipMs)[static_cast<int>(c)]; }
    const Stats& GetStats() const { return m_stats; }
    u64 LastSeq() const { return m_stats.requested; }
    State& Mut() { return m_state; }

    // 1 件。判定の結果はリングに残る。--background / --headless ではバックエンドを呼ばない。
    Decision Play(Cue cue)
    {
        const double now = m_clock();
        const Decision d = Decide(m_state, m_cfg, cue, now, ClipFor(cue));
        ++m_stats.requested;
        bool submitted = false;
        if (d.play)
        {
            ++m_stats.played;
            if (!m_headless && m_backend && m_backend->Ready())
            {
                m_backend->Submit({d.slot, cue, d.rm, d.delayMs, d.gainDb, d.pitchCents});
                ++m_stats.submits;
                submitted = true;
            }
        }
        else ++m_stats.dropped;
        LogEntry& e = m_log[static_cast<size_t>((m_stats.requested - 1) % kLogCapacity)];
        e = LogEntry{m_stats.requested, now, cue, m_cfg.mode, d.play, submitted, d.reason, d.gainDb, d.delayMs, d.pitchCents, d.slot, d.rm, m_cfg.gamePlaying};
        return d;
    }
    // 状態を変えずに「今なら」を返す（MCP の dryRun）。
    Decision Preview(Cue cue) const
    {
        State copy = m_state;
        return Decide(copy, m_cfg, cue, m_clock(), ClipFor(cue));
    }
    // seq より新しい判定（古い順）。リングの外へ落ちたものは返らない。
    void Since(u64 seq, std::vector<LogEntry>& out) const
    {
        const u64 last = m_stats.requested;
        u64 first = last > static_cast<u64>(kLogCapacity) ? last - kLogCapacity + 1 : 1;
        if (seq + 1 > first) first = seq + 1;
        for (u64 s = first; s <= last; ++s) out.push_back(m_log[static_cast<size_t>((s - 1) % kLogCapacity)]);
    }

private:
    double ClipFor(Cue cue) const
    {
        const int i = static_cast<int>(cue);
        const bool rm = m_cfg.reduceMotion && kInfo[i].hasRm;
        const double ms = (rm ? m_clipRmMs : m_clipMs)[i];
        return ms > 0.0 ? ms : m_clipMs[i];
    }
    Clock m_clock;
    IBackend* m_backend = nullptr;
    bool m_headless = false;
    Config m_cfg;
    State m_state;
    Stats m_stats;
    std::vector<LogEntry> m_log;
    double m_clipMs[kCueCount] = {};
    double m_clipRmMs[kCueCount] = {};
};

// ---- WAV（48kHz / 16bit / モノラル）を読む。PCM を i16 で返す。形式が違えば false ----
inline bool ParseWavMono16(const u8* data, size_t size, std::vector<i16>& out, u32& sampleRate)
{
    auto rd32 = [](const u8* p) { return static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8) | (static_cast<u32>(p[2]) << 16) | (static_cast<u32>(p[3]) << 24); };
    auto rd16 = [](const u8* p) { return static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8); };
    if (size < 12 || std::memcmp(data, "RIFF", 4) != 0 || std::memcmp(data + 8, "WAVE", 4) != 0) return false;
    size_t pos = 12;
    u32 tag = 0, ch = 0, bits = 0, rate = 0;
    const u8* pcm = nullptr;
    size_t pcmBytes = 0;
    while (pos + 8 <= size)
    {
        const u32 len = rd32(data + pos + 4);
        const size_t avail = size - (pos + 8);
        const size_t n = len < avail ? len : avail;
        const u8* body = data + pos + 8;
        if (std::memcmp(data + pos, "fmt ", 4) == 0 && n >= 16)
        {
            tag = rd16(body); ch = rd16(body + 2); rate = rd32(body + 4); bits = rd16(body + 14);
        }
        else if (std::memcmp(data + pos, "data", 4) == 0) { pcm = body; pcmBytes = n; break; }
        pos += 8 + static_cast<size_t>(len) + (len & 1u);
    }
    if (!pcm || tag != 1 || ch != 1 || bits != 16 || rate == 0 || pcmBytes < 2) return false;
    out.resize(pcmBytes / 2);
    std::memcpy(out.data(), pcm, out.size() * 2);
    sampleRate = rate;
    return true;
}
} // namespace dx12e::ui::sfx::logic
