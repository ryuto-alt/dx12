#pragma once
//
// .unopak の鍵の導出（Writer / Reader で共有）。
//   IKM  = エンジン埋め込み秘密(32) || ゲームの秘密(32)
//   OKM  = HKDF-SHA256(IKM, salt = pak の salt, info = "UNOPAK2 keys", L = 64)
//   tocKey = OKM[0..32)、blobKey = OKM[32..64)
//
#include "core/vfs/Crypto.h"
#include "core/vfs/GameSecret.h"
#include "core/vfs/PakFormat.h"

#include <cstring>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace dx12e::vfs
{

struct PakKeys
{
    Key32 toc{};
    Key32 blob{};
    ~PakKeys()
    {
        SecureZeroMemory(toc.data(), toc.size());
        SecureZeroMemory(blob.data(), blob.size());
    }
};

inline bool DerivePakKeys(const GameSecret& game, const uint8_t salt[kSaltLen], PakKeys& out)
{
    uint8_t ikm[kKeyLen + kGameSecretLen];
    Key32 engine;
    AssembleKey(engine);
    std::memcpy(ikm, engine.data(), kKeyLen);
    std::memcpy(ikm + kKeyLen, game.data(), kGameSecretLen);
    SecureZeroMemory(engine.data(), engine.size());
    static constexpr char kInfo[] = "UNOPAK2 keys";
    uint8_t okm[64];
    const bool ok = HkdfSha256(ikm, sizeof(ikm), salt, kSaltLen,
                               reinterpret_cast<const uint8_t*>(kInfo), sizeof(kInfo) - 1, okm, sizeof(okm));
    SecureZeroMemory(ikm, sizeof(ikm));
    if (ok)
    {
        std::memcpy(out.toc.data(), okm, 32);
        std::memcpy(out.blob.data(), okm + 32, 32);
    }
    SecureZeroMemory(okm, sizeof(okm));
    return ok;
}

} // namespace dx12e::vfs
