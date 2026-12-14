#pragma once
//
// game.unopak（形式 v2）のオンディスク構造 + 共有ユーティリティ（Normalize / FnvHash）。
// Writer（パック時）と Runtime（読み込み時）の両方がこの 1 ファイルを共有する。
// Normalize / FnvHash の不一致 = 静かな「アセットが見つからない」になるので、
// 唯一の正準実装としてここに置く（ヘッダオンリーで inline）。
//
// ファイル全体の並び（すべてリトルエンディアン）:
//   [0, 4096)                    ヘッダ（PakHeader + 0 埋め）。TOC の AAD は PakHeader の「tocNonce より前」
//   [4096, 4096+blobRegionLength) blob 領域（暗号化済みの blob を並べる。64KB 以上は 4KB 境界、未満は 16B 境界）
//   [tocOffset, +tocStoredLength) TOC（AES-256-GCM で暗号化 + 認証）。tocOffset = 4096 + blobRegionLength
//   ファイル末尾 = tocOffset + tocStoredLength = fileLength（ヘッダが持つ。短いファイルは開いた時点で弾く）
// 鍵: HKDF-SHA256( エンジン秘密 || ゲーム秘密 , salt = ヘッダの salt , info = "UNOPAK2 toc/blob" ) から TOC 用・blob 用の 2 本。
// 強さは「難読化と改ざん検知」であって DRM ではない（GameSecret.h 参照）。
//
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <cctype>

namespace dx12e::vfs
{

// 出力フォルダの pak の名前。ハードコードせず、必ずこの定数を使う。
inline constexpr const char*    kPakFileName       = "game.unopak";
inline constexpr const wchar_t* kPakFileNameW      = L"game.unopak";
// 旧形式（v1）の名前。実行時は読まない。ビルドが前回の出力から消すためだけに持つ。
inline constexpr const char*    kLegacyPakFileName = "game.pak";

// "UNOP"（リトルエンディアンの uint32）。
inline constexpr uint32_t kPakMagic            = 0x504F4E55u;
inline constexpr uint16_t kPakFormatVersion    = 2;   // この版のライターが書く版
inline constexpr uint16_t kPakMinReaderVersion = 2;   // 読み手がこれ未満なら読めない
inline constexpr uint16_t kPakReaderVersion    = 2;   // この版のリーダーが読める最大の minReaderVersion
inline constexpr uint32_t kTocMagic            = 0x32434F54u;   // "TOC2"

inline constexpr uint64_t kHeaderRegion   = 4096;     // ヘッダ領域（blob 領域の開始位置）
inline constexpr uint64_t kBigBlobBytes   = 64 * 1024;
inline constexpr uint64_t kBigBlobAlign   = 4096;
inline constexpr uint64_t kSmallBlobAlign = 16;
inline constexpr std::size_t kSaltLen     = 32;

// PakHeader::flags
inline constexpr uint32_t kHeaderAnyCompressed = 0x1;

// PakEntry::flags
inline constexpr uint16_t kEntryCompressed = 0x1;   // XPRESS_HUFF 圧縮済み
inline constexpr uint16_t kEntryEmpty      = 0x4;   // 0 バイトのファイル（blob なし）

#pragma pack(push, 1)
struct PakHeader
{
    uint32_t magic;               // 'UNOP'
    uint16_t formatVersion;       // 2
    uint16_t minReaderVersion;    // 2
    uint32_t flags;
    uint32_t headerSize;          // sizeof(PakHeader)
    uint8_t  salt[kSaltLen];      // pak ごとの乱数
    uint64_t fileLength;          // ファイル全体の長さ
    uint64_t blobRegionOffset;    // = kHeaderRegion
    uint64_t blobRegionLength;
    uint64_t tocOffset;
    uint64_t tocStoredLength;     // TOC の暗号文の長さ（= 平文の長さ）
    uint32_t entryCount;
    uint32_t reserved;
    // ---- ここまでが TOC の AAD ----
    uint8_t  tocNonce[12];
    uint8_t  tocTag[16];
};
#pragma pack(pop)
inline constexpr std::size_t kHeaderAadLen = offsetof(PakHeader, tocNonce);
static_assert(sizeof(PakHeader) <= kHeaderRegion, "PakHeader must fit in the header region");

// TOC の平文 = TocHeader + PakEntry[entryCount]（pathHash の昇順）+ 列挙表（enumBytes バイト）。
#pragma pack(push, 1)
struct TocHeader
{
    uint32_t magic;          // 'TOC2'
    uint32_t entryCount;
    uint32_t enumFolderCount;
    uint32_t reserved;
    uint64_t enumBytes;
};
struct PakEntry
{
    uint64_t pathHash;       // 正規化パスの FNV-1a 64
    uint64_t dataOffset;     // ファイル先頭からの絶対オフセット（空ファイルは 0）
    uint64_t storedSize;     // blob（暗号文）の長さ = 圧縮後の長さ
    uint64_t originalSize;   // 平文（圧縮前）の長さ
    uint16_t flags;
    uint16_t _pad0;
    uint32_t _pad1;
    uint8_t  contentHash[32];// 平文の SHA-256。blob の AAD。同じ値のエントリは 1 つの blob を共有する（重複除去）
    uint8_t  nonce[12];
    uint8_t  tag[16];
    uint32_t _pad2;
};
#pragma pack(pop)
static_assert(sizeof(PakEntry) == 104, "PakEntry layout");
static_assert(sizeof(TocHeader) == 24, "TocHeader layout");

// 正規化（唯一の正準関数）:
//   小文字化、'\\' -> '/'、"//" "/./" "x/../" を畳む、先頭 '/' を除去、先頭 "assets/" のみ除去。
//   "scripts/" はそのまま残す（スクリプトは assets/ の外に居るため）。
inline std::string Normalize(std::string_view path)
{
    std::string s(path);
    for (char& c : s)
    {
        if (c == '\\')
            c = '/';
        else
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    // "a//b" / "a/./b" / "a/b/../c" を畳む（glTF の "../textures/x.png" や fbx のテクスチャ参照が
    // モデルのフォルダ基準で "models/arch/../tex/x.png" のまま来ても、pak のキー "models/tex/x.png" に当たるように）。
    // 先頭を越える ".." は畳めないのでそのまま残す（pak に無いキー＝ミスになる。パックの外へ出る参照を通さない）。
    // 書き込み側のキーは lexically_relative の結果で ".." も "." も含まないため、既存の pak のキーは変わらない。
    {
        std::string out;
        out.reserve(s.size());
        std::size_t pos = 0;
        std::size_t depth = 0;                  // 畳める（"..", 以外の）セグメントの数
        while (pos <= s.size())
        {
            std::size_t end = s.find('/', pos);
            if (end == std::string::npos) end = s.size();
            const std::string_view seg(s.data() + pos, end - pos);
            if (seg.empty() || seg == ".")
            {
                // 空セグメント / カレント: 捨てる
            }
            else if (seg == ".." && depth > 0)
            {
                // 直前のセグメントを消す
                const std::size_t cut = out.find_last_of('/');
                out.erase(cut == std::string::npos ? 0 : cut);
                --depth;
            }
            else
            {
                if (!out.empty()) out += '/';
                out.append(seg);
                if (seg != "..") ++depth;
            }
            pos = end + 1;
        }
        s = std::move(out);
    }
    // 先頭 "assets/" のみ除去（"scripts/" は残す）
    static constexpr char kAssetsPfx[] = "assets/";
    constexpr std::size_t kAssetsPfxLen = sizeof(kAssetsPfx) - 1;
    if (s.size() >= kAssetsPfxLen && s.compare(0, kAssetsPfxLen, kAssetsPfx) == 0)
        s.erase(0, kAssetsPfxLen);
    return s;
}

// FNV-1a 64: basis 0xcbf29ce484222325, prime 0x100000001b3。
inline uint64_t FnvHash(std::string_view normalized)
{
    uint64_t h = 0xcbf29ce484222325ULL;
    for (unsigned char c : normalized)
    {
        h ^= static_cast<uint64_t>(c);
        h *= 0x100000001b3ULL;
    }
    return h;
}

} // namespace dx12e::vfs
