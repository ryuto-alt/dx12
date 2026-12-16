#include "core/UpdateDelta.h"

#include "core/UpdateIntegrity.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <set>

namespace fs = std::filesystem;
namespace ui = dx12e::updateintegrity;

namespace dx12e::updatedelta
{
namespace
{
fs::path FromUtf8(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }

std::string ToUtf8(const fs::path& p)
{
    const std::u8string u = p.generic_u8string();
    return std::string(u.begin(), u.end());
}

uint16_t Rd16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t Rd32(const uint8_t* p) { return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24); }

bool ParseU64(const std::string& s, uint64_t& out)
{
    if (s.empty() || s.size() > 19) return false;
    uint64_t v = 0;
    for (char c : s)
    {
        if (c < '0' || c > '9') return false;
        v = v * 10 + static_cast<uint64_t>(c - '0');
    }
    out = v;
    return true;
}
} // namespace

// ---------------------------------------------------------------- SHA-256
namespace
{
constexpr uint32_t kK[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
inline uint32_t Rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
} // namespace

Sha256::Sha256()
{
    static const uint32_t init[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    std::memcpy(h_, init, sizeof(h_));
    std::memset(buf_, 0, sizeof(buf_));
}

void Sha256::Block(const uint8_t* p)
{
    uint32_t w[64];
    for (int i = 0; i < 16; ++i)
        w[i] = (static_cast<uint32_t>(p[i * 4]) << 24) | (static_cast<uint32_t>(p[i * 4 + 1]) << 16) |
               (static_cast<uint32_t>(p[i * 4 + 2]) << 8) | static_cast<uint32_t>(p[i * 4 + 3]);
    for (int i = 16; i < 64; ++i)
    {
        const uint32_t s0 = Rotr(w[i - 15], 7) ^ Rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const uint32_t s1 = Rotr(w[i - 2], 17) ^ Rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h_[0], b = h_[1], c = h_[2], d = h_[3], e = h_[4], f = h_[5], g = h_[6], h = h_[7];
    for (int i = 0; i < 64; ++i)
    {
        const uint32_t S1 = Rotr(e, 6) ^ Rotr(e, 11) ^ Rotr(e, 25);
        const uint32_t ch = (e & f) ^ (~e & g);
        const uint32_t t1 = h + S1 + ch + kK[i] + w[i];
        const uint32_t S0 = Rotr(a, 2) ^ Rotr(a, 13) ^ Rotr(a, 22);
        const uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
        const uint32_t t2 = S0 + mj;
        h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    h_[0] += a; h_[1] += b; h_[2] += c; h_[3] += d; h_[4] += e; h_[5] += f; h_[6] += g; h_[7] += h;
}

void Sha256::Update(const void* data, size_t len)
{
    const uint8_t* p = static_cast<const uint8_t*>(data);
    total_ += len;
    if (bufLen_ > 0)
    {
        const size_t take = std::min(len, sizeof(buf_) - bufLen_);
        std::memcpy(buf_ + bufLen_, p, take);
        bufLen_ += take; p += take; len -= take;
        if (bufLen_ == 64) { Block(buf_); bufLen_ = 0; }
    }
    while (len >= 64) { Block(p); p += 64; len -= 64; }
    if (len > 0) { std::memcpy(buf_, p, len); bufLen_ = len; }
}

std::string Sha256::FinalHex()
{
    const uint64_t bits = total_ * 8;
    const uint8_t pad = 0x80;
    Update(&pad, 1);
    const uint8_t zero = 0;
    while (bufLen_ != 56) Update(&zero, 1);
    uint8_t lenBytes[8];
    for (int i = 0; i < 8; ++i) lenBytes[i] = static_cast<uint8_t>(bits >> (56 - 8 * i));
    Update(lenBytes, 8);
    static const char* hex = "0123456789abcdef";
    std::string out;
    for (uint32_t v : h_)
        for (int s = 28; s >= 0; s -= 4) out += hex[(v >> s) & 15];
    return out;
}

std::string Sha256Hex(const void* data, size_t len)
{
    Sha256 s;
    s.Update(data, len);
    return s.FinalHex();
}

std::string Sha256File(const fs::path& p, uint64_t* sizeOut)
{
    std::ifstream f(p, std::ios::binary);
    if (!f) return {};
    Sha256 s;
    std::vector<char> buf(1 << 20);
    uint64_t total = 0;
    while (f)
    {
        f.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        const std::streamsize n = f.gcount();
        if (n <= 0) break;
        s.Update(buf.data(), static_cast<size_t>(n));
        total += static_cast<uint64_t>(n);
    }
    if (f.bad()) return {};
    if (sizeOut) *sizeOut = total;
    return s.FinalHex();
}

// ---------------------------------------------------------------- manifest
bool ParseManifest(const std::string& text, Manifest& out, std::string& err)
{
    out = Manifest{};
    bool sawHeader = false, sawName = false, sawSize = false, sawSha = false;
    std::set<std::string> seen;
    size_t pos = 0;
    while (pos <= text.size())
    {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) nl = text.size();
        std::string line = text.substr(pos, nl - pos);
        pos = nl + 1;
        while (!line.empty() && (line.back() == '\r')) line.pop_back();
        if (line.compare(0, 3, "\xEF\xBB\xBF") == 0) line.erase(0, 3);
        if (line.empty()) continue;
        if (line[0] == '#')
        {
            if (line.rfind("#uno-update-manifest ", 0) == 0)
            {
                if (line != "#uno-update-manifest 1") { err = "一覧の版が新しすぎます"; return false; }
                sawHeader = true;
            }
            continue;
        }
        if (!sawHeader) { err = "一覧の先頭が不正です"; return false; }
        const size_t sp = line.find(' ');
        const std::string key = line.substr(0, sp);
        const std::string rest = sp == std::string::npos ? std::string() : line.substr(sp + 1);
        if (key == "zip-name") { out.zipName = rest; sawName = !rest.empty(); }
        else if (key == "zip-size") { sawSize = ParseU64(rest, out.zipSize); if (!sawSize) { err = "zip-size が不正です"; return false; } }
        else if (key == "zip-sha256") { out.zipSha256 = ui::LowerAscii(rest); sawSha = ui::IsHex64(out.zipSha256); if (!sawSha) { err = "zip-sha256 が不正です"; return false; } }
        else if (key == "file")
        {
            // file <sha256> <size> <path>
            const size_t a = rest.find(' ');
            const size_t b = a == std::string::npos ? std::string::npos : rest.find(' ', a + 1);
            if (b == std::string::npos) { err = "file の行が不正です"; return false; }
            FileEntry e;
            e.sha256 = ui::LowerAscii(rest.substr(0, a));
            if (!ui::IsHex64(e.sha256)) { err = "file の sha256 が不正です"; return false; }
            if (!ParseU64(rest.substr(a + 1, b - a - 1), e.size)) { err = "file のサイズが不正です"; return false; }
            e.path = rest.substr(b + 1);
            if (e.path != ui::NormalizeRelPath(e.path) || !ui::IsSafeRelPath(e.path) || ui::IsUpdaterPrivatePath(e.path))
            {
                err = "一覧に安全でないパスがあります: " + e.path;
                return false;
            }
            if (!seen.insert(ui::LowerAscii(e.path)).second) { err = "一覧にパスの重複があります: " + e.path; return false; }
            out.files.push_back(std::move(e));
        }
        else { err = "一覧に未知の行があります"; return false; }
    }
    if (!sawHeader || !sawName || !sawSize || !sawSha) { err = "一覧に zip の情報がありません"; return false; }
    if (out.files.empty()) { err = "一覧が空です"; return false; }
    return true;
}

std::string SerializeManifest(const Manifest& m)
{
    std::string s = "#uno-update-manifest 1\n";
    s += "zip-name " + m.zipName + "\n";
    s += "zip-size " + std::to_string(m.zipSize) + "\n";
    s += "zip-sha256 " + m.zipSha256 + "\n";
    for (const auto& f : m.files) s += "file " + f.sha256 + " " + std::to_string(f.size) + " " + f.path + "\n";
    return s;
}

// ---------------------------------------------------------------- 差分
DiffResult DiffAgainstInstall(const Manifest& m, const fs::path& installDir)
{
    DiffResult r;
    std::error_code ec;
    for (const FileEntry& e : m.files)
    {
        const fs::path local = installDir / FromUtf8(e.path);
        bool same = false;
        if (fs::is_regular_file(local, ec))
        {
            const auto sz = fs::file_size(local, ec);
            if (!ec && static_cast<uint64_t>(sz) == e.size) same = (Sha256File(local) == e.sha256);
        }
        if (same) r.same.push_back(e.path);
        else { r.need.push_back(e); r.needBytes += e.size; }
    }
    return r;
}

std::vector<std::string> PruneUnchanged(const fs::path& srcDir, const fs::path& installDir)
{
    std::vector<std::string> out;
    std::vector<fs::path> toRemove;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(srcDir, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec))
    {
        if (!it->is_regular_file(ec)) continue;
        const std::string rel = ui::NormalizeRelPath(ToUtf8(fs::relative(it->path(), srcDir, ec)));
        if (!ui::IsSafeRelPath(rel) || ui::IsUpdaterPrivatePath(rel)) continue;
        const fs::path dst = installDir / FromUtf8(rel);
        if (!fs::is_regular_file(dst, ec)) continue;
        const auto a = fs::file_size(it->path(), ec);
        const auto b = fs::file_size(dst, ec);
        if (ec || a != b) continue;
        const std::string ha = Sha256File(it->path());
        if (!ha.empty() && ha == Sha256File(dst)) { out.push_back(rel); toRemove.push_back(it->path()); }
    }
    for (const fs::path& p : toRemove) fs::remove(p, ec);
    std::sort(out.begin(), out.end());
    return out;
}

// ---------------------------------------------------------------- zip
bool FindEocd(const uint8_t* tail, size_t n, EocdInfo& out)
{
    if (n < 22) return false;
    for (size_t i = n - 22 + 1; i-- > 0;)
    {
        if (Rd32(tail + i) != 0x06054b50) continue;
        const uint16_t commentLen = Rd16(tail + i + 20);
        if (i + 22 + commentLen != n) continue;   // 末尾のコメント長と合うものだけ
        const uint16_t disk = Rd16(tail + i + 4), cdDisk = Rd16(tail + i + 6);
        const uint16_t entriesTotal = Rd16(tail + i + 10);
        const uint32_t cdSize = Rd32(tail + i + 12), cdOff = Rd32(tail + i + 16);
        if (disk != 0 || cdDisk != 0) return false;
        if (entriesTotal == 0xFFFF || cdSize == 0xFFFFFFFFu || cdOff == 0xFFFFFFFFu) return false;   // zip64
        out.cdOffset = cdOff; out.cdSize = cdSize; out.count = entriesTotal;
        return true;
    }
    return false;
}

bool ParseCentralDirectory(const uint8_t* data, size_t n, uint32_t count, std::vector<ZipEntry>& out, std::string& err)
{
    out.clear();
    size_t p = 0;
    for (uint32_t i = 0; i < count; ++i)
    {
        if (p + 46 > n || Rd32(data + p) != 0x02014b50) { err = "zip の中央ディレクトリが不正です"; return false; }
        ZipEntry e;
        e.flags = Rd16(data + p + 8);
        e.method = Rd16(data + p + 10);
        e.crc32 = Rd32(data + p + 16);
        e.compSize = Rd32(data + p + 20);
        e.size = Rd32(data + p + 24);
        const uint16_t nameLen = Rd16(data + p + 28), extraLen = Rd16(data + p + 30), commentLen = Rd16(data + p + 32);
        e.localOffset = Rd32(data + p + 42);
        if (e.compSize == 0xFFFFFFFFu || e.size == 0xFFFFFFFFu || e.localOffset == 0xFFFFFFFFu) { err = "zip64 は扱えません"; return false; }
        if (p + 46 + nameLen + extraLen + commentLen > n) { err = "zip の中央ディレクトリが途中で切れています"; return false; }
        e.name.assign(reinterpret_cast<const char*>(data + p + 46), nameLen);
        for (char& c : e.name) if (c == '\\') c = '/';
        out.push_back(std::move(e));
        p += 46 + nameLen + extraLen + commentLen;
    }
    return true;
}

size_t LocalHeaderSize(const uint8_t* data, size_t n)
{
    if (n < 30 || Rd32(data) != 0x04034b50) return 0;
    const size_t sz = 30 + static_cast<size_t>(Rd16(data + 26)) + static_cast<size_t>(Rd16(data + 28));
    return sz <= n ? sz : 0;
}

ByteRange EntryFetchRange(const ZipEntry& e, uint64_t zipSize)
{
    ByteRange r;
    r.offset = e.localOffset;
    uint64_t len = 30 + e.name.size() + 512 + e.compSize;   // 512 = ローカルヘッダの extra の余裕
    if (r.offset >= zipSize) { r.length = 0; return r; }
    if (r.offset + len > zipSize) len = zipSize - r.offset;
    r.length = len;
    return r;
}

// ---------------------------------------------------------------- Deflate（RFC 1951。puff.c と同じ考え方）
namespace
{
struct Huff
{
    uint16_t count[16];
    uint16_t symbol[320];
};

struct InflateState
{
    const uint8_t* in; size_t inLen; size_t inPos = 0;
    uint32_t bitBuf = 0; int bitCnt = 0;
    std::vector<uint8_t>* out; size_t limit;
    bool fail = false;

    int Bits(int need)
    {
        uint32_t val = bitBuf;
        while (bitCnt < need)
        {
            if (inPos >= inLen) { fail = true; return 0; }
            val |= static_cast<uint32_t>(in[inPos++]) << bitCnt;
            bitCnt += 8;
        }
        bitBuf = val >> need;
        bitCnt -= need;
        return static_cast<int>(val & ((1u << need) - 1));
    }
};

int Decode(InflateState& s, const Huff& h)
{
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= 15; ++len)
    {
        code |= s.Bits(1);
        if (s.fail) return -1;
        const int count = h.count[len];
        if (code - count < first) return h.symbol[index + (code - first)];
        index += count; first += count; first <<= 1; code <<= 1;
    }
    return -1;
}

// 長さの表から符号を作る。戻り値: 0 = 完全 / 正 = 不完全 / 負 = 過剰
int Construct(Huff& h, const short* length, int n)
{
    for (int len = 0; len <= 15; ++len) h.count[len] = 0;
    for (int sym = 0; sym < n; ++sym) ++h.count[length[sym]];
    if (h.count[0] == n) return 0;
    int left = 1;
    for (int len = 1; len <= 15; ++len)
    {
        left <<= 1;
        left -= h.count[len];
        if (left < 0) return left;
    }
    short offs[16];
    offs[1] = 0;
    for (int len = 1; len < 15; ++len) offs[len + 1] = static_cast<short>(offs[len] + h.count[len]);
    for (int sym = 0; sym < n; ++sym)
        if (length[sym] != 0) h.symbol[offs[length[sym]]++] = static_cast<uint16_t>(sym);
    return left;
}

bool Codes(InflateState& s, const Huff& lencode, const Huff& distcode)
{
    static const short lens[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const short lext[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const short dists[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static const short dext[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    for (;;)
    {
        int symbol = Decode(s, lencode);
        if (symbol < 0) return false;
        if (symbol < 256)
        {
            if (s.out->size() >= s.limit) return false;
            s.out->push_back(static_cast<uint8_t>(symbol));
        }
        else if (symbol == 256) return true;
        else
        {
            symbol -= 257;
            if (symbol >= 29) return false;
            const int len = lens[symbol] + s.Bits(lext[symbol]);
            const int ds = Decode(s, distcode);
            if (ds < 0 || ds >= 30) return false;
            const size_t dist = static_cast<size_t>(dists[ds] + s.Bits(dext[ds]));
            if (s.fail || dist > s.out->size()) return false;
            if (s.out->size() + static_cast<size_t>(len) > s.limit) return false;
            size_t from = s.out->size() - dist;
            for (int i = 0; i < len; ++i) s.out->push_back((*s.out)[from + static_cast<size_t>(i)]);
        }
        if (s.fail) return false;
    }
}

bool Stored(InflateState& s)
{
    s.bitBuf = 0; s.bitCnt = 0;
    if (s.inPos + 4 > s.inLen) return false;
    const unsigned len = static_cast<unsigned>(s.in[s.inPos] | (s.in[s.inPos + 1] << 8));
    const unsigned nlen = static_cast<unsigned>(s.in[s.inPos + 2] | (s.in[s.inPos + 3] << 8));
    s.inPos += 4;
    if (len != (~nlen & 0xFFFFu)) return false;
    if (s.inPos + len > s.inLen || s.out->size() + len > s.limit) return false;
    s.out->insert(s.out->end(), s.in + s.inPos, s.in + s.inPos + len);
    s.inPos += len;
    return true;
}

bool Fixed(InflateState& s)
{
    static Huff lencode, distcode;
    static bool built = false;
    if (!built)
    {
        short lengths[288];
        int sym = 0;
        for (; sym < 144; ++sym) lengths[sym] = 8;
        for (; sym < 256; ++sym) lengths[sym] = 9;
        for (; sym < 280; ++sym) lengths[sym] = 7;
        for (; sym < 288; ++sym) lengths[sym] = 8;
        Construct(lencode, lengths, 288);
        for (sym = 0; sym < 30; ++sym) lengths[sym] = 5;
        Construct(distcode, lengths, 30);
        built = true;
    }
    return Codes(s, lencode, distcode);
}

bool Dynamic(InflateState& s)
{
    static const short order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    const int nlen = s.Bits(5) + 257, ndist = s.Bits(5) + 1, ncode = s.Bits(4) + 4;
    if (s.fail || nlen > 286 || ndist > 30) return false;
    short lengths[320];
    int index = 0;
    for (; index < ncode; ++index) lengths[order[index]] = static_cast<short>(s.Bits(3));
    for (; index < 19; ++index) lengths[order[index]] = 0;
    Huff lencode, distcode;
    if (Construct(lencode, lengths, 19) != 0) return false;
    index = 0;
    while (index < nlen + ndist)
    {
        int symbol = Decode(s, lencode);
        if (symbol < 0) return false;
        if (symbol < 16) lengths[index++] = static_cast<short>(symbol);
        else
        {
            int len = 0, rep;
            if (symbol == 16)
            {
                if (index == 0) return false;
                len = lengths[index - 1];
                rep = 3 + s.Bits(2);
            }
            else if (symbol == 17) rep = 3 + s.Bits(3);
            else rep = 11 + s.Bits(7);
            if (s.fail || index + rep > nlen + ndist) return false;
            while (rep--) lengths[index++] = static_cast<short>(len);
        }
    }
    if (lengths[256] == 0) return false;
    int err = Construct(lencode, lengths, nlen);
    if (err != 0 && (err < 0 || nlen != lencode.count[0] + lencode.count[1])) return false;
    err = Construct(distcode, lengths + nlen, ndist);
    if (err != 0 && (err < 0 || ndist != distcode.count[0] + distcode.count[1])) return false;
    return Codes(s, lencode, distcode);
}
} // namespace

bool Inflate(const uint8_t* in, size_t inLen, std::vector<uint8_t>& out, size_t expectedSize)
{
    out.clear();
    out.reserve(expectedSize);
    InflateState s;
    s.in = in; s.inLen = inLen; s.out = &out; s.limit = expectedSize;
    int last;
    do
    {
        last = s.Bits(1);
        const int type = s.Bits(2);
        if (s.fail) return false;
        bool ok = false;
        if (type == 0) ok = Stored(s);
        else if (type == 1) ok = Fixed(s);
        else if (type == 2) ok = Dynamic(s);
        if (!ok || s.fail) return false;
    } while (!last);
    return out.size() == expectedSize;
}

uint32_t Crc32(const void* data, size_t len)
{
    static const std::array<uint32_t, 256> table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; ++i)
        {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            t[i] = c;
        }
        return t;
    }();
    uint32_t c = 0xFFFFFFFFu;
    const uint8_t* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < len; ++i) c = table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

bool ExtractEntry(const ZipEntry& e, const uint8_t* block, size_t blockLen, std::vector<uint8_t>& out, std::string& err)
{
    out.clear();
    if (e.flags & 1) { err = "暗号化された zip は扱えません"; return false; }
    const size_t hdr = LocalHeaderSize(block, blockLen);
    if (hdr == 0) { err = "zip のローカルヘッダが読めません"; return false; }
    if (e.compSize > blockLen - hdr) { err = "zip のデータが途中で切れています"; return false; }
    const uint8_t* data = block + hdr;
    if (e.size == 0 && e.compSize == 0 && (e.method == 0 || e.method == 8))
        return e.crc32 == 0 ? true : (err = "zip の CRC が合いません", false);   // 空のファイル（Compress-Archive は圧縮データ 0 バイトで書く）
    if (e.method == 0)
    {
        if (e.compSize != e.size) { err = "zip の大きさが合いません"; return false; }
        out.assign(data, data + e.compSize);
    }
    else if (e.method == 8)
    {
        if (!Inflate(data, static_cast<size_t>(e.compSize), out, static_cast<size_t>(e.size))) { err = "zip の展開に失敗しました"; return false; }
    }
    else { err = "zip の圧縮方式に対応していません"; return false; }
    if (Crc32(out.data(), out.size()) != e.crc32) { err = "zip の CRC が合いません"; return false; }
    return true;
}

// ---------------------------------------------------------------- Range
std::vector<ByteRange> PlanChunks(uint64_t total, uint64_t chunk)
{
    std::vector<ByteRange> v;
    if (chunk == 0) return v;
    for (uint64_t o = 0; o < total; o += chunk) v.push_back({o, std::min(chunk, total - o)});
    return v;
}

std::vector<RangeGroup> CoalesceRanges(const std::vector<ByteRange>& in, uint64_t maxGap, uint64_t maxLen)
{
    std::vector<size_t> idx(in.size());
    for (size_t i = 0; i < idx.size(); ++i) idx[i] = i;
    std::sort(idx.begin(), idx.end(), [&](size_t a, size_t b) { return in[a].offset < in[b].offset; });
    std::vector<RangeGroup> out;
    for (size_t i : idx)
    {
        const ByteRange& r = in[i];
        if (!out.empty())
        {
            RangeGroup& g = out.back();
            const uint64_t end = std::max(g.range.End(), r.End());
            if (r.offset <= g.range.End() + maxGap && end - g.range.offset <= maxLen)
            {
                g.range.length = end - g.range.offset;
                g.members.push_back(i);
                continue;
            }
        }
        RangeGroup g;
        g.range = r;
        g.members.push_back(i);
        out.push_back(std::move(g));
    }
    return out;
}

bool ParseContentRange(const std::string& header, uint64_t& start, uint64_t& end, uint64_t& total)
{
    if (header.rfind("bytes ", 0) != 0) return false;
    const size_t dash = header.find('-', 6);
    const size_t slash = header.find('/', 6);
    if (dash == std::string::npos || slash == std::string::npos || dash > slash) return false;
    return ParseU64(header.substr(6, dash - 6), start) && ParseU64(header.substr(dash + 1, slash - dash - 1), end) &&
           ParseU64(header.substr(slash + 1), total) && start <= end;
}

std::string RangeHeaderValue(uint64_t offset, uint64_t length)
{
    return "bytes=" + std::to_string(offset) + "-" + std::to_string(offset + (length ? length - 1 : 0));
}

// ---------------------------------------------------------------- 再開
ChunkProgress::ChunkProgress(uint64_t total, uint64_t chunk) : total_(total), chunk_(chunk ? chunk : 1)
{
    done_.assign(static_cast<size_t>((total + chunk_ - 1) / chunk_), false);
}

size_t ChunkProgress::DoneCount() const
{
    size_t n = 0;
    for (bool b : done_) n += b ? 1 : 0;
    return n;
}

ByteRange ChunkProgress::RangeOf(size_t i) const
{
    ByteRange r;
    r.offset = static_cast<uint64_t>(i) * chunk_;
    r.length = r.offset >= total_ ? 0 : std::min(chunk_, total_ - r.offset);
    return r;
}

uint64_t ChunkProgress::DoneBytes() const
{
    uint64_t n = 0;
    for (size_t i = 0; i < done_.size(); ++i) if (done_[i]) n += RangeOf(i).length;
    return n;
}

std::vector<size_t> ChunkProgress::Pending() const
{
    std::vector<size_t> v;
    for (size_t i = 0; i < done_.size(); ++i) if (!done_[i]) v.push_back(i);
    return v;
}

std::string ChunkProgress::Serialize(const std::string& key) const
{
    std::string s = "uno-resume 1\nkey " + key + "\ntotal " + std::to_string(total_) + "\nchunk " + std::to_string(chunk_) + "\ndone ";
    bool first = true;
    for (size_t i = 0; i < done_.size();)
    {
        if (!done_[i]) { ++i; continue; }
        size_t j = i;
        while (j + 1 < done_.size() && done_[j + 1]) ++j;
        if (!first) s += ',';
        first = false;
        s += std::to_string(i);
        if (j != i) s += "-" + std::to_string(j);
        i = j + 1;
    }
    s += "\n";
    return s;
}

bool ChunkProgress::Parse(const std::string& text, const std::string& key, uint64_t total, uint64_t chunk, ChunkProgress& out)
{
    std::string k, doneLine;
    uint64_t t = 0, c = 0;
    bool head = false, hasDone = false;
    size_t pos = 0;
    while (pos < text.size())
    {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) nl = text.size();
        std::string line = text.substr(pos, nl - pos);
        pos = nl + 1;
        while (!line.empty() && line.back() == '\r') line.pop_back();
        if (line == "uno-resume 1") head = true;
        else if (line.rfind("key ", 0) == 0) k = line.substr(4);
        else if (line.rfind("total ", 0) == 0) { if (!ParseU64(line.substr(6), t)) return false; }
        else if (line.rfind("chunk ", 0) == 0) { if (!ParseU64(line.substr(6), c)) return false; }
        else if (line.rfind("done ", 0) == 0 || line == "done") { doneLine = line.size() > 5 ? line.substr(5) : std::string(); hasDone = true; }
    }
    if (!head || !hasDone || k != key || t != total || c != chunk) return false;
    ChunkProgress p(total, chunk);
    size_t q = 0;
    while (q < doneLine.size())
    {
        size_t comma = doneLine.find(',', q);
        if (comma == std::string::npos) comma = doneLine.size();
        const std::string tok = doneLine.substr(q, comma - q);
        q = comma + 1;
        if (tok.empty()) continue;
        const size_t d = tok.find('-');
        uint64_t a = 0, b = 0;
        if (d == std::string::npos) { if (!ParseU64(tok, a)) return false; b = a; }
        else if (!ParseU64(tok.substr(0, d), a) || !ParseU64(tok.substr(d + 1), b) || b < a) return false;
        if (b >= p.Count()) return false;
        for (uint64_t i = a; i <= b; ++i) p.MarkDone(static_cast<size_t>(i));
    }
    out = std::move(p);
    return true;
}

} // namespace dx12e::updatedelta
