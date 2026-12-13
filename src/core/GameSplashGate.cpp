#include "core/GameSplashGate.h"

#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>

#include "core/GameKeyArtSplash.h"
#include "core/KeyArtSplashLogic.h"
#include "core/SplashCommon.h"
#include "core/SplashDiag.h"
#include "core/SplashScreen.h"

namespace dx12e::splash
{
namespace
{
enum class Mode { None, KeyArt, Fallback };

struct Gate
{
    std::mutex mu;
    std::condition_variable cv;
    std::atomic<Mode> mode{ Mode::None };
    GameSplashConfig cfg;

    // 進捗（キーアートの窓が専用スレッドから progressProvider で読む）
    ProgressTracker tracker;
    std::chrono::steady_clock::time_point t0;

    // 題名 + メーター（Fallback）。時刻の判定を専用スレッドで行い、時間が来たら ShowGameStartup を呼ぶ
    keyart::ShowGate gate;
    std::thread th;
    bool stop = false;
    bool shownReal = false;     // ShowGameStartup が戻った（以後の進捗は SplashScreen へ流す）
    int lastStage = -1;
    std::function<void()> finishCb;
    bool finishDue = false;
    bool passthrough = false;   // GameGatePump から SplashScreen::Finish を呼んでいる最中（転送しない）
};

Gate& G()
{
    static Gate* g = new Gate();   // 意図的にリーク（プロセス終了時のスレッド競合を避ける）
    return *g;
}

double ProcessAgeMs()
{
    FILETIME c, e, k, u;
    if (!GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u)) return 0.0;
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    auto v = [](FILETIME f) { return static_cast<double>((static_cast<unsigned long long>(f.dwHighDateTime) << 32) | f.dwLowDateTime); };
    const double d = (v(now) - v(c)) * 1e-4;
    return d < 0.0 ? 0.0 : d;
}

double SecSinceStart(Gate& g)
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - g.t0).count();
}

void Diag(const char* fmt, double a = 0.0)
{
    char buf[200];
    std::snprintf(buf, sizeof(buf), fmt, a);
    SplashDiag(buf);
}

void FallbackThread()
{
    Gate& g = G();
    std::unique_lock<std::mutex> lk(g.mu);
    for (;;)
    {
        if (g.stop) return;
        const double now = ProcessAgeMs();
        const keyart::ShowGate::Action act = g.gate.Tick(now);
        if (act == keyart::ShowGate::Action::Show)
        {
            lk.unlock();
            Diag("GameSplash: 題名 + メーターを出す @ %.0f ms（準備が showAfterMs までに終わらなかった）", now);
            ShowGameStartup(g.cfg);
            lk.lock();
            g.shownReal = true;
            const int st = g.lastStage;
            lk.unlock();
            if (st >= 0) SplashScreen::SetStage(static_cast<Stage>(st));   // 出す前に進んだ段階へ追いつく
            lk.lock();
            continue;
        }
        if (act == keyart::ShowGate::Action::FireCallback)
        {
            g.finishDue = true;   // メインスレッドの GameGatePump が SplashScreen::Finish へ渡す
            return;
        }
        const double wake = g.gate.NextWakeMs(ProcessAgeMs());
        if (wake < 0.0) g.cv.wait(lk);
        else g.cv.wait_for(lk, std::chrono::microseconds(static_cast<long long>(wake * 1000.0) + 1000));
    }
}

void StopFallbackThread(Gate& g)
{
    {
        std::lock_guard<std::mutex> lk(g.mu);
        g.stop = true;
    }
    g.cv.notify_all();
    if (g.th.joinable() && g.th.get_id() != std::this_thread::get_id()) g.th.join();
}

} // namespace

void StartGameSplash(const GameSplashConfig& cfg, std::vector<std::uint8_t> imageBytes)
{
    Gate& g = G();
    g.cfg = cfg;
    g.t0 = std::chrono::steady_clock::now();
    g.tracker.Configure(GameStartupPlan());
    g.stop = false;
    g.shownReal = false;
    g.lastStage = -1;
    g.finishCb = nullptr;
    g.finishDue = false;

    if (!imageBytes.empty())
    {
        int w = 0, h = 0;
        const char* why = "";
        if (keyart::ImageWithinLimits(imageBytes.data(), imageBytes.size(), w, h, &why))
        {
            keyart::KeyArtConfig kc;
            kc.title = Utf8ToWide(NormalizeGameTitle(cfg.title));
            kc.hasAccent = cfg.hasAccent;
            kc.accentRgb = cfg.accentRgb;
            kc.showAfterMs = cfg.showAfterMs;
            kc.minShowMs = cfg.minShowMs;
            kc.progressBar = cfg.progressBar;
            kc.noShow = GameSplashTestNoShow();
            kc.log = [](const std::string& m) { SplashDiag("GameSplash: " + m); };
            kc.progressProvider = []() -> float {
                Gate& gg = G();
                std::lock_guard<std::mutex> lk(gg.mu);
                return static_cast<float>(gg.tracker.Value(SecSinceStart(gg)));
            };
            if (keyart::Start(kc, std::move(imageBytes)))
            {
                g.mode.store(Mode::KeyArt);
                char buf[160];
                std::snprintf(buf, sizeof(buf), "GameSplash: キーアートモード（画像 %d x %d px / showAfterMs=%d / minShowMs=%d）", w, h, cfg.showAfterMs, cfg.minShowMs);
                SplashDiag(buf);
                return;
            }
            SplashDiag("GameSplash: キーアートを起動できない。題名 + メーターにする");
        }
        else
        {
            SplashDiag(std::string("GameSplash: 画像を使えない（") + why + "）。題名 + メーターにする");
        }
    }

    g.gate = keyart::ShowGate();
    g.gate.Configure(cfg.showAfterMs, cfg.minShowMs);
    g.mode.store(Mode::Fallback);
    {
        char buf[160];
        std::snprintf(buf, sizeof(buf), "GameSplash: 題名 + メーターモード（showAfterMs=%d / minShowMs=%d）", cfg.showAfterMs, cfg.minShowMs);
        SplashDiag(buf);
    }
    try
    {
        g.th = std::thread(FallbackThread);
    }
    catch (...)
    {
        g.mode.store(Mode::None);
        ShowGameStartup(cfg);   // スレッドを作れない: 従来どおり即出す
    }
}

bool GameGateActive() { return G().mode.load() != Mode::None; }

bool GameGateSetStage(Stage stage)
{
    Gate& g = G();
    const Mode m = g.mode.load();
    if (m == Mode::None) return false;
    std::lock_guard<std::mutex> lk(g.mu);
    g.tracker.Begin(stage, SecSinceStart(g));
    if (m == Mode::KeyArt) return true;
    g.lastStage = std::max(g.lastStage, static_cast<int>(stage));
    return !g.shownReal;
}

bool GameGateSetStageProgress(float fraction)
{
    Gate& g = G();
    const Mode m = g.mode.load();
    if (m == Mode::None) return false;
    std::lock_guard<std::mutex> lk(g.mu);
    g.tracker.SetSub(static_cast<double>(fraction));
    return m == Mode::KeyArt || !g.shownReal;
}

bool GameGateSetProgress(float fraction)
{
    Gate& g = G();
    const Mode m = g.mode.load();
    if (m == Mode::None) return false;
    std::lock_guard<std::mutex> lk(g.mu);
    g.tracker.SetAbsolute(static_cast<double>(fraction));
    return m == Mode::KeyArt || !g.shownReal;
}

bool GameGateFinish(std::function<void()>& showMainWindow)
{
    Gate& g = G();
    const Mode m = g.mode.load();
    if (m == Mode::None) return false;
    if (m == Mode::KeyArt)
    {
        keyart::Finish(std::move(showMainWindow));
        return true;
    }
    bool callNow = false;
    {
        std::lock_guard<std::mutex> lk(g.mu);
        if (g.passthrough) return false;
        if (g.gate.FinishRequested()) return true;   // 二重呼び出しは無視
        if (g.gate.OnFinish(ProcessAgeMs()))
        {
            callNow = true;           // 速い起動: 出さずにゲームの窓へ
            g.stop = true;
        }
        else
        {
            g.finishCb = std::move(showMainWindow);
        }
    }
    g.cv.notify_all();
    if (callNow)
    {
        SplashDiag("GameSplash: 出さずにゲームの窓へ（準備が showAfterMs より早く終わった）");
        if (showMainWindow) showMainWindow();
    }
    return true;
}

void GameGatePump()
{
    Gate& g = G();
    const Mode m = g.mode.load();
    if (m == Mode::None) return;
    if (m == Mode::KeyArt)
    {
        keyart::PumpMainThread();
        return;
    }
    std::function<void()> cb;
    {
        std::lock_guard<std::mutex> lk(g.mu);
        if (!g.finishDue) return;
        g.finishDue = false;
        cb = std::move(g.finishCb);
        g.finishCb = nullptr;
        g.passthrough = true;
    }
    Diag("GameSplash: 最低表示を満たした。ゲームの窓へ引き継ぐ @ %.0f ms", ProcessAgeMs());
    SplashScreen::Finish(std::move(cb));   // 従来の起動画面の退場へ（メイン窓の表示は SplashScreen の演出が PumpMainThread で呼ぶ）
    {
        std::lock_guard<std::mutex> lk(g.mu);
        g.passthrough = false;
    }
}

void GameGateShutdown()
{
    Gate& g = G();
    const Mode m = g.mode.exchange(Mode::None);
    if (m == Mode::KeyArt) keyart::Shutdown();
    else if (m == Mode::Fallback) StopFallbackThread(g);
}

double GameGateKeyArtShownMs()
{
    return G().mode.load() == Mode::KeyArt ? keyart::FirstShownProcessMs() : -1.0;
}

} // namespace dx12e::splash
