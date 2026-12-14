#include "scripting/debugger/LuaDebuggerStore.h"
#include "scripting/debugger/LuaDebugger.h"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <system_error>

namespace dx12e::luadbg
{

namespace
{
std::filesystem::path U8Path(const std::string& s)
{
    return std::filesystem::path(std::u8string(s.begin(), s.end()));
}
} // namespace

std::string SettingsPathFor(const std::string& projectDir)
{
    std::string d = projectDir;
    if (!d.empty() && d.back() != '/' && d.back() != '\\') d += '/';
    return d + ".uno/debugger.json";
}

bool LoadSettings(Debugger& dbg, const std::string& path)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    if (!fs::exists(U8Path(path), ec)) return false;
    std::ifstream in(U8Path(path), std::ios::binary);
    if (!in) return false;
    std::stringstream ss;
    ss << in.rdbuf();
    const nlohmann::json j = nlohmann::json::parse(ss.str(), nullptr, /*allow_exceptions=*/false);
    if (!j.is_object()) return false;

    std::vector<Breakpoint> bps;
    if (j.contains("breakpoints") && j["breakpoints"].is_array())
    {
        for (const auto& e : j["breakpoints"])
        {
            if (!e.is_object() || !e.contains("file") || !e["file"].is_string()) continue;
            Breakpoint b;
            b.file      = e["file"].get<std::string>();
            b.line      = e.value("line", 0);
            b.condition = e.contains("condition") && e["condition"].is_string() ? e["condition"].get<std::string>() : std::string();
            b.hitCount  = e.value("hitCount", 0);
            b.enabled   = e.value("enabled", true);
            if (b.line > 0 && !b.file.empty()) bps.push_back(std::move(b));
        }
    }
    std::vector<std::string> watches;
    if (j.contains("watches") && j["watches"].is_array())
        for (const auto& w : j["watches"]) if (w.is_string()) watches.push_back(w.get<std::string>());
    dbg.ReplaceSettings(std::move(bps), std::move(watches), j.value("breakOnError", true), j.value("breakOnce", true));
    return true;
}

bool SaveSettings(const Debugger& dbg, const std::string& path)
{
    namespace fs = std::filesystem;
    nlohmann::json j;
    j["version"]      = 1;
    j["breakOnError"] = dbg.BreakOnError();
    j["breakOnce"]    = dbg.BreakOnceEachError();
    j["breakpoints"]  = nlohmann::json::array();
    for (const Breakpoint& b : dbg.Breakpoints())
        j["breakpoints"].push_back({ {"file", b.file}, {"line", b.line}, {"condition", b.condition},
                                     {"hitCount", b.hitCount}, {"enabled", b.enabled} });
    j["watches"] = dbg.Watches();

    std::error_code ec;
    const fs::path p = U8Path(path);
    if (p.has_parent_path()) fs::create_directories(p.parent_path(), ec);
    fs::path tmp = p;
    tmp += ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out << j.dump(2);
        if (!out.good()) return false;
    }
    fs::rename(tmp, p, ec);
    if (ec)
    {
        fs::remove(p, ec);
        ec.clear();
        fs::rename(tmp, p, ec);
        if (ec) { fs::remove(tmp, ec); return false; }
    }
    return true;
}

namespace
{
std::string g_syncDir;       // 設定を読み込み済みのプロジェクト
int         g_savedVersion = 0;
bool        g_synced = false;
}

void SyncProject(Debugger& dbg, const std::string& projectDir)
{
    if (projectDir.empty()) return;
    if (g_synced && g_syncDir == projectDir) return;
    g_synced = true;
    g_syncDir = projectDir;
    if (std::filesystem::exists(U8Path(SettingsPathFor(projectDir)))) LoadSettings(dbg, SettingsPathFor(projectDir));
    else dbg.ReplaceSettings({}, {}, true, true);   // 別のプロジェクトのブレークポイントを持ち越さない
    g_savedVersion = dbg.BreakpointVersion();
}

bool SaveIfChanged(Debugger& dbg)
{
    if (!g_synced || g_syncDir.empty() || dbg.BreakpointVersion() == g_savedVersion) return false;
    g_savedVersion = dbg.BreakpointVersion();
    return SaveSettings(dbg, SettingsPathFor(g_syncDir));
}

void ResetSyncForTest()
{
    g_synced = false; g_syncDir.clear(); g_savedVersion = 0;
}

} // namespace dx12e::luadbg
