#pragma once
// .uvfx の名前と場所の決まり（vfx_place / vfx_list / Lua の fx:spawn が共有する。読む関数は呼び出し側が渡す）。
#include <string>
#include <vector>

#include "core/Types.h"

namespace dx12e::vfx
{

// プリセット名を探すフォルダ（assets 相対。先に見つかった方）
inline constexpr const char* kPresetDirs[] = { "engine/vfx2/presets/", "engine/vfx_core/", "vfx/" };

// プリセット名 → assets 相対パス。パス（'/' か ".uvfx" を含む）はそのまま。見つからなければ空。
//   read(rel) は中身を返す（無ければ空の vector）。
template <class ReadFn>
std::string ResolveAssetPath(const std::string& nameOrPath, ReadFn&& read)
{
    if (nameOrPath.empty()) return {};
    if (nameOrPath.find('/') != std::string::npos || nameOrPath.find(".uvfx") != std::string::npos) return nameOrPath;
    for (const char* dir : kPresetDirs)
    {
        std::string p = std::string(dir) + nameOrPath + ".uvfx";
        if (!read(p).empty()) return p;
    }
    return {};
}

// "engine/vfx2/presets/p_torch.uvfx" → "p_torch"
inline std::string AssetStem(const std::string& path)
{
    const size_t slash = path.find_last_of('/');
    std::string s = slash == std::string::npos ? path : path.substr(slash + 1);
    if (s.size() > 5 && s.compare(s.size() - 5, 5, ".uvfx") == 0) s.resize(s.size() - 5);
    return s;
}

// Lua の文から、使うエフェクトの名前を拾う（場面を読み込んだときの先読み用。取りこぼしても、出すときに裏で作るので絵は出る）。
//   拾うもの: "...uvfx" で終わる文字列と、asset = "名前"（fx:spawn の書き方）。行のコメント（--）は読まない
inline std::vector<std::string> ScriptEffects(const std::string& lua)
{
    std::vector<std::string> out;
    const auto add = [&](const std::string& s) { for (const std::string& o : out) if (o == s) return; out.push_back(s); };
    const auto isName = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; };
    for (size_t i = 0; i < lua.size(); ++i)
    {
        const char q = lua[i];
        if (q == '-' && i + 1 < lua.size() && lua[i + 1] == '-') { while (i < lua.size() && lua[i] != '\n') ++i; continue; }
        if (q != '"' && q != '\'') continue;
        size_t e = i + 1;
        while (e < lua.size() && lua[e] != q && lua[e] != '\n') e += lua[e] == '\\' ? 2 : 1;
        if (e >= lua.size()) break;
        if (lua[e] != q) { i = e; continue; }
        const std::string s = lua.substr(i + 1, e - i - 1);
        bool use = s.size() > 5 && s.compare(s.size() - 5, 5, ".uvfx") == 0;
        if (!use && !s.empty())
        {
            size_t b = i;
            const auto back = [&] { while (b > 0 && (lua[b - 1] == ' ' || lua[b - 1] == '\t')) --b; };
            back();
            if (b > 0 && lua[b - 1] == '=')
            {
                --b; back();
                use = b >= 5 && lua.compare(b - 5, 5, "asset") == 0 && (b == 5 || !isName(lua[b - 6]));
            }
        }
        if (use) add(s);
        i = e;
    }
    return out;
}

} // namespace dx12e::vfx
