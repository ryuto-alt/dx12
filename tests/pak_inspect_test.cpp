// PakInspect（MCP unopak_inspect / build_verify_output の純ロジック）の単体テスト（GPU 非依存）。
//   - SniffContent: マジックによる種類判定 / JSON の文字列の検出
//   - ClassifyOutputFiles: 想定外のファイルの検出（ディスクに触れない）
//   - InspectPak / VerifyOutputDir: 実際に pak と exe のコピーを作って検査（種類別・重複除去・改ざん・別ゲームの exe）
#include "core/vfs/GameSecret.h"
#include "core/vfs/PakFormat.h"
#include "core/vfs/PakInspect.h"
#include "core/vfs/PakWriter.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <nlohmann/json.hpp>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace dx12e;

namespace
{
int g_failures = 0, g_checks = 0;
}
#define CHECK(cond)                                                     \
    do {                                                                \
        ++g_checks;                                                     \
        if (!(cond)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_failures; } \
    } while (0)

using Bytes = std::vector<uint8_t>;
static Bytes B(const char* s) { return Bytes(s, s + std::strlen(s)); }
static Bytes Pad(Bytes b, size_t n) { b.resize(n, 0x5A); return b; }

static vfs::ContentKind K(const Bytes& b) { return vfs::SniffContent(b.data(), b.size()); }

static bool Has(const vfs::OutputClassifyResult& r, const char* code)
{
    for (const auto& i : r.issues) if (i.code == code) return true;
    return false;
}

static std::vector<vfs::OutputFile> GoodFiles()
{
    return {{"Game.exe", 1}, {"game.unopak", 1}, {"lua.dll", 1}, {"dxil.dll", 1}, {"D3D12/D3D12Core.dll", 1},
            {"licenses/NVIDIA_DLSS_LICENSE.txt", 1}};
}

int main()
{
    // ---- SniffContent
    CHECK(K(Pad(B("DDS "), 64)) == vfs::ContentKind::Texture);
    CHECK(K(Pad({0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A}, 32)) == vfs::ContentKind::Texture);
    CHECK(K(Pad(B("DXBC"), 64)) == vfs::ContentKind::Shader);
    CHECK(K(Pad(B("OggS"), 64)) == vfs::ContentKind::Audio);
    CHECK(K(Bytes{'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E', 1, 2}) == vfs::ContentKind::Audio);
    CHECK(K(Pad(B("glTF"), 64)) == vfs::ContentKind::Mesh);
    CHECK(K(Pad(B("UNOS"), 64)) == vfs::ContentKind::Scene);
    CHECK(K(Pad(B("UNOB"), 64)) == vfs::ContentKind::DataDoc);
    CHECK(K(Pad(B("UNOM"), 64)) == vfs::ContentKind::Mesh);   // .unomesh
    CHECK(K(B("{\"a\":1}")) == vfs::ContentKind::JsonText);
    CHECK(K(B("  \r\n[1,2,3]")) == vfs::ContentKind::JsonText);
    CHECK(K(Bytes{0xEF, 0xBB, 0xBF, '{', '}'}) == vfs::ContentKind::JsonText);
    CHECK(K(B("{ not json")) == vfs::ContentKind::Other);   // JSON として読めないものは数えない
    CHECK(K(B("hello")) == vfs::ContentKind::Other);
    CHECK(K(Bytes{}) == vfs::ContentKind::Other);

    // ---- ClassifyOutputFiles
    {
        auto r = vfs::ClassifyOutputFiles(GoodFiles());
        CHECK(r.issues.empty());
        CHECK(r.hasExe && r.hasPak && r.hasD3D12Core && r.hasLicenses);
        CHECK(r.exeName == "Game.exe");
    }
    {
        auto f = GoodFiles();
        f.push_back({"run.bat", 1});
        f.push_back({"evil.dll", 1});
        f.push_back({"settings.json", 1});
        f.push_back({"input_bindings.json", 1});
        f.push_back({"game.pak", 1});
        f.push_back({"D3D12/d3d12SDKLayers.dll", 1});
        f.push_back({"readme.txt", 1});
        auto r = vfs::ClassifyOutputFiles(f);
        CHECK(Has(r, "legacy_script"));
        CHECK(Has(r, "extra_dll"));
        CHECK(Has(r, "dev_settings"));
        CHECK(Has(r, "legacy_pak"));
        CHECK(Has(r, "debug_layer"));
        CHECK(Has(r, "unknown_file"));
    }
    {
        auto r = vfs::ClassifyOutputFiles({{"Game.exe", 1}});
        CHECK(Has(r, "missing_pak"));
        CHECK(Has(r, "missing_d3d12core"));
        CHECK(Has(r, "missing_licenses"));
        auto r2 = vfs::ClassifyOutputFiles({{"a.exe", 1}, {"b.exe", 1}, {"game.unopak", 1}});
        CHECK(Has(r2, "multiple_exe"));
        auto r3 = vfs::ClassifyOutputFiles({{"game.unopak", 1}});
        CHECK(Has(r3, "missing_exe"));
        // DLSS を配るのにライセンス文が無い
        auto r4 = vfs::ClassifyOutputFiles({{"Game.exe", 1}, {"game.unopak", 1}, {"nvngx_dlss.dll", 1}, {"D3D12/D3D12Core.dll", 1}});
        bool err = false;
        for (const auto& i : r4.issues) if (i.code == "missing_licenses" && i.severity == "error") err = true;
        CHECK(err);
    }

    // ---- 実ファイル: pak + exe のコピー
    const fs::path root = fs::temp_directory_path() / "dx12_pak_inspect_test";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "D3D12", ec);
    fs::create_directories(root / "licenses", ec);
    wchar_t self[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    fs::copy_file(self, root / "Game.exe", fs::copy_options::overwrite_existing, ec);
    CHECK(!ec);
    for (const char* f : {"D3D12/D3D12Core.dll", "licenses/a.txt"}) { std::ofstream o(root / f, std::ios::binary); o << "x"; }

    vfs::GameSecret secret{};
    CHECK(vfs::GenerateGameSecret(secret));
    std::string err;
    CHECK(vfs::PatchGameSecretInExe(root / "Game.exe", secret, err));
    {
        vfs::PakWriter w;
        CHECK(w.Open((root / "game.unopak").string(), secret));
        const Bytes tex = Pad(B("DDS "), 200000);
        CHECK(w.AddBlob("textures/a.dds", tex.data(), tex.size()));
        CHECK(w.AddBlob("textures/b.dds", tex.data(), tex.size()));   // 重複
        const Bytes sh = Pad(B("DXBC"), 5000);
        CHECK(w.AddBlob("shaders/x.cso", sh.data(), sh.size()));
        const Bytes ogg = Pad(B("OggS"), 3000);
        CHECK(w.AddBlob("audio/a.ogg", ogg.data(), ogg.size()));
        const Bytes sc = Pad(B("UNOS"), 700);
        CHECK(w.AddBlob("scenes/a.unoscene", sc.data(), sc.size()));
        const Bytes other = B("plain text");
        CHECK(w.AddBlob("misc/a.txt", other.data(), other.size()));
        CHECK(w.Finish());
    }
    const std::string pakPath = (root / "game.unopak").string();
    {
        vfs::PakInspectReport r = vfs::InspectPak(pakPath, "");
        CHECK(r.mounted);
        CHECK(r.entryCount == 6);
        CHECK(r.verified && r.integrityOk);
        CHECK(r.sniffed && r.noJsonText());
        CHECK(r.kinds[static_cast<int>(vfs::ContentKind::Texture)].entries == 2);
        CHECK(r.kinds[static_cast<int>(vfs::ContentKind::Texture)].uniqueBlobs == 1);
        CHECK(r.kinds[static_cast<int>(vfs::ContentKind::Shader)].entries == 1);
        CHECK(r.kinds[static_cast<int>(vfs::ContentKind::Audio)].entries == 1);
        CHECK(r.kinds[static_cast<int>(vfs::ContentKind::Scene)].entries == 1);
        CHECK(r.kinds[static_cast<int>(vfs::ContentKind::Other)].entries == 1);
        CHECK(r.dedupSavedBytes > 0 && r.dedupRatio > 0.0);
        CHECK(r.compressionRatio > 0.0 && r.compressionRatio <= 1.5);
        nlohmann::json j = vfs::ToJson(r);
        CHECK(j["kinds"]["texture"]["entries"] == 2);
        CHECK(j["noJsonText"] == true);
    }
    {
        vfs::OutputVerifyReport v = vfs::VerifyOutputDir(root.string());
        CHECK(v.dirExists && v.secretPatched && v.secretMatchesPak && v.pakVerified);
        CHECK(v.Ok());
        CHECK(vfs::ToJson(v)["ok"] == true);
    }
    // JSON の文字列が入っていたら検出される
    {
        const fs::path p2 = root / "json.unopak";
        vfs::PakWriter w;
        CHECK(w.Open(p2.string(), secret));
        const Bytes js = B("{\"scene\":1}");
        CHECK(w.AddBlob("scenes/a.json", js.data(), js.size()));
        CHECK(w.Finish());
        vfs::PakInspectReport r = vfs::InspectPak(p2.string(), (root / "Game.exe").string());
        CHECK(r.mounted && r.jsonTextEntries == 1 && !r.noJsonText());
        fs::remove(p2, ec);
    }
    // 別のゲームの exe（秘密が違う）では開けない
    {
        fs::copy_file(root / "Game.exe", root / "Other.exe", fs::copy_options::overwrite_existing, ec);
        vfs::GameSecret s2{};
        CHECK(vfs::GenerateGameSecret(s2));
        CHECK(vfs::PatchGameSecretInExe(root / "Other.exe", s2, err));
        vfs::PakInspectReport r = vfs::InspectPak(pakPath, (root / "Other.exe").string());
        CHECK(!r.mounted && !r.error.empty());
        fs::remove(root / "Other.exe", ec);
    }
    // 1 バイト改ざん → 全 blob 認証で検出
    {
        {
            std::fstream f(pakPath, std::ios::in | std::ios::out | std::ios::binary);
            f.seekp(static_cast<std::streamoff>(vfs::kHeaderRegion + 100));
            char c = 0; f.read(&c, 1); f.seekp(static_cast<std::streamoff>(vfs::kHeaderRegion + 100)); c = static_cast<char>(c ^ 0xFF); f.write(&c, 1);
        }
        vfs::PakInspectReport r = vfs::InspectPak(pakPath, "");
        CHECK(!r.mounted || (r.verified && !r.integrityOk) || !r.noJsonText() || r.kinds[static_cast<int>(vfs::ContentKind::Other)].entries != 1);
        vfs::OutputVerifyReport v = vfs::VerifyOutputDir(root.string());
        CHECK(!v.Ok());
    }
    // 出力に余計なファイル
    {
        { std::ofstream o(root / "start.bat"); o << "x"; }
        vfs::OutputVerifyReport v = vfs::VerifyOutputDir(root.string(), false);
        bool bat = false;
        for (const auto& i : v.classified.issues) if (i.code == "legacy_script") bat = true;
        CHECK(bat);
    }
    CHECK(!vfs::VerifyOutputDir((root / "nope").string()).dirExists);

    fs::remove_all(root, ec);
    std::printf("PakInspectTests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
