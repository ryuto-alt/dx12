#pragma once
// ===========================================================================
// シーン切替の計測（SCENE_LOAD_UNOPAK_DESIGN §4.4 / §11 / §12 段 0）。
//   要求（loadScene が積まれた時刻）→ 覆い切った（読み込み開始）→ 構築（FinishSceneLoad / DoRuntimeSceneLoad）→
//   最初の Present → 次のフレームの Present（IBL / PSO が済んだ「落ち着いた」時点）までを 1 本の Record にする。
//   段ごとの実時間と CPU 時間は既存の loadprof（LoadProfile.h）の Slot を窓の前後で差し引いて取る（別の表は作らない）。
//   SceneSerializer::Load の LoadTimings（read / parse / entities / model）は NoteSceneLoad で受け取る。
//   窓の中の WaitIdle は CommandQueue の監査（BeginWaitIdleAudit）で呼び出し元ごとに数える（hooks 経由）。
//
// 普段（Arm していない・窓が開いていない）の追加コストは atomic bool の読み取りだけ。描画結果は変えない。
// ヘッダオンリー（resource / scripting など下の層からも呼べる＝Core にリンクしなくてよい）。状態の機械は
// 時計を差し替えられるので tests/scene_switch_profile_test.cpp が純ロジックとして通す。
// 呼ぶのはメインスレッドだけ（NoteAsset / NoteCache だけは mutex で他スレッドからも可）。
// ===========================================================================
#include "core/LoadProfile.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace dx12e::sceneswitch
{

inline constexpr size_t kSlotCount = static_cast<size_t>(loadprof::Slot::Count);

struct SceneLoadBreakdown   // SceneSerializer::Load の LoadTimings の写し
{
    bool     valid = false;
    double   readMs = 0, parseMs = 0, inflateMs = 0, entitiesMs = 0, modelMs = 0, parentMs = 0;
    int      version = 1;
    size_t   entities = 0;
    size_t   partFiles = 0;
    double   partReadMs = 0, partParseMs = 0, partMergeMs = 0;
};

struct AssetLoad    // キャッシュに無くて実際に読んだアセット 1 件
{
    std::string kind;   // "model" | "texture"
    std::string path;
    double      ms = 0;
};

struct WaitIdleSiteRec   // CommandQueue::WaitIdleSite の写し（graphics に依存しないよう複製）
{
    std::string file, function;
    uint32_t    line = 0, count = 0;
    double      totalMs = 0, maxMs = 0;
};

struct Record
{
    std::string scene;          // assets 相対
    std::string mode;           // "runtime" | "editor"
    bool        firstVisit = true;   // このプロセスで初めて読んだシーン（cold の目安）
    uint32_t    index = 0;
    bool        aborted = false;     // タイムアウトなどで途中で閉じた
    std::string abortReason;
    // 時刻（NowMs の絶対値。-1 = 未到達）
    double tRequestMs = 0, tCoverMs = -1, tBuildBeginMs = -1, tBuildEndMs = -1, tFirstPresentMs = -1, tSettledMs = -1;
    SceneLoadBreakdown load;
    // loadprof の窓の前後の差（µs）
    std::array<int64_t, kSlotCount> wallUs{}, cpuUs{}, calls{};
    uint32_t modelHit = 0, modelMiss = 0, texHit = 0, texMiss = 0;
    std::vector<AssetLoad> assets;
    std::vector<double> frameIntervalMs;   // メインのフレーム先頭どうしの間隔
    std::vector<double> presentIntervalMs; // Present 呼び出しどうしの間隔
    std::vector<double> frameCpuMs;        // フレーム先頭 → Present 直前（メインが実際に働いた時間。Present の待ちを含まない）
    double processCpuMs = 0;   // 窓の間のプロセス全体の CPU（ワーカー込み）
    double mainCpuMs = 0;      // 窓の間のメインスレッドの CPU
    uint64_t iblBakes = 0;     // 窓の中で IBL の再ベイクが走った回数
    std::vector<WaitIdleSiteRec> waitIdleSites;
    uint32_t waitIdleCount = 0;

    double RequestToCoverMs()   const { return tCoverMs < 0 ? 0 : tCoverMs - tRequestMs; }
    double StagedMs()           const { return (tCoverMs < 0 || tBuildBeginMs < 0) ? 0 : tBuildBeginMs - tCoverMs; }
    double BuildMs()            const { return (tBuildBeginMs < 0 || tBuildEndMs < 0) ? 0 : tBuildEndMs - tBuildBeginMs; }
    double ToFirstPresentMs()   const { return tFirstPresentMs < 0 ? 0 : tFirstPresentMs - tRequestMs; }
    double TotalMs()            const { return tSettledMs < 0 ? 0 : tSettledMs - tRequestMs; }
};

// 差し込み口（テスト・Windows 実装）。未設定なら steady_clock / CPU 0。
struct Hooks
{
    double (*nowMs)()        = nullptr;
    double (*processCpuMs)() = nullptr;                 // プロセス全体の CPU(ms)
    void (*onBegin)()        = nullptr;                 // 窓の開始（WaitIdle の監査を始める）
    void (*onFinished)(Record&) = nullptr;              // 窓の終わり（監査の結果を Record へ入れる・ログ 1 行）
};

struct State
{
    std::mutex              mu;                    // assets / cache カウンタ用（他スレッドから足されうる）
    std::atomic<bool>       armed{false};          // 計測を受け付ける（OnFrameBegin が時刻を追う）
    std::atomic<bool>       recording{false};      // 窓が開いている
    Record                  cur;
    uint64_t                frameCounter = 0;
    uint64_t                buildEndFrame = 0;
    double                  frameBeginMs = -1, lastFrameBeginMs = -1, lastPresentMs = -1;
    std::array<int64_t, kSlotCount> baseWall{}, baseCpu{}, baseCalls{};
    double                  baseProcCpu = 0, baseMainCpu = 0;
    std::deque<Record>      finished;              // 新しいものが後ろ。最大 64 件
    std::set<std::string>   visited;
    uint32_t                seq = 0;
    int                     buildDepth = 0;
    Hooks                   hooks;
};
inline State& S() { static State s; return s; }

inline double NowMs()
{
    if (S().hooks.nowMs) return S().hooks.nowMs();
    using namespace std::chrono;
    static const auto epoch = steady_clock::now();
    return duration<double, std::milli>(steady_clock::now() - epoch).count();
}

inline bool Armed()     { return S().armed.load(std::memory_order_relaxed); }
inline bool Recording() { return S().recording.load(std::memory_order_relaxed); }
inline void Arm(bool on)
{
    S().armed.store(on, std::memory_order_relaxed);
}

// ---- 窓の開閉 ---------------------------------------------------------------------------------
// 要求を受けたとき。窓がすでに開いていれば false（最初の 1 本だけ測る）。requestMs < 0 は「今」。
inline bool BeginSwitch(const std::string& scene, const char* mode, double requestMs = -1.0)
{
    State& s = S();
    if (s.recording.load()) return false;
    {
        std::lock_guard<std::mutex> lk(s.mu);
        s.cur = Record{};
        s.cur.scene = scene;
        s.cur.mode = mode ? mode : "";
        s.cur.firstVisit = s.visited.count(scene) == 0;
        s.cur.index = ++s.seq;
        s.cur.tRequestMs = requestMs >= 0 ? requestMs : NowMs();
        s.buildDepth = 0;
        for (size_t i = 0; i < kSlotCount; ++i)
        {
            const auto sl = static_cast<loadprof::Slot>(i);
            s.baseWall[i] = loadprof::PeekWallUs(sl);
            s.baseCpu[i] = loadprof::PeekCpuUs(sl);
            s.baseCalls[i] = loadprof::PeekCalls(sl);
        }
        s.baseProcCpu = s.hooks.processCpuMs ? s.hooks.processCpuMs() : 0.0;
        s.baseMainCpu = loadprof::ThreadCpuMsNow();
    }
    if (s.hooks.onBegin) s.hooks.onBegin();
    loadprof::Tracking().store(true);
    s.recording.store(true);
    return true;
}

// 覆い切って読み込みが始まった（BeginSceneLoadJob / 構築の開始のうち早い方）
inline void MarkCover()
{
    State& s = S();
    if (!s.recording.load(std::memory_order_relaxed)) return;
    if (s.cur.tCoverMs < 0) s.cur.tCoverMs = NowMs();
}
// 構築（DoRuntimeSceneLoad / FinishSceneLoad）。入れ子（FinishSceneLoad → DoRuntimeSceneLoad）は外側だけ数える。
inline void BuildBegin()
{
    State& s = S();
    if (!s.recording.load(std::memory_order_relaxed)) return;
    if (s.buildDepth++ == 0)
    {
        const double t = NowMs();
        if (s.cur.tCoverMs < 0) s.cur.tCoverMs = t;
        s.cur.tBuildBeginMs = t;
    }
}
inline void BuildEnd()
{
    State& s = S();
    if (!s.recording.load(std::memory_order_relaxed)) return;
    if (s.buildDepth > 0 && --s.buildDepth == 0)
    {
        s.cur.tBuildEndMs = NowMs();
        s.buildEndFrame = s.frameCounter;
    }
}
struct ScopedBuild
{
    ScopedBuild() { BuildBegin(); }
    ~ScopedBuild() { BuildEnd(); }
    ScopedBuild(const ScopedBuild&) = delete;
    ScopedBuild& operator=(const ScopedBuild&) = delete;
};

inline void NoteSceneLoad(const SceneLoadBreakdown& b)
{
    State& s = S();
    if (!s.recording.load(std::memory_order_relaxed)) return;
    std::lock_guard<std::mutex> lk(s.mu);
    s.cur.load = b;
    s.cur.load.valid = true;
}
inline void NoteAsset(const char* kind, const std::string& path, double ms)
{
    State& s = S();
    if (!s.recording.load(std::memory_order_relaxed)) return;
    std::lock_guard<std::mutex> lk(s.mu);
    if (s.cur.assets.size() < 4000) s.cur.assets.push_back({kind, path, ms});
}
inline void NoteCache(bool model, bool hit)
{
    State& s = S();
    if (!s.recording.load(std::memory_order_relaxed)) return;
    std::lock_guard<std::mutex> lk(s.mu);
    uint32_t& c = model ? (hit ? s.cur.modelHit : s.cur.modelMiss) : (hit ? s.cur.texHit : s.cur.texMiss);
    ++c;
}
inline void NoteIblBake()
{
    State& s = S();
    if (!s.recording.load(std::memory_order_relaxed)) return;
    ++s.cur.iblBakes;
}

// 窓を閉じる（settled / 中断）。Record を finished へ移す。
inline void CloseWindow(bool aborted, const char* reason)
{
    State& s = S();
    if (!s.recording.load()) return;
    s.recording.store(false);
    loadprof::Tracking().store(false);
    Record rec;
    {
        std::lock_guard<std::mutex> lk(s.mu);
        Record& r = s.cur;
        r.aborted = aborted;
        if (aborted && reason) r.abortReason = reason;
        if (r.tSettledMs < 0) r.tSettledMs = NowMs();
        for (size_t i = 0; i < kSlotCount; ++i)
        {
            const auto sl = static_cast<loadprof::Slot>(i);
            r.wallUs[i] = std::max<int64_t>(0, loadprof::PeekWallUs(sl) - s.baseWall[i]);
            r.cpuUs[i] = std::max<int64_t>(0, loadprof::PeekCpuUs(sl) - s.baseCpu[i]);
            r.calls[i] = std::max<int64_t>(0, loadprof::PeekCalls(sl) - s.baseCalls[i]);
        }
        r.processCpuMs = s.hooks.processCpuMs ? s.hooks.processCpuMs() - s.baseProcCpu : 0.0;
        r.mainCpuMs = loadprof::ThreadCpuMsNow() - s.baseMainCpu;
        if (!aborted) s.visited.insert(r.scene);
        rec = std::move(r);
        r = Record{};
    }
    if (S().hooks.onFinished) S().hooks.onFinished(rec);
    std::lock_guard<std::mutex> lk(s.mu);
    s.finished.push_back(std::move(rec));
    while (s.finished.size() > 64) s.finished.pop_front();
}

// ---- フレームのフック ---------------------------------------------------------------------------
inline void OnFrameBegin()
{
    State& s = S();
    if (!s.armed.load(std::memory_order_relaxed) && !s.recording.load(std::memory_order_relaxed)) return;
    const double t = NowMs();
    ++s.frameCounter;
    s.frameBeginMs = t;
    if (s.recording.load(std::memory_order_relaxed) && s.lastFrameBeginMs >= 0)
        s.cur.frameIntervalMs.push_back(t - s.lastFrameBeginMs);
    s.lastFrameBeginMs = t;
}
// Present の直前（メインスレッド）。窓を閉じたら true。
inline bool OnPresent()
{
    State& s = S();
    if (!s.armed.load(std::memory_order_relaxed) && !s.recording.load(std::memory_order_relaxed)) return false;
    const double t = NowMs();
    const double prev = s.lastPresentMs;
    s.lastPresentMs = t;
    if (!s.recording.load(std::memory_order_relaxed)) return false;
    Record& r = s.cur;
    if (prev >= 0) r.presentIntervalMs.push_back(t - prev);
    if (s.frameBeginMs >= 0) r.frameCpuMs.push_back(t - s.frameBeginMs);
    if (r.tBuildEndMs >= 0)
    {
        if (r.tFirstPresentMs < 0) r.tFirstPresentMs = t;
        // 構築を終えたフレームの「次のフレーム」の Present ＝ 先頭の IBL / PSO まで済んだ時点
        if (s.frameCounter > s.buildEndFrame)
        {
            r.tSettledMs = t;
            CloseWindow(false, nullptr);
            return true;
        }
    }
    return false;
}

inline std::vector<Record> Finished()
{
    State& s = S();
    std::lock_guard<std::mutex> lk(s.mu);
    return std::vector<Record>(s.finished.begin(), s.finished.end());
}
inline void ClearFinished()
{
    State& s = S();
    std::lock_guard<std::mutex> lk(s.mu);
    s.finished.clear();
}
inline void ResetForTest()
{
    State& s = S();
    s.recording.store(false);
    s.armed.store(false);
    loadprof::Tracking().store(false);
    std::lock_guard<std::mutex> lk(s.mu);
    s.cur = Record{};
    s.finished.clear();
    s.visited.clear();
    s.frameCounter = 0; s.buildEndFrame = 0; s.seq = 0; s.buildDepth = 0;
    s.frameBeginMs = s.lastFrameBeginMs = s.lastPresentMs = -1;
    s.hooks = Hooks{};
}

} // namespace dx12e::sceneswitch
