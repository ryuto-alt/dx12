// ScriptEngine をヘッドレス（GPU 無し）で動かして、Lua のゲームロジックまわりの黙って壊れる所を守るテスト。
// 足場は tests/lua_game_fixture.h（LuaGameHost）。docs/LUA_POWERUP_PLAN.md §4.1 L1-0 / L1-B / L1-C。
//
//  P-01 game.lua の OnStart で張った購読・タイマー・タスクが Play 開始直後に消えない
//  P-02 エラー位置がファイル名（components/Foo.lua:N:）になる
//  P-03 コンポーネントのリロード / 削除 / 無効化で、購読・タイマー・タスクが二重にならない・残らない

#include "lua_game_fixture.h"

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

#define CHECK_EQ_STR(actual, expected, msg)                                    \
    do {                                                                       \
        ++g_checks;                                                            \
        const std::string a_ = (actual);                                       \
        const std::string e_ = (expected);                                     \
        if (a_ != e_) {                                                        \
            std::printf("FAIL: %s: got \"%s\" want \"%s\" (%s:%d)\n", (msg),   \
                        a_.c_str(), e_.c_str(), __FILE__, __LINE__);           \
            ++g_failed;                                                        \
        }                                                                      \
    } while (0)

namespace
{
std::string N(LuaGameHost& h, const char* field)
{
    return h.Eval(std::string("return hits.") + field);
}

// P-01: game.lua の OnStart で張ったものが Play 開始から動く
void GameLuaOnStartSubscriptionsSurvive()
{
    LuaGameHost h;
    h.LoadGameLua(
        "hits = { ev = 0, tm = 0, tk = 0, ev2 = 0 }\n"
        "function OnStart()\n"
        "  events:on('x', function() hits.ev = hits.ev + 1 end)\n"
        "  time.after(0.1, function() hits.tm = hits.tm + 1 end)\n"
        "  task.spawn(function() wait(0.05); hits.tk = hits.tk + 1 end)\n"
        "end\n");
    h.Play();
    h.Eval("events:emit('x')");
    h.Step(10);
    CHECK_EQ_STR(N(h, "ev"), "1", "game.lua OnStart の events:on が生きている");
    CHECK_EQ_STR(N(h, "tm"), "1", "game.lua OnStart の time.after が生きている");
    CHECK_EQ_STR(N(h, "tk"), "1", "game.lua OnStart の task.spawn が生きている");
}

// P-03: リロードしても購読が二重にならない
void ComponentReloadDoesNotDuplicateSubscriptions()
{
    LuaGameHost h;
    h.LoadGameLua("hits = { n = 0 }\n");
    Entity e = h.AddEntity("Foo");
    h.Attach(e, "components/Foo.lua",
        "function OnStart(self)\n"
        "  events:on('x', function() hits.n = hits.n + 1 end)\n"
        "end\n");
    h.Play();
    h.Step(1);
    h.Engine().ReloadAllScripts();
    h.Step(1);
    h.Eval("events:emit('x')");
    CHECK_EQ_STR(N(h, "n"), "1", "リロード後も購読は 1 つだけ");
}

// P-02: 実行時エラーの位置がファイル名になる
void ErrorMessageContainsScriptPath()
{
    LuaGameHost h;
    h.LoadGameLua("hits = { n = 0 }\n");
    Entity e = h.AddEntity("Foo");
    h.Attach(e, "components/Foo.lua",
        "function OnUpdate(self, dt)\n"
        "  error('boom')\n"
        "end\n");
    h.Play();
    h.Step(1);
    const auto errs = h.Engine().CollectScriptErrors();
    CHECK(errs.size() == 1, "OnUpdate のエラーが 1 件取れる");
    if (!errs.empty())
    {
        const std::string& m = errs[0].message;
        CHECK(m.find("components/Foo.lua:2:") != std::string::npos, "エラー位置が components/Foo.lua:2: で出る");
        CHECK(m.find("[string") == std::string::npos, "[string \"...\"] 形式が残っていない");
    }
}

// P-02: game.lua のエラーも scripts/game.lua:N: で出る（ロード時エラーと OnStart のエラー）
void GameLuaErrorContainsScriptPath()
{
    {
        LuaGameHost h;
        h.LoadGameLua("x = 1\nerror('load boom')\n");
        h.Play();
        const std::string m = h.Engine().GetLastError();
        CHECK(m.find("scripts/game.lua:2:") != std::string::npos, "game.lua のロード時エラーが scripts/game.lua:2: で出る");
        CHECK(m.find("[string") == std::string::npos, "game.lua: [string \"...\"] 形式が残っていない");
    }
    {
        LuaGameHost h;
        h.LoadGameLua("function OnStart()\n  error('start boom')\nend\n");
        h.Play();
        const std::string m = h.Engine().GetLastError();
        CHECK(m.find("scripts/game.lua:2:") != std::string::npos, "game.lua の OnStart エラーが scripts/game.lua:2: で出る");
    }
}

// E-03: scene:remove(e) で、そのエンティティのコンポーネントが張った購読・タイマー・タスクが止まる + OnDestroy が 1 回呼ばれる
void RemovedEntityTimersStop()
{
    LuaGameHost h;
    h.LoadGameLua("hits = { timer = 0, task = 0, ev = 0, destroyed = 0 }\n");
    Entity e = h.AddEntity("Foo");
    h.Attach(e, "components/Foo.lua",
        "function OnStart(self)\n"
        "  time.every(0.1, function() hits.timer = hits.timer + 1 end)\n"
        "  task.spawn(function() while true do wait(0.1); hits.task = hits.task + 1 end end)\n"
        "  events:on('x', function() hits.ev = hits.ev + 1 end)\n"
        "end\n"
        "function OnDestroy(self) hits.destroyed = hits.destroyed + 1 end\n");
    h.Play();
    h.Step(30);
    const std::string t0 = N(h, "timer"), k0 = N(h, "task");
    CHECK(t0 != "0", "削除前: タイマーが動いている");
    CHECK(k0 != "0", "削除前: タスクが動いている");
    h.Eval("events:emit('x')");
    CHECK_EQ_STR(N(h, "ev"), "1", "削除前: 購読が動いている");

    h.Eval("scene:remove(scene:findEntity('Foo'))");
    CHECK_EQ_STR(N(h, "destroyed"), "1", "削除で OnDestroy が 1 回呼ばれる");
    h.Step(30);
    CHECK_EQ_STR(N(h, "timer"), t0, "削除後: タイマーが止まる");
    CHECK_EQ_STR(N(h, "task"), k0, "削除後: タスクが止まる");
    h.Eval("events:emit('x')");
    CHECK_EQ_STR(N(h, "ev"), "1", "削除後: 購読が外れる");
}

// E-03: enabled=false の間は所有タイマー・タスクが進まず、有効に戻すと再開する
void DisabledScriptPausesOwnedTimers()
{
    LuaGameHost h;
    h.LoadGameLua("hits = { timer = 0, task = 0 }\n");
    Entity e = h.AddEntity("Foo");
    h.Attach(e, "components/Foo.lua",
        "function OnStart(self)\n"
        "  time.every(0.1, function() hits.timer = hits.timer + 1 end)\n"
        "  task.spawn(function() while true do wait(0.1); hits.task = hits.task + 1 end end)\n"
        "end\n");
    h.Play();
    h.Step(30);
    auto& ls = h.GetScene().GetRegistry().get<LuaScript>(e.GetHandle());
    ls.enabled = false;
    const std::string t0 = N(h, "timer"), k0 = N(h, "task");
    CHECK(t0 != "0" && k0 != "0", "無効化前: 動いている");
    h.Step(60);
    CHECK_EQ_STR(N(h, "timer"), t0, "無効の間: タイマーは進まない");
    CHECK_EQ_STR(N(h, "task"), k0, "無効の間: タスクは進まない");
    ls.enabled = true;
    h.Step(30);
    CHECK(N(h, "timer") != t0, "有効に戻すとタイマーが再開する");
    CHECK(N(h, "task") != k0, "有効に戻すとタスクが再開する");
}

// E-03: opts.global=true のタイマーと、game.lua のタイマー・購読は所有者なし（エンティティが消えても残る）
void GlobalTimersAreNotOwned()
{
    LuaGameHost h;
    h.LoadGameLua(
        "hits = { g = 0, game = 0, gev = 0, gtask = 0, owned = 0 }\n"
        "function OnStart()\n"
        "  time.every(0.1, function() hits.game = hits.game + 1 end)\n"
        "end\n");
    Entity e = h.AddEntity("Foo");
    h.Attach(e, "components/Foo.lua",
        "function OnStart(self)\n"
        "  time.every(0.1, function() hits.g = hits.g + 1 end, { global = true })\n"
        "  time.every(0.1, function() hits.owned = hits.owned + 1 end)\n"
        "  events:on('x', function() hits.gev = hits.gev + 1 end, { global = true })\n"
        "  task.spawnGlobal(function() while true do wait(0.1); hits.gtask = hits.gtask + 1 end end)\n"
        "end\n");
    h.Play();
    h.Step(30);
    h.Eval("scene:remove(scene:findEntity('Foo'))");
    const std::string g0 = N(h, "g"), game0 = N(h, "game"), gt0 = N(h, "gtask"), o0 = N(h, "owned");
    h.Step(30);
    CHECK(N(h, "g") != g0, "opts.global のタイマーは削除後も動く");
    CHECK(N(h, "game") != game0, "game.lua のタイマーは動く");
    CHECK(N(h, "gtask") != gt0, "task.spawnGlobal は削除後も動く");
    CHECK_EQ_STR(N(h, "owned"), o0, "所有されたタイマーは止まる");
    h.Eval("events:emit('x')");
    CHECK_EQ_STR(N(h, "gev"), "1", "opts.global の購読は削除後も動く");
}

// E-03: リロードで旧 env のタイマー・タスクが残らず（二重にならず）、OnDestroy が旧 self で 1 回呼ばれる。
// Play 停止でも OnDestroy が呼ばれ、所有物が消える。
void ReloadReleasesTimersAndCallsOnDestroy()
{
    LuaGameHost h;
    h.LoadGameLua("hits = { timer = 0, task = 0, destroyed = 0 }\n");
    Entity e = h.AddEntity("Foo");
    h.Attach(e, "components/Foo.lua",
        "function OnStart(self)\n"
        "  self.tag = 'old'\n"
        "  time.every(0.1, function() hits.timer = hits.timer + 1 end)\n"
        "  task.spawn(function() while true do wait(0.1); hits.task = hits.task + 1 end end)\n"
        "end\n"
        "function OnDestroy(self) hits.destroyed = hits.destroyed + 1; hits.tag = self.tag end\n");
    h.Play();
    h.Step(1);
    h.Engine().ReloadAllScripts();
    CHECK_EQ_STR(N(h, "destroyed"), "1", "リロードで OnDestroy が呼ばれる");
    CHECK_EQ_STR(N(h, "tag"), "old", "OnDestroy には旧 self が渡る");
    h.Step(1);   // 再構築（OnStart）
    h.Eval("hits.timer = 0; hits.task = 0");
    h.Step(60);   // 1 秒（60 * 1/60）
    const int timer = std::atoi(N(h, "timer").c_str());
    const int task  = std::atoi(N(h, "task").c_str());
    CHECK(timer >= 9 && timer <= 11, "リロード後のタイマーは 1 秒に約 10 回（二重なら 20）");
    CHECK(task >= 9 && task <= 11, "リロード後のタスクは 1 秒に約 10 回（二重なら 20）");

    h.Engine().OnPlayStop();
    CHECK_EQ_STR(N(h, "destroyed"), "2", "Play 停止で OnDestroy が呼ばれる");
    // （停止後に Step すると UpdateAttachedScripts が OnStart から作り直してしまうので、残数を直接見る）
    CHECK_EQ_STR(h.Eval("local n = 0; for _ in pairs(time._timers) do n = n + 1 end; return n"), "0",
                 "Play 停止後: タイマーが残らない");
    CHECK_EQ_STR(h.Eval("return task.count()"), "0", "Play 停止後: タスクが残らない");
}

// E-03: OnDestroy の中で自分を scene:remove しても無限再帰せず、OnDestroy は 1 回だけ
void OnDestroyIsNotReentrant()
{
    LuaGameHost h;
    h.LoadGameLua("hits = { destroyed = 0 }\n");
    Entity e = h.AddEntity("Foo");
    h.Attach(e, "components/Foo.lua",
        "function OnDestroy(self)\n"
        "  hits.destroyed = hits.destroyed + 1\n"
        "  scene:remove(scene:findEntity('Foo'))\n"
        "end\n");
    h.Play();
    h.Step(1);
    h.Eval("scene:remove(scene:findEntity('Foo'))");
    CHECK_EQ_STR(N(h, "destroyed"), "1", "OnDestroy は 1 回だけ（再入しない）");
}
} // namespace

int main()
{
    GameLuaOnStartSubscriptionsSurvive();
    ComponentReloadDoesNotDuplicateSubscriptions();
    ErrorMessageContainsScriptPath();
    GameLuaErrorContainsScriptPath();
    RemovedEntityTimersStop();
    DisabledScriptPausesOwnedTimers();
    GlobalTimersAreNotOwned();
    ReloadReleasesTimersAndCallsOnDestroy();
    OnDestroyIsNotReentrant();

    if (g_failed == 0) std::printf("LuaGameTests: %d checks passed\n", g_checks);
    else               std::printf("LuaGameTests: %d / %d FAILED\n", g_failed, g_checks);
    return g_failed == 0 ? 0 : 1;
}
