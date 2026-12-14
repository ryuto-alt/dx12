#pragma once
//
// ビルド時パッカー（エディタ exe の BuildGame から呼ばれる）。形式 v2（PakFormat.h）。
//   ・blob（圧縮 -> AES-256-GCM 暗号化。AAD = 中身の SHA-256）を並べ、最後に TOC（暗号化 + 認証）とヘッダを書く。
//   ・中身の SHA-256 が同じエントリは 1 つの blob を共有する（重複除去）。0 バイトのファイルも入れる。
//   ・64KB 以上の blob は 4KB 境界、それ未満は 16B 境界。サイズは u64（ただし 1 エントリ 4GiB 未満しか書けない。後述）。
//   ・出力は <出力先>.tmp へ書き、FlushFileBuffers してから MoveFileExW（WRITE_THROUGH）で置き換える。
//     途中で失敗・中断しても、最終ファイルは前のまま（半端な pak を出荷しない）。
//   ・既存の pak の blob をそのまま引き継いで続きを書ける（OpenExtending。テクスチャの焼き込み結果の追加用。
//     全アセットを暗号化し直さずに済む。追記ではなく新しいファイルを 1 回で書く）。
//
#include <cstdint>
#include <string>
#include <vector>
#include <map>
#include <set>
#include <unordered_map>

#include "core/vfs/PakFormat.h"
#include "core/vfs/PakKeys.h"

namespace dx12e::vfs
{

class PakWriter
{
public:
    PakWriter() = default;
    ~PakWriter();
    PakWriter(const PakWriter&)            = delete;
    PakWriter& operator=(const PakWriter&) = delete;

    // outPath + ".tmp" を作り、ヘッダ領域を確保する。salt は乱数。
    bool Open(const std::string& outPath, const GameSecret& secret);

    // basePak（同じ secret で開ける v2 の pak）の blob と TOC を引き継いだ新しいファイルを outPath + ".tmp" に作る。
    // salt も同じ（鍵が同じなので blob をそのまま使える）。basePak と outPath は別のファイルにすること。
    bool OpenExtending(const std::string& outPath, const std::string& basePak, const GameSecret& secret);

    // 列挙が要るフォルダ（例 "audio/bgm"）。このフォルダの配下に入るエントリの名前を TOC の列挙表へ書く
    // （vfs::List が引く。pak はふつうパス名を持たないので、必要なフォルダだけ明示する）。AddFile より前でも後でもよい。
    void AddEnumFolder(const std::string& folder);

    // 1 ファイル追加: srcAbs を読み、圧縮・暗号化して追記し、Normalize(relPath) をキーに TOC へ記録する。
    // 戻り値は必ず確認すること（false = そのファイルは pak に入っていない。理由は Error()）。
    bool AddFile(const std::string& srcAbs, const std::string& relPath);

    // メモリ上の blob を追加（__manifest__ 等）。
    bool AddBlob(const std::string& relPath, const uint8_t* data, std::size_t len);

    // TOC・ヘッダを書き、flush して .tmp -> 本ファイルへ置き換える。
    bool Finish();

    const std::string& Error() const { return m_error; }
    uint32_t DedupHits() const { return m_dedupHits; }
    uint32_t EntryCount() const { return static_cast<uint32_t>(m_entries.size()); }

private:
    bool addEntry(const std::string& relPath, const uint8_t* data, std::size_t len);
    bool writeAll(const void* p, std::size_t n);
    bool padTo(uint64_t align);
    bool setError(const std::string& m) { m_error = m; return false; }
    void abort();

    struct BlobRef { uint64_t offset, stored; uint16_t flags; uint8_t nonce[12]; uint8_t tag[16]; };

    void*                                 m_h = nullptr;     // HANDLE
    std::string                           m_tmpPath, m_finalPath;
    std::map<uint64_t, PakEntry>          m_entries;         // pathHash 昇順
    std::unordered_map<std::string, BlobRef> m_blobs;        // contentHash(32B 生バイト) -> blob
    std::set<std::string>                 m_enumFolders;
    std::vector<std::pair<std::string, std::string>> m_newNames;   // この writer が追加したエントリの（正規化パス, 元の大文字小文字のパス）
    std::map<std::string, std::set<std::string>> m_carriedEnum;   // OpenExtending で引き継いだ列挙表
    uint8_t                               m_salt[kSaltLen] = {};
    PakKeys                               m_keys;
    uint64_t                              m_pos = 0;
    uint32_t                              m_dedupHits = 0;
    bool                                  m_anyCompressed = false;
    bool                                  m_open = false;
    std::string                           m_error;
};

} // namespace dx12e::vfs
