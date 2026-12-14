#include "scene/BinaryArchive.h"

#include <cmath>
#include <cstring>

#pragma warning(push)
#pragma warning(disable: 4189 4456 4458 4267 4996)
#include <nlohmann/json.hpp>
#pragma warning(pop)

namespace dx12e
{

using json = nlohmann::json;

namespace
{
constexpr uint8_t kTagNull = 0, kTagFalse = 1, kTagTrue = 2, kTagI64 = 3, kTagU64 = 4, kTagF32 = 5, kTagF64 = 6,
                  kTagStr = 7, kTagObj = 8, kTagArr = 9, kTagF32s = 10, kTagStrRaw = 11;
constexpr uint32_t kMaxCount = (1u << 21) - 1u;   // 3 バイトの varint
constexpr int kMaxDepth = 96;

inline uint64_t ZigZag(int64_t v) { return (static_cast<uint64_t>(v) << 1) ^ static_cast<uint64_t>(v >> 63); }
inline int64_t UnZigZag(uint64_t v) { return static_cast<int64_t>(v >> 1) ^ -static_cast<int64_t>(v & 1); }

bool ReadVarint(const unsigned char*& p, const unsigned char* end, uint64_t& out)
{
    uint64_t v = 0;
    for (int shift = 0; shift < 64; shift += 7)
    {
        if (p >= end) return false;
        const unsigned char b = *p++;
        v |= static_cast<uint64_t>(b & 0x7F) << shift;
        if (!(b & 0x80)) { out = v; return true; }
    }
    return false;
}
} // namespace

// ================= 書く側 =================

BinaryArchive::BinaryArchive() : m_reading(false)
{
    OpenScope(kTagObj, false);   // 根
    m_wstack.back().count = 0;
}

void BinaryArchive::WVarint(uint64_t v)
{
    while (v >= 0x80) { m_body.push_back(static_cast<char>((v & 0x7F) | 0x80)); v >>= 7; }
    m_body.push_back(static_cast<char>(v));
}

uint32_t BinaryArchive::Intern(const std::string& s)
{
    const auto it = m_stringIndex.find(s);
    if (it != m_stringIndex.end()) return it->second;
    const uint32_t id = static_cast<uint32_t>(m_strings.size());
    m_strings.push_back(s);
    m_stringIndex.emplace(s, id);
    return id;
}

void BinaryArchive::WriteKey(const char* key)
{
    if (!m_wstack.empty()) ++m_wstack.back().count;
    if (!key) return;
    // 欄の名前はほとんどが文字列リテラル。ポインタで引ける小さな直接写像の索引を置き、ハッシュと一時 std::string を避ける。
    // ★ポインタが再利用される（一時文字列の c_str など）ことがあるので、当たりでも中身を比べて確かめる。
    const size_t slot = (reinterpret_cast<uintptr_t>(key) >> 3) & (kKeyCache - 1);
    KeyCacheEntry& ce = m_keyCache[slot];
    if (ce.ptr == key && m_strings[ce.id].compare(key) == 0) { WVarint(ce.id); return; }
    const uint32_t id = Intern(key);
    ce.ptr = key; ce.id = id;
    WVarint(id);
}

void BinaryArchive::OpenScope(uint8_t tag, bool isArray)
{
    WTag(tag);
    WScope s;
    s.countPos = m_body.size();
    s.count = 0;
    s.isArray = isArray;
    m_body.append(3, '\0');
    m_wstack.push_back(s);
}

void BinaryArchive::CloseScope()
{
    if (m_wstack.empty()) return;
    const WScope s = m_wstack.back();
    m_wstack.pop_back();
    const uint32_t c = s.count > kMaxCount ? kMaxCount : s.count;
    m_body[s.countPos + 0] = static_cast<char>((c & 0x7F) | 0x80);
    m_body[s.countPos + 1] = static_cast<char>(((c >> 7) & 0x7F) | 0x80);
    m_body[s.countPos + 2] = static_cast<char>((c >> 14) & 0x7F);
}

std::string BinaryArchive::Finish()
{
    while (m_wstack.size() > 1) CloseScope();
    CloseScope();   // 根
    std::string out;
    out.reserve(m_body.size() + 64 + m_strings.size() * 12);
    out.append("UNOA", 4);
    const uint16_t ver = static_cast<uint16_t>(kVersion), res = 0;
    out.append(reinterpret_cast<const char*>(&ver), 2);
    out.append(reinterpret_cast<const char*>(&res), 2);
    auto putVar = [&out](uint64_t v) { while (v >= 0x80) { out.push_back(static_cast<char>((v & 0x7F) | 0x80)); v >>= 7; } out.push_back(static_cast<char>(v)); };
    putVar(m_strings.size());
    for (const std::string& s : m_strings) { putVar(s.size()); out.append(s); }
    out.append(m_body);
    // 次の Finish / 書き込みに備えて根を開き直す（普通は 1 回だけ呼ぶ）
    return out;
}

bool BinaryArchive::BeginObject(const char* key)
{
    if (m_reading)
    {
        const Node* n = FindChild(key);
        if (!n || n->type != kObj) return false;
        m_rstack.push_back(static_cast<uint32_t>(n - m_nodes.data()));
        return true;
    }
    WriteKey(key);
    OpenScope(kTagObj, false);
    return true;
}

bool BinaryArchive::BeginObjectAt(size_t index)
{
    if (!m_reading || m_rstack.empty()) return false;
    const Node& cur = m_nodes[m_rstack.back()];
    if (cur.type != kArr || index >= cur.count) return false;
    const uint32_t ci = static_cast<uint32_t>(cur.first + index);
    if (m_nodes[ci].type != kObj) return false;
    m_rstack.push_back(ci);
    return true;
}

void BinaryArchive::EndObject()
{
    if (m_reading) { if (m_rstack.size() > 1) m_rstack.pop_back(); }
    else if (m_wstack.size() > 1) CloseScope();
}

bool BinaryArchive::BeginArray(const char* key, size_t& count)
{
    if (m_reading)
    {
        const Node* n = FindChild(key);
        if (!n || (n->type != kArr && n->type != kF32s)) return false;
        count = n->count;
        m_rstack.push_back(static_cast<uint32_t>(n - m_nodes.data()));
        return true;
    }
    WriteKey(key);
    OpenScope(kTagArr, true);
    return true;
}

void BinaryArchive::EndArray()
{
    if (m_reading) { if (m_rstack.size() > 1) m_rstack.pop_back(); }
    else if (m_wstack.size() > 1) CloseScope();
}

void BinaryArchive::PutBool(const char* key, bool v) { WriteKey(key); WTag(v ? kTagTrue : kTagFalse); }
void BinaryArchive::PutI32(const char* key, int32_t v) { PutI64(key, v); }
void BinaryArchive::PutU32(const char* key, uint32_t v) { PutU64(key, v); }
void BinaryArchive::PutI64(const char* key, int64_t v) { WriteKey(key); WTag(kTagI64); WVarint(ZigZag(v)); }
void BinaryArchive::PutU64(const char* key, uint64_t v) { WriteKey(key); WTag(kTagU64); WVarint(v); }
void BinaryArchive::PutF32(const char* key, float v) { WriteKey(key); WTag(kTagF32); m_body.append(reinterpret_cast<const char*>(&v), 4); }
void BinaryArchive::PutF64(const char* key, double v) { WriteKey(key); WTag(kTagF64); m_body.append(reinterpret_cast<const char*>(&v), 8); }
// 文字列の値。16 桁の 16 進（エンティティ guid）のように「ほぼ全部が別の値」の文字列は表に入れず、その場に書く
// （表に入れると表が膨らむだけで共有の利点が無い）。
void BinaryArchive::WStrValue(const std::string& s)
{
    bool hex16 = s.size() == 16;
    if (hex16)
        for (char c : s)
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) { hex16 = false; break; }
    if (hex16) { WTag(kTagStrRaw); WVarint(s.size()); m_body.append(s); }
    else       { WTag(kTagStr); WVarint(Intern(s)); }
}

bool BinaryArchive::NodeStr(const Node& n, std::string& out) const
{
    if (n.type == kStr)    { out = m_rstrings[static_cast<size_t>(n.first)]; return true; }
    if (n.type == kStrRaw) { out.assign(m_data.data() + n.first, n.count); return true; }
    return false;
}

void BinaryArchive::PutStr(const char* key, const std::string& v) { WriteKey(key); WStrValue(v); }

void BinaryArchive::PutF32s(const char* key, const float* v, size_t n)
{
    WriteKey(key);
    WTag(kTagF32s);
    WVarint(n);
    m_body.append(reinterpret_cast<const char*>(v), n * 4);
}

void BinaryArchive::WJson(const json& v)
{
    // WriteKey 済みの位置へ値を書く（子の個数は各スコープが数える）
    switch (v.type())
    {
    case json::value_t::null:            WTag(kTagNull); break;
    case json::value_t::boolean:         WTag(v.get<bool>() ? kTagTrue : kTagFalse); break;
    case json::value_t::number_integer:  WTag(kTagI64); WVarint(ZigZag(v.get<int64_t>())); break;
    case json::value_t::number_unsigned: WTag(kTagU64); WVarint(v.get<uint64_t>()); break;
    case json::value_t::number_float:
    {
        const double d = v.get<double>();
        const float f = static_cast<float>(d);
        if (static_cast<double>(f) == d) { WTag(kTagF32); m_body.append(reinterpret_cast<const char*>(&f), 4); }
        else                             { WTag(kTagF64); m_body.append(reinterpret_cast<const char*>(&d), 8); }
        break;
    }
    case json::value_t::string:          WStrValue(v.get_ref<const std::string&>()); break;
    case json::value_t::array:
        OpenScope(kTagArr, true);
        for (const json& e : v) { WriteKey(nullptr); WJson(e); }
        CloseScope();
        break;
    case json::value_t::object:
        OpenScope(kTagObj, false);
        for (auto it = v.begin(); it != v.end(); ++it) { WriteKey(it.key().c_str()); WJson(it.value()); }
        CloseScope();
        break;
    default:                             WTag(kTagNull); break;   // binary / discarded
    }
}

void BinaryArchive::PutTree(const char* key, const json& v) { WriteKey(key); WJson(v); }

// ================= 読む側 =================

BinaryArchive::BinaryArchive(const void* data, size_t size) : m_reading(true)
{
    m_valid = Parse(static_cast<const unsigned char*>(data), size);
    if (!m_valid) { m_nodes.clear(); m_nodes.emplace_back(); m_nodes[0].type = kObj; }
    m_rstack.push_back(0);
}

bool BinaryArchive::Parse(const unsigned char* p, size_t n)
{
    const unsigned char* const base = p;
    const unsigned char* const end = p + n;
    if (n < 8 || std::memcmp(p, "UNOA", 4) != 0) return false;
    uint16_t ver = 0;
    std::memcpy(&ver, p + 4, 2);
    if (ver != kVersion) return false;
    m_version = ver;
    p += 8;
    uint64_t sc = 0;
    if (!ReadVarint(p, end, sc) || sc > n) return false;
    m_rstrings.reserve(static_cast<size_t>(sc));
    for (uint64_t i = 0; i < sc; ++i)
    {
        uint64_t len = 0;
        if (!ReadVarint(p, end, len) || len > static_cast<uint64_t>(end - p)) return false;
        m_rstrings.emplace_back(reinterpret_cast<const char*>(p), static_cast<size_t>(len));
        m_rindex.emplace(m_rstrings.back(), static_cast<uint32_t>(i));
        p += len;
    }
    // F32 配列の生データは m_data から読むので、全体を保持する（Node.first はこの先頭からのバイト位置）
    m_data.assign(reinterpret_cast<const char*>(base), n);
    m_nodes.emplace_back();
    // ★以降の解析は呼び出し側のバッファではなく m_data を指して行う（F32 配列の位置 = m_data 先頭からの差。
    //   呼び出し側のバッファを基準にすると、バッファが先に消えたとき読み出しが解放済みメモリを指す）
    const unsigned char* const mbase = reinterpret_cast<const unsigned char*>(m_data.data());
    const unsigned char* q = mbase + (p - base);
    const unsigned char* const mend = mbase + n;
    (void)end;
    if (!ParseValue(q, mend, 0, 0)) return false;
    if (m_nodes[0].type != kObj) return false;
    // 位置を m_data 基準へ直すため、F32 配列の first は ParseValue 側で base からの差を入れている
    return true;
}

bool BinaryArchive::ParseValue(const unsigned char*& p, const unsigned char* end, uint32_t ni, int depth)
{
    if (depth > kMaxDepth || p >= end) return false;
    const unsigned char* const base = reinterpret_cast<const unsigned char*>(m_data.data());
    const uint8_t tag = *p++;
    uint64_t v = 0;
    switch (tag)
    {
    case kTagNull:  m_nodes[ni].type = kNull;  return true;
    case kTagFalse: m_nodes[ni].type = kFalse; return true;
    case kTagTrue:  m_nodes[ni].type = kTrue;  return true;
    case kTagI64:   if (!ReadVarint(p, end, v)) return false; m_nodes[ni].type = kI64; m_nodes[ni].first = static_cast<uint64_t>(UnZigZag(v)); return true;
    case kTagU64:   if (!ReadVarint(p, end, v)) return false; m_nodes[ni].type = kU64; m_nodes[ni].first = v; return true;
    case kTagF32:
    {
        if (end - p < 4) return false;
        uint32_t bits = 0; std::memcpy(&bits, p, 4); p += 4;
        m_nodes[ni].type = kF32; m_nodes[ni].first = bits; return true;
    }
    case kTagF64:
    {
        if (end - p < 8) return false;
        uint64_t bits = 0; std::memcpy(&bits, p, 8); p += 8;
        m_nodes[ni].type = kF64; m_nodes[ni].first = bits; return true;
    }
    case kTagStr:
        if (!ReadVarint(p, end, v) || v >= m_rstrings.size()) return false;
        m_nodes[ni].type = kStr; m_nodes[ni].first = v; return true;
    case kTagStrRaw:
        if (!ReadVarint(p, end, v) || v > static_cast<uint64_t>(end - p)) return false;
        m_nodes[ni].type = kStrRaw; m_nodes[ni].count = static_cast<uint32_t>(v);
        m_nodes[ni].first = static_cast<uint64_t>(p - base);
        p += v;
        return true;
    case kTagF32s:
    {
        if (!ReadVarint(p, end, v) || v > static_cast<uint64_t>(end - p) / 4) return false;
        m_nodes[ni].type = kF32s; m_nodes[ni].count = static_cast<uint32_t>(v);
        m_nodes[ni].first = static_cast<uint64_t>(p - base);
        p += v * 4;
        return true;
    }
    case kTagObj:
    case kTagArr:
    {
        if (end - p < 3) return false;
        const uint32_t count = (p[0] & 0x7Fu) | ((p[1] & 0x7Fu) << 7) | ((p[2] & 0x7Fu) << 14);
        p += 3;
        if (count > static_cast<uint64_t>(end - p)) return false;   // 1 要素は最低 1 バイト
        const bool isObj = (tag == kTagObj);
        m_nodes[ni].type = isObj ? kObj : kArr;
        m_nodes[ni].count = count;
        const uint32_t first = static_cast<uint32_t>(m_nodes.size());
        m_nodes[ni].first = first;
        m_nodes.resize(m_nodes.size() + count);
        for (uint32_t i = 0; i < count; ++i)
        {
            if (isObj)
            {
                if (!ReadVarint(p, end, v) || v >= m_rstrings.size()) return false;
                m_nodes[first + i].key = static_cast<uint32_t>(v);
            }
            if (!ParseValue(p, end, first + i, depth + 1)) return false;
        }
        return true;
    }
    default: return false;
    }
}

const BinaryArchive::Node* BinaryArchive::FindChild(const char* key) const
{
    if (!key || m_rstack.empty()) return nullptr;
    const Node& cur = m_nodes[m_rstack.back()];
    if (cur.type != kObj) return nullptr;
    const auto it = m_rindex.find(key);
    if (it == m_rindex.end()) return nullptr;
    const uint32_t k = it->second;
    for (uint32_t i = 0; i < cur.count; ++i)
    {
        const Node& c = m_nodes[cur.first + i];
        if (c.key == k) return &c;
    }
    return nullptr;
}

bool BinaryArchive::Has(const char* key) { return FindChild(key) != nullptr; }

void BinaryArchive::Keys(std::vector<std::string>& out)
{
    out.clear();
    if (m_rstack.empty()) return;
    const Node& cur = m_nodes[m_rstack.back()];
    if (cur.type != kObj) return;
    for (uint32_t i = 0; i < cur.count; ++i) out.push_back(m_rstrings[m_nodes[cur.first + i].key]);
}

bool BinaryArchive::NumberAt(const Node* n, double& d, int64_t& i, uint64_t& u) const
{
    if (!n) return false;
    switch (n->type)
    {
    case kI64: i = static_cast<int64_t>(n->first); u = static_cast<uint64_t>(i); d = static_cast<double>(i); return true;
    case kU64: u = n->first; i = static_cast<int64_t>(u); d = static_cast<double>(u); return true;
    case kF32: { const uint32_t b = static_cast<uint32_t>(n->first); float f; std::memcpy(&f, &b, 4); d = f; i = static_cast<int64_t>(d); u = static_cast<uint64_t>(d < 0 ? 0 : d); return true; }
    case kF64: { const uint64_t b = n->first; std::memcpy(&d, &b, 8); i = static_cast<int64_t>(d); u = static_cast<uint64_t>(d < 0 ? 0 : d); return true; }
    default: return false;
    }
}

bool BinaryArchive::GetBool(const char* key, bool& out)
{
    const Node* n = FindChild(key);
    if (!n || (n->type != kTrue && n->type != kFalse)) return false;
    out = (n->type == kTrue);
    return true;
}
bool BinaryArchive::GetI32(const char* key, int32_t& out) { int64_t v; if (!GetI64(key, v)) return false; out = static_cast<int32_t>(v); return true; }
bool BinaryArchive::GetU32(const char* key, uint32_t& out) { uint64_t v; if (!GetU64(key, v)) return false; out = static_cast<uint32_t>(v); return true; }
bool BinaryArchive::GetI64(const char* key, int64_t& out)
{
    double d; int64_t i; uint64_t u;
    if (!NumberAt(FindChild(key), d, i, u)) return false;
    out = i;
    return true;
}
bool BinaryArchive::GetU64(const char* key, uint64_t& out)
{
    double d; int64_t i; uint64_t u;
    if (!NumberAt(FindChild(key), d, i, u)) return false;
    out = u;
    return true;
}
bool BinaryArchive::GetF32(const char* key, float& out)
{
    const Node* n = FindChild(key);
    if (n && n->type == kF32) { const uint32_t b = static_cast<uint32_t>(n->first); std::memcpy(&out, &b, 4); return true; }
    double d; int64_t i; uint64_t u;
    if (!NumberAt(n, d, i, u)) return false;
    out = (n->type == kI64) ? static_cast<float>(i) : (n->type == kU64) ? static_cast<float>(u) : static_cast<float>(d);
    return true;
}
bool BinaryArchive::GetF64(const char* key, double& out)
{
    double d; int64_t i; uint64_t u;
    if (!NumberAt(FindChild(key), d, i, u)) return false;
    out = d;
    return true;
}
bool BinaryArchive::GetStr(const char* key, std::string& out)
{
    const Node* n = FindChild(key);
    if (!n) return false;
    return NodeStr(*n, out);
}
bool BinaryArchive::GetF32s(const char* key, float* out, size_t cnt)
{
    const Node* n = FindChild(key);
    if (!n) return false;
    if (n->type == kF32s)
    {
        if (n->count < cnt) return false;
        std::memcpy(out, m_data.data() + n->first, cnt * 4);
        return true;
    }
    if (n->type != kArr || n->count < cnt) return false;
    float tmp[64];
    if (cnt > 64) return false;
    for (size_t i = 0; i < cnt; ++i)
    {
        const Node& c = m_nodes[n->first + i];
        double d; int64_t ii; uint64_t uu;
        if (!NumberAt(&c, d, ii, uu)) return false;
        tmp[i] = static_cast<float>(d);
    }
    std::memcpy(out, tmp, cnt * 4);
    return true;
}
bool BinaryArchive::GetStrAt(size_t index, std::string& out)
{
    if (!m_reading || m_rstack.empty()) return false;
    const Node& cur = m_nodes[m_rstack.back()];
    if (cur.type != kArr || index >= cur.count) return false;
    const Node& c = m_nodes[cur.first + index];
    return NodeStr(c, out);
}

bool BinaryArchive::NodeToJson(uint32_t idx, json& out) const
{
    const Node& n = m_nodes[idx];
    switch (n.type)
    {
    case kNull:  out = json(); return true;
    case kFalse: out = false; return true;
    case kTrue:  out = true; return true;
    case kI64:   out = static_cast<int64_t>(n.first); return true;
    case kU64:   out = static_cast<uint64_t>(n.first); return true;
    case kF32:   { const uint32_t b = static_cast<uint32_t>(n.first); float f; std::memcpy(&f, &b, 4); out = static_cast<double>(f); return true; }
    case kF64:   { const uint64_t b = n.first; double d; std::memcpy(&d, &b, 8); out = d; return true; }
    case kStr:
    case kStrRaw: { std::string s; NodeStr(n, s); out = std::move(s); return true; }
    case kF32s:
    {
        out = json::array();
        for (uint32_t i = 0; i < n.count; ++i)
        {
            float f; std::memcpy(&f, m_data.data() + n.first + i * 4, 4);
            out.push_back(static_cast<double>(f));
        }
        return true;
    }
    case kArr:
        out = json::array();
        for (uint32_t i = 0; i < n.count; ++i) { json c; NodeToJson(static_cast<uint32_t>(n.first) + i, c); out.push_back(std::move(c)); }
        return true;
    case kObj:
        out = json::object();
        for (uint32_t i = 0; i < n.count; ++i)
        {
            const uint32_t ci = static_cast<uint32_t>(n.first) + i;
            json c; NodeToJson(ci, c);
            out[m_rstrings[m_nodes[ci].key]] = std::move(c);
        }
        return true;
    }
    return false;
}

bool BinaryArchive::GetTree(const char* key, json& out)
{
    const Node* n = FindChild(key);
    if (!n) return false;
    return NodeToJson(static_cast<uint32_t>(n - m_nodes.data()), out);
}

} // namespace dx12e
