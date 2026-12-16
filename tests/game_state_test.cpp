// ゲーム状態の永続化とライフサイクル（レーン G）のテスト。足場は tests/lua_game_fixture.h（LuaGameHost。GPU 不要）。
//
//  [1] セーブスロットのファイル入出力（名前の検査・往復・壊れたファイル・知らない版・一時ファイル→置き換え・一覧）
//  [2] game.state: 型チェックの名指しエラー・シーン切替（Lua state の作り直し）をまたいで残る・Play 開始 / Stop で空になる
//  [3] game.saveState / loadState / hasState / deleteState の往復・壊れたファイル・不正なスロット名
//  [4] コールバック: FixedUpdate → Update → LateUpdate の順・持っていないスクリプトは呼ばれない・game.lua のグローバル版
//  [5] 接触コールバック: Enter / Stay / Exit が配られる（Stay は触れている間、Enter / Exit は 1 回ずつ）・self 向きの法線
//
// 物理側（Enter / Stay / Exit が 1 回ずつ溜まること・OnFixedUpdate のフック）は PhysicsSystemTests の TestScriptContacts。
// 実行: ctest --output-on-failure -R GameState

#include "lua_game_fixture.h"
#include "scripting/GameStateFile.h"
#include "scripting/ScriptCallbacks.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

using namespace dx12e;
using dx12e::test::LuaGameHost;
namespace gs = dx12e::gamestate;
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
fs::path TempDir(const char* tag)
{
    static int seq = 0;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    fs::path p = fs::temp_directory_path() / (std::string("gamestate_") + tag + "_" + std::to_string(stamp) + "_" + std::to_string(seq++));
    fs::create_directories(p);
    return p;
}
void RemoveDir(const fs::path& p) { std::error_code ec; fs::remove_all(p, ec); }

// ---- [1] ファイル入出力（純ロジック）----
void TestFileIo()
{
    std::string why;
    CHECK(gs::IsValidSlotName("slot1"), "英数字は通る");
    CHECK(gs::IsValidSlotName("auto_save-2"), "_ と - は通る");
    CHECK(!gs::IsValidSlotName("", &why), "空は不可");
    CHECK(!gs::IsValidSlotName("../x", &why), "パス区切りと . は不可");
    CHECK(!gs::IsValidSlotName("a b"), "空白は不可");
    CHECK(!gs::IsValidSlotName(std::string(65, 'a')), "65 文字は不可");
    CHECK(gs::IsValidSlotName(std::string(64, 'a')), "64 文字は可");

    const fs::path dir = TempDir("io");
    nlohmann::json st = { {"score", 120}, {"name", "ゆうこ"}, {"flags", {true, false}}, {"nested", {{"a", {1, 2, 3}}}} };
    std::string err;
    CHECK(gs::SaveSlot(dir, "s1", st, err), "保存できる");
    CHECK(gs::HasSlot(dir, "s1"), "保存したら有る");
    CHECK(!fs::exists(gs::SlotPath(dir, "s1").string() + ".tmp"), "一時ファイルが残らない");

    nlohmann::json back;
    CHECK(gs::LoadSlot(dir, "s1", back, err), "読める");
    CHECK(back == st, "往復で同じ");

    // 上書き（一時ファイル→置き換え）
    nlohmann::json st2 = { {"score", 999} };
    CHECK(gs::SaveSlot(dir, "s1", st2, err), "上書きできる");
    CHECK(gs::LoadSlot(dir, "s1", back, err) && back == st2, "上書き後の中身");

    // 壊れたファイル・知らない版・state 欠落
    const auto writeRaw = [&](const char* slot, const std::string& text) {
        std::ofstream f(gs::SlotPath(dir, slot), std::ios::binary | std::ios::trunc);
        f << text;
    };
    writeRaw("broken", "{ not json");
    CHECK(!gs::LoadSlot(dir, "broken", back, err) && err.find("壊れ") != std::string::npos, "壊れた JSON は理由つきで失敗");
    writeRaw("future", R"({"version": 99, "state": {}})");
    CHECK(!gs::LoadSlot(dir, "future", back, err) && err.find("99") != std::string::npos, "知らない版は版を名指しで失敗");
    writeRaw("nover", R"({"state": {}})");
    CHECK(!gs::LoadSlot(dir, "nover", back, err), "version 欠落は失敗");
    writeRaw("nostate", R"({"version": 1})");
    CHECK(!gs::LoadSlot(dir, "nostate", back, err) && err.find("state") != std::string::npos, "state 欠落は失敗");
    CHECK(!gs::LoadSlot(dir, "missing", back, err), "無いスロットは失敗");

    const auto slots = gs::ListSlots(dir);
    CHECK(slots.size() == 5, "一覧は s1 / broken / future / nover / nostate の 5 件（一時ファイルを含まない）");
    CHECK(!slots.empty() && slots.front() == "broken", "一覧は名前順");
    CHECK(gs::DeleteSlot(dir, "s1") && !gs::HasSlot(dir, "s1"), "削除できる");
    CHECK(!gs::DeleteSlot(dir, "s1"), "無いものの削除は false");
    RemoveDir(dir);
}

// ---- [2] game.state ----
void TestStateRetention()
{
    LuaGameHost h;
    h.Play();
    CHECK_EQ_STR(h.Eval("return type(game.state)"), "table", "game.state は最初から空のテーブル");
    CHECK_EQ_STR(h.Eval("game.state.score = 42; game.state.stage = {n = 3, name = 'ねこ'}; game.state.flag = true; return 'ok'"), "ok", "書ける");

    // シーン切替（Shutdown → Initialize で Lua state は作り直される）をまたいで残る
    h.Engine().Shutdown();
    h.Engine().Initialize(&h.GetScene(), nullptr, nullptr, nullptr, nullptr, PathResolver::AssetsDir());
    CHECK_EQ_STR(h.Eval("return game.state.score"), "42", "数値が残る");
    CHECK_EQ_STR(h.Eval("return game.state.stage.name"), "ねこ", "入れ子の文字列が残る");
    CHECK_EQ_STR(h.Eval("return tostring(game.state.flag)"), "true", "真偽が残る");

    // Initialize だけ（Shutdown を通らない作り直し）でも残る
    h.Eval("game.state.score = 43");
    h.Engine().Initialize(&h.GetScene(), nullptr, nullptr, nullptr, nullptr, PathResolver::AssetsDir());
    CHECK_EQ_STR(h.Eval("return game.state.score"), "43", "Initialize だけでも残る");

    // MCP の取得・書き換え
    std::string text, err;
    CHECK(h.Engine().GameStateJsonText(text, err), "JSON で取り出せる");
    CHECK(text.find("\"score\":43") != std::string::npos, "JSON に score が入る");
    CHECK(h.Engine().SetGameStateJsonText(R"({"score": 7, "extra": [1, 2]})", err), "JSON で差し替えられる");
    CHECK_EQ_STR(h.Eval("return game.state.score"), "7", "差し替え後の値");
    CHECK_EQ_STR(h.Eval("return game.state.extra[2]"), "2", "差し替え後の配列");
    CHECK_EQ_STR(h.Eval("return tostring(game.state.stage)"), "nil", "差し替えで古いキーは消える");
    CHECK(!h.Engine().SetGameStateJsonText("[1,2]", err), "オブジェクト以外は断る");

    // Play の開始（ClearBlackboard）で空
    h.Engine().ClearBlackboard();
    CHECK_EQ_STR(h.Eval("return tostring(next(game.state))"), "nil", "Play 開始で空になる");

    // Stop で捨てる
    h.Eval("game.state.x = 1");
    h.Engine().OnPlayStop();
    CHECK_EQ_STR(h.Eval("return tostring(next(game.state))"), "nil", "Stop で空になる");
    h.Engine().Shutdown();
    h.Engine().Initialize(&h.GetScene(), nullptr, nullptr, nullptr, nullptr, PathResolver::AssetsDir());
    CHECK_EQ_STR(h.Eval("return tostring(next(game.state))"), "nil", "Stop のあとに作り直しても戻ってこない");
}

void TestStateTypeErrors()
{
    LuaGameHost h;
    const fs::path dir = TempDir("types");
    h.Engine().SetGameStateDir([dir] { const auto u8 = dir.u8string(); return std::string(u8.begin(), u8.end()); });
    h.Play();

    // 関数: 場所を名指し
    h.Eval("game.state.inventory = { slots = { onUse = function() end } }");
    std::string r = h.Eval("local ok, err = game.saveState('t1'); return tostring(ok) .. '|' .. tostring(err)");
    CHECK(r.rfind("false|", 0) == 0, "関数を含むと保存は false");
    CHECK(r.find("inventory.slots.onUse") != std::string::npos, "エラーに場所（inventory.slots.onUse）が入る");
    CHECK(!gs::HasSlot(dir, "t1"), "失敗したらファイルは作らない");

    // 循環参照
    h.Eval("game.state.inventory = nil; local a = {}; a.me = a; game.state.loop = a");
    r = h.Eval("local ok, err = game.saveState('t2'); return tostring(ok) .. '|' .. tostring(err)");
    CHECK(r.rfind("false|", 0) == 0, "循環参照は保存できない");
    CHECK(r.find("loop") != std::string::npos, "循環のエラーに場所（loop）が入る");

    // テーブル以外を入れた
    h.Eval("game.state = 5");
    r = h.Eval("local ok, err = game.saveState('t3'); return tostring(ok) .. '|' .. tostring(err)");
    CHECK(r.rfind("false|", 0) == 0 && r.find("game.state") != std::string::npos, "game.state がテーブルでないと名指しで失敗");

    // 不正なスロット名
    h.Eval("game.state = {}");
    r = h.Eval("local ok, err = game.saveState('../evil'); return tostring(ok) .. '|' .. tostring(err)");
    CHECK(r.rfind("false|", 0) == 0, "不正なスロット名は断る");
    RemoveDir(dir);
}

// ---- [3] saveState / loadState ----
void TestSlots()
{
    LuaGameHost h;
    const fs::path dir = TempDir("slots");
    h.Engine().SetGameStateDir([dir] { const auto u8 = dir.u8string(); return std::string(u8.begin(), u8.end()); });
    h.Play();

    h.Eval("game.state.score = 120; game.state.party = { 'a', 'b', 'c' }; game.state.opts = { hard = true, vol = 0.5 }");
    CHECK_EQ_STR(h.Eval("return tostring(game.saveState('s1'))"), "true", "保存できる");
    CHECK_EQ_STR(h.Eval("return tostring(game.hasState('s1'))"), "true", "hasState");
    CHECK(h.Engine().ListGameStateSlots().size() == 1, "スロット一覧に出る");

    h.Eval("game.state.score = 0; game.state.party = nil; game.state.opts = nil");
    CHECK_EQ_STR(h.Eval("return tostring(game.loadState('s1'))"), "true", "読み込める");
    CHECK_EQ_STR(h.Eval("return game.state.score"), "120", "数値が戻る");
    CHECK_EQ_STR(h.Eval("return #game.state.party .. game.state.party[3]"), "3c", "配列が戻る");
    CHECK_EQ_STR(h.Eval("return tostring(game.state.opts.hard) .. game.state.opts.vol"), "true0.5", "入れ子が戻る");

    // 壊れたファイル
    {
        std::ofstream f(gs::SlotPath(dir, "bad"), std::ios::binary | std::ios::trunc);
        f << "{ definitely not json";
    }
    const std::string r = h.Eval("local ok, err = game.loadState('bad'); return tostring(ok) .. '|' .. tostring(err)");
    CHECK(r.rfind("false|", 0) == 0 && r.find("壊れ") != std::string::npos, "壊れたファイルは false と理由");
    CHECK_EQ_STR(h.Eval("return game.state.score"), "120", "読み込みに失敗しても今の state は壊れない");
    CHECK_EQ_STR(h.Eval("return tostring(game.loadState('nothing'))"), "false", "無いスロットは false");

    CHECK_EQ_STR(h.Eval("return tostring(game.deleteState('s1'))"), "true", "削除できる");
    CHECK_EQ_STR(h.Eval("return tostring(game.hasState('s1'))"), "false", "削除後は無い");
    RemoveDir(dir);
}

// ---- [4] コールバックの順番 ----
void TestCallbackOrder()
{
    LuaGameHost h;
    h.LoadGameLua(
        "function OnStart() game.state.log = '' end\n"
        "function OnFixedUpdate(dt) game.state.log = game.state.log .. 'f' end\n"
        "function OnLateUpdate(dt) game.state.log = game.state.log .. 'l' end\n");
    Entity a = h.AddEntity("A");
    h.Attach(a, "components/a.lua",
        "function OnFixedUpdate(self, dt) game.state.log = game.state.log .. 'F' end\n"
        "function OnUpdate(self, dt) game.state.log = game.state.log .. 'U' end\n"
        "function OnLateUpdate(self, dt) game.state.log = game.state.log .. 'L' end\n");
    Entity b = h.AddEntity("B");
    h.Attach(b, "components/b.lua",
        "function OnUpdate(self, dt) game.state.updates = (game.state.updates or 0) + 1 end\n");   // 任意コールバックを持たない
    h.Play();
    constexpr float dt = 1.0f / 60.0f;

    h.Step(1);   // 最初のフレームで初期化される。ここまでの記録は捨てる
    h.Eval("game.state.log = ''; game.state.updates = 0");

    // 1 フレーム: 固定ステップ（物理の前）→ OnUpdate → OnLateUpdate
    h.Engine().CallFixedUpdate(dt);
    h.Step(1, dt);
    h.Engine().CallLateUpdate(dt);
    CHECK_EQ_STR(h.Eval("return game.state.log"), "fFUlL", "順番は FixedUpdate → Update → LateUpdate（game.lua → コンポーネントの順）");
    CHECK_EQ_STR(h.Eval("return game.state.updates"), "1", "持っていないスクリプトの OnUpdate は従来どおり");

    // 固定ステップは 1 フレームに複数回走ってよい
    h.Eval("game.state.log = ''");
    h.Engine().CallFixedUpdate(dt);
    h.Engine().CallFixedUpdate(dt);
    CHECK_EQ_STR(h.Eval("return game.state.log"), "fFfF", "固定ステップごとに呼ばれる");

    // ComputeMask: 持っているものだけがビットに立つ
    auto& reg = h.GetScene().GetRegistry();
    CHECK(reg.get<LuaScript>(a.GetHandle()).cbMask == (scriptcb::FixedUpdate | scriptcb::LateUpdate), "a のマスク");
    CHECK(reg.get<LuaScript>(b.GetHandle()).cbMask == 0, "b は何も持たない = コストがかからない");

    // 無効にしたコンポーネントは呼ばれない
    reg.get<LuaScript>(a.GetHandle()).enabled = false;
    h.Eval("game.state.log = ''");
    h.Engine().CallFixedUpdate(dt);
    CHECK_EQ_STR(h.Eval("return game.state.log"), "f", "無効なコンポーネントは呼ばれない");
}

// ---- [5] 接触コールバック ----
void TestContactCallbacks()
{
    LuaGameHost h;
    Entity a = h.AddEntity("Crate");
    h.Attach(a, "components/crate.lua",
        "function OnStart(self) game.state.c = { enter = 0, stay = 0, exit = 0 } end\n"
        "function OnContactEnter(self, other, contact)\n"
        "  game.state.c.enter = game.state.c.enter + 1\n"
        "  game.state.c.other = other.name\n"
        "  game.state.c.ny = contact.normal.y\n"
        "  game.state.c.impulse = contact.impulse\n"
        "  game.state.c.px = contact.point.x\n"
        "end\n"
        "function OnContactStay(self, other, contact) game.state.c.stay = game.state.c.stay + 1 end\n"
        "function OnContactExit(self, other, contact) game.state.c.exit = game.state.c.exit + 1 end\n");
    Entity floor = h.AddEntity("Floor");
    h.Attach(floor, "components/floor.lua", "function OnUpdate(self, dt) end\n");
    h.Play();
    h.Step(1);   // 初期化

    auto& reg = h.GetScene().GetRegistry();
    CHECK(reg.get<LuaScript>(a.GetHandle()).cbMask == scriptcb::AnyContact, "Crate は接触の 3 つを持つ");

    const DirectX::XMFLOAT3 p{ 1.5f, 0.0f, 0.0f };
    const DirectX::XMFLOAT3 up{ 0.0f, 1.0f, 0.0f };
    h.Engine().DeliverContact(0, a.GetHandle(), floor.GetHandle(), p, up, 12.5f);   // Enter
    for (int i = 0; i < 3; ++i) h.Engine().DeliverContact(1, a.GetHandle(), floor.GetHandle(), p, up, 0.0f);   // Stay × 3
    h.Engine().DeliverContact(2, a.GetHandle(), floor.GetHandle(), p, up, 0.0f);   // Exit
    CHECK_EQ_STR(h.Eval("return game.state.c.enter"), "1", "Enter は 1 回");
    CHECK_EQ_STR(h.Eval("return game.state.c.stay"), "3", "Stay は触れている間");
    CHECK_EQ_STR(h.Eval("return game.state.c.exit"), "1", "Exit は 1 回");
    CHECK_EQ_STR(h.Eval("return game.state.c.other"), "Floor", "other は相手の Entity");
    CHECK_EQ_STR(h.Eval("return game.state.c.ny"), "1.0", "contact.normal");
    CHECK_EQ_STR(h.Eval("return game.state.c.impulse"), "12.5", "contact.impulse");
    CHECK_EQ_STR(h.Eval("return game.state.c.px"), "1.5", "contact.point");

    // 持っていないスクリプト（Floor）へは何も起きない・エラーにもならない
    h.Engine().DeliverContact(0, floor.GetHandle(), a.GetHandle(), p, up, 1.0f);
    CHECK_EQ_STR(h.Eval("return game.state.c.enter"), "1", "コールバックを持たない相手には配らない");

    // 消えた相手は飛ばす
    const entt::entity gone = reg.create();
    reg.destroy(gone);
    h.Engine().DeliverContact(0, a.GetHandle(), gone, p, up, 1.0f);
    CHECK_EQ_STR(h.Eval("return game.state.c.enter"), "1", "消えたエンティティは飛ばす");
}
} // namespace

int main()
{
    TestFileIo();
    TestStateRetention();
    TestStateTypeErrors();
    TestSlots();
    TestCallbackOrder();
    TestContactCallbacks();

    std::printf("%s: %d checks, %d failures\n", g_failed == 0 ? "PASS" : "FAIL", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
