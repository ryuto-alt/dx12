// UI 効果音の本体（W2-BD-B6）。判定は EditorSfxLogic.h（純ロジック）、鳴らすのは AudioSystem の editor バス。
// 数値は EditorSfxCues.gen.h（cues.json から生成）から読む。ここには書かない。
#include "editor/EditorSfx.h"
#include "editor/EditorSfxControl.h"

#include "audio/AudioSystem.h"
#include "core/Logger.h"
#include "core/PathResolver.h"
#include "editor/EditorPrefs.h"
#include "editor/UiMotion.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>

namespace dx12e::ui::sfx
{
namespace
{
namespace fs = std::filesystem;

double NowMs()
{
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

struct Pcm
{
    std::vector<i16> frames;   // 空 = 読めなかった（無音）
};

// 素材のキャッシュ。デバイスとは独立（作り直しても読み直さない）。AudioSystem は Submit 後もこの配列を参照するので、
// 一度読んだら Shutdown まで動かさない（vector の要素は resize しない）。
struct Bank
{
    Pcm pcm[logic::kCueCount];
    Pcm rm[logic::kCueCount];
    int loaded = 0;
};

class AudioBackend final : public logic::IBackend
{
public:
    AudioBackend(AudioSystem* a, Bank* b) : m_audio(a), m_bank(b) {}
    bool Ready() const override { return m_audio && m_audio->GetEditorBusInfo().deviceReady; }
    void Submit(const logic::SubmitCmd& c) override
    {
        const int i = static_cast<int>(c.cue);
        const Pcm& p = (c.rm && !m_bank->rm[i].frames.empty()) ? m_bank->rm[i] : m_bank->pcm[i];
        if (p.frames.empty()) return;
        const u32 delayFrames = static_cast<u32>(c.delayMs) * AudioSystem::kEditorSampleRate / 1000u;
        m_audio->SubmitEditorSfx(static_cast<u32>(c.slot), p.frames.data(), static_cast<u32>(p.frames.size()), delayFrames,
                                 logic::DbToLinear(c.gainDb), logic::PitchRatio(c.pitchCents));
    }
private:
    AudioSystem* m_audio;
    Bank* m_bank;
};

struct Impl
{
    Bank bank;
    logic::Director dir{NowMs};
    AudioBackend* backend = nullptr;
    AudioSystem*  audio = nullptr;
    bool inited = false;
};

Impl& G()
{
    static Impl g;
    return g;
}

bool ReadFileBytes(const fs::path& p, std::vector<u8>& out)
{
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return !out.empty();
}

// 素材 1 本を読む。読めない / 形式が違う音は無音にして、[sfx] のタグで 1 回だけ警告する（キューごとに 1 回）。
bool LoadOne(const std::vector<fs::path>& roots, const char* rel, Pcm& out)
{
    for (const auto& r : roots)
    {
        std::vector<u8> bytes;
        if (!ReadFileBytes(r / rel, bytes)) continue;
        std::vector<i16> frames;
        u32 rate = 0;
        if (logic::ParseWavMono16(bytes.data(), bytes.size(), frames, rate) && rate == static_cast<u32>(gen::kSampleRate))
        {
            out.frames = std::move(frames);
            return true;
        }
        Logger::Warn("[sfx] {} は 48kHz / 16bit / モノラルの WAV ではありません。この音は鳴らしません", rel);
        return false;
    }
    Logger::Warn("[sfx] {} を読めませんでした。この音は鳴らしません", rel);
    return false;
}
} // namespace

void Init(AudioSystem* audio, bool headless)
{
    Impl& g = G();
    if (g.inited) return;
    g.audio = audio;
    // 置き場: 配布 = exe 隣の assets/editor/sounds/、開発 = リポジトリの assets/editor/sounds/。
    std::vector<fs::path> roots;
    roots.push_back(fs::path(PathResolver::AssetsDir()) / "editor" / "sounds");
    roots.push_back(fs::path(PathResolver::BaseDir()) / "assets" / "editor" / "sounds");
    for (int i = 0; i < logic::kCueCount; ++i)
    {
        const logic::CueInfo& ci = logic::kInfo[i];
        if (LoadOne(roots, ci.file, g.bank.pcm[i]))
        {
            ++g.bank.loaded;
            g.dir.SetClipMs(static_cast<Cue>(i), 1000.0 * static_cast<double>(g.bank.pcm[i].frames.size()) / gen::kSampleRate, false);
        }
        if (ci.hasRm && ci.rmFile[0] != '\0' && LoadOne(roots, ci.rmFile, g.bank.rm[i]))
        {
            ++g.bank.loaded;
            g.dir.SetClipMs(static_cast<Cue>(i), 1000.0 * static_cast<double>(g.bank.rm[i].frames.size()) / gen::kSampleRate, true);
        }
    }
    g.dir.SetHeadless(headless);
    if (!headless && audio)
    {
        audio->EnableEditorBus(static_cast<u32>(gen::kMaxVoices));
        g.backend = new AudioBackend(audio, &g.bank);
        g.dir.SetBackend(g.backend);
    }
    g.dir.Cfg().mode = static_cast<Mode>(prefs::GetSfxMode());
    g.dir.Cfg().avDelayMs = prefs::GetSfxAvSyncDelayMs();
    g.inited = true;
    Logger::Info("[sfx] UI 効果音: mode={} avSyncDelayMs={} 素材 {} 本{}", logic::ModeName(g.dir.Cfg().mode),
                 g.dir.Cfg().avDelayMs, g.bank.loaded, headless ? "（headless: 判定の記録だけ）" : "");
}

void Shutdown()
{
    Impl& g = G();
    g.dir.SetBackend(nullptr);
    delete g.backend;
    g.backend = nullptr;
    g.audio = nullptr;
    g.inited = false;
}

bool Initialized() { return G().inited; }
void SetGamePlaying(bool playing) { G().dir.Cfg().gamePlaying = playing; }
bool GamePlaying() { return G().dir.Cfg().gamePlaying; }
Mode GetMode() { return G().dir.Cfg().mode; }
void SetMode(Mode m)
{
    G().dir.Cfg().mode = m;
    prefs::SetSfxMode(static_cast<int>(m));
}
int GetAvSyncDelayMs() { return G().dir.Cfg().avDelayMs; }
void SetAvSyncDelayMs(int ms)
{
    ms = ms < 0 ? 0 : (ms > logic::kMaxAvDelayMs ? logic::kMaxAvDelayMs : ms);
    G().dir.Cfg().avDelayMs = ms;
    prefs::SetSfxAvSyncDelayMs(ms);
}

logic::Decision Preview(Cue cue)
{
    Impl& g = G();
    g.dir.Cfg().reduceMotion = ui::anim::ReduceMotion();
    return g.dir.Preview(cue);
}

logic::Decision PlayDecided(Cue cue)
{
    Impl& g = G();
    g.dir.Cfg().reduceMotion = ui::anim::ReduceMotion();
    const logic::Decision d = g.dir.Play(cue);
    Logger::Debug("[sfx] cue={} decision={} reason={} gainDb={:.1f} delayMs={} pitchCents={:.1f} slot={}", logic::Info(cue).id,
                  d.play ? "play" : "drop", d.reason, d.gainDb, d.delayMs, d.pitchCents, d.slot);
    return d;
}

void Play(Cue cue)
{
    if (cue >= Cue::Count) return;
    PlayDecided(cue);
}

void LogSince(u64 seq, std::vector<logic::LogEntry>& out) { G().dir.Since(seq, out); }
logic::Stats GetStats() { return G().dir.GetStats(); }
bool IsHeadless() { return G().dir.Headless(); }
int PcmLoadedCount() { return G().bank.loaded; }
} // namespace dx12e::ui::sfx
