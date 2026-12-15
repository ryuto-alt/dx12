// ===========================================================================
// Application: Lua デバッガのホスト側（D4。方式と理由は docs/LUA_DEBUGGER.md）
// ---------------------------------------------------------------------------
// Lua が止まっている間（ブレークポイント・ステップ・エラー）、Debugger がこのホストの Pump() を繰り返し呼ぶ。
// Pump は「1 フレーム」だけを回す: 窓のメッセージ → MCP の読み取り系 → 時計 → Render()（エディタ UI）。
//   ・Update() は呼ばない＝ゲームの時間・物理・アニメ・Lua は 1 命令も進まない（F1 の一時停止と同じ結果）。
//   ・止まっている間に届いた play / stop / open_scene など「Lua を止めて実行すべき要求」は保留して、Pump を false で打ち切る
//     （Debugger が実行中の Lua を安全に中断して戻る）。保留した要求は Run の次の MCP ポーリングの頭で流す。
//   ・シーン読み込み中・モード遷移中・配布ゲームでは止まらない（CanStop が false → 走り続ける）。
// ===========================================================================
#include "core/AppAccess.h"
#include "core/Application.h"
#include "core/ApplicationInternal.h"
#include "core/sub/LoadingState.h"
#include "core/sub/McpIoState.h"
#include "core/mcp/McpManifestBuild.h"
#include "editor/EditorContext.h"
#include "core/playlog/PlayRecorder.h"
#include "input/InputSystem.h"
#include "scripting/debugger/LuaDebugger.h"
#include "scripting/debugger/LuaDebuggerStore.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <string>
#include <utility>
#include <vector>

namespace dx12e
{
using namespace appdetail;   // McpErr / McpError

namespace
{

struct DeferredReq { uint64_t client; std::string line; };
std::vector<DeferredReq> g_deferred;   // 停止中に届いて保留した要求（メインスレッドだけが触る）

// 停止中でも処理してよい method（読み取りと、デバッガ自身・UI の仮想入力）
bool AllowedWhileStopped(const std::string& m)
{
    static const char* kPrefix[] = { "get_", "list_", "describe_", "imgui_", "screenshot", "editor_state", "editor_command_list", "ui_tree" };
    for (const char* p : kPrefix) if (m.rfind(p, 0) == 0) return true;
    static const char* kExact[] = { "ping", "lua_debug", "perf_stats", "diagnose", "audio_state", "asset_info", "read_lua_component",
                                    "get_script_errors", "validate_scene", "read_shader", "query_entities", "find_entity", "transaction_status",
                                    // プレイ記録（D1）: 読み取りと、止まった場所へしおりを打つ口。set_status は記録を消し得るので許さない
                                    "playlog_current", "playlog_list", "playlog_bookmark" };
    for (const char* e : kExact) if (m == e) return true;
    return false;
}

// 「Lua を止めてから実行すべき」method（保留 + 実行中の Lua を打ち切る）
bool NeedsLuaAbort(const std::string& m)
{
    static const char* kAbort[] = { "play", "stop", "open_scene", "new_scene", "open_project", "reload_scripts", "reload_assets",
                                    "step_frames", "build_game", "editor_command_run", "editor_command_run_guarded", "save_scene",
                                    "close_project", "quit", "eval_lua" };
    for (const char* a : kAbort) if (m == a) return true;
    return false;
}

} // namespace

// AppAccess の入れ子クラス（Application の private に触れる。Application.h は凍結なので friend の AppAccess 経由）
struct AppAccess::LuaDbgHost final : luadbg::IHost
{
    Application* app = nullptr;
    bool abortRequested = false;
    bool savedPaused = false;
    bool savedCapture = false;
    bool stoppedActive = false;

    bool CanStop() override
    {
        Application& a = *app;
        if (a.m_isGameMode || !a.m_window || !a.m_editorCtx || !a.m_imguiManager) return false;
        if (a.m_loading || a.Sub<LoadingState>().sceneLoadJob || a.SceneBuilding() || a.m_modeChangeRequested) return false;
        if (a.m_window->ShouldClose()) return false;
        if (stoppedActive) return false;   // 停止中の Render から呼ばれた Lua では止まらない
        return true;
    }

    void OnStopped(const luadbg::StopInfo&) override
    {
        Application& a = *app;
        stoppedActive = true;
        abortRequested = false;
        EditorContext& ctx = *a.m_editorCtx;
        savedPaused = ctx.paused;
        ctx.paused = true;                       // F1 と同じ見た目（時間は Pump が Update を呼ばないので止まっている）
        ctx.showLuaDebugger = true;              // 止まったら窓を自動で出す
        if (a.m_inputSystem)
        {
            savedCapture = a.m_inputSystem->IsMouseCaptured();
            if (savedCapture) a.m_inputSystem->SetMouseCapture(false);   // 止まっている間は UI を触れるように
        }
        playlog::Recorder().NotePause("lua_break");   // プレイ記録: 停止ぶんの時間をヒッチ判定から外す
        Logger::Info("Lua デバッガ: 停止");
    }

    bool Pump() override
    {
        Application& a = *app;
        if (!a.m_window) return false;
        try
        {
            a.m_window->ProcessMessages();
            if (a.m_window->ShouldClose()) return false;

            // 読み取り系だけを処理する MCP ポーリング
            if (a.Sub<McpIoState>().bridge)
            {
                a.Sub<McpIoState>().bridge->Poll([&a](uint64_t client, const std::string& line) -> std::string
                {
                    using json = nlohmann::json;
                    json req = json::parse(line, nullptr, /*allow_exceptions=*/false);
                    const std::string method = req.is_object() ? req.value("method", std::string()) : std::string();
                    if (AllowedWhileStopped(method)) return a.HandleMcpCommand(client, line);
                    if (NeedsLuaAbort(method))
                    {
                        g_deferred.push_back({ client, line });
                        return std::string();   // 応答は保留（Run の次のポーリングで HandleMcpCommand が返す）
                    }
                    json r;
                    r["id"] = req.is_object() ? req.value("id", json(nullptr)) : json(nullptr);
                    r["ok"] = false;
                    r["error_code"] = McpErr::ModeConflict;
                    r["error"] = "Lua デバッガで停止中のため '" + method + "' は実行できない（続行してから呼ぶ。dx12_lua_debug op:continue）";
                    return r.dump();
                });
            }
            if (!g_deferred.empty()) return false;   // 保留した要求がある = Lua を止めて先へ進める

            a.m_gameClock.Tick();
            if (a.m_inputSystem) a.m_inputSystem->Update(a.m_gameClock.GetDeltaTime());   // キーの「押した瞬間」を毎フレーム消す
            a.Render();
            a.FinishFinalScreenshot();   // imgui_screenshot / screenshot_final は Render がコピーした後で PNG 化して返す
            a.ServiceMcpVirtualInput();
            a.ServiceMcpEditorUi();
        }
        catch (const std::exception& ex)
        {
            Logger::Error("Lua デバッガ: 停止中のフレームで例外（Lua を中断して続行）: {}", ex.what());
            try
            {
                if (a.m_commandQueue) a.m_commandQueue->WaitIdle();
                if (a.m_frameResources) a.m_frameResources->AbortFrame();
            }
            catch (...) {}
            return false;
        }

        luadbg::SaveIfChanged(luadbg::Debugger::Instance());

        // 続行できない要求（Stop / シーン切替 / 新規 / プロジェクトを閉じる…）が UI から立った
        EditorContext& ctx = *a.m_editorCtx;
        if (a.m_modeChangeRequested || !ctx.pendingLoadPath.empty() || ctx.pendingNewScene || ctx.pendingCloseProject)
        {
            abortRequested = true;
            return false;
        }
        if (a.m_window->ShouldClose()) return false;

        Sleep(8);   // 停止中に CPU / GPU を回しすぎない（約 120 fps 上限）
        return true;
    }

    void OnResumed(bool aborted) override
    {
        Application& a = *app;
        stoppedActive = false;
        if (a.m_editorCtx) a.m_editorCtx->paused = savedPaused;
        if (a.m_inputSystem && savedCapture && !aborted && a.m_engineMode == Application::EngineMode::Playing)
            a.m_inputSystem->SetMouseCapture(true);
        savedCapture = false;
        // 長い停止の後の最初のフレームで dt が跳ばないよう、時計を 1 度進めて捨てる（GameClock は dt を 0.1 秒に丸めるので念のため）
        a.m_gameClock.Tick();
        playlog::Recorder().NoteResume("lua_break");
        Logger::Info("Lua デバッガ: 再開{}", aborted ? "（中断）" : "");
    }
};

namespace
{
AppAccess::LuaDbgHost g_host;
} // namespace

void AppAccess::LuaDebugInit(Application& a)
{
    if (a.m_isGameMode) return;
    g_host.app = &a;
    luadbg::Debugger::Instance().SetHost(&g_host);
    luadbg::SyncProject(luadbg::Debugger::Instance(), PathResolver::BaseDir());
}

void AppAccess::LuaDebugShutdown(Application&)
{
    luadbg::SaveIfChanged(luadbg::Debugger::Instance());
    luadbg::Debugger::Instance().SetHost(nullptr);
    g_host.app = nullptr;
    g_deferred.clear();
}

void AppAccess::LuaDebugFlushDeferred(Application& a)
{
    if (g_deferred.empty() || !a.Sub<McpIoState>().bridge) return;
    std::vector<DeferredReq> todo;
    todo.swap(g_deferred);
    for (const DeferredReq& d : todo)
    {
        const std::string resp = a.HandleMcpCommand(d.client, d.line);
        if (!resp.empty()) a.Sub<McpIoState>().bridge->SendToClient(d.client, resp);
    }
}

// ---------------------------------------------------------------------------
// MCP lua_debug
// ---------------------------------------------------------------------------
namespace
{
using json = nlohmann::json;

json VarToJson(const luadbg::Variable& v)
{
    return json{ {"name", v.name}, {"type", v.type}, {"value", v.value}, {"expandable", v.expandable},
                 {"childCount", v.childCount}, {"ord", v.ord} };
}

json VarsToJson(const std::vector<luadbg::Variable>& vs)
{
    json a = json::array();
    for (const auto& v : vs) a.push_back(VarToJson(v));
    return a;
}

json StopToJson(const luadbg::StopInfo& s)
{
    return json{ {"reason", luadbg::StopReasonName(s.reason)}, {"file", s.file}, {"line", s.line},
                 {"message", s.message}, {"breakpoint", s.breakpoint}, {"serial", s.serial} };
}

json BreakpointsJson(const luadbg::Debugger& d)
{
    json a = json::array();
    for (const auto& b : d.Breakpoints())
        a.push_back({ {"file", b.file}, {"line", b.line}, {"condition", b.condition}, {"hitCount", b.hitCount},
                      {"enabled", b.enabled}, {"hits", b.hits} });
    return a;
}

[[noreturn]] void Bad(const std::string& msg) { throw McpError(McpErr::InvalidParam, msg); }

void NeedStopped(luadbg::Debugger& d, const char* op)
{
    if (!d.IsStopped())
        throw McpError(McpErr::ModeConflict, std::string("lua_debug ") + op + ": Lua は止まっていない",
                       "ブレークポイントを置いて Play し、op:status で stopped:true になるのを待つ");
}
} // namespace

json AppAccess::LuaDebugMcp(Application& a, const json& params)
{
    using namespace luadbg;
    Debugger& d = Debugger::Instance();
    SyncProject(d, PathResolver::BaseDir());
    const std::string op = params.value("op", std::string("status"));
    json out = json::object();

    auto frameArg = [&]() { return params.value("frame", 0); };

    if (op == "status")
    {
        out["stopped"] = d.IsStopped();
        out["pauseRequested"] = d.IsPauseRequested();
        out["breakOnError"] = d.BreakOnError();
        out["breakOnce"] = d.BreakOnceEachError();
        out["hookInstalled"] = d.HookInstalled();
        out["canStop"] = g_host.app != nullptr && g_host.CanStop();
        out["breakpoints"] = BreakpointsJson(d);
        out["watches"] = d.Watches();
        if (d.IsStopped()) out["stop"] = StopToJson(d.Stop());
    }
    else if (op == "set_breakpoint" || op == "add_breakpoint")
    {
        const std::string file = params.value("file", std::string());
        const int line = params.value("line", 0);
        if (file.empty() || line <= 0) Bad("file と line（1 以上）が要る");
        std::vector<Breakpoint> mine;
        for (const Breakpoint& b : d.Breakpoints()) if (b.file == file && b.line != line) mine.push_back(b);
        Breakpoint nb;
        nb.file = file; nb.line = line;
        nb.condition = params.value("condition", std::string());
        nb.hitCount = params.value("hitCount", 0);
        nb.enabled = params.value("enabled", true);
        mine.push_back(nb);
        d.SetBreakpoints(file, mine);
        SaveIfChanged(d);
        out["breakpoints"] = BreakpointsJson(d);
    }
    else if (op == "remove_breakpoint")
    {
        const bool ok = d.RemoveBreakpoint(params.value("file", std::string()), params.value("line", 0));
        SaveIfChanged(d);
        out["removed"] = ok;
        out["breakpoints"] = BreakpointsJson(d);
    }
    else if (op == "clear_breakpoints")
    {
        d.ClearBreakpoints();
        SaveIfChanged(d);
        out["breakpoints"] = BreakpointsJson(d);
    }
    else if (op == "breakpoints") out["breakpoints"] = BreakpointsJson(d);
    else if (op == "break_on_error")
    {
        if (params.contains("enabled")) d.SetBreakOnError(params["enabled"].get<bool>());
        if (params.contains("once")) d.SetBreakOnceEachError(params["once"].get<bool>());
        SaveIfChanged(d);
        out["breakOnError"] = d.BreakOnError();
        out["breakOnce"] = d.BreakOnceEachError();
    }
    else if (op == "add_watch")
    {
        const std::string e = params.value("expr", std::string());
        if (e.empty()) Bad("expr が要る");
        d.AddWatch(e);
        SaveIfChanged(d);
        out["watches"] = d.Watches();
    }
    else if (op == "remove_watch")
    {
        d.RemoveWatch(params.value("index", -1));
        SaveIfChanged(d);
        out["watches"] = d.Watches();
    }
    else if (op == "watches")
    {
        json arr = json::array();
        for (const std::string& w : d.Watches())
        {
            json e = { {"expr", w} };
            if (d.IsStopped())
            {
                const EvalResult r = d.Evaluate(w, frameArg());
                e["ok"] = r.ok; e["value"] = r.ok ? r.value : r.error; e["type"] = r.type;
            }
            arr.push_back(e);
        }
        out["watches"] = arr;
    }
    else if (op == "stack")
    {
        NeedStopped(d, "stack");
        json arr = json::array();
        for (const FrameInfo& f : d.Stack(params.value("max", 64)))
            arr.push_back({ {"index", f.index}, {"name", f.name}, {"what", f.what}, {"file", f.file}, {"line", f.line}, {"isLua", f.isLua} });
        out["stack"] = arr;
        out["stop"] = StopToJson(d.Stop());
    }
    else if (op == "locals") { NeedStopped(d, "locals"); out["locals"] = VarsToJson(d.Locals(frameArg())); }
    else if (op == "upvalues") { NeedStopped(d, "upvalues"); out["upvalues"] = VarsToJson(d.Upvalues(frameArg())); }
    else if (op == "children")
    {
        NeedStopped(d, "children");
        VarRef r;
        r.frame = frameArg();
        const std::string root = params.value("root", std::string("local"));
        r.root = root == "upvalue" ? VarRef::Root::Upvalue : root == "expr" ? VarRef::Root::Expr : VarRef::Root::Local;
        r.index = params.value("index", 1);
        r.expr = params.value("expr", std::string());
        if (params.contains("path") && params["path"].is_array())
            for (const auto& p : params["path"]) r.path.push_back(p.get<int>());
        out["children"] = VarsToJson(d.Children(r));
    }
    else if (op == "evaluate")
    {
        NeedStopped(d, "evaluate");
        const std::string e = params.value("expr", std::string());
        if (e.empty()) Bad("expr が要る");
        const EvalResult r = d.Evaluate(e, frameArg());
        out["ok"] = r.ok; out["value"] = r.value; out["type"] = r.type; out["error"] = r.error;
        out["expandable"] = r.expandable; out["childCount"] = r.childCount;
    }
    else if (op == "continue" || op == "step_over" || op == "step_in" || op == "step_out")
    {
        NeedStopped(d, op.c_str());
        const bool ok = op == "continue" ? d.Continue() : op == "step_over" ? d.StepOver() : op == "step_in" ? d.StepIn() : d.StepOut();
        out["ok"] = ok;
        out["note"] = "再開は次のフレームで反映される。止まり直したかは op:status（stop.serial が増える）";
    }
    else if (op == "pause") { d.Pause(); out["pauseRequested"] = true; }
    else if (op == "cancel_pause") { d.CancelPause(); out["pauseRequested"] = false; }
    else Bad("op は status|set_breakpoint|remove_breakpoint|clear_breakpoints|breakpoints|break_on_error|add_watch|remove_watch|watches|stack|locals|upvalues|children|evaluate|continue|step_over|step_in|step_out|pause|cancel_pause");

    (void)a;
    return out;
}

} // namespace dx12e
