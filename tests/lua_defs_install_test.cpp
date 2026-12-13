// Lua 型定義の配置（core/LuaDefsInstaller）: .dx12/lua-defs へのコピー・.luarc.json / extensions.json の
// 新規作成・既存設定を上書きしないこと。GPU も Lua も要らない。
//
// 実行: ctest --output-on-failure -R LuaDefsInstall

#include "core/LuaDefsInstaller.h"

#include <Windows.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

namespace fs = std::filesystem;
using namespace dx12e;

namespace
{
int g_failures = 0;
int g_checks   = 0;

#define CHECK(cond)                                                              \
    do {                                                                         \
        ++g_checks;                                                              \
        if (!(cond)) { ++g_failures; std::printf("  NG  %s:%d  %s\n", __FILE__, __LINE__, #cond); } \
    } while (0)

std::string Slurp(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

void Put(const fs::path& p, const std::string& s)
{
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << s;
}
} // namespace

int main()
{
    const fs::path root = fs::temp_directory_path() / ("lua_defs_install_test_" + std::to_string(GetCurrentProcessId()));
    fs::remove_all(root);
    const fs::path eng = root / "engine" / "tools" / "lua-defs";
    Put(eng / "dx12e.lua", "-- defs v2\n");
    Put(eng / "dx12e-prelude.lua", "-- prelude v2\n");

    // 新規: 型定義 + .luarc.json + extensions.json ができる
    {
        const fs::path proj = root / "new";
        const auto r = luadefs::InstallLuaDefs(proj, eng);
        CHECK(r.ok);
        CHECK(r.error.empty());
        CHECK(r.defsCopied == 2);
        CHECK(r.wroteLuarc && r.wroteVsExt);
        CHECK(Slurp(proj / ".dx12" / "lua-defs" / "dx12e.lua") == "-- defs v2\n");
        CHECK(Slurp(proj / ".dx12" / "lua-defs" / "dx12e-prelude.lua") == "-- prelude v2\n");
        const std::string luarc = Slurp(proj / ".luarc.json");
        CHECK(luarc.find("\"workspace.library\": [\".dx12/lua-defs\"]") != std::string::npos);
        CHECK(luarc.find("\"runtime.version\": \"Lua 5.4\"") != std::string::npos);
        CHECK(luarc.find("diagnostics.globals") != std::string::npos);
        CHECK(Slurp(proj / ".vscode" / "extensions.json").find("sumneko.lua") != std::string::npos);
        // E-16: VS Code のスニペットも出る（同じ場所。中身は dx12-component などを含む JSON）
        CHECK(r.wroteSnippets);
        const std::string snip = Slurp(proj / ".vscode" / "dx12-lua.code-snippets");
        CHECK(snip == luadefs::VsCodeSnippetsText());
        CHECK(snip.find("\"prefix\": \"dx12-component\"") != std::string::npos);
        CHECK(snip.find("\"prefix\": \"dx12-test\"") != std::string::npos);
        CHECK(snip.find("\"prefix\": \"dx12-events-on\"") != std::string::npos);
    }

    // 既存: 古い型定義は新しい版へ上書き、.luarc.json / extensions.json は触らない
    {
        const fs::path proj = root / "existing";
        Put(proj / ".dx12" / "lua-defs" / "dx12e.lua", "-- old\n");
        Put(proj / ".luarc.json", "{ \"mine\": true }");
        Put(proj / ".vscode" / "extensions.json", "{ \"recommendations\": [\"x.y\"] }");
        const auto r = luadefs::InstallLuaDefs(proj, eng);
        CHECK(r.ok);
        CHECK(!r.wroteLuarc && !r.wroteVsExt);
        CHECK(Slurp(proj / ".dx12" / "lua-defs" / "dx12e.lua") == "-- defs v2\n");
        CHECK(r.wroteSnippets);   // extensions.json があってもスニペットは別ファイルなので新規に書く
        CHECK(Slurp(proj / ".luarc.json") == "{ \"mine\": true }");
        CHECK(Slurp(proj / ".vscode" / "extensions.json") == "{ \"recommendations\": [\"x.y\"] }");
        // 利用者がスニペットを編集していたら、再配置しても上書きしない
        Put(proj / ".vscode" / "dx12-lua.code-snippets", "{ \"mine\": {} }");
        const auto r2 = luadefs::InstallLuaDefs(proj, eng);
        CHECK(r2.ok && !r2.wroteSnippets);
        CHECK(Slurp(proj / ".vscode" / "dx12-lua.code-snippets") == "{ \"mine\": {} }");
    }

    // 自動更新: .dx12/lua-defs が在るときだけ更新。無ければ何も作らない。.luarc.json / .vscode は作らない
    {
        const fs::path withDefs = root / "refresh_with";
        Put(withDefs / ".dx12" / "lua-defs" / "dx12e.lua", "-- old\n");
        const auto r = luadefs::RefreshLuaDefsIfPresent(withDefs, eng);
        CHECK(r.ok && r.error.empty());
        CHECK(Slurp(withDefs / ".dx12" / "lua-defs" / "dx12e.lua") == "-- defs v2\n");
        CHECK(Slurp(withDefs / ".dx12" / "lua-defs" / "dx12e-prelude.lua") == "-- prelude v2\n");
        CHECK(!fs::exists(withDefs / ".luarc.json"));
        CHECK(!fs::exists(withDefs / ".vscode"));
        // 中身が同じなら書かない（更新時刻が変わらない）
        const auto t0 = fs::last_write_time(withDefs / ".dx12" / "lua-defs" / "dx12e.lua");
        const auto r2 = luadefs::RefreshLuaDefsIfPresent(withDefs, eng);
        CHECK(r2.ok && fs::last_write_time(withDefs / ".dx12" / "lua-defs" / "dx12e.lua") == t0);

        const fs::path without = root / "refresh_without";
        fs::create_directories(without);
        const auto r3 = luadefs::RefreshLuaDefsIfPresent(without, eng);
        CHECK(r3.ok);
        CHECK(!fs::exists(without / ".dx12"));
        CHECK(!fs::exists(without / ".luarc.json"));

        // 在るのにエンジン側が無い: 失敗として返す（呼び出し側はログ 1 行で続行）
        const auto r4 = luadefs::RefreshLuaDefsIfPresent(withDefs, fs::path{});
        CHECK(!r4.ok && !r4.error.empty());
    }

    // エンジン側が見つからない / 欠けている: 失敗として返し、.luarc.json は作らない
    {
        const fs::path proj = root / "nodefs";
        const auto r1 = luadefs::InstallLuaDefs(proj, fs::path{});
        CHECK(!r1.ok && !r1.error.empty());
        const auto r2 = luadefs::InstallLuaDefs(proj, root / "missing");
        CHECK(!r2.ok && !r2.error.empty());
        CHECK(!fs::exists(proj / ".luarc.json"));
    }

    std::error_code ec;
    fs::remove_all(root, ec);
    std::printf("lua_defs_install: %d チェック中 %d 件 NG\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
