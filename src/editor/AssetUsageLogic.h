#pragma once

// ===== 参照元の一覧と未使用アセット（E2）の純ロジック =====
//
// プロジェクトの assets 以下のデータファイル（シーン・.prefab・.dxmat・.animfsm・.uianim ほか JSON 系）を読み、
// 「どのファイルが、どのアセットを、(シーンなら) どのエンティティで参照しているか」の索引を作る。
// 参照とみなす文字列の式は **クックの依存解析と同じ**（scene/Cook.h の IsAssetPathString / CollectAssetPathStrings /
// NormalizeAssetRef）。ここで別の式を持たない（持つと「クックでは同梱されるのに未使用と出る」が起きる）。
//
//   Build(...)        … 索引を作る（読み取りだけ。ファイルは書かない）
//   UsersOf(...)      … 1 つのアセットの参照元（ファイルごと + シーンのエンティティ名）
//   FindUnused(...)   … どこからも参照されていないアセット。種類別・大きい順。
//                        Lua の文字列に名前が出るもの / 同じフォルダにモデルがあるテクスチャは「確実に未使用」とは言えないので別グループ。
//
// ★限界（画面にも出す）: 参照は「文字列としてデータに書かれているもの」だけ。.fbx / .obj / .dae の中身が持つテクスチャ名、
//   Lua が組み立てるパス（"sounds/" .. name）は拾えない。Lua は文字列リテラルの一致・フォルダ接頭辞で「可能性」まで。
//   参照の連鎖は辿らない（未使用の .dxmat が使っているテクスチャは「参照されている」と数える）。

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "scene/Cook.h"

namespace dx12e::assetusage
{

namespace fs = std::filesystem;
using json = nlohmann::json;

struct EntityHit
{
    std::string name;
    std::string guid;   // 16 桁 16 進（無ければ空）
};

// 1 つのファイルから 1 つのアセットへの参照。
struct Ref
{
    std::string holder;              // assets からの相対（/ 区切り・元の大小）
    std::string kind;                // "シーン" / "プレハブ" / "マテリアル" / ...
    bool        isScene = false;     // エンティティの一覧を持つ（entities 配列がある）
    std::vector<EntityHit> entities; // 最大 kMaxEntitiesPerRef
    bool        entitiesTruncated = false;
};
constexpr size_t kMaxEntitiesPerRef = 64;

struct FileInfo
{
    std::string rel;       // assets からの相対（/ 区切り・元の大小）
    uint64_t    size = 0;
    std::string kind;      // 種類（モデル / テクスチャ / ...）
};

struct Index
{
    std::map<std::string, std::vector<Ref>> refs;   // 正規形のパス → 参照元
    std::vector<FileInfo> files;                    // 未使用の候補になる実体（既知のアセット拡張子）
    std::set<std::string> luaLiterals;              // Lua の文字列リテラル（正規形）
    std::set<std::string> modelDirs;                // .fbx / .obj / .dae / .glb / .gltf があるフォルダ（正規形・末尾 /）
    size_t holdersScanned = 0;
    size_t filesSeen = 0;
    bool   truncated = false;                       // 上限で打ち切った
};

struct Limits
{
    size_t maxFiles = 200000;
    uintmax_t maxHolderBytes = 48ull * 1024 * 1024;
    uintmax_t maxLuaBytes = 4ull * 1024 * 1024;
};

inline std::string Lower(std::string s)
{
    for (char& c : s) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}

inline std::string ExtOf(const std::string& rel)
{
    const size_t d = rel.find_last_of('.');
    const size_t s = rel.find_last_of('/');
    if (d == std::string::npos || (s != std::string::npos && d < s)) return {};
    return Lower(rel.substr(d));
}

inline bool IsHolderExt(const std::string& e)
{
    return e == ".json" || e == ".prefab" || e == ".dxmat" || e == ".dxmg" || e == ".animfsm" || e == ".uianim"
        || e == ".spranim" || e == ".terrainlayers" || e == ".uvfx" || e == ".dxseq" || e == ".gltf";
}

inline std::string KindOfHolder(const std::string& rel, bool isScene)
{
    const std::string e = ExtOf(rel);
    if (e == ".prefab") return "プレハブ";
    if (e == ".dxmat" || e == ".dxmg") return "マテリアル";
    if (e == ".animfsm") return "アニメーション状態機械";
    if (e == ".uianim" || e == ".spranim") return "アニメーション";
    if (e == ".terrainlayers") return "地形レイヤー";
    if (e == ".gltf") return "モデル";
    if (isScene) return "シーン";
    return "データ";
}

// 種類の表示順（未使用の一覧の並び）。
inline const std::vector<std::string>& KindOrder()
{
    static const std::vector<std::string> k = { "モデル", "テクスチャ", "音声", "マテリアル", "プレハブ", "フォント", "その他" };
    return k;
}

inline std::string KindOfAsset(const std::string& rel)
{
    const std::string e = ExtOf(rel);
    if (e == ".glb" || e == ".gltf" || e == ".fbx" || e == ".obj" || e == ".dae" || e == ".vgeo" || e == ".smsh") return "モデル";
    if (e == ".png" || e == ".jpg" || e == ".jpeg" || e == ".dds" || e == ".tga" || e == ".hdr" || e == ".exr" || e == ".bmp") return "テクスチャ";
    if (e == ".wav" || e == ".ogg" || e == ".mp3" || e == ".flac") return "音声";
    if (e == ".dxmat" || e == ".dxmg") return "マテリアル";
    if (e == ".prefab") return "プレハブ";
    if (e == ".ttf" || e == ".otf") return "フォント";
    return "その他";
}

// 未使用の候補にしない拡張子（コード。Lua の require やシェーダの include で使われる）。
inline bool IsCodeExt(const std::string& e) { return e == ".lua" || e == ".hlsl"; }

inline bool ReadText(const fs::path& p, uintmax_t maxBytes, std::string& out)
{
    std::error_code ec;
    const auto sz = fs::file_size(p, ec);
    if (ec || sz > maxBytes) return false;
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    out.assign((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return true;
}

// Lua のソースから文字列リテラルを拾う（"..." と '...'。コメント・長い括弧は区別しない＝多めに拾う側へ倒す）。
inline void CollectLuaLiterals(const std::string& src, std::set<std::string>& out)
{
    const size_t n = src.size();
    for (size_t i = 0; i < n; ++i)
    {
        const char q = src[i];
        if (q != '"' && q != '\'') continue;
        std::string lit;
        size_t j = i + 1;
        for (; j < n && src[j] != q && src[j] != '\n'; ++j)
        {
            if (src[j] == '\\' && j + 1 < n) ++j;
            lit.push_back(src[j]);
        }
        if (j < n && src[j] == q && lit.size() >= 3 && lit.size() <= 260) out.insert(cook::NormalizeAssetRef(lit));
        i = j;
    }
}

inline std::string DirOf(const std::string& normRel)
{
    const size_t s = normRel.find_last_of('/');
    return s == std::string::npos ? std::string() : normRel.substr(0, s + 1);
}

inline std::string BaseOf(const std::string& normRel)
{
    const size_t s = normRel.find_last_of('/');
    return s == std::string::npos ? normRel : normRel.substr(s + 1);
}

// 1 つのデータファイルを索引へ足す。
inline void AddHolder(Index& idx, const std::string& rel, const json& root)
{
    const std::string selfNorm = cook::NormalizeAssetRef(rel);
    const bool isScene = root.is_object() && root.contains("entities") && root["entities"].is_array();
    const std::string kind = KindOfHolder(rel, isScene);

    std::map<std::string, Ref> perTarget;
    auto refFor = [&](const std::string& target) -> Ref&
    {
        auto it = perTarget.find(target);
        if (it == perTarget.end())
        {
            Ref r;
            r.holder = rel; r.kind = kind; r.isScene = isScene;
            it = perTarget.emplace(target, std::move(r)).first;
        }
        return it->second;
    };

    std::set<std::pair<std::string, std::string>> all;
    cook::CollectAssetPathStrings(root, all);
    for (const auto& pk : all)
    {
        const std::string t = cook::NormalizeAssetRef(pk.first);
        if (t != selfNorm) refFor(t);
    }
    if (isScene)
    {
        for (const json& ej : root["entities"])
        {
            if (!ej.is_object()) continue;
            std::set<std::pair<std::string, std::string>> mine;
            cook::CollectAssetPathStrings(ej, mine);
            if (mine.empty()) continue;
            EntityHit hit;
            hit.name = ej.value("name", std::string());
            hit.guid = ej.value("guid", std::string());
            std::set<std::string> done;
            for (const auto& pk : mine)
            {
                const std::string t = cook::NormalizeAssetRef(pk.first);
                if (t == selfNorm || !done.insert(t).second) continue;
                Ref& r = refFor(t);
                if (r.entities.size() < kMaxEntitiesPerRef) r.entities.push_back(hit);
                else r.entitiesTruncated = true;
            }
        }
    }
    for (auto& kv : perTarget) idx.refs[kv.first].push_back(std::move(kv.second));
}

// .gltf は JSON。外部の画像 / バッファの uri（このファイルからの相対）を参照として足す。
inline void AddGltfRefs(Index& idx, const std::string& rel, const json& root)
{
    if (!root.is_object()) return;
    const std::string selfNorm = cook::NormalizeAssetRef(rel);
    const std::string dir = DirOf(selfNorm);
    auto addUris = [&](const char* key)
    {
        if (!root.contains(key) || !root[key].is_array()) return;
        for (const json& e : root[key])
        {
            if (!e.is_object() || !e.contains("uri") || !e["uri"].is_string()) continue;
            const std::string u = e["uri"].get<std::string>();
            if (u.rfind("data:", 0) == 0) continue;
            const fs::path p = (fs::path(dir) / fs::path(u)).lexically_normal();
            const std::string t = cook::NormalizeAssetRef(p.generic_string());
            if (t == selfNorm) continue;
            Ref r; r.holder = rel; r.kind = "モデル";
            idx.refs[t].push_back(std::move(r));
        }
    };
    addUris("images");
    addUris("buffers");
}

// assetsRoot 以下を読んで索引を作る。extraHolders は assets の外のデータファイル（プロジェクトの設定 JSON など。絶対パス）。
// scriptsRoot は .lua の置き場（assets の外にある場合）。
inline Index Build(const fs::path& assetsRoot, const std::vector<fs::path>& extraHolders = {},
                   const fs::path& scriptsRoot = {}, const Limits& lim = {})
{
    Index idx;
    std::error_code ec;
    if (fs::is_directory(assetsRoot, ec))
    {
        for (fs::recursive_directory_iterator it(assetsRoot, fs::directory_options::skip_permission_denied, ec), end; it != end; it.increment(ec))
        {
            if (ec) break;
            const std::string name = it->path().filename().string();
            std::error_code e2;
            if (!name.empty() && name[0] == '.')
            {
                if (it->is_directory(e2)) it.disable_recursion_pending();
                continue;
            }
            if (!it->is_regular_file(e2)) continue;
            if (++idx.filesSeen > lim.maxFiles) { idx.truncated = true; break; }
            const std::string rel = fs::relative(it->path(), assetsRoot, e2).generic_string();
            if (e2 || rel.empty()) continue;
            const std::string ext = ExtOf(rel);
            const std::string norm = cook::NormalizeAssetRef(rel);

            if (ext == ".lua")
            {
                std::string src;
                if (ReadText(it->path(), lim.maxLuaBytes, src)) CollectLuaLiterals(src, idx.luaLiterals);
            }
            if (IsHolderExt(ext))
            {
                std::string text;
                if (ReadText(it->path(), lim.maxHolderBytes, text))
                {
                    json root = json::parse(text, nullptr, false);
                    if (!root.is_discarded())
                    {
                        ++idx.holdersScanned;
                        if (ext == ".gltf") AddGltfRefs(idx, rel, root);
                        else AddHolder(idx, rel, root);
                    }
                }
            }
            if (cook::IsAssetPathString(rel) && !IsCodeExt(ext))
            {
                FileInfo fi;
                fi.rel = rel;
                std::error_code e3;
                fi.size = static_cast<uint64_t>(it->file_size(e3));
                if (e3) fi.size = 0;
                fi.kind = KindOfAsset(rel);
                idx.files.push_back(std::move(fi));
                if (ext == ".fbx" || ext == ".obj" || ext == ".dae" || ext == ".glb" || ext == ".gltf") idx.modelDirs.insert(DirOf(norm));
            }
        }
    }
    for (const fs::path& p : extraHolders)
    {
        std::string text;
        if (!ReadText(p, lim.maxHolderBytes, text)) continue;
        json root = json::parse(text, nullptr, false);
        if (root.is_discarded()) continue;
        ++idx.holdersScanned;
        AddHolder(idx, "../" + p.filename().generic_string(), root);
    }
    if (!scriptsRoot.empty() && fs::is_directory(scriptsRoot, ec) && !fs::equivalent(scriptsRoot, assetsRoot, ec))
    {
        for (fs::recursive_directory_iterator it(scriptsRoot, fs::directory_options::skip_permission_denied, ec), end; it != end; it.increment(ec))
        {
            if (ec) break;
            std::error_code e2;
            if (!it->is_regular_file(e2) || Lower(it->path().extension().string()) != ".lua") continue;
            std::string src;
            if (ReadText(it->path(), lim.maxLuaBytes, src)) CollectLuaLiterals(src, idx.luaLiterals);
        }
    }
    return idx;
}

// 1 つのアセットの参照元。rel は assets からの相対（表記ゆれは吸収する）。
inline std::vector<Ref> UsersOf(const Index& idx, const std::string& rel)
{
    const auto it = idx.refs.find(cook::NormalizeAssetRef(rel));
    return it == idx.refs.end() ? std::vector<Ref>() : it->second;
}

enum class UnusedClass { Unused, LuaMaybe, ModelSibling };

struct UnusedItem
{
    std::string rel;
    uint64_t    size = 0;
    std::string kind;
    UnusedClass cls = UnusedClass::Unused;
    std::string why;   // 「Lua から参照の可能性」のときの根拠（一致した文字列）
};

inline const char* ClassLabel(UnusedClass c)
{
    return c == UnusedClass::LuaMaybe ? "Lua から参照の可能性" : c == UnusedClass::ModelSibling ? "モデルの付属の可能性" : "未使用";
}

// Lua のリテラルに触れているか。完全一致 / ファイル名一致 / フォルダ接頭辞（"sounds/" .. name のような組み立て）。
inline bool LuaMentions(const Index& idx, const std::string& norm, std::string& why)
{
    if (idx.luaLiterals.count(norm)) { why = norm; return true; }
    const std::string base = BaseOf(norm);
    if (!base.empty() && idx.luaLiterals.count(base)) { why = base; return true; }
    for (const std::string& lit : idx.luaLiterals)
    {
        if (lit.size() > base.size() + 1 && lit.compare(lit.size() - base.size() - 1, base.size() + 1, "/" + base) == 0)
        { why = lit; return true; }
        if (lit.size() > 2 && lit.back() == '/' && norm.rfind(lit, 0) == 0) { why = lit; return true; }
    }
    return false;
}

inline std::vector<UnusedItem> FindUnused(const Index& idx)
{
    std::vector<UnusedItem> out;
    for (const FileInfo& f : idx.files)
    {
        const std::string norm = cook::NormalizeAssetRef(f.rel);
        if (idx.refs.count(norm)) continue;
        UnusedItem u;
        u.rel = f.rel; u.size = f.size; u.kind = f.kind;
        if (LuaMentions(idx, norm, u.why)) u.cls = UnusedClass::LuaMaybe;
        else if (f.kind == "テクスチャ" && idx.modelDirs.count(DirOf(norm))) u.cls = UnusedClass::ModelSibling;
        out.push_back(std::move(u));
    }
    const auto kindRank = [](const std::string& k)
    {
        const auto& o = KindOrder();
        const auto it = std::find(o.begin(), o.end(), k);
        return static_cast<int>(it - o.begin());
    };
    std::sort(out.begin(), out.end(), [&](const UnusedItem& a, const UnusedItem& b)
    {
        if (a.cls != b.cls) return static_cast<int>(a.cls) < static_cast<int>(b.cls);
        const int ka = kindRank(a.kind), kb = kindRank(b.kind);
        if (ka != kb) return ka < kb;
        if (a.size != b.size) return a.size > b.size;
        return a.rel < b.rel;
    });
    return out;
}

inline std::string FormatBytes(uint64_t n)
{
    char buf[48];
    if (n >= 1024ull * 1024 * 1024) std::snprintf(buf, sizeof(buf), "%.2f GB", static_cast<double>(n) / (1024.0 * 1024 * 1024));
    else if (n >= 1024ull * 1024) std::snprintf(buf, sizeof(buf), "%.1f MB", static_cast<double>(n) / (1024.0 * 1024));
    else if (n >= 1024) std::snprintf(buf, sizeof(buf), "%.1f KB", static_cast<double>(n) / 1024.0);
    else std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(n));
    return buf;
}

inline json ToJson(const Ref& r)
{
    json j = { { "file", r.holder }, { "kind", r.kind } };
    if (r.isScene)
    {
        json es = json::array();
        for (const EntityHit& e : r.entities) es.push_back({ { "name", e.name }, { "guid", e.guid } });
        j["entities"] = std::move(es);
        if (r.entitiesTruncated) j["entitiesTruncated"] = true;
    }
    return j;
}

inline json ToJson(const UnusedItem& u)
{
    json j = { { "path", u.rel }, { "size", u.size }, { "kind", u.kind }, { "class", ClassLabel(u.cls) } };
    if (!u.why.empty()) j["luaMatch"] = u.why;
    return j;
}

} // namespace dx12e::assetusage
