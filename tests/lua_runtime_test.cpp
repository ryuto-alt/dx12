// L2a（実行時）のヘッドレステスト。足場は tests/lua_game_fixture.h。docs/LUA_POWERUP_PLAN.md E-04 / E-06 / E-12 / E-17。
//
//  E-04 状態を保つホットリロード（hotReload = preserve）: self が残る・OnStart は呼ばれない・OnReload・エラー時は旧版のまま・購読の扱い
//  E-06 require: modules/ lib/ ・外へ出られない・チャンク名・モジュール更新でそれを使うコンポーネントがリロードされる
//  E-12 entityById / sourceEntity / emit のペイロード（Entity・浅いテーブルのコピー）/ getScript / send
//  E-17 setParent / getParent / children / destroy / findAll / instantiate
//  呼び方の統一: モジュールの関数が mod.f(...) でも mod:f(...) でも同じ結果になる

#include "lua_game_fixture.h"
#include "ecs/components/LuaScript.h"
#include "ecs/components/NameTag.h"
#include "ecs/components/Tag.h"
#include "ecs/components/Transform.h"

#include "scene/SceneSerializer.h"
#include "scripting/ScriptConfig.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>

using namespace dx12e;
using dx12e::test::LuaGameHost;
namespace fs = std::filesystem;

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
std::string H(LuaGameHost& h, const char* field)
{
    return h.Eval(std::string("return tostring(hits.") + field + ")");
}

bool Has(const std::string& s, const char* sub) { return s.find(sub) != std::string::npos; }

// 書き換えて、mtime を必ず進める（同じ秒に書くと差分を取りこぼすため）
void Rewrite(LuaGameHost& h, const std::string& rel, const std::string& src)
{
    static int s_bump = 10;
    h.WriteAsset(rel, src);
    std::error_code ec;
    fs::last_write_time(h.Root() / "assets" / rel, fs::file_time_type::clock::now() + std::chrono::seconds(s_bump), ec);
    s_bump += 10;
}

// 書き換えを適用する。デバウンス（変わったのを 1 回見て、次のポーリングでも同じなら適用）のため 2 回ポーリングし、適用数を合計する。
int Poll(LuaGameHost& h)
{
    const int first = h.Engine().ReloadChangedScripts();
    return first + h.Engine().ReloadChangedScripts();
}

std::string SelfField(LuaGameHost& h, const char* entity, const char* script, const char* field)
{
    return h.Eval(std::string("local s = scene:findEntity('") + entity + "'):getScript('" + script +
                  "'); if not s then return 'noself' end return tostring(s." + field + ")");
}

const char* kHooksV1 =
    "function OnStart(self)\n"
    "  self.hp = 100; self.ticks = 0\n"
    "  hits.starts = hits.starts + 1\n"
    "end\n"
    "function OnUpdate(self, dt) self.ticks = self.ticks + 1 end\n";

// ---------------------------------------------------------------------------
// 設定
// ---------------------------------------------------------------------------
void ScriptingConfigParsing()
{
    ScriptingConfig c; std::string err;
    CHECK(ParseScriptingConfig("{\"hotReload\":\"preserve\",\"modulePaths\":[\"shared/\",\"lib2\"]}", c, err), "設定: 正しい JSON");
    CHECK(c.hotReloadPreserve, "設定: preserve");
    CHECK(c.modulePaths.size() == 2 && c.modulePaths[0] == "shared/" && c.modulePaths[1] == "lib2/", "設定: modulePaths は末尾 / つきに正規化");

    ScriptingConfig r;
    CHECK(ParseScriptingConfig("{\"hotReload\":\"restart\"}", r, err) && !r.hotReloadPreserve, "設定: restart");
    ScriptingConfig e;
    CHECK(ParseScriptingConfig("{}", e, err) && !e.hotReloadPreserve && e.modulePaths.empty(), "設定: 空 = 既定（restart）");
    ScriptingConfig n;
    CHECK(ParseScriptingConfig("{\"scripting\":{\"hotReload\":\"preserve\"}}", n, err) && n.hotReloadPreserve, "設定: scripting の入れ子でも読める");

    ScriptingConfig bad;
    CHECK(!ParseScriptingConfig("{\"modulePaths\":[\"../x\",\"/abs\",\"C:/x\",\"ok/\"]}", bad, err), "設定: 外へ出る探索先はエラーを返す");
    CHECK(bad.modulePaths.size() == 1 && bad.modulePaths[0] == "ok/", "設定: 外へ出る探索先は捨て、正しいものだけ残す");
    ScriptingConfig broken;
    CHECK(!ParseScriptingConfig("{ not json", broken, err) && !broken.hotReloadPreserve, "設定: 壊れた JSON は既定のまま");
    ScriptingConfig unk;
    CHECK(!ParseScriptingConfig("{\"hotReload\":\"yes\"}", unk, err) && !unk.hotReloadPreserve, "設定: 不明な値は既定のまま");
}

void ScriptingConfigDefaultsPerProject()
{
    {
        LuaGameHost h;   // scripting.json が無い = 既存プロジェクト
        h.Play();
        CHECK(h.Engine().GetHotReloadMode() == ScriptEngine::HotReloadMode::Restart, "既存プロジェクト（設定なし）の既定は restart");
    }
    {
        LuaGameHost h;
        h.WriteAsset("scripting.json", "{\"hotReload\":\"preserve\"}");
        h.Play();
        CHECK(h.Engine().GetHotReloadMode() == ScriptEngine::HotReloadMode::Preserve, "scripting.json の preserve を読む");
    }
}

// ---------------------------------------------------------------------------
// E-04
// ---------------------------------------------------------------------------
void PreserveKeepsStateAndSkipsOnStart()
{
    LuaGameHost h;
    h.LoadGameLua("hits = { starts = 0, reloaded = 0 }\n");
    h.WriteAsset("scripting.json", "{\"hotReload\":\"preserve\"}");
    Entity e = h.AddEntity("Foo");
    h.Attach(e, "components/Foo.lua", kHooksV1);
    h.Play();
    h.Step(3);
    CHECK_EQ_STR(SelfField(h, "Foo", "Foo", "hp"), "100", "前提: OnStart で hp = 100");
    h.Eval("scene:findEntity('Foo'):getScript('Foo').hp = 37");   // 実行時に変わった値
    const int ticks0 = std::atoi(SelfField(h, "Foo", "Foo", "ticks").c_str());
    CHECK(h.Engine().ReloadChangedScripts() == 0, "1 回目は mtime の基準を作るだけ");

    Rewrite(h, "components/Foo.lua",
        "function OnStart(self) self.hp = 999; hits.starts = hits.starts + 1 end\n"
        "function OnUpdate(self, dt) self.ticks = self.ticks + 10 end\n"
        "function OnReload(self) hits.reloaded = hits.reloaded + 1; hits.reloadHp = self.hp end\n");
    CHECK(h.Engine().ReloadChangedScripts() == 0, "デバウンス: 変わったのを 1 回見ただけでは適用しない（書き込み中かもしれない）");
    CHECK(h.Engine().ReloadChangedScripts() == 1, "書き換えで 1 個がリロード対象（2 回続けて同じなら適用）");
    CHECK_EQ_STR(H(h, "reloaded"), "1", "OnReload が 1 回呼ばれる");
    CHECK_EQ_STR(H(h, "reloadHp"), "37", "OnReload の self は引き継がれている（hp = 37）");
    CHECK_EQ_STR(H(h, "starts"), "1", "OnStart は呼ばれない");
    h.Step(2);
    CHECK_EQ_STR(SelfField(h, "Foo", "Foo", "hp"), "37", "hp は保たれる（OnStart で 999 に戻らない）");
    CHECK_EQ_STR(SelfField(h, "Foo", "Foo", "ticks"), std::to_string(ticks0 + 20), "新しい OnUpdate に差し替わっている（+10/フレーム）");
    CHECK_EQ_STR(H(h, "starts"), "1", "Step のあとも OnStart は 1 回きり");
    CHECK_EQ_STR(H(h, "reloaded"), "1", "OnReload は 1 回きり");
    CHECK(h.Engine().GetReloadError("components/Foo.lua").empty(), "エラーは無い");
}

void PreserveSyntaxErrorKeepsOldVersion()
{
    LuaGameHost h;
    h.LoadGameLua("hits = { starts = 0, reloaded = 0 }\n");
    h.WriteAsset("scripting.json", "{\"hotReload\":\"preserve\"}");
    Entity e = h.AddEntity("Foo");
    h.Attach(e, "components/Foo.lua", kHooksV1);
    h.Play();
    h.Step(2);
    h.Engine().ReloadChangedScripts();   // 基準

    Rewrite(h, "components/Foo.lua", "function OnUpdate(self, dt) self.ticks = = 5 end\n");
    Poll(h);
    const std::string err = h.Engine().GetReloadError("components/Foo.lua");
    CHECK(!err.empty() && Has(err, "components/Foo.lua"), "構文エラーはファイル名つきで記録される");
    CHECK(!h.Engine().GetLastError().empty(), "GetLastError にも出る");
    const int before = std::atoi(SelfField(h, "Foo", "Foo", "ticks").c_str());
    h.Step(3);
    CHECK_EQ_STR(SelfField(h, "Foo", "Foo", "ticks"), std::to_string(before + 3), "旧版が動き続ける（ticks が +1/フレーム）");
    CHECK_EQ_STR(SelfField(h, "Foo", "Foo", "hp"), "100", "self も無事");
    CHECK(!h.GetScene().GetRegistry().get<LuaScript>(e.GetHandle()).loadError, "loadError にはしない（旧版が動いているため）");

    // 実行時エラー（トップレベル）も同じ
    Rewrite(h, "components/Foo.lua", "error('boom at top')\n");
    Poll(h);
    CHECK(Has(h.Engine().GetReloadError("components/Foo.lua"), "boom at top"), "トップレベルの実行時エラーも記録される");
    h.Step(1);
    CHECK_EQ_STR(SelfField(h, "Foo", "Foo", "ticks"), std::to_string(before + 4), "実行時エラーでも旧版が動き続ける");

    // 直して保存すれば適用される・エラーは消える
    Rewrite(h, "components/Foo.lua", "function OnUpdate(self, dt) self.ticks = self.ticks + 100 end\n");
    Poll(h);
    CHECK(h.Engine().GetReloadError("components/Foo.lua").empty(), "直すとエラーが消える");
    h.Step(1);
    CHECK_EQ_STR(SelfField(h, "Foo", "Foo", "ticks"), std::to_string(before + 104), "直した版が動く");
    CHECK_EQ_STR(H(h, "starts"), "1", "ずっと OnStart は 1 回");
}

void RestartModeStillRestarts()
{
    LuaGameHost h;
    h.LoadGameLua("hits = { starts = 0 }\n");
    Entity e = h.AddEntity("Foo");
    h.Attach(e, "components/Foo.lua", kHooksV1);
    h.Play();
    h.Step(2);
    h.Eval("scene:findEntity('Foo'):getScript('Foo').hp = 1");
    h.Engine().ReloadChangedScripts();   // 基準
    Rewrite(h, "components/Foo.lua", kHooksV1);
    CHECK(Poll(h) == 1, "restart: 書き換えで 1 個");
    h.Step(1);
    CHECK_EQ_STR(H(h, "starts"), "2", "restart: OnStart がもう 1 回呼ばれる（従来どおり）");
    CHECK_EQ_STR(SelfField(h, "Foo", "Foo", "hp"), "100", "restart: self は作り直し");
}

void PreserveOwnedResources()
{
    LuaGameHost h;
    h.LoadGameLua("hits = { v1 = 0, v2 = 0, v3 = 0, timer = 0, reloaded = 0, top = 0 }\n");
    h.WriteAsset("scripting.json", "{\"hotReload\":\"preserve\"}");
    Entity e = h.AddEntity("Foo");
    h.Attach(e, "components/Foo.lua",
        "function OnStart(self)\n"
        "  events:on('x', function() hits.v1 = hits.v1 + 1 end)\n"
        "  time.every(0.1, function() hits.timer = hits.timer + 1 end)\n"
        "end\n");
    h.Play();
    h.Step(1);
    h.Engine().ReloadChangedScripts();   // 基準
    h.Eval("events:emit('x')");
    CHECK_EQ_STR(H(h, "v1"), "1", "前提: v1 の購読が動く");

    // OnReload が無い版: 既存の購読・タイマーはそのまま（旧版のコード）。トップレベルで張った購読は二重にならない
    Rewrite(h, "components/Foo.lua",
        "events:on('x', function() hits.top = hits.top + 1 end)   -- トップレベル: 取り消される\n"
        "function OnStart(self) events:on('x', function() hits.v2 = hits.v2 + 1 end) end\n");
    CHECK(Poll(h) == 1, "OnReload 無しの版へ差し替え");
    h.Eval("events:emit('x')");
    CHECK_EQ_STR(H(h, "v1"), "2", "OnReload 無し: 旧版の購読は残る（旧版のコードで動く）");
    CHECK_EQ_STR(H(h, "v2"), "0", "OnStart は呼ばれないので新版の購読は増えない");
    CHECK_EQ_STR(H(h, "top"), "0", "トップレベルで張った購読は取り消される（二重にならない）");
    h.Eval("hits.timer = 0");
    h.Step(30);
    CHECK(std::atoi(H(h, "timer").c_str()) >= 4, "OnReload 無し: 旧版のタイマーも動き続ける");

    // OnReload がある版: 所有物を全部解除してから OnReload（張り直しはそちら）
    Rewrite(h, "components/Foo.lua",
        "function OnReload(self)\n"
        "  hits.reloaded = hits.reloaded + 1\n"
        "  events:on('x', function() hits.v3 = hits.v3 + 1 end)\n"
        "end\n");
    CHECK(Poll(h) == 1, "OnReload ありの版へ差し替え");
    CHECK_EQ_STR(H(h, "reloaded"), "1", "OnReload が 1 回");
    h.Eval("events:emit('x')");
    CHECK_EQ_STR(H(h, "v1"), "2", "OnReload あり: 旧版の購読は解除されている");
    CHECK_EQ_STR(H(h, "v3"), "1", "OnReload で張り直した購読が 1 回だけ動く");
    h.Eval("hits.timer = 0");
    h.Step(30);
    CHECK_EQ_STR(H(h, "timer"), "0", "OnReload あり: 旧版のタイマーも解除されている");

    // 削除すれば新しい購読も止まる（所有者の記録が付け替わっている）
    h.Eval("scene:remove(scene:findEntity('Foo'))");
    h.Eval("events:emit('x')");
    CHECK_EQ_STR(H(h, "v3"), "1", "リロード後に作った購読も、エンティティ削除で解除される");
}

void PreservePropertiesDiff()
{
    LuaGameHost h;
    h.LoadGameLua("hits = {}\n");
    h.WriteAsset("scripting.json", "{\"hotReload\":\"preserve\"}");
    Entity e = h.AddEntity("Foo");
    h.Attach(e, "components/Foo.lua",
        "properties = {\n"
        "  { name = 'speed', type = 'float', default = 5 },\n"
        "  { name = 'old',   type = 'float', default = 1 },\n"
        "}\n"
        "function OnStart(self) end\n");
    h.Play();
    h.Step(1);
    h.Eval("scene:findEntity('Foo'):getScript('Foo').speed = 42");
    h.Engine().ReloadChangedScripts();   // 基準
    Rewrite(h, "components/Foo.lua",
        "properties = {\n"
        "  { name = 'speed', type = 'float', default = 5 },\n"
        "  { name = 'added', type = 'float', default = 7 },\n"
        "}\n"
        "function OnStart(self) end\n");
    Poll(h);
    CHECK_EQ_STR(SelfField(h, "Foo", "Foo", "speed"), "42", "宣言プロパティ: 実行時に変えた値は残る");
    CHECK_EQ_STR(SelfField(h, "Foo", "Foo", "added"), "7.0", "宣言プロパティ: 追加は既定値で入る");
    CHECK_EQ_STR(SelfField(h, "Foo", "Foo", "old"), "nil", "宣言プロパティ: 削除したものは除かれる");
}

// ---------------------------------------------------------------------------
// E-06
// ---------------------------------------------------------------------------
void RequireInEngine()
{
    LuaGameHost h;
    h.LoadGameLua("hits = { }\n");
    h.WriteAsset("modules/util.lua", "local M = {} function M.add(a, b) return a + b end return M\n");
    h.WriteAsset("lib/greet.lua", "return function(n) return 'hi ' .. n end\n");
    h.WriteAsset("modules/err.lua", "error('bad module')\n");
    h.WriteAsset("modules/deep/sub.lua", "return { v = 'deep' }\n");
    Entity e = h.AddEntity("Foo");
    h.Attach(e, "components/Foo.lua",
        "local util = require('util')\n"
        "function OnStart(self) self.v = util.add(2, 3); self.g = require('greet')('x') end\n");
    h.Play();
    h.Step(1);
    CHECK_EQ_STR(SelfField(h, "Foo", "Foo", "v"), "5", "require: コンポーネントから modules/ を読める");
    CHECK_EQ_STR(SelfField(h, "Foo", "Foo", "g"), "hi x", "require: lib/ も読める");
    CHECK_EQ_STR(h.Eval("return require('deep.sub').v"), "deep", "require: '.' 区切りの入れ子");
    CHECK_EQ_STR(h.Eval("return require('util') == require('util')"), "true", "require: キャッシュ（同じテーブル）");
    const std::string err = h.Eval("return require('err')");
    CHECK(Has(err, "ERROR") && Has(err, "modules/err.lua"), "require: エラー位置は modules/err.lua（チャンク名）");
    for (const char* bad : { "../secret", "..", "/etc/x", "C:/x", "a\\\\b", "a/../b" })
        CHECK(Has(h.Eval(std::string("return require('") + bad + "')"), "ERROR"), (std::string("require: 外へ出る名前を拒否 ") + bad).c_str());
    CHECK(Has(h.Eval("return require('no_such_module')"), "ERROR"), "require: 無いモジュールはエラー");
    CHECK_EQ_STR(h.Eval("return type(package) .. type(dofile) .. type(loadfile)"), "nilnilnil", "package / dofile / loadfile は出ない");

    // 同じ名前を modules/ と game.lua の両方から: game.lua（所有者なし）からも読める
    h.WriteAsset("modules/shared.lua", "SHARED_COUNT = (SHARED_COUNT or 0) + 1 return { n = SHARED_COUNT }\n");
    CHECK_EQ_STR(h.Eval("return require('shared').n .. require('shared').n"), "11", "require: 1 回だけ実行・グローバルを共有");
}

void ModuleChangeReloadsUsers(bool preserve)
{
    LuaGameHost h;
    h.LoadGameLua("hits = { starts = 0 }\n");
    if (preserve) h.WriteAsset("scripting.json", "{\"hotReload\":\"preserve\"}");
    h.WriteAsset("modules/calc.lua", "return { k = function() return 1 end }\n");
    Entity e = h.AddEntity("Foo");
    h.Attach(e, "components/Foo.lua",
        "local calc = require('calc')\n"
        "function OnStart(self) self.hp = 100; hits.starts = hits.starts + 1 end\n"
        "function OnUpdate(self, dt) self.last = require('calc').k() end\n");
    // 別のモジュール経由（calc を使う wrapper）も更新対象
    h.WriteAsset("modules/wrapper.lua", "local c = require('calc') return { v = function() return c.k() * 10 end }\n");
    h.Eval("require('wrapper')");
    h.Play();
    h.Step(2);
    h.Eval("require('wrapper')");
    CHECK_EQ_STR(SelfField(h, "Foo", "Foo", "last"), "1", "前提: モジュールの値 1");
    h.Engine().ReloadChangedScripts();   // 基準

    Rewrite(h, "modules/calc.lua", "return { k = function() return 2 end }\n");
    CHECK(Poll(h) == 1, "モジュールの更新で、それを require しているコンポーネントがリロードされる");
    h.Step(2);
    CHECK_EQ_STR(SelfField(h, "Foo", "Foo", "last"), "2", "新しいモジュールの値が反映される");
    CHECK_EQ_STR(h.Eval("return require('wrapper').v()"), "20", "モジュールを使う別モジュールも読み直される");
    if (preserve)
    {
        CHECK_EQ_STR(H(h, "starts"), "1", "preserve: モジュール更新でも OnStart は呼ばれない");
        CHECK_EQ_STR(SelfField(h, "Foo", "Foo", "hp"), "100", "preserve: self は残る");
    }
    else
    {
        CHECK_EQ_STR(H(h, "starts"), "2", "restart: モジュール更新で作り直す（OnStart が再度）");
    }

    // 使っていないモジュールの更新ではコンポーネントはリロードされない
    h.WriteAsset("modules/other.lua", "return 1\n");
    h.Eval("require('other')");
    h.Engine().ReloadChangedScripts();
    Rewrite(h, "modules/other.lua", "return 2\n");
    CHECK(Poll(h) == 0, "誰も使っていないモジュールの更新ではリロードしない");
    CHECK_EQ_STR(h.Eval("return require('other')"), "2", "…が、次の require では読み直される");
}

void ModulePathsFromConfig()
{
    LuaGameHost h;
    h.LoadGameLua("hits = {}\n");
    h.WriteAsset("scripting.json", "{\"modulePaths\":[\"shared/\"]}");
    h.WriteAsset("shared/extra.lua", "return 'extra!'\n");
    h.Play();
    CHECK_EQ_STR(h.Eval("return require('extra')"), "extra!", "scripting.json の modulePaths が探索先に加わる");
}

// ---------------------------------------------------------------------------
// E-12
// ---------------------------------------------------------------------------
void EntityByIdAndSourceEntity()
{
    LuaGameHost h;
    h.LoadGameLua(
        "hits = {}\n"
        "events:on('hit', function(d)\n"
        "  hits.srcName = d.sourceEntity.name; hits.srcNum = d.source; hits.n = d.n; hits.label = d.label\n"
        "  hits.otherValid = tostring(d.otherEntity ~= nil and d.otherEntity:isValid())\n"
        "end)\n"
        "events:on('p', function(d)\n"
        "  d.list[1] = 99; d.t.a = 'changed'      -- 受け手の書き換え\n"
        "  hits.p1 = d.pos.y; hits.p1e = d.e:isValid()\n"
        "end, { global = true })\n"
        "events:on('p', function(d) hits.p2list = d.list[1] .. d.list[2] .. d.list[3]; hits.p2t = d.t.a end, { global = true })\n");
    h.AddEntity("Foo"); h.AddEntity("Bar");
    h.Play();
    h.Step(1);

    CHECK_EQ_STR(h.Eval("local e = scene:findEntity('Foo'); return scene:entityById(e.id):isValid() and scene:entityById(e.id).name"), "Foo",
                 "entityById: id から Entity");
    CHECK_EQ_STR(h.Eval("return tostring(scene:entityById(999999))"), "nil", "entityById: 無い id は nil");
    CHECK_EQ_STR(h.Eval("local e = scene:findEntity('Bar'); local id = e.id; scene:remove(e); return tostring(scene:entityById(id))"), "nil",
                 "entityById: 削除済みは nil");

    h.Eval("events:emit('hit', { source = scene:findEntity('Foo'), n = 3, label = 'x' })");
    CHECK_EQ_STR(H(h, "srcName"), "Foo", "emit に Entity を入れると sourceEntity で受け取れる");
    CHECK_EQ_STR(h.Eval("return tostring(hits.srcNum == scene:findEntity('Foo').id)"), "true", "source（数値 id）も従来どおり届く");
    CHECK_EQ_STR(H(h, "n"), "3.0", "従来の number はそのまま（トップレベルの数値は従来どおり double）");
    CHECK_EQ_STR(H(h, "label"), "x", "従来の string はそのまま");
    CHECK_EQ_STR(H(h, "otherValid"), "false", "otherEntity が無いときは nil");

    h.Eval("events:emit('p', { pos = Vec3.new(1, 2, 3), list = { 1, 2, 3 }, t = { a = 'orig' }, e = scene:findEntity('Foo') })");
    CHECK_EQ_STR(H(h, "p1"), "2.0", "emit: Vec3 を運べる");
    CHECK_EQ_STR(H(h, "p1e"), "true", "emit: Entity を運べる");
    CHECK_EQ_STR(H(h, "p2list"), "123", "emit: 浅いテーブルはコピー（受け手の書き換えが他の受け手に見えない）");
    CHECK_EQ_STR(H(h, "p2t"), "orig", "emit: 文字列キーのテーブルもコピー");
    // 送り手のテーブルも変わらない
    CHECK_EQ_STR(h.Eval("local t = { 1, 2, 3 }; events:emit('p', { pos = Vec3.new(0,0,0), list = t, t = {}, e = scene:findEntity('Foo') }); return t[1]"), "1",
                 "emit: 送り手のテーブルは書き換わらない");

    // C++ 側が出すイベントにも sourceEntity が付く
    h.Eval("events:on('engine.test', function(d) hits.cppSrc = d.sourceEntity and d.sourceEntity.name end, { global = true })");
    EngineEvent ev; ev.name = "engine.test";
    ev.source = h.GetScene().FindEntity("Foo").GetHandle();
    h.Bus().Emit(ev);
    CHECK_EQ_STR(H(h, "cppSrc"), "Foo", "C++ から発火したイベントにも sourceEntity が付く");
}

void GetScriptAndSend()
{
    LuaGameHost h;
    h.LoadGameLua("hits = { log = '' }\n");
    Entity a = h.AddEntity("Foo");
    h.Attach(a, "components/Health.lua",
        "function OnStart(self) self.hp = 7 end\n"
        "function OnMessage(self, name, amount, extra)\n"
        "  hits.log = hits.log .. name .. ':' .. tostring(amount) .. ':' .. tostring(extra and extra.x) .. ';'\n"
        "  if name == 'dmg' then self.hp = self.hp - amount end\n"
        "end\n");
    Entity b = h.AddEntity("Bar");
    h.Attach(b, "components/Sender.lua",
        "function OnUpdate(self, dt)\n"
        "  if not self.sent then\n"
        "    self.sent = true\n"
        "    local foo = scene:findEntity('Foo')\n"
        "    hits.readHp = tostring(foo:getScript('Health').hp)\n"
        "    hits.readHp2 = tostring(foo:getScript('Health.lua').hp)\n"
        "    hits.readHp3 = tostring(foo:getScript('components/Health.lua').hp)\n"
        "    hits.readAny = tostring(foo:getScript().hp)\n"
        "    hits.none = tostring(foo:getScript('Nope'))\n"
        "    hits.sent = tostring(foo:send('dmg', 5, { x = 9 }))\n"
        "    hits.beforeFlush = hits.log\n"
        "  end\n"
        "end\n");
    h.Play();
    h.Step(1);
    CHECK_EQ_STR(H(h, "readHp"), "7", "getScript(名前)");
    CHECK_EQ_STR(H(h, "readHp2"), "7", "getScript(名前.lua)");
    CHECK_EQ_STR(H(h, "readHp3"), "7", "getScript(パス)");
    CHECK_EQ_STR(H(h, "readAny"), "7", "getScript() 名前なし");
    CHECK_EQ_STR(H(h, "none"), "nil", "getScript: 合わない名前は nil");
    CHECK_EQ_STR(H(h, "sent"), "true", "send: 相手に Lua コンポーネントがあれば true");
    CHECK_EQ_STR(H(h, "beforeFlush"), "", "send: その場では届かない（キュー）");
    CHECK_EQ_STR(H(h, "log"), "dmg:5:9;", "send: 同じフレームの更新の最後に OnMessage が呼ばれる（引数・テーブルも。整数は整数のまま）");
    CHECK_EQ_STR(SelfField(h, "Foo", "Health", "hp"), "2", "OnMessage の中で self を触れる");
    CHECK_EQ_STR(h.Eval("return tostring(scene:findEntity('Nobody'):getScript())"), "nil", "getScript: 無効なエンティティは nil");
    Entity plain = h.AddEntity("Plain");
    (void)plain;
    CHECK_EQ_STR(h.Eval("return tostring(scene:findEntity('Plain'):send('x'))"), "false", "send: Lua コンポーネントが無ければ false");
    CHECK_EQ_STR(h.Eval("return tostring(scene:findEntity('Plain'):getScript())"), "nil", "getScript: Lua が付いていなければ nil");
    // OnMessage の無い相手: 警告のみで落ちない
    h.Eval("scene:findEntity('Bar'):send('ping')");
    h.Step(1);
    CHECK(h.Eval("return 1") == "1", "OnMessage の無い相手に送っても落ちない");
}

// ---------------------------------------------------------------------------
// E-17
// ---------------------------------------------------------------------------
void ParentChildrenFindAllDestroy()
{
    LuaGameHost h;
    h.LoadGameLua("hits = {}\n");
    Entity a = h.AddEntity("A");
    Entity b = h.AddEntity("B");
    h.AddEntity("Rock"); h.AddEntity("Rock");
    Entity t1 = h.AddEntity("T1"); Entity t2 = h.AddEntity("T2");
    h.GetScene().GetRegistry().emplace<Tag>(t1.GetHandle(), Tag{ { "enemy" } });
    h.GetScene().GetRegistry().emplace<Tag>(t2.GetHandle(), Tag{ { "enemy", "boss" } });
    h.GetScene().GetRegistry().get<Transform>(a.GetHandle()).position = { 1, 0, 0 };
    h.GetScene().GetRegistry().get<Transform>(b.GetHandle()).position = { 5, 0, 0 };
    h.Play();
    h.Step(1);

    CHECK_EQ_STR(h.Eval("return tostring(scene:findEntity('B'):setParent(scene:findEntity('A')))"), "true", "setParent");
    CHECK_EQ_STR(h.Eval("return scene:findEntity('B'):getParent().name"), "A", "getParent");
    CHECK_EQ_STR(h.Eval("return #scene:findEntity('A'):children() .. scene:findEntity('A'):children()[1].name"), "1B", "children");
    CHECK_EQ_STR(h.Eval("return tostring(scene:findEntity('B').transform.position.x == 4)"), "true", "setParent: ワールド位置を保つ（ローカルは 5 - 1 = 4）");
    CHECK_EQ_STR(h.Eval("return tostring(scene:findEntity('A'):setParent(scene:findEntity('B')))"), "false", "setParent: 循環は拒否");
    CHECK_EQ_STR(h.Eval("return tostring(scene:findEntity('B'):setParent(nil))"), "true", "setParent(nil) で親なし");
    CHECK_EQ_STR(h.Eval("return tostring(scene:findEntity('B'):getParent())"), "nil", "親なしの getParent は nil");
    CHECK_EQ_STR(h.Eval("return tostring(scene:findEntity('B').transform.position.x == 5)"), "true", "親を外してもワールド位置は同じ（ローカル 5）");
    CHECK_EQ_STR(h.Eval("scene:findEntity('B'):setParent(scene:findEntity('A'), false); return tostring(scene:findEntity('B').transform.position.x == 5)"), "true",
                 "keepWorld = false: ローカル値はそのまま");
    CHECK(Has(h.Eval("return scene:findEntity('B'):setParent(42)"), "ERROR"), "setParent: Entity でも nil でもない引数はエラー");

    LG_TRACE("findAll");
    CHECK_EQ_STR(h.Eval("return #scene:findAll('Rock')"), "2", "findAll(名前)");
    CHECK_EQ_STR(h.Eval("return #scene:findAll('enemy')"), "2", "findAll(タグ)");
    CHECK_EQ_STR(h.Eval("return #scene:findAll('boss')"), "1", "findAll(タグ 2)");
    CHECK_EQ_STR(h.Eval("return #scene:findAll('nothing')"), "0", "findAll: 無ければ空");

    LG_TRACE("destroy");
    CHECK_EQ_STR(h.Eval("local e = scene:findEntity('T1'); e:destroy(); return tostring(e:isValid())"), "false", "destroy(): 即時");
    LG_TRACE("destroy delayed");
    CHECK_EQ_STR(h.Eval("local e = scene:findEntity('T2'); e:destroy(0.5); hits.e = e; return tostring(e:isValid())"), "true", "destroy(delay): まだ居る");
    LG_TRACE("step10");
    h.Step(10);
    CHECK_EQ_STR(h.Eval("return tostring(hits.e:isValid())"), "true", "destroy(0.5): 0.17 秒ではまだ居る");
    LG_TRACE("step60");
    h.Step(60);
    LG_TRACE("step60 done");
    CHECK_EQ_STR(h.Eval("return tostring(hits.e:isValid())"), "false", "destroy(0.5): 時間が来れば消える");
    LG_TRACE("test end");
}

void DelayedDestroyOfTaggedEntity()
{
    LuaGameHost h;
    h.LoadGameLua("hits = {}\n");
    Entity t = h.AddEntity("U5");
    h.GetScene().GetRegistry().emplace<Tag>(t.GetHandle(), Tag{ { "enemy" } });
    h.AddEntity("U6");
    h.Play();
    h.Step(1);
    h.Eval("scene:findEntity('U5'):destroy(0.5); scene:findEntity('U6'):destroy(0.5)");
    h.Step(60);
    CHECK_EQ_STR(h.Eval("return tostring(scene:findEntity('U5'):isValid()) .. tostring(scene:findEntity('U6'):isValid())"), "falsefalse",
                 "destroy(delay): タグ付きでも消える");
}

void InstantiateQueuesAndRuns()
{
    LuaGameHost h;
    h.LoadGameLua("hits = {}\n");
    Entity proto = h.AddEntity("Proto");
    h.GetScene().GetRegistry().get<Transform>(proto.GetHandle()).position = { 0, 0, 0 };
    const std::string prefab = (h.Root() / "assets" / "prefabs" / "p.prefab").generic_string();
    fs::create_directories(h.Root() / "assets" / "prefabs");
    CHECK(SceneSerializer::SavePrefab(h.GetScene(), proto.GetHandle(), prefab, PathResolver::AssetsDir()), "前提: プレハブを作れた");
    LG_TRACE("inst: saved");
    h.Play();
    h.Step(1);
    const int before = static_cast<int>(h.GetScene().GetRegistry().view<NameTag>().size());
    LG_TRACE("inst: before eval");

    CHECK_EQ_STR(h.Eval("hits.id = scene:instantiate('prefabs/p.prefab', Vec3.new(3, 0, 0), nil, "
                        "function(e) hits.cb = e.name; hits.x = e.transform.position.x end); return tostring(hits.id)"), "1", "instantiate は要求番号を返す");
    LG_TRACE("inst: queued");
    CHECK(h.Engine().HasPendingInstantiates(), "その場では作らずキューに積む");
    CHECK_EQ_STR(H(h, "cb"), "nil", "コールバックもまだ");
    LG_TRACE("inst: process");
    CHECK(h.Engine().ProcessPendingInstantiates() == 1, "フレーム境界で 1 個実体化");
    CHECK(!h.Engine().HasPendingInstantiates(), "キューは空になる");
    CHECK_EQ_STR(h.Eval("return tostring(hits.x == 3)"), "true", "コールバックに新しい Entity（位置が反映済み）");
    CHECK(static_cast<int>(h.GetScene().GetRegistry().view<NameTag>().size()) == before + 1, "エンティティが 1 個増えた");

    // 失敗: パス不正は呼んだ場で例外、無いファイルは cb(nil, err)
    CHECK(Has(h.Eval("return scene:instantiate('../x.prefab')"), "ERROR"), "instantiate: '..' は拒否");
    CHECK(Has(h.Eval("return scene:instantiate('prefabs/p.txt')"), "ERROR"), "instantiate: .prefab 以外は拒否");
    h.Eval("scene:instantiate('prefabs/none.prefab', nil, nil, function(e, err) hits.failed = tostring(e) .. '|' .. tostring(err ~= nil) end)");
    CHECK(h.Engine().ProcessPendingInstantiates() == 0, "無いプレハブは 0 個");
    CHECK_EQ_STR(H(h, "failed"), "nil|true", "無いプレハブは cb(nil, err)");
}

// ---------------------------------------------------------------------------
// 呼び方の統一
// ---------------------------------------------------------------------------
void ModulesAcceptBothCallStyles()
{
    LuaGameHost h;
    h.LoadGameLua("hits = {}\n");
    h.Play();
    // 「mod.f(...)」と「mod:f(...)」が同じ結果になること。pcall の結果（成否と tostring した値・個数）を比べる。
    struct Probe { const char* mod; const char* call; };   // call: 呼び出しの残り（"names()" など）
    const Probe probes[] = {
        { "nav", "ready()" },              { "ai", "brains()" },           { "hw", "list()" },
        { "actions", "get('nothing')" },   { "Sequence", "isPlaying('x')" },{ "save", "list()" },
        { "post", "names()" },             { "ssao", "names()" },          { "taa.v2", "names()" }, { "physicalCamera", "names()" },
        { "fs", "exists('no/such/file.txt')" },
        { "task", "count()" },             { "time", "getEntityScale(123456)" },
        { "display", "getVSync()" },       { "display", "getFpsLimit()" }, { "net", "isConnected()" },
        { "net", "isServer()" },           { "events", "off(0)" },         { "fx", "clear()" },
        { "shader", "get(nil)" },          { "Lighting", "timeOfDay()" },  { "ui", "rect(0, 0, 1, 1)" },
    };
    for (const Probe& p : probes)
    {
        const std::string fn = std::string(p.mod);
        const std::string dotCall   = fn + "." + p.call;
        const std::string colonCall = fn + ":" + p.call;
        auto run = [&](const std::string& call) {
            return h.Eval(
                "local function pack(ok, ...) local t = { tostring(ok), select('#', ...) } "
                "for i = 1, select('#', ...) do local v = select(i, ...); t[#t + 1] = type(v) == 'table' and ('#' .. #v) or tostring(v) end "
                "return table.concat(t, ',') end "
                "return pack(pcall(function() return " + call + " end))");
        };
        const std::string d = run(dotCall), c = run(colonCall);
        CHECK_EQ_STR(c, d, (std::string("呼び方: ") + p.mod + "." + p.call + " と " + p.mod + ":" + p.call + " が同じ結果").c_str());
        // どちらも「先頭引数が合わない」系の誤りで落ちていないこと
        CHECK(!Has(d, "bad argument") && !Has(c, "bad argument"), (std::string("呼び方: ") + p.mod + " は引数の読み違いで落ちない").c_str());
    }
    // 値を持って返る関数で具体的に確認
    CHECK_EQ_STR(h.Eval("return tostring(display.getFpsLimit() == display:getFpsLimit())"), "true", "display: 値が一致");
    CHECK_EQ_STR(h.Eval("local a = events.on('zz', function() end); local b = events:on('zz', function() end); return tostring(a > 0 and b > 0)"), "true", "events.on / events:on");
    CHECK_EQ_STR(h.Eval("local n = 0; events.on('q', function() n = n + 1 end, { global = true }); events:emit('q'); events.emit('q'); events:emit('q'); return n"), "3",
                 "events.emit / events:emit");
    CHECK_EQ_STR(h.Eval("return tostring(post.names ~= nil and post.get ~= nil)"), "true", "関数は包まれても存在する");
    CHECK_EQ_STR(h.Eval("return tostring(net.udpOpen ~= nil)"), "true", "net.udpOpen は従来どおり");
}

// ---------------------------------------------------------------------------
// L2-a レビュー修正
// ---------------------------------------------------------------------------
void EmptyFileKeepsOldVersion()
{
    LuaGameHost h;
    h.LoadGameLua("hits = { starts = 0 }\n");
    h.WriteAsset("scripting.json", "{\"hotReload\":\"preserve\"}");
    Entity e = h.AddEntity("Foo");
    h.Attach(e, "components/Foo.lua", kHooksV1);
    h.Play();
    h.Step(2);
    h.Engine().ReloadChangedScripts();   // 基準
    const int before = std::atoi(SelfField(h, "Foo", "Foo", "ticks").c_str());

    Rewrite(h, "components/Foo.lua", "");   // 0 バイト = 保存の途中
    CHECK(Poll(h) == 0, "0 バイトのファイルは「読めない」として適用しない");
    h.Step(2);
    CHECK_EQ_STR(SelfField(h, "Foo", "Foo", "ticks"), std::to_string(before + 2), "0 バイトでも旧版が動き続ける");
    CHECK(h.Engine().GetReloadError("components/Foo.lua").empty(), "0 バイトは見送るだけでエラーにしない（書き終わるのを待つ）");

    Rewrite(h, "components/Foo.lua", "function OnUpdate(self, dt) self.ticks = self.ticks + 100 end\n");
    CHECK(Poll(h) == 1, "書き終わったら適用される");
    h.Step(1);
    CHECK_EQ_STR(SelfField(h, "Foo", "Foo", "ticks"), std::to_string(before + 2 + 100), "適用後は新しい版");
    CHECK_EQ_STR(H(h, "starts"), "1", "OnStart は 1 回きり");
}

void ModuleFailureKeepsOldAndFixedModuleRevives()
{
    {
        LuaGameHost h;
        h.LoadGameLua("hits = {}\n");
        h.WriteAsset("scripting.json", "{\"hotReload\":\"preserve\"}");
        h.WriteAsset("modules/calc.lua", "return { k = function() return 1 end }\n");
        Entity e = h.AddEntity("Foo");
        h.Attach(e, "components/Foo.lua",
            "local calc = require('calc')\n"
            "function OnStart(self) self.hp = 100 end\n"
            "function OnUpdate(self, dt) self.last = require('calc').k() end\n");
        h.Play();
        h.Step(2);
        h.Engine().ReloadChangedScripts();   // 基準

        Rewrite(h, "modules/calc.lua", "return { k = = }\n");   // 構文エラー
        Poll(h);
        h.Step(1);
        CHECK_EQ_STR(SelfField(h, "Foo", "Foo", "last"), "1", "モジュールの読み直しに失敗しても旧モジュールを使い続ける");
        CHECK_EQ_STR(h.Eval("return require('calc').k()"), "1", "キャッシュは旧モジュールのまま（読み直す前に捨てない）");
        const std::string err = h.Engine().GetReloadError("components/Foo.lua");
        CHECK(!err.empty() && Has(err, "calc"), "失敗は、そのモジュールを使うコンポーネントのエラーとして見える");

        Rewrite(h, "modules/calc.lua", "return { k = function() return 3 end }\n");
        CHECK(Poll(h) == 1, "直して保存するとコンポーネントがリロードされる");
        h.Step(2);
        CHECK_EQ_STR(SelfField(h, "Foo", "Foo", "last"), "3", "直したモジュールの値が反映される");
        CHECK(h.Engine().GetReloadError("components/Foo.lua").empty(), "エラーは消える");
    }
    {
        // 初回から壊れているモジュール（読み込み済みにならない）を直して保存 → それを使うコンポーネントが復活する
        LuaGameHost h;
        h.LoadGameLua("hits = {}\n");
        h.WriteAsset("modules/bad.lua", "return { = }\n");
        Entity e = h.AddEntity("Foo");
        h.Attach(e, "components/Foo.lua",
            "local b = require('bad')\n"
            "function OnStart(self) self.ok = 'yes' end\n");
        h.Play();
        h.Step(2);
        CHECK(h.GetScene().GetRegistry().get<LuaScript>(e.GetHandle()).loadError, "前提: 壊れたモジュールを require して loadError");
        h.Engine().ReloadChangedScripts();   // 基準
        Rewrite(h, "modules/bad.lua", "return { v = 1 }\n");
        CHECK(Poll(h) == 1, "直したモジュールを使うコンポーネントが対象になる（読み込み済みでなくても検知）");
        h.Step(2);
        CHECK(!h.GetScene().GetRegistry().get<LuaScript>(e.GetHandle()).loadError, "loadError が解ける");
        CHECK_EQ_STR(SelfField(h, "Foo", "Foo", "ok"), "yes", "OnStart が走って復活");
    }
}

void OnReloadErrorKeepsPreserve()
{
    LuaGameHost h;
    h.LoadGameLua("hits = { starts = 0 }\n");
    h.WriteAsset("scripting.json", "{\"hotReload\":\"preserve\"}");
    Entity e = h.AddEntity("Foo");
    h.Attach(e, "components/Foo.lua", kHooksV1);
    h.Play();
    h.Step(2);
    h.Engine().ReloadChangedScripts();   // 基準
    const int before = std::atoi(SelfField(h, "Foo", "Foo", "ticks").c_str());

    Rewrite(h, "components/Foo.lua",
        "function OnUpdate(self, dt) self.ticks = self.ticks + 10 end\n"
        "function OnReload(self) error('reload boom') end\n");
    Poll(h);
    CHECK(!h.GetScene().GetRegistry().get<LuaScript>(e.GetHandle()).loadError, "OnReload のエラーでは loadError を立てない（方針 A）");
    CHECK(Has(h.Engine().GetReloadError("components/Foo.lua"), "reload boom"), "OnReload のエラーは記録される");
    bool shown = false;
    for (const auto& se : h.Engine().CollectScriptErrors())
        if (se.reloadFailed && Has(se.message, "reload boom")) shown = true;
    CHECK(shown, "get_script_errors（reloadFailed）に出る");
    h.Step(1);
    CHECK_EQ_STR(SelfField(h, "Foo", "Foo", "ticks"), std::to_string(before + 10), "新しい版の OnUpdate は動き続ける");
    CHECK_EQ_STR(h.Eval("return tostring(scene:findEntity('Foo'):getScript('Foo') ~= nil)"), "true", "getScript は self を返す");

    // 次の保存もまた preserve（restart に落ちて self を失わない）
    h.Eval("scene:findEntity('Foo'):getScript('Foo').hp = 55");
    Rewrite(h, "components/Foo.lua", "function OnUpdate(self, dt) self.ticks = self.ticks + 1 end\n");
    CHECK(Poll(h) == 1, "次の保存が適用される");
    CHECK_EQ_STR(SelfField(h, "Foo", "Foo", "hp"), "55", "self が残っている（preserve のまま）");
    CHECK_EQ_STR(H(h, "starts"), "1", "OnStart は呼ばれていない");
    CHECK(h.Engine().GetReloadError("components/Foo.lua").empty(), "成功するとエラーは消える");
}

void ReloadCancelsOnlyNewTimers()
{
    LuaGameHost h;
    h.LoadGameLua("hits = { old = 0, top = 0, fail = 0 }\n");
    h.WriteAsset("scripting.json", "{\"hotReload\":\"preserve\"}");
    Entity e = h.AddEntity("Foo");
    h.Attach(e, "components/Foo.lua", "function OnStart(self) time.every(0.1, function() hits.old = hits.old + 1 end) end\n");
    h.Play();
    h.Step(1);
    h.Engine().ReloadChangedScripts();   // 基準

    // OnReload 無しの版: トップレベルが作ったタイマーだけ取り消す。旧版のタイマーは残る
    Rewrite(h, "components/Foo.lua", "time.every(0.1, function() hits.top = hits.top + 1 end)\nfunction OnStart(self) end\n");
    CHECK(Poll(h) == 1, "OnReload 無しの版へ差し替え");
    h.Eval("hits.old = 0");
    h.Step(30);
    CHECK(std::atoi(H(h, "old").c_str()) >= 4, "旧版のタイマーは残る");
    CHECK_EQ_STR(H(h, "top"), "0", "トップレベルが新しく作ったタイマーは取り消される");

    // 失敗した版: 途中まで作ったタイマーも取り消す
    Rewrite(h, "components/Foo.lua", "time.every(0.1, function() hits.fail = hits.fail + 1 end)\nerror('x')\n");
    Poll(h);
    h.Eval("hits.old = 0");
    h.Step(30);
    CHECK_EQ_STR(H(h, "fail"), "0", "失敗した版が途中まで作ったタイマーは取り消される");
    CHECK(std::atoi(H(h, "old").c_str()) >= 4, "失敗しても旧版のタイマーは動き続ける");
}

void RequireCaseInsensitiveAndEmptyModule()
{
    LuaGameHost h;
    h.LoadGameLua("hits = {}\n");
    h.WriteAsset("modules/util.lua", "UTILCOUNT = (UTILCOUNT or 0) + 1\nreturn {}\n");
    h.Play();
    CHECK_EQ_STR(h.Eval("require('Util'); require('util'); return UTILCOUNT"), "1", "require: 大文字小文字の違いで 2 回実行しない");

    h.WriteAsset("modules/blank.lua", "");
    CHECK(Has(h.Eval("return require('blank')"), "ERROR"), "require: 空のモジュールはエラー");
    h.WriteAsset("modules/blank.lua", "return 7\n");
    CHECK_EQ_STR(h.Eval("return require('blank')"), "7", "require: 空のときはキャッシュされない（直せば読める）");
}

void DestroyRemovesDescendantsAndQueueCap()
{
    LuaGameHost h;
    h.LoadGameLua("hits = { d = 0 }\n");
    Entity a = h.AddEntity("A");
    Entity b = h.AddEntity("B");
    Entity c = h.AddEntity("C");
    h.Attach(a, "components/D.lua", "function OnDestroy(self) hits.d = hits.d + 1 end\n");
    h.Attach(b, "components/D.lua", "function OnDestroy(self) hits.d = hits.d + 1 end\n");
    h.Attach(c, "components/Sink.lua", "function OnMessage(self, name) end\n");
    h.Play();
    h.Step(1);
    h.Eval("scene:findEntity('B'):setParent(scene:findEntity('A'))");
    h.Eval("local a = scene:findEntity('A'); local b = scene:findEntity('B'); a:destroy(); hits.v = tostring(a:isValid()) .. tostring(b:isValid())");
    CHECK_EQ_STR(H(h, "v"), "falsefalse", "destroy は子孫も消す");
    CHECK_EQ_STR(H(h, "d"), "2", "子にも OnDestroy が呼ばれる");
    for (auto [en, tf] : h.GetScene().GetRegistry().view<Transform>().each())
        CHECK(tf.parent == entt::null || h.GetScene().GetRegistry().valid(tf.parent), "消えた親を指す Transform.parent は残らない");

    CHECK(Has(h.Eval("return scene:findEntity('C'):destroy('x')"), "ERROR"), "destroy(delay) に数値以外を渡すとエラー");
    CHECK(Has(h.Eval("local e = scene:findEntity('C'); for i = 1, 5000 do e:send('x') end"), "ERROR"), "send は 1 フレーム 4096 件まで（超えると Lua エラー）");
}

void EmitReservedExtraKey()
{
    LuaGameHost h;
    h.LoadGameLua("hits = {}\n");
    h.Play();
    h.Eval("events:on('e', function(d) hits.a = d.a; hits.x = tostring(d.__extra) end, { global = true }); "
           "events:emit('e', { a = 1, __extra = 5, list = { 1, 2 } })");
    CHECK_EQ_STR(H(h, "a"), "1.0", "emit: 通常のキーは届く");
    CHECK_EQ_STR(H(h, "x"), "nil", "emit: 予約キー __extra は利用者のデータでも無視する");
}

void ModulePathsLimit()
{
    std::string json = "{\"modulePaths\":[";
    for (int i = 0; i < 17; ++i) { if (i) json += ","; json += "\"p" + std::to_string(i) + "/\""; }
    json += "]}";
    ScriptingConfig c; std::string err;
    CHECK(!ParseScriptingConfig(json, c, err), "modulePaths は 17 件目でエラー");
    CHECK(c.modulePaths.size() == kMaxModulePaths && kMaxModulePaths == 16, "modulePaths は最大 16 件");
}
} // namespace

int main()
{
    ScriptingConfigParsing();
    ScriptingConfigDefaultsPerProject();
    PreserveKeepsStateAndSkipsOnStart();
    PreserveSyntaxErrorKeepsOldVersion();
    RestartModeStillRestarts();
    PreserveOwnedResources();
    PreservePropertiesDiff();
    RequireInEngine();
    ModuleChangeReloadsUsers(false);
    ModuleChangeReloadsUsers(true);
    ModulePathsFromConfig();
    EntityByIdAndSourceEntity();
    GetScriptAndSend();
    DelayedDestroyOfTaggedEntity();
    ParentChildrenFindAllDestroy();
    InstantiateQueuesAndRuns();
    ModulesAcceptBothCallStyles();
    EmptyFileKeepsOldVersion();
    ModuleFailureKeepsOldAndFixedModuleRevives();
    OnReloadErrorKeepsPreserve();
    ReloadCancelsOnlyNewTimers();
    RequireCaseInsensitiveAndEmptyModule();
    DestroyRemovesDescendantsAndQueueCap();
    EmitReservedExtraKey();
    ModulePathsLimit();

    if (g_failed == 0) std::printf("LuaRuntimeTests: %d checks passed\n", g_checks);
    else               std::printf("LuaRuntimeTests: %d / %d FAILED\n", g_failed, g_checks);
    return g_failed == 0 ? 0 : 1;
}
