// エラー体験（docs/LUA_POWERUP_PLAN.md E-10）のヘッドレステスト。足場は tests/lua_game_fixture.h（LuaGameHost）。
//
//  - get_script_errors の元になる CollectScriptErrors が file / line / stack を返す
//  - task.spawn / time.after のエラーに traceback がつき、所有者のスクリプト名つきで AsyncErrors に残る
//  - イベントハンドラのエラーが購読したスクリプトの名前で残る
//  - game.lua の OnUpdate は 1 回エラーを出したら止まり、game.lua を作り直す（保存）と再開する

#include "lua_game_fixture.h"
#include "ecs/components/LuaScript.h"

#include <cstdio>
#include <string>

using namespace dx12e;
using dx12e::test::LuaGameHost;

static int g_failed = 0;
static int g_checks = 0;

#define CHECK(cond, msg)                                                       \
    do {                                                                       \
        ++g_checks;                                                            \
        if (!(cond)) {                                                         \
            std::printf("FAIL: %s (%s:%d)\n", (msg), __FILE__, __LINE__);      \
            ++g_failed;                                                        \
        }                                                                      \
    } while (0)

namespace
{
bool Has(const std::string& s, const char* sub) { return s.find(sub) != std::string::npos; }

void ComponentErrorHasFileLineStack()
{
    LuaGameHost h;
    h.LoadGameLua("x = 1\n");
    Entity e = h.AddEntity("Foo");
    h.Attach(e, "components/Foo.lua",
        "local function inner()\n"
        "  error('boom')\n"
        "end\n"
        "function OnUpdate(self, dt)\n"
        "  inner()\n"
        "end\n");
    h.Play();
    h.Step(1);
    const auto errs = h.Engine().CollectScriptErrors();
    CHECK(errs.size() == 1, "コンポーネントのエラーが 1 件");
    if (errs.empty()) return;
    CHECK(errs[0].file == "components/Foo.lua", "file が components/Foo.lua");
    CHECK(errs[0].line == 2, "line が error() を呼んだ 2 行目");
    CHECK(!errs[0].stack.empty(), "stack（traceback）が入る");
    bool sawOuter = false;
    for (const auto& s : errs[0].stack) if (Has(s, "components/Foo.lua:5")) sawOuter = true;
    CHECK(sawOuter, "stack に呼び出し元（5 行目）が入る");
}

void TaskErrorHasTraceback()
{
    LuaGameHost h;
    h.LoadGameLua("x = 1\n");
    Entity e = h.AddEntity("Foo");
    h.Attach(e, "components/Foo.lua",
        "function OnStart(self)\n"
        "  task.spawn(function()\n"
        "    wait(0.02)\n"
        "    error('task boom')\n"
        "  end)\n"
        "end\n");
    h.Play();
    h.Step(10);
    const auto& as = h.Engine().AsyncErrors();
    CHECK(as.size() == 1, "task のエラーが 1 件");
    if (as.empty()) return;
    CHECK(as[0].kind == "task", "kind が task");
    CHECK(as[0].script == "components/Foo.lua", "所有者のスクリプト名が付く");
    CHECK(Has(as[0].message, "components/Foo.lua:4:"), "メッセージの位置が components/Foo.lua:4:");
    CHECK(Has(as[0].message, "stack traceback"), "traceback が付く");
    // エラーになったタスクは消え、コンポーネント自体は止まらない
    CHECK(h.Engine().CollectScriptErrors().empty(), "task のエラーではコンポーネントは止まらない");
}

void TimerErrorHasTraceback()
{
    LuaGameHost h;
    h.LoadGameLua("x = 1\n");
    Entity e = h.AddEntity("Foo");
    h.Attach(e, "components/Foo.lua",
        "function OnStart(self)\n"
        "  time.after(0.02, function()\n"
        "    error('timer boom')\n"
        "  end)\n"
        "end\n");
    h.Play();
    h.Step(10);
    const auto& as = h.Engine().AsyncErrors();
    CHECK(as.size() == 1, "timer のエラーが 1 件");
    if (as.empty()) return;
    CHECK(as[0].kind == "timer", "kind が timer");
    CHECK(Has(as[0].message, "components/Foo.lua:3:"), "位置が components/Foo.lua:3:");
    CHECK(Has(as[0].message, "stack traceback"), "traceback が付く");
}

void EventHandlerErrorRecorded()
{
    LuaGameHost h;
    h.LoadGameLua("x = 1\n");
    Entity e = h.AddEntity("Foo");
    h.Attach(e, "components/Foo.lua",
        "function OnStart(self)\n"
        "  events:on('hit', function() error('ev boom') end)\n"
        "end\n");
    h.Play();
    h.Step(1);
    h.Eval("events:emit('hit')");
    h.Step(1);
    const auto& as = h.Engine().AsyncErrors();
    CHECK(as.size() == 1, "イベントハンドラのエラーが 1 件");
    if (as.empty()) return;
    CHECK(as[0].kind == "event", "kind が event");
    CHECK(as[0].script == "components/Foo.lua", "購読したスクリプトの名前が付く");
    CHECK(Has(as[0].message, "hit"), "イベント名が入る");
    CHECK(Has(as[0].message, "components/Foo.lua:2:"), "位置が入る");
}

void GlobalOnUpdateStopsAfterFirstError()
{
    LuaGameHost h;
    h.LoadGameLua(
        "calls = 0\n"
        "function OnUpdate(dt)\n"
        "  calls = calls + 1\n"
        "  error('update boom')\n"
        "end\n");
    h.Play();
    h.Step(30);
    CHECK(h.Eval("return calls") == "1", "OnUpdate は 1 回エラーを出したら止まる（30 フレーム回しても 1 回）");
    CHECK(h.Engine().IsGlobalUpdateStopped(), "止めた状態が見える");
    CHECK(Has(h.Engine().GetLastError(), "scripts/game.lua:4:"), "エラーは scripts/game.lua:4: で残る");
    CHECK(Has(h.Engine().GlobalUpdateError(), "scripts/game.lua:4:"), "止めた理由は GlobalUpdateError に別に残る");

    // game.lua を保存し直した（= Play し直す。実機では Shutdown→Initialize→再読込）と再開する
    h.LoadGameLua(
        "calls = 0\n"
        "function OnUpdate(dt)\n"
        "  calls = calls + 1\n"
        "end\n");
    h.Play();
    CHECK(!h.Engine().IsGlobalUpdateStopped(), "作り直すと止めた状態が戻る");
    h.Step(5);
    CHECK(h.Eval("return calls") == "5", "直した OnUpdate は毎フレーム動く");
}

void GlobalOnUpdateNormalKeepsRunning()
{
    LuaGameHost h;
    h.LoadGameLua("calls = 0\nfunction OnUpdate(dt)\n  calls = calls + 1\nend\n");
    h.Play();
    h.Step(12);
    CHECK(h.Eval("return calls") == "12", "エラーが無ければ毎フレーム動く");
    CHECK(!h.Engine().IsGlobalUpdateStopped(), "止まっていない");
}

// 高2: Door のように OnUpdate の中で自分を消すコンポーネント。Guard が名前を持ったまま破棄後に読まない（use-after-free しない）
void ComponentThatDestroysItselfInOnUpdate()
{
    LuaGameHost h;
    h.LoadGameLua("x = 1\n");
    Entity e = h.AddEntity("Door");
    h.Attach(e, "components/Door.lua",
        "function OnUpdate(self, dt)\n"
        "  scene:remove(scene:findEntity('Door'))\n"
        "end\n");
    h.Play();
    h.Step(3);
    CHECK(h.Eval("return tostring(scene:findEntity('Door'):isValid())") == "false", "OnUpdate の中で自分を消せる");
    CHECK(h.Eval("return 1") == "1", "消したあとも落ちない");
}

// 低14: GlobalError は game.lua だけ（コンポーネントのエラーで上書きされない）
void GlobalErrorIsOnlyFromGameLua()
{
    LuaGameHost h;
    h.LoadGameLua("function OnUpdate(dt) end\n");
    Entity e = h.AddEntity("Foo");
    h.Attach(e, "components/Foo.lua", "function OnUpdate(self, dt) error('comp boom') end\n");
    h.Play();
    h.Step(2);
    CHECK(h.Engine().GlobalError().empty(), "コンポーネントのエラーは globalError に混ざらない");
    const auto errs = h.Engine().CollectScriptErrors();
    CHECK(errs.size() == 1 && Has(errs[0].message, "comp boom"), "コンポーネントのエラーはコンポーネント側のエラーとして出る");
}

// 低10: スクリプトのパスは assets 相対だけ
void AttachRejectsAbsoluteScriptPath()
{
    LuaGameHost h;
    h.LoadGameLua("x = 1\n");
    Entity e = h.AddEntity("Foo");
    h.Engine().AttachScriptToEntity(e.GetHandle(), "C:/Windows/evil.lua");
    CHECK(!h.GetScene().GetRegistry().all_of<LuaScript>(e.GetHandle()), "絶対パスは付けない");
    CHECK(!h.Engine().GetLastError().empty(), "理由が GetLastError に出る");
    h.Engine().AttachScriptToEntity(e.GetHandle(), "../escape.lua");
    CHECK(!h.GetScene().GetRegistry().all_of<LuaScript>(e.GetHandle()), ".. を含むパスは付けない");
}

// 低16: __script_error / __co_traceback を Lua のグローバルとして見せない
void InternalHelpersAreNotGlobals()
{
    LuaGameHost h;
    h.LoadGameLua("x = 1\n");
    h.Play();
    CHECK(h.Eval("return tostring(__script_error) .. tostring(__co_traceback)") == "nilnil", "__script_error / __co_traceback は公開しない");
    // タスクのエラーはヘルパが隠れていても記録される
    h.Eval("task.spawn(function() error('task boom') end)");
    h.Step(2);
    CHECK(h.Engine().AsyncErrors().size() == 1, "task のエラーは記録される");
}
} // namespace

int main()
{
    ComponentThatDestroysItselfInOnUpdate();
    GlobalErrorIsOnlyFromGameLua();
    AttachRejectsAbsoluteScriptPath();
    InternalHelpersAreNotGlobals();
    ComponentErrorHasFileLineStack();
    TaskErrorHasTraceback();
    TimerErrorHasTraceback();
    EventHandlerErrorRecorded();
    GlobalOnUpdateStopsAfterFirstError();
    GlobalOnUpdateNormalKeepsRunning();

    if (g_failed == 0) std::printf("LuaErrorTests: %d checks passed\n", g_checks);
    else               std::printf("LuaErrorTests: %d / %d FAILED\n", g_failed, g_checks);
    return g_failed == 0 ? 0 : 1;
}
