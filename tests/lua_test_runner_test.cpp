// --lua-test の実行器（src/scripting/LuaTestRunner）のテスト（docs/LUA_POWERUP_PLAN.md E-15 層 2/3）。
//  - 見本プロジェクト（tests/golden/lua_test_project）が全部通る
//  - 失敗の位置（tests/x.test.lua:N:）・Lua のエラー・読み込みエラー・パターン絞り込み・件どうしの分離
//  - JSON と終了コード

#include "scripting/LuaTestRunner.h"
#include "core/SafeRemove.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#ifndef LUA_TEST_GOLDEN_DIR
#error "LUA_TEST_GOLDEN_DIR が要る"
#endif

namespace fs = std::filesystem;
using namespace dx12e;
using json = nlohmann::json;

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

// 一時プロジェクト（%TEMP%/luatest_*）。テスト終了時に必ず消す。
struct TempProject
{
    fs::path base, root;
    TempProject()
    {
        static std::atomic<int> seq{0};
        base = fs::temp_directory_path();
        root = base / ("luatest_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "_" + std::to_string(seq++));
        fs::create_directories(root / "tests");
        fs::create_directories(root / "assets" / "components");
        fs::create_directories(root / "scripts");
        std::ofstream(root / "t.dx12proj", std::ios::binary | std::ios::trunc) << "{}\n";   // RunProject は .dx12proj があるフォルダだけ走らせる
    }
    ~TempProject() { std::error_code ec; saferm::RemoveAll(root, ec, base); }
    void Write(const std::string& rel, const std::string& text)
    {
        const fs::path p = root / rel;
        fs::create_directories(p.parent_path());
        std::ofstream(p, std::ios::binary | std::ios::trunc) << text;
    }
    std::string Path() const { return root.generic_string(); }
};

const luatest::CaseResult* Find(const luatest::Report& r, const char* nameSub)
{
    for (const auto& c : r.cases) if (c.name.find(nameSub) != std::string::npos) return &c;
    return nullptr;
}

void MatchPatternBasics()
{
    CHECK(luatest::MatchPattern("", "anything"), "空なら全部");
    CHECK(luatest::MatchPattern("door", "Door.test.lua :: Door > opens"), "大文字小文字を無視した部分一致");
    CHECK(luatest::MatchPattern("door*opens", "door.test.lua :: Door > opens"), "* は任意の並び");
    CHECK(!luatest::MatchPattern("opens*door", "door.test.lua :: Door > opens"), "* の前後の順序は守る");
    CHECK(!luatest::MatchPattern("zzz", "door.test.lua :: Door"), "合わなければ false");
}

void GoldenProjectPasses()
{
    const auto r = luatest::RunProject(LUA_TEST_GOLDEN_DIR, "");
    for (const auto& c : r.cases) if (!c.passed) std::printf("  golden NG: %s :: %s -> %s\n", c.file.c_str(), c.name.c_str(), c.message.c_str());
    for (const auto& e : r.errors) std::printf("  golden error: %s\n", e.c_str());
    CHECK(r.errors.empty(), "見本プロジェクトにファイル単位のエラーが無い");
    CHECK(r.failed == 0, "見本プロジェクトのテストが全部通る");
    CHECK(r.passed == 6, "見本は 6 件（door 3 + game 3）");
    CHECK(r.Ok(), "Ok()");
    CHECK(r.files.size() == 2, "テストファイル 2 本");

    const auto f = luatest::RunProject(LUA_TEST_GOLDEN_DIR, "door*openHeight");
    CHECK(f.cases.size() == 1 && f.cases[0].name.find("openHeight") != std::string::npos, "パターンで 1 件に絞れる");
    const auto none = luatest::RunProject(LUA_TEST_GOLDEN_DIR, "no-such-test");
    CHECK(!none.errors.empty() && none.cases.empty(), "合うテストが無ければエラー（終了コード 2 になる）");
}

void FailureHasLocation()
{
    TempProject p;
    p.Write("tests/a.test.lua",
        "test('ok', function() expect(1):toBe(1) end)\n"
        "test('ng', function()\n"
        "  local x = 1\n"
        "  expect(x):toBe(2)\n"
        "end)\n"
        "describe('G', function()\n"
        "  test('inner', function() fail('boom') end)\n"
        "end)\n");
    const auto r = luatest::RunProject(p.Path(), "");
    CHECK(r.passed == 1 && r.failed == 2, "1 件通って 2 件失敗");
    const auto* ng = Find(r, "ng");
    CHECK(ng && !ng->passed && Has(ng->message, "tests/a.test.lua:4:"), "失敗の位置が tests/a.test.lua:4:");
    CHECK(ng && Has(ng->message, "期待 2") && Has(ng->message, "実際 1"), "期待と実際が出る");
    const auto* inner = Find(r, "G > inner");
    CHECK(inner && !inner->passed && Has(inner->message, "boom"), "describe の入れ子の名前と fail()");
    CHECK(!r.Ok(), "失敗があれば Ok() は false");
}

void LuaErrorFailsTheTest()
{
    TempProject p;
    p.Write("assets/components/Bad.lua", "function OnUpdate(self, dt)\n  error('bad update')\nend\n");
    p.Write("tests/b.test.lua",
        "test('component error', function()\n"
        "  spawn('E', 'components/Bad.lua')\n"
        "  step(2)\n"
        "  expect(1):toBe(1)\n"
        "end)\n"
        "test('task error', function()\n"
        "  task.spawn(function() wait(0.02); error('task boom') end)\n"
        "  seconds(0.2)\n"
        "end)\n");
    const auto r = luatest::RunProject(p.Path(), "");
    const auto* a = Find(r, "component error");
    CHECK(a && !a->passed && Has(a->message, "components/Bad.lua:2:"), "コンポーネントのエラーは期待が通っても失敗にする（位置つき）");
    const auto* b = Find(r, "task error");
    CHECK(b && !b->passed && Has(b->message, "task boom"), "task のエラーも失敗にする");
}

void LoadErrorsAreReported()
{
    TempProject p;
    p.Write("tests/syntax.test.lua", "test('x', function( end)\n");
    p.Write("tests/ok.test.lua", "test('fine', function() expect(true):toBeTruthy() end)\n");
    const auto r = luatest::RunProject(p.Path(), "");
    CHECK(r.errors.size() == 1 && Has(r.errors[0], "syntax.test.lua"), "構文エラーのファイルはファイル単位のエラー");
    CHECK(r.passed == 1, "ほかのファイルは走る");
    CHECK(!r.Ok(), "エラーがあれば Ok() は false");

    TempProject g;
    g.Write("scripts/game.lua", "error('game boom')\n");
    g.Write("tests/t.test.lua", "test('x', function() end)\n");
    const auto rg = luatest::RunProject(g.Path(), "");
    CHECK(!rg.errors.empty() && Has(rg.errors[0], "game boom"), "game.lua のエラーが報告される");
}

void CasesAreIsolated()
{
    TempProject p;
    p.Write("tests/c.test.lua",
        "test('first', function() counter = (counter or 0) + 1; expect(counter):toBe(1) end)\n"
        "test('second', function() counter = (counter or 0) + 1; expect(counter):toBe(1) end)\n");
    const auto r = luatest::RunProject(p.Path(), "");
    CHECK(r.passed == 2, "グローバルが件どうしで漏れない（毎回 Lua を作り直す）");
}

void StepLimitAndTimers()
{
    TempProject p;
    p.Write("tests/d.test.lua",
        "test('timer fires', function()\n"
        "  local n = 0\n"
        "  time.after(0.5, function() n = n + 1 end)\n"
        "  seconds(0.4); expect(n):toBe(0)\n"
        "  seconds(0.2); expect(n):toBe(1)\n"
        "end)\n"
        "test('toThrow', function() expect(function() error('x') end):toThrow('x') end)\n"
        "test('Vec3 near', function() expect(Vec3.new(1, 2, 3)):toBeNear(Vec3.new(1, 2, 3.00001)) end)\n"
        "test('forever', function() while true do step(1000) end end)\n");
    const auto r = luatest::RunProject(p.Path(), "");
    CHECK(Find(r, "timer fires") && Find(r, "timer fires")->passed, "seconds() で time.after が進む");
    CHECK(Find(r, "toThrow") && Find(r, "toThrow")->passed, "toThrow");
    CHECK(Find(r, "Vec3 near") && Find(r, "Vec3 near")->passed, "Vec3 の toBeNear");
    const auto* f = Find(r, "forever");
    CHECK(f && !f->passed && Has(f->message, "上限"), "step し続けるテストは上限で止まる");
}

void JsonAndExitCodes()
{
    TempProject p;
    p.Write("tests/e.test.lua", "test('pass', function() end)\n");
    const std::string out = (p.root / "out.json").generic_string();
    CHECK(luatest::RunCli(p.Path(), "", out) == 0, "全部通れば 0");
    {
        std::ifstream ifs(out);
        const json j = json::parse(ifs, nullptr, false);
        CHECK(!j.is_discarded() && j.value("ok", false) && j.value("passed", 0) == 1 && j["cases"].size() == 1, "JSON に ok / passed / cases");
        CHECK(j["cases"][0].value("name", "") == "pass" && j["cases"][0].value("file", "") == "e.test.lua", "cases[] に file / name");
    }
    p.Write("tests/e.test.lua", "test('ng', function() expect(1):toBe(2) end)\n");
    CHECK(luatest::RunCli(p.Path(), "", out) == 1, "失敗があれば 1");
    CHECK(luatest::RunCli(p.Path(), "nomatch", out) == 2, "テストが 0 件なら 2");
    CHECK(luatest::RunCli((p.root / "missing").generic_string(), "", out) == 2, "プロジェクトが無ければ 2");
}
// 高1: .dx12proj が無いフォルダは走らせない
void RejectsFolderWithoutProjectFile()
{
    TempProject p;
    std::error_code ec;
    fs::remove(p.root / "t.dx12proj", ec);
    p.Write("tests/a.test.lua", "test('x', function() end)\n");
    const auto r = luatest::RunProject(p.Path(), "");
    CHECK(r.cases.empty() && !r.errors.empty() && Has(r.errors[0], ".dx12proj"), ".dx12proj が無いフォルダは実行しない");
    CHECK(luatest::RunCli(p.Path(), "", (p.root / "o.json").generic_string()) == 2, "終了コード 2");
}

// 高1: テストが saves/ に書いても実プロジェクトの saves は変わらない
void SavesAreRedirected()
{
    TempProject p;
    p.Write("tests/s.test.lua",
        "test('writes saves', function()\n"
        "  local ok = fs.write('saves/leak_check.txt', 'x')\n"
        "  expect(ok):toBeTruthy()\n"
        "end)\n");
    const auto r = luatest::RunProject(p.Path(), "");
    CHECK(r.passed == 1 && r.failed == 0, "saves への書き込み自体は通る（一時フォルダへ向く）");
    CHECK(!fs::exists(p.root / ".dx12" / "saves" / "leak_check.txt"), "実プロジェクトの saves に書かれていない");
}

// 中7: 1 件の締め切り・全体の締め切り
void Deadlines()
{
    TempProject p;
    p.Write("tests/t.test.lua",
        "test('a slow', function() while true do step(1) end end)\n"
        "test('b fast', function() expect(1):toBe(1) end)\n");
    luatest::Options o;
    o.perTestSec = 0.3;
    const auto r = luatest::RunProject(p.Path(), "", o);
    const auto* slow = Find(r, "a slow");
    CHECK(slow && !slow->passed && Has(slow->message, "時間切れ"), "締め切りを超えたテストは失敗として記録される");
    CHECK(Find(r, "b fast") && Find(r, "b fast")->passed, "次のテストへ進む");

    luatest::Options o2;
    o2.totalSec = 0.001;
    const auto r2 = luatest::RunProject(p.Path(), "", o2);
    bool sawTotal = false;
    for (const auto& e : r2.errors) if (Has(e, "全体の締め切り")) sawTotal = true;
    CHECK(sawTotal, "全体の締め切りを超えたらそこまでの結果で止まりエラーに出る");
    const std::string out = (p.root / "o2.json").generic_string();
    CHECK(luatest::RunCli(p.Path(), "", out, o2) == 2, "全体の締め切りでも JSON を出して 2");
    CHECK(fs::exists(out), "JSON が書かれている");
}
} // namespace

int main()
{
    RejectsFolderWithoutProjectFile();
    SavesAreRedirected();
    Deadlines();
    MatchPatternBasics();
    GoldenProjectPasses();
    FailureHasLocation();
    LuaErrorFailsTheTest();
    LoadErrorsAreReported();
    CasesAreIsolated();
    StepLimitAndTimers();
    JsonAndExitCodes();

    if (g_failed == 0) std::printf("LuaTestRunnerTests: %d checks passed\n", g_checks);
    else               std::printf("LuaTestRunnerTests: %d / %d FAILED\n", g_failed, g_checks);
    return g_failed == 0 ? 0 : 1;
}
