// Lua のサンドボックス（scripting/ScriptSandbox.cpp）と実行時間の上限（scripting/ScriptBudget.cpp）のテスト。
//
// 守りたいこと:
//  - Lua から OS のコマンド・任意のファイルを触れない
//      io / os / dofile / loadfile / package / require / debug / string.dump が無い
//      load はテキストだけ（バイトコードは読めない）
//  - 代わりの fs.* は assets 相対の読み取りと saves/ への書き込みだけで、
//      '..'・絶対パス・ドライブ指定・'\'・シンボリックリンクで外へ出られない
//  - 無限ループは上限で止まり、エンジン（Lua state）は使い続けられる
//      （pcall で握りつぶしても・コルーチンの中でも止まる）

#include "scripting/ScriptBudget.h"
#include "scripting/ScriptSandbox.h"

#pragma warning(push)
#pragma warning(disable: 4100 4189 4244 4267 4996)
#ifndef SOL_ALL_SAFETIES_ON
#define SOL_ALL_SAFETIES_ON 1
#endif
#include <sol/sol.hpp>
#pragma warning(pop)

#include "core/SafeRemove.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <string>
#include <vector>

using namespace dx12e;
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

namespace
{
// Lua の式を評価して tostring した結果を返す。失敗は "ERROR: ..."。
std::string Eval(sol::state& lua, const std::string& code)
{
    sol::protected_function_result r = lua.safe_script("return tostring((function() " + code + " end)())",
                                                        sol::script_pass_on_error);
    if (!r.valid())
    {
        sol::error e = r;
        return std::string("ERROR: ") + e.what();
    }
    return r.get<std::string>();
}

int DumpWriter(lua_State*, const void* p, size_t sz, void* ud)
{
    static_cast<std::string*>(ud)->append(static_cast<const char*>(p), sz);
    return 0;
}

// `return 42` のバイトコード（サンドボックスをかける前の別 state で作る）
std::string MakeBytecode()
{
    sol::state tmp;
    tmp.open_libraries(sol::lib::base);
    luaL_loadstring(tmp.lua_state(), "return 42");
    std::string out;
    lua_dump(tmp.lua_state(), DumpWriter, &out, 0);
    lua_pop(tmp.lua_state(), 1);
    return out;
}

bool Has(const std::string& s, const char* sub) { return s.find(sub) != std::string::npos; }
} // namespace

int main()
{
    const fs::path base = fs::temp_directory_path() / ("dx12_lua_sandbox_test_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const fs::path savesRoot = base / "project" / "saves";
    const fs::path outside   = base / "outside";
    fs::create_directories(savesRoot);
    fs::create_directories(outside);

    const std::string bytecode = MakeBytecode();
    CHECK(!bytecode.empty(), "テスト用バイトコードを作れた");

    // assets の代わり（vfs 相当）
    std::map<std::string, std::string> assets{ { "kart/track.txt", "width 12\n" }, { "bgm/a.mid", "MThd" } };

    sol::state lua;
    lua.open_libraries(sol::lib::base, sol::lib::math, sol::lib::string, sol::lib::table, sol::lib::coroutine);
    // 比較用: サンドボックスの前は string.dump がある
    CHECK(Eval(lua, "return type(string.dump)") == "function", "前提: サンドボックス前は string.dump がある");
    luasandbox::ApplySandbox(lua);
    {
        luasandbox::FsConfig cfg;
        cfg.readAsset = [&](const std::string& rel, std::vector<std::uint8_t>& out) {
            auto it = assets.find(rel);
            if (it == assets.end()) return false;
            out.assign(it->second.begin(), it->second.end());
            return true;
        };
        cfg.existsAsset = [&](const std::string& rel) { return assets.count(rel) != 0; };
        cfg.listAsset = [&](const std::string& dir) {
            std::vector<std::string> v;
            for (auto& [k, val] : assets)
                if (k.rfind(dir + "/", 0) == 0) v.push_back(k.substr(dir.size() + 1));
            return v;
        };
        cfg.savesRoot = [&]() { return savesRoot; };
        cfg.maxWriteBytes = 1024;
        luasandbox::RegisterFs(lua, std::move(cfg));
    }
    scriptbudget::Install(lua.lua_state());
    lua["BYTECODE"] = bytecode;

    // ---- 使えないもの ----
    for (const char* name : { "io", "os", "dofile", "loadfile", "loadstring", "package", "require", "debug" })
        CHECK(Eval(lua, std::string("return type(") + name + ")") == "nil", name);
    CHECK(Eval(lua, "return type(string.dump)") == "nil", "string.dump が無い");
    CHECK(Eval(lua, "return type(getmetatable('').__index.dump)") == "nil", "文字列メソッド経由の dump も無い");
    CHECK(Eval(lua, "return rawget(_G, 'io') == nil and rawget(_G, 'os') == nil") == "true", "_G に io / os が無い");
    CHECK(Has(Eval(lua, "return io.popen('cmd')"), "ERROR"), "io.popen は呼べない");
    CHECK(Has(Eval(lua, "return os.execute('cmd')"), "ERROR"), "os.execute は呼べない");

    // ---- load はテキストだけ ----
    CHECK(Eval(lua, "return load('return 1 + 2')()") == "3", "load(テキスト) は動く");
    CHECK(Eval(lua, "local f = load('return x', 'c', 't', { x = 7 }); return f()") == "7", "load の env 引数は通る");
    CHECK(Eval(lua, "local f, err = load(BYTECODE); return tostring(f) .. '|' .. tostring(err)").rfind("nil|", 0) == 0,
          "load(バイトコード) は読めない");
    CHECK(Eval(lua, "local f, err = load(BYTECODE, 'x', 'b'); return tostring(f)") == "nil", "mode='b' と書いても読めない");
    CHECK(Eval(lua, "local f, err = load(BYTECODE, 'x', 'bt'); return tostring(f)") == "nil", "mode='bt' と書いても読めない");
    CHECK(Eval(lua, "local f = load(function() return nil end); return type(f)") == "function", "load(関数) の空チャンクは通る");

    // ---- fs: assets の読み取り ----
    CHECK(Eval(lua, "return fs.read('kart/track.txt')") == "width 12\n", "fs.read(assets)");
    CHECK(Eval(lua, "local s, e = fs.read('kart/none.txt'); return tostring(s) .. '|' .. tostring(e)").rfind("nil|", 0) == 0,
          "無いファイルは nil, エラー");
    CHECK(Eval(lua, "return fs.exists('kart/track.txt')") == "true", "fs.exists(assets)");
    CHECK(Eval(lua, "return fs.exists('kart/none.txt')") == "false", "fs.exists(無い)");
    CHECK(Eval(lua, "return table.concat(fs.list('bgm'), ',')") == "a.mid", "fs.list(assets)");

    // ---- fs: saves への書き込み ----
    CHECK(Eval(lua, "return fs.write('saves/note.txt', 'こんにちは')") == "true", "fs.write(saves)");
    CHECK(fs::exists(savesRoot / "note.txt"), "saves の中にファイルができた");
    CHECK(Eval(lua, "return fs.read('saves/note.txt')") == "こんにちは", "書いたものを読み戻せる");
    CHECK(Eval(lua, "return fs.write('saves/sub/dir/a.txt', 'x')") == "true", "saves の下のフォルダは作られる");
    CHECK(Eval(lua, "return fs.exists('saves/sub/dir/a.txt')") == "true", "fs.exists(saves)");
    CHECK(Has(Eval(lua, "return table.concat(fs.list('saves'), ',')"), "note.txt"), "fs.list(saves)");
    CHECK(Eval(lua, "return fs.write('saves/big.txt', string.rep('x', 2000))") == "false", "書き込みサイズの上限");

    // ---- fs: 外へ出られない ----
    struct Bad { const char* rel; const char* why; };
    for (const Bad& b : std::initializer_list<Bad>{
             { "../outside/x.txt", "親フォルダ" }, { "saves/../../outside/x.txt", "saves から親へ" },
             { "saves/a/../../../outside/x.txt", "深い .." }, { "/outside/x.txt", "絶対パス" },
             { "C:/Windows/win.ini", "ドライブ" }, { "C:\\Windows\\win.ini", "ドライブ(\\)" },
             { "saves\\..\\x.txt", "バックスラッシュ" }, { "\\\\server\\share\\x", "UNC" },
             { "saves/x.txt:stream", "代替ストリーム" }, { "saves/con", "デバイス名" }, { "", "空" } })
    {
        lua["P"] = std::string(b.rel);   // Lua の文字列リテラルのエスケープに巻き込まれないよう、グローバル経由で渡す
        const std::string r = Eval(lua, "local s, e = fs.read(P); return tostring(s)");
        CHECK(r == "nil", (std::string("fs.read は拒否: ") + b.why).c_str());
        const std::string w = Eval(lua, "local ok, e = fs.write(P, 'evil'); return tostring(ok)");
        CHECK(w == "false", (std::string("fs.write は拒否: ") + b.why).c_str());
    }
    CHECK(Eval(lua, "return fs.exists('../outside')") == "false", "fs.exists('..') は false");
    CHECK(Eval(lua, "return #fs.list('../outside')") == "0", "fs.list('..') は空");
    CHECK(Eval(lua, "return fs.write('kart/state.txt', 'x')") == "false", "assets へは書けない");
    CHECK(Eval(lua, "return fs.write('scripts/evil.lua', 'x')") == "false", "saves 以外へは書けない");
    CHECK(Eval(lua, "return fs.write('saves', 'x')") == "false", "saves そのものには書けない");
    CHECK(Eval(lua, "return fs.write('saves/', 'x')") == "false", "フォルダ名には書けない");
    CHECK(Eval(lua, "return fs.write('SAVES/up.txt', 'x')") == "true", "大文字の SAVES も saves 扱い（assets へ書かれない）");
    CHECK(!fs::exists(base / "project" / "x.txt") && !fs::exists(outside / "x.txt"), "外にファイルができていない");
    CHECK(!fs::exists(base / "x.txt"), "親にファイルができていない");

    // ---- fs: シンボリックリンク / ジャンクションで外へ出られない ----
    {
        std::error_code ec;
        fs::create_directory_symlink(outside, savesRoot / "link", ec);
        if (ec)
        {
            // 権限が無ければ NTFS のジャンクション（権限不要）で試す
            const std::string cmd = "cmd /c mklink /J \"" + (savesRoot / "link").string() + "\" \"" + outside.string() + "\" >nul 2>&1";
            (void)std::system(cmd.c_str());
            ec = fs::exists(savesRoot / "link") ? std::error_code() : std::make_error_code(std::errc::operation_not_permitted);
        }
        if (ec)
        {
            std::printf("SKIP: リンクを作れない環境（%s）\n", ec.message().c_str());
        }
        else
        {
            { std::ofstream(outside / "secret.txt") << "secret"; }
            CHECK(Eval(lua, "local s = fs.read('saves/link/secret.txt'); return tostring(s)") == "nil", "リンク越しに読めない");
            CHECK(Eval(lua, "return fs.write('saves/link/evil.txt', 'x')") == "false", "リンク越しに書けない");
            CHECK(!fs::exists(outside / "evil.txt"), "リンクの先にファイルができていない");
            CHECK(Eval(lua, "return fs.exists('saves/link/secret.txt')") == "false", "リンク越しの exists は false");
            CHECK(Eval(lua, "return #fs.list('saves/link')") == "0", "リンク越しの list は空");
            CHECK(Eval(lua, "for _, n in ipairs(fs.list('saves')) do if n:find('link') then return 'seen' end end return 'none'") == "none",
                  "リンクは一覧に出ない");
        }
    }

    // ---- 純関数 ResolveInsideRoot ----
    {
        fs::path out;
        std::string why;
        CHECK(luasandbox::ResolveInsideRoot(savesRoot, "a/b.txt", out, why), "ResolveInsideRoot: 普通のパスは通る");
        CHECK(!luasandbox::ResolveInsideRoot(savesRoot, "../a", out, why), "ResolveInsideRoot: ..");
        CHECK(!luasandbox::ResolveInsideRoot(savesRoot, "/a", out, why), "ResolveInsideRoot: 絶対");
        CHECK(!luasandbox::ResolveInsideRoot(fs::path(), "a", out, why), "ResolveInsideRoot: ルート未設定");
    }

    // ---- 実行時間の上限 ----
    scriptbudget::SetLimitMs(300);
    {
        const std::string label = "scripts/loop.lua";
        const auto t0 = std::chrono::steady_clock::now();
        std::string err;
        bool tripped = false;
        {
            scriptbudget::Guard g(lua.lua_state(), &label);
            auto r = lua.safe_script("while true do end", sol::script_pass_on_error);
            CHECK(!r.valid(), "while true do end は中断される");
            if (!r.valid()) { sol::error e = r; err = e.what(); }
            tripped = g.Tripped();
        }
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        CHECK(tripped, "Guard が中断を検出する");
        CHECK(ms < 5000, "上限の近くで戻ってくる");
        CHECK(Has(err, "スクリプトが長時間戻らないため止めました"), "メッセージ: 止めた旨");
        CHECK(Has(err, "scripts/loop.lua"), "メッセージ: ファイル名");
        std::printf("  中断までの時間: %lld ms\n", static_cast<long long>(ms));
    }
    // 止めたあとも state は普通に使える（count=1 に絞ったフックが元へ戻っている）
    CHECK(Eval(lua, "return 1 + 1") == "2", "中断後も Lua が使える");
    {
        // 上限の内側に収まる普通の処理は止めない
        scriptbudget::SetLimitMs(5000);
        scriptbudget::Guard g(lua.lua_state());
        auto r = lua.safe_script("local s = 0 for i = 1, 3000000 do s = s + i end return s", sol::script_pass_on_error);
        CHECK(r.valid() && !g.Tripped(), "普通の重い処理は止めない");
        scriptbudget::SetLimitMs(300);
    }
    {
        // pcall で握りつぶして続けても止まる
        scriptbudget::Guard g(lua.lua_state());
        auto r = lua.safe_script("while true do pcall(function() while true do end end) end", sol::script_pass_on_error);
        CHECK(!r.valid() && g.Tripped(), "pcall で包んだ無限ループも止まる");
    }
    {
        // コルーチンの中の無限ループ（resume も coroutine.wrap も）
        scriptbudget::Guard g(lua.lua_state());
        auto r = lua.safe_script("local co = coroutine.wrap(function() while true do end end) co()", sol::script_pass_on_error);
        CHECK(!r.valid() && g.Tripped(), "coroutine.wrap の中の無限ループも止まる");
    }
    {
        scriptbudget::Guard g(lua.lua_state());
        auto r = lua.safe_script("local co = coroutine.create(function() while true do end end); return coroutine.resume(co)",
                                 sol::script_pass_on_error);
        // resume は false, エラー文を返す（Lua 側へ戻ってくる）。外側の Guard は中断を検出している
        CHECK(g.Tripped(), "coroutine.resume の中の無限ループも止まる");
        (void)r;
    }
    {
        // 再帰・重い文字列処理など、命令を数えられる形の暴走
        scriptbudget::Guard g(lua.lua_state());
        auto r = lua.safe_script("local function f(n) return f(n + 1) + 1 end return f(1)", sol::script_pass_on_error);
        CHECK(!r.valid(), "再帰の暴走はエラーで戻る（スタックオーバーフローか上限）");
    }
    CHECK(Eval(lua, "return 'alive'") == "alive", "全部のあとも Lua が使える");

    // 入れ子の Guard は外側の期限を共有する（内側で延長できない）
    {
        scriptbudget::SetLimitMs(200);
        scriptbudget::Guard outer(lua.lua_state());
        {
            scriptbudget::Guard inner(lua.lua_state());
            auto r = lua.safe_script("while true do end", sol::script_pass_on_error);
            CHECK(!r.valid(), "入れ子の内側でも止まる");
        }
        CHECK(outer.Tripped(), "入れ子の外側から中断が見える");
    }

    saferm::RemoveAll(base, fs::temp_directory_path());

    if (g_failed == 0)
    {
        std::printf("LuaSandboxTests: %d チェックすべて通過\n", g_checks);
        return 0;
    }
    std::printf("LuaSandboxTests: %d 件 NG（%d チェック中）\n", g_failed, g_checks);
    return 1;
}
