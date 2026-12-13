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
        if (a_ != (expected)) {                                                \
            std::printf("FAIL: %s: got \"%s\" want \"%s\" (%s:%d)\n", (msg),   \
                        a_.c_str(), (expected), __FILE__, __LINE__);           \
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
} // namespace

int main()
{
    GameLuaOnStartSubscriptionsSurvive();
    ComponentReloadDoesNotDuplicateSubscriptions();
    ErrorMessageContainsScriptPath();
    GameLuaErrorContainsScriptPath();

    if (g_failed == 0) std::printf("LuaGameTests: %d checks passed\n", g_checks);
    else               std::printf("LuaGameTests: %d / %d FAILED\n", g_failed, g_checks);
    return g_failed == 0 ? 0 : 1;
}
