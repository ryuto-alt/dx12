#include "core/save/SaveCodec.h"

#include "core/vfs/Crypto.h"
#include "core/vfs/GameSecret.h"

#include <cmath>
#include <cstring>

namespace dx12e::save
{
using json = nlohmann::json;

namespace
{
enum : uint8_t
{
    kNull = 0, kFalse = 1, kTrue = 2, kI64 = 3, kU64 = 4, kF64 = 5, kStr = 6, kArr = 7, kObj = 8,
    kVec3 = 9, kMap = 10, kNum = 11, kBin = 12,
};

constexpr int      kMaxDepth = 128;
constexpr size_t   kHeaderLen = 4 + 2 + 2 + 4;
constexpr size_t   kMacLen = 32;
const SaveKey*     g_keyOverride = nullptr;

template <class T> void Put(std::string& out, T v) { out.append(reinterpret_cast<const char*>(&v), sizeof(v)); }
void PutStr(std::string& out, const std::string& s) { Put<uint32_t>(out, static_cast<uint32_t>(s.size())); out.append(s); }

template <class T> bool Get(std::string_view in, size_t& pos, T& v)
{
    if (in.size() - pos < sizeof(T)) return false;
    std::memcpy(&v, in.data() + pos, sizeof(T));
    pos += sizeof(T);
    return true;
}
bool GetStr(std::string_view in, size_t& pos, std::string& s)
{
    uint32_t n = 0;
    if (!Get(in, pos, n) || in.size() - pos < n) return false;
    s.assign(in.data() + pos, n);
    pos += n;
    return true;
}

bool IsNum(const json& j) { return j.is_number(); }
double AsD(const json& j) { return j.get<double>(); }

int HexVal(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;   // 小文字のみ（LuaJson::ToHex の出力形。往復で同じ文字列に戻すため）
}
bool FromHex(const std::string& h, std::string& out)
{
    if (h.size() % 2) return false;
    out.clear();
    out.reserve(h.size() / 2);
    for (size_t i = 0; i < h.size(); i += 2)
    {
        const int a = HexVal(h[i]), b = HexVal(h[i + 1]);
        if (a < 0 || b < 0) return false;
        out.push_back(static_cast<char>(a * 16 + b));
    }
    return true;
}
std::string ToHex(const std::string& s)
{
    static const char* kHex = "0123456789abcdef";
    std::string out;
    out.reserve(s.size() * 2);
    for (unsigned char c : s) { out.push_back(kHex[c >> 4]); out.push_back(kHex[c & 15]); }
    return out;
}
} // namespace

void EncodeValue(const json& j, std::string& out)
{
    switch (j.type())
    {
    case json::value_t::null:            out.push_back(kNull); return;
    case json::value_t::boolean:         out.push_back(j.get<bool>() ? kTrue : kFalse); return;
    case json::value_t::number_integer:  out.push_back(kI64); Put<int64_t>(out, j.get<int64_t>()); return;
    case json::value_t::number_unsigned: out.push_back(kU64); Put<uint64_t>(out, j.get<uint64_t>()); return;
    case json::value_t::number_float:    out.push_back(kF64); Put<double>(out, j.get<double>()); return;
    case json::value_t::string:          out.push_back(kStr); PutStr(out, j.get_ref<const std::string&>()); return;
    case json::value_t::array:
        out.push_back(kArr);
        Put<uint32_t>(out, static_cast<uint32_t>(j.size()));
        for (const auto& e : j) EncodeValue(e, out);
        return;
    case json::value_t::object:
    {
        if (j.size() == 1)
        {
            const auto it = j.begin();
            const std::string& k = it.key();
            const json& v = it.value();
            if (k == "$vec3" && v.is_array() && v.size() == 3 && IsNum(v[0]) && IsNum(v[1]) && IsNum(v[2]))
            {
                out.push_back(kVec3);
                for (int i = 0; i < 3; ++i) Put<double>(out, AsD(v[i]));
                return;
            }
            if (k == "$map" && v.is_array())
            {
                bool shape = true;
                for (const auto& p : v) if (!p.is_array() || p.size() != 2) { shape = false; break; }
                if (shape)
                {
                    out.push_back(kMap);
                    Put<uint32_t>(out, static_cast<uint32_t>(v.size()));
                    for (const auto& p : v) { EncodeValue(p[0], out); EncodeValue(p[1], out); }
                    return;
                }
            }
            if (k == "$num" && v.is_string())
            {
                const std::string& s = v.get_ref<const std::string&>();
                if (s == "nan" || s == "inf" || s == "-inf")
                {
                    out.push_back(kNum);
                    out.push_back(static_cast<char>(s == "nan" ? 0 : (s == "inf" ? 1 : 2)));
                    return;
                }
            }
            if (k == "$bin" && v.is_string())
            {
                std::string raw;
                if (FromHex(v.get_ref<const std::string&>(), raw))
                {
                    out.push_back(kBin);
                    PutStr(out, raw);
                    return;
                }
            }
        }
        out.push_back(kObj);
        Put<uint32_t>(out, static_cast<uint32_t>(j.size()));
        for (auto it = j.begin(); it != j.end(); ++it) { PutStr(out, it.key()); EncodeValue(it.value(), out); }
        return;
    }
    default: out.push_back(kNull); return;   // binary / discarded は来ない
    }
}

bool DecodeValue(std::string_view in, size_t& pos, json& out, int depth)
{
    if (depth > kMaxDepth) return false;
    uint8_t t = 0;
    if (!Get(in, pos, t)) return false;
    switch (t)
    {
    case kNull:  out = nullptr; return true;
    case kFalse: out = false; return true;
    case kTrue:  out = true; return true;
    case kI64:   { int64_t v;  if (!Get(in, pos, v)) return false; out = v; return true; }
    case kU64:   { uint64_t v; if (!Get(in, pos, v)) return false; out = v; return true; }
    case kF64:   { double v;   if (!Get(in, pos, v)) return false; out = v; return true; }
    case kStr:   { std::string s; if (!GetStr(in, pos, s)) return false; out = std::move(s); return true; }
    case kArr:
    {
        uint32_t n = 0;
        if (!Get(in, pos, n) || n > in.size() - pos) return false;   // 各要素は最低 1 バイト
        out = json::array();
        for (uint32_t i = 0; i < n; ++i)
        {
            json e;
            if (!DecodeValue(in, pos, e, depth + 1)) return false;
            out.push_back(std::move(e));
        }
        return true;
    }
    case kObj:
    {
        uint32_t n = 0;
        if (!Get(in, pos, n) || static_cast<uint64_t>(n) * 5 > in.size() - pos) return false;   // キー(4+) + 値(1+)
        out = json::object();
        for (uint32_t i = 0; i < n; ++i)
        {
            std::string k;
            json v;
            if (!GetStr(in, pos, k) || !DecodeValue(in, pos, v, depth + 1)) return false;
            out[std::move(k)] = std::move(v);
        }
        return true;
    }
    case kVec3:
    {
        double d[3];
        for (double& x : d) if (!Get(in, pos, x)) return false;
        out = json{{"$vec3", json::array({d[0], d[1], d[2]})}};
        return true;
    }
    case kMap:
    {
        uint32_t n = 0;
        if (!Get(in, pos, n) || static_cast<uint64_t>(n) * 2 > in.size() - pos) return false;
        json pairs = json::array();
        for (uint32_t i = 0; i < n; ++i)
        {
            json k, v;
            if (!DecodeValue(in, pos, k, depth + 1) || !DecodeValue(in, pos, v, depth + 1)) return false;
            pairs.push_back(json::array({std::move(k), std::move(v)}));
        }
        out = json{{"$map", std::move(pairs)}};
        return true;
    }
    case kNum:
    {
        uint8_t k = 0;
        if (!Get(in, pos, k) || k > 2) return false;
        out = json{{"$num", k == 0 ? "nan" : (k == 1 ? "inf" : "-inf")}};
        return true;
    }
    case kBin:
    {
        std::string raw;
        if (!GetStr(in, pos, raw)) return false;
        out = json{{"$bin", ToHex(raw)}};
        return true;
    }
    default: return false;
    }
}

SaveKey DeriveSaveKey()
{
    if (g_keyOverride) return *g_keyOverride;
    bool patched = false;
    const vfs::GameSecret gs = vfs::EmbeddedGameSecret(&patched);
    vfs::Key32 eng{};
    vfs::AssembleKey(eng);
    std::string ikm(reinterpret_cast<const char*>(eng.data()), eng.size());
    if (patched) ikm.append(reinterpret_cast<const char*>(gs.data()), gs.size());
    else         ikm.append(kDevKeyPhrase);
    static const uint8_t kSalt[] = {'U','N','S','V','-','s','a','l','t','-','v','1'};
    static const char    kInfo[] = "UNOSAVE1 hmac";
    SaveKey key{};
    vfs::HkdfSha256(reinterpret_cast<const uint8_t*>(ikm.data()), ikm.size(), kSalt, sizeof(kSalt),
                    reinterpret_cast<const uint8_t*>(kInfo), sizeof(kInfo) - 1, key.data(), key.size());
    return key;
}

void SetSaveKeyOverrideForTest(const SaveKey* key)
{
    static SaveKey s_store{};
    if (key) { s_store = *key; g_keyOverride = &s_store; }
    else g_keyOverride = nullptr;
}

bool LooksLikeBinarySave(std::string_view bytes)
{
    return bytes.size() >= 4 && std::memcmp(bytes.data(), kSaveMagic.data(), 4) == 0;
}

std::string EncodeSaveBinary(const json& body)
{
    std::string val;
    EncodeValue(body, val);
    std::string out;
    out.reserve(kHeaderLen + val.size() + kMacLen);
    out.append(kSaveMagic);
    Put<uint16_t>(out, kSaveFormatVersion);
    Put<uint16_t>(out, 0);
    Put<uint32_t>(out, static_cast<uint32_t>(val.size()));
    out.append(val);
    const SaveKey key = DeriveSaveKey();
    uint8_t mac[kMacLen] = {};
    vfs::HmacSha256(key.data(), key.size(), reinterpret_cast<const uint8_t*>(out.data()), out.size(), mac);
    out.append(reinterpret_cast<const char*>(mac), kMacLen);
    return out;
}

BinStatus DecodeSaveBinary(std::string_view bytes, json& body, std::string& detail)
{
    if (!LooksLikeBinarySave(bytes)) return BinStatus::NotBinary;
    if (bytes.size() < kHeaderLen + kMacLen) { detail = "ファイルが短すぎる"; return BinStatus::BadFormat; }
    uint16_t ver = 0, flags = 0;
    uint32_t len = 0;
    std::memcpy(&ver, bytes.data() + 4, 2);
    std::memcpy(&flags, bytes.data() + 6, 2);
    std::memcpy(&len, bytes.data() + 8, 4);
    if (ver != kSaveFormatVersion || flags != 0) { detail = "対応していない版 (" + std::to_string(ver) + ")"; return BinStatus::BadFormat; }
    if (bytes.size() != kHeaderLen + static_cast<size_t>(len) + kMacLen) { detail = "長さが合わない（途中で切れている / 余計な末尾）"; return BinStatus::Tampered; }

    // 先に認証（中身は信用しない。HMAC が合ってから解釈する）
    const SaveKey key = DeriveSaveKey();
    uint8_t mac[kMacLen] = {};
    vfs::HmacSha256(key.data(), key.size(), reinterpret_cast<const uint8_t*>(bytes.data()), kHeaderLen + len, mac);
    unsigned diff = 0;   // 定数時間比較
    for (size_t i = 0; i < kMacLen; ++i) diff |= static_cast<unsigned>(mac[i] ^ static_cast<uint8_t>(bytes[kHeaderLen + len + i]));
    if (diff != 0) { detail = "署名が合わない（書き換えられたか、別のゲームのセーブ）"; return BinStatus::Tampered; }

    size_t pos = 0;
    const std::string_view val = bytes.substr(kHeaderLen, len);
    json v;
    if (!DecodeValue(val, pos, v) || pos != val.size() || !v.is_object())
    {
        detail = "本体を解釈できない";
        return BinStatus::BadFormat;
    }
    body = std::move(v);
    return BinStatus::Ok;
}

} // namespace dx12e::save
