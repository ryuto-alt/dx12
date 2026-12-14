#include "core/vfs/GameSecret.h"
#include "core/vfs/Crypto.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstring>
#include <fstream>
#include <vector>

namespace dx12e::vfs
{

namespace
{
constexpr char     kMagic[8]   = {'U', 'N', 'O', 'G', 'S', 'E', 'C', '1'};
constexpr uint32_t kPatchedOff = 40;
constexpr char     kSectionName[] = ".unogs";
}

#pragma section(".unogs", read)
extern "C"
{
__declspec(allocate(".unogs")) volatile const unsigned char g_unoGameSecretBlock[64] = {
    'U', 'N', 'O', 'G', 'S', 'E', 'C', '1',
    // 以降 56 バイトは 0（ビルドが 8..39 に秘密、40..43 に patched=1 を書く）
};
}

GameSecret EmbeddedGameSecret(bool* outPatched)
{
    GameSecret s{};
    for (std::size_t i = 0; i < kGameSecretLen; ++i) s[i] = g_unoGameSecretBlock[8 + i];
    if (outPatched)
    {
        uint32_t p = 0;
        for (int i = 0; i < 4; ++i) p |= static_cast<uint32_t>(g_unoGameSecretBlock[kPatchedOff + i]) << (8 * i);
        *outPatched = (p == 1);
    }
    return s;
}

bool GenerateGameSecret(GameSecret& out)
{
    return RandomBytes(out.data(), out.size());
}

namespace
{
// ファイル内の ".unogs" セクションの生データ位置を求める。
bool FindSectionOffset(const std::vector<uint8_t>& head, uint64_t& rawOff, uint32_t& rawSize, std::string& err)
{
    if (head.size() < sizeof(IMAGE_DOS_HEADER)) { err = "exe が小さすぎます"; return false; }
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(head.data());
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) { err = "PE ではありません"; return false; }
    const std::size_t nt = static_cast<std::size_t>(dos->e_lfanew);
    if (nt + sizeof(IMAGE_NT_HEADERS64) > head.size()) { err = "PE ヘッダが読めません"; return false; }
    const auto* nth = reinterpret_cast<const IMAGE_NT_HEADERS64*>(head.data() + nt);
    if (nth->Signature != IMAGE_NT_SIGNATURE) { err = "PE の署名が不正です"; return false; }
    const std::size_t secOff = nt + offsetof(IMAGE_NT_HEADERS64, OptionalHeader) + nth->FileHeader.SizeOfOptionalHeader;
    const std::size_t n = nth->FileHeader.NumberOfSections;
    if (secOff + n * sizeof(IMAGE_SECTION_HEADER) > head.size()) { err = "セクション表が読めません"; return false; }
    const auto* sec = reinterpret_cast<const IMAGE_SECTION_HEADER*>(head.data() + secOff);
    for (std::size_t i = 0; i < n; ++i)
    {
        if (std::strncmp(reinterpret_cast<const char*>(sec[i].Name), kSectionName, 8) == 0)
        {
            rawOff  = sec[i].PointerToRawData;
            rawSize = sec[i].SizeOfRawData;
            if (rawSize < 64) { err = ".unogs セクションが小さすぎます"; return false; }
            return true;
        }
    }
    err = ".unogs セクションがありません（古い GameRuntime.exe です。エンジンをビルドし直してください）";
    return false;
}

bool LoadHead(const std::filesystem::path& p, std::vector<uint8_t>& head, std::string& err)
{
    std::ifstream f(p, std::ios::binary);
    if (!f) { err = "exe を開けません"; return false; }
    head.resize(4096);
    f.read(reinterpret_cast<char*>(head.data()), static_cast<std::streamsize>(head.size()));
    head.resize(static_cast<std::size_t>(f.gcount()));
    return true;
}
}

bool PatchGameSecretInExe(const std::filesystem::path& exePath, const GameSecret& secret, std::string& err)
{
    std::vector<uint8_t> head;
    uint64_t off = 0; uint32_t sz = 0;
    if (!LoadHead(exePath, head, err) || !FindSectionOffset(head, off, sz, err)) return false;
    std::fstream f(exePath, std::ios::binary | std::ios::in | std::ios::out);
    if (!f) { err = "exe を書き込み用に開けません"; return false; }
    char magic[8] = {};
    f.seekg(static_cast<std::streamoff>(off));
    f.read(magic, 8);
    if (!f || std::memcmp(magic, kMagic, 8) != 0) { err = ".unogs セクションの magic が違います"; return false; }
    uint8_t block[56] = {};
    std::memcpy(block, secret.data(), kGameSecretLen);
    block[32] = 1;   // patched = 1（offset 40）
    f.seekp(static_cast<std::streamoff>(off + 8));
    f.write(reinterpret_cast<const char*>(block), sizeof(block));
    f.flush();
    if (!f) { err = "秘密を書き込めません"; return false; }
    return true;
}

bool ReadGameSecretFromExe(const std::filesystem::path& exePath, GameSecret& out, bool& patched)
{
    patched = false;
    std::string err;
    std::vector<uint8_t> head;
    uint64_t off = 0; uint32_t sz = 0;
    if (!LoadHead(exePath, head, err) || !FindSectionOffset(head, off, sz, err)) return false;
    std::ifstream f(exePath, std::ios::binary);
    uint8_t block[64] = {};
    f.seekg(static_cast<std::streamoff>(off));
    f.read(reinterpret_cast<char*>(block), sizeof(block));
    if (!f || std::memcmp(block, kMagic, 8) != 0) return false;
    std::memcpy(out.data(), block + 8, kGameSecretLen);
    uint32_t p = 0;
    std::memcpy(&p, block + kPatchedOff, 4);
    patched = (p == 1);
    return true;
}

} // namespace dx12e::vfs
