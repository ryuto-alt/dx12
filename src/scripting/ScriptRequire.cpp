#include "scripting/ScriptRequire.h"

#include "core/AssetRelPath.h"

#pragma warning(push)
#pragma warning(disable: 4100 4189 4244 4267 4996)
#ifndef SOL_ALL_SAFETIES_ON
#define SOL_ALL_SAFETIES_ON 1
#endif
#include <sol/sol.hpp>
#pragma warning(pop)

#include <algorithm>
#include <set>

namespace dx12e::luasandbox
{

namespace
{
constexpr const char* kLoadedKey = "dx12e.require.loaded";
}

bool ResolveModuleName(const std::string& name, const std::vector<std::string>& roots,
                       const std::function<bool(const std::string&)>& exists,
                       std::string& outRel, std::string& why)
{
    if (name.empty()) { why = "モジュール名が空"; return false; }
    if (name.size() > 200) { why = "モジュール名が長すぎる"; return false; }
    for (const char ch : name)
    {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (c < 0x20 || c == 0x7F) { why = "モジュール名に制御文字を含む"; return false; }
        if (c == '\\') { why = "モジュール名に '\\' は使えない（'.' か '/' で区切る）"; return false; }
        if (c == ':')  { why = "モジュール名に ':' は使えない（ドライブ指定は不可）"; return false; }
    }
    // '.' と '/' はどちらも区切り。空の要素（".."・先頭 / 末尾の区切り・"//"）はすべて拒否する。
    std::vector<std::string> segs;
    std::string cur;
    for (const char c : name)
    {
        if (c == '.' || c == '/') { segs.push_back(cur); cur.clear(); }
        else cur.push_back(c);
    }
    segs.push_back(cur);
    for (const std::string& s : segs)
        if (s.empty()) { why = "モジュール名に空の要素（'..'・絶対パス・先頭や末尾の区切り）は使えない"; return false; }
    std::string path;
    for (std::size_t i = 0; i < segs.size(); ++i) { if (i) path.push_back('/'); path += segs[i]; }

    std::string tried;
    for (const std::string& root : roots)
    {
        for (const char* tail : { ".lua", "/init.lua" })
        {
            std::string norm;
            if (const auto e = ValidateAssetRelPath(root + path + tail, &norm, /*strict*/ true); e != AssetRelPathError::None)
            {
                why = std::string("モジュール名が使えない: ") + AssetRelPathErrorText(e);
                return false;
            }
            if (!tried.empty()) tried += ", ";
            tried += norm;
            if (exists && exists(norm)) { outRel = norm; return true; }
        }
    }
    why = "モジュールが見つからない（探した場所: " + tried + "）";
    return false;
}

struct RequireHost::Impl
{
    RequireConfig cfg;
    lua_State* L = nullptr;
    std::vector<std::string> stack;   // 読み込み中のモジュール（循環の検出）
    std::set<std::string> loaded;     // キャッシュにあるモジュール
};

RequireHost::RequireHost(sol::state& lua, RequireConfig cfg)
    : m_impl(std::make_shared<Impl>())
{
    m_impl->cfg = std::move(cfg);
    m_impl->L = lua.lua_state();
    lua.registry()[kLoadedKey] = lua.create_table();

    std::shared_ptr<Impl> impl = m_impl;
    lua.set_function("require", [impl](sol::this_state ts, sol::object nameObj) -> sol::object {
        sol::state_view L(ts);
        if (!nameObj.is<std::string>())
            throw sol::error("require: モジュール名は文字列で指定する");
        const std::string name = nameObj.as<std::string>();

        std::vector<std::string> roots;
        if (impl->cfg.searchRoots) roots = impl->cfg.searchRoots();
        std::string rel, why;
        if (!ResolveModuleName(name, roots, impl->cfg.existsModule, rel, why))
            throw sol::error("require(\"" + name + "\"): " + why);

        const std::string requirer = impl->stack.empty() ? std::string() : impl->stack.back();
        if (impl->cfg.onRequire) impl->cfg.onRequire(rel, requirer);

        sol::table loaded = L.registry()[kLoadedKey];
        sol::object cached = loaded[rel];
        if (cached.valid() && cached.get_type() != sol::type::lua_nil) return cached;

        const auto at = std::find(impl->stack.begin(), impl->stack.end(), rel);
        if (at != impl->stack.end())
        {
            std::string chain;
            for (auto it = at; it != impl->stack.end(); ++it) chain += *it + " -> ";
            chain += rel;
            throw sol::error("require(\"" + name + "\"): 循環しています（" + chain + "）");
        }

        std::string text;
        if (!impl->cfg.readModule || !impl->cfg.readModule(rel, text))
            throw sol::error("require(\"" + name + "\"): " + rel + " を読めない（プロジェクトの外 / 読み取り失敗）");
        if (text.size() > impl->cfg.maxModuleBytes)
            throw sol::error("require(\"" + name + "\"): " + rel + " が大きすぎる");

        struct Pop { std::vector<std::string>& s; ~Pop() { s.pop_back(); } };
        impl->stack.push_back(rel);
        Pop pop{ impl->stack };

        // 共有 globals の下で実行する（load の既定の環境 = _G）。チャンク名は "@modules/util.lua"
        sol::load_result lr = L.load(text, "@" + rel, sol::load_mode::text);
        if (!lr.valid())
        {
            sol::error e = lr;
            throw sol::error(e.what());
        }
        sol::protected_function pf = lr;
        sol::protected_function_result pr = pf(name, rel);
        if (!pr.valid())
        {
            sol::error e = pr;
            throw sol::error(e.what());
        }
        sol::object ret = (pr.return_count() > 0) ? pr.get<sol::object>() : sol::make_object(L, sol::lua_nil);
        if (!ret.valid() || ret.get_type() == sol::type::lua_nil) ret = sol::make_object(L, true);   // return 無し = true
        loaded[rel] = ret;
        impl->loaded.insert(rel);
        return ret;
    });
}

RequireHost::~RequireHost() = default;

void RequireHost::Invalidate(const std::string& moduleRel)
{
    if (!m_impl->loaded.erase(moduleRel)) return;
    sol::state_view L(m_impl->L);
    sol::table loaded = L.registry()[kLoadedKey];
    loaded[moduleRel] = sol::lua_nil;
}

void RequireHost::InvalidateAll()
{
    const std::vector<std::string> all(m_impl->loaded.begin(), m_impl->loaded.end());
    for (const std::string& m : all) Invalidate(m);
}

std::vector<std::string> RequireHost::LoadedModules() const
{
    return std::vector<std::string>(m_impl->loaded.begin(), m_impl->loaded.end());
}

} // namespace dx12e::luasandbox
