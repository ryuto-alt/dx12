// VFS / Crypto / Compression / Pak の単体テスト（GPU 非依存）。
//
// 外部テストフレームワークに依存しない（ctest が終了コードで合否判定）。
// テスト:
//   - AES-256-GCM encrypt -> decrypt 往復
//   - ciphertext 1 バイト改竄 -> decrypt が false
//   - XPRESS_HUFF compress -> decompress 往復
//   - PakWriter -> PakArchive 往復（temp dir に数ファイル書いて pack -> mount -> 全エントリ照合）

#include "core/vfs/Crypto.h"
#include "core/vfs/Compression.h"
#include "core/vfs/PakWriter.h"
#include "core/vfs/PakArchive.h"
#include "core/vfs/PakFormat.h"
#include "core/vfs/Vfs.h"
#include "core/PathResolver.h"

#include <array>
#include <cstdio>
#include <cstdint>
#include <fstream>
#include <filesystem>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace dx12e;

namespace
{
int g_failures = 0;
int g_checks   = 0;
} // namespace

#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) {                                                       \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            ++g_failures;                                                    \
        }                                                                    \
    } while (0)

static std::vector<uint8_t> MakeBytes(const std::string& s)
{
    return std::vector<uint8_t>(s.begin(), s.end());
}

// テスト用のゲームの秘密（実 exe の埋め込み領域には依存しない）。
static vfs::GameSecret MakeSecret(uint8_t seed)
{
    vfs::GameSecret s{};
    for (size_t i = 0; i < s.size(); ++i) s[i] = static_cast<uint8_t>(seed * 31 + i * 7 + 1);
    return s;
}
static const vfs::GameSecret kSecret = MakeSecret(1);

static void Test_AesRoundTrip()
{
    vfs::Key32 key{};
    vfs::AssembleKey(key);
    vfs::AesGcmKey k;
    CHECK(k.Create(key.data()));

    std::vector<uint8_t> plain = MakeBytes("Hello UNOP! AES-256-GCM round trip test payload 0123456789");
    uint8_t nonce[vfs::kNonceLen] = {};
    uint8_t tag[vfs::kTagLen]     = {};
    CHECK(vfs::RandomBytes(nonce, sizeof(nonce)));
    const uint8_t aad[] = {1, 2, 3, 4};
    std::vector<uint8_t> cipher(plain.size());
    CHECK(k.Encrypt(plain.data(), plain.size(), nonce, aad, sizeof(aad), tag, cipher.data()));
    CHECK(cipher != plain);

    std::vector<uint8_t> out(plain.size());
    CHECK(k.Decrypt(cipher.data(), cipher.size(), nonce, aad, sizeof(aad), tag, out.data()));
    CHECK(out == plain);
    // AAD が違えば失敗する
    const uint8_t aad2[] = {1, 2, 3, 5};
    CHECK(!k.Decrypt(cipher.data(), cipher.size(), nonce, aad2, sizeof(aad2), tag, out.data()));
}

static void Test_AesTamperFails()
{
    vfs::Key32 key{};
    vfs::AssembleKey(key);
    vfs::AesGcmKey k;
    CHECK(k.Create(key.data()));

    std::vector<uint8_t> plain = MakeBytes("tamper detection target bytes ----------------------------");
    uint8_t nonce[vfs::kNonceLen] = {};
    uint8_t tag[vfs::kTagLen]     = {};
    std::vector<uint8_t> cipher(plain.size());
    CHECK(k.Encrypt(plain.data(), plain.size(), nonce, nullptr, 0, tag, cipher.data()));

    // ciphertext 1 バイトを反転 -> tag mismatch で false になるべき。
    std::vector<uint8_t> bad = cipher;
    bad[bad.size() / 2] ^= 0xFF;
    std::vector<uint8_t> out(plain.size());
    CHECK(!k.Decrypt(bad.data(), bad.size(), nonce, nullptr, 0, tag, out.data()));

    // tag 改竄でも false。
    tag[0] ^= 0x01;
    CHECK(!k.Decrypt(cipher.data(), cipher.size(), nonce, nullptr, 0, tag, out.data()));
}

static void Test_XpressRoundTrip()
{
    // 圧縮しやすい入力（繰り返し）。
    std::string s;
    for (int i = 0; i < 4096; ++i)
        s += "ABCDEFGH";
    std::vector<uint8_t> plain = MakeBytes(s);

    std::vector<uint8_t> compressed;
    CHECK(vfs::XpressCompress(plain.data(), plain.size(), compressed));
    CHECK(compressed.size() < plain.size()); // 厳密に小さい

    std::vector<uint8_t> out;
    CHECK(vfs::XpressDecompress(compressed.data(), compressed.size(), plain.size(), out));
    CHECK(out == plain);

    // 展開後サイズが食い違えば false。
    std::vector<uint8_t> bad;
    CHECK(!vfs::XpressDecompress(compressed.data(), compressed.size(), plain.size() + 7, bad));
}

static void Test_PakRoundTrip()
{
    fs::path dir = fs::temp_directory_path() / "dx12_vfs_test";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir / "src", ec);

    // ソースファイルを用意（圧縮しやすいもの・しにくいもの両方）。
    struct Item { std::string rel; std::vector<uint8_t> bytes; };
    std::vector<Item> items;

    {
        std::string compr;
        for (int i = 0; i < 2000; ++i)
            compr += "the quick brown fox 0123 ";
        items.push_back({"scripts/game.lua", MakeBytes(compr)});
    }
    {
        // 擬似ランダム（圧縮しにくい -> store パスを通す）。
        std::vector<uint8_t> rnd(5000);
        uint32_t st = 0x12345678u;
        for (auto& b : rnd) { st = st * 1664525u + 1013904223u; b = static_cast<uint8_t>(st >> 24); }
        items.push_back({"textures/noise.bin", rnd});
    }
    {
        items.push_back({"scenes/title.json", MakeBytes("{\"name\":\"title\",\"entities\":[]}")});
    }

    // ディスクへ書く（fN.dat という名前で、index で pack 時に再導出）。
    int n = 0;
    for (const auto& it : items)
    {
        fs::path p = dir / "src" / ("f" + std::to_string(n++) + ".dat");
        std::ofstream o(p, std::ios::binary);
        o.write(reinterpret_cast<const char*>(it.bytes.data()),
                static_cast<std::streamsize>(it.bytes.size()));
    }

    // pack。
    fs::path pakPath = dir / vfs::kPakFileName;
    {
        vfs::PakWriter w;
        CHECK(w.Open(pakPath.string(), kSecret));
        int k = 0;
        for (auto& it : items)
        {
            fs::path p = dir / "src" / ("f" + std::to_string(k++) + ".dat");
            CHECK(w.AddFile(p.string(), it.rel));
        }
        // blob（__manifest__ 相当）。
        std::string manifest = "{\"title\":\"T\",\"startScene\":\"scenes/title.json\"}";
        CHECK(w.AddBlob("__manifest__",
                        reinterpret_cast<const uint8_t*>(manifest.data()), manifest.size()));
        CHECK(w.Finish());
    }
    CHECK(fs::exists(pakPath));
    CHECK(!fs::exists(pakPath.string() + ".tmp"));   // .tmp は置き換えで消える

    // mount して全エントリ照合。
    {
        vfs::PakArchive a;
        CHECK(a.Mount(pakPath.string(), kSecret));
        std::string verr;
        CHECK(a.VerifyAll(verr));
        for (auto& it : items)
        {
            std::vector<uint8_t> got;
            CHECK(a.Has(it.rel));
            CHECK(a.Read(it.rel, got));
            CHECK(got == it.bytes);
        }
        // パス正規化が writer/runtime で一致（先頭 assets/ 剥がし、大文字でもヒット）。
        std::vector<uint8_t> g2;
        CHECK(a.Read("SCRIPTS/GAME.LUA", g2));
        CHECK(g2 == items[0].bytes);
        CHECK(a.Read("assets/textures/noise.bin", g2)); // assets/ プレフィックスは剥がれる
        CHECK(g2 == items[1].bytes);

        std::vector<uint8_t> manifestOut;
        CHECK(a.Read("__manifest__", manifestOut));
        CHECK(!manifestOut.empty());

        std::vector<uint8_t> miss;
        CHECK(!a.Read("does/not/exist.png", miss));
    }

    fs::remove_all(dir, ec);
}

// 実行時の VFS ファサード（pak マウント時）が、ローダの渡す絶対パスを正しく
// pak キーへ解決することを検証する。特に assets/ の外に在る scripts/・shaders/ を
// BaseDir 相対で引けること（= ビルドしたゲームで game.lua とシェーダが読めること）。
static void Test_ReadAssetAbs_GameMode()
{
    fs::path dir = fs::temp_directory_path() / "dx12_vfs_abs_test";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir / "src", ec);

    // PathResolver を testDir に向ける: BaseDir=dir/, AssetsDir=dir/assets/, ScriptsDir=dir/scripts/。
    PathResolver::Initialize(false);
    PathResolver::SetProjectRoot(dir.generic_string());

    struct Item { std::string rel; std::vector<uint8_t> bytes; };
    std::vector<Item> items = {
        { "scripts/game.lua",       MakeBytes("function OnUpdate(dt) end") },
        { "shaders/Forward_VS.cso", MakeBytes("DXBC fake bytecode 0123456789") },
        { "textures/foo.png",       MakeBytes("\x89PNG fake texture bytes") },
    };

    int n = 0;
    for (auto& it : items)
    {
        fs::path p = dir / "src" / ("f" + std::to_string(n++) + ".dat");
        std::ofstream o(p, std::ios::binary);
        o.write(reinterpret_cast<const char*>(it.bytes.data()),
                static_cast<std::streamsize>(it.bytes.size()));
    }

    fs::path pakPath = dir / vfs::kPakFileName;
    {
        vfs::PakWriter w;
        CHECK(w.Open(pakPath.string(), kSecret));
        int k = 0;
        for (auto& it : items)
        {
            fs::path p = dir / "src" / ("f" + std::to_string(k++) + ".dat");
            CHECK(w.AddFile(p.string(), it.rel));
        }
        CHECK(w.Finish());
    }

    CHECK(vfs::MountPak(pakPath.string(), kSecret));
    CHECK(vfs::InGameMode());

    const std::string base   = PathResolver::BaseDir();    // dir/
    const std::string assets = PathResolver::AssetsDir();  // dir/assets/

    // 相対キー（既存パス）。
    CHECK(vfs::ReadAsset("scripts/game.lua") == items[0].bytes);

    // 絶対パス -> BaseDir 相対キー解決（バグ#1: game.lua、目標#3: shaders の実行時経路）。
    CHECK(vfs::ReadAssetAbs(base + "scripts/game.lua")       == items[0].bytes);
    CHECK(vfs::ReadAssetAbs(base + "shaders/Forward_VS.cso") == items[1].bytes);

    // 絶対パス -> AssetsDir 相対キー解決（テクスチャ等の既存経路が壊れていない）。
    CHECK(vfs::ReadAssetAbs(assets + "textures/foo.png")     == items[2].bytes);

    // pak に無いものは空（ゲームモードでディスクへフォールバックして漏れない）。
    CHECK(vfs::ReadAssetAbs(base + "scripts/missing.lua").empty());

    // ".." / "." / "//" を含む絶対パス（assimp が gltf 隣の "../tex/x.png" をそのまま開いてくる形）。
    CHECK(vfs::ReadAssetAbs(assets + "models/arch/../../textures/foo.png") == items[2].bytes);
    CHECK(vfs::ReadAssetAbs(assets + "./textures/./foo.png")               == items[2].bytes);
    CHECK(vfs::ReadAssetAbs(assets + "textures//foo.png")                  == items[2].bytes);
    CHECK(vfs::ExistsAbs(assets + "models/../textures/foo.png"));
    // assets/ の外へ出て BaseDir 側へ戻る参照（"assets/../scripts/game.lua"）。
    CHECK(vfs::ReadAssetAbs(assets + "../scripts/game.lua") == items[0].bytes);
    // 区切りと大文字小文字の揺れ。
    {
        std::string mixed = assets + "TEXTURES\\Foo.PNG";
        CHECK(vfs::ReadAssetAbs(mixed) == items[2].bytes);
    }
    // 相対キー側の ".." も同じ結果になる。
    CHECK(vfs::ReadAsset("models/x/../../textures/foo.png") == items[2].bytes);
    // 範囲外へ出る ".." は畳めずミスになる（pak の外を覗かない）。
    CHECK(vfs::ReadAsset("../textures/foo.png").empty());

    vfs::Unmount();
    CHECK(!vfs::InGameMode());

    fs::remove_all(dir, ec);
}

// 非 ASCII(日本語)フォルダから game.unopak を mount できること。
// バグ: main.cpp が path::string()(=ACP/Shift-JIS) を UTF-8 前提の MountPak に渡し、
// "新しいフォルダー" 等に置いた配布ゲームが起動時 CreateFileW 失敗 -> "game.unopak not found
// or corrupt" になっていた。修正は u8string() で UTF-8 バイトを保って渡すこと。
static void Test_MountPak_NonAsciiPath()
{
    // 名前はコードポイントで組む(ソースファイルのエンコードに依存しない)。日本語 = U+65E5 672C 8A9E。
    std::wstring name = L"dx12_nonascii_";
    name += static_cast<wchar_t>(0x65E5);
    name += static_cast<wchar_t>(0x672C);
    name += static_cast<wchar_t>(0x8A9E);

    std::error_code ec;
    fs::path dir = fs::temp_directory_path() / name;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);

    // ビルドは常に ASCII パスで pak を生成する -> ASCII temp に作る。
    fs::path src = fs::temp_directory_path() / "dx12_nonascii_src.dat";
    { std::ofstream o(src, std::ios::binary); o.put('x'); }
    fs::path asciiPak = fs::temp_directory_path() / "dx12_nonascii.unopak";
    {
        vfs::PakWriter w;
        CHECK(w.Open(asciiPak.string(), kSecret));
        CHECK(w.AddFile(src.string(), "scenes/title.json"));
        CHECK(w.Finish());
    }

    // ユーザが build/game を日本語フォルダへコピーして起動する状況を再現。
    fs::path jpPak = dir / vfs::kPakFileName;
    fs::copy_file(asciiPak, jpPak, fs::copy_options::overwrite_existing, ec);
    CHECK(!ec);

    // 修正後の main.cpp と同じ渡し方(UTF-8)なら mount 成功。
    const std::u8string u8 = jpPak.u8string();
    CHECK(vfs::MountPak(std::string(u8.begin(), u8.end()), kSecret));
    vfs::Unmount();

    // バグの正体: ACP バイト列(.string())は UTF-8 と解釈されて化け、mount に失敗する。
    // ACP==UTF-8 の環境(純 ASCII 名や UTF-8 コードページ)では同一なので skip。
    std::string acp;
    try { acp = jpPak.string(); } catch (...) { acp.clear(); }
    if (!acp.empty() && acp != std::string(u8.begin(), u8.end()))
    {
        CHECK(!vfs::MountPak(acp, kSecret));
        vfs::Unmount();
    }

    fs::remove_all(dir, ec);
    fs::remove(asciiPak, ec);
    fs::remove(src, ec);
}

// Normalize の正準性（ビルド側 PakWriter と実行側 PakArchive が同じキーを作ること）。
static void Test_NormalizeCanonical()
{
    using vfs::Normalize;
    CHECK(Normalize("assets/Textures/Foo.PNG") == "textures/foo.png");
    CHECK(Normalize("\\assets\\textures\\foo.png") == "textures/foo.png");
    CHECK(Normalize("/assets/textures/foo.png") == "textures/foo.png");
    CHECK(Normalize("textures//foo.png") == "textures/foo.png");
    CHECK(Normalize("textures/./foo.png") == "textures/foo.png");
    CHECK(Normalize("models/arch/../tex/a.png") == "models/tex/a.png");
    CHECK(Normalize("assets/models/arch/../../textures/a.png") == "textures/a.png");
    CHECK(Normalize("scripts/game.lua") == "scripts/game.lua");     // scripts/ は残す
    CHECK(Normalize("a/b/../../../c") == "../c");                   // 先頭を越える ".." は畳まない
    CHECK(Normalize("../a") == "../a");
    CHECK(Normalize("a/..") == "");
    CHECK(Normalize("textures/foo.png/") == "textures/foo.png");
    // 日本語（UTF-8 バイト）を壊さない。
    CHECK(Normalize("textures/" "\xE6\x97\xA5" "\xE6\x9C\xAC/a/../a.png") == "textures/" "\xE6\x97\xA5" "\xE6\x9C\xAC/a.png");
    // 既存の pak のキー（lexically_relative 由来: ".." も "." も含まない）は変わらない。
    CHECK(Normalize("models/a.glb") == "models/a.glb");
    CHECK(vfs::FnvHash(Normalize("assets/models/a.glb")) == vfs::FnvHash("models/a.glb"));
}

// ビルド時に pak へテクスチャキャッシュを足す（PakWriter::OpenAppend）。既存エントリは壊さず、追記分も読めること。
static void Test_PakAppend()
{
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path dir = fs::temp_directory_path() / "dx12_pak_append_test";
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);

    std::vector<uint8_t> a(5000), b(70000), c(33333);
    for (size_t i = 0; i < a.size(); ++i) a[i] = static_cast<uint8_t>(i * 7);
    for (size_t i = 0; i < b.size(); ++i) b[i] = static_cast<uint8_t>((i * 131) ^ (i >> 5));   // 圧縮が効きにくい
    for (size_t i = 0; i < c.size(); ++i) c[i] = static_cast<uint8_t>(i % 11);               // 圧縮が効く
    auto wr = [&](const char* n, const std::vector<uint8_t>& v) {
        std::ofstream o(dir / n, std::ios::binary);
        o.write(reinterpret_cast<const char*>(v.data()), static_cast<std::streamsize>(v.size()));
        return (dir / n).string();
    };
    const std::string pak1 = (dir / "g1.unopak").string();
    const std::string pak2 = (dir / "g2.unopak").string();
    const std::string pak3 = (dir / "g3.unopak").string();
    {
        vfs::PakWriter w;
        CHECK(w.Open(pak1, kSecret));
        CHECK(w.AddFile(wr("a.bin", a), "scenes/a.json"));
        CHECK(w.AddFile(wr("b.bin", b), "models/b.bin"));
        CHECK(w.Finish());
    }
    {
        vfs::PakWriter w;   // 既存の blob を引き継いで新しいファイルを 1 回で書く
        CHECK(w.OpenExtending(pak2, pak1, kSecret));
        CHECK(w.AddFile(wr("c.bin", c), "texcache/t0123456789abcdef.dds"));
        CHECK(!w.AddFile(wr("a2.bin", a), "scenes/a.json"));   // 既存と同じキーは拒否（衝突）
        CHECK(w.Finish());
    }
    {
        vfs::PakArchive pk;
        CHECK(pk.Mount(pak2, kSecret));
        std::vector<uint8_t> g;
        CHECK(pk.Read("scenes/a.json", g)); CHECK(g == a);
        CHECK(pk.Read("models/b.bin", g));  CHECK(g == b);
        CHECK(pk.Read("texcache/t0123456789abcdef.dds", g)); CHECK(g == c);
        std::string err;
        CHECK(pk.VerifyAll(err));
    }
    // もう一度引き継ぐ（2 回目でも壊れない）
    {
        vfs::PakWriter w;
        CHECK(w.OpenExtending(pak3, pak2, kSecret));
        CHECK(w.AddFile(wr("c.bin", c), "texcache/t1111111111111111.dds"));
        CHECK(w.Finish());
        vfs::PakArchive pk;
        CHECK(pk.Mount(pak3, kSecret));
        std::vector<uint8_t> g;
        CHECK(pk.Read("models/b.bin", g)); CHECK(g == b);
        CHECK(pk.Read("texcache/t1111111111111111.dds", g)); CHECK(g == c);
        CHECK(pk.Stats().dedupSaved > 0);   // 同じ中身の c は 1 つの blob を共有
        std::string err;
        CHECK(pk.VerifyAll(err));
    }
    fs::remove_all(dir, ec);
}

int main()
{
    Test_AesRoundTrip();
    Test_AesTamperFails();
    Test_XpressRoundTrip();
    Test_PakRoundTrip();
    Test_ReadAssetAbs_GameMode();
    Test_MountPak_NonAsciiPath();
    Test_NormalizeCanonical();
    Test_PakAppend();

    std::printf("Vfs: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
