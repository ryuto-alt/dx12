// ScriptEngine をヘッドレス（GPU 無し）で動かして、Lua のゲームロジックまわりの黙って壊れる所を守るテスト。
// 足場は tests/lua_game_fixture.h（LuaGameHost）。docs/LUA_POWERUP_PLAN.md §4.1 L1-0 / L1-B / L1-C。
//
//  P-01 game.lua の OnStart で張った購読・タイマー・タスクが Play 開始直後に消えない
//  P-02 エラー位置がファイル名（components/Foo.lua:N:）になる
//  P-03 コンポーネントのリロード / 削除 / 無効化で、購読・タイマー・タスクが二重にならない・残らない

#include "lua_game_fixture.h"
#include "ecs/components/LuaScript.h"

#include "scripting/ScriptBudget.h"

#include <cstdio>
#include <cstdlib>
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

// 4 つの LuaScript 持ちを置き、OnDestroy の中で「自分を消す」「別の LuaScript 持ちを消す」「別のエンティティへ
// コンポーネントを足す」を試す。クラッシュせず、全員の購読・タイマーが解除される。
const char* kFourScript =
    "function OnStart(self)\n"
    "  events:on('x', function() hits.ev = hits.ev + 1 end)\n"
    "  time.every(0.1, function() hits.t = hits.t + 1 end)\n"
    "end\n"
    "function OnDestroy(self)\n"
    "  hits.d = hits.d + 1\n"
    "  if self.name == 'E1' then scene:remove(scene:findEntity('E2')) end\n"      // 別の LuaScript 持ちを消す
    "  if self.name == 'E3' then\n"
    "    scene:remove(scene:findEntity('E3'))\n"                                  // 自分を消す
    "    scene:findEntity('E4'):addLight('point')\n"                              // 別のエンティティへコンポーネントを足す
    "  end\n"
    "end\n";

void FillFour(LuaGameHost& h)
{
    h.LoadGameLua("hits = { ev = 0, t = 0, d = 0 }\n");
    for (const char* n : { "E1", "E2", "E3", "E4" })
    {
        Entity e = h.AddEntity(n);
        h.Attach(e, "components/Four.lua", kFourScript);
    }
}

// E-03 / レビュー 1・2: scene:remove 経由の OnDestroy は「破棄の前」に走る。再入しても壊れない
void OnDestroyReentrancyIsSafe()
{
    LuaGameHost h;
    FillFour(h);
    h.Play();
    h.Step(1);
    h.Eval("events:emit('x')");
    h.Step(1);
    CHECK_EQ_STR(N(h, "ev"), "4", "削除前: 4 人とも購読している");

    h.Eval("scene:remove(scene:findEntity('E1'))");   // OnDestroy(E1) の中で E2 が消える
    h.Eval("scene:remove(scene:findEntity('E3'))");   // OnDestroy(E3) の中で自分を消し、E4 へ Light を足す
    h.Eval("scene:remove(scene:findEntity('E4'))");
    CHECK_EQ_STR(N(h, "d"), "4", "OnDestroy は各 1 回、計 4 回（E2 は E1 の OnDestroy の中で消えた）");
    CHECK(h.GetScene().GetRegistry().view<LuaScript>().size() == 0, "LuaScript 持ちは全員消えた");

    const std::string t0 = N(h, "t");
    h.Step(30);
    h.Eval("events:emit('x')");
    h.Step(1);
    CHECK_EQ_STR(N(h, "t"), t0, "全員のタイマーが解除されている");
    CHECK_EQ_STR(N(h, "ev"), "4", "全員の購読が解除されている");
}

// Play 停止でも同じ状況（OnDestroy の中で他人 / 自分を消す）で壊れず、全員解除される。
// ★ここで OnDestroy が 4 回数えられること = 一括呼び出しの途中で消された E2 は呼ばれない・E3 の二重呼びが無い
void OnPlayStopWithReentrantOnDestroy()
{
    LuaGameHost h;
    FillFour(h);
    h.Play();
    h.Step(1);
    h.Engine().OnPlayStop();
    CHECK_EQ_STR(N(h, "d"), "4", "Play 停止: OnDestroy が各 1 回（順序によらず、途中で消された E2 も二重に呼ばれない）");
    h.Eval("events:emit('x')");
    CHECK_EQ_STR(N(h, "ev"), "0", "Play 停止: 購読が全て外れる");
    CHECK_EQ_STR(h.Eval("local n = 0; for _ in pairs(time._timers) do n = n + 1 end; return n"), "0",
                 "Play 停止: タイマーが残らない");
}

// registry を直接 destroy した場合は OnDestroy は呼ばれないが、所有物は解除される（on_destroy の中でユーザーの Lua を走らせない）
void DirectDestroyReleasesWithoutOnDestroy()
{
    LuaGameHost h;
    h.LoadGameLua("hits = { ev = 0, t = 0, d = 0 }\n");
    Entity e = h.AddEntity("E1");
    h.Attach(e, "components/Four.lua", kFourScript);
    h.Play();
    h.Step(1);
    h.GetScene().GetRegistry().destroy(e.GetHandle());
    CHECK_EQ_STR(N(h, "d"), "0", "registry の直接 destroy では OnDestroy は呼ばれない");
    h.Eval("events:emit('x')");
    h.Step(30);
    CHECK_EQ_STR(N(h, "ev"), "0", "直接 destroy でも購読は外れる");
    CHECK_EQ_STR(N(h, "t"), "0", "直接 destroy でもタイマーは止まる");
}

// レビュー 3: ReloadAllScripts の最中に OnDestroy が別の LuaScript 持ちを消しても壊れない
void ReloadAllWithRemovingOnDestroy()
{
    LuaGameHost h;
    FillFour(h);
    h.Play();
    h.Step(1);
    const int n = h.Engine().ReloadAllScripts();
    CHECK(n >= 3 && n <= 4, "リロード対象は生きているものだけ（E1 が E2 を消した分は数えない）");
    h.Step(1);
    h.Eval("events:emit('x')");
    h.Step(1);
    CHECK(std::atoi(N(h, "ev").c_str()) <= 3, "E2/E3 が消えた後に動いているのは多くて 2 人");
}

// レビュー 4: 予算超過で中断されたタイマー / タスクの後に、所有者が残らない
void OwnerDoesNotLeakAfterBudgetTrip()
{
    scriptbudget::SetLimitMs(300);
    {
        LuaGameHost h;
        h.LoadGameLua("hits = { n = 0 }\n");
        Entity e = h.AddEntity("Foo");
        h.Attach(e, "components/Foo.lua",
            "function OnStart(self)\n"
            "  time.after(0.01, function() while true do end end)\n"
            "end\n");
        h.Play();
        h.Step(1);
        h.Step(2);   // タイマーが走って無限ループ → 予算超過で中断
        CHECK(h.Engine().DebugCurrentOwner() == entt::null, "タイマーの中断後に所有者が残らない");
        CHECK_EQ_STR(h.Eval("return 1 + 1"), "2", "中断後も Lua が使える");
    }
    {
        LuaGameHost h;
        h.LoadGameLua("hits = { n = 0 }\n");
        Entity e = h.AddEntity("Foo");
        h.Attach(e, "components/Foo.lua",
            "function OnStart(self)\n"
            "  task.spawn(function() wait(0.01); while true do end end)\n"
            "end\n");
        h.Play();
        h.Step(1);
        h.Step(2);
        CHECK(h.Engine().DebugCurrentOwner() == entt::null, "タスクの中断後に所有者が残らない");
    }
    scriptbudget::SetLimitMs(scriptbudget::kDefaultLimitMs);
}

// レビュー 5: LuaScript が丸ごと差し替わった（Play 中の Undo = emplace_or_replace）とき、旧 env の購読が残らない。
// patch（値の編集）では解除しない。
void ReplacedLuaScriptReleasesOldEnv()
{
    LuaGameHost h;
    h.LoadGameLua("hits = { ev = 0, t = 0, d = 0 }\n");
    Entity e = h.AddEntity("E1");
    h.Attach(e, "components/Four.lua", kFourScript);
    h.Play();
    h.Step(1);
    auto& reg = h.GetScene().GetRegistry();

    reg.patch<LuaScript>(e.GetHandle(), [](LuaScript& ls) { ls.enabled = true; });
    h.Eval("events:emit('x')");
    h.Step(1);
    CHECK_EQ_STR(N(h, "ev"), "1", "patch では購読を解除しない");

    LuaScript fresh;
    fresh.scriptPath = reg.get<LuaScript>(e.GetHandle()).scriptPath;
    reg.emplace_or_replace<LuaScript>(e.GetHandle(), std::move(fresh));
    h.Eval("events:emit('x')");
    CHECK_EQ_STR(N(h, "ev"), "1", "差し替え直後: 旧 env の購読は解除済み");
    h.Step(1);   // 新 env が OnStart から作り直される
    h.Eval("events:emit('x')");
    CHECK_EQ_STR(N(h, "ev"), "2", "差し替え後: 新しい env の購読だけが 1 つ動く（旧が残れば 3）");
    CHECK_EQ_STR(N(h, "d"), "0", "差し替えでは OnDestroy を呼ばない");
}

// レビュー 6: タイマーの fn の中で所有者が消えたら、同じフレームで回り続けない
void TimerLoopStopsWhenOwnerRemovedInsideFn()
{
    LuaGameHost h;
    h.LoadGameLua("hits = { n = 0 }\n");
    Entity e = h.AddEntity("Foo");
    h.Attach(e, "components/Foo.lua",
        "function OnStart(self)\n"
        "  time.every(0.05, function() hits.n = hits.n + 1; scene:remove(scene:findEntity('Foo')) end)\n"
        "end\n");
    h.Play();
    h.Step(1);                       // OnStart
    h.Step(1, /*dt=*/1.0f);          // 1 秒 = 間隔の 20 倍。所有者が消えたのに while が回れば n が増える
    CHECK_EQ_STR(N(h, "n"), "1", "fn の中で所有者が消えたらそのフレームのループも止まる");
}

// fx:spawn: 当たりは時刻に 1 回・位置と向きと大きさが掛かる・終わったら消える・所有者が消えたら呼ばない・Play の外では使えない
void FxSpawnPlaysOnceAndHits()
{
    const char* kFx = R"({"uvfx":1,"name":"hit","duration":0.3,"loop":false,"layers":[{"shader":"ShockRing"}],
        "events":[{"t":0,"name":"first"},{"t":0.1,"name":"hit","offset":[0,0,1],"radius":2}]})";
    LuaGameHost h;
    h.WriteAsset("vfx/t_hit.uvfx", kFx);
    h.WriteAsset("vfx/t_loop.uvfx", R"({"uvfx":1,"name":"l","duration":0.1,"loop":true,"layers":[{"shader":"ShockRing"}],"events":[{"t":0.05,"name":"tick"}]})");
    h.LoadGameLua("hits = { n = 0, first = 0, loop = 0, owned = 0, bad = 0 }\n");
    CHECK_EQ_STR(h.Eval("return tostring(fx:spawn{ asset='t_hit' })"), "nil", "Play の前は nil");
    Entity o = h.AddEntity("Owner");
    h.Attach(o, "components/O.lua", "function OnStart(self) fx:spawn{ asset='t_hit', onEvent=function() hits.owned = hits.owned + 1 end } end\n");
    h.Play();
    h.Eval("e1 = fx:spawn{ asset='t_hit', name='Shot', x=5, y=1, z=0, yaw=90, scale=2, onEvent=function(ev)\n"
           "  if ev.name == 'first' then hits.first = hits.first + 1 else hits.n = hits.n + 1; hits.p = string.format('%.2f,%.2f,%.2f,%.2f', ev.x, ev.y, math.abs(ev.z), ev.radius) end end }");
    CHECK_EQ_STR(h.Eval("return tostring(e1:isValid())"), "true", "Entity が返る");
    h.Eval("fx:spawn{ asset='t_loop', name='Loop', life=0.33, onEvent=function() hits.loop = hits.loop + 1 end }");
    h.Eval("fx:spawn{ asset='t_hit', onEvent=function() hits.bad = hits.bad + 1; error('x') end }");
    CHECK_EQ_STR(h.Eval("return tostring(fx:spawn{ asset='no_such' })"), "nil", "名前違いは nil");
    CHECK_EQ_STR(h.Eval("return tostring(fx:spawn{ asset='../x.uvfx' })"), "nil", "assets の外は nil");
    CHECK_EQ_STR(h.Eval("return tostring(fx:isReady())"), "true", "頼んでいなければ用意は終わっている");
    CHECK_EQ_STR(h.Eval("return tostring(fx:preload{ 't_hit', 'vfx/t_loop.uvfx', 'no_such', '../x.uvfx' })"), "2", "ある物だけ受け付ける");
    CHECK_EQ_STR(h.Eval("return tostring(fx:isReady())"), "false", "描画が用意し終わるまで false");
    CHECK_EQ_STR(h.Eval("return tostring(fx:getScreenAmount())"), "1.0", "画面の反応の強さは Play の開始で 1");
    CHECK_EQ_STR(h.Eval("fx:setScreenAmount(0.25); return tostring(fx:getScreenAmount())"), "0.25", "強さを変えられる");
    CHECK_EQ_STR(h.Eval("fx:setScreenAmount(7); return tostring(fx:getScreenAmount())"), "1.0", "0..1 に収まる");
    h.Step(2, 0.02f);   // Owner の OnStart で 1 つ出る（1 コマ目）。2 コマ目で first が届く
    CHECK_EQ_STR(N(h, "first"), "1", "t=0 の当たりは最初のコマで 1 回");
    CHECK_EQ_STR(N(h, "n"), "0", "0.04 秒ではまだ当たらない");
    CHECK_EQ_STR(N(h, "owned"), "1", "コンポーネントから出したものも届く");
    h.GetScene().Remove(o);
    h.Step(8, 0.02f);
    CHECK_EQ_STR(N(h, "n"), "1", "当たりは 1 回だけ");
    CHECK_EQ_STR(N(h, "p"), "7.00,1.00,0.00,4.00", "位置（yaw 90 で +X、大きさ 2 倍）と半径");
    CHECK_EQ_STR(N(h, "owned"), "1", "所有者が消えたら、残りの当たりは呼ばない");
    CHECK_EQ_STR(N(h, "bad"), "2", "エラーが出ても次の当たりは来る");
    CHECK_EQ_STR(h.Eval("return tostring(scene:findEntity('Shot'):isValid())"), "true", "0.2 秒ではまだある");
    h.Step(8, 0.02f);
    CHECK_EQ_STR(h.Eval("return tostring(scene:findEntity('Shot'):isValid())"), "false", "0.3 秒で消える");
    CHECK_EQ_STR(h.Eval("return tostring(scene:findEntity('Loop'):isValid())"), "false", "life で消える");
    CHECK_EQ_STR(N(h, "loop"), "3", "loop は 1 周に 1 回（0.05 / 0.15 / 0.25。0.33 で消える）");
    h.Eval("fx:spawn{ asset='t_loop', name='Loop' }");
    h.Engine().OnPlayStop();
    CHECK_EQ_STR(h.Eval("return tostring(scene:findEntity('Loop'):isValid())"), "false", "停止で片づく");
}
} // namespace

int main()
{
    FxSpawnPlaysOnceAndHits();
    GameLuaOnStartSubscriptionsSurvive();
    ComponentReloadDoesNotDuplicateSubscriptions();
    ErrorMessageContainsScriptPath();
    GameLuaErrorContainsScriptPath();
    RemovedEntityTimersStop();
    DisabledScriptPausesOwnedTimers();
    GlobalTimersAreNotOwned();
    ReloadReleasesTimersAndCallsOnDestroy();
    OnDestroyIsNotReentrant();
    OnDestroyReentrancyIsSafe();
    OnPlayStopWithReentrantOnDestroy();
    DirectDestroyReleasesWithoutOnDestroy();
    ReloadAllWithRemovingOnDestroy();
    OwnerDoesNotLeakAfterBudgetTrip();
    ReplacedLuaScriptReleasesOldEnv();
    TimerLoopStopsWhenOwnerRemovedInsideFn();

    if (g_failed == 0) std::printf("LuaGameTests: %d checks passed\n", g_checks);
    else               std::printf("LuaGameTests: %d / %d FAILED\n", g_failed, g_checks);
    return g_failed == 0 ? 0 : 1;
}
