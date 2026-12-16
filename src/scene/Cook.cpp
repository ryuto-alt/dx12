#include "scene/Cook.h"

#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <charconv>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

#include "ecs/InstanceGroup.h"
#include "scene/SceneFormatV2.h"
#include "scene/ScenePartition.h"

namespace dx12e::cook
{

namespace fs = std::filesystem;
using json = nlohmann::json;
using ojson = nlohmann::ordered_json;

// ===================== ハッシュ =====================
void Hasher128::Update(const void* p, size_t n)
{
    const unsigned char* c = static_cast<const unsigned char*>(p);
    constexpr uint64_t kPrime = 1099511628211ull;
    while (n >= 8)
    {
        uint64_t w;
        std::memcpy(&w, c, 8);
        a = (a ^ w) * kPrime;
        a ^= a >> 29;
        b = (b + w) * 0x100000001B3ull;
        b ^= b >> 31;
        c += 8; n -= 8;
    }
    while (n--)
    {
        a = (a ^ *c) * kPrime;
        b = (b + *c + 1) * 0x100000001B3ull;
        ++c;
    }
    // 長さの境界を混ぜる（"ab"+"c" と "a"+"bc" を区別する）
    a ^= 0xFF; a *= kPrime;
}

std::string Hasher128::Hex() const
{
    char buf[40];
    std::snprintf(buf, sizeof(buf), "%016llx%016llx", static_cast<unsigned long long>(a), static_cast<unsigned long long>(b));
    return buf;
}

std::string Hash128Hex(const std::string& data)
{
    Hasher128 h;
    h.UpdateStr(data);
    return h.Hex();
}

namespace
{
std::string Norm(std::string p)
{
    for (char& c : p) { if (c == '\\') c = '/'; c = static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }
    while (p.rfind("./", 0) == 0) p.erase(0, 2);
    return p;
}

bool GlobMatch(const std::string& pat, const std::string& s)
{
    size_t pi = 0, si = 0, star = std::string::npos, mark = 0;
    while (si < s.size())
    {
        if (pi < pat.size() && pat[pi] == '*') { star = pi++; mark = si; }
        else if (pi < pat.size() && pat[pi] == s[si]) { ++pi; ++si; }
        else if (star != std::string::npos) { pi = star + 1; si = ++mark; }
        else return false;
    }
    while (pi < pat.size() && pat[pi] == '*') ++pi;
    return pi == pat.size();
}

bool EndsWith(const std::string& s, const char* suf)
{
    const size_t l = std::strlen(suf);
    return s.size() >= l && s.compare(s.size() - l, l, suf) == 0;
}

bool ReadFileAll(const fs::path& p, std::string& out)
{
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    f.seekg(0, std::ios::end);
    const std::streamoff sz = f.tellg();
    f.seekg(0, std::ios::beg);
    out.assign(sz > 0 ? static_cast<size_t>(sz) : 0, '\0');
    if (sz > 0) f.read(out.data(), sz);
    return true;
}

uint64_t Fnv64(const std::string& s)
{
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : s) { h ^= c; h *= 1099511628211ull; }
    return h;
}

// UTF-8 の std::string <-> fs::path（Windows の narrow は ANSI 扱いなので、日本語名を壊さないよう必ず通す）
std::string ToU8(const fs::path& p)
{
    const auto u = p.generic_u8string();
    return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}
fs::path FromU8(const std::string& s)
{
    return fs::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

// 長さ付きで混ぜる（"ab"+"c" と "a"+"bc" を区別する）
void HashField(Hasher128& h, const std::string& s)
{
    const uint64_t n = s.size();
    h.Update(&n, sizeof(n));
    h.Update(s.data(), s.size());
}
} // namespace

bool WriteFileAtomic(const std::string& path, const std::string& bytes)
{
    std::error_code ec;
    const fs::path target = FromU8(path);
    fs::create_directories(target.parent_path(), ec);
    static std::atomic<uint32_t> s_seq{0};
    fs::path tmp = target;
    tmp += ".tmp" + std::to_string(GetCurrentProcessId()) + "_" + std::to_string(s_seq++);
    bool ok = false;
    {
        std::ofstream o(tmp, std::ios::binary | std::ios::trunc);
        if (o)
        {
            o.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
            o.close();
            ok = !o.fail();   // close 後に確かめる（バッファの書き出しの失敗はここで出る）
        }
    }
    if (ok)
    {
        fs::rename(tmp, target, ec);
        if (ec) { fs::remove(target, ec); ec.clear(); fs::rename(tmp, target, ec); }   // 既存を置き換えられない環境への保険
        ok = !ec;
    }
    if (!ok) fs::remove(tmp, ec);
    return ok;
}

void TouchCacheFile(const std::string& path)
{
    std::error_code ec;
    fs::last_write_time(FromU8(path), fs::file_time_type::clock::now(), ec);
}

size_t TrimCacheDir(const std::string& dir, const char* ext, size_t maxFiles, uint64_t maxBytes)
{
    std::error_code ec;
    const fs::path d = FromU8(dir);
    if (!fs::is_directory(d, ec)) return 0;
    struct F { fs::path p; fs::file_time_type t; uint64_t sz; };
    std::vector<F> files;
    size_t removed = 0;
    const auto now = fs::file_time_type::clock::now();
    for (fs::directory_iterator it(d, ec), end; !ec && it != end; it.increment(ec))
    {
        std::error_code e2;
        if (!it->is_regular_file(e2)) continue;
        const fs::path& p = it->path();
        const std::string name = ToU8(p.filename());
        const auto t = fs::last_write_time(p, e2);
        if (name.find(".tmp") != std::string::npos)
        {
            // 他のプロセスが今書いている途中のものは触らない（10 分より古いものだけ残骸とみなす）
            if (!e2 && now - t > std::chrono::minutes(10)) { fs::remove(p, e2); ++removed; }
            continue;
        }
        if (p.extension() != ext) continue;
        files.push_back({p, t, static_cast<uint64_t>(fs::file_size(p, e2))});
    }
    std::sort(files.begin(), files.end(), [](const F& a, const F& b) { return a.t > b.t; });   // 新しい順
    uint64_t total = 0;
    for (size_t i = 0; i < files.size(); ++i)
    {
        total += files[i].sz;
        if (i >= maxFiles || total > maxBytes)
        {
            std::error_code e2;
            fs::remove(files[i].p, e2);
            ++removed;
        }
    }
    return removed;
}

// ===================== 分類 =====================
const char* AssetClassName(AssetClass c)
{
    switch (c)
    {
    case AssetClass::PassThrough: return "passThrough";
    case AssetClass::CookScene: return "cookScene";
    case AssetClass::CookDataDoc: return "cookDataDoc";
    case AssetClass::CookMesh: return "cookMesh";
    case AssetClass::RejectUnregisteredJson: return "rejectUnregisteredJson";
    case AssetClass::AbsorbedIntoScene: return "absorbedIntoScene";
    case AssetClass::Excluded: return "excluded";
    }
    return "?";
}

AssetClass ClassifyAssetForShipping(const std::string& relPath, const ClassifyOptions& opt)
{
    const std::string p = Norm(relPath);
    for (const std::string& g : opt.excludeGlobs)
        if (GlobMatch(Norm(g), p)) return AssetClass::Excluded;

    // 分割保存のセルは「<名前>.parts/cell_*.json」（1 段だけ）で、隣に <名前>.json があるものだけ。他は普通の .json として扱う。
    {
        const size_t slash = p.rfind('/');
        if (slash != std::string::npos && EndsWith(p, ".json"))
        {
            const std::string dir = p.substr(0, slash);
            const std::string file = p.substr(slash + 1);
            if (EndsWith(dir, ".parts") && file.rfind("cell_", 0) == 0)
            {
                bool hasScene = true;
                if (!opt.assetsDir.empty())
                {
                    std::error_code ec;
                    hasScene = fs::exists(FromU8(opt.assetsDir) / FromU8(dir.substr(0, dir.size() - 6) + ".json"), ec);
                }
                if (hasScene) return AssetClass::AbsorbedIntoScene;
            }
        }
    }

    datadoc::Kind k = datadoc::KindForPath(p);
    if (k == datadoc::Kind::SceneCell) k = datadoc::Kind::Generic;   // 上の厳密な判定を通らなかった .parts 下の json は普通の json
    if (k != datadoc::Kind::Generic && k != datadoc::Kind::Manifest) return AssetClass::CookDataDoc;
    if (k == datadoc::Kind::Manifest) return AssetClass::CookDataDoc;

    static const char* const kModelExts[] = {".glb", ".gltf", ".fbx", ".obj", ".dae"};
    for (const char* e : kModelExts)
        if (EndsWith(p, e)) return AssetClass::CookMesh;

    if (EndsWith(p, ".json"))
    {
        // scenes/ 直下から下（サブフォルダも可）の .json はシーン
        if (p.rfind("scenes/", 0) == 0) return AssetClass::CookScene;
        return AssetClass::RejectUnregisteredJson;
    }
    return AssetClass::PassThrough;
}

// ===================== UNOB =====================
CookResult CookDataDocBytes(const std::string& relPath, const std::string& bytes)
{
    CookResult r;
    const datadoc::Kind kind = datadoc::KindForPath(relPath);
    if (kind == datadoc::Kind::Generic) { r.errors.push_back("登録されていない種類です: " + relPath); return r; }
    if (datadoc::IsUnob(bytes)) { r.bytes = bytes; r.ok = true; return r; }

    if (kind == datadoc::Kind::InstSidecar)
    {
        // 実行時と同じ ParseLine で 1 行ずつ読み、平らな f32 配列（1 行 9 個 = 位置・回転・スケール。省略された末尾は既定値）にする。
        // ★壊れた行が 1 つでもあればクックを拒否する（実行時のテキスト読みは壊れた行を読み飛ばすが、出荷物では黙って欠けさせない）。
        std::vector<float> flat;
        flat.reserve(bytes.size() / 40 * 9 + 9);
        size_t pos = 0, lineNo = 0, rows = 0;
        while (pos < bytes.size())
        {
            size_t e = bytes.find('\n', pos);
            if (e == std::string::npos) e = bytes.size();
            std::string_view line(bytes.data() + pos, e - pos);
            pos = e + 1;
            ++lineNo;
            size_t k = 0;
            while (k < line.size() && (line[k] == ' ' || line[k] == '\t' || line[k] == '\r')) ++k;
            if (k == line.size()) continue;   // 空行は無視（実行時と同じ）
            instgroup::InstanceTRS t;
            if (!instgroup::ParseLine(line, t))
            {
                r.errors.push_back(relPath + ": " + std::to_string(lineNo) + " 行目を読めません（壊れた行があるサイドカーはクックしません）");
                return r;
            }
            const float v[9] = {t.p.x, t.p.y, t.p.z, t.r.x, t.r.y, t.r.z, t.s.x, t.s.y, t.s.z};
            flat.insert(flat.end(), v, v + 9);
            ++rows;
        }
        r.bytes = datadoc::EncodeUnobF32Rows(flat.data(), rows, 9, kind);
        r.ok = true;
        return r;
    }

    // コメント許可は実行時のローダーと同じ種類だけ（.animfsm）。他は厳密な JSON（実行時に読めないものをクックで通さない）
    const bool ignoreComments = (kind == datadoc::Kind::AnimFsm);
    try
    {
        ojson doc = datadoc::ParseT<ojson>(bytes.begin(), bytes.end(), /*allow_exceptions=*/false, ignoreComments);
        if (doc.is_discarded())
        {
            r.errors.push_back(relPath + ": JSON として読めません");
            return r;
        }
        r.bytes = datadoc::EncodeUnobT<ojson>(doc, kind);
    }
    catch (const std::exception& e)
    {
        r.errors.push_back(relPath + ": " + e.what());
        return r;
    }
    r.ok = true;
    return r;
}

CookResult CookDataDoc(const std::string& absPath)
{
    std::string bytes;
    if (!ReadFileAll(absPath, bytes))
    {
        CookResult r;
        r.errors.push_back("開けません: " + absPath);
        return r;
    }
    return CookDataDocBytes(absPath, bytes);
}

// ===================== 依存のハッシュ =====================
std::string ComputeSceneDependencyHash(const std::string& scenePath, const std::string& sceneText, const std::string& assetsDir,
                                       HashScope scope)
{
    Hasher128 h;
    HashField(h, "UNOS");
    const uint32_t vs[2] = {kUnosVersion, kSerializerVersion};
    h.Update(vs, sizeof(vs));
    if (scope == HashScope::Full)
    {
        // 既定値の表（埋め込み）。表が変わると v2 補完後の値が変わる（出荷用の記録）
        static const std::string defaultsHash = Hash128Hex(scenefmt::DefaultsV2().dump());
        HashField(h, defaultsHash);
    }
    HashField(h, sceneText);

    auto hashDir = [&](const fs::path& dir, const char* ext) {
        std::error_code ec;
        if (!fs::is_directory(dir, ec)) return;
        std::vector<fs::path> files;
        for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
            if (it->is_regular_file(ec) && it->path().extension() == ext) files.push_back(it->path());
        std::sort(files.begin(), files.end());
        for (const fs::path& f : files)
        {
            HashField(h, ToU8(f.filename()));
            std::string b;
            ReadFileAll(f, b);
            HashField(h, b);
        }
    };
    hashDir(scenepart::PartsDirFor(scenePath), ".json");          // 分割保存のセル（木に統合される）
    if (scope == HashScope::TreeOnly) return h.Hex();
    hashDir(instgroup::SidecarDirFor(scenePath), ".jsonl");      // インスタンス群

    // プレハブ（prefabLink の sourcePath）。本文の文字列走査で拾う（パースしない）
    std::set<std::string> prefabs;
    {
        const std::string key = "\"sourcePath\"";
        size_t pos = 0;
        while ((pos = sceneText.find(key, pos)) != std::string::npos)
        {
            pos += key.size();
            size_t q = sceneText.find('"', sceneText.find(':', pos));
            if (q == std::string::npos) break;
            const size_t e = sceneText.find('"', q + 1);
            if (e == std::string::npos) break;
            prefabs.insert(sceneText.substr(q + 1, e - q - 1));
            pos = e + 1;
        }
    }
    for (const std::string& pf : prefabs)
    {
        HashField(h, pf);
        std::string b;
        if (!assetsDir.empty()) ReadFileAll(FromU8(assetsDir) / FromU8(pf), b);
        HashField(h, b);
    }
    return h.Hex();
}

namespace
{
// <名前>-<パスの短いハッシュ>-  （同じファイルのキャッシュを探す前置き）
std::string CachePrefix(const std::string& scenePath)
{
    const fs::path sp = FromU8(scenePath);
    std::string norm = Norm(ToU8(sp));
    std::string stem = ToU8(sp.stem());
    for (char& c : stem) if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') c = '_';
    return stem + "-" + Hash128Hex(norm).substr(0, 8) + "-";
}
} // namespace

std::string EditorCachePath(const std::string& assetsDir, const std::string& scenePath, const std::string& dependencyHash)
{
    fs::path a = FromU8(assetsDir);
    if (!a.has_filename()) a = a.parent_path();   // 末尾の区切りを落とす
    return ToU8(a.parent_path() / ".dx12" / "cache" / "scenes" / FromU8(CachePrefix(scenePath) + dependencyHash + ".unoscene"));
}

void PruneEditorCache(const std::string& cachePathJustWritten)
{
    std::error_code ec;
    const fs::path cur = FromU8(cachePathJustWritten);
    const std::string name = ToU8(cur.filename());
    const size_t dash = name.rfind('-');                 // 末尾の "-<依存のハッシュ>.unoscene" の前まで = シーンの前置き
    if (dash == std::string::npos) return;
    const std::string prefix = name.substr(0, dash + 1);
    for (fs::directory_iterator it(cur.parent_path(), ec), end; !ec && it != end; it.increment(ec))
    {
        std::error_code e2;
        if (!it->is_regular_file(e2) || it->path() == cur || it->path().extension() != ".unoscene") continue;
        const std::string n = ToU8(it->path().filename());
        if (n.rfind(prefix, 0) == 0) fs::remove(it->path(), e2);   // 同じシーンの古い版
    }
    TrimCacheDir(ToU8(cur.parent_path()), ".unoscene", kEditorCacheMaxFiles, kEditorCacheMaxBytes);
}

// ===================== .unoscene =====================
namespace
{
const char* const kAssetExts[] = {
    ".glb", ".gltf", ".fbx", ".obj", ".dae", ".png", ".jpg", ".jpeg", ".dds", ".tga", ".hdr", ".exr", ".bmp",
    ".wav", ".ogg", ".mp3", ".flac", ".lua", ".dxmat", ".dxmg", ".uvfx", ".dxseq", ".uianim", ".spranim",
    ".animfsm", ".terrainlayers", ".prefab", ".hf", ".smsh", ".vgeo", ".ttf", ".otf", ".hlsl"};

bool LooksLikeAssetPath(const std::string& s)
{
    if (s.size() < 4 || s.size() > 260) return false;
    const std::string n = Norm(s);
    for (const char* e : kAssetExts) if (EndsWith(n, e)) return true;
    return false;
}

// (パス, それが入っていた JSON のキー)。配列の中は親のキーを引き継ぐ（実行時の先読みと同じ規則）。
void CollectAssetStrings(const json& v, const std::string& key, std::set<std::pair<std::string, std::string>>& out, int depth = 0)
{
    if (depth > 200) return;
    if (v.is_string()) { const std::string& s = v.get_ref<const std::string&>(); if (LooksLikeAssetPath(s)) out.insert({s, key}); }
    else if (v.is_object()) { for (auto it = v.begin(); it != v.end(); ++it) CollectAssetStrings(it.value(), it.key(), out, depth + 1); }
    else if (v.is_array()) { for (const auto& e : v) CollectAssetStrings(e, key, out, depth + 1); }
}

void CollectFeatures(const json& root, std::set<std::string>& f)
{
    static const std::map<std::string, std::string> kComp = {
        {"animatorController", "skinning"}, {"animator", "skinning"}, {"footIK", "skinning"},
        {"waterBody", "water"}, {"terrain", "terrain"}, {"decal", "decals"}, {"particleEmitter", "particles"},
        {"trailRenderer", "trails"}, {"sprite2d", "sprite2d"}, {"uiCanvas", "ui"}, {"virtualGeometry", "virtualGeometry"},
        {"reflectionProbe", "reflectionProbe"}, {"cameraRenderTarget", "cameraRenderTarget"},
        {"pointLight", "light:point"}, {"spotLight", "light:spot"}, {"directionalLight", "light:directional"},
        {"sculpt", "sculpt"}, {"instanceGroup", "instancing"}, {"meshCollider", "physics:mesh"}, {"rigidBody", "physics"},
    };
    if (root.contains("entities") && root["entities"].is_array())
    {
        for (const auto& e : root["entities"])
        {
            if (!e.is_object()) continue;
            for (auto it = e.begin(); it != e.end(); ++it)
            {
                const auto c = kComp.find(it.key());
                if (c != kComp.end()) f.insert(c->second);
            }
            const auto mr = e.find("meshRenderer");
            if (mr != e.end() && mr->is_object())
            {
                auto am = mr->find("alphaModeOverride");
                if (am != mr->end() && am->is_number() && am->get<double>() > 0.0) f.insert("alpha");
                auto op = mr->find("opacity");
                if (op != mr->end() && op->is_number() && op->get<double>() < 0.999) f.insert("alpha");
                if (mr->contains("shader") || mr->contains("customShader")) f.insert("customShader");
                if (mr->contains("materialAssets")) f.insert("materialAssets");
            }
        }
    }
    if (root.is_object())
        for (auto it = root.begin(); it != root.end(); ++it)
            if (it.key() != "entities" && it.value().is_object()) f.insert("settings:" + it.key());
}
} // namespace

bool IsAssetPathString(const std::string& s) { return LooksLikeAssetPath(s); }
void CollectAssetPathStrings(const nlohmann::json& v, std::set<std::pair<std::string, std::string>>& out)
{
    CollectAssetStrings(v, std::string(), out);
}
std::string NormalizeAssetRef(const std::string& s)
{
    std::string p = Norm(s);
    if (p.rfind("assets/", 0) == 0) p.erase(0, 7);
    return p;
}

CookResult BuildUnoscene(const json& mergedRoot, bool hadParts, const std::string& assetsDir,
                         const std::string& dependencyHash, UnosInfo* info)
{
    CookResult r;
    if (!mergedRoot.is_object()) { r.errors.push_back("シーンのルートがオブジェクトではありません"); return r; }

    // entities が配列でないシーン（壊れた手書き）は、そのまま meta に残して読み側に従来の警告（entities 配列がありません）を出させる
    const bool entitiesIsArray = mergedRoot.contains("entities") && mergedRoot["entities"].is_array();

    // --- メタ（配列の entities 以外のルートのキー）---
    json meta = json::object();
    for (auto it = mergedRoot.begin(); it != mergedRoot.end(); ++it)
        if (!(it.key() == "entities" && entitiesIsArray)) meta[it.key()] = it.value();

    // --- エンティティ表 + コンポーネントのチャンク（SoA）---
    json table = json::array();
    std::map<std::string, std::pair<std::vector<uint64_t>, json>> chunks;   // 名前 → (エンティティ番号, 値の配列)
    size_t entityCount = 0;
    if (entitiesIsArray)
    {
        const json& ents = mergedRoot["entities"];
        entityCount = ents.size();
        table.get_ref<json::array_t&>().reserve(ents.size());
        uint64_t idx = 0;
        for (const auto& e : ents)
        {
            if (!e.is_object()) { table.push_back(e); ++idx; continue; }
            json row = json::object();
            for (auto it = e.begin(); it != e.end(); ++it)
            {
                if (it.value().is_object())
                {
                    auto& ch = chunks[it.key()];
                    ch.first.push_back(idx);
                    if (ch.second.is_null()) ch.second = json::array();
                    ch.second.push_back(it.value());
                }
                else row[it.key()] = it.value();
            }
            table.push_back(std::move(row));
            ++idx;
        }
    }
    json chunkArr = json::array();
    for (auto& [name, ch] : chunks)
    {
        json c = json::object();
        c["n"] = name;
        c["e"] = json::array();
        for (uint64_t i : ch.first) c["e"].push_back(i);
        c["v"] = std::move(ch.second);
        chunkArr.push_back(std::move(c));
    }
    meta["__hadParts"] = hadParts;
    meta["__entityCount"] = entityCount;
    meta["__hasEntities"] = entitiesIsArray;

    // --- アセット参照表（パスのハッシュ・サイズ・パス・入っていたキー）---
    std::set<std::pair<std::string, std::string>> assetStrs;
    CollectAssetStrings(mergedRoot, std::string(), assetStrs);
    json assets = json::array();
    std::vector<UnosInfo::AssetRef> assetRefs;
    for (const auto& [s, key] : assetStrs)
    {
        UnosInfo::AssetRef ar;
        ar.path = s;
        ar.key = key;
        ar.pathHash = Fnv64(Norm(s));
        if (!assetsDir.empty())
        {
            std::error_code ec;
            const auto sz = fs::file_size(FromU8(assetsDir) / FromU8(s), ec);
            if (!ec) ar.size = sz;
        }
        assets.push_back(json::array({ar.pathHash, ar.size, ar.path, ar.key}));
        assetRefs.push_back(std::move(ar));
    }

    // --- 使う機能 ---
    std::set<std::string> feat;
    CollectFeatures(mergedRoot, feat);
    json features = json::array();
    for (const std::string& s : feat) features.push_back(s);

    // --- 書く ---
    datadoc::detail::Writer w;
    try
    {
        w.Value(meta);
        w.Value(assets);
        w.Value(features);
        w.Value(table);
        w.Value(chunkArr);
    }
    catch (const std::exception& e)
    {
        r.errors.push_back(std::string("シーンを書けません: ") + e.what());   // 入れ子が深すぎる等（読み側の上限 128 と同じ）
        return r;
    }

    std::string out;
    out.reserve(w.body.size() + 256);
    out.append("UNOS", 4);
    const uint16_t ver = kUnosVersion, minr = kUnosMinReader;
    out.append(reinterpret_cast<const char*>(&ver), 2);
    out.append(reinterpret_cast<const char*>(&minr), 2);
    const uint32_t ser = kSerializerVersion, flags = hadParts ? 1u : 0u;
    out.append(reinterpret_cast<const char*>(&ser), 4);
    out.append(reinterpret_cast<const char*>(&flags), 4);
    unsigned char hashRaw[16] = {};
    for (int i = 0; i < 16 && static_cast<size_t>(i * 2 + 1) < dependencyHash.size(); ++i)
    {
        auto nib = [](char c) { return c >= 'a' ? c - 'a' + 10 : (c >= '0' && c <= '9' ? c - '0' : 0); };
        hashRaw[i] = static_cast<unsigned char>((nib(dependencyHash[i * 2]) << 4) | nib(dependencyHash[i * 2 + 1]));
    }
    out.append(reinterpret_cast<const char*>(hashRaw), 16);
    w.Var(out, w.strings.size());
    for (const std::string& s : w.strings) { w.Var(out, s.size()); out.append(s); }
    out.append(w.body);

    r.bytes = std::move(out);
    r.ok = true;
    if (info)
    {
        info->version = ver;
        info->serializerVersion = ser;
        info->dependencyHash = dependencyHash;
        info->hadParts = hadParts;
        info->features.assign(feat.begin(), feat.end());
        info->assets = std::move(assetRefs);
        info->entityCount = static_cast<uint32_t>(entityCount);
        info->chunkCount = static_cast<uint32_t>(chunkArr.size());
    }
    return r;
}

namespace
{
// ヘッダと文字列表を読む（DecodeUnoscene / ReadUnosceneInfo 共通）。成功したら rd は META の先頭を指す。
bool OpenUnos(const char* data, size_t n, datadoc::detail::Reader& rd, uint16_t& ver, uint32_t& ser, uint32_t& flags,
              std::string& hexOut, std::string& err, const std::string& expectDependencyHash)
{
    if (!IsUnoscene(data, n)) { err = "UNOS ではありません"; return false; }
    uint16_t minr;
    std::memcpy(&ver, data + 4, 2);
    std::memcpy(&minr, data + 6, 2);
    std::memcpy(&ser, data + 8, 4);
    std::memcpy(&flags, data + 12, 4);
    if (minr > kUnosVersion) { err = "クック済みシーンの版が新しすぎます。エンジンを更新してください"; return false; }
    if (ver < kUnosMinReader) { err = "クック済みシーンの形式が古すぎます。再クック（ゲームのビルド）してください"; return false; }
    if (ser != kSerializerVersion) { err = "クック済みシーンのシリアライザの版が合いません。再クック（ゲームのビルド）してください"; return false; }
    char hex[33];
    {
        static const char* d = "0123456789abcdef";
        for (int i = 0; i < 16; ++i)
        {
            const unsigned char c = static_cast<unsigned char>(data[16 + i]);
            hex[i * 2] = d[c >> 4]; hex[i * 2 + 1] = d[c & 15];
        }
        hex[32] = 0;
    }
    if (!expectDependencyHash.empty() && expectDependencyHash != hex) { err = "依存のハッシュが合いません"; return false; }
    hexOut = hex;

    rd.p = reinterpret_cast<const unsigned char*>(data) + 32;
    rd.end = reinterpret_cast<const unsigned char*>(data) + n;
    rd.SetBudgetFor(n);
    uint64_t sc;
    if (!rd.Var(sc) || sc > static_cast<uint64_t>(rd.end - rd.p)) { err = "クック済みシーンの文字列表が壊れています"; return false; }
    rd.strings.reserve(static_cast<size_t>(sc));
    for (uint64_t i = 0; i < sc; ++i)
    {
        uint64_t len;
        if (!rd.Var(len) || len > static_cast<uint64_t>(rd.end - rd.p)) { err = "クック済みシーンの文字列表が壊れています"; return false; }
        rd.strings.emplace_back(reinterpret_cast<const char*>(rd.p), static_cast<size_t>(len));
        rd.p += len;
    }
    return true;
}

void FillAssets(const json& assets, const json& features, UnosInfo& info)
{
    for (const auto& f : features) if (f.is_string()) info.features.push_back(f.get<std::string>());
    for (const auto& a : assets)
        if (a.is_array() && (a.size() == 3 || a.size() == 4) && a[0].is_number_unsigned() && a[1].is_number_unsigned() && a[2].is_string())
            info.assets.push_back({a[0].get<uint64_t>(), a[1].get<uint64_t>(), a[2].get<std::string>(),
                                   a.size() == 4 && a[3].is_string() ? a[3].get<std::string>() : std::string()});
}

bool DecodeUnosceneImpl(const char* data, size_t n, json& root, bool& hadParts, std::string& err,
                        UnosInfo* info, const std::string& expectDependencyHash)
{
    datadoc::detail::Reader rd{nullptr, nullptr, {}};
    uint16_t ver = 0;
    uint32_t ser = 0, flags = 0;
    std::string hex;
    if (!OpenUnos(data, n, rd, ver, ser, flags, hex, err, expectDependencyHash)) return false;
    json meta, assets, features, table, chunkArr;
    if (!rd.Value(meta, 0) || !rd.Value(assets, 0) || !rd.Value(features, 0) || !rd.Value(table, 0) || !rd.Value(chunkArr, 0)
        || !meta.is_object() || !table.is_array() || !chunkArr.is_array())
    {
        err = "クック済みシーンの本体が壊れています";
        return false;
    }

    hadParts = (flags & 1u) != 0;
    const bool hasEntities = meta.value("__hasEntities", true);
    meta.erase("__hadParts");
    meta.erase("__entityCount");
    meta.erase("__hasEntities");

    // エンティティを復元: 表の行 + 各チャンクの値
    std::vector<json> ents(table.size());
    for (size_t i = 0; i < table.size(); ++i) ents[i] = std::move(table[i]);
    for (auto& c : chunkArr)
    {
        if (!c.is_object() || !c.contains("n") || !c.contains("e") || !c.contains("v") || !c["n"].is_string())
        { err = "チャンクが壊れています"; return false; }
        const std::string& name = c["n"].get_ref<const std::string&>();
        json& idxs = c["e"];
        json& vals = c["v"];
        if (!idxs.is_array() || !vals.is_array() || idxs.size() != vals.size()) { err = "チャンクが壊れています"; return false; }
        for (size_t k = 0; k < idxs.size(); ++k)
        {
            if (!idxs[k].is_number_unsigned()) { err = "チャンクの参照が壊れています"; return false; }
            const uint64_t ei = idxs[k].get<uint64_t>();
            if (ei >= ents.size() || !ents[ei].is_object()) { err = "チャンクの参照が壊れています"; return false; }
            ents[ei][name] = std::move(vals[k]);
        }
    }
    root = std::move(meta);
    if (hasEntities)
    {
        json arr = json::array();
        auto& v = arr.get_ref<json::array_t&>();
        v.reserve(ents.size());
        for (auto& e : ents) v.push_back(std::move(e));
        root["entities"] = std::move(arr);
    }
    if (info)
    {
        info->version = ver;
        info->serializerVersion = ser;
        info->dependencyHash = hex;
        info->hadParts = hadParts;
        info->entityCount = static_cast<uint32_t>(table.size());
        info->chunkCount = static_cast<uint32_t>(chunkArr.size());
        FillAssets(assets, features, *info);
    }
    return true;
}
} // namespace

// 型の食い違い（nlohmann の type_error など）は例外ではなく「壊れている」として返す
// （エディタのキャッシュなら呼び出し側が「無かったこと」にして作り直す。配布ゲームなら読み込み失敗の案内になる）。
bool DecodeUnoscene(const char* data, size_t n, json& root, bool& hadParts, std::string& err,
                    UnosInfo* info, const std::string& expectDependencyHash)
{
    try { return DecodeUnosceneImpl(data, n, root, hadParts, err, info, expectDependencyHash); }
    catch (const std::exception& e)
    {
        err = std::string("クック済みシーンが壊れています（値の型が合いません）: ") + e.what();
        return false;
    }
}

bool ReadUnosceneInfo(const char* data, size_t n, UnosInfo& info, std::string& err)
{
    try
    {
        datadoc::detail::Reader rd{nullptr, nullptr, {}};
        uint16_t ver = 0;
        uint32_t ser = 0, flags = 0;
        std::string hex;
        if (!OpenUnos(data, n, rd, ver, ser, flags, hex, err, std::string())) return false;
        json meta, assets, features;
        if (!rd.Value(meta, 0) || !rd.Value(assets, 0) || !rd.Value(features, 0) || !meta.is_object())
        {
            err = "クック済みシーンの本体が壊れています";
            return false;
        }
        info = UnosInfo{};
        info.version = ver;
        info.serializerVersion = ser;
        info.dependencyHash = hex;
        info.hadParts = (flags & 1u) != 0;
        info.entityCount = meta.value("__entityCount", 0u);
        FillAssets(assets, features, info);
        return true;
    }
    catch (const std::exception& e)
    {
        err = std::string("クック済みシーンが壊れています: ") + e.what();
        return false;
    }
}

CookResult CookScene(const std::string& sourcePath, const std::string& assetsDir)
{
    CookResult r;
    std::string text;
    if (!ReadFileAll(sourcePath, text)) { r.errors.push_back("シーンを開けません: " + sourcePath); return r; }
    if (IsUnoscene(text)) { r.bytes = std::move(text); r.ok = true; return r; }   // 既にクック済み
    json root = json::parse(text, nullptr, /*allow_exceptions=*/false);
    if (root.is_discarded() || !root.is_object()) { r.errors.push_back("シーンを JSON として読めません: " + sourcePath); return r; }
    if (!root.contains("entities") && !root.contains("parts"))
    {
        r.notScene = true;
        r.errors.push_back("scenes/ の下の JSON ですが、シーンではありません（entities も parts もありません）。"
                           "ゲーム側ツールの JSON なら除外リストへ、シーンなら中身を確認してください");
        return r;
    }
    bool hadParts = false;
    if (root.contains("parts"))
    {
        hadParts = true;
        std::string err;
        if (!scenepart::MergePartsFromDisk(root, sourcePath, err)) { r.errors.push_back(err); return r; }
    }
    const std::string dep = ComputeSceneDependencyHash(sourcePath, text, assetsDir);
    return BuildUnoscene(root, hadParts, assetsDir, dep);
}

} // namespace dx12e::cook

// ===================== プロジェクトのフォルダをまるごとクック =====================
namespace dx12e::cook
{

std::string ProjectCookReport::Summary() const
{
    static const AssetClass kAll[] = {AssetClass::PassThrough, AssetClass::CookScene, AssetClass::CookDataDoc, AssetClass::CookMesh,
                                      AssetClass::RejectUnregisteredJson, AssetClass::AbsorbedIntoScene, AssetClass::Excluded};
    std::ostringstream o;
    o << "cook summary (" << static_cast<long long>(ms) << " ms)\n";
    for (AssetClass c : kAll)
    {
        const int i = static_cast<int>(c);
        o << "  " << AssetClassName(c) << ": " << counts[i] << " files, src " << srcBytes[i] << " B -> out " << outBytes[i] << " B\n";
    }
    o << "  meshes not cooked (no cooker): " << meshesSkipped << "\n";
    o << "  mesh cache: " << meshCacheHits << " hit / " << meshCacheMisses << " miss, mesh cook " << static_cast<long long>(meshCookMs) << " ms\n";
    o << "  fallback to source model (runtime Assimp): " << fallbackModels.size() << "\n";
    for (const Fallback& f : fallbackModels) o << "    FALLBACK " << f.rel << ": " << f.reason << "\n";
    o << "  failures: " << failures.size() << "\n";
    for (const std::string& f : failures) o << "    FAIL " << f << "\n";
    for (const std::string& w : warnings) o << "    warn " << w << "\n";
    o << "  JSON left = " << jsonLeft << "\n";
    return o.str();
}

// モデル 1 本を .unomesh へ（差分キャッシュつき）。opt.meshCooker は必須。キャッシュの鍵 = クッカーの版 + モデルのバイト列 + 隣の import.json。
MeshCookOutcome CookMeshWithCache(const std::string& absPath, const std::string& rel, const ProjectCookOptions& opt)
{
    MeshCookOutcome out;
    const fs::path p = FromU8(absPath);
    std::string cachePath;
    if (!opt.meshCacheDir.empty())
    {
        // 変わらなければ前回の .unomesh をそのまま使う
        Hasher128 h;
        HashField(h, "UNOM");
        HashField(h, opt.meshCookerVersion);
        std::string srcBytes, imp;
        ReadFileAll(p, srcBytes);
        HashField(h, srcBytes);
        fs::path impPath = p;
        impPath += ".import.json";
        ReadFileAll(impPath, imp);
        HashField(h, imp);
        cachePath = opt.meshCacheDir + "/" + CachePrefix(rel) + h.Hex() + ".unomesh";
        std::string cached;
        if (ReadFileAll(FromU8(cachePath), cached) && cached.size() >= 8 && std::memcmp(cached.data(), "UNOM", 4) == 0)
        {
            out.result.bytes = std::move(cached);
            out.result.ok = true;
            out.cacheHit = true;
            TouchCacheFile(cachePath);
            return out;
        }
    }
    out.result = opt.meshCooker(absPath);
    if (out.result.ok && !cachePath.empty())
    {
        if (WriteFileAtomic(cachePath, out.result.bytes))
        {
            // 同じモデルの古い版のキャッシュを消す
            const fs::path cp = FromU8(cachePath);
            const std::string fname = ToU8(cp.filename());
            const std::string prefix = fname.substr(0, fname.rfind('-') + 1);
            std::error_code e3;
            for (fs::directory_iterator it(cp.parent_path(), e3), end; !e3 && it != end; it.increment(e3))
            {
                std::error_code e4;
                if (it->path() == cp || it->path().extension() != ".unomesh") continue;
                if (ToU8(it->path().filename()).rfind(prefix, 0) == 0) fs::remove(it->path(), e4);
            }
        }
        else out.cacheWriteWarning = "モデルのキャッシュを書けませんでした（続行します）";
    }
    return out;
}

ProjectCookReport CookProjectFolder(const std::string& assetsDir, const std::string& outDir, const ProjectCookOptions& opt)
{
    ProjectCookReport rep;
    const auto t0 = std::chrono::steady_clock::now();
    std::error_code ec;
    const fs::path root(assetsDir);
    if (!fs::is_directory(root, ec)) { rep.failures.push_back("フォルダがありません: " + assetsDir); return rep; }
    fs::create_directories(outDir, ec);

    // 出力の相対パスは UTF-8（generic_u8string）で扱い、書くときに path へ戻す（日本語名を壊さない）。書けたことは close 後に確かめる
    auto writeOut = [&](const std::string& rel, const std::string& bytes) {
        return WriteFileAtomic(ToU8(fs::path(outDir)) + "/" + rel, bytes);
    };
    ClassifyOptions copt = opt.classify;
    if (copt.assetsDir.empty()) copt.assetsDir = ToU8(root);

    std::vector<fs::path> files;
    for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec))
    {
        const fs::path& p = it->path();
        // ドット始まりのフォルダ（.modelcache / .texcache / .thumbcache …）はキャッシュ。出荷しない
        if (it->is_directory(ec))
        {
            if (!p.filename().string().empty() && p.filename().string()[0] == '.') it.disable_recursion_pending();
            continue;
        }
        if (it->is_regular_file(ec)) files.push_back(p);
    }
    std::sort(files.begin(), files.end());

    for (const fs::path& p : files)
    {
        const std::string rel = ToU8(fs::relative(p, root, ec));
        const AssetClass cls = ClassifyAssetForShipping(rel, copt);
        const int ci = static_cast<int>(cls);
        const uint64_t sz = fs::file_size(p, ec);
        ++rep.counts[ci];
        rep.srcBytes[ci] += sz;
        CookResult r;
        switch (cls)
        {
        case AssetClass::CookScene:
            r = CookScene(p.string(), assetsDir);
            if (r.notScene)
            {
                // scenes/ の下だがシーンではない JSON → 登録されていない JSON として拒否（理由つき）
                --rep.counts[ci]; rep.srcBytes[ci] -= sz;
                const int rj = static_cast<int>(AssetClass::RejectUnregisteredJson);
                ++rep.counts[rj]; rep.srcBytes[rj] += sz;
                rep.failures.push_back(rel + ": " + r.errors[0]);
                continue;
            }
            break;
        case AssetClass::CookDataDoc: r = CookDataDoc(p.string()); break;
        case AssetClass::CookMesh:
        {
            if (!opt.meshCooker) { ++rep.meshesSkipped; continue; }
            const auto tm0 = std::chrono::steady_clock::now();
            MeshCookOutcome mo = CookMeshWithCache(p.string(), rel, opt);
            r = std::move(mo.result);
            if (mo.cacheHit) ++rep.meshCacheHits; else ++rep.meshCacheMisses;
            if (!mo.cacheWriteWarning.empty()) rep.warnings.push_back(rel + ": " + mo.cacheWriteWarning);
            rep.meshCookMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tm0).count();
            if (!r.ok)
            {
                // 元のモデルが不正などでクックできない: 失敗にはせず元のファイルをそのまま出荷する（実行時は従来どおり Assimp が読む）
                std::string reason;
                for (const std::string& e : r.errors) reason += (reason.empty() ? "" : " / ") + e;
                if (reason.empty()) reason = "クックに失敗しました";
                std::string b;
                if (ReadFileAll(p, b) && writeOut(rel, b))
                {
                    rep.outBytes[ci] += b.size();
                    rep.fallbackModels.push_back({rel, reason});
                }
                else rep.failures.push_back(rel + ": クックに失敗し、元のモデルも出力へ書けません: " + reason);
                continue;
            }
            break;
        }
        case AssetClass::RejectUnregisteredJson:
            rep.failures.push_back(rel + ": 登録されていない JSON です（ゲーム側ツールの JSON なら除外リストへ）");
            continue;
        case AssetClass::PassThrough:
            if (opt.copyPassThrough)
            {
                std::string b;
                if (ReadFileAll(p, b)) { if (writeOut(rel, b)) rep.outBytes[ci] += b.size(); else rep.failures.push_back(rel + ": 書けません"); }
                else rep.failures.push_back(rel + ": 読めません");
            }
            continue;
        case AssetClass::AbsorbedIntoScene:
        case AssetClass::Excluded:
            continue;
        }
        if (!r.ok)
        {
            for (const std::string& e : r.errors) rep.failures.push_back(rel + ": " + e);
            if (r.errors.empty()) rep.failures.push_back(rel + ": クックに失敗しました");
            continue;
        }
        for (const std::string& w : r.warnings) rep.warnings.push_back(rel + ": " + w);
        // 出力名は論理パスのまま（scenes/x.json は中身だけ UNOS になる）
        if (!writeOut(rel, r.bytes)) { rep.failures.push_back(rel + ": 書けません"); continue; }
        rep.outBytes[ci] += r.bytes.size();
        // JSON が残っていないことの確認（クックしたものは必ず UNOS / UNOB / UNOM の magic で始まる）
        const bool magic = datadoc::IsUnob(r.bytes) || IsUnoscene(r.bytes) || (r.bytes.size() >= 8 && std::memcmp(r.bytes.data(), "UNOM", 4) == 0);
        if (!magic) ++rep.jsonLeft;
    }
    if (rep.meshesSkipped > 0 && !opt.allowSkipMeshes)
        rep.failures.push_back(std::to_string(rep.meshesSkipped) + " 個のモデルをクックしていません（meshCooker が未指定。"
                               "GPU の無い用途で承知のうえ飛ばすなら allowSkipMeshes）。出荷物にはモデルが入りません");
    if (!opt.meshCacheDir.empty())
        TrimCacheDir(opt.meshCacheDir, ".unomesh", opt.meshCacheMaxFiles, opt.meshCacheMaxBytes);
    rep.ms =std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return rep;
}

} // namespace dx12e::cook
