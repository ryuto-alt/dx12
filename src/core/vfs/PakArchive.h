#pragma once
//
// ランタイム側のマウント済みアーカイブ（リーダ）。形式 v2（PakFormat.h）。
// Mount でヘッダ・ファイル全体の長さ・TOC（AES-256-GCM の認証つき）を検証し、TOC を RAM へ常駐させる。
// Read は normalize -> hash -> 二分探索 -> 復号（AAD = 中身のハッシュ）-> 展開。
// 鍵ハンドルと展開器はスレッドごとにキャッシュする（毎回作らない）。Read は複数スレッドから呼んでよい。
//
#include <cstdint>
#include <string>
#include <vector>
#include <array>
#include <unordered_map>

#include "core/vfs/PakFormat.h"
#include "core/vfs/Crypto.h"
#include "core/vfs/GameSecret.h"

namespace dx12e::vfs
{

struct PakStats
{
    uint64_t fileLength      = 0;
    uint32_t entryCount      = 0;
    uint32_t blobCount       = 0;    // 重複除去後の blob 数
    uint32_t emptyCount      = 0;    // 0 バイトのエントリ
    uint32_t compressedCount = 0;
    uint64_t totalOriginal   = 0;    // 全エントリの平文の合計（重複込み）
    uint64_t totalStored     = 0;    // 全エントリが見かけ上持つ blob の合計（重複込み）
    uint64_t uniqueStored    = 0;    // 実際に blob 領域へ入っている合計（重複除去後）
    uint64_t dedupSaved      = 0;    // totalStored - uniqueStored
};

class PakArchive
{
public:
    PakArchive();
    ~PakArchive();
    PakArchive(const PakArchive&)            = delete;
    PakArchive& operator=(const PakArchive&) = delete;

    // 開いて検証する。ゲームの秘密は実行中の exe に埋まっているもの（EmbeddedGameSecret）。失敗で false（理由は Error()）。
    bool Mount(const std::string& path);
    // 秘密を明示する版（テスト・ビルドの検査用。別のゲームの秘密では開けないことの確認にも使う）。
    bool Mount(const std::string& path, const GameSecret& secret);

    // relPath を normalize -> hash -> lookup し、復号 + 展開した平文を out へ。0 バイトのエントリは true で空。
    bool Read(const std::string& relPath, std::vector<uint8_t>& out) const;

    // TOC のエントリを直接読む（パス名を持たない検査用。Entries() の要素を渡す）。
    bool ReadEntry(const PakEntry& e, std::vector<uint8_t>& out) const;

    bool Has(const std::string& relPath) const;
    // 平文のバイト数（復号しない）。
    bool Size(const std::string& relPath, uint64_t& outSize) const;
    // 列挙表に載っているフォルダ（クック時に AddEnumFolder したもの）の直下・配下のファイル（正規化パス・昇順）。
    // 載っていないフォルダは false。
    bool List(const std::string& folder, std::vector<std::string>& out) const;

    const std::string& Error() const { return m_error; }
    const PakStats&    Stats() const { return m_stats; }
    const std::vector<PakEntry>& Entries() const { return m_toc; }
    bool Mounted() const { return m_mounted; }
    const std::unordered_map<std::string, std::vector<std::string>>& EnumTable() const { return m_enum; }

    // 全 blob を復号して認証タグを確かめ、blob 同士の隙間が 0 であることも確かめる。壊れていれば false（err に最初の理由）。
    bool VerifyAll(std::string& err) const;

private:
    void closeFile();
    bool readAt(uint64_t offset, void* buf, std::size_t size) const;
    const PakEntry* find(const std::string& relPath) const;
    bool readBlob(const PakEntry& e, std::vector<uint8_t>& out, bool wantPlainDecompressed) const;
    bool fail(const std::string& why);

    void*                                   m_handle = nullptr; // HANDLE（cpp 内で reinterpret_cast）
    std::vector<PakEntry>                    m_toc;              // pathHash 昇順
    std::unordered_map<std::string, std::vector<std::string>> m_enum;
    Key32                                    m_blobKey{};
    PakStats                                 m_stats;
    uint64_t                                 m_id = 0;           // スレッドごとの鍵キャッシュの識別子（マウントごとに一意）
    uint64_t                                 m_blobOffset = 0, m_blobLength = 0;
    std::string                              m_error;
    bool                                     m_mounted = false;
};

} // namespace dx12e::vfs
