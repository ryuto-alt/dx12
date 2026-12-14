// Lua デバッガのコア（scripting/debugger/LuaDebugger.cpp）のテスト。docs/LUA_DEBUGGER.md。
//
// 守りたいこと:
//  - ブレークポイント（行・条件式・ヒット回数）で止まり、止まっている間にスタック・ローカル・アップバリュー・式の評価ができる
//  - ステップ（オーバー / イン / アウト）が呼び出しの深さどおりに進む
//  - コルーチンの中でも止まる
//  - エラーで止まる（例外位置のスタックが見える。break-on-error を切れば止まらない。握りつぶされるエラーでは止まらない）
//  - 止まっている間は ScriptBudget の上限（3 秒）の時計が止まる
//  - ホストが「続行できない」と返すと、実行中の Lua を打ち切って戻る（落ちない・次の呼び出しは普通に動く）
//  - ブレークポイントもステップも無いときはフックが張られない / 張ったときの遅さを測る
//  - 設定（.uno/debugger.json）の保存と読み込み

#include "scripting/ScriptBudget.h"
#include "scripting/debugger/LuaDebugger.h"
#include "scripting/debugger/LuaDebuggerStore.h"

extern "C"
{
#include <lua.h>
#include <lauxlib.h>
#include <lualib.h>
}

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <thread>
#include <vector>

using namespace dx12e;
using namespace dx12e::luadbg;

static int g_failed = 0;
static int g_checks = 0;

#define CHECK(cond, msg)                                                       \
    do {                                                                       \
        ++g_checks;                                                            \
        if (!(cond)) {                                                       \
            std::printf("FAIL: %s (%s:%d)\n", (msg), __FILE__, __LINE__);      \
            ++g_failed;                                                        \
        }                                                                      \
    } while (0)

namespace
{
struct TestHost : IHost
{
    std::function<void(Debugger&, const StopInfo&)> onStop;
    bool canStop = true;
    bool abortOnPump = false;
    int  stops = 0;
    int  resumed = 0;
    bool lastAborted = false;
    int  pumpGuard = 0;
    StopInfo lastStop;

    bool CanStop() override { return canStop; }
    void OnStopped(const StopInfo& i) override { ++stops; lastStop = i; pumpGuard = 0; }
    bool Pump() override
    {
        if (abortOnPump) return false;
        if (++pumpGuard > 100) return false;
        if (onStop) onStop(Debugger::Instance(), lastStop);
        return true;
    }
    void OnResumed(bool aborted) override { ++resumed; lastAborted = aborted; }
};

struct Env
{
    lua_State* L = nullptr;
    TestHost   host;
    Env()
    {
        Debugger::Instance().ResetForTest();
        L = luaL_newstate();
        luaL_openlibs(L);
        scriptbudget::Install(L);
        Debugger::Instance().SetHost(&host);
        Debugger::Instance().AttachState(L);
    }
    ~Env()
    {
        Debugger::Instance().DetachState(L);
        Debugger::Instance().ResetForTest();
        scriptbudget::Uninstall();
        lua_close(L);
    }
    // チャンクを実行する（Guard の中。メッセージハンドラはデバッガの ErrorHandler）。失敗はエラー文を返す
    std::string Run(const std::string& code, const char* chunk = "@test/script.lua")
    {
        scriptbudget::Guard g(L);
        lua_pushcfunction(L, &Debugger::ErrorHandler);
        const int h = lua_gettop(L);
        if (luaL_loadbuffer(L, code.data(), code.size(), chunk) != LUA_OK)
        {
            std::string e = lua_tostring(L, -1);
            lua_settop(L, h - 1);
            return "LOADERR: " + e;
        }
        std::string err;
        if (lua_pcall(L, 0, 0, h) != LUA_OK) err = lua_tostring(L, -1) ? lua_tostring(L, -1) : "?";
        lua_settop(L, h - 1);
        return err;
    }
    double Num(const char* name)
    {
        lua_getglobal(L, name);
        const double v = lua_tonumber(L, -1);
        lua_pop(L, 1);
        return v;
    }
};

const Variable* FindVar(const std::vector<Variable>& v, const std::string& name)
{
    for (const Variable& x : v) if (x.name == name) return &x;
    return nullptr;
}

double Now()
{
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

const char* kScript =
    "local function add(a, b)\n"          // 1
    "  local s = a + b\n"                  // 2
    "  return s\n"                         // 3
    "end\n"                                // 4
    "local up = 10\n"                      // 5
    "function run()\n"                     // 6
    "  local x = 1\n"                      // 7
    "  local t = { hp = 5, name = 'neko', list = { 7, 8 } }\n"   // 8
    "  x = add(x, up)\n"                   // 9
    "  total = (total or 0) + x\n"         // 10
    "  return x\n"                         // 11
    "end\n"                                // 12
    "run()\n";                             // 13
} // namespace

static void TestBreakpointAndInspect()
{
    Env e;
    Debugger& d = Debugger::Instance();
    d.ToggleBreakpoint("test/script.lua", 10);
    CHECK(d.HookInstalled(), "ブレークポイントがあるとフックが張られる");

    std::vector<FrameInfo> stack;
    std::vector<Variable> locals, ups, kids;
    EvalResult ev1, ev2, ev3;
    e.host.onStop = [&](Debugger& dbg, const StopInfo&) {
        stack  = dbg.Stack();
        locals = dbg.Locals(0);
        ups    = dbg.Upvalues(0);
        if (const Variable* t = FindVar(locals, "t"))
        {
            VarRef r; r.frame = 0; r.root = VarRef::Root::Local; r.index = t->ord;
            kids = dbg.Children(r);
        }
        ev1 = dbg.Evaluate("x * 2 + up", 0);
        ev2 = dbg.Evaluate("x = 99", 0);      // ローカルへの代入は書き戻される
        ev3 = dbg.Evaluate("nosuchfunc()", 0);
        dbg.Continue();
    };
    const std::string err = e.Run(kScript);
    CHECK(err.empty(), "実行は成功する");
    CHECK(e.host.stops == 1, "10 行目で 1 回止まる");
    CHECK(e.host.lastStop.reason == StopReason::Breakpoint, "理由はブレークポイント");
    CHECK(e.host.lastStop.line == 10 && e.host.lastStop.file == "test/script.lua", "止まった位置");
    CHECK(stack.size() >= 2 && stack[0].name == "run" && stack[0].line == 10, "スタックの先頭は run の 10 行目");
    CHECK(stack.size() >= 2 && stack[1].what == "main", "その下はメインチャンク");
    const Variable* vx = FindVar(locals, "x");
    CHECK(vx && vx->value == "11", "ローカル x = 11（add の結果）");
    const Variable* vt = FindVar(locals, "t");
    CHECK(vt && vt->expandable && vt->type == "table", "ローカル t は展開できるテーブル");
    CHECK(FindVar(ups, "up") && FindVar(ups, "up")->value == "10", "アップバリュー up = 10");
    bool hasHp = false, hasList = false;
    for (const Variable& k : kids) { if (k.name == "hp" && k.value == "5") hasHp = true; if (k.name == "list" && k.expandable) hasList = true; }
    CHECK(hasHp && hasList, "t の子（hp / list）が見える");
    CHECK(ev1.ok && ev1.value == "32", "式の評価 x*2+up = 32");
    CHECK(ev2.ok, "代入文を評価できる");
    CHECK(!ev3.ok && !ev3.error.empty(), "評価のエラーが返る（止まらない）");
    CHECK(e.Num("total") == 99.0, "評価で書き戻した x=99 が実行に反映される（total = 99）");
    CHECK(!d.IsStopped(), "続行後は止まっていない");
    CHECK(e.host.resumed == 1 && !e.host.lastAborted, "OnResumed が呼ばれる");
}

static void TestConditionAndHitCount()
{
    Env e;
    Debugger& d = Debugger::Instance();
    Breakpoint b; b.file = "test/script.lua"; b.line = 3; b.condition = "a == 3";
    d.SetBreakpoints("test/script.lua", { b });
    e.host.onStop = [&](Debugger& dbg, const StopInfo&) { dbg.Continue(); };
    const char* code =
        "local function f(a)\n"
        "  local s = a\n"
        "  return s\n"       // 3
        "end\n"
        "for i = 1, 5 do f(i) end\n";
    CHECK(e.Run(code).empty(), "実行できる");
    CHECK(e.host.stops == 1, "条件 a == 3 のときだけ 1 回止まる");

    Env e2;
    Breakpoint c; c.file = "test/script.lua"; c.line = 3; c.hitCount = 4;
    Debugger::Instance().SetBreakpoints("test/script.lua", { c });
    int args[8] = {}; int n = 0;
    e2.host.onStop = [&](Debugger& dbg, const StopInfo&) {
        const std::vector<Variable> l = dbg.Locals(0);
        if (const Variable* a = FindVar(l, "a")) args[n++] = std::atoi(a->value.c_str());
        dbg.Continue();
    };
    CHECK(e2.Run(code).empty(), "実行できる");
    CHECK(e2.host.stops == 2 && args[0] == 4 && args[1] == 5, "ヒット回数 4 = 4 回目以降（a=4, 5）で止まる");

    Env e3;
    Breakpoint bad; bad.file = "test/script.lua"; bad.line = 3; bad.condition = "((";
    Debugger::Instance().SetBreakpoints("test/script.lua", { bad });
    e3.host.onStop = [&](Debugger& dbg, const StopInfo&) { dbg.Continue(); };
    CHECK(e3.Run(code).empty(), "条件式が壊れていても実行は続く");
    CHECK(e3.host.stops >= 1 && !e3.host.lastStop.message.empty(), "壊れた条件式は止まってエラーを知らせる");
}

static void TestStepping()
{
    const char* code =
        "local function inner()\n"     // 1
        "  local a = 1\n"               // 2
        "  return a\n"                  // 3
        "end\n"                         // 4
        "local function outer()\n"      // 5
        "  local r = inner()\n"         // 6
        "  r = r + 1\n"                 // 7
        "  return r\n"                  // 8
        "end\n"                         // 9
        "outer()\n"                     // 10
        "done = true\n";                // 11
    {   // オーバー: inner の中に入らず 7 行目へ
        Env e;
        Debugger& d = Debugger::Instance();
        d.ToggleBreakpoint("test/script.lua", 6);
        std::vector<int> lines;
        e.host.onStop = [&](Debugger& dbg, const StopInfo& s) {
            lines.push_back(s.line);
            if (lines.size() < 3) dbg.StepOver(); else dbg.Continue();
        };
        CHECK(e.Run(code).empty(), "実行できる");
        CHECK(lines.size() == 3 && lines[0] == 6 && lines[1] == 7 && lines[2] == 8, "ステップオーバー 6 → 7 → 8");
        CHECK(e.host.lastStop.reason == StopReason::Step, "理由はステップ");
    }
    {   // イン: inner の 2 行目へ
        Env e;
        Debugger::Instance().ToggleBreakpoint("test/script.lua", 6);
        std::vector<int> lines;
        e.host.onStop = [&](Debugger& dbg, const StopInfo& s) {
            lines.push_back(s.line);
            if (lines.size() < 2) dbg.StepIn(); else dbg.Continue();
        };
        e.Run(code);
        CHECK(lines.size() == 2 && lines[1] == 2, "ステップインで inner の 2 行目へ入る");
    }
    {   // アウト: inner の中から outer の 7 行目へ
        Env e;
        Debugger::Instance().ToggleBreakpoint("test/script.lua", 2);
        std::vector<int> lines;
        e.host.onStop = [&](Debugger& dbg, const StopInfo& s) {
            lines.push_back(s.line);
            if (lines.size() < 2) dbg.StepOut(); else dbg.Continue();
        };
        e.Run(code);
        CHECK(lines.size() == 2 && lines[1] == 7, "ステップアウトで呼び出し元の次の行（7）へ戻る");
    }
    {   // 続行後はフックが外れる
        Env e;
        Debugger::Instance().ToggleBreakpoint("test/script.lua", 6);
        e.host.onStop = [&](Debugger& dbg, const StopInfo&) { dbg.StepOver(); };
        e.host.pumpGuard = 0;
        int count = 0;
        e.host.onStop = [&](Debugger& dbg, const StopInfo&) { if (++count < 2) dbg.StepOver(); else dbg.Continue(); };
        e.Run(code);
        Debugger::Instance().RemoveBreakpoint("test/script.lua", 6);
        CHECK(!Debugger::Instance().HookInstalled(), "ブレークポイントを全部外して続行するとフックは張られない");
    }
}

static void TestCoroutine()
{
    Env e;
    Debugger::Instance().ToggleBreakpoint("test/co.lua", 3);
    std::string fn;
    e.host.onStop = [&](Debugger& dbg, const StopInfo&) {
        const std::vector<FrameInfo> st = dbg.Stack();
        if (!st.empty()) fn = st[0].name;
        dbg.Continue();
    };
    const char* code =
        "local co = coroutine.create(function(a)\n"
        "  local b = a + 1\n"
        "  local c = b * 2\n"        // 3
        "  return c\n"
        "end)\n"
        "ok, res = coroutine.resume(co, 4)\n";
    CHECK(e.Run(code, "@test/co.lua").empty(), "実行できる");
    CHECK(e.host.stops == 1, "コルーチンの中のブレークポイントで止まる");
    CHECK(e.Num("res") == 10.0, "続行後にコルーチンが最後まで走る");
}

static void TestErrorStop()
{
    {
        Env e;
        std::vector<FrameInfo> st;
        std::vector<Variable> locals;
        e.host.onStop = [&](Debugger& dbg, const StopInfo&) { st = dbg.Stack(); locals = dbg.Locals(0); dbg.Continue(); };
        const char* code =
            "local function bad(v)\n"
            "  local keep = v * 2\n"
            "  error('boom ' .. keep)\n"     // 3
            "end\n"
            "bad(21)\n";
        const std::string err = e.Run(code);
        CHECK(!err.empty() && err.find("boom 42") != std::string::npos, "エラー文は呼び出し元へも返る（traceback つき）");
        CHECK(e.host.stops == 1 && e.host.lastStop.reason == StopReason::Error, "エラーで止まる");
        CHECK(e.host.lastStop.message.find("boom 42") != std::string::npos, "停止情報にエラー文");
        CHECK(e.host.lastStop.line == 3 && e.host.lastStop.file == "test/script.lua", "止まった位置は error を呼んだ行（C 関数は飛ばす）");
        CHECK(!st.empty() && st[0].name == "bad" && st[0].isLua, "スタックの先頭は例外を起こした関数");
        CHECK(FindVar(locals, "keep") && FindVar(locals, "keep")->value == "42", "例外位置のローカルが見える");
    }
    {   // break-on-error を切ると止まらない
        Env e;
        Debugger::Instance().SetBreakOnError(false);
        const std::string err = e.Run("error('x')");
        CHECK(!err.empty() && e.host.stops == 0, "break-on-error OFF では止まらない");
    }
    {   // 握りつぶされるエラー（pcall）では止まらない
        Env e;
        const std::string err = e.Run("local ok = pcall(function() error('swallowed') end)\nassert(not ok)");
        CHECK(err.empty() && e.host.stops == 0, "pcall で握りつぶされるエラーでは止まらない");
    }
    {   // 同じエラーは 1 回だけ止める
        Env e;
        e.host.onStop = [&](Debugger& dbg, const StopInfo&) { dbg.Continue(); };
        e.Run("error('again')");
        e.Run("\nerror('again')");
        CHECK(e.host.stops == 2, "別の位置（同じ文言でも行が違えば別）なら止まる");
        Env f;
        f.host.onStop = [&](Debugger& dbg, const StopInfo&) { dbg.Continue(); };
        for (int i = 0; i < 3; ++i) f.Run("local function g() error('same') end\ng()");
        CHECK(f.host.stops == 1, "同じエラー（位置・文言）の繰り返しは 1 回だけ止まる");
    }
}

static void TestPauseRequest()
{
    Env e;
    Debugger& d = Debugger::Instance();
    d.Pause();
    CHECK(d.HookInstalled(), "一時停止の要求でフックが張られる");
    e.host.onStop = [&](Debugger& dbg, const StopInfo&) { dbg.Continue(); };
    e.Run("local a = 1\nlocal b = 2\n");
    CHECK(e.host.stops == 1 && e.host.lastStop.reason == StopReason::Pause, "次の 1 行で止まる（Pause）");
    CHECK(!d.HookInstalled(), "止まって続行するとフックは外れる");
}

static void TestBudgetClockPaused()
{
    Env e;
    scriptbudget::SetLimitMs(300);
    Debugger::Instance().ToggleBreakpoint("test/script.lua", 2);
    e.host.onStop = [&](Debugger& dbg, const StopInfo&) {
        std::this_thread::sleep_for(std::chrono::milliseconds(900));   // 上限（300ms）の 3 倍止まる
        dbg.Continue();
    };
    const std::string err = e.Run("local a = 1\nlocal b = 2\nok = true\n");
    scriptbudget::SetLimitMs(scriptbudget::kDefaultLimitMs);
    CHECK(err.empty(), "止まっている間は上限の時計が止まる（中断されない）");
    lua_getglobal(e.L, "ok");
    CHECK(lua_toboolean(e.L, -1) != 0, "最後まで実行された");
    lua_pop(e.L, 1);
    CHECK(scriptbudget::PausedNs() > 800LL * 1000 * 1000, "止まっていた時間が記録される");
}

static void TestAbort()
{
    Env e;
    Debugger::Instance().ToggleBreakpoint("test/script.lua", 2);
    e.host.abortOnPump = true;
    const std::string err = e.Run("local a = 1\nlocal b = 2\nafter = 1\nafter = 2\n");
    CHECK(!err.empty(), "打ち切ると実行中の Lua はエラーで戻る");
    CHECK(e.host.lastAborted, "OnResumed(aborted=true)");
    CHECK(e.Num("after") == 0.0, "打ち切り後の行は実行されない");
    // 次の呼び出し（新しい Guard）は普通に動く
    Debugger::Instance().RemoveBreakpoint("test/script.lua", 2);
    e.host.abortOnPump = false;
    CHECK(e.Run("fine = 7").empty() && e.Num("fine") == 7.0, "打ち切りの後も次の呼び出しは動く");
    CHECK(!scriptbudget::Aborting(), "強制中断は Guard の終わりで解除される");
}

static void TestCannotStop()
{
    Env e;
    e.host.canStop = false;
    Debugger::Instance().ToggleBreakpoint("test/script.lua", 2);
    const std::string err = e.Run("local a = 1\nlocal b = 2\nok = 5\n");
    CHECK(err.empty() && e.host.stops == 0 && e.Num("ok") == 5.0, "止まれない状態（CanStop=false）では無視して走り続ける");
}

static void TestNoHookWhenUnused()
{
    Env e;
    CHECK(!Debugger::Instance().HookInstalled(), "何も設定していなければフックは張られない");
    CHECK(lua_gethook(e.L) == nullptr, "lua_gethook も null");
    Debugger::Instance().ToggleBreakpoint("a.lua", 1);
    CHECK(lua_gethook(e.L) != nullptr, "ブレークポイントを置くとフックが張られる");
    Debugger::Instance().ClearBreakpoints();
    CHECK(lua_gethook(e.L) == nullptr, "全部外すとフックも外れる");
}

static void TestSettingsRoundTrip()
{
    Env e;
    Debugger& d = Debugger::Instance();
    Breakpoint b; b.file = "components\\Door.lua"; b.line = 12; b.condition = "hp < 3"; b.hitCount = 2;
    d.SetBreakpoints("components/Door.lua", { b });
    d.AddWatch("self.hp");
    d.SetBreakOnError(false);

    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "dbg_lua_test_settings";
    std::filesystem::remove_all(dir);
    const std::string path = SettingsPathFor(dir.string());
    CHECK(SaveSettings(d, path), "保存できる");
    d.ResetForTest();
    CHECK(d.Breakpoints().empty(), "リセットで空");
    CHECK(LoadSettings(d, path), "読み込める");
    CHECK(d.Breakpoints().size() == 1 && d.Breakpoints()[0].file == "components/Door.lua"
          && d.Breakpoints()[0].line == 12 && d.Breakpoints()[0].condition == "hp < 3" && d.Breakpoints()[0].hitCount == 2,
          "ブレークポイントが復元される");
    CHECK(d.Watches().size() == 1 && d.Watches()[0] == "self.hp", "ウォッチが復元される");
    CHECK(!d.BreakOnError(), "break-on-error が復元される");

    // 壊れたファイルは読めない（既存の設定は変えない）
    {
        std::ofstream(path, std::ios::binary | std::ios::trunc) << "{ broken";
    }
    CHECK(!LoadSettings(d, path) && d.Breakpoints().size() == 1, "壊れたファイルは無視される");
    CHECK(!LoadSettings(d, (dir / "nothing.json").string()), "存在しないファイルは false");
    std::filesystem::remove_all(dir);
}

static void TestFileMatch()
{
    CHECK(FileMatches("components/Door.lua", "components/Door.lua"), "完全一致");
    CHECK(FileMatches("Door.lua", "components/Door.lua"), "末尾一致（短い側）");
    CHECK(FileMatches("assets/components/Door.lua", "components/Door.lua"), "末尾一致（長い側）");
    CHECK(FileMatches("components\\door.LUA", "@components/Door.lua"), "区切りと大文字小文字を無視する");
    CHECK(!FileMatches("oor.lua", "components/Door.lua"), "ファイル名の途中からは一致しない");
    CHECK(!FileMatches("", "a.lua"), "空は一致しない");
}

// 張ったときの遅さ（参考値。失敗にはしない）
static void BenchHook()
{
    const char* code =
        "local s = 0\n"
        "for i = 1, 3000000 do\n"
        "  s = s + i % 7\n"
        "end\n"
        "result = s\n";
    double base = 0, bpOther = 0, bpFalse = 0;
    {
        Env e;
        const double t = Now();
        e.Run(code);
        base = Now() - t;
    }
    {
        Env e;   // 別ファイルの行（早見表で行番号が当たってもファイル名で捨てる）
        Debugger::Instance().ToggleBreakpoint("other/file.lua", 3);
        const double t = Now();
        e.Run(code);
        bpOther = Now() - t;
    }
    {
        Env e;   // 同じ行に条件が偽のブレークポイント（毎行 評価する最悪ケース）
        Breakpoint b; b.file = "test/script.lua"; b.line = 3; b.condition = "i < 0";
        Debugger::Instance().SetBreakpoints("test/script.lua", { b });
        const double t = Now();
        e.Run(code);
        bpFalse = Now() - t;
    }
    std::printf("[bench] 300 万行のループ: フック無し %.1f ms / ブレークポイント有（別ファイルの行）%.1f ms (x%.2f) / 条件が毎回偽 %.1f ms (x%.1f)\n",
                base * 1000, bpOther * 1000, bpOther / base, bpFalse * 1000, bpFalse / base);
}

int main()
{
    TestFileMatch();
    TestNoHookWhenUnused();
    TestBreakpointAndInspect();
    TestConditionAndHitCount();
    TestStepping();
    TestCoroutine();
    TestErrorStop();
    TestPauseRequest();
    TestBudgetClockPaused();
    TestAbort();
    TestCannotStop();
    TestSettingsRoundTrip();
    BenchHook();

    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
