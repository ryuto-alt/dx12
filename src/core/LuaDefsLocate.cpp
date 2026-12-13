#include "core/LuaDefsInstaller.h"
#include "core/PathResolver.h"

#include <Windows.h>

#include <system_error>

namespace fs = std::filesystem;

namespace dx12e::luadefs
{
fs::path FindEngineLuaDefsDir()
{
    std::error_code ec;
    const auto has = [&ec](const fs::path& dir) {
        return fs::exists(dir / "dx12e.lua", ec) && fs::exists(dir / "dx12e-prelude.lua", ec);
    };

    // 環境変数 DX12E_LUA_DEFS_DIR（テスト・特殊な配置用の上書き）。
    {
        wchar_t env[MAX_PATH] = {};
        const DWORD n = GetEnvironmentVariableW(L"DX12E_LUA_DEFS_DIR", env, MAX_PATH);
        if (n > 0 && n < MAX_PATH && has(fs::path(env))) return fs::path(env);
    }

    // エンジン同梱 assets の親 = 配布なら exe のフォルダ（インストーラ / zip は tools/lua-defs を置く）、
    // 開発ならソースツリー（ASSETS_DIR = <repo>/assets/）。
    const std::string& engAssets = PathResolver::EngineAssetsDir();
    if (!engAssets.empty())
    {
        fs::path a = fs::path(PathResolver::Utf8ToWide(engAssets));
        // 末尾 "/" を落とす（parent_path が 1 つ余計に戻らないように）
        if (!a.has_filename()) a = a.parent_path();
        const fs::path cand = a.parent_path() / "tools" / "lua-defs";
        if (has(cand)) return cand;
    }

    // exe 隣（CMake の POST_BUILD が build 出力へ置く場所）。
    wchar_t buf[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    const fs::path cand2 = fs::path(buf).parent_path() / "tools" / "lua-defs";
    if (has(cand2)) return cand2;
    return {};
}
} // namespace dx12e::luadefs
