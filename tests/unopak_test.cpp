// .unopak v2（SCENE_LOAD_UNOPAK_DESIGN §8 / 合格基準 A8）の単体テスト（GPU 非依存）。
//   - HKDF-SHA256（RFC 5869 のテストベクタ）・HMAC-SHA256（RFC 4231）・SHA-256
//   - 形式: ヘッダ・ファイル全体の長さ・境界合わせ・重複除去・0 バイトのファイル・列挙表
//   - 改ざん検知（A8）: blob の 1 バイト書き換え / blob の入れ替え / TOC の書き換え / 途中で切れたファイル /
//     ヘッダの書き換え / 別のゲームの秘密で開く、がすべて検出される
//   - 原子的な書き込み: 完了しなければ最終ファイルも .tmp も残らない。使用中の出力へは書けず、元は無傷
//   - ゲームごとの秘密の PE セクション（.unogs）への書き込み・読み出し
//   - vfs::Size / vfs::ReadAsync / vfs::List（ゲームモード）
#include "core/vfs/Crypto.h"
#include "core/vfs/GameSecret.h"
#include "core/vfs/PakArchive.h"
#include "core/vfs/PakFormat.h"
#include "core/vfs/PakWriter.h"
#include "core/vfs/ShippedSettings.h"
#include "core/vfs/Vfs.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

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
int g_failures = 0;
int g_checks   = 0;
}
#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) {                                                       \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            ++g_failures;                                                    \
        }                                                                    \
    } while (0)

using Bytes = std::vector<uint8_t>;

static Bytes Hex(const char* s)
{
    Bytes out;
    auto nib = [](char c) { return c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10; };
    for (; s[0] && s[1]; s += 2) out.push_back(static_cast<uint8_t>(nib(s[0]) * 16 + nib(s[1])));
    return out;
}
static Bytes Range(int from, int to)   // [from, to]
{
    Bytes b;
    for (int i = from; i <= to; ++i) b.push_back(static_cast<uint8_t>(i));
    return b;
}
static Bytes Str(const std::string& s) { return Bytes(s.begin(), s.end()); }

static vfs::GameSecret MakeSecret(uint8_t seed)
{
    vfs::GameSecret s{};
    for (size_t i = 0; i < s.size(); ++i) s[i] = static_cast<uint8_t>(seed * 37 + i * 11 + 5);
    return s;
}

// ---- HKDF / HMAC / SHA-256 ------------------------------------------------------------
static void Test_HkdfVectors()
{
    // RFC 5869 Appendix A.1
    {
        const Bytes ikm = Bytes(22, 0x0b), salt = Range(0x00, 0x0c), info = Range(0xf0, 0xf9);
        uint8_t prk[32];
        CHECK(vfs::HkdfExtract(salt.data(), salt.size(), ikm.data(), ikm.size(), prk));
        CHECK(Bytes(prk, prk + 32) == Hex("077709362c2e32df0ddc3f0dc47bba6390b6c73bb50f9c3122ec844ad7c2b3e5"));
        Bytes okm(42);
        CHECK(vfs::HkdfExpand(prk, info.data(), info.size(), okm.data(), okm.size()));
        CHECK(okm == Hex("3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865"));
    }
    // A.2（長い入力・L=82）
    {
        const Bytes ikm = Range(0x00, 0x4f), salt = Range(0x60, 0xaf), info = Range(0xb0, 0xff);
        uint8_t prk[32];
        CHECK(vfs::HkdfExtract(salt.data(), salt.size(), ikm.data(), ikm.size(), prk));
        CHECK(Bytes(prk, prk + 32) == Hex("06a6b88c5853361a06104c9ceb35b45cef760014904671014a193f40c15fc244"));
        Bytes okm(82);
        CHECK(vfs::HkdfExpand(prk, info.data(), info.size(), okm.data(), okm.size()));
        CHECK(okm == Hex("b11e398dc80327a1c8e7f78c596a49344f012eda2d4efad8a050cc4c19afa97c59045a99cac7827271cb41c65e590e09"
                         "da3275600c2f09b8367793a9aca3db71cc30c58179ec3e87c14c01d5c1f3434f1d87"));
    }
    // A.3（salt も info も空）
    {
        const Bytes ikm = Bytes(22, 0x0b);
        Bytes okm(42);
        CHECK(vfs::HkdfSha256(ikm.data(), ikm.size(), nullptr, 0, nullptr, 0, okm.data(), okm.size()));
        CHECK(okm == Hex("8da4e775a563c18f715f802a063c5a31b8a11f5c5ee1879ec3454e5f3c738d2d9d201395faa4b61a96c8"));
        uint8_t prk[32];
        CHECK(vfs::HkdfExtract(nullptr, 0, ikm.data(), ikm.size(), prk));
        CHECK(Bytes(prk, prk + 32) == Hex("19ef24a32c717b167f33a91d6f648bdf96596776afdb6377ac434c1c293ccb04"));
    }
    // L が 255*32 を超えれば失敗
    {
        uint8_t prk[32] = {};
        Bytes okm(255 * 32 + 1);
        CHECK(!vfs::HkdfExpand(prk, nullptr, 0, okm.data(), okm.size()));
    }
    // HMAC-SHA256（RFC 4231 テストケース 1）と SHA-256("abc")
    {
        const Bytes key(20, 0x0b), data = Str("Hi There");
        uint8_t mac[32];
        CHECK(vfs::HmacSha256(key.data(), key.size(), data.data(), data.size(), mac));
        CHECK(Bytes(mac, mac + 32) == Hex("b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"));
        const Bytes abc = Str("abc");
        uint8_t h[32];
        CHECK(vfs::Sha256(abc.data(), abc.size(), h));
        CHECK(Bytes(h, h + 32) == Hex("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
        CHECK(vfs::Sha256(nullptr, 0, h));   // 空
        CHECK(Bytes(h, h + 32) == Hex("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    }
}

// ---- テスト用 pak ---------------------------------------------------------------------
struct Fixture
{
    fs::path dir;
    std::string pak;
    Bytes small1, small2, same1, big, big2, empty;   // 中身
    vfs::GameSecret secret = MakeSecret(7);

    static Bytes Noise(size_t n, uint32_t seed)
    {
        Bytes b(n);
        uint32_t st = seed;
        for (auto& x : b) { st = st * 1664525u + 1013904223u; x = static_cast<uint8_t>(st >> 24); }
        return b;
    }

    explicit Fixture(const char* name)
    {
        dir = fs::temp_directory_path() / name;
        std::error_code ec;
        fs::remove_all(dir, ec);
        fs::create_directories(dir, ec);
        pak = (dir / vfs::kPakFileName).string();
        small1 = Noise(5000, 1);
        small2 = Noise(5000, 2);          // small1 と同じサイズ（入れ替えテスト用）
        same1  = Noise(3000, 3);
        big    = Noise(200000, 4);        // 64KB 以上（4KB 境界）。圧縮されない
        big2   = Str(std::string(150000, 'x'));   // 圧縮される大きい blob
    }
    ~Fixture() { std::error_code ec; fs::remove_all(dir, ec); }

    bool Build()
    {
        vfs::PakWriter w;
        if (!w.Open(pak, secret)) return false;
        w.AddEnumFolder("audio/bgm");
        bool ok = true;
        ok &= w.AddBlob("scenes/a.bin", small1.data(), small1.size());
        ok &= w.AddBlob("scenes/b.bin", small2.data(), small2.size());
        ok &= w.AddBlob("data/same_1.bin", same1.data(), same1.size());
        ok &= w.AddBlob("data/same_2.bin", same1.data(), same1.size());   // 重複
        ok &= w.AddBlob("models/big.bin", big.data(), big.size());
        ok &= w.AddBlob("models/big2.bin", big2.data(), big2.size());
        ok &= w.AddBlob("data/empty.txt", nullptr, 0);                    // 0 バイト
        ok &= w.AddBlob("audio/bgm/Intro.ogg", small1.data(), 100);
        ok &= w.AddBlob("audio/bgm/sub/b.wav", small2.data(), 120);
        ok &= w.AddBlob("audio/sfx/x.wav", small2.data(), 130);
        ok &= w.Finish();
        return ok;
    }
};

static Bytes ReadFileAll(const std::string& p)
{
    std::ifstream f(p, std::ios::binary);
    return Bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}
static void WriteFileAll(const std::string& p, const Bytes& b)
{
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
}

static const vfs::PakEntry* FindEntry(const vfs::PakArchive& a, const char* rel)
{
    const uint64_t h = vfs::FnvHash(vfs::Normalize(rel));
    for (const auto& e : a.Entries()) if (e.pathHash == h) return &e;
    return nullptr;
}

// ---- 形式・重複除去・0 バイト・境界・列挙 ----------------------------------------------
static void Test_Format()
{
    CHECK(std::string(vfs::kPakFileName) == "game.unopak");
    Fixture fx("dx12_unopak_fmt");
    CHECK(fx.Build());
    CHECK(!fs::exists(fx.pak + ".tmp"));

    const Bytes file = ReadFileAll(fx.pak);
    vfs::PakHeader h{};
    CHECK(file.size() >= sizeof(h));
    std::memcpy(&h, file.data(), sizeof(h));
    CHECK(std::memcmp(file.data(), "UNOP", 4) == 0);
    CHECK(h.formatVersion == 2 && h.minReaderVersion == 2);
    CHECK(h.fileLength == file.size());
    CHECK(h.blobRegionOffset == 4096 && h.tocOffset == h.blobRegionOffset + h.blobRegionLength);
    CHECK(h.tocOffset + h.tocStoredLength == h.fileLength);
    bool saltNonZero = false;
    for (uint8_t b : h.salt) saltNonZero |= (b != 0);
    CHECK(saltNonZero);

    vfs::PakArchive a;
    CHECK(a.Mount(fx.pak, fx.secret));
    std::string err;
    CHECK(a.VerifyAll(err));
    if (!err.empty()) std::printf("  VerifyAll: %s\n", err.c_str());

    // 中身
    Bytes got;
    CHECK(a.Read("scenes/a.bin", got) && got == fx.small1);
    CHECK(a.Read("models/big.bin", got) && got == fx.big);
    CHECK(a.Read("models/big2.bin", got) && got == fx.big2);
    CHECK(a.Read("data/same_1.bin", got) && got == fx.same1);
    CHECK(a.Read("data/same_2.bin", got) && got == fx.same1);

    // 重複除去: same_1 と same_2 は同じ blob
    const auto* s1 = FindEntry(a, "data/same_1.bin");
    const auto* s2 = FindEntry(a, "data/same_2.bin");
    CHECK(s1 && s2 && s1->dataOffset == s2->dataOffset && s1->storedSize == s2->storedSize);
    CHECK(a.Stats().dedupSaved >= fx.same1.size());
    CHECK(a.Stats().entryCount == 10);
    // blob 数 = 非空エントリ 9 個 - 重複 1 個 = 8
    CHECK(a.Stats().blobCount == 8 && a.Stats().emptyCount == 1);
    uint32_t nonEmpty = 0;
    for (const auto& e : a.Entries()) if (!(e.flags & vfs::kEntryEmpty)) ++nonEmpty;
    CHECK(nonEmpty == 9);

    // 0 バイトのファイルも入る
    const auto* em = FindEntry(a, "data/empty.txt");
    CHECK(em && (em->flags & vfs::kEntryEmpty));
    CHECK(a.Has("data/empty.txt"));
    got.assign(5, 1);
    CHECK(a.Read("data/empty.txt", got) && got.empty());
    uint64_t sz = 99;
    CHECK(a.Size("data/empty.txt", sz) && sz == 0);
    CHECK(a.Size("models/big.bin", sz) && sz == fx.big.size());
    CHECK(a.Size("models/big2.bin", sz) && sz == fx.big2.size());   // 圧縮後ではなく平文のサイズ
    CHECK(!a.Size("nothing.bin", sz));

    // 境界: 保存サイズ 64KB 以上は 4KB、それ未満は 16B
    for (const auto& e : a.Entries())
    {
        if (e.flags & vfs::kEntryEmpty) continue;
        if (e.storedSize >= vfs::kBigBlobBytes) CHECK(e.dataOffset % 4096 == 0);
        else CHECK(e.dataOffset % 16 == 0);
    }
    const auto* bg = FindEntry(a, "models/big.bin");
    CHECK(bg && bg->storedSize >= vfs::kBigBlobBytes && bg->dataOffset % 4096 == 0);
    const auto* b2 = FindEntry(a, "models/big2.bin");
    CHECK(b2 && (b2->flags & vfs::kEntryCompressed) && b2->storedSize < fx.big2.size());

    // 列挙表: 登録したフォルダだけ引ける（配下を再帰・昇順）
    std::vector<std::string> list;
    CHECK(a.List("audio/bgm", list));
    CHECK(list.size() == 2 && list[0] == "audio/bgm/Intro.ogg" && list[1] == "audio/bgm/sub/b.wav");
    CHECK(a.List("assets/Audio/BGM/", list) && list.size() == 2);   // 正規化される
    CHECK(!a.List("audio/sfx", list));                              // 登録していない

    // 列挙表は元の大文字小文字を保つ（Intro.ogg）。同じ writer を開き直したら列挙フォルダは引き継がない。
    {
        vfs::PakWriter w;
        CHECK(w.Open((fx.dir / "reuse1.unopak").string(), fx.secret));
        w.AddEnumFolder("audio/bgm");
        CHECK(w.AddBlob("audio/bgm/X.ogg", fx.small1.data(), 10));
        CHECK(w.Finish());
        CHECK(w.Open((fx.dir / "reuse2.unopak").string(), fx.secret));
        CHECK(w.AddBlob("audio/bgm/Y.ogg", fx.small1.data(), 10));
        CHECK(w.Finish());
        vfs::PakArchive r2;
        CHECK(r2.Mount((fx.dir / "reuse2.unopak").string(), fx.secret));
        std::vector<std::string> l2;
        CHECK(!r2.List("audio/bgm", l2));   // 2 つ目には列挙フォルダが無い
    }
    // 重複・衝突の登録は失敗する
    {
        vfs::PakWriter w;
        CHECK(w.Open((fx.dir / "dup.unopak").string(), fx.secret));
        CHECK(w.AddBlob("x/y.bin", fx.small1.data(), 10));
        CHECK(!w.AddBlob("X\\Y.bin", fx.small1.data(), 10));   // 正規化すると同じキー
        CHECK(w.Finish());
    }
}

// ---- 改ざん検知（A8）-------------------------------------------------------------------
static void Test_Tamper()
{
    Fixture fx("dx12_unopak_tamper");
    CHECK(fx.Build());
    const Bytes orig = ReadFileAll(fx.pak);
    vfs::PakHeader h{};
    std::memcpy(&h, orig.data(), sizeof(h));

    vfs::PakArchive good;
    CHECK(good.Mount(fx.pak, fx.secret));
    const auto* ea = FindEntry(good, "scenes/a.bin");
    const auto* eb = FindEntry(good, "scenes/b.bin");
    const auto* eg = FindEntry(good, "models/big.bin");
    CHECK(ea && eb && eg && ea->storedSize == eb->storedSize);

    const std::string t = (fx.dir / "t.unopak").string();
    auto mountFails = [&](const Bytes& b) {
        WriteFileAll(t, b);
        vfs::PakArchive a;
        return !a.Mount(t, fx.secret);
    };

    // 1) blob の 1 バイト書き換え（マウントは通る。読むときに認証タグで落ちる。ほかのエントリは無傷）
    {
        Bytes b = orig;
        b[ea->dataOffset + ea->storedSize / 2] ^= 0x01;
        WriteFileAll(t, b);
        vfs::PakArchive a;
        CHECK(a.Mount(t, fx.secret));
        Bytes out;
        CHECK(!a.Read("scenes/a.bin", out));
        CHECK(a.Read("scenes/b.bin", out) && out == fx.small2);
        std::string err;
        CHECK(!a.VerifyAll(err));
    }
    // 1b) 大きい blob の最後の 1 バイト
    {
        Bytes b = orig;
        b[eg->dataOffset + eg->storedSize - 1] ^= 0x80;
        WriteFileAll(t, b);
        vfs::PakArchive a;
        CHECK(a.Mount(t, fx.secret));
        Bytes out;
        CHECK(!a.Read("models/big.bin", out));
        CHECK(a.Read("models/big2.bin", out));
    }
    // 1c) blob の隙間（パディング）の書き換えは VerifyAll が見つける
    {
        Bytes b = orig;
        // small1(5000B, 16B 境界) の直後の隙間を探す: 次の blob との間
        uint64_t gapAt = 0;
        for (const auto& e : good.Entries())
        {
            if (e.flags & vfs::kEntryEmpty) continue;
            const uint64_t end = e.dataOffset + e.storedSize;
            if (end % 16 != 0 && end < h.tocOffset) { gapAt = end; break; }
        }
        if (gapAt)
        {
            b[gapAt] ^= 0x55;
            WriteFileAll(t, b);
            vfs::PakArchive a;
            CHECK(a.Mount(t, fx.secret));
            std::string err;
            CHECK(!a.VerifyAll(err));
        }
        else CHECK(true);   // 隙間が無い並びなら対象外
    }
    // 2) エントリの入れ替え: 同じサイズの 2 つの blob の暗号文を入れ替える（TOC の nonce/tag は元のまま）→ 両方読めない
    {
        Bytes b = orig;
        for (uint64_t i = 0; i < ea->storedSize; ++i) std::swap(b[ea->dataOffset + i], b[eb->dataOffset + i]);
        WriteFileAll(t, b);
        vfs::PakArchive a;
        CHECK(a.Mount(t, fx.secret));
        Bytes out;
        CHECK(!a.Read("scenes/a.bin", out));
        CHECK(!a.Read("scenes/b.bin", out));
    }
    // 3) TOC の書き換え（暗号文の 1 バイト・先頭・末尾）→ マウントで落ちる
    for (uint64_t off : { h.tocOffset, h.tocOffset + h.tocStoredLength / 2, h.tocOffset + h.tocStoredLength - 1 })
    {
        Bytes b = orig;
        b[off] ^= 0x01;
        CHECK(mountFails(b));
    }
    // 3b) TOC の nonce / tag の書き換え
    {
        Bytes b = orig;
        b[offsetof(vfs::PakHeader, tocNonce)] ^= 1;
        CHECK(mountFails(b));
        b = orig;
        b[offsetof(vfs::PakHeader, tocTag) + 3] ^= 1;
        CHECK(mountFails(b));
    }
    // 4) ヘッダの書き換え（salt・フラグ・エントリ数・領域の長さ）→ AAD が変わるので落ちる
    {
        for (size_t off : { offsetof(vfs::PakHeader, salt) + 5, offsetof(vfs::PakHeader, flags),
                            offsetof(vfs::PakHeader, entryCount), offsetof(vfs::PakHeader, blobRegionLength),
                            offsetof(vfs::PakHeader, reserved) })
        {
            Bytes b = orig;
            b[off] ^= 0x01;
            CHECK(mountFails(b));
        }
        // ヘッダ領域の余白（AAD の外）も 0 でなければ拒否
        Bytes b = orig;
        b[sizeof(vfs::PakHeader) + 10] = 1;
        CHECK(mountFails(b));
        // magic / 版
        b = orig; b[0] ^= 1; CHECK(mountFails(b));
        b = orig; b[offsetof(vfs::PakHeader, minReaderVersion)] = 9; CHECK(mountFails(b));   // 新しすぎる形式
    }
    // 5) 途中で切れたファイル（末尾 1 バイト・TOC の途中・半分・ヘッダだけ）と、末尾に足されたファイル
    {
        Bytes b(orig.begin(), orig.end() - 1);
        CHECK(mountFails(b));
        b.assign(orig.begin(), orig.begin() + static_cast<std::ptrdiff_t>(h.tocOffset + 10));
        CHECK(mountFails(b));
        b.assign(orig.begin(), orig.begin() + static_cast<std::ptrdiff_t>(orig.size() / 2));
        CHECK(mountFails(b));
        b.assign(orig.begin(), orig.begin() + 4096);
        CHECK(mountFails(b));
        b.assign(orig.begin(), orig.begin() + 100);
        CHECK(mountFails(b));
        b = orig; b.push_back(0);
        CHECK(mountFails(b));
    }
    // 6) 別のゲームの秘密では開けない（同じ pak・同じエンジン）
    {
        vfs::PakArchive a;
        CHECK(!a.Mount(fx.pak, MakeSecret(8)));
        vfs::PakArchive z;
        CHECK(!z.Mount(fx.pak, vfs::GameSecret{}));   // 未パッチ（全 0）の exe でも開けない
        CHECK(!a.Error().empty());
    }
    // 7) 旧形式（GMPK）の先頭を持つファイルは読まない
    {
        Bytes b(8192, 0);
        const uint32_t oldMagic = 0x4B504D47u;
        std::memcpy(b.data(), &oldMagic, 4);
        CHECK(mountFails(b));
    }
}

// ---- 原子的な書き込み -------------------------------------------------------------------
static void Test_AtomicWrite()
{
    Fixture fx("dx12_unopak_atomic");
    // 1) Finish しないまま破棄 → 最終ファイルも .tmp も残らない
    {
        const std::string p = (fx.dir / "never.unopak").string();
        {
            vfs::PakWriter w;
            CHECK(w.Open(p, fx.secret));
            CHECK(w.AddBlob("a.bin", fx.small1.data(), fx.small1.size()));
            CHECK(fs::exists(p + ".tmp"));   // 書き込み中は .tmp
        }
        CHECK(!fs::exists(p));
        CHECK(!fs::exists(p + ".tmp"));
    }
    // 2) 既存の最終ファイルは、Finish が成功するまで元のまま
    CHECK(fx.Build());
    const Bytes before = ReadFileAll(fx.pak);
    {
        vfs::PakWriter w;
        CHECK(w.Open(fx.pak, fx.secret));
        CHECK(w.AddBlob("new.bin", fx.small1.data(), 100));
        CHECK(ReadFileAll(fx.pak) == before);   // まだ置き換わっていない
        CHECK(w.Finish());
        CHECK(ReadFileAll(fx.pak) != before);
    }
    // 3) 出力の pak が開かれている（ゲーム起動中）→ 置き換えは失敗し、元は無傷、.tmp は残らない
    CHECK(fx.Build());
    const Bytes before2 = ReadFileAll(fx.pak);
    {
        vfs::PakArchive running;
        CHECK(running.Mount(fx.pak, fx.secret));   // FILE_SHARE_READ で開いたまま
        vfs::PakWriter w;
        CHECK(w.Open(fx.pak, fx.secret));
        CHECK(w.AddBlob("new.bin", fx.small1.data(), 100));
        CHECK(!w.Finish());
        CHECK(!w.Error().empty());
        CHECK(!fs::exists(fx.pak + ".tmp"));
        Bytes out;
        CHECK(running.Read("scenes/a.bin", out) && out == fx.small1);   // 動いているゲームは無傷
    }
    CHECK(ReadFileAll(fx.pak) == before2);
    // 4) 書き込み先を作れなければ Open が失敗
    {
        vfs::PakWriter w;
        CHECK(!w.Open((fx.dir / "no_such_dir" / "x.unopak").string(), fx.secret));
        CHECK(!w.Error().empty());
    }
}

// ---- ゲームごとの秘密（PE の .unogs セクション）-----------------------------------------
static void Test_GameSecretSection()
{
    // 実行中の exe にはセクションがあり、ビルド前は未パッチ（全 0・patched=false）
    bool patched = true;
    const vfs::GameSecret emb = vfs::EmbeddedGameSecret(&patched);
    CHECK(!patched);
    CHECK(emb == vfs::GameSecret{});

    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    vfs::GameSecret fromFile{};
    bool filePatched = true;
    CHECK(vfs::ReadGameSecretFromExe(exe, fromFile, filePatched));   // セクションがファイル側にもある
    CHECK(!filePatched);

    // コピーに書き込んで読み戻す（コピーは実行しない）
    const fs::path copy = fs::temp_directory_path() / "dx12_unopak_secret_copy.exe";
    std::error_code ec;
    fs::copy_file(exe, copy, fs::copy_options::overwrite_existing, ec);
    CHECK(!ec);
    vfs::GameSecret s{};
    CHECK(vfs::GenerateGameSecret(s));
    vfs::GameSecret s2{};
    CHECK(vfs::GenerateGameSecret(s2));
    CHECK(s != s2);   // ゲームごとに違う乱数
    std::string err;
    CHECK(vfs::PatchGameSecretInExe(copy, s, err));
    vfs::GameSecret back{};
    bool p2 = false;
    CHECK(vfs::ReadGameSecretFromExe(copy, back, p2));
    CHECK(p2 && back == s);
    CHECK(vfs::PatchGameSecretInExe(copy, s2, err));   // 上書きできる
    CHECK(vfs::ReadGameSecretFromExe(copy, back, p2) && back == s2);
    // PE ではないファイルには書けない
    const fs::path junk = fs::temp_directory_path() / "dx12_unopak_junk.exe";
    WriteFileAll(junk.string(), Bytes(2000, 7));
    CHECK(!vfs::PatchGameSecretInExe(junk, s, err));
    CHECK(!err.empty());
    fs::remove(copy, ec);
    fs::remove(junk, ec);
}

// ---- 設定の許可リスト（SETTINGS_ALLOWLIST.md）--------------------------------------------
static void Test_ShippedSettings()
{
    CHECK(vfs::IsShippedSettingKey("video_vsync"));
    CHECK(vfs::IsShippedSettingKey("scene_transition_dur"));
    CHECK(vfs::IsShippedSettingKey("feature_dlss"));
    CHECK(!vfs::IsShippedSettingKey("quality_preset"));      // エディタ専用
    CHECK(!vfs::IsShippedSettingKey("git_auto_fetch"));
    CHECK(!vfs::IsShippedSettingKey("my_lua_key"));           // Lua の savePersist の名残
    CHECK(!vfs::IsShippedSettingKey("video_w"));              // プレイヤーの画面ごと＝既定は出さない
    std::map<std::string, double> m = {{"video_vsync", 1}, {"shadow_quality", 3}, {"render_scale", 0.75}};
    const Bytes packed = vfs::PackShippedSettings(m);
    std::map<std::string, double> back;
    CHECK(vfs::UnpackShippedSettings(packed, back) && back == m);
    Bytes bad = packed;
    bad[0] ^= 1;
    back.clear();
    CHECK(!vfs::UnpackShippedSettings(bad, back));
    bad = packed;
    bad.resize(bad.size() - 3);
    CHECK(!vfs::UnpackShippedSettings(bad, back));
}

// ---- vfs ファサード（ゲームモード）: Size / ReadAsync / List / 出荷設定 -------------------
static void Test_VfsFacade()
{
    Fixture fx("dx12_unopak_vfs");
    {
        vfs::PakWriter w;
        CHECK(w.Open(fx.pak, fx.secret));
        w.AddEnumFolder("audio/bgm");
        CHECK(w.AddBlob("scenes/a.json", fx.small1.data(), fx.small1.size()));
        CHECK(w.AddBlob("data/empty.bin", nullptr, 0));
        CHECK(w.AddBlob("audio/bgm/song.ogg", fx.small2.data(), 64));
        CHECK(w.AddBlob("audio/bgm/z.wav", fx.small2.data(), 65));
        const Bytes st = vfs::PackShippedSettings({{"video_vsync", 1}, {"shadow_quality", 2}});
        CHECK(w.AddBlob(vfs::kShippedSettingsEntry, st.data(), st.size()));
        const Bytes in = Str("UNIN-placeholder");
        CHECK(w.AddBlob(vfs::kShippedInputEntry, in.data(), in.size()));
        CHECK(w.Finish());
    }
    CHECK(!vfs::MountPak(fx.pak, MakeSecret(99)));   // 別のゲーム
    CHECK(!vfs::LastMountError().empty());
    CHECK(!vfs::InGameMode());
    CHECK(vfs::MountPak(fx.pak, fx.secret));
    CHECK(vfs::LastMountError().empty());

    uint64_t sz = 0;
    CHECK(vfs::Size("scenes/a.json", sz) && sz == fx.small1.size());
    CHECK(vfs::Size("DATA/Empty.bin", sz) && sz == 0);
    CHECK(!vfs::Size("nope", sz));

    // ReadAsync は ReadAsset と同じ中身。IsDone / Get / Take。
    vfs::ReadHandle h = vfs::ReadAsync("scenes/a.json");
    CHECK(h.Valid());
    CHECK(h.Get() == fx.small1);   // 待つ
    CHECK(h.IsDone());
    CHECK(h.Take() == fx.small1);
    CHECK(h.Take().empty());       // 2 回目は空
    vfs::ReadHandle none = vfs::ReadAsync("no/such");
    CHECK(none.Get().empty());
    CHECK(vfs::ReadHandle{}.IsDone());
    std::vector<vfs::ReadHandle> many;
    for (int i = 0; i < 16; ++i) many.push_back(vfs::ReadAsync("scenes/a.json"));
    for (auto& m : many) CHECK(m.Get() == fx.small1);

    std::vector<std::string> list;
    CHECK(vfs::List("audio/bgm", list) && list.size() == 2 && list[0] == "audio/bgm/song.ogg");
    CHECK(!vfs::List("audio/other", list));

    std::map<std::string, double> shipped;
    CHECK(vfs::ReadShippedSettings(shipped));
    CHECK(shipped.size() == 2 && shipped["video_vsync"] == 1 && shipped["shadow_quality"] == 2);
    CHECK(!vfs::ReadShippedInputBindings().empty());

    vfs::Unmount();
    CHECK(!vfs::InGameMode());
    std::map<std::string, double> none2;
    CHECK(!vfs::ReadShippedSettings(none2));   // ゲームモードでなければ false
}

int main()
{
    Test_HkdfVectors();
    Test_Format();
    Test_Tamper();
    Test_AtomicWrite();
    Test_GameSecretSection();
    Test_ShippedSettings();
    Test_VfsFacade();
    std::printf("Unopak: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
