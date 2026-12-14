#include "scene/Cook.h"

#include <algorithm>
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
} // namespace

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

    const datadoc::Kind k = datadoc::KindForPath(p);
    if (k == datadoc::Kind::SceneCell) return AssetClass::AbsorbedIntoScene;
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
        ojson lines = ojson::array();
        size_t pos = 0, lineNo = 0;
        while (pos < bytes.size())
        {
            size_t e = bytes.find('\n', pos);
            if (e == std::string::npos) e = bytes.size();
            std::string_view line(bytes.data() + pos, e - pos);
            pos = e + 1;
            ++lineNo;
            size_t i = 0;
            auto ws = [&] { while (i < line.size() && (line[i] == ' ' || line[i] == '\t' || line[i] == '\r')) ++i; };
            ws();
            if (i == line.size()) continue;
            ojson arr = ojson::array();
            bool ok = i < line.size() && line[i] == '[';
            if (ok) ++i;
            while (ok)
            {
                ws();
                float x = 0.0f;
                const auto res = std::from_chars(line.data() + i, line.data() + line.size(), x);
                if (res.ec != std::errc{} || res.ptr == line.data() + i || !std::isfinite(x)) { ok = false; break; }
                arr.push_back(static_cast<double>(x));
                i = static_cast<size_t>(res.ptr - line.data());
                ws();
                if (i < line.size() && line[i] == ',') { ++i; continue; }
                if (i < line.size() && line[i] == ']') { ++i; ws(); ok = (i == line.size()); break; }
                ok = false;
            }
            if (!ok || (arr.size() != 3 && arr.size() != 6 && arr.size() != 9))
            {
                r.errors.push_back(relPath + ": " + std::to_string(lineNo) + " 行目を読めません");
                return r;
            }
            lines.push_back(std::move(arr));
        }
        r.bytes = datadoc::EncodeUnobT<ojson>(lines, kind);
        r.ok = true;
        return r;
    }

    // コメント・末尾カンマは .animfsm だけの約束だが、コメントを許す読み方は JSON として正しいものを変えない
    ojson doc = datadoc::ParseT<ojson>(bytes.begin(), bytes.end(), /*allow_exceptions=*/false, /*ignore_comments=*/true);
    if (doc.is_discarded())
    {
        r.errors.push_back(relPath + ": JSON として読めません");
        return r;
    }
    r.bytes = datadoc::EncodeUnobT<ojson>(doc, kind);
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
std::string ComputeSceneDependencyHash(const std::string& scenePath, const std::string& sceneText, const std::string& assetsDir)
{
    Hasher128 h;
    h.UpdateStr("UNOS");
    const uint32_t vs[2] = {kUnosVersion, kSerializerVersion};
    h.Update(vs, sizeof(vs));
    {
        // 既定値の表（埋め込み）。表が変わるとクックの結果（v2 補完後の値）が変わる
        static const std::string defaultsHash = Hash128Hex(scenefmt::DefaultsV2().dump());
        h.UpdateStr(defaultsHash);
    }
    h.UpdateStr(sceneText);

    auto hashDir = [&](const fs::path& dir, const char* ext) {
        std::error_code ec;
        if (!fs::is_directory(dir, ec)) return;
        std::vector<fs::path> files;
        for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
            if (it->is_regular_file(ec) && it->path().extension() == ext) files.push_back(it->path());
        std::sort(files.begin(), files.end());
        for (const fs::path& f : files)
        {
            h.UpdateStr(f.filename().string());
            std::string b;
            if (ReadFileAll(f, b)) h.UpdateStr(b);
        }
    };
    hashDir(scenepart::PartsDirFor(scenePath), ".json");          // 分割保存のセル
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
        h.UpdateStr(pf);
        std::string b;
        if (!assetsDir.empty() && ReadFileAll(fs::path(assetsDir) / pf, b)) h.UpdateStr(b);
    }
    return h.Hex();
}

std::string EditorCachePath(const std::string& assetsDir, const std::string& dependencyHash)
{
    fs::path a(assetsDir);
    if (!a.has_filename()) a = a.parent_path();   // 末尾の区切りを落とす
    return (a.parent_path() / ".dx12" / "cache" / "scenes" / (dependencyHash + ".unoscene")).string();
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

void CollectAssetStrings(const json& v, std::set<std::string>& out)
{
    if (v.is_string()) { const std::string& s = v.get_ref<const std::string&>(); if (LooksLikeAssetPath(s)) out.insert(s); }
    else if (v.is_object()) { for (auto it = v.begin(); it != v.end(); ++it) CollectAssetStrings(it.value(), out); }
    else if (v.is_array()) { for (const auto& e : v) CollectAssetStrings(e, out); }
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

CookResult BuildUnoscene(const json& mergedRoot, bool hadParts, const std::string& assetsDir,
                         const std::string& dependencyHash, UnosInfo* info)
{
    CookResult r;
    if (!mergedRoot.is_object()) { r.errors.push_back("シーンのルートがオブジェクトではありません"); return r; }

    // --- メタ（entities 以外のルートのキー）---
    json meta = json::object();
    for (auto it = mergedRoot.begin(); it != mergedRoot.end(); ++it)
        if (it.key() != "entities") meta[it.key()] = it.value();

    // --- エンティティ表 + コンポーネントのチャンク（SoA）---
    json table = json::array();
    std::map<std::string, std::pair<std::vector<uint64_t>, json>> chunks;   // 名前 → (エンティティ番号, 値の配列)
    size_t entityCount = 0;
    if (mergedRoot.contains("entities") && mergedRoot["entities"].is_array())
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
    meta["__hasEntities"] = mergedRoot.contains("entities");

    // --- アセット参照表 ---
    std::set<std::string> assetStrs;
    CollectAssetStrings(mergedRoot, assetStrs);
    json assets = json::array();
    std::vector<UnosInfo::AssetRef> assetRefs;
    for (const std::string& s : assetStrs)
    {
        UnosInfo::AssetRef ar;
        ar.path = s;
        ar.pathHash = Fnv64(Norm(s));
        if (!assetsDir.empty())
        {
            std::error_code ec;
            const auto sz = fs::file_size(fs::path(assetsDir) / s, ec);
            if (!ec) ar.size = sz;
        }
        assets.push_back(json::array({ar.pathHash, ar.size, ar.path}));
        assetRefs.push_back(std::move(ar));
    }

    // --- 使う機能 ---
    std::set<std::string> feat;
    CollectFeatures(mergedRoot, feat);
    json features = json::array();
    for (const std::string& s : feat) features.push_back(s);

    // --- 書く ---
    datadoc::detail::Writer w;
    w.Value(meta);
    w.Value(assets);
    w.Value(features);
    w.Value(table);
    w.Value(chunkArr);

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

bool DecodeUnoscene(const char* data, size_t n, json& root, bool& hadParts, std::string& err,
                    UnosInfo* info, const std::string& expectDependencyHash)
{
    if (!IsUnoscene(data, n)) { err = "UNOS ではありません"; return false; }
    uint16_t ver, minr;
    uint32_t ser, flags;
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

    datadoc::detail::Reader rd{reinterpret_cast<const unsigned char*>(data) + 32, reinterpret_cast<const unsigned char*>(data) + n, {}};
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
        if (!c.is_object() || !c.contains("n") || !c.contains("e") || !c.contains("v")) { err = "チャンクが壊れています"; return false; }
        const std::string name = c["n"].get<std::string>();
        json& idxs = c["e"];
        json& vals = c["v"];
        if (!idxs.is_array() || !vals.is_array() || idxs.size() != vals.size()) { err = "チャンクが壊れています"; return false; }
        for (size_t k = 0; k < idxs.size(); ++k)
        {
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
        for (const auto& f : features) if (f.is_string()) info->features.push_back(f.get<std::string>());
        for (const auto& a : assets)
            if (a.is_array() && a.size() == 3)
                info->assets.push_back({a[0].get<uint64_t>(), a[1].get<uint64_t>(), a[2].get<std::string>()});
    }
    return true;
}

CookResult CookScene(const std::string& sourcePath, const std::string& assetsDir)
{
    CookResult r;
    std::string text;
    if (!ReadFileAll(sourcePath, text)) { r.errors.push_back("シーンを開けません: " + sourcePath); return r; }
    if (IsUnoscene(text)) { r.bytes = std::move(text); r.ok = true; return r; }   // 既にクック済み
    json root = json::parse(text, nullptr, /*allow_exceptions=*/false);
    if (root.is_discarded() || !root.is_object()) { r.errors.push_back("シーンを JSON として読めません: " + sourcePath); return r; }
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
    o << "  failures: " << failures.size() << "\n";
    for (const std::string& f : failures) o << "    FAIL " << f << "\n";
    for (const std::string& w : warnings) o << "    warn " << w << "\n";
    o << "  JSON left = " << jsonLeft << "\n";
    return o.str();
}

ProjectCookReport CookProjectFolder(const std::string& assetsDir, const std::string& outDir, const ProjectCookOptions& opt)
{
    ProjectCookReport rep;
    const auto t0 = std::chrono::steady_clock::now();
    std::error_code ec;
    const fs::path root(assetsDir);
    if (!fs::is_directory(root, ec)) { rep.failures.push_back("フォルダがありません: " + assetsDir); return rep; }
    fs::create_directories(outDir, ec);

    auto writeOut = [&](const std::string& rel, const std::string& bytes) {
        const fs::path o = fs::path(outDir) / rel;
        std::error_code e2;
        fs::create_directories(o.parent_path(), e2);
        std::ofstream f(o, std::ios::binary | std::ios::trunc);
        f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        return f.good();
    };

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
        std::string rel = fs::relative(p, root, ec).generic_string();
        const AssetClass cls = ClassifyAssetForShipping(rel, opt.classify);
        const int ci = static_cast<int>(cls);
        const uint64_t sz = fs::file_size(p, ec);
        ++rep.counts[ci];
        rep.srcBytes[ci] += sz;
        CookResult r;
        switch (cls)
        {
        case AssetClass::CookScene: r = CookScene(p.string(), assetsDir); break;
        case AssetClass::CookDataDoc: r = CookDataDoc(p.string()); break;
        case AssetClass::CookMesh:
            if (opt.meshCooker) r = opt.meshCooker(p.string());
            else { ++rep.meshesSkipped; continue; }
            break;
        case AssetClass::RejectUnregisteredJson:
            rep.failures.push_back(rel + ": 登録されていない JSON です（ゲーム側ツールの JSON なら除外リストへ）");
            continue;
        case AssetClass::PassThrough:
            if (opt.copyPassThrough)
            {
                std::string b;
                if (ReadFileAll(p, b)) { writeOut(rel, b); rep.outBytes[ci] += b.size(); }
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
    rep.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return rep;
}

} // namespace dx12e::cook
