#include "core/vfs/PakArchive.h"
#include "core/vfs/Compression.h"
#include "core/vfs/PakKeys.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstring>

namespace dx12e::vfs
{

namespace
{
std::wstring Utf8ToWide(const std::string& s)
{
    if (s.empty())
        return std::wstring();
    const int needed = MultiByteToWideChar(CP_UTF8, 0, s.data(),
                                           static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                        w.data(), needed);
    return w;
}

std::atomic<uint64_t> g_nextId{1};

// スレッドごと・マウントごとの鍵ハンドル。スレッドが終わると破棄される。
AesGcmKey* ThreadKey(uint64_t id, const Key32& key)
{
    thread_local std::unordered_map<uint64_t, AesGcmKey> cache;
    auto it = cache.find(id);
    if (it == cache.end())
    {
        if (cache.size() > 64) cache.clear();   // 古いマウント（Unmount 済み）のものが溜まらないように
        it = cache.emplace(id, AesGcmKey{}).first;
        if (!it->second.Create(key.data()))
        {
            cache.erase(it);
            return nullptr;
        }
    }
    return &it->second;
}
} // namespace

PakArchive::PakArchive() : m_id(g_nextId.fetch_add(1)) {}

PakArchive::~PakArchive()
{
    closeFile();
    SecureZeroMemory(m_blobKey.data(), m_blobKey.size());
}

void PakArchive::closeFile()
{
    if (m_handle != nullptr)
    {
        CloseHandle(reinterpret_cast<HANDLE>(m_handle));
        m_handle = nullptr;
    }
}

bool PakArchive::fail(const std::string& why)
{
    m_error = why;
    closeFile();
    m_toc.clear();
    m_enum.clear();
    m_mounted = false;
    SecureZeroMemory(m_blobKey.data(), m_blobKey.size());
    return false;
}

bool PakArchive::readAt(uint64_t offset, void* buf, std::size_t size) const
{
    // スレッドセーフ: OVERLAPPED の Offset/OffsetHigh で位置を ReadFile に渡す 1 回の呼び出しにし、
    // 共有のファイルポインタに触れない（並列の Read が互いの位置を壊さない）。ハンドルは同期のまま。
    if (m_handle == nullptr)
        return false;
    HANDLE f = reinterpret_cast<HANDLE>(m_handle);
    auto* dst = static_cast<uint8_t*>(buf);
    constexpr std::size_t kChunk = 1u << 30;   // DWORD に収まらない巨大な読み取りは 1 GiB 単位
    while (size != 0)
    {
        const DWORD want = static_cast<DWORD>(size < kChunk ? size : kChunk);
        OVERLAPPED ov{};
        ov.Offset     = static_cast<DWORD>(offset & 0xFFFFFFFFull);
        ov.OffsetHigh = static_cast<DWORD>(offset >> 32);
        DWORD got = 0;
        if (!ReadFile(f, dst, want, &got, &ov))
            return false;
        if (got != want)   // ファイル末尾をまたぐ読み取りは失敗（部分読みを成功にしない）
            return false;
        dst    += want;
        offset += want;
        size   -= want;
    }
    return true;
}

bool PakArchive::Mount(const std::string& path)
{
    return Mount(path, EmbeddedGameSecret());
}

bool PakArchive::Mount(const std::string& path, const GameSecret& secret)
{
    // 再マウント時は古いものを捨てる。
    closeFile();
    m_toc.clear();
    m_enum.clear();
    m_stats = {};
    m_error.clear();
    m_mounted = false;
    m_id = g_nextId.fetch_add(1);

    const std::wstring wpath = Utf8ToWide(path);
    HANDLE f = CreateFileW(wpath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_FLAG_RANDOM_ACCESS, nullptr);
    if (f == INVALID_HANDLE_VALUE)
        return fail("ファイルを開けません: " + path);
    m_handle = f;

    LARGE_INTEGER fsize{};
    if (!GetFileSizeEx(f, &fsize) || fsize.QuadPart < static_cast<LONGLONG>(kHeaderRegion))
        return fail("ファイルが短すぎます（途中で切れている可能性）");
    const uint64_t actualLen = static_cast<uint64_t>(fsize.QuadPart);

    std::vector<uint8_t> head(kHeaderRegion);
    if (!readAt(0, head.data(), head.size()))
        return fail("ヘッダを読めません");
    PakHeader h{};
    std::memcpy(&h, head.data(), sizeof(h));

    if (h.magic != kPakMagic)
        return fail("UNOP ではありません（旧形式の game.pak か、壊れたファイル）");
    if (h.minReaderVersion > kPakReaderVersion)
        return fail("このエンジンより新しい形式です（minReaderVersion=" + std::to_string(h.minReaderVersion) + "）");
    if (h.formatVersion < 2)
        return fail("対応していない形式の版です: " + std::to_string(h.formatVersion));
    if (h.headerSize != sizeof(PakHeader))
        return fail("ヘッダのサイズが不正です");
    // ヘッダ領域の余白は 0（認証の対象外なので、書き換えを許さないために確かめる）
    for (std::size_t i = sizeof(PakHeader); i < head.size(); ++i)
        if (head[i] != 0)
            return fail("ヘッダ領域の余白が書き換えられています");

    if (h.fileLength != actualLen)
        return fail("ファイルの長さが記録と違います（途中で切れているか、追記されています）");
    if (h.blobRegionOffset != kHeaderRegion
        || h.blobRegionLength > actualLen - kHeaderRegion
        || h.tocOffset != h.blobRegionOffset + h.blobRegionLength
        || h.tocStoredLength < sizeof(TocHeader)
        || h.tocOffset > actualLen || h.tocStoredLength != actualLen - h.tocOffset)
        return fail("領域の位置が不正です");
    if (h.tocStoredLength > (1ull << 31))
        return fail("TOC が大きすぎます");

    PakKeys keys;
    if (!DerivePakKeys(secret, h.salt, keys))
        return fail("鍵の導出に失敗しました");
    m_blobKey = keys.blob;

    // TOC を復号（AAD = ヘッダのうち tocNonce より前）。ここで鍵違い（別のゲーム）・TOC の書き換え・ヘッダの書き換えが全部落ちる。
    std::vector<uint8_t> cipher(static_cast<std::size_t>(h.tocStoredLength));
    if (!readAt(h.tocOffset, cipher.data(), cipher.size()))
        return fail("TOC を読めません");
    std::vector<uint8_t> toc(cipher.size());
    {
        AesGcmKey key;
        if (!key.Create(keys.toc.data()))
            return fail("鍵の作成に失敗しました");
        if (!key.Decrypt(cipher.data(), cipher.size(), h.tocNonce, head.data(), kHeaderAadLen, h.tocTag, toc.data()))
            return fail("TOC の認証に失敗しました（別のゲームの exe か、ファイルが書き換えられています）");
    }

    TocHeader th{};
    std::memcpy(&th, toc.data(), sizeof(th));
    if (th.magic != kTocMagic || th.entryCount != h.entryCount)
        return fail("TOC の中身が不正です");
    const uint64_t entriesBytes = static_cast<uint64_t>(th.entryCount) * sizeof(PakEntry);
    // 加算が桁あふれしないよう、先に各項を toc.size() と比べる（認証済みでも値は検証する）
    if (th.entryCount > toc.size() / sizeof(PakEntry) || th.enumBytes > toc.size()
        || sizeof(TocHeader) + entriesBytes + th.enumBytes != toc.size())
        return fail("TOC の長さが合いません");

    m_toc.resize(th.entryCount);
    if (th.entryCount != 0)
        std::memcpy(m_toc.data(), toc.data() + sizeof(TocHeader), static_cast<std::size_t>(entriesBytes));

    m_blobOffset = h.blobRegionOffset;
    m_blobLength = h.blobRegionLength;
    std::unordered_map<uint64_t, uint64_t> seenBlob;   // dataOffset -> storedSize
    PakStats st;
    st.fileLength = actualLen;
    st.entryCount = th.entryCount;
    for (uint32_t i = 0; i < th.entryCount; ++i)
    {
        const PakEntry& e = m_toc[i];
        if (i > 0 && m_toc[i - 1].pathHash >= e.pathHash)
            return fail("TOC の並びが不正です");
        if (e.originalSize >= 0xFFFFFFFFull)   // 1 エントリは 4GiB 未満（BCrypt / Xpress の 32bit 長）
            return fail("エントリのサイズが大きすぎます");
        st.totalOriginal += e.originalSize;   // 各 < 4GiB かつ件数は TOC の長さで抑えられているので桁あふれしない
        if (e.flags & kEntryEmpty)
        {
            if (e.storedSize != 0 || e.originalSize != 0)
                return fail("空エントリの値が不正です");
            ++st.emptyCount;
            continue;
        }
        if (e.dataOffset < m_blobOffset || e.dataOffset > m_blobOffset + m_blobLength
            || e.storedSize == 0 || e.storedSize > m_blobOffset + m_blobLength - e.dataOffset)
            return fail("エントリの位置が blob 領域の外です");
        if (!(e.flags & kEntryCompressed) && e.originalSize != e.storedSize)
            return fail("エントリのサイズが合いません");
        if (e.flags & kEntryCompressed) ++st.compressedCount;
        st.totalStored += e.storedSize;
        if (seenBlob.emplace(e.dataOffset, e.storedSize).second)
            st.uniqueStored += e.storedSize;
    }
    st.blobCount   = static_cast<uint32_t>(seenBlob.size());
    st.dedupSaved  = st.totalStored - st.uniqueStored;
    m_stats = st;

    // 列挙表: u32 folderLen, folder, u32 count, (u32 len, name)*
    {
        const uint8_t* p   = toc.data() + sizeof(TocHeader) + entriesBytes;
        const uint8_t* end = toc.data() + toc.size();
        auto rd32 = [&](uint32_t& v) { if (end - p < 4) return false; std::memcpy(&v, p, 4); p += 4; return true; };
        auto rdStr = [&](std::string& s) {
            uint32_t n = 0;
            if (!rd32(n) || static_cast<uint64_t>(end - p) < n) return false;
            s.assign(reinterpret_cast<const char*>(p), n);
            p += n;
            return true;
        };
        for (uint32_t i = 0; i < th.enumFolderCount; ++i)
        {
            std::string folder;
            uint32_t cnt = 0;
            if (!rdStr(folder) || !rd32(cnt))
                return fail("列挙表が不正です");
            if (static_cast<uint64_t>(cnt) * 4 > static_cast<uint64_t>(end - p))   // 各名前は最低 4 バイト（長さ）
                return fail("列挙表が不正です");
            std::vector<std::string> names(cnt);
            for (uint32_t k = 0; k < cnt; ++k)
                if (!rdStr(names[k]))
                    return fail("列挙表が不正です");
            m_enum[std::move(folder)] = std::move(names);
        }
    }

    m_mounted = true;
    return true;
}

const PakEntry* PakArchive::find(const std::string& relPath) const
{
    if (!m_mounted)
        return nullptr;
    const uint64_t hash = FnvHash(Normalize(relPath));
    const auto it = std::lower_bound(m_toc.begin(), m_toc.end(), hash,
                                     [](const PakEntry& e, uint64_t h) { return e.pathHash < h; });
    if (it == m_toc.end() || it->pathHash != hash)
        return nullptr;
    return &*it;
}

bool PakArchive::Has(const std::string& relPath) const
{
    return find(relPath) != nullptr;
}

bool PakArchive::Size(const std::string& relPath, uint64_t& outSize) const
{
    const PakEntry* e = find(relPath);
    if (!e) return false;
    outSize = e->originalSize;
    return true;
}

bool PakArchive::List(const std::string& folder, std::vector<std::string>& out) const
{
    std::string f = Normalize(folder);
    while (!f.empty() && f.back() == '/') f.pop_back();
    const auto it = m_enum.find(f);
    if (it == m_enum.end()) return false;
    out = it->second;
    return true;
}

bool PakArchive::readBlob(const PakEntry& e, std::vector<uint8_t>& out, bool wantPlainDecompressed) const
{
    out.clear();
    if (e.flags & kEntryEmpty)
        return true;
    if (e.storedSize > (0xFFFFFFFFull))   // BCrypt / Xpress の 1 回の上限（形式は u64 だが、実装は 4GiB 未満）
        return false;
    const std::size_t stored = static_cast<std::size_t>(e.storedSize);

    std::vector<uint8_t> cipher(stored);
    if (!readAt(e.dataOffset, cipher.data(), stored))
        return false;

    AesGcmKey* key = ThreadKey(m_id, m_blobKey);
    if (!key) return false;

    const bool compressed = (e.flags & kEntryCompressed) != 0;
    if (compressed && wantPlainDecompressed)
    {
        std::vector<uint8_t> plain(stored);
        if (!key->Decrypt(cipher.data(), stored, e.nonce, e.contentHash, sizeof(e.contentHash), e.tag, plain.data()))
            return false;
        return XpressDecompress(plain.data(), plain.size(), static_cast<std::size_t>(e.originalSize), out);
    }
    out.resize(stored);
    if (!key->Decrypt(cipher.data(), stored, e.nonce, e.contentHash, sizeof(e.contentHash), e.tag, out.data()))
    {
        out.clear();
        return false;
    }
    return true;
}

bool PakArchive::Read(const std::string& relPath, std::vector<uint8_t>& out) const
{
    out.clear();
    const PakEntry* e = find(relPath);
    if (!e)
        return false;
    return readBlob(*e, out, true);
}

bool PakArchive::ReadEntry(const PakEntry& e, std::vector<uint8_t>& out) const
{
    out.clear();
    if (!m_mounted) return false;
    return readBlob(e, out, true);
}

bool PakArchive::VerifyAll(std::string& err) const
{
    if (!m_mounted) { err = "マウントされていません"; return false; }
    // 1) 全エントリを復号（blob 単位で 1 回ずつ）
    std::unordered_map<uint64_t, bool> done;
    std::vector<uint8_t> tmp;
    for (const PakEntry& e : m_toc)
    {
        if (e.flags & kEntryEmpty) continue;
        if (!done.emplace(e.dataOffset, true).second) continue;
        if (!readBlob(e, tmp, /*wantPlainDecompressed=*/true))
        {
            err = "blob の認証または展開に失敗しました（pathHash=" + std::to_string(e.pathHash) + "）";
            return false;
        }
        // 展開後の中身のハッシュが TOC の contentHash と一致するか
        uint8_t h[kHashLen];
        if (!Sha256(tmp.data(), tmp.size(), h) || std::memcmp(h, e.contentHash, kHashLen) != 0)
        {
            err = "blob の中身のハッシュが TOC と違います（pathHash=" + std::to_string(e.pathHash) + "）";
            return false;
        }
    }
    // 2) blob 同士の隙間は 0
    std::vector<std::pair<uint64_t, uint64_t>> ext;   // offset, stored
    for (const PakEntry& e : m_toc)
        if (!(e.flags & kEntryEmpty)) ext.push_back({e.dataOffset, e.storedSize});
    std::sort(ext.begin(), ext.end());
    ext.erase(std::unique(ext.begin(), ext.end()), ext.end());
    uint64_t cur = m_blobOffset;
    std::vector<uint8_t> gap;
    auto checkGap = [&](uint64_t from, uint64_t to) -> bool {
        if (to <= from) return true;
        gap.resize(static_cast<std::size_t>(to - from));
        if (!readAt(from, gap.data(), gap.size())) { err = "隙間を読めません"; return false; }
        for (uint8_t b : gap) if (b != 0) { err = "blob の隙間が書き換えられています"; return false; }
        return true;
    };
    for (const auto& x : ext)
    {
        if (x.first < cur) { err = "blob が重なっています"; return false; }
        if (!checkGap(cur, x.first)) return false;
        cur = x.first + x.second;
    }
    if (!checkGap(cur, m_blobOffset + m_blobLength)) return false;
    return true;
}

} // namespace dx12e::vfs
