#include "core/GameSplashGate.h"

#include <Windows.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <string>

#include "core/GameKeyArtSplash.h"
#include "core/KeyArtSplashLogic.h"
#include "core/SplashCommon.h"
#include "core/SplashDiag.h"

namespace dx12e::splash
{
namespace
{
struct Gate
{
    std::mutex mu;
    std::atomic<bool> active{ false };
    ProgressTracker tracker;                       // キーアートの専用スレッドが progressProvider で読む
    std::chrono::steady_clock::time_point t0;
};

Gate& G()
{
    static Gate* g = new Gate();   // 意図的にリーク（プロセス終了時のスレッド競合を避ける）
    return *g;
}

double SecSinceStart(Gate& g)
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - g.t0).count();
}

bool EnvFlag(const wchar_t* name)
{
    wchar_t v[8] = {};
    return GetEnvironmentVariableW(name, v, 8) > 0 && v[0] != L'0';
}
} // namespace

double GameSplashProcessAgeMs()
{
    FILETIME c, e, k, u;
    if (!GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u)) return 0.0;
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    auto v = [](FILETIME f) { return static_cast<double>((static_cast<unsigned long long>(f.dwHighDateTime) << 32) | f.dwLowDateTime); };
    const double d = (v(now) - v(c)) * 1e-4;
    return d < 0.0 ? 0.0 : d;
}

double GameSplashFirstFrameProcessMs()
{
    return G().active.load() ? keyart::FirstShownProcessMs() : -1.0;
}

bool GameSplashTestNoShow()
{
    static const bool v = EnvFlag(L"DX12E_SPLASH_NOSHOW");
    return v;
}

bool StartGameSplash(const GameSplashConfig& cfg, std::vector<std::uint8_t> imageBytes)
{
    Gate& g = G();
    if (imageBytes.empty())
    {
        SplashDiag("GameSplash: 画像なし。キーアートは使わない");
        return false;
    }
    int w = 0, h = 0;
    const char* why = "";
    if (!keyart::ImageWithinLimits(imageBytes.data(), imageBytes.size(), w, h, &why))
    {
        SplashDiag(std::string("GameSplash: 画像を使えない（") + why + "）。キーアートは使わない");
        return false;
    }
    g.t0 = std::chrono::steady_clock::now();
    g.tracker.Configure(GameStartupPlan());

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
    if (!keyart::Start(kc, std::move(imageBytes)))
    {
        SplashDiag("GameSplash: キーアートを起動できない");
        return false;
    }
    g.active.store(true);
    char buf[160];
    std::snprintf(buf, sizeof(buf), "GameSplash: キーアートモード（画像 %d x %d px / showAfterMs=%d / minShowMs=%d）", w, h, cfg.showAfterMs, cfg.minShowMs);
    SplashDiag(buf);
    return true;
}

bool GameGateActive() { return G().active.load(); }

bool GameGateSetStage(Stage stage)
{
    Gate& g = G();
    if (!g.active.load()) return false;
    std::lock_guard<std::mutex> lk(g.mu);
    g.tracker.Begin(stage, SecSinceStart(g));
    return true;
}

bool GameGateSetStageProgress(float fraction)
{
    Gate& g = G();
    if (!g.active.load()) return false;
    std::lock_guard<std::mutex> lk(g.mu);
    g.tracker.SetSub(static_cast<double>(fraction));
    return true;
}

bool GameGateSetProgress(float fraction)
{
    Gate& g = G();
    if (!g.active.load()) return false;
    std::lock_guard<std::mutex> lk(g.mu);
    g.tracker.SetAbsolute(static_cast<double>(fraction));
    return true;
}

bool GameGateFinish(std::function<void()>& showMainWindow)
{
    if (!G().active.load()) return false;
    keyart::Finish(std::move(showMainWindow));
    return true;
}

void GameGatePump()
{
    if (!G().active.load()) return;
    keyart::PumpMainThread();
}

void GameGateShutdown()
{
    if (!G().active.exchange(false)) return;
    keyart::Shutdown();
}

} // namespace dx12e::splash
