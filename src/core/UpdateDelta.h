#pragma once

// ===========================================================================
// 差分更新・分割ダウンロードの純ロジック（Updater.cpp と tests/update_delta_test.cpp が使う。ネットワーク・Logger 非依存）
//
//   ・SHA-256（自前。BCrypt に依存しない＝どの環境のテストでも同じ値）
//   ・リリースに添付する「ファイル一覧」（<zip名から .zip を除いた名前>.manifest.txt）の読み書き: パス・サイズ・sha256
//   ・手元のインストール先との差分（変わったファイルだけを落とす / 同じものは触らない）
//   ・zip の中央ディレクトリの読み取りと、Deflate の展開（Range 要求で zip の必要な部分だけ取り、自分で展開する）
//   ・Range 要求の分割（チャンク）と、途中からの再開の記録
//
// 安全の考え方: 展開した 1 ファイルずつを、一覧の sha256 とサイズで必ず確かめる（一覧自体は SHA256SUMS で確かめる）。
// 1 つでも合わなければ呼び出し側は差分をあきらめて zip 全体の取得へ戻る。→ docs/UPDATE_INTEGRITY.md
// ===========================================================================

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace dx12e::updatedelta
{

// ---------------------------------------------------------------- SHA-256
class Sha256
{
public:
    Sha256();
    void        Update(const void* data, size_t len);
    std::string FinalHex();   // 小文字 16 進 64 桁。呼んだあとは使えない

private:
    void     Block(const uint8_t* p);
    uint32_t h_[8];
    uint8_t  buf_[64];
    size_t   bufLen_ = 0;
    uint64_t total_  = 0;
};

std::string Sha256Hex(const void* data, size_t len);
// ファイルの sha256。読めなければ空。sizeOut があればファイルの大きさを返す。
std::string Sha256File(const std::filesystem::path& p, uint64_t* sizeOut = nullptr);

// ---------------------------------------------------------------- ファイル一覧（manifest）
struct FileEntry
{
    std::string path;     // インストール先からの相対パス（'/' 区切り・UTF-8）
    uint64_t    size = 0;
    std::string sha256;   // 小文字 16 進 64 桁
};

struct Manifest
{
    std::string            zipName;          // 例 dx12-engine-v3.9.0.zip
    uint64_t               zipSize = 0;
    std::string            zipSha256;
    std::vector<FileEntry> files;
};

// 形式（UTF-8・LF）:
//   #uno-update-manifest 1
//   zip-name <名前>
//   zip-size <バイト数>
//   zip-sha256 <16 進>
//   file <sha256> <サイズ> <相対パス>        ← パスは行末まで（空白を含んでよい）
// 不正（版が違う・パスが安全でない・更新の管理場所を指す・重複・sha256 の形式が違う・zip 情報が無い）なら false と理由。
bool        ParseManifest(const std::string& text, Manifest& out, std::string& err);
std::string SerializeManifest(const Manifest& m);

// ---------------------------------------------------------------- 差分
struct DiffResult
{
    std::vector<FileEntry>   need;        // 手元に無い / 内容が違う（落とす・置き換える）
    std::vector<std::string> same;        // 手元と同じ（触らない）
    uint64_t                 needBytes = 0;   // need の展開後の合計
};

// 一覧と installDir を比べる。大きさが違えばハッシュを取らずに「違う」とする。
DiffResult DiffAgainstInstall(const Manifest& m, const std::filesystem::path& installDir);

// 展開済みの新版 srcDir のうち、installDir の同じパスと内容（大きさと sha256）が同じものを srcDir から消し、そのパス一覧を返す
// （robocopy が同じファイルを上書きして、旧版の退避・ウイルス対策ソフトの再検査を増やさないため）。
std::vector<std::string> PruneUnchanged(const std::filesystem::path& srcDir, const std::filesystem::path& installDir);

// ---------------------------------------------------------------- zip（中央ディレクトリ）
struct EocdInfo
{
    uint64_t cdOffset = 0;
    uint64_t cdSize   = 0;
    uint32_t count    = 0;
};

// 末尾の n バイトから End of Central Directory を探す。zip64 の印（0xFFFFFFFF / 0xFFFF）なら false（呼び出し側は全体取得へ）。
bool FindEocd(const uint8_t* tail, size_t n, EocdInfo& out);

struct ZipEntry
{
    std::string name;            // '\' は '/' にして返す
    uint16_t    method = 0;      // 0 = 無圧縮 / 8 = Deflate
    uint16_t    flags  = 0;
    uint32_t    crc32  = 0;
    uint64_t    compSize = 0;
    uint64_t    size     = 0;
    uint64_t    localOffset = 0;
};

bool ParseCentralDirectory(const uint8_t* data, size_t n, uint32_t count, std::vector<ZipEntry>& out, std::string& err);

// ローカルヘッダ（先頭 data）の大きさ（30 + 名前 + extra）。署名が違う・足りなければ 0。
size_t LocalHeaderSize(const uint8_t* data, size_t n);

// 1 エントリを取るのに要る範囲 [localOffset, 終端)。ローカルヘッダの extra が中央側と違っても足りるよう、余裕を足す。
struct ByteRange
{
    uint64_t offset = 0;
    uint64_t length = 0;
    uint64_t End() const { return offset + length; }
};
ByteRange EntryFetchRange(const ZipEntry& e, uint64_t zipSize);

// 生の Deflate（RFC 1951）の展開。expectedSize と違う大きさになったら失敗（炸裂防止のため上限もそれで決める）。
bool Inflate(const uint8_t* in, size_t inLen, std::vector<uint8_t>& out, size_t expectedSize);

// 1 エントリ分のバイト列（ローカルヘッダから始まる）から、展開後の中身を取り出す。method 0 / 8 のみ。
// 大きさと CRC-32 を確かめる（sha256 の確認は呼び出し側）。
bool ExtractEntry(const ZipEntry& e, const uint8_t* block, size_t blockLen, std::vector<uint8_t>& out, std::string& err);

uint32_t Crc32(const void* data, size_t len);

// ---------------------------------------------------------------- Range 要求の分割
// [0, total) を chunk バイトずつ（最後は端数）に分ける。
std::vector<ByteRange> PlanChunks(uint64_t total, uint64_t chunk);

// 近い範囲をまとめる（隣との隙間が maxGap 以下で、まとめた長さが maxLen を超えない間）。入力の順は問わない。
// 各結果に、まとめた元の範囲の番号（入力の添字）を返す。
struct RangeGroup
{
    ByteRange             range;
    std::vector<size_t>   members;   // 入力の添字
};
std::vector<RangeGroup> CoalesceRanges(const std::vector<ByteRange>& in, uint64_t maxGap, uint64_t maxLen);

// "bytes 100-199/1000" → start/end/total。"bytes */1000" や形式違いは false。
bool ParseContentRange(const std::string& header, uint64_t& start, uint64_t& end, uint64_t& total);
std::string RangeHeaderValue(uint64_t offset, uint64_t length);   // "bytes=100-199"

// ---------------------------------------------------------------- 途中からの再開
// チャンクごとの完了の記録。ファイルは <部分ファイル>.state。鍵（URL のパス + zip の sha256 など）と大きさ・チャンク長が
// 一致しなければ読み捨てる（別の版の途中のファイルへ続けない）。
class ChunkProgress
{
public:
    ChunkProgress() = default;
    ChunkProgress(uint64_t total, uint64_t chunk);

    uint64_t Total() const { return total_; }
    uint64_t Chunk() const { return chunk_; }
    size_t   Count() const { return done_.size(); }
    bool     IsDone(size_t i) const { return i < done_.size() && done_[i]; }
    void     MarkDone(size_t i) { if (i < done_.size()) done_[i] = true; }
    size_t   DoneCount() const;
    uint64_t DoneBytes() const;
    bool     AllDone() const { return DoneCount() == done_.size(); }
    ByteRange RangeOf(size_t i) const;
    std::vector<size_t> Pending() const;

    std::string Serialize(const std::string& key) const;
    // 鍵・大きさ・チャンク長が一致したときだけ復元して true。
    static bool Parse(const std::string& text, const std::string& key, uint64_t total, uint64_t chunk, ChunkProgress& out);

private:
    uint64_t          total_ = 0;
    uint64_t          chunk_ = 1;
    std::vector<bool> done_;
};

} // namespace dx12e::updatedelta
