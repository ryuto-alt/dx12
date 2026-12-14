#include "core/vfs/PakWriter.h"
#include "core/vfs/PakArchive.h"
#include "core/vfs/Compression.h"
#include "core/Logger.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace dx12e::vfs
{

namespace
{
std::wstring Utf8ToWide(const std::string& s)
{
    if (s.empty()) return std::wstring();
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

HANDLE H(void* p) { return reinterpret_cast<HANDLE>(p); }
} // namespace

PakWriter::~PakWriter()
{
    abort();
}

void PakWriter::abort()
{
    if (m_h)
    {
        CloseHandle(H(m_h));
        m_h = nullptr;
        if (!m_tmpPath.empty())
            DeleteFileW(Utf8ToWide(m_tmpPath).c_str());   // 完了しなかった .tmp は残さない
    }
    m_open = false;
}

bool PakWriter::writeAll(const void* p, std::size_t n)
{
    const auto* src = static_cast<const uint8_t*>(p);
    constexpr std::size_t kChunk = 1u << 30;
    while (n != 0)
    {
        const DWORD want = static_cast<DWORD>(n < kChunk ? n : kChunk);
        DWORD wrote = 0;
        if (!WriteFile(H(m_h), src, want, &wrote, nullptr) || wrote != want)
            return setError("書き込みに失敗しました（ディスクの空きは足りていますか）: error " + std::to_string(GetLastError()));
        src += want;
        n   -= want;
        m_pos += want;
    }
    return true;
}

bool PakWriter::padTo(uint64_t align)
{
    const uint64_t rem = m_pos % align;
    if (rem == 0) return true;
    static const uint8_t zeros[4096] = {};
    uint64_t need = align - rem;
    while (need)
    {
        const std::size_t n = static_cast<std::size_t>(std::min<uint64_t>(need, sizeof(zeros)));
        if (!writeAll(zeros, n)) return false;
        need -= n;
    }
    return true;
}

bool PakWriter::Open(const std::string& outPath, const GameSecret& secret)
{
    abort();
    m_finalPath = outPath;
    m_tmpPath   = outPath + ".tmp";
    m_entries.clear(); m_blobs.clear(); m_newNames.clear(); m_carriedEnum.clear(); m_enumFolders.clear();
    m_dedupHits = 0; m_anyCompressed = false; m_error.clear(); m_pos = 0;

    if (!RandomBytes(m_salt, sizeof(m_salt)))
        return setError("乱数を作れません");
    if (!DerivePakKeys(secret, m_salt, m_keys))
        return setError("鍵の導出に失敗しました");

    HANDLE h = CreateFileW(Utf8ToWide(m_tmpPath).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return setError(m_tmpPath + " を作成できません: error " + std::to_string(GetLastError()));
    m_h = h;
    m_open = true;
    static const uint8_t zeros[kHeaderRegion] = {};
    return writeAll(zeros, sizeof(zeros));   // ヘッダ領域（Finish で書く）
}

bool PakWriter::OpenExtending(const std::string& outPath, const std::string& basePak, const GameSecret& secret)
{
    abort();
    PakArchive base;
    if (!base.Mount(basePak, secret))
        return setError("引き継ぎ元の pak を開けません: " + base.Error());

    // salt はヘッダから読む（Mount は公開していない）
    PakHeader bh{};
    {
        std::ifstream in(std::filesystem::path(Utf8ToWide(basePak)), std::ios::binary);
        in.read(reinterpret_cast<char*>(&bh), sizeof(bh));
        if (!in) return setError("引き継ぎ元のヘッダを読めません");
    }

    m_finalPath = outPath;
    m_tmpPath   = outPath + ".tmp";
    m_entries.clear(); m_blobs.clear(); m_newNames.clear(); m_carriedEnum.clear(); m_enumFolders.clear();
    m_dedupHits = 0; m_error.clear(); m_pos = 0;
    m_anyCompressed = (bh.flags & kHeaderAnyCompressed) != 0;
    std::memcpy(m_salt, bh.salt, sizeof(m_salt));
    if (!DerivePakKeys(secret, m_salt, m_keys))
        return setError("鍵の導出に失敗しました");

    HANDLE h = CreateFileW(Utf8ToWide(m_tmpPath).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return setError(m_tmpPath + " を作成できません: error " + std::to_string(GetLastError()));
    m_h = h;
    m_open = true;
    static const uint8_t zeros[kHeaderRegion] = {};
    if (!writeAll(zeros, sizeof(zeros))) return false;

    // blob 領域をそのままコピー（暗号文のまま。復号も暗号化もしない）
    {
        HANDLE in = CreateFileW(Utf8ToWide(basePak).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (in == INVALID_HANDLE_VALUE) return setError("引き継ぎ元を読み込み用に開けません");
        LARGE_INTEGER pos; pos.QuadPart = static_cast<LONGLONG>(bh.blobRegionOffset);
        SetFilePointerEx(in, pos, nullptr, FILE_BEGIN);
        std::vector<uint8_t> buf(8u << 20);
        uint64_t left = bh.blobRegionLength;
        bool ok = true;
        while (left && ok)
        {
            const DWORD want = static_cast<DWORD>(std::min<uint64_t>(left, buf.size()));
            DWORD got = 0;
            if (!ReadFile(in, buf.data(), want, &got, nullptr) || got != want) { ok = false; break; }
            ok = writeAll(buf.data(), want);
            left -= want;
        }
        CloseHandle(in);
        if (!ok) return m_error.empty() ? setError("blob 領域のコピーに失敗しました") : false;
    }

    for (const PakEntry& e : base.Entries())
    {
        m_entries[e.pathHash] = e;
        if (!(e.flags & kEntryEmpty))
        {
            BlobRef r{e.dataOffset, e.storedSize, e.flags, {}, {}};
            std::memcpy(r.nonce, e.nonce, 12);
            std::memcpy(r.tag, e.tag, 16);
            m_blobs.emplace(std::string(reinterpret_cast<const char*>(e.contentHash), kHashLen), r);
        }
    }
    for (const auto& [folder, names] : base.EnumTable())
    {
        m_enumFolders.insert(folder);
        m_carriedEnum[folder].insert(names.begin(), names.end());
    }
    return true;
}

void PakWriter::AddEnumFolder(const std::string& folder)
{
    std::string f = Normalize(folder);
    while (!f.empty() && f.back() == '/') f.pop_back();
    if (!f.empty()) m_enumFolders.insert(f);
}

bool PakWriter::AddFile(const std::string& srcAbs, const std::string& relPath)
{
    std::ifstream in(srcAbs, std::ios::binary | std::ios::ate);
    if (!in.is_open())
        return setError("開けません: " + srcAbs);
    const std::streamoff size = in.tellg();
    if (size < 0)
        return setError("サイズを取得できません: " + srcAbs);
    std::vector<uint8_t> bytes(static_cast<std::size_t>(size));
    in.seekg(0);
    if (size > 0)
        in.read(reinterpret_cast<char*>(bytes.data()), size);
    if (!in)
        return setError("読み込みに失敗しました: " + srcAbs);
    in.close();
    return addEntry(relPath, bytes.data(), bytes.size());
}

bool PakWriter::AddBlob(const std::string& relPath, const uint8_t* data, std::size_t len)
{
    return addEntry(relPath, data, len);
}

bool PakWriter::addEntry(const std::string& relPath, const uint8_t* data, std::size_t len)
{
    if (!m_open)
        return setError("pak が開かれていません");

    const std::string norm = Normalize(relPath);
    const uint64_t    hash = FnvHash(norm);
    if (m_entries.count(hash))
    {
        Logger::Error("PakWriter: ハッシュ衝突または重複エントリです: '{}'", norm);
        return setError("重複またはハッシュ衝突: " + norm);
    }
    if (len >= 0xFFFFFFFFull)
        return setError("4GiB 以上のファイルは未対応です: " + norm);

    PakEntry e{};
    e.pathHash     = hash;
    e.originalSize = len;
    if (!Sha256(data, len, e.contentHash))
        return setError("SHA-256 に失敗しました: " + norm);

    if (len == 0)
    {
        e.flags = kEntryEmpty;   // blob なし（0 バイトのファイルも入れる）
    }
    else
    {
        const std::string key(reinterpret_cast<const char*>(e.contentHash), kHashLen);
        auto it = m_blobs.find(key);
        if (it != m_blobs.end())
        {
            // 同じ中身: blob を共有
            const BlobRef& r = it->second;
            e.dataOffset = r.offset; e.storedSize = r.stored; e.flags = r.flags;
            std::memcpy(e.nonce, r.nonce, 12); std::memcpy(e.tag, r.tag, 16);
            ++m_dedupHits;
        }
        else
        {
            // 1) 圧縮（縮んだときだけ）。ビルド時に焼いた BC 圧縮テクスチャ("texcache/")は圧縮しない。
            //    BC7 は XPRESS で 2〜4 割しか縮まない一方、起動時に数百枚を展開するコストの方が大きい。
            std::vector<uint8_t> compressed;
            const bool noCompress  = norm.compare(0, 9, "texcache/") == 0;
            const bool didCompress = !noCompress && XpressCompress(data, len, compressed);
            const uint8_t*    payload = didCompress ? compressed.data() : data;
            const std::size_t payLen  = didCompress ? compressed.size() : len;

            // 2) 暗号化（AAD = 中身の SHA-256）
            if (!RandomBytes(e.nonce, sizeof(e.nonce)))
                return setError("乱数を作れません");
            AesGcmKey key2;
            if (!key2.Create(m_keys.blob.data()))
                return setError("鍵の作成に失敗しました");
            std::vector<uint8_t> cipher(payLen);
            if (!key2.Encrypt(payload, payLen, e.nonce, e.contentHash, sizeof(e.contentHash), e.tag, cipher.data()))
            {
                Logger::Error("PakWriter: '{}' の暗号化に失敗しました", norm);
                return setError("暗号化に失敗: " + norm);
            }

            // 3) 境界（64KB 以上は 4KB、未満は 16B）
            if (!padTo(payLen >= kBigBlobBytes ? kBigBlobAlign : kSmallBlobAlign))
                return false;

            e.dataOffset = m_pos;
            e.storedSize = payLen;
            e.flags      = didCompress ? kEntryCompressed : 0;
            if (!writeAll(cipher.data(), cipher.size()))
                return false;
            if (didCompress) m_anyCompressed = true;

            BlobRef r{e.dataOffset, e.storedSize, e.flags, {}, {}};
            std::memcpy(r.nonce, e.nonce, 12); std::memcpy(r.tag, e.tag, 16);
            m_blobs.emplace(key, r);
        }
    }

    m_entries[hash] = e;
    {
        // 列挙表には元の大文字小文字のパスを残す（getBGMList の表示名に使う。引くときは Normalize されるので影響しない）
        std::string orig = relPath;
        for (char& c : orig) if (c == '\\') c = '/';
        m_newNames.emplace_back(norm, std::move(orig));
    }
    return true;
}

bool PakWriter::Finish()
{
    if (!m_open)
        return setError("pak が開かれていません");

    if (!padTo(kSmallBlobAlign)) { abort(); return false; }
    const uint64_t tocOffset = m_pos;

    // 列挙表
    std::vector<uint8_t> enumBytes;
    auto put32 = [&](uint32_t v) { const auto* p = reinterpret_cast<const uint8_t*>(&v); enumBytes.insert(enumBytes.end(), p, p + 4); };
    auto putStr = [&](const std::string& s) { put32(static_cast<uint32_t>(s.size())); enumBytes.insert(enumBytes.end(), s.begin(), s.end()); };
    for (const std::string& folder : m_enumFolders)
    {
        std::set<std::string> names;
        auto c = m_carriedEnum.find(folder);
        if (c != m_carriedEnum.end()) names = c->second;
        const std::string prefix = folder + "/";
        for (const auto& [norm, orig] : m_newNames)
            if (norm.compare(0, prefix.size(), prefix) == 0) names.insert(orig);
        putStr(folder);
        put32(static_cast<uint32_t>(names.size()));
        for (const std::string& n : names) putStr(n);
    }

    // TOC の平文
    TocHeader th{};
    th.magic = kTocMagic;
    th.entryCount = static_cast<uint32_t>(m_entries.size());
    th.enumFolderCount = static_cast<uint32_t>(m_enumFolders.size());
    th.enumBytes = enumBytes.size();
    std::vector<uint8_t> toc(sizeof(TocHeader) + m_entries.size() * sizeof(PakEntry) + enumBytes.size());
    std::memcpy(toc.data(), &th, sizeof(th));
    {
        uint8_t* p = toc.data() + sizeof(TocHeader);
        for (const auto& [h, e] : m_entries) { std::memcpy(p, &e, sizeof(PakEntry)); p += sizeof(PakEntry); }
        if (!enumBytes.empty()) std::memcpy(p, enumBytes.data(), enumBytes.size());
    }

    // ヘッダ（AAD になる前半を先に確定してから TOC を暗号化）
    std::vector<uint8_t> head(kHeaderRegion, 0);
    PakHeader hd{};
    hd.magic            = kPakMagic;
    hd.formatVersion    = kPakFormatVersion;
    hd.minReaderVersion = kPakMinReaderVersion;
    hd.flags            = m_anyCompressed ? kHeaderAnyCompressed : 0u;
    hd.headerSize       = sizeof(PakHeader);
    std::memcpy(hd.salt, m_salt, sizeof(m_salt));
    hd.blobRegionOffset = kHeaderRegion;
    hd.blobRegionLength = tocOffset - kHeaderRegion;
    hd.tocOffset        = tocOffset;
    hd.tocStoredLength  = toc.size();
    hd.fileLength       = tocOffset + toc.size();
    hd.entryCount       = th.entryCount;
    if (!RandomBytes(hd.tocNonce, sizeof(hd.tocNonce))) { setError("乱数を作れません"); abort(); return false; }
    std::vector<uint8_t> tocCipher(toc.size());
    {
        AesGcmKey key;
        if (!key.Create(m_keys.toc.data())
            || !key.Encrypt(toc.data(), toc.size(), hd.tocNonce, reinterpret_cast<const uint8_t*>(&hd), kHeaderAadLen,
                            hd.tocTag, tocCipher.data()))
        { setError("TOC の暗号化に失敗しました"); abort(); return false; }
    }
    std::memcpy(head.data(), &hd, sizeof(hd));

    if (!writeAll(tocCipher.data(), tocCipher.size())) { abort(); return false; }
    {
        LARGE_INTEGER z{};
        if (!SetFilePointerEx(H(m_h), z, nullptr, FILE_BEGIN)) { setError("シークに失敗しました"); abort(); return false; }
        const uint64_t keepPos = m_pos;
        if (!writeAll(head.data(), head.size())) { abort(); return false; }
        m_pos = keepPos;
    }
    if (!FlushFileBuffers(H(m_h)))
    {
        setError("FlushFileBuffers に失敗しました: error " + std::to_string(GetLastError()));
        abort();
        return false;
    }
    CloseHandle(H(m_h));
    m_h = nullptr;
    m_open = false;

    // 原子的に置き換える（同じボリューム内の rename。WRITE_THROUGH で完了を待つ）
    const std::wstring wtmp = Utf8ToWide(m_tmpPath), wfin = Utf8ToWide(m_finalPath);
    if (!MoveFileExW(wtmp.c_str(), wfin.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
        const DWORD ec = GetLastError();
        DeleteFileW(wtmp.c_str());
        m_tmpPath.clear();
        if (ec == ERROR_SHARING_VIOLATION || ec == ERROR_ACCESS_DENIED)
            return setError("出力先の " + m_finalPath + " を置き換えられません。使用中の可能性があります（ゲームの起動中・読み取り専用・権限なし）。error "
                            + std::to_string(ec));
        return setError("出力ファイルの置き換えに失敗しました: error " + std::to_string(ec));
    }
    m_tmpPath.clear();
    SecureZeroMemory(m_keys.toc.data(), m_keys.toc.size());
    SecureZeroMemory(m_keys.blob.data(), m_keys.blob.size());
    return true;
}

} // namespace dx12e::vfs
