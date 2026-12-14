#include "core/vfs/PakInspect.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <unordered_map>

#include <nlohmann/json.hpp>

#include "core/vfs/GameSecret.h"
#include "core/vfs/PakArchive.h"
#include "core/vfs/PakFormat.h"

namespace dx12e::vfs
{
namespace fs = std::filesystem;

const char* ContentKindName(ContentKind k)
{
    static const char* const n[kContentKindCount] = {"scene", "mesh", "texture", "datadoc", "audio", "shader", "jsonText", "other"};
    return n[static_cast<size_t>(k)];
}

namespace
{
bool Starts(const uint8_t* d, size_t n, const char* magic, size_t m) { return n >= m && std::memcmp(d, magic, m) == 0; }
}

ContentKind SniffContent(const uint8_t* d, size_t n)
{
    if (!d || n == 0) return ContentKind::Other;
    if (Starts(d, n, kSceneMagic, 4)) return ContentKind::Scene;
    if (Starts(d, n, kDataDocMagic, 4)) return ContentKind::DataDoc;
    if (n >= 8 && Starts(d, n, kMeshMagic, 4)) return ContentKind::Mesh;   // .unomesh（cook::IsUnomesh と同じ判定）
    // テクスチャ
    if (Starts(d, n, "DDS ", 4)) return ContentKind::Texture;
    if (n >= 8 && d[0] == 0x89 && d[1] == 'P' && d[2] == 'N' && d[3] == 'G') return ContentKind::Texture;
    if (n >= 3 && d[0] == 0xFF && d[1] == 0xD8 && d[2] == 0xFF) return ContentKind::Texture;
    if (n >= 12 && d[0] == 0xAB && d[1] == 'K' && d[2] == 'T' && d[3] == 'X') return ContentKind::Texture;
    if (n >= 2 && d[0] == 'B' && d[1] == 'M') return ContentKind::Texture;
    // シェーダー
    if (Starts(d, n, "DXBC", 4)) return ContentKind::Shader;
    // オーディオ
    if (n >= 12 && Starts(d, n, "RIFF", 4) && std::memcmp(d + 8, "WAVE", 4) == 0) return ContentKind::Audio;
    if (Starts(d, n, "OggS", 4) || Starts(d, n, "fLaC", 4) || Starts(d, n, "ID3", 3)) return ContentKind::Audio;
    if (n >= 2 && d[0] == 0xFF && (d[1] & 0xE0) == 0xE0) return ContentKind::Audio;   // MP3 のフレーム同期
    // メッシュ
    if (Starts(d, n, "glTF", 4)) return ContentKind::Mesh;
    if (Starts(d, n, "Kaydara FBX Binary", 18)) return ContentKind::Mesh;
    // JSON の文字列
    {
        size_t i = 0;
        if (n >= 3 && d[0] == 0xEF && d[1] == 0xBB && d[2] == 0xBF) i = 3;
        while (i < n && (d[i] == ' ' || d[i] == '\t' || d[i] == '\r' || d[i] == '\n')) ++i;
        if (i < n && (d[i] == '{' || d[i] == '['))
            if (nlohmann::json::accept(d + i, d + n)) return ContentKind::JsonText;
    }
    return ContentKind::Other;
}

// ---------------------------------------------------------------- pak

namespace
{
std::string FindExeBeside(const std::string& pakPath)
{
    std::error_code ec;
    const fs::path dir = fs::path(pakPath).parent_path();
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        if (it->is_regular_file(ec) && it->path().extension() == ".exe") return it->path().string();
    return {};
}
}

PakInspectReport InspectPak(const std::string& pakPath, const std::string& exePathIn, const InspectOptions& opt)
{
    PakInspectReport r;
    r.pakPath = pakPath;
    std::error_code ec;
    if (!fs::is_regular_file(pakPath, ec)) { r.error = "pak が見つかりません: " + pakPath; return r; }
    const std::string exePath = exePathIn.empty() ? FindExeBeside(pakPath) : exePathIn;
    if (exePath.empty()) { r.error = "ゲームの exe が見つかりません（ゲームごとの秘密が要ります）。exe を指定してください"; return r; }
    GameSecret secret{};
    bool patched = false;
    if (!ReadGameSecretFromExe(exePath, secret, patched) || !patched)
    {
        r.error = "exe にゲームごとの秘密が書かれていません: " + exePath;
        return r;
    }
    PakArchive pak;
    if (!pak.Mount(pakPath, secret)) { r.error = pak.Error(); return r; }
    r.mounted = true;
    const PakStats& s = pak.Stats();
    r.fileLength = s.fileLength;
    r.entryCount = s.entryCount;
    r.blobCount = s.blobCount;
    r.emptyCount = s.emptyCount;
    r.compressedCount = s.compressedCount;
    r.totalOriginal = s.totalOriginal;
    r.uniqueStored = s.uniqueStored;
    r.dedupSavedBytes = s.dedupSaved;
    const uint64_t denom = s.uniqueStored + s.dedupSaved;
    r.dedupRatio = denom ? static_cast<double>(s.dedupSaved) / static_cast<double>(denom) : 0.0;

    // 重複除去後の平文の合計（blob = dataOffset 単位。空のエントリは blob なし）
    std::unordered_map<uint64_t, bool> seen;
    for (const PakEntry& e : pak.Entries())
        if (!(e.flags & kEntryEmpty) && seen.emplace(e.dataOffset, true).second) r.uniqueOriginal += e.originalSize;
    r.compressionRatio = r.uniqueOriginal ? static_cast<double>(r.uniqueStored) / static_cast<double>(r.uniqueOriginal) : 1.0;

    if (opt.sniff)
    {
        r.sniffed = true;
        std::unordered_map<uint64_t, ContentKind> kindOfBlob;   // dataOffset → 種類（blob ごとに 1 回だけ復号）
        std::vector<uint8_t> buf;
        for (const PakEntry& e : pak.Entries())
        {
            ContentKind k = ContentKind::Other;
            const bool empty = (e.flags & kEntryEmpty) != 0;
            bool firstOfBlob = false;
            if (!empty)
            {
                auto it = kindOfBlob.find(e.dataOffset);
                if (it == kindOfBlob.end())
                {
                    if (pak.ReadEntry(e, buf)) k = SniffContent(buf.data(), buf.size());
                    kindOfBlob.emplace(e.dataOffset, k);
                    firstOfBlob = true;
                }
                else k = it->second;
            }
            KindTotals& t = r.kinds[static_cast<size_t>(k)];
            ++t.entries;
            t.originalBytes += e.originalSize;
            if (firstOfBlob) { ++t.uniqueBlobs; t.storedBytes += e.storedSize; }
            if (k == ContentKind::JsonText) ++r.jsonTextEntries;
        }
    }
    if (opt.verify)
    {
        r.verified = true;
        r.integrityOk = pak.VerifyAll(r.integrityError);
    }
    return r;
}

// ---------------------------------------------------------------- 出力フォルダ

const std::set<std::string>& DefaultAllowedDlls()
{
    static const std::set<std::string> k = {
        "d3d12ma.dll", "directxtex.dll", "brotlicommon.dll", "brotlidec.dll", "bz2.dll", "concrt140.dll", "dxil.dll", "fmt.dll", "freetype.dll",
        "libpng16.dll", "lua.dll", "meshoptimizer.dll", "msvcp140.dll", "msvcp140_1.dll", "msvcp140_2.dll", "msvcp140_atomic_wait.dll",
        "msvcp140_codecvt_ids.dll", "spdlog.dll", "vccorlib140.dll", "vcomp140.dll", "vcruntime140.dll", "vcruntime140_1.dll",
        "vcruntime140_threads.dll", "zlib1.dll", "nvngx_dlss.dll"};
    return k;
}

namespace
{
std::string Lower(std::string s) { for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c))); return s; }
std::string Leaf(const std::string& rel) { const size_t p = rel.find_last_of('/'); return p == std::string::npos ? rel : rel.substr(p + 1); }
std::string Ext(const std::string& leaf) { const size_t p = leaf.find_last_of('.'); return p == std::string::npos ? std::string() : Lower(leaf.substr(p)); }
}

OutputClassifyResult ClassifyOutputFiles(const std::vector<OutputFile>& files, const OutputClassifyOptions& opt)
{
    OutputClassifyResult r;
    const std::set<std::string>& allow = opt.allowedDlls.empty() ? DefaultAllowedDlls() : opt.allowedDlls;
    auto add = [&](const char* sev, const char* code, const std::string& path, const std::string& msg) { r.issues.push_back({sev, code, path, msg}); };
    int exeCount = 0;
    bool dlss = false;
    for (const OutputFile& f : files)
    {
        std::string rel = f.rel;
        std::replace(rel.begin(), rel.end(), '\\', '/');
        const std::string low = Lower(rel);
        const std::string leaf = Leaf(low);
        const std::string ext = Ext(leaf);
        const bool top = low.find('/') == std::string::npos;
        if (leaf == "settings.json" || leaf == "input_bindings.json")
        {
            add("error", "dev_settings", rel, "開発機の設定ファイルが入っています（設定は pak の既定値とユーザー領域の .bin だけ）");
        }
        else if (leaf == kLegacyPakFileName)
        {
            add("error", "legacy_pak", rel, "旧形式の game.pak が残っています（game.unopak だけが正）");
        }
        else if (ext == ".bat" || ext == ".cmd" || ext == ".ps1" || ext == ".sh")
        {
            add("error", "legacy_script", rel, "起動用のスクリプトが入っています（exe を直接起動する）");
        }
        else if (low.rfind("d3d12/", 0) == 0)
        {
            if (leaf == "d3d12core.dll") r.hasD3D12Core = true;
            else if (leaf == "d3d12sdklayers.dll") add("error", "debug_layer", rel, "デバッグレイヤーは配らない");
            else add("error", "unknown_file", rel, "D3D12/ に想定外のファイルがあります");
        }
        else if (low.rfind("licenses/", 0) == 0)
        {
            r.hasLicenses = true;
        }
        else if (top && ext == ".exe")
        {
            ++exeCount;
            r.exeName = rel;
        }
        else if (top && leaf == kPakFileName)
        {
            r.hasPak = true;
        }
        else if (top && ext == ".dll")
        {
            ++r.dllCount;
            if (leaf == "nvngx_dlss.dll") dlss = true;
            if (!allow.count(leaf)) add("error", "extra_dll", rel, "許可リストにない DLL です（余計な DLL は配らない）");
        }
        else
        {
            add("error", "unknown_file", rel, "想定外のファイルです");
        }
    }
    r.hasExe = exeCount == 1;
    if (exeCount == 0) add("error", "missing_exe", "", "exe がありません");
    if (exeCount > 1) add("error", "multiple_exe", "", "exe が複数あります");
    if (!r.hasPak) add("error", "missing_pak", kPakFileName, "game.unopak がありません");
    if (!r.hasD3D12Core) add("error", "missing_d3d12core", "D3D12/D3D12Core.dll", "D3D12 Agility のランタイムがありません");
    if (!r.hasLicenses) add(dlss ? "error" : "warning", "missing_licenses", "licenses/", dlss ? "DLSS を配るのにライセンス文がありません" : "licenses/ がありません");
    return r;
}

OutputVerifyReport VerifyOutputDir(const std::string& dir, bool verifyBlobs)
{
    OutputVerifyReport rep;
    rep.dir = dir;
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return rep;
    rep.dirExists = true;
    std::vector<OutputFile> all;
    for (fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec))
    {
        if (!it->is_regular_file(ec)) continue;
        OutputFile f;
        f.rel = it->path().lexically_relative(dir).generic_string();
        f.size = static_cast<uint64_t>(it->file_size(ec));
        rep.totalBytes += f.size;
        all.push_back(std::move(f));
    }
    std::sort(all.begin(), all.end(), [](const OutputFile& a, const OutputFile& b) { return a.rel < b.rel; });
    rep.classified = ClassifyOutputFiles(all);
    rep.filesTruncated = all.size() > 500;
    rep.files.assign(all.begin(), all.begin() + static_cast<std::ptrdiff_t>(std::min<size_t>(all.size(), 500)));

    if (rep.classified.hasExe)
    {
        GameSecret secret{};
        bool patched = false;
        const fs::path exe = fs::path(dir) / rep.classified.exeName;
        rep.secretPatched = ReadGameSecretFromExe(exe, secret, patched) && patched;
        if (!rep.secretPatched)
        {
            rep.pakError = "exe にゲームごとの秘密が書かれていません";
        }
        else if (rep.classified.hasPak)
        {
            PakArchive pak;
            const std::string pakPath = (fs::path(dir) / kPakFileName).string();
            if (!pak.Mount(pakPath, secret)) rep.pakError = "exe の秘密で pak を開けません（別のゲームの exe か、pak が壊れています）: " + pak.Error();
            else
            {
                rep.secretMatchesPak = true;
                if (verifyBlobs) rep.pakVerified = pak.VerifyAll(rep.pakError);
                else rep.pakVerified = true;
            }
        }
    }
    return rep;
}

nlohmann::json ToJson(const PakInspectReport& r)
{
    using json = nlohmann::json;
    json j;
    j["mounted"] = r.mounted;
    j["pakPath"] = r.pakPath;
    if (!r.mounted) { j["error"] = r.error; return j; }
    j["fileLength"] = r.fileLength;
    j["entryCount"] = r.entryCount;
    j["blobCount"] = r.blobCount;
    j["emptyCount"] = r.emptyCount;
    j["compressedCount"] = r.compressedCount;
    j["totalOriginalBytes"] = r.totalOriginal;
    j["uniqueOriginalBytes"] = r.uniqueOriginal;
    j["uniqueStoredBytes"] = r.uniqueStored;
    j["dedupSavedBytes"] = r.dedupSavedBytes;
    j["dedupRatio"] = r.dedupRatio;
    j["compressionRatio"] = r.compressionRatio;
    if (r.sniffed)
    {
        json kinds = json::object();
        for (int i = 0; i < kContentKindCount; ++i)
        {
            const KindTotals& t = r.kinds[i];
            kinds[ContentKindName(static_cast<ContentKind>(i))] = {
                {"entries", t.entries}, {"uniqueBlobs", t.uniqueBlobs}, {"originalBytes", t.originalBytes}, {"storedBytes", t.storedBytes}};
        }
        j["kinds"] = std::move(kinds);
        j["jsonTextEntries"] = r.jsonTextEntries;
        j["noJsonText"] = r.noJsonText();
    }
    if (r.verified)
    {
        j["integrityOk"] = r.integrityOk;
        if (!r.integrityOk) j["integrityError"] = r.integrityError;
    }
    return j;
}

nlohmann::json ToJson(const OutputVerifyReport& r)
{
    using json = nlohmann::json;
    json j;
    j["dir"] = r.dir;
    j["dirExists"] = r.dirExists;
    j["ok"] = r.Ok();
    if (!r.dirExists) return j;
    j["totalBytes"] = r.totalBytes;
    j["exe"] = r.classified.exeName;
    j["hasExe"] = r.classified.hasExe;
    j["hasPak"] = r.classified.hasPak;
    j["hasD3D12Core"] = r.classified.hasD3D12Core;
    j["hasLicenses"] = r.classified.hasLicenses;
    j["dllCount"] = r.classified.dllCount;
    j["secretPatched"] = r.secretPatched;
    j["secretMatchesPak"] = r.secretMatchesPak;
    j["pakVerified"] = r.pakVerified;
    if (!r.pakError.empty()) j["pakError"] = r.pakError;
    json issues = json::array();
    for (const OutputIssue& i : r.classified.issues)
        issues.push_back({{"severity", i.severity}, {"code", i.code}, {"path", i.path}, {"message", i.message}});
    j["issues"] = std::move(issues);
    json files = json::array();
    for (const OutputFile& f : r.files) files.push_back({{"path", f.rel}, {"size", f.size}});
    j["files"] = std::move(files);
    j["filesTruncated"] = r.filesTruncated;
    return j;
}

} // namespace dx12e::vfs
