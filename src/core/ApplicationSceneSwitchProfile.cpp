// ===========================================================================
// シーン切替の計測（段 0。docs/SCENE_LOAD_UNOPAK_DESIGN.md §11 / §12）のアプリ側。
//   - 窓の開始: Arm 中に loadScene / fadeToScene / open_scene の要求を検出する、または MCP の自動切替が要求する
//   - 窓の終了: SceneSwitchProfile.h の OnPresent（構築を終えたフレームの次の Present）
//   - 結果: ログの 1 行（SceneSwitch ...）と、MCP scene_switch_profile（start → status → result）
// 既定では何もしない。Arm するのは環境変数 DX12E_SCENE_SWITCH_PROFILE=1 か MCP の op:"arm" / "start" だけ。
// ===========================================================================
#include "core/ApplicationInternal.h"
#include "core/sub/LoadingState.h"
#include "core/sub/McpIoState.h"
#include "core/AppAccess.h"
#include "core/LoadProfile.h"
#include "core/SceneSwitchProfile.h"
#include "core/SceneSwitchStats.h"
#include "core/vfs/Vfs.h"
#include "graphics/CommandQueue.h"

#include <Windows.h>
#include <realtimeapiset.h>

#include <cmath>
#include <fstream>

namespace dx12e
{
using namespace appdetail;
namespace ss = sceneswitch;
using json = nlohmann::json;

namespace
{
// ---- CPU 時間（QueryThreadCycleTime をスピンで校正した ms。GetThreadTimes は 15ms 刻みで粗いため）----
double g_cyclesPerMs = 0.0;

void CalibrateCycles()
{
    LARGE_INTEGER f, a, b;
    QueryPerformanceFrequency(&f);
    double best = 0.0;
    for (int trial = 0; trial < 3; ++trial)
    {
        ULONG64 c0 = 0, c1 = 0;
        QueryThreadCycleTime(GetCurrentThread(), &c0);
        QueryPerformanceCounter(&a);
        do { QueryPerformanceCounter(&b); } while ((b.QuadPart - a.QuadPart) * 1000.0 / f.QuadPart < 6.0);
        QueryThreadCycleTime(GetCurrentThread(), &c1);
        const double ms = (b.QuadPart - a.QuadPart) * 1000.0 / f.QuadPart;
        best = std::max(best, static_cast<double>(c1 - c0) / ms);   // 途中で奪われた分は少なく出る＝最大を取る
    }
    g_cyclesPerMs = best;
}
double ThreadCpuMs()
{
    ULONG64 c = 0;
    QueryThreadCycleTime(GetCurrentThread(), &c);
    return g_cyclesPerMs > 0 ? static_cast<double>(c) / g_cyclesPerMs : 0.0;
}
double ProcessCpuMs()
{
    ULONG64 c = 0;
    QueryProcessCycleTime(GetCurrentProcess(), &c);
    return g_cyclesPerMs > 0 ? static_cast<double>(c) / g_cyclesPerMs : 0.0;
}

double R2(double x) { return std::round(x * 100.0) / 100.0; }

json StatsJson(const std::vector<double>& v)
{
    const ss::IntervalStats s = ss::SummarizeMs(v);
    return {{"count", s.count}, {"p50Ms", R2(s.p50Ms)}, {"p99Ms", R2(s.p99Ms)}, {"maxMs", R2(s.maxMs)}, {"meanMs", R2(s.meanMs)}};
}

std::string ShortFile(const std::string& f)
{
    const size_t p = f.find_last_of("\\/");
    return p == std::string::npos ? f : f.substr(p + 1);
}

json RecordToJson(const ss::Record& r, size_t topAssets = 10)
{
    json j;
    j["index"] = r.index;
    j["scene"] = r.scene;
    j["mode"] = r.mode;
    j["firstVisit"] = r.firstVisit;
    j["aborted"] = r.aborted;
    if (r.aborted) j["abortReason"] = r.abortReason;
    // 区間（実時間 ms）。total = 要求 → 構築を終えた次のフレームの Present（IBL / PSO まで済んだ時点）
    j["totalMs"] = R2(r.TotalMs());
    j["firstPresentMs"] = R2(r.ToFirstPresentMs());   // 構築を終えたフレーム自身の Present（IBL の再ベイクは次のフレームなのでここには入らない）
    j["requestToCoverMs"] = R2(r.RequestToCoverMs());
    j["stagedMs"] = R2(r.StagedMs());                 // 段階ロード（覆い切ってから構築開始まで。先読みのフレーム分散）
    j["buildMs"] = R2(r.BuildMs());                   // 構築（DoRuntimeSceneLoad / FinishSceneLoad）
    j["settleMs"] = R2(r.tSettledMs >= 0 && r.tBuildEndMs >= 0 ? r.tSettledMs - r.tBuildEndMs : 0.0);   // 構築完了 → 次のフレームの Present
    j["cpu"] = {{"processMs", R2(r.processCpuMs)}, {"mainThreadMs", R2(r.mainCpuMs)}};
    if (r.load.valid)
        j["sceneLoad"] = {{"readMs", R2(r.load.readMs)}, {"parseMs", R2(r.load.parseMs)}, {"inflateMs", R2(r.load.inflateMs)},
                          {"entitiesMs", R2(r.load.entitiesMs)}, {"modelMs", R2(r.load.modelMs)}, {"parentMs", R2(r.load.parentMs)},
                          {"entities", r.load.entities}, {"formatVersion", r.load.version}, {"partFiles", r.load.partFiles}};
    json stages = json::object();
    for (size_t i = 0; i < ss::kSlotCount; ++i)
    {
        if (r.wallUs[i] <= 0 && r.calls[i] <= 0) continue;
        stages[loadprof::SlotName(static_cast<loadprof::Slot>(i))] =
            {{"wallMs", R2(r.wallUs[i] / 1000.0)}, {"cpuMs", R2(r.cpuUs[i] / 1000.0)}, {"calls", r.calls[i]}};
    }
    j["stages"] = std::move(stages);   // 入れ子あり: modelTotal ⊃ assimp/mesh*/tex*, luaOnStart ⊃ luaScriptLoad ⊃ luaCompile
    j["frames"] = {{"frameInterval", StatsJson(r.frameIntervalMs)},
                   {"mainFrameCpu", StatsJson(r.frameCpuMs)},
                   {"presentInterval", StatsJson(r.presentIntervalMs)}};
    json callers = json::array();
    for (const auto& s : ss::MergeWaitIdle(r.waitIdleSites))
        callers.push_back({{"file", ShortFile(s.file)}, {"line", s.line}, {"function", s.function}, {"count", s.count},
                           {"totalMs", R2(s.totalMs)}, {"maxMs", R2(s.maxMs)}});
    j["waitIdle"] = {{"count", r.waitIdleCount}, {"callers", std::move(callers)}};
    j["iblBakes"] = r.iblBakes;
    j["cache"] = {{"modelHit", r.modelHit}, {"modelMiss", r.modelMiss}, {"textureHit", r.texHit}, {"textureMiss", r.texMiss}};
    json top = json::array();
    for (const auto& a : ss::TopAssets(r.assets, topAssets))
        top.push_back({{"kind", a.kind}, {"path", a.path}, {"ms", R2(a.ms)}});
    j["heavyAssets"] = std::move(top);   // モデルの時間にはモデル内のテクスチャも入る（texture と二重に数える）
    return j;
}

double MaxOf(const std::vector<double>& v) { double m = 0; for (double x : v) m = std::max(m, x); return m; }

json MedianJson(const std::vector<ss::Record>& recs)
{
    json j;
    j["n"] = recs.size();
    if (recs.empty()) return j;
    using R = ss::Record;
    j["totalMs"] = R2(ss::MedianBy(recs, [](const R& r) { return r.TotalMs(); }));
    j["firstPresentMs"] = R2(ss::MedianBy(recs, [](const R& r) { return r.ToFirstPresentMs(); }));
    j["requestToCoverMs"] = R2(ss::MedianBy(recs, [](const R& r) { return r.RequestToCoverMs(); }));
    j["stagedMs"] = R2(ss::MedianBy(recs, [](const R& r) { return r.StagedMs(); }));
    j["buildMs"] = R2(ss::MedianBy(recs, [](const R& r) { return r.BuildMs(); }));
    j["maxFrameIntervalMs"] = R2(ss::MedianBy(recs, [](const R& r) { return MaxOf(r.frameIntervalMs); }));
    j["maxMainFrameCpuMs"] = R2(ss::MedianBy(recs, [](const R& r) { return MaxOf(r.frameCpuMs); }));
    j["maxPresentIntervalMs"] = R2(ss::MedianBy(recs, [](const R& r) { return MaxOf(r.presentIntervalMs); }));
    j["waitIdleCount"] = ss::MedianBy(recs, [](const R& r) { return r.waitIdleCount; });
    j["iblBakes"] = ss::MedianBy(recs, [](const R& r) { return static_cast<double>(r.iblBakes); });
    j["processCpuMs"] = R2(ss::MedianBy(recs, [](const R& r) { return r.processCpuMs; }));
    j["mainCpuMs"] = R2(ss::MedianBy(recs, [](const R& r) { return r.mainCpuMs; }));
    json st = json::object();
    for (size_t i = 0; i < ss::kSlotCount; ++i)
    {
        const double w = ss::MedianBy(recs, [i](const R& r) { return r.wallUs[i] / 1000.0; });
        const double c = ss::MedianBy(recs, [i](const R& r) { return r.cpuUs[i] / 1000.0; });
        if (w <= 0 && c <= 0) continue;
        st[loadprof::SlotName(static_cast<loadprof::Slot>(i))] = {{"wallMs", R2(w)}, {"cpuMs", R2(c)}};
    }
    j["stages"] = std::move(st);
    return j;
}

// ---- フック（窓の開始 / 終了）----
void OnBegin() { CommandQueue::BeginWaitIdleAudit(); }

void OnFinished(ss::Record& r)
{
    const auto sites = CommandQueue::EndWaitIdleAudit();
    r.waitIdleCount = 0;
    for (const auto& s : sites)
    {
        ss::WaitIdleSiteRec d;
        d.file = s.file ? s.file : "";
        d.function = s.function ? s.function : "";
        d.line = s.line; d.count = s.count; d.totalMs = s.totalMs; d.maxMs = s.maxMs;
        r.waitIdleSites.push_back(std::move(d));
        r.waitIdleCount += s.count;
    }
    auto ms = [&](loadprof::Slot s) { return r.wallUs[static_cast<size_t>(s)] / 1000.0; };
    Logger::Info("SceneSwitch #{} {} [{}{}]: total {:.0f} ms (request->cover {:.0f} / staged {:.0f} / build {:.0f} / settle {:.0f}), firstPresent {:.0f} ms | "
                 "maxFrame {:.1f} ms (cpu {:.1f}), maxPresentGap {:.1f} ms | sceneLoad {:.0f} lua(rebuild {:.0f} onStart {:.0f} compile {:.1f}) physics(rebuild {:.0f} reg {:.0f}) ibl {:.0f} ({}x) pso(rebuild {:.0f} prewarm {:.0f}) | "
                 "WaitIdle {}x | cpu proc {:.0f} main {:.0f} ms{}",
                 r.index, r.scene, r.mode, r.firstVisit ? ", cold" : ", warm",
                 r.TotalMs(), r.RequestToCoverMs(), r.StagedMs(), r.BuildMs(),
                 r.tSettledMs >= 0 && r.tBuildEndMs >= 0 ? r.tSettledMs - r.tBuildEndMs : 0.0, r.ToFirstPresentMs(),
                 MaxOf(r.frameIntervalMs), MaxOf(r.frameCpuMs), MaxOf(r.presentIntervalMs),
                 ms(loadprof::Slot::SceneLoad), ms(loadprof::Slot::LuaRebuild), ms(loadprof::Slot::LuaOnStart), ms(loadprof::Slot::LuaCompile),
                 ms(loadprof::Slot::PhysicsRebuild), ms(loadprof::Slot::PhysicsRegister), ms(loadprof::Slot::IblBake), r.iblBakes,
                 ms(loadprof::Slot::PsoRebuild), ms(loadprof::Slot::PsoPrewarm),
                 r.waitIdleCount, r.processCpuMs, r.mainCpuMs, r.aborted ? " ABORTED:" + r.abortReason : std::string());
}

bool g_installed = false;
bool g_envArmed = false;
// 配布ゲーム（GameRuntime）は MCP が無いので、環境変数で自動切替を頼む:
//   DX12E_SCENE_SWITCH_AUTO = 切替先の assets 相対パスのカンマ区切り（この順に切り替える。例 scenes/a.json,scenes/b.json,scenes/a.json）
//   DX12E_SCENE_SWITCH_OUT  = 結果 JSON の書き出し先（op:"result" と同じ形）。書いたらプロセスを終了する。
std::vector<std::string> g_autoPlan;
std::string g_autoOut;
bool g_autoStarted = false, g_autoWritten = false;

void EnsureInstalled()
{
    if (g_installed) return;
    g_installed = true;
    char buf[8] = {};
    const DWORD n = GetEnvironmentVariableA("DX12E_SCENE_SWITCH_PROFILE", buf, sizeof(buf));
    g_envArmed = (n > 0 && n < sizeof(buf) && buf[0] != '0');
    {
        char big[4096] = {};
        const DWORD m = GetEnvironmentVariableA("DX12E_SCENE_SWITCH_AUTO", big, sizeof(big));
        if (m > 0 && m < sizeof(big))
        {
            std::string s(big, m), cur;
            for (char c : s) { if (c == ',') { if (!cur.empty()) g_autoPlan.push_back(cur); cur.clear(); } else cur += c; }
            if (!cur.empty()) g_autoPlan.push_back(cur);
            char out[1024] = {};
            const DWORD k = GetEnvironmentVariableA("DX12E_SCENE_SWITCH_OUT", out, sizeof(out));
            if (k > 0 && k < sizeof(out)) g_autoOut.assign(out, k);
            g_envArmed = !g_autoPlan.empty();
        }
    }
    if (g_envArmed) { CalibrateCycles(); loadprof::CpuClock() = &ThreadCpuMs; }
    ss::S().hooks.processCpuMs = &ProcessCpuMs;
    ss::S().hooks.onBegin = &OnBegin;
    ss::S().hooks.onFinished = &OnFinished;
    if (g_envArmed) ss::Arm(true);
}

void ArmNow(bool on)
{
    EnsureInstalled();
    if (on && g_cyclesPerMs <= 0.0) { CalibrateCycles(); loadprof::CpuClock() = &ThreadCpuMs; }
    ss::Arm(on || g_envArmed);
}

// ---- MCP の自動切替 ----
struct Driver
{
    enum class St { Idle, Running, Done, Failed } st = St::Idle;
    std::string mode, scene, returnScene, error;
    std::vector<std::string> plan;
    size_t step = 0;                 // 次に要求する plan の添字
    uint32_t pendingIndex = 0;       // 要求中の Record の index（0 = 要求していない）
    int settleFrames = 10, settleLeft = 0;
    double stepStartMs = 0, timeoutMs = 120000;
    std::vector<ss::Record> results;
    int runs = 1;
};
Driver g_drv;

void DriverFail(const std::string& why)
{
    g_drv.st = Driver::St::Failed;
    g_drv.error = why;
    if (ss::Recording()) ss::CloseWindow(true, "driver failed");
    ss::Arm(g_envArmed);
}
}   // namespace

void AppAccess::SceneSwitchFrameBegin(Application& app)
{
    if (!g_installed) EnsureInstalled();
    if (!ss::Armed() && !ss::Recording() && g_drv.st != Driver::St::Running) return;
    ss::OnFrameBegin();

    // ---- 要求の検出（MCP の自動切替が積んだものは窓が開いているので素通り）----
    if (ss::Armed() && !ss::Recording() && g_drv.st != Driver::St::Running)
    {
        if (!app.m_transitionTargetScene.empty())
            ss::BeginSwitch(app.m_transitionTargetScene, "runtime");   // fadeToScene: 要求 → 暗転 → 中間点で読む（暗転の時間も区間に入る）
        else if (app.m_editorCtx && !app.m_editorCtx->pendingGameLoadPath.empty() && app.m_engineMode == Application::EngineMode::Playing)
            ss::BeginSwitch(app.m_editorCtx->pendingGameLoadPath, "runtime");
        else if (app.m_editorCtx && !app.m_editorCtx->pendingLoadPath.empty())
            ss::BeginSwitch(ToAssetRel(app.m_editorCtx->pendingLoadPath), "editor");
    }

    // ---- 環境変数の自動切替（配布ゲーム用）: 起動が落ち着いたら始め、終わったら結果を書いて終了する ----
    if (!g_autoPlan.empty() && !g_autoStarted && ss::S().frameCounter >= 240 && g_drv.st == Driver::St::Idle && !ss::Recording()
        && !app.m_loading && !app.Sub<LoadingState>().sceneLoadJob && app.m_editorCtx && app.m_editorCtx->pendingGameLoadPath.empty())
    {
        g_autoStarted = true;
        g_drv = Driver{};
        g_drv.mode = "runtime"; g_drv.plan = g_autoPlan; g_drv.scene = g_autoPlan.front();
        g_drv.settleFrames = 30; g_drv.timeoutMs = 300000;
        ss::S().visited.insert(app.m_currentSceneRel);
        ss::ClearFinished();
        ss::Arm(true);
        g_drv.st = Driver::St::Running;
        Logger::Info("SceneSwitch: 環境変数の自動切替を開始（{} 回、開始時のシーン {}）", g_autoPlan.size(), app.m_currentSceneRel);
    }
    if (g_autoStarted && !g_autoWritten && (g_drv.st == Driver::St::Done || g_drv.st == Driver::St::Failed))
    {
        g_autoWritten = true;
        json res = AppAccess::SceneSwitchMcp(app, json{{"op", "result"}});
        if (!g_autoOut.empty())
        {
            std::ofstream f(g_autoOut, std::ios::binary | std::ios::trunc);
            f << res.dump(2);
        }
        Logger::Info("SceneSwitch: 自動切替を終えました（{}）。終了します", g_drv.st == Driver::St::Done ? "done" : "failed: " + g_drv.error);
        PostQuitMessage(0);
        return;
    }

    // ---- 自動切替の進行 ----
    if (g_drv.st != Driver::St::Running) return;
    if (ss::Recording())
    {
        if (ss::NowMs() - g_drv.stepStartMs > g_drv.timeoutMs)
        {
            ss::CloseWindow(true, "timeout");
            DriverFail("timeout waiting for the scene switch to finish: " + g_drv.plan[g_drv.step - 1]);
        }
        return;
    }
    if (g_drv.pendingIndex != 0)
    {
        // 窓が閉じた: 結果を拾う
        bool found = false;
        for (const auto& r : ss::Finished())
            if (r.index == g_drv.pendingIndex) { g_drv.results.push_back(r); found = true; break; }
        g_drv.pendingIndex = 0;
        if (!found) { DriverFail("lost the finished record"); return; }
        if (g_drv.results.back().aborted) { DriverFail("switch aborted: " + g_drv.results.back().abortReason); return; }
        g_drv.settleLeft = g_drv.settleFrames;
        return;
    }
    if (g_drv.settleLeft > 0) { --g_drv.settleLeft; return; }
    if (g_drv.step >= g_drv.plan.size())
    {
        g_drv.st = Driver::St::Done;
        ss::Arm(g_envArmed);
        return;
    }
    // 次の切替を要求する
    const std::string rel = g_drv.plan[g_drv.step++];
    g_drv.stepStartMs = ss::NowMs();
    if (g_drv.mode == "runtime")
    {
        if (app.m_engineMode != Application::EngineMode::Playing) { DriverFail("not playing (runtime mode needs dx12_play)"); return; }
        if (app.Sub<LoadingState>().sceneLoadJob || !app.m_editorCtx->pendingGameLoadPath.empty()) { DriverFail("a scene load is already in progress"); return; }
        ss::BeginSwitch(rel, "runtime");
        app.m_editorCtx->pendingGameLoadPath = rel;
    }
    else
    {
        if (app.m_engineMode != Application::EngineMode::Editor) { DriverFail("not in editor mode (editor mode needs dx12_stop)"); return; }
        if (app.m_loading || app.Sub<LoadingState>().sceneLoadJob || app.Sub<McpIoState>().loadReply.client != 0 || !app.m_editorCtx->pendingLoadPath.empty())
        { DriverFail("a scene load is already in progress"); return; }
        ss::BeginSwitch(rel, "editor");
        app.m_editorCtx->pendingLoadPath = PathResolver::AssetsDir() + rel;
        app.m_editorCtx->pendingLoadSkipConfirm = true;   // 未保存モーダルを出さない
    }
    g_drv.pendingIndex = ss::S().cur.index;
}

json AppAccess::SceneSwitchMcp(Application& app, const json& params)
{
    EnsureInstalled();
    const std::string op = params.value("op", std::string("status"));
    json out;
    auto stateName = [] {
        switch (g_drv.st) { case Driver::St::Running: return "running"; case Driver::St::Done: return "done";
                            case Driver::St::Failed: return "failed"; default: return "idle"; }
    };
    if (op == "start")
    {
        if (g_drv.st == Driver::St::Running || ss::Recording())
            throw McpError(McpErr::ModeConflict, "a scene switch measurement is already running", "op:\"status\" で終わるまで待つか op:\"cancel\"");
        std::string mode = params.value("mode", std::string("runtime"));
        if (mode != "runtime" && mode != "editor")
            throw McpError(McpErr::InvalidParam, "mode must be runtime or editor", "mode: \"runtime\"（Play 中の loadScene）| \"editor\"（open_scene 相当）");
        const std::string scene = params.value("scene", std::string());
        if (scene.empty() || !dx12e::vfs::Exists(scene))
            throw McpError(McpErr::InvalidParam, "scene not found: " + scene, "scene に assets 相対のシーン（例: scenes/main.json）。一覧は dx12_list_scenes");
        std::string back = params.value("returnScene", app.m_currentSceneRel);
        if (back.empty() || !dx12e::vfs::Exists(back))
            throw McpError(McpErr::InvalidParam, "returnScene not found: " + back, "returnScene に戻り先のシーンを渡す（省略時は今開いているシーン）");
        if (mode == "runtime" && app.m_engineMode != Application::EngineMode::Playing)
            throw McpError(McpErr::ModeConflict, "runtime mode needs Playing", "先に dx12_play する");
        if (mode == "editor" && app.m_engineMode != Application::EngineMode::Editor)
            throw McpError(McpErr::ModeConflict, "editor mode needs Editor", "先に dx12_stop する");
        const int runs = std::clamp(params.value("runs", 1), 1, 50);
        g_drv = Driver{};
        g_drv.mode = mode; g_drv.scene = scene; g_drv.returnScene = back; g_drv.runs = runs;
        g_drv.settleFrames = std::clamp(params.value("settleFrames", 10), 0, 600);
        g_drv.timeoutMs = std::clamp(params.value("timeoutSec", 120), 5, 900) * 1000.0;
        for (int i = 0; i < runs; ++i) { g_drv.plan.push_back(scene); g_drv.plan.push_back(back); }
        ss::S().visited.insert(app.m_currentSceneRel);   // 今開いているシーンは読み込み済み
        ss::ClearFinished();
        ArmNow(true);
        g_drv.st = Driver::St::Running;
        out = {{"started", true}, {"mode", mode}, {"scene", scene}, {"returnScene", back}, {"runs", runs}, {"switches", g_drv.plan.size()}};
        return out;
    }
    if (op == "cancel")
    {
        if (g_drv.st == Driver::St::Running) DriverFail("cancelled");
        return {{"state", stateName()}};
    }
    if (op == "arm" || op == "disarm")
    {
        ArmNow(op == "arm");
        return {{"armed", ss::Armed()}};
    }
    if (op == "clear") { ss::ClearFinished(); return {{"cleared", true}}; }
    if (op == "status" || op == "result")
    {
        out["state"] = stateName();
        out["armed"] = ss::Armed();
        out["recording"] = ss::Recording();
        out["step"] = g_drv.step;
        out["switches"] = g_drv.plan.size();
        if (!g_drv.error.empty()) out["error"] = g_drv.error;
        out["cpuClockMhzCalibrated"] = R2(g_cyclesPerMs / 1000.0);
        if (op == "status") { out["finished"] = ss::Finished().size(); return out; }
        const bool driven = g_drv.st == Driver::St::Done || g_drv.st == Driver::St::Failed;
        const std::vector<ss::Record> recs = driven ? g_drv.results : ss::Finished();   // 自動切替が無ければ、Arm 中に拾った切替
        std::vector<ss::Record> cold, warm;
        json arr = json::array();
        for (const auto& r : recs) { (r.firstVisit ? cold : warm).push_back(r); arr.push_back(RecordToJson(r)); }
        out["runs"] = std::move(arr);
        out["median"] = {{"cold", MedianJson(cold)}, {"warm", MedianJson(warm)}};
        out["note"] = "totalMs = 要求 -> 構築を終えたフレームの次の Present。cold = そのプロセスで初めて読むシーン。stages は loadprof の差分（入れ子あり）。";
        return out;
    }
    throw McpError(McpErr::InvalidParam, "unknown op: " + op, "op: start | status | result | cancel | arm | disarm | clear");
}

}   // namespace dx12e
