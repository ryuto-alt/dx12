// Lua の束縛（src/scripting）と型定義（tools/lua-defs/*.lua）のずれを見張るテスト。
//
// ★なぜ要るか
//   型定義 dx12e.lua は手書きで、API を足しても誰も更新しなかった（docs/LUA_POWERUP_PLAN.md §1.8 / P-06）。
//   実在する関数に LuaLS が波線を出し、新 API は補完にも出ない。
//   lua_api_doc_test.cpp は「束縛 → describe_lua_api」の一方向だけで、型定義は見ていなかった。
//
// ★何を見るか（双方向。GPU も Lua も要らず、エンジンをリンクせずテキストとして読む）
//   [1] 実装 → 型定義: usertype のキー / set_function("名") / lua["名"] = / create_named_table("名") /
//       prelude（R"LUA( ... )LUA"）の function・代入 が、dx12e.lua か dx12e-prelude.lua に在る。
//   [2] 型定義 → 実装: 型定義の function / ---@field / 代入 が実装に在る（嘘の API を補完に出さない）。
//
//   名前は「修飾子.名前」で照合する（修飾子 = グローバルのテーブル名。usertype はその global 名か型名）。
//   例: scene.setSkybox / Entity.addLight / net.host / _G.savePersist（_G = グローバル）。
//   これで「別のテーブルに同名がある」だけでは通らない。
//
// ★意図的な例外は tools/lua-defs/drift_allowlist.txt に「名前  # 理由」で書く（理由は必須）。
//   末尾が * なら前方一致（例: `_G.KEY_*  # …`）。どれにも当たらない行は「古い例外」として落とす。
//
// 実行: ctest --output-on-failure -R LuaDefsDrift

#include <cstdio>
#include <fstream>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "lua_binding_scan.h"

#ifdef DX12E_HAVE_LUA
extern "C"
{
#include <lua.h>
#include <lauxlib.h>
}
#endif

namespace
{
int g_failures = 0;
int g_checks   = 0;

std::string ReadFile(const std::string& path)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) { std::printf("  NG  ファイルが開けない: %s\n", path.c_str()); ++g_failures; return {}; }
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

std::vector<std::string> SplitLines(const std::string& s)
{
    std::vector<std::string> out;
    std::istringstream in(s);
    std::string line;
    while (std::getline(in, line))
    {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        out.push_back(line);
    }
    return out;
}

constexpr const char* kGlobal = "_G";

// 「修飾子.名前」を足す。修飾子はグローバルなら "_G"。
void AddEntry(std::set<std::string>& out, const std::string& qual, const std::string& name)
{
    if (name.empty() || name[0] == '_') return;   // __index 等の内部名は見ない
    out.insert(qual + "." + name);
}

// "time.video.start" のような経路を登録する。途中の "time.video" も (time, video) として足す。
void AddPath(std::set<std::string>& out, const std::string& path)
{
    std::vector<std::string> parts;
    std::size_t b = 0;
    for (;;)
    {
        const std::size_t d = path.find('.', b);
        parts.push_back(path.substr(b, d == std::string::npos ? d : d - b));
        if (d == std::string::npos) break;
        b = d + 1;
    }
    std::string qual = kGlobal;
    for (const auto& p : parts)
    {
        AddEntry(out, qual, p);
        qual = (qual == kGlobal) ? p : qual + "." + p;
    }
}

// ---- 実装側 ------------------------------------------------------------------

// usertype 名 → 型定義側が使う global 名（dx12e.lua の `---@type Scene` + `scene = nil`）。
const std::map<std::string, std::string>& UsertypeGlobal()
{
    static const std::map<std::string, std::string> m = {
        { "Scene", "scene" }, { "Input", "input" }, { "Camera", "camera" },
        { "AudioSystem", "audio" }, { "PhysicsSystem", "physics" },
    };
    return m;
}

std::set<std::string> ScanImpl(const std::vector<std::string>& files, std::set<std::string>& unknownVars)
{
    std::set<std::string> out;
    static const std::regex reSetFn(R"re((\w+)\.set_function\(\s*"(\w+)")re");
    static const std::regex reIndex(R"re((\w+)\["(\w+)"\]\s*=[^=])re");
    // (*m_lua)["SCREEN_W"] = w;  のような state 参照経由のグローバル代入
    static const std::regex reGlobalDeref(R"re(\(\*m_lua\)\["(\w+)"\]\s*=[^=])re");
    static const std::regex reTable(R"re(create_named_table\(\s*"(\w+)"\))re");
    static const std::regex reVar(R"((\w+)\s*=[^=])");
    static const std::regex reLuaFn(R"(^function\s+([\w.]+)(?:[.:](\w+))?\s*\()");
    static const std::regex reLuaAssign(R"(^([A-Za-z_][\w.]*)\s*=[^=])");

    for (const auto& src : files)
    {
        // usertype
        luascan::ScanUsertypeKeys(src, [&](const std::string& ut, const std::string& key) {
            const auto it = UsertypeGlobal().find(ut);
            AddEntry(out, it == UsertypeGlobal().end() ? ut : it->second, key);
        });

        std::map<std::string, std::string> varToTable;   // 変数名 → グローバルのテーブル名
        bool inLua = false;
        for (std::string line : SplitLines(src))
        {
            // R"LUA( ... )LUA" の中は Lua として読む
            std::vector<std::string> luaParts;
            std::string cpp;
            {
                std::string rest = line;
                for (;;)
                {
                    if (!inLua)
                    {
                        const std::size_t s = rest.find("R\"LUA(");
                        if (s == std::string::npos) { cpp += rest; break; }
                        cpp += rest.substr(0, s);
                        rest = rest.substr(s + 6);
                        inLua = true;
                    }
                    else
                    {
                        const std::size_t e = rest.find(")LUA\"");
                        if (e == std::string::npos) { luaParts.push_back(rest); break; }
                        luaParts.push_back(rest.substr(0, e));
                        rest = rest.substr(e + 5);
                        inLua = false;
                    }
                }
            }

            for (const auto& l : luaParts)
            {
                std::smatch m;
                if (std::regex_search(l, m, reLuaFn))
                {
                    // function A.B:c(  → path "A.B.c"。function f( → "f"
                    std::string path = m[1].str();
                    if (m[2].matched) path += "." + m[2].str();
                    AddPath(out, path);
                }
                else if (std::regex_search(l, m, reLuaAssign))
                {
                    if (m[1].str() != "local") AddPath(out, m[1].str());
                }
            }

            if (cpp.empty() || cpp.find("//") == cpp.find_first_not_of(" \t")) continue;

            std::smatch m;
            if (std::regex_search(cpp, m, reTable))
            {
                const std::string t = m[1].str();
                AddEntry(out, kGlobal, t);
                std::smatch v;
                if (std::regex_search(cpp, v, reVar)) varToTable[v[1].str()] = t;
            }
            // `sol::table v2 = taa.create_named("v2");` … 入れ子のテーブル（taa.v2）。親が分かっていれば "taa.v2" として数える
            {
                static const std::regex reSub(R"re((\w+)\s*=\s*(\w+)\.create_named\(\s*"(\w+)"\s*\))re");
                std::smatch s;
                if (std::regex_search(cpp, s, reSub))
                {
                    const auto parent = varToTable.find(s[2].str());
                    if (parent != varToTable.end())
                    {
                        AddEntry(out, parent->second, s[3].str());
                        varToTable[s[1].str()] = parent->second + "." + s[3].str();
                    }
                }
            }
            for (auto it = std::sregex_iterator(cpp.begin(), cpp.end(), reSetFn);
                 it != std::sregex_iterator(); ++it)
            {
                const std::string var = (*it)[1].str(), name = (*it)[2].str();
                if (var == "lua") { AddEntry(out, kGlobal, name); continue; }
                const auto t = varToTable.find(var);
                if (t != varToTable.end()) AddEntry(out, t->second, name);
                else unknownVars.insert(var + "." + name);
            }
            // `= sol::lua_nil` は「消す」操作なので束縛とは数えない
            if (cpp.find("= sol::lua_nil") == std::string::npos)
                for (auto it = std::sregex_iterator(cpp.begin(), cpp.end(), reGlobalDeref);
                     it != std::sregex_iterator(); ++it)
                    AddEntry(out, kGlobal, (*it)[1].str());
            for (auto it = std::sregex_iterator(cpp.begin(), cpp.end(), reIndex);
                 it != std::sregex_iterator(); ++it)
            {
                const std::string var = (*it)[1].str(), name = (*it)[2].str();
                if (var == "lua") { AddEntry(out, kGlobal, name); continue; }
                const auto t = varToTable.find(var);
                if (t != varToTable.end()) AddEntry(out, t->second, name);
            }
        }
    }
    return out;
}

// ---- 型定義側 ----------------------------------------------------------------

std::set<std::string> ScanDefs(const std::vector<std::string>& files)
{
    static const std::regex reClass(R"(^---@class\s+(\w+))");
    static const std::regex reType(R"(^---@type\s+(\w+))");
    static const std::regex reField(R"(^---@field\s+(?:public\s+|private\s+|protected\s+)?(\w+)\??\s)");
    static const std::regex reFn(R"(^function\s+([\w.:]+)\s*\()");
    static const std::regex reAssign(R"(^([A-Za-z_][\w.]*)\s*=[^=])");

    struct Raw { std::string qual, name; };
    std::vector<Raw> raws;                       // 修飾子は「型名かグローバル名」のまま
    std::map<std::string, std::string> classGlobal;   // 型名 → それを持つ global 名

    for (const auto& src : files)
    {
        std::string curClass, pendingClass, pendingType;
        for (const auto& line : SplitLines(src))
        {
            std::smatch m;
            if (std::regex_search(line, m, reClass)) { curClass = pendingClass = m[1].str(); continue; }
            if (std::regex_search(line, m, reType)) { pendingType = m[1].str(); continue; }
            if (std::regex_search(line, m, reField))
            {
                if (!curClass.empty()) raws.push_back({ curClass, m[1].str() });
                continue;
            }
            if (line.rfind("---", 0) == 0 || line.empty()) continue;   // 他の注釈・空行は pending を保つ

            if (std::regex_search(line, m, reFn))
            {
                std::string path = m[1].str();
                const std::size_t c = path.find(':');
                if (c != std::string::npos) path[c] = '.';
                const std::size_t d = path.rfind('.');
                if (d == std::string::npos) raws.push_back({ kGlobal, path });
                else raws.push_back({ path.substr(0, d), path.substr(d + 1) });
            }
            else if (std::regex_search(line, m, reAssign))
            {
                const std::string path = m[1].str();
                const std::size_t d = path.rfind('.');
                if (d == std::string::npos)
                {
                    raws.push_back({ kGlobal, path });
                    if (!pendingClass.empty()) classGlobal[pendingClass] = path;
                    if (!pendingType.empty()) classGlobal[pendingType] = path;
                }
                else raws.push_back({ path.substr(0, d), path.substr(d + 1) });
            }
            // local X = {} や末尾の代入以外の行
            pendingClass.clear();
            pendingType.clear();
        }
    }

    // ローカルの型（`local TaaV2Api = {}`）が実体では入れ子のテーブルになっているもの。型名 → 実体の経路。
    // ★taa.v2 を型検査の対象にするための表（L1 では走査から漏れていた）。
    classGlobal["TaaV2Api"] = "taa.v2";

    std::set<std::string> out;
    for (const auto& r : raws)
    {
        if (r.name.empty() || r.name[0] == '_') continue;
        const auto it = classGlobal.find(r.qual);
        const std::string qual = (it != classGlobal.end()) ? it->second : r.qual;
        out.insert(qual + "." + r.name);
        // 親（"time.video" の "time.video" が time の下にあること）も実在扱いにする
        const std::size_t d = qual.rfind('.');
        if (d != std::string::npos)
        {
            const std::string up = qual.substr(0, d);
            out.insert(up + "." + qual.substr(d + 1));
        }
    }
    return out;
}

// ---- 例外一覧 ----------------------------------------------------------------

struct Allow { std::string pattern; bool prefix = false; bool used = false; };

std::vector<Allow> LoadAllowlist(const std::string& text)
{
    std::vector<Allow> out;
    int ln = 0;
    for (const auto& raw : SplitLines(text))
    {
        ++ln;
        std::string line = raw;
        const std::size_t first = line.find_first_not_of(" \t");
        if (first == std::string::npos || line[first] == '#') continue;
        const std::size_t h = line.find('#');
        ++g_checks;
        if (h == std::string::npos || line.find_first_not_of(" \t", h + 1) == std::string::npos)
        {
            ++g_failures;
            std::printf("  NG  drift_allowlist.txt:%d 理由（# …）が無い: %s\n", ln, raw.c_str());
            continue;
        }
        std::string pat = line.substr(first, h - first);
        while (!pat.empty() && (pat.back() == ' ' || pat.back() == '\t')) pat.pop_back();
        Allow a;
        if (!pat.empty() && pat.back() == '*') { a.prefix = true; pat.pop_back(); }
        a.pattern = pat;
        out.push_back(a);
    }
    return out;
}

bool Allowed(std::vector<Allow>& al, const std::string& name)
{
    bool hit = false;
    for (auto& a : al)
    {
        const bool m = a.prefix ? name.rfind(a.pattern, 0) == 0 : name == a.pattern;
        if (m) { a.used = true; hit = true; }
    }
    return hit;
}

std::set<std::string> Qualifiers(const std::set<std::string>& s)
{
    std::set<std::string> q;
    for (const auto& e : s) q.insert(e.substr(0, e.rfind('.')));
    return q;
}

std::string Display(const std::string& e)
{
    // "_G.log" は "log" と読ませる
    return e.rfind("_G.", 0) == 0 ? e.substr(3) : e;
}
}

int main()
{
    std::vector<std::string> srcs;
    {
        std::istringstream paths(DX12E_SCRIPT_ENGINE_CPP);
        std::string one;
        while (std::getline(paths, one, '|'))
            if (!one.empty()) srcs.push_back(ReadFile(one));
    }
    const std::string defsDir = DX12E_LUA_DEFS_DIR;
    const std::vector<std::string> defs = {
        ReadFile(defsDir + "/dx12e.lua"), ReadFile(defsDir + "/dx12e-prelude.lua") };
    auto allow = LoadAllowlist(ReadFile(defsDir + "/drift_allowlist.txt"));
    if (g_failures != 0) return 1;

    std::set<std::string> unknownVars;
    const auto impl = ScanImpl(srcs, unknownVars);
    const auto def  = ScanDefs(defs);

    ++g_checks;
    if (impl.size() < 300 || def.size() < 300)
    {
        ++g_failures;
        std::printf("  NG  抽出が壊れている(実装 %zu / 型定義 %zu 件)\n", impl.size(), def.size());
    }

    std::printf("[1] 実装にあるのに型定義に無い\n");
    for (const auto& e : impl)
    {
        if (def.count(e) || Allowed(allow, e)) continue;
        ++g_checks; ++g_failures;
        std::printf("  NG  %s\n", Display(e).c_str());
    }

    std::printf("[2] 型定義にあるのに実装に無い\n");
    const auto implQuals = Qualifiers(impl);
    for (const auto& e : def)
    {
        const std::string q = e.substr(0, e.rfind('.'));
        if (!implQuals.count(q)) continue;   // 実装側に対応物が無い型（引数テーブルの形など）は対象外
        if (impl.count(e) || Allowed(allow, e)) continue;
        ++g_checks; ++g_failures;
        std::printf("  NG  %s\n", Display(e).c_str());
    }

    std::printf("[3] 古い例外\n");
    for (const auto& a : allow)
    {
        ++g_checks;
        if (a.used) continue;
        ++g_failures;
        std::printf("  NG  drift_allowlist.txt の `%s%s` はどの差にも当たらない（消す）\n",
                    a.pattern.c_str(), a.prefix ? "*" : "");
    }

#ifdef DX12E_HAVE_LUA
    // [4] 型定義ファイルが Lua として構文エラー無しで読めること（読み込むだけ。実行はしない）。
    //     LuaLS は構文エラーのあるファイルを黙って部分的にしか解釈しないので、補完が欠けても気付きにくい。
    std::printf("[4] 型定義の構文チェック\n");
    for (const char* name : { "dx12e.lua", "dx12e-prelude.lua" })
    {
        ++g_checks;
        lua_State* L = luaL_newstate();
        const std::string path = defsDir + "/" + name;
        if (luaL_loadfile(L, path.c_str()) != 0)
        {
            ++g_failures;
            std::printf("  NG  %s は Lua として読めない: %s\n", name, lua_tostring(L, -1));
        }
        lua_close(L);
    }
#else
    std::printf("[4] 型定義の構文チェックは Lua が無いビルドのため省略\n");
#endif

    if (!unknownVars.empty())
    {
        std::printf("(参考: テーブルを特定できず見なかった set_function %zu 件:", unknownVars.size());
        for (const auto& v : unknownVars) std::printf(" %s", v.c_str());
        std::printf(")\n");
    }

    if (g_failures != 0)
    {
        std::printf("\nlua_defs_drift: %d チェック中 %d 件 NG（実装 %zu / 型定義 %zu 件）\n",
                    g_checks, g_failures, impl.size(), def.size());
        std::printf("→ tools/lua-defs/dx12e.lua（prelude は dx12e-prelude.lua）に追記・削除すること。\n"
                    "  意図的な差だけ tools/lua-defs/drift_allowlist.txt へ「名前  # 理由」で書く。\n");
        return 1;
    }
    std::printf("\nlua_defs_drift: %d チェックすべて通過（実装 %zu / 型定義 %zu 件）\n",
                g_checks, impl.size(), def.size());
    return 0;
}
