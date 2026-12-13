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
#include <cctype>
#include <map>
#include <set>
#include <unordered_map>

namespace dx12e::luasandbox
{

namespace
{
constexpr const char* kLoadedKey = "dx12e.require.loaded";

// キャッシュのキー。Windows ではファイル名の大文字小文字が同じファイルを指すので、小文字にそろえる
// （require("Util") と require("util") で 2 回実行されない）
std::string LowerKey(const std::string& rel)
{
    std::string k = rel;
    for (char& c : k) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return k;
}

bool IsBlank(const std::string& s)
{
    for (const char c : s)
        if (!std::isspace(static_cast<unsigned char>(c))) return false;
    return true;
}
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
    std::vector<std::string> stack;                         // 読み込み中のモジュールのキー（循環の検出）
    std::map<std::string, std::string> loaded;              // キャッシュにあるモジュール: キー（小文字）→ 実際の rel
    std::unordered_map<std::string, std::string> nameToKey; // require に渡された名前 → キー（キャッシュ確認を探索より先にするため）

    // モジュールのファイルを読んで実行し、戻り値を返す（キャッシュは触らない）。失敗は sol::error。
    sol::object Run(sol::state_view lv, const std::string& name, const std::string& rel, const std::string& key)
    {
        const auto at = std::find(stack.begin(), stack.end(), key);
        if (at != stack.end())
        {
            std::string chain;
            for (auto it = at; it != stack.end(); ++it) chain += *it + " -> ";
            chain += key;
            throw sol::error("require(\"" + name + "\"): 循環しています（" + chain + "）");
        }

        std::string text;
        if (!cfg.readModule || !cfg.readModule(rel, text))
            throw sol::error("require(\"" + name + "\"): " + rel + " を読めない（プロジェクトの外 / 読み取り失敗）");
        if (IsBlank(text))
            throw sol::error("require(\"" + name + "\"): " + rel + " が空（保存の途中か、中身が無い）");
        if (text.size() > cfg.maxModuleBytes)
            throw sol::error("require(\"" + name + "\"): " + rel + " が大きすぎる");

        struct Pop { std::vector<std::string>& s; ~Pop() { s.pop_back(); } };
        stack.push_back(key);
        Pop pop{ stack };

        // 共有 globals の下で実行する（load の既定の環境 = _G）。チャンク名は "@modules/util.lua"
        sol::load_result lr = lv.load(text, "@" + rel, sol::load_mode::text);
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
        sol::object ret = (pr.return_count() > 0) ? pr.get<sol::object>() : sol::make_object(lv, sol::lua_nil);
        if (!ret.valid() || ret.get_type() == sol::type::lua_nil) ret = sol::make_object(lv, true);   // return 無し = true
        return ret;
    }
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
        const std::string requirer = impl->stack.empty() ? std::string() : impl->stack.back();
        sol::table loaded = L.registry()[kLoadedKey];

        // 1) キャッシュ確認が先（探索 = ファイルの存在確認を毎回しない）
        if (const auto nk = impl->nameToKey.find(name); nk != impl->nameToKey.end())
        {
            sol::object cached = loaded[nk->second];
            if (cached.valid() && cached.get_type() != sol::type::lua_nil)
            {
                if (impl->cfg.onRequire) impl->cfg.onRequire(nk->second, requirer);
                return cached;
            }
        }

        // 2) 名前 → ファイル
        std::vector<std::string> roots;
        if (impl->cfg.searchRoots) roots = impl->cfg.searchRoots();
        std::string rel, why;
        if (!ResolveModuleName(name, roots, impl->cfg.existsModule, rel, why))
            throw sol::error("require(\"" + name + "\"): " + why);
        const std::string key = LowerKey(rel);
        if (impl->cfg.onRequire) impl->cfg.onRequire(key, requirer);

        sol::object cached = loaded[key];
        if (cached.valid() && cached.get_type() != sol::type::lua_nil)
        {
            impl->nameToKey[name] = key;
            return cached;
        }

        // 3) 読んで実行（失敗したらキャッシュしない）
        sol::object ret = impl->Run(L, name, rel, key);
        loaded[key] = ret;
        impl->loaded[key] = rel;
        impl->nameToKey[name] = key;
        return ret;
    });
}

RequireHost::~RequireHost() = default;

void RequireHost::Invalidate(const std::string& moduleRel)
{
    const std::string key = LowerKey(moduleRel);
    if (!m_impl->loaded.erase(key)) return;
    for (auto it = m_impl->nameToKey.begin(); it != m_impl->nameToKey.end();)
        it = (it->second == key) ? m_impl->nameToKey.erase(it) : std::next(it);
    sol::state_view L(m_impl->L);
    sol::table loaded = L.registry()[kLoadedKey];
    loaded[key] = sol::lua_nil;
}

void RequireHost::InvalidateAll()
{
    std::vector<std::string> all;
    for (const auto& kv : m_impl->loaded) all.push_back(kv.first);
    for (const std::string& m : all) Invalidate(m);
    m_impl->nameToKey.clear();
}

void RequireHost::ResetNameCache()
{
    m_impl->nameToKey.clear();
}

RequireHost::ReloadResult RequireHost::Reload(const std::string& moduleRel, std::string& err)
{
    const std::string key = LowerKey(moduleRel);
    const auto it = m_impl->loaded.find(key);
    if (it == m_impl->loaded.end()) return ReloadResult::NotLoaded;
    sol::state_view L(m_impl->L);
    try
    {
        sol::object ret = m_impl->Run(L, key, it->second, key);
        sol::table loaded = L.registry()[kLoadedKey];
        loaded[key] = ret;   // 成功したときだけ差し替える
        return ReloadResult::Ok;
    }
    catch (const std::exception& e)
    {
        err = e.what();
        return ReloadResult::Failed;
    }
}

std::vector<std::string> RequireHost::LoadedModules() const
{
    std::vector<std::string> out;
    out.reserve(m_impl->loaded.size());
    for (const auto& kv : m_impl->loaded) out.push_back(kv.first);
    return out;
}

} // namespace dx12e::luasandbox
