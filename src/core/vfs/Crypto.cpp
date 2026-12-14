#include "core/vfs/Crypto.h"
#include "core/generated/AssetKey.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <bcrypt.h>
#include <cstring>
#include <algorithm>

#pragma comment(lib, "bcrypt.lib")

namespace dx12e::vfs
{

void AssembleKey(Key32& out)
{
    using namespace detail;
    // フラグメント ^ マスク でキー 64bit を復元（リトルエンディアンで連結）。
    uint64_t k[4];
    k[0] = kFrag0 ^ kMask0;
    k[1] = kFrag1 ^ kMask1;
    k[2] = kFrag2 ^ kMask2;
    k[3] = kFrag3 ^ kMask3;
    std::memcpy(out.data(), k, kKeyLen);
    SecureZeroMemory(k, sizeof(k));
}

bool RandomBytes(uint8_t* out, std::size_t len)
{
    return BCryptGenRandom(nullptr, out, static_cast<ULONG>(len), BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
}

// ---- SHA-256 / HMAC / HKDF ------------------------------------------------------------
bool Sha256(const uint8_t* data, std::size_t len, uint8_t out[kHashLen])
{
    static const uint8_t kEmpty = 0;
    return BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
                      const_cast<PUCHAR>(len ? data : &kEmpty), static_cast<ULONG>(len),
                      out, static_cast<ULONG>(kHashLen)) == 0;
}

bool HmacSha256(const uint8_t* key, std::size_t keyLen, const uint8_t* data, std::size_t len, uint8_t out[kHashLen])
{
    static const uint8_t kEmpty = 0;
    return BCryptHash(BCRYPT_HMAC_SHA256_ALG_HANDLE,
                      const_cast<PUCHAR>(keyLen ? key : &kEmpty), static_cast<ULONG>(keyLen),
                      const_cast<PUCHAR>(len ? data : &kEmpty), static_cast<ULONG>(len),
                      out, static_cast<ULONG>(kHashLen)) == 0;
}

bool HkdfExtract(const uint8_t* salt, std::size_t saltLen, const uint8_t* ikm, std::size_t ikmLen, uint8_t prk[kHashLen])
{
    // RFC 5869 2.2: salt が空なら HashLen 個の 0 を使う。HMAC は長さ 0 の鍵も 0 埋めの鍵も同じ結果になるが、明示する。
    uint8_t zeros[kHashLen] = {};
    if (saltLen == 0) { salt = zeros; saltLen = kHashLen; }
    return HmacSha256(salt, saltLen, ikm, ikmLen, prk);
}

bool HkdfExpand(const uint8_t prk[kHashLen], const uint8_t* info, std::size_t infoLen, uint8_t* okm, std::size_t okmLen)
{
    if (okmLen > 255 * kHashLen) return false;
    uint8_t t[kHashLen] = {};
    std::size_t tLen = 0, done = 0;
    uint8_t counter = 1;
    std::vector<uint8_t> buf;
    while (done < okmLen)
    {
        buf.assign(t, t + tLen);
        buf.insert(buf.end(), info, info + infoLen);
        buf.push_back(counter);
        if (!HmacSha256(prk, kHashLen, buf.data(), buf.size(), t)) return false;
        tLen = kHashLen;
        const std::size_t n = std::min<std::size_t>(kHashLen, okmLen - done);
        std::memcpy(okm + done, t, n);
        done += n;
        ++counter;
    }
    return true;
}

bool HkdfSha256(const uint8_t* ikm, std::size_t ikmLen, const uint8_t* salt, std::size_t saltLen,
                const uint8_t* info, std::size_t infoLen, uint8_t* okm, std::size_t okmLen)
{
    uint8_t prk[kHashLen];
    if (!HkdfExtract(salt, saltLen, ikm, ikmLen, prk)) return false;
    const bool ok = HkdfExpand(prk, info, infoLen, okm, okmLen);
    SecureZeroMemory(prk, sizeof(prk));
    return ok;
}

// ---- AES-256-GCM ----------------------------------------------------------------------
AesGcmKey::~AesGcmKey()
{
    if (m_h) BCryptDestroyKey(static_cast<BCRYPT_KEY_HANDLE>(m_h));
}

AesGcmKey& AesGcmKey::operator=(AesGcmKey&& o) noexcept
{
    if (this != &o)
    {
        if (m_h) BCryptDestroyKey(static_cast<BCRYPT_KEY_HANDLE>(m_h));
        m_h = o.m_h;
        o.m_h = nullptr;
    }
    return *this;
}

bool AesGcmKey::Create(const uint8_t* key32)
{
    if (m_h) { BCryptDestroyKey(static_cast<BCRYPT_KEY_HANDLE>(m_h)); m_h = nullptr; }
    BCRYPT_KEY_HANDLE h = nullptr;
    // 疑似ハンドル + 鍵オブジェクトは CNG に確保させる（pbKeyObject = NULL）。
    const NTSTATUS st = BCryptGenerateSymmetricKey(BCRYPT_AES_GCM_ALG_HANDLE, &h, nullptr, 0,
                                                   const_cast<PUCHAR>(key32), static_cast<ULONG>(kKeyLen), 0);
    if (st != 0) return false;
    m_h = h;
    return true;
}

bool AesGcmKey::Encrypt(const uint8_t* plain, std::size_t len, const uint8_t nonce[kNonceLen],
                        const uint8_t* aad, std::size_t aadLen,
                        uint8_t outTag[kTagLen], uint8_t* outCipher) const
{
    if (!m_h || len > 0xFFFFFFFFull) return false;
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
    BCRYPT_INIT_AUTH_MODE_INFO(info);
    info.pbNonce    = const_cast<PUCHAR>(nonce);
    info.cbNonce    = static_cast<ULONG>(kNonceLen);
    info.pbTag      = outTag;
    info.cbTag      = static_cast<ULONG>(kTagLen);
    info.pbAuthData = const_cast<PUCHAR>(aad);
    info.cbAuthData = static_cast<ULONG>(aadLen);
    ULONG written = 0;
    const NTSTATUS st = BCryptEncrypt(static_cast<BCRYPT_KEY_HANDLE>(m_h), const_cast<PUCHAR>(plain), static_cast<ULONG>(len),
                                      &info, nullptr, 0, outCipher, static_cast<ULONG>(len), &written, 0);
    return st == 0 && written == len;
}

bool AesGcmKey::Decrypt(const uint8_t* cipher, std::size_t len, const uint8_t nonce[kNonceLen],
                        const uint8_t* aad, std::size_t aadLen,
                        const uint8_t tag[kTagLen], uint8_t* outPlain) const
{
    if (!m_h || len > 0xFFFFFFFFull) return false;
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
    BCRYPT_INIT_AUTH_MODE_INFO(info);
    info.pbNonce    = const_cast<PUCHAR>(nonce);
    info.cbNonce    = static_cast<ULONG>(kNonceLen);
    info.pbTag      = const_cast<PUCHAR>(tag);
    info.cbTag      = static_cast<ULONG>(kTagLen);
    info.pbAuthData = const_cast<PUCHAR>(aad);
    info.cbAuthData = static_cast<ULONG>(aadLen);
    ULONG written = 0;
    const NTSTATUS st = BCryptDecrypt(static_cast<BCRYPT_KEY_HANDLE>(m_h), const_cast<PUCHAR>(cipher), static_cast<ULONG>(len),
                                      &info, nullptr, 0, outPlain, static_cast<ULONG>(len), &written, 0);
    return st == 0 && written == len;   // STATUS_AUTH_TAG_MISMATCH を含め非 0 は全部失敗
}

bool AesGcmEncrypt(const uint8_t* key, const uint8_t* plain, std::size_t len,
                   uint8_t outNonce[kNonceLen], uint8_t outTag[kTagLen], std::vector<uint8_t>& outCipher)
{
    AesGcmKey k;
    if (!k.Create(key) || !RandomBytes(outNonce, kNonceLen)) return false;
    outCipher.resize(len);
    return k.Encrypt(plain, len, outNonce, nullptr, 0, outTag, outCipher.data());
}

bool AesGcmDecrypt(const uint8_t* key, const uint8_t* cipher, std::size_t len,
                   const uint8_t nonce[kNonceLen], const uint8_t tag[kTagLen], std::vector<uint8_t>& outPlain)
{
    AesGcmKey k;
    outPlain.resize(len);
    if (!k.Create(key) || !k.Decrypt(cipher, len, nonce, nullptr, 0, tag, outPlain.data()))
    {
        outPlain.clear();
        return false;
    }
    return true;
}

} // namespace dx12e::vfs
