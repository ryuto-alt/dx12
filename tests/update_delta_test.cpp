// 差分更新・分割ダウンロードの純ロジックの単体テスト（標準ライブラリだけ）。core/UpdateDelta.*
//   sha256（既知の値・分割して渡しても同じ）/ ファイル一覧の読み書きと拒否 / 手元との差分 / zip の中央ディレクトリと Deflate /
//   Range の分割・結合・Content-Range / 途中からの再開の記録（鍵が違えば読み捨てる）/ PruneUnchanged。
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "core/UpdateDelta.h"
#include "update_delta_fixtures.h"

namespace fs = std::filesystem;
namespace ud = dx12e::updatedelta;

static int g_checks = 0, g_failures = 0;
#define CHECK(cond)                                                                                   \
    do {                                                                                              \
        ++g_checks;                                                                                   \
        if (!(cond)) { ++g_failures; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); }    \
    } while (0)

static std::vector<uint8_t> FromHex(const char* h)
{
    std::vector<uint8_t> v;
    const size_t n = std::strlen(h);
    for (size_t i = 0; i + 1 < n; i += 2)
    {
        auto d = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
        v.push_back(static_cast<uint8_t>(d(h[i]) * 16 + d(h[i + 1])));
    }
    return v;
}

static void WriteFile(const fs::path& p, const std::string& s)
{
    fs::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary);
    f << s;
}

static std::string Hex64(char c) { return std::string(64, c); }

// 狭い文字列リテラルは fs::path へ ANSI として変換される（CP932 では UTF-8 の日本語が不正になり例外）。UTF-8 として渡す。
static fs::path U(const char* utf8)
{
    return fs::path(std::u8string(reinterpret_cast<const char8_t*>(utf8)));
}

static void TestSha256()
{
    CHECK(ud::Sha256Hex("abc", 3) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(ud::Sha256Hex("", 0) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    const std::string a(1000, 'a');
    CHECK(ud::Sha256Hex(a.data(), a.size()) == "41edece42d63e8d9bf515a9ba6932e1c20cbc9f5a5d134645adb5db1b9737ea3");
    // 55 / 56 / 64 バイトはパディングの境目
    for (size_t n : {55u, 56u, 63u, 64u, 65u, 119u, 120u})
    {
        const std::string s(n, 'x');
        ud::Sha256 inc;
        for (size_t i = 0; i < n; i += 7) inc.Update(s.data() + i, std::min<size_t>(7, n - i));
        CHECK(inc.FinalHex() == ud::Sha256Hex(s.data(), s.size()));
    }
    CHECK(ud::Sha256Hex("a", 1) == "ca978112ca1bbdcafac231b39a23dc4da786eff8147c4e72b9807785afee48bb");
}

static void TestManifest()
{
    ud::Manifest m;
    m.zipName = "dx12-engine-v9.9.9.zip";
    m.zipSize = 12345;
    m.zipSha256 = Hex64('a');
    m.files.push_back({"DX12Engine.exe", 100, Hex64('b')});
    m.files.push_back({"assets/日本語 ファイル.txt", 5, Hex64('c')});
    const std::string text = ud::SerializeManifest(m);
    ud::Manifest back;
    std::string err;
    CHECK(ud::ParseManifest(text, back, err));
    CHECK(back.zipName == m.zipName && back.zipSize == 12345 && back.zipSha256 == m.zipSha256);
    CHECK(back.files.size() == 2 && back.files[1].path == "assets/日本語 ファイル.txt" && back.files[1].size == 5);
    CHECK(ud::SerializeManifest(back) == text);

    auto bad = [&](const std::string& t) { ud::Manifest x; std::string e; return !ud::ParseManifest(t, x, e) && !e.empty(); };
    const std::string head = "#uno-update-manifest 1\nzip-name a.zip\nzip-size 1\nzip-sha256 " + Hex64('a') + "\n";
    CHECK(!bad(head + "file " + Hex64('b') + " 3 ok.txt\n"));
    CHECK(bad(head + "file " + Hex64('b') + " 3 ../evil.txt\n"));             // 親へ出る
    CHECK(bad(head + "file " + Hex64('b') + " 3 /abs.txt\n"));
    CHECK(bad(head + "file " + Hex64('b') + " 3 C:/x.txt\n"));
    CHECK(bad(head + "file " + Hex64('b') + " 3 .update_backup/x\n"));        // 更新の管理場所
    CHECK(bad(head + "file " + Hex64('b') + " 3 .update_manifest.txt\n"));
    CHECK(bad(head + "file " + Hex64('b') + " 3 a.txt\nfile " + Hex64('c') + " 4 A.TXT\n"));   // 大文字小文字違いの重複
    CHECK(bad(head + "file xyz 3 a.txt\n"));                                  // sha256 の形式
    CHECK(bad(head + "file " + Hex64('b') + " -3 a.txt\n"));                  // サイズ
    CHECK(bad(head + "bogus 1\n"));                                           // 未知の行
    CHECK(bad("#uno-update-manifest 2\nzip-name a.zip\nzip-size 1\nzip-sha256 " + Hex64('a') + "\nfile " + Hex64('b') + " 3 a\n"));   // 新しすぎる版
    CHECK(bad("zip-name a.zip\n"));                                           // 先頭が無い
    CHECK(bad("#uno-update-manifest 1\nzip-name a.zip\nfile " + Hex64('b') + " 3 a\n"));   // zip の情報が足りない
    CHECK(bad("#uno-update-manifest 1\nzip-name a.zip\nzip-size 1\nzip-sha256 " + Hex64('a') + "\n"));   // 空
    // 大文字の sha256 は小文字にそろえて受ける
    {
        std::string up = head + "file ";
        for (char c : Hex64('b')) up += static_cast<char>(c - 'a' + 'A');
        up += " 3 a.txt\n";
        ud::Manifest x; std::string e;
        CHECK(ud::ParseManifest(up, x, e) && x.files[0].sha256 == Hex64('b'));
    }
}

static void TestDiffAndPrune()
{
    const fs::path root = fs::temp_directory_path() / "uno_update_delta_test";
    std::error_code ec;
    fs::remove_all(root, ec);
    const fs::path install = root / "install", staged = root / "staged";
    WriteFile(install / "same.dll", "same-content");
    WriteFile(install / "sub" / "changed.bin", "old-content");
    WriteFile(install / "sub" / "samesize.bin", "abcd");
    WriteFile(install / U("日本語") / U("同じ.txt"), "xyz");

    ud::Manifest m;
    m.zipName = "z.zip"; m.zipSize = 1; m.zipSha256 = Hex64('a');
    auto entry = [](const std::string& path, const std::string& content) {
        return ud::FileEntry{path, content.size(), ud::Sha256Hex(content.data(), content.size())};
    };
    m.files.push_back(entry("same.dll", "same-content"));
    m.files.push_back(entry("sub/changed.bin", "new-content!"));     // 内容と大きさが違う
    m.files.push_back(entry("sub/samesize.bin", "abce"));            // 大きさは同じで内容が違う
    m.files.push_back(entry("added.txt", "brand new"));              // 手元に無い
    m.files.push_back(entry("日本語/同じ.txt", "xyz"));

    const ud::DiffResult d = ud::DiffAgainstInstall(m, install);
    CHECK(d.same.size() == 2);
    CHECK(d.need.size() == 3);
    uint64_t sum = 0;
    for (const auto& e : d.need) sum += e.size;
    CHECK(d.needBytes == sum);
    bool haveSameSize = false;
    for (const auto& e : d.need) if (e.path == "sub/samesize.bin") haveSameSize = true;
    CHECK(haveSameSize);   // 大きさが同じでも、内容が違えば「変わった」

    // PruneUnchanged: 展開済みの新版から、手元と同じ物だけを外す
    WriteFile(staged / "same.dll", "same-content");
    WriteFile(staged / "sub" / "changed.bin", "new-content!");
    WriteFile(staged / "added.txt", "brand new");
    WriteFile(staged / U("日本語") / U("同じ.txt"), "xyz");
    const std::vector<std::string> same = ud::PruneUnchanged(staged, install);
    CHECK(same.size() == 2);
    CHECK(!fs::exists(staged / "same.dll"));
    CHECK(!fs::exists(staged / U("日本語") / U("同じ.txt")));
    CHECK(fs::exists(staged / "sub" / "changed.bin"));
    CHECK(fs::exists(staged / "added.txt"));
    fs::remove_all(root, ec);
}

static void TestInflateAndZip()
{
    using namespace deltafx;
    std::vector<uint8_t> out;
    // 動的ハフマン
    {
        const auto in = FromHex(kDyn);
        CHECK(ud::Inflate(in.data(), in.size(), out, kDynSize));
        CHECK(out.size() == kDynSize && ud::Sha256Hex(out.data(), out.size()) == kDynSha);
        CHECK(!ud::Inflate(in.data(), in.size(), out, kDynSize - 1));          // 期待より長い → 失敗
        CHECK(!ud::Inflate(in.data(), in.size(), out, kDynSize + 1));          // 短い → 失敗
        CHECK(!ud::Inflate(in.data(), in.size() / 2, out, kDynSize));          // 途中で切れている → 失敗
        auto bad = in;
        bad[bad.size() / 2] ^= 0x5A;
        const bool ok = ud::Inflate(bad.data(), bad.size(), out, kDynSize);
        CHECK(!ok || ud::Sha256Hex(out.data(), out.size()) != kDynSha);        // 壊れていれば、失敗か違う中身（呼び出し側が sha256 で落とす）
    }
    // 固定ハフマン / 疑似乱数（ほぼ無圧縮）/ 無圧縮ブロック
    {
        auto in = FromHex(kFixed);
        CHECK(ud::Inflate(in.data(), in.size(), out, kFixedSize) && ud::Sha256Hex(out.data(), out.size()) == kFixedSha);
        in = FromHex(kRand);
        CHECK(ud::Inflate(in.data(), in.size(), out, kRandSize) && ud::Sha256Hex(out.data(), out.size()) == kRandSha);
        in = FromHex(kStored);
        CHECK(ud::Inflate(in.data(), in.size(), out, kFixedSize) && ud::Sha256Hex(out.data(), out.size()) == kFixedSha);
        const uint8_t garbage[] = {0xFF, 0xFF, 0xFF, 0xFF};
        CHECK(!ud::Inflate(garbage, sizeof(garbage), out, 10));
        CHECK(!ud::Inflate(nullptr, 0, out, 10));
    }
    // zip
    {
        const auto zip = FromHex(kZip);
        ud::EocdInfo eo;
        CHECK(ud::FindEocd(zip.data(), zip.size(), eo));
        CHECK(eo.count == 3 && eo.cdOffset + eo.cdSize < zip.size());
        // 末尾の一部だけ渡しても見つかる（Range で末尾だけ取る使い方）。cdOffset は全体の位置のまま
        const size_t tailLen = 200;
        ud::EocdInfo eo2;
        CHECK(ud::FindEocd(zip.data() + zip.size() - tailLen, tailLen, eo2) && eo2.cdOffset == eo.cdOffset);
        CHECK(!ud::FindEocd(zip.data(), 10, eo2));

        std::vector<ud::ZipEntry> ents;
        std::string err;
        CHECK(ud::ParseCentralDirectory(zip.data() + eo.cdOffset, static_cast<size_t>(eo.cdSize), eo.count, ents, err));
        CHECK(ents.size() == 3);
        CHECK(ents[0].name == "a.txt" && ents[0].method == 8 && ents[0].size == kDynSize);
        CHECK(ents[1].name == "sub/b.bin" && ents[1].method == 0);
        CHECK(ents[2].name == "日本語/c.txt");
        std::vector<ud::ZipEntry> cut;
        CHECK(!ud::ParseCentralDirectory(zip.data() + eo.cdOffset, 10, eo.count, cut, err));

        const char* expectSha[3] = {kDynSha, kRandSha, kFixedSha};
        for (size_t i = 0; i < ents.size(); ++i)
        {
            const ud::ByteRange r = ud::EntryFetchRange(ents[i], zip.size());
            CHECK(r.offset == ents[i].localOffset && r.End() <= zip.size() && r.length > 0);
            std::vector<uint8_t> data;
            CHECK(ud::ExtractEntry(ents[i], zip.data() + r.offset, static_cast<size_t>(r.length), data, err));
            CHECK(ud::Sha256Hex(data.data(), data.size()) == expectSha[i]);
            // 範囲がデータの手前で切れていたら失敗する
            std::vector<uint8_t> data2;
            CHECK(!ud::ExtractEntry(ents[i], zip.data() + r.offset, 40, data2, err));
        }
        // 中身が壊れていたら CRC か展開で失敗
        auto broken = zip;
        const ud::ByteRange r0 = ud::EntryFetchRange(ents[1], zip.size());
        broken[static_cast<size_t>(r0.offset) + 30 + ents[1].name.size() + 10] ^= 0x01;
        std::vector<uint8_t> data3;
        CHECK(!ud::ExtractEntry(ents[1], broken.data() + r0.offset, static_cast<size_t>(r0.length), data3, err));
    }
    CHECK(ud::Crc32("123456789", 9) == 0xCBF43926u);
    // 空のファイル（圧縮データ 0 バイト）
    {
        uint8_t hdr[30] = {0x50, 0x4B, 0x03, 0x04};
        ud::ZipEntry e;
        e.name = "empty.txt"; e.method = 8; e.compSize = 0; e.size = 0; e.crc32 = 0;
        std::vector<uint8_t> o{1, 2, 3};
        std::string err;
        CHECK(ud::ExtractEntry(e, hdr, sizeof(hdr), o, err) && o.empty());
        e.crc32 = 5;
        CHECK(!ud::ExtractEntry(e, hdr, sizeof(hdr), o, err));
    }
}

static void TestRanges()
{
    // 分割 → 結合（元に戻る）
    for (uint64_t total : {0ull, 1ull, 99ull, 100ull, 101ull, 1000ull})
    {
        const auto chunks = ud::PlanChunks(total, 100);
        uint64_t pos = 0;
        for (const auto& c : chunks) { CHECK(c.offset == pos && c.length > 0 && c.length <= 100); pos += c.length; }
        CHECK(pos == total);
    }
    CHECK(ud::PlanChunks(10, 0).empty());

    // 近い範囲のまとめ
    const std::vector<ud::ByteRange> in = {{1000, 100}, {0, 100}, {150, 50}, {5000, 10}, {1100, 100}};
    const auto groups = ud::CoalesceRanges(in, 100, 10000);
    CHECK(groups.size() == 3);
    CHECK(groups[0].range.offset == 0 && groups[0].range.End() == 200 && groups[0].members.size() == 2);
    CHECK(groups[1].range.offset == 1000 && groups[1].range.End() == 1200 && groups[1].members.size() == 2);
    CHECK(groups[2].range.offset == 5000);
    // 長さの上限で分かれる
    const auto limited = ud::CoalesceRanges({{0, 100}, {100, 100}, {200, 100}}, 0, 250);
    CHECK(limited.size() == 2 && limited[0].range.length == 200 && limited[1].range.offset == 200);
    // どの入力も、どれかのグループの範囲に入っている
    for (const auto& r : in)
    {
        bool covered = false;
        for (const auto& g : groups) if (r.offset >= g.range.offset && r.End() <= g.range.End()) covered = true;
        CHECK(covered);
    }

    // 分割して取ったバイト列を結合して、元と同じになる（取得のシミュレーション）
    std::string src;
    for (int i = 0; i < 1000; ++i) src += static_cast<char>('a' + i % 26);
    std::string dst(src.size(), '\0');
    for (const auto& c : ud::PlanChunks(src.size(), 64)) std::memcpy(dst.data() + c.offset, src.data() + c.offset, static_cast<size_t>(c.length));
    CHECK(dst == src);

    uint64_t s = 0, e = 0, t = 0;
    CHECK(ud::ParseContentRange("bytes 100-199/1000", s, e, t) && s == 100 && e == 199 && t == 1000);
    CHECK(ud::ParseContentRange("bytes 0-0/147108819", s, e, t) && t == 147108819ull);
    CHECK(!ud::ParseContentRange("bytes */1000", s, e, t));
    CHECK(!ud::ParseContentRange("items 1-2/3", s, e, t));
    CHECK(!ud::ParseContentRange("bytes 5-2/10", s, e, t));
    CHECK(!ud::ParseContentRange("bytes 1-2/x", s, e, t));
    CHECK(ud::RangeHeaderValue(100, 100) == "bytes=100-199");
}

static void TestResume()
{
    ud::ChunkProgress p(1000, 100);   // 10 チャンク
    CHECK(p.Count() == 10 && p.DoneCount() == 0 && p.Pending().size() == 10);
    for (size_t i : {0u, 1u, 2u, 5u, 9u}) p.MarkDone(i);
    CHECK(p.DoneCount() == 5 && p.DoneBytes() == 500 && !p.AllDone());
    const std::string text = p.Serialize("key-1");
    ud::ChunkProgress q;
    CHECK(ud::ChunkProgress::Parse(text, "key-1", 1000, 100, q));
    CHECK(q.DoneCount() == 5 && q.IsDone(5) && q.IsDone(9) && !q.IsDone(3));
    CHECK(q.Pending() == std::vector<size_t>({3, 4, 6, 7, 8}));
    // 別の版の途中・別の大きさ・別のチャンク長は読み捨てる
    ud::ChunkProgress r;
    CHECK(!ud::ChunkProgress::Parse(text, "key-2", 1000, 100, r));
    CHECK(!ud::ChunkProgress::Parse(text, "key-1", 1001, 100, r));
    CHECK(!ud::ChunkProgress::Parse(text, "key-1", 1000, 50, r));
    CHECK(!ud::ChunkProgress::Parse("garbage", "key-1", 1000, 100, r));
    CHECK(!ud::ChunkProgress::Parse("uno-resume 1\nkey key-1\ntotal 1000\nchunk 100\ndone 99\n", "key-1", 1000, 100, r));   // 範囲外
    // 端数のチャンク
    ud::ChunkProgress odd(250, 100);
    CHECK(odd.Count() == 3 && odd.RangeOf(2).offset == 200 && odd.RangeOf(2).length == 50);
    for (size_t i = 0; i < 3; ++i) odd.MarkDone(i);
    CHECK(odd.AllDone() && odd.DoneBytes() == 250);
    // 空の完了一覧
    ud::ChunkProgress none(300, 100), none2;
    CHECK(ud::ChunkProgress::Parse(none.Serialize("k"), "k", 300, 100, none2) && none2.DoneCount() == 0);
}

int main()
{
    TestSha256();
    TestManifest();
    TestDiffAndPrune();
    TestInflateAndZip();
    TestRanges();
    TestResume();
    std::printf("UpdateDeltaTests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
