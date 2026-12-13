#include "core/LuaDefsInstaller.h"

#include "core/AtomicFile.h"

#include <fstream>
#include <sstream>
#include <system_error>

namespace fs = std::filesystem;

namespace dx12e::luadefs
{
std::string LuarcJsonText()
{
    // runtime.version は LuaLS が Lua 5.5 に未対応なので 5.4（エンジン本体の Lua は 5.5。API の範囲では差なし）。
    // lowercase-global を切るのは、ゲームスクリプトの流儀が `player = actor(...)`（local なし代入）のため。
    // diagnostics.globals は、型定義が ---@meta で宣言するグローバルのうち「宣言を持たない書き方」をされやすいもの。
    return
        "{\n"
        "  \"runtime.version\": \"Lua 5.4\",\n"
        "  \"workspace.library\": [\".dx12/lua-defs\"],\n"
        "  \"workspace.checkThirdParty\": false,\n"
        "  \"diagnostics.disable\": [\"lowercase-global\"],\n"
        "  \"diagnostics.globals\": [\n"
        "    \"scene\", \"input\", \"camera\", \"audio\", \"physics\", \"events\", \"time\", \"fx\", \"ui\", \"net\",\n"
        "    \"display\", \"fs\", \"properties\", \"OnStart\", \"OnUpdate\", \"OnDestroy\"\n"
        "  ]\n"
        "}\n";
}

std::string VsCodeExtensionsText()
{
    return "{\n  \"recommendations\": [\"sumneko.lua\"]\n}\n";
}

namespace
{
bool ReadAll(const fs::path& p, std::string& out)
{
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}

// 無ければ書く。あれば何もしない（true を返さない）。
bool WriteIfAbsent(const fs::path& p, const std::string& text, std::string& err)
{
    std::error_code ec;
    if (fs::exists(p, ec)) return false;
    fs::create_directories(p.parent_path(), ec);
    const auto wr = atomicfile::WriteFile(p, text);
    if (!wr)
    {
        err += p.filename().string() + " を書けませんでした: " + wr.error + "\n";
        return false;
    }
    return true;
}
} // namespace

namespace
{
// 型定義 2 ファイルだけを dstDir へ揃える（.luarc.json 等は扱わない）。
void CopyDefs(const fs::path& engineDefsDir, const fs::path& dstDir, InstallResult& r)
{
    for (const char* name : kDefsFiles)
    {
        std::string body;
        if (!ReadAll(engineDefsDir / name, body))
        {
            r.error += std::string(name) + " を読めませんでした（エンジン側: " + engineDefsDir.string() + "）\n";
            continue;
        }
        // 型定義はエンジンの更新に追従させたいので毎回上書きする（中身が同じなら書かない）。
        std::string cur;
        if (ReadAll(dstDir / name, cur) && cur == body) { ++r.defsCopied; continue; }
        const auto wr = atomicfile::WriteFile(dstDir / name, body);
        if (!wr) { r.error += std::string(name) + " を書けませんでした: " + wr.error + "\n"; continue; }
        ++r.defsCopied;
    }
    r.ok = (r.defsCopied == static_cast<int>(sizeof(kDefsFiles) / sizeof(kDefsFiles[0])));
}
} // namespace

InstallResult RefreshLuaDefsIfPresent(const fs::path& projectRoot, const fs::path& engineDefsDir)
{
    InstallResult r;
    std::error_code ec;
    const fs::path dstDir = projectRoot / ".dx12" / "lua-defs";
    if (!fs::is_directory(dstDir, ec)) { r.ok = true; return r; }   // 置いていないプロジェクトは対象外
    if (engineDefsDir.empty())
    {
        r.error = "エンジン側の Lua 型定義（tools/lua-defs）が見つかりません。";
        return r;
    }
    CopyDefs(engineDefsDir, dstDir, r);
    return r;
}

InstallResult InstallLuaDefs(const fs::path& projectRoot, const fs::path& engineDefsDir)
{
    InstallResult r;
    if (engineDefsDir.empty())
    {
        r.error = "エンジン側の Lua 型定義（tools/lua-defs）が見つかりません。";
        return r;
    }

    std::error_code ec;
    const fs::path dstDir = projectRoot / ".dx12" / "lua-defs";
    fs::create_directories(dstDir, ec);

    for (const char* name : kDefsFiles)
    {
        std::string body;
        if (!ReadAll(engineDefsDir / name, body))
        {
            r.error += std::string(name) + " を読めませんでした（エンジン側: " + engineDefsDir.string() + "）\n";
            continue;
        }
        // 型定義はエンジンの更新に追従させたいので毎回上書きする（中身が同じなら書かない）。
        std::string cur;
        if (ReadAll(dstDir / name, cur) && cur == body) { ++r.defsCopied; continue; }
        const auto wr = atomicfile::WriteFile(dstDir / name, body);
        if (!wr) { r.error += std::string(name) + " を書けませんでした: " + wr.error + "\n"; continue; }
        ++r.defsCopied;
    }

    r.ok = (r.defsCopied == static_cast<int>(sizeof(kDefsFiles) / sizeof(kDefsFiles[0])));
    if (!r.ok) return r;

    r.wroteLuarc = WriteIfAbsent(projectRoot / ".luarc.json", LuarcJsonText(), r.error);
    r.wroteVsExt = WriteIfAbsent(projectRoot / ".vscode" / "extensions.json", VsCodeExtensionsText(), r.error);
    return r;
}
} // namespace dx12e::luadefs
