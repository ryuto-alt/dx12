#pragma once
//
// 暗号の部品（Windows CNG / BCrypt）。link: bcrypt.lib。
//   ・AES-256-GCM（AAD 付き）。アルゴリズムは疑似ハンドル BCRYPT_AES_GCM_ALG_HANDLE を使う（毎回 Open しない）。
//   ・SHA-256 / HMAC-SHA256 / HKDF-SHA256（RFC 5869。自前実装・RFC のテストベクタで検証）。
//   ・エンジン埋め込みの秘密（AssembleKey）。
//
// ★強さの注意: .unopak の鍵は「エンジンの埋め込み秘密 || ゲームごとの秘密(exe の中)」から導く。
//   どちらも exe から取り出せるので、これは難読化と改ざん検知であって本格的な DRM ではない。
//
#include <cstdint>
#include <vector>
#include <array>
#include <cstddef>

namespace dx12e::vfs
{

inline constexpr std::size_t kKeyLen   = 32;
inline constexpr std::size_t kNonceLen = 12;
inline constexpr std::size_t kTagLen   = 16;
inline constexpr std::size_t kHashLen  = 32;   // SHA-256

using Key32 = std::array<uint8_t, kKeyLen>;

// generated/AssetKey.h の 4 フラグメントを XOR で復元し、32 バイトのエンジン秘密を out へ書く。
// 呼び出し側は使用後に SecureZeroMemory(out) すること。
void AssembleKey(Key32& out);

// ---- ハッシュ・HMAC・HKDF -------------------------------------------------------------
bool Sha256(const uint8_t* data, std::size_t len, uint8_t out[kHashLen]);
bool HmacSha256(const uint8_t* key, std::size_t keyLen, const uint8_t* data, std::size_t len, uint8_t out[kHashLen]);
// RFC 5869: HKDF-Extract(salt, ikm) -> PRK / HKDF-Expand(prk, info, L) -> OKM。L は 255*32 まで。
bool HkdfExtract(const uint8_t* salt, std::size_t saltLen, const uint8_t* ikm, std::size_t ikmLen, uint8_t prk[kHashLen]);
bool HkdfExpand(const uint8_t prk[kHashLen], const uint8_t* info, std::size_t infoLen, uint8_t* okm, std::size_t okmLen);
bool HkdfSha256(const uint8_t* ikm, std::size_t ikmLen, const uint8_t* salt, std::size_t saltLen,
                const uint8_t* info, std::size_t infoLen, uint8_t* okm, std::size_t okmLen);

// ---- AES-256-GCM ----------------------------------------------------------------------
// 鍵ハンドルを作って使い回す（BCryptGenerateSymmetricKey は高い）。1 つのハンドルは 1 スレッドで使う
// （スレッドごとに作る。PakArchive が thread_local でキャッシュする）。
class AesGcmKey
{
public:
    AesGcmKey() = default;
    ~AesGcmKey();
    AesGcmKey(const AesGcmKey&)            = delete;
    AesGcmKey& operator=(const AesGcmKey&) = delete;
    AesGcmKey(AesGcmKey&& o) noexcept : m_h(o.m_h) { o.m_h = nullptr; }
    AesGcmKey& operator=(AesGcmKey&& o) noexcept;

    bool Create(const uint8_t* key32);
    bool Valid() const { return m_h != nullptr; }

    // plain -> cipher（同じ長さ）。nonce は呼び出し側が渡す（ランダム）。aad は認証だけされる付加データ。
    bool Encrypt(const uint8_t* plain, std::size_t len, const uint8_t nonce[kNonceLen],
                 const uint8_t* aad, std::size_t aadLen,
                 uint8_t outTag[kTagLen], uint8_t* outCipher) const;
    // cipher -> plain（同じ長さ）。tag か aad が合わなければ false（改ざん検知）。
    bool Decrypt(const uint8_t* cipher, std::size_t len, const uint8_t nonce[kNonceLen],
                 const uint8_t* aad, std::size_t aadLen,
                 const uint8_t tag[kTagLen], uint8_t* outPlain) const;

private:
    void* m_h = nullptr;   // BCRYPT_KEY_HANDLE
};

bool RandomBytes(uint8_t* out, std::size_t len);

// ---- 1 回きりの簡易版（鍵ハンドルを使い回さない。エディタ専用のテクスチャキャッシュ用。pak は使わない）----
// plain -> cipher（同じ長さ）。ランダムなノンスを生成して outNonce へ、tag を outTag へ書く。
bool AesGcmEncrypt(const uint8_t* key, const uint8_t* plain, std::size_t len,
                   uint8_t outNonce[kNonceLen], uint8_t outTag[kTagLen], std::vector<uint8_t>& outCipher);
// cipher -> plain。tag が合わなければ false。
bool AesGcmDecrypt(const uint8_t* key, const uint8_t* cipher, std::size_t len,
                   const uint8_t nonce[kNonceLen], const uint8_t tag[kTagLen], std::vector<uint8_t>& outPlain);

} // namespace dx12e::vfs
