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
#include "scripting/ScriptRequire.h"
#include "scripting/ScriptSandbox.h"

#pragma warning(push)
#pragma warning(disable: 4100 4189 4244 4267 4996)
#ifndef SOL_ALL_SAFETIES_ON
#define SOL_ALL_SAFETIES_ON 1
#endif
#include <sol/sol.hpp>
#pragma warning(pop)

#include "core/SafeRemove.h"

#include <algorithm>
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
        if (!(cond)) {                                                       \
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

    luasandbox::MemoryLimit mem;
    mem.limit = 256u * 1024u * 1024u;
    int memReports = 0;
    mem.onExceeded = [&](const luasandbox::MemoryLimit&) { ++memReports; };
    sol::state lua(sol::default_at_panic, &luasandbox::LimitedAlloc, &mem);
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

    // ---- 止まったコルーチンのフックが元へ戻る ----
    {
        scriptbudget::SetLimitMs(200);
        lua_State* L = lua.lua_state();
        CHECK(lua_gethook(L) == nullptr, "（前提）普段はメインスレッドにフックが無い（負荷ゼロ）");

        // pcall で中断を握りつぶして yield しようとするコルーチン（中断中は命令ごとに止まるので生き残れない）
        lua.safe_script("poisoned = coroutine.create(function() pcall(function() while true do end end) coroutine.yield('y') "
                        "local n = 0 for i = 1, 100 do n = n + i end return n end)");
        {
            scriptbudget::Guard g(L);
            sol::protected_function_result r = lua.safe_script("return coroutine.resume(poisoned)", sol::script_pass_on_error);
            CHECK(g.Tripped(), "コルーチンの中の無限ループを止めた");
            (void)r;
        }
        CHECK(lua_gethook(L) == nullptr, "中断のあと、メインスレッドのフックは外れている");

        // コルーチンの入れ子: A が B を回し続ける。B が止まっても A（外側のコルーチン）も止まる
        {
            scriptbudget::Guard g(L);
            auto r = lua.safe_script(
                "local B = function() while true do end end "
                "local A = coroutine.wrap(function() while true do local co = coroutine.create(B) coroutine.resume(co) end end) "
                "A()", sol::script_pass_on_error);
            CHECK(!r.valid() && g.Tripped(), "コルーチンの入れ子（A が B を resume し続ける）も止まる");
        }
        CHECK(lua_gethook(L) == nullptr, "入れ子の中断のあとも、メインスレッドのフックは外れている");
        CHECK(Eval(lua, "return 'ok'") == "ok", "中断のあと、正常なスクリプトは巻き添えにならない");

        // 古いフックが残っても次の正常な呼び出しを止めない:
        // 入れ子の内側の Guard の state（生きているコルーチン S）にフックが残る形を作る
        lua.safe_script("S = coroutine.create(function() coroutine.yield(1) local n = 0 for i = 1, 100 do n = n + i end return n end)");
        lua.safe_script("coroutine.resume(S)");
        sol::thread sth = lua["S"];
        {
            scriptbudget::Guard outer(L);
            scriptbudget::Guard inner(sth.thread_state());
            auto r = lua.safe_script("while true do end", sol::script_pass_on_error);
            CHECK(!r.valid() && outer.Tripped(), "（前提）内側の Guard の state にもフックを張って止めた");
        }
        CHECK(lua_gethook(L) == nullptr, "外側の Guard の state のフックは外れた");
        CHECK(lua_gethook(sth.thread_state()) != nullptr, "（前提）内側の state には古いフックが残っている");
        {
            const auto t0 = std::chrono::steady_clock::now();
            scriptbudget::Guard g(L);
            auto r = lua.safe_script("return coroutine.resume(S)", sol::script_pass_on_error);
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
            CHECK(r.valid() && !g.Tripped() && ms < 150, "古いフックの残ったコルーチンも、次の呼び出しでは止められない");
            CHECK(Eval(lua, "return coroutine.status(S)") == "dead", "そのコルーチンは最後まで走りきった");
        }
        CHECK(lua_gethook(sth.thread_state()) == nullptr, "古いフックは動いたときに自分で外れる");

        // 止めたあとに作った新しいコルーチンは通常の速さ
        lua.safe_script("fresh = coroutine.create(function() local n = 0 for i = 1, 100000 do n = n + i end return n end)");
        sol::thread th2 = lua["fresh"];
        CHECK(lua_gethook(th2.thread_state()) == nullptr, "新しいコルーチンにはフックが無い");
        {
            const auto t0 = std::chrono::steady_clock::now();
            scriptbudget::Guard g(L);
            auto r = lua.safe_script("return coroutine.resume(fresh)", sol::script_pass_on_error);
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
            CHECK(r.valid() && !g.Tripped() && ms < 150, "新しいコルーチンは中断されず正常な速さで動く");
        }
    }

    // ---- C の関数の暴走（命令数フックが効かない所）: string.rep / パターン照合 ----
    {
        CHECK(Has(Eval(lua, "return string.rep('x', 1 << 30)"), "string.rep"), "string.rep(1GB) は上限で失敗する");
        CHECK(Has(Eval(lua, "return ('x'):rep(1 << 40)"), "ERROR"), "('x'):rep(2^40) も失敗する");
        CHECK(Has(Eval(lua, "return string.rep('abc', 1 << 28, ',')"), "string.rep"), "区切り付きの rep も合計で見る");
        CHECK(Eval(lua, "return #string.rep('x', 1000)") == "1000", "普通の rep は動く");
        CHECK(Eval(lua, "return string.rep('ab', 3, ',')") == "ab,ab,ab", "区切り付きの rep は動く");
        CHECK(Eval(lua, "return #string.rep('x', 32 * 1024 * 1024)") == "33554432", "32MB の rep は通る");

        lua.safe_script("big = string.rep('a', 10 * 1024 * 1024)");   // 10MB（4MB の上限より大きい）
        CHECK(Has(Eval(lua, "return big:find('.-b')"), "対象の文字列が長すぎます"), "巨大な文字列への find（パターン）が拒否される");
        CHECK(Has(Eval(lua, "return big:match('(.-)b')"), "対象の文字列が長すぎます"), "match も拒否される");
        CHECK(Has(Eval(lua, "return big:gsub('a*a*a*b', '')"), "対象の文字列が長すぎます"), "gsub も拒否される");
        CHECK(Has(Eval(lua, "for _ in big:gmatch('%w+') do end"), "対象の文字列が長すぎます"), "gmatch も拒否される");
        CHECK(Eval(lua, "return tostring(big:find('b', 1, true))") == "nil", "plain の find は巨大な文字列でも通る");
        CHECK(Eval(lua, "return tostring(big:find('zzz'))") == "nil", "記号を含まないパターンは巨大な文字列でも通る（線形）");
        CHECK(Eval(lua, "return ('hello world'):find('o w')") == "5", "普通の find は動く");
        CHECK(Eval(lua, "return ('key=value'):match('(%w+)=(%w+)')") == "key", "普通の match は動く");
        CHECK(Eval(lua, "return (('a,b,c'):gsub(',', ';'))") == "a;b;c", "普通の gsub は動く");
        CHECK(Eval(lua, "local n = 0 for _ in ('a b c'):gmatch('%a') do n = n + 1 end return n") == "3", "普通の gmatch は動く");
        CHECK(Has(Eval(lua, "return ('x'):find(string.rep('a', 300) .. '*')"), "パターンが長すぎます"), "長すぎるパターンは拒否される");
        lua["big"] = sol::lua_nil;
    }

    // ---- メモリの上限 ----
    {
        const std::size_t failsBefore = mem.failures;
        const std::string e = Eval(lua, "local t = {} for i = 1, 1e9 do t[i] = i end return #t");
        CHECK(Has(e, "not enough memory"), "巨大なテーブルはメモリの上限で失敗する");
        CHECK(mem.failures > failsBefore && memReports >= 1, "上限で確保を断り、通知が 1 回以上呼ばれた");
        CHECK(Has(luasandbox::DescribeError(e), "スクリプトのメモリが上限を超えました"), "エラー文を日本語の説明にできる");
        CHECK(mem.used <= mem.limit, "使用量は上限を超えない");
        lua.safe_script("collectgarbage() collectgarbage()");
        CHECK(Eval(lua, "return 'recovered'") == "recovered", "メモリ不足のあとも Lua は使える");
        CHECK(mem.used < mem.limit / 2, "GC で使用量が戻る");
        // 文字列でも
        const std::string e2 = Eval(lua, "local s = 'x' for i = 1, 40 do s = s .. s end return #s");
        CHECK(Has(e2, "ERROR"), "倍々に増やす文字列も止まる");
        lua.safe_script("collectgarbage()");
    }

    // ---- fs.write: 容量・ファイル数の上限と、原子的な書き込み ----
    {
        const fs::path quotaRoot = base / "quota";
        sol::state lua2;
        lua2.open_libraries(sol::lib::base, sol::lib::math, sol::lib::string, sol::lib::table, sol::lib::coroutine);
        luasandbox::ApplySandbox(lua2);
        luasandbox::FsConfig cfg;
        cfg.savesRoot = [&]() { return quotaRoot; };
        cfg.maxWriteBytes = 1024;
        cfg.maxTotalBytes = 2500;
        cfg.maxFiles = 3;
        luasandbox::RegisterFs(lua2, std::move(cfg));
        auto W = [&](const char* name, int bytes) {
            return Eval(lua2, std::string("return tostring(select(1, fs.write('saves/") + name + "', string.rep('x', " + std::to_string(bytes) + "))))");
        };
        CHECK(W("a.txt", 1000) == "true", "quota: 1 つ目");
        CHECK(W("b.txt", 1000) == "true", "quota: 2 つ目");
        CHECK(W("c.txt", 1000) == "false", "quota: 容量の上限（3000 > 2500）");
        CHECK(Has(Eval(lua2, "return select(2, fs.write('saves/c.txt', string.rep('x', 1000)))"), "容量"), "quota: 容量のエラー文");
        CHECK(!fs::exists(quotaRoot / "c.txt"), "quota: 断ったファイルはできない");
        CHECK(W("a.txt", 1000) == "true", "quota: 上書きは置き換える分を差し引く");
        CHECK(W("c.txt", 400) == "true", "quota: 3 つ目（合計 2400）");
        CHECK(W("d.txt", 10) == "false", "quota: ファイル数の上限（3）");
        CHECK(Has(Eval(lua2, "return select(2, fs.write('saves/d.txt', 'x'))"), "ファイル数"), "quota: ファイル数のエラー文");
        CHECK(W("c.txt", 500) == "true", "quota: 既存ファイルの上書きはファイル数に数えない");
        // 一時ファイルが残らない・中身が完全
        int tmpLeft = 0;
        for (auto& ent : fs::directory_iterator(quotaRoot)) if (ent.path().extension() == ".dx12tmp") ++tmpLeft;
        CHECK(tmpLeft == 0, "原子的な書き込み: 一時ファイル（.dx12tmp）が残らない");
        CHECK(fs::file_size(quotaRoot / "a.txt") == 1000, "原子的な書き込み: 中身が完全");
    }

    // ---- 簡単な計測: フックあり / なしの重いスクリプト（結果は表示するだけ。合否には使わない）----
    {
        sol::state b;
        b.open_libraries(sol::lib::base, sol::lib::math, sol::lib::string, sol::lib::table, sol::lib::coroutine);
        const char* heavy = "local s = 0 for i = 1, 30000000 do s = s + (i % 7) * 2 end "
                            "local t = {} for i = 1, 300000 do t[#t + 1] = tostring(i) end return s + #t";
        auto run = [&]() {
            const auto t0 = std::chrono::steady_clock::now();
            b.safe_script(heavy);
            return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        };
        scriptbudget::SetLimitMs(600000);   // 計測の途中で止めない
        run();   // ウォームアップ
        const double off = (std::min)(run(), run());
        scriptbudget::Install(b.lua_state());
        scriptbudget::Guard g(b.lua_state());
        const double on = (std::min)(run(), run());
        std::printf("  計測: Guard なし %.1f ms / あり %.1f ms（%+.1f%%）\n", off, on, (on - off) / off * 100.0);
        CHECK(on < off * 1.15, "Guard の中でも速度がほぼ変わらない（監視スレッド方式。目標 +5% 以内、判定は余裕を見て +15%）");
    }
    scriptbudget::Uninstall();   // lua の Install と対
    scriptbudget::Uninstall();   // b の Install と対

    // ---- require（E-06）: 探索・外へ出られない・循環・キャッシュ・チャンク名 ----
    {
        std::map<std::string, std::string> files{
            { "modules/util.lua",       "local M = {} function M.twice(x) return x * 2 end COUNT = (COUNT or 0) + 1 return M" },
            { "lib/helper.lua",         "return { name = 'helper' }" },
            { "modules/math/vec.lua",   "return { kind = 'vec' }" },
            { "modules/pkg/init.lua",   "return { kind = 'pkg-init' }" },
            { "modules/noret.lua",      "NORET = 1" },
            { "modules/a.lua",          "local b = require('b') return { b = b }" },
            { "modules/b.lua",          "local a = require('a') return { a = a }" },
            { "modules/broken.lua",     "local x = = 1" },
            { "modules/boom.lua",       "error('boom')" },
            { "modules/both.lua",       "return 'modules'" },
            { "lib/both.lua",           "return 'lib'" },
            { "extra/mine.lua",         "return 'extra'" },
        };
        std::vector<std::pair<std::string, std::string>> seen;   // onRequire の記録（moduleRel, requirer）
        std::vector<std::string> extraRoots;

        sol::state rl;
        rl.open_libraries(sol::lib::base, sol::lib::math, sol::lib::string, sol::lib::table);
        luasandbox::ApplySandbox(rl);
        CHECK(Eval(rl, "return type(require)") == "nil", "サンドボックス直後は require が無い（RequireHost が生やす）");

        luasandbox::RequireConfig rc;
        rc.searchRoots = [&]() {
            std::vector<std::string> r{ "modules/", "lib/" };
            r.insert(r.end(), extraRoots.begin(), extraRoots.end());
            return r;
        };
        rc.existsModule = [&](const std::string& rel) { return files.count(rel) != 0; };
        rc.readModule = [&](const std::string& rel, std::string& out) {
            auto it = files.find(rel);
            if (it == files.end()) return false;
            out = it->second;
            return true;
        };
        rc.onRequire = [&](const std::string& m, const std::string& r) { seen.emplace_back(m, r); };
        luasandbox::RequireHost host(rl, rc);

        CHECK(Eval(rl, "return require('util').twice(21)") == "42", "require: modules/ から読める");
        CHECK(Eval(rl, "return require('util') == require('util')") == "true", "require: 同じテーブルを返す（キャッシュ）");
        CHECK(Eval(rl, "return COUNT") == "1", "require: 2 回呼んでも 1 回しか実行しない");
        CHECK(Eval(rl, "return require('helper').name") == "helper", "require: lib/ も探す");
        CHECK(Eval(rl, "return require('math.vec').kind") == "vec", "require: '.' 区切り");
        CHECK(Eval(rl, "return require('math/vec').kind") == "vec", "require: '/' 区切り");
        CHECK(Eval(rl, "return require('pkg').kind") == "pkg-init", "require: フォルダ/init.lua");
        CHECK(Eval(rl, "return tostring(require('noret')) .. tostring(NORET)") == "true1", "require: return 無しは true・globals を共有");
        CHECK(Eval(rl, "return require('both')") == "modules", "require: modules/ が lib/ より先");
        CHECK(Has(Eval(rl, "return require('extra_missing')"), "ERROR"), "require: 無いモジュールはエラー");
        CHECK(Has(Eval(rl, "return require('mine')"), "ERROR"), "require: 追加の探索先を足す前は見つからない");
        extraRoots.push_back("extra/");
        CHECK(Eval(rl, "return require('mine')") == "extra", "require: 追加の探索先（modulePaths 相当）");

        // プロジェクトの外へ出る名前は全部拒否
        for (const char* bad : { "..", "../x", "a/../b", "/etc/passwd", "C:/x", "C:x", "a\\\\b", "", "x/", "/x", "a//b", ".hidden", "a..b" })
        {
            const std::string r = Eval(rl, std::string("return require('") + bad + "')");
            CHECK(Has(r, "ERROR"), (std::string("require: 拒否される名前 ") + bad).c_str());
        }
        CHECK(Has(Eval(rl, "return require(42)"), "ERROR"), "require: 文字列以外は拒否");

        const std::string cyc = Eval(rl, "return require('a')");
        CHECK(Has(cyc, "ERROR") && Has(cyc, "循環") && Has(cyc, "modules/a.lua -> modules/b.lua -> modules/a.lua"),
              "require: 循環はエラー（a -> b -> a を表示）");
        CHECK(Eval(rl, "return type(require('util'))") == "table", "require: 循環エラーのあとも使える（スタックが戻る）");

        const std::string syn = Eval(rl, "return require('broken')");
        CHECK(Has(syn, "ERROR") && Has(syn, "modules/broken.lua"), "require: 構文エラーはチャンク名 modules/broken.lua つき");
        const std::string boom = Eval(rl, "return require('boom')");
        CHECK(Has(boom, "ERROR") && Has(boom, "modules/boom.lua") && Has(boom, "boom"), "require: 実行時エラーもチャンク名つき");
        CHECK(Has(Eval(rl, "return require('boom')"), "boom"), "require: 失敗はキャッシュしない（もう 1 度実行される）");

        // 無効化 → 読み直し
        files["modules/util.lua"] = "COUNT = (COUNT or 0) + 1 return { v = 2 }";
        CHECK(Eval(rl, "return require('util').twice ~= nil") == "true", "前提: 無効化前は古い版");
        host.Invalidate("modules/util.lua");
        CHECK(Eval(rl, "return require('util').v") == "2", "Invalidate: 次の require で読み直す");
        const std::vector<std::string> lm = host.LoadedModules();
        CHECK(std::find(lm.begin(), lm.end(), "modules/util.lua") != lm.end(), "LoadedModules に載る");
        host.InvalidateAll();
        CHECK(host.LoadedModules().empty(), "InvalidateAll で空");

        // onRequire: モジュールの中からの require は requirer つき、キャッシュに当たっても呼ばれる
        seen.clear();
        files["modules/user.lua"] = "local u = require('util') return u";
        Eval(rl, "return require('user')");
        Eval(rl, "return require('user')");
        bool nested = false; int userCalls = 0;
        for (auto& s : seen)
        {
            if (s.first == "modules/util.lua" && s.second == "modules/user.lua") nested = true;
            if (s.first == "modules/user.lua" && s.second.empty()) ++userCalls;
        }
        CHECK(nested, "onRequire: モジュールの中の require は requirer つき");
        CHECK(userCalls == 2, "onRequire: キャッシュに当たった require でも呼ばれる");
        CHECK(Eval(rl, "return type(package)") == "nil", "package は出さない");

        // ResolveModuleName 単体
        std::string rel, why;
        CHECK(luasandbox::ResolveModuleName("util", { "modules/" }, [&](const std::string& p) { return files.count(p) != 0; }, rel, why) && rel == "modules/util.lua",
              "ResolveModuleName: 解決できる");
        CHECK(!luasandbox::ResolveModuleName("../x", { "modules/" }, nullptr, rel, why), "ResolveModuleName: '..' は拒否");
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
