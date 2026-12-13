// Lua 束縛ソース（src/scripting/*.cpp）をテキストとして走査する共通ヘルパ。
// tests/lua_api_doc_test.cpp（束縛 → describe_lua_api）と
// tests/lua_defs_drift_test.cpp（束縛 ⇔ tools/lua-defs の型定義）が共有する。
//
// エンジンをリンクしない・GPU も Lua も要らない。ソースを文字列として読むだけ。
#pragma once

#include <algorithm>
#include <cctype>
#include <functional>
#include <set>
#include <sstream>
#include <string>

namespace luascan
{
inline bool IsIdentifier(const std::string& s)
{
    if (s.empty()) return false;
    if (!(std::isalpha(static_cast<unsigned char>(s[0])) || s[0] == '_')) return false;
    return std::all_of(s.begin(), s.end(), [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
    });
}

// new_usertype<T>("Name", "key", &T::member, ...) の「Name」と「key」を 1 件ずつ onKey へ渡す。
//
// ★usertype の中身は「行頭に "識別子", が来て、その後ろにメンバポインタかラムダが続く」
//   という書き方で揃っている。この形だけを拾えば、prose の文字列や
//   kSafeLibs のような**文字列だけが並ぶ配列**（"unpack", "rawget", ... ）を巻き込まない。
//   実測: 190 個ヒットして誤検出ゼロ。
// usertype 名は直前の `new_usertype<...>("Name"` から取る（無ければ空文字）。
inline void ScanUsertypeKeys(const std::string& src,
                             const std::function<void(const std::string& usertype,
                                                      const std::string& key)>& onKey)
{
    std::string current;
    std::istringstream in(src);
    std::string line;
    while (std::getline(in, line))
    {
        const std::size_t nu = line.find("new_usertype<");
        if (nu != std::string::npos)
        {
            const std::size_t q1 = line.find('"', nu);
            const std::size_t q2 = (q1 == std::string::npos) ? q1 : line.find('"', q1 + 1);
            if (q2 != std::string::npos) current = line.substr(q1 + 1, q2 - q1 - 1);
            continue;
        }

        std::size_t i = line.find_first_not_of(" \t");
        if (i == std::string::npos || line[i] != '"') continue;
        const std::size_t b = i + 1;
        const std::size_t e = line.find('"', b);
        if (e == std::string::npos || e == b) continue;

        const std::string name = line.substr(b, e - b);
        if (!IsIdentifier(name)) continue;

        std::size_t j = line.find_first_not_of(" \t", e + 1);
        if (j == std::string::npos || line[j] != ',') continue;
        j = line.find_first_not_of(" \t", j + 1);
        // 残りが空 or さらに文字列 = 束縛ではなくただの文字列配列
        if (j == std::string::npos || line[j] == '"') continue;
        onKey(current, name);
    }
}

// usertype のキーを usertype 名を捨てて全部集める（lua_api_doc_test 用）。
inline std::set<std::string> CollectUsertypeKeys(const std::string& src)
{
    std::set<std::string> out;
    ScanUsertypeKeys(src, [&out](const std::string&, const std::string& key) { out.insert(key); });
    return out;
}
} // namespace luascan
