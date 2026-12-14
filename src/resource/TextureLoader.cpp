#include "resource/TextureLoader.h"

#include "core/Assert.h"
#include "core/Logger.h"
#include "core/PathResolver.h"
#include "core/vfs/Vfs.h"
#include "core/vfs/PakFormat.h" // Normalize（キャッシュキーのパス正規化）
#include "core/vfs/Crypto.h"   // 配布ゲームの .texcache を暗号化して書く（平文の BC 画像を exe の隣に残さない）
#include "resource/EnvironmentConvert.h"
#include "graphics/Texture.h"
#include "graphics/GraphicsDevice.h"

#include <DirectXTex.h>

#include <array>
#include <vector>
#include <algorithm>   // ConvertToPng の縮小サイズ計算
#include <atomic>      // 圧縮モードのスイッチ
#include <cassert>     // HashChunkInto のチャンク境界チェック
#include <chrono>      // BC 圧縮の所要時間ログ
#include <cstdio>      // Probe のエラーメッセージ整形
#include <cstring>     // ハッシュの memcpy
#include <cwctype>     // 拡張子の小文字化
#include <filesystem>  // .texcache の作成/存在確認
#include "core/LoadProfile.h"
#include <fstream>     // HashFileContents（中身を読んでハッシュする）
#include <set>         // bake で使ったキャッシュの一覧
#include <mutex>       // 同上（プリウォームのワーカースレッドと共有するメモ）
#include <string>
#include <unordered_map>
#include <optional>
#include <thread>      // hardware_concurrency（ワーカー圧縮のスレッド数）
#include <windows.h>   // GetModuleHandleW / GetProcAddress（vcomp140 の omp_set_num_threads）

namespace dx12e
{

namespace
{

// settings.json の "texture_compression"(0=無圧縮 / 1=高速 / 2=高品質、既定 1)。
// Application がプロジェクトロード時に反映する。
std::atomic<int> g_compressionMode{1};
std::atomic<uint32_t> g_cachePakHit{0}, g_cacheDiskHit{0}, g_cacheMiss{0}, g_cacheUnknownUsage{0};   // TextureLoader::TakeCacheStats
// キャッシュディレクトリを作れなかった時の警告を 1 度だけ出すためのフラグ。
std::atomic<bool> g_cacheDirWarned{false};

// mip が 1 枚しか無い非圧縮画像はフルミップチェーンを生成する（遠景のシマー/
// エイリアシング防止）。BC 圧縮はデコード無しで再生成できないためそのまま。
// 生成失敗は品質低下のみなので mip1 のまま続行する。
// 長辺が maxDim を超えていたら縮小する。maxDim==0 は何もしない。
// BC 圧縮済み / 配列 / キューブ / ボリュームは DirectXTex の Resize が扱えないので素通し
// （＝サムネイルでも等倍で載る。無言で壊すより等倍で正しい方がまし）。
void DownscaleIfLarger(DirectX::ScratchImage& scratch, uint32_t maxDim)
{
    if (maxDim == 0) return;
    const DirectX::TexMetadata& meta = scratch.GetMetadata();
    if (DirectX::IsCompressed(meta.format)) return;
    if (meta.arraySize > 1 || meta.depth > 1 || meta.IsCubemap()) return;

    size_t nw = 0, nh = 0;
    if (!TextureLoader::ComputeDownscale(meta.width, meta.height, maxDim, nw, nh)) return;

    // mip0 だけを縮小する（元にミップがあっても、この後 EnsureMipChain が作り直す）
    const DirectX::Image* src = scratch.GetImage(0, 0, 0);
    if (!src) return;

    DirectX::ScratchImage resized;
    if (FAILED(DirectX::Resize(*src, nw, nh, DirectX::TEX_FILTER_DEFAULT, resized)))
        return;   // 縮小に失敗しても等倍で続行する（読み込み自体は成功させる）
    scratch = std::move(resized);
}

void EnsureMipChain(DirectX::ScratchImage& scratch, bool srgb)
{
    const DirectX::TexMetadata& meta = scratch.GetMetadata();
    if (meta.mipLevels > 1) return;
    if (DirectX::IsCompressed(meta.format)) return;
    if (meta.width <= 1 && meta.height <= 1) return;

    // sRGB コンテンツはガンマ考慮のフィルタで縮小しないと mip が暗くなる
    const DirectX::TEX_FILTER_FLAGS filter =
        srgb ? DirectX::TEX_FILTER_SRGB : DirectX::TEX_FILTER_DEFAULT;

    DirectX::ScratchImage mipChain;
    if (SUCCEEDED(DirectX::GenerateMipMaps(
            scratch.GetImages(), scratch.GetImageCount(), meta, filter, 0, mipChain)))
    {
        scratch = std::move(mipChain);
    }
}

// arraySize × mipLevels の全 subresource を組む（D3D12 の順序: item major, mip minor）
std::vector<D3D12_SUBRESOURCE_DATA> BuildSubresources(const DirectX::ScratchImage& scratch)
{
    const DirectX::TexMetadata& meta = scratch.GetMetadata();
    std::vector<D3D12_SUBRESOURCE_DATA> subs;
    subs.reserve(meta.arraySize * meta.mipLevels);
    for (size_t item = 0; item < meta.arraySize; ++item)
    {
        for (size_t mip = 0; mip < meta.mipLevels; ++mip)
        {
            const DirectX::Image* img = scratch.GetImage(mip, item, 0);
            if (!img)
                return {};
            subs.push_back({img->pixels,
                            static_cast<LONG_PTR>(img->rowPitch),
                            static_cast<LONG_PTR>(img->slicePitch)});
        }
    }
    return subs;
}

// 拡張子で適切な DirectXTex ローダを選ぶ(Probe / ConvertToPng 共用)。
HRESULT LoadScratchByExt(const std::wstring& filePath, DirectX::ScratchImage& scratch)
{
    const size_t dot = filePath.find_last_of(L'.');
    std::wstring ext = (dot != std::wstring::npos) ? filePath.substr(dot) : L"";
    for (auto& c : ext) c = static_cast<wchar_t>(::towlower(c));
    if (ext == L".dds")
        return DirectX::LoadFromDDSFile(filePath.c_str(), DirectX::DDS_FLAGS_NONE, nullptr, scratch);
    if (ext == L".tga")
        return DirectX::LoadFromTGAFile(filePath.c_str(), nullptr, scratch);
    if (ext == L".hdr")
        return DirectX::LoadFromHDRFile(filePath.c_str(), nullptr, scratch);
    return DirectX::LoadFromWICFile(filePath.c_str(), DirectX::WIC_FLAGS_NONE, nullptr, scratch);
}

// 同上のメタデータ専用版(画素を読まないので速い)。
HRESULT LoadMetadataByExt(const std::wstring& filePath, DirectX::TexMetadata& meta)
{
    const size_t dot = filePath.find_last_of(L'.');
    std::wstring ext = (dot != std::wstring::npos) ? filePath.substr(dot) : L"";
    for (auto& c : ext) c = static_cast<wchar_t>(::towlower(c));
    if (ext == L".dds")
        return DirectX::GetMetadataFromDDSFile(filePath.c_str(), DirectX::DDS_FLAGS_NONE, meta);
    if (ext == L".tga")
        return DirectX::GetMetadataFromTGAFile(filePath.c_str(), meta);
    if (ext == L".hdr")
        return DirectX::GetMetadataFromHDRFile(filePath.c_str(), meta);
    return DirectX::GetMetadataFromWICFile(filePath.c_str(), DirectX::WIC_FLAGS_NONE, meta);
}

// よく使う DXGI_FORMAT だけ名前を返す(それ以外は数値)。asset_info の表示用。
std::string DxgiFormatName(DXGI_FORMAT f)
{
    switch (f)
    {
    case DXGI_FORMAT_R8G8B8A8_UNORM:      return "R8G8B8A8_UNORM";
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return "R8G8B8A8_UNORM_SRGB";
    case DXGI_FORMAT_B8G8R8A8_UNORM:      return "B8G8R8A8_UNORM";
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return "B8G8R8A8_UNORM_SRGB";
    case DXGI_FORMAT_B8G8R8X8_UNORM:      return "B8G8R8X8_UNORM";
    case DXGI_FORMAT_R16G16B16A16_FLOAT:  return "R16G16B16A16_FLOAT";
    case DXGI_FORMAT_R32G32B32A32_FLOAT:  return "R32G32B32A32_FLOAT";
    case DXGI_FORMAT_R32G32B32_FLOAT:     return "R32G32B32_FLOAT";
    case DXGI_FORMAT_R8_UNORM:            return "R8_UNORM";
    case DXGI_FORMAT_R8G8_UNORM:          return "R8G8_UNORM";
    case DXGI_FORMAT_BC1_UNORM:           return "BC1_UNORM";
    case DXGI_FORMAT_BC1_UNORM_SRGB:      return "BC1_UNORM_SRGB";
    case DXGI_FORMAT_BC3_UNORM:           return "BC3_UNORM";
    case DXGI_FORMAT_BC3_UNORM_SRGB:      return "BC3_UNORM_SRGB";
    case DXGI_FORMAT_BC5_UNORM:           return "BC5_UNORM";
    case DXGI_FORMAT_BC6H_UF16:           return "BC6H_UF16";
    case DXGI_FORMAT_BC7_UNORM:           return "BC7_UNORM";
    case DXGI_FORMAT_BC7_UNORM_SRGB:      return "BC7_UNORM_SRGB";
    default: return "DXGI_FORMAT(" + std::to_string(static_cast<int>(f)) + ")";
    }
}

// ─────────────────────────────────────────────────────────────────────────────
//  BC 圧縮 + .dds ディスクキャッシュ
//  ★ BC7 の CPU 圧縮は「数秒」では終わらない。実測（i7-14700F / 20 コア /
//     TEX_COMPRESS_PARALLEL 有効・Sponza の実テクスチャ 1024²+全ミップ）:
//        全モード探索  37.4 s（PSNR 43.3 dB）
//        mode6 のみ     1.1 s（PSNR 40.4 dB）  ← TEX_COMPRESS_BC7_QUICK
//        BC1（参考）    0.003 s（PSNR 15.7 dB）
//     並列化は既に効いている（同じ画像の単スレッド版は 190 s）。遅さの正体は
//     DirectXTex の BC7 コーデックのモード全探索そのもの。
//     そこで既定は QUICK(mode6) にし、"texture_compression"=2 で全探索へ戻せるようにした。
//  毎起動でやると話にならないので、
//  「元データのハッシュ + 用途 + 出力形式 + 品質」をキーに .dds を吐いて 2 回目以降はそれを読む。
//  置き場は .thumbcache と同じ流儀（エディタ = assets/.texcache/、
//  pak 配布ゲーム = assets/ がディスクに無いので exe 隣の .texcache/）。
// ─────────────────────────────────────────────────────────────────────────────

// 64bit FNV-1a（8 バイトずつ回して大きな画像でも 1ms 前後で済ませる）。暗号強度は不要。
constexpr uint64_t kHashSeed  = 1469598103934665603ull;
constexpr uint64_t kHashPrime = 1099511628211ull;

// ハッシュの本体。チャンクに分けて呼べるように「状態 h を進める」形にしてある。
//
// ★ここを 1 つに保つことが重要。ファイル経路(HashFileContents)とメモリ経路(HashBytes)で
//   別々の式を書いてしまうと、同じ画像なのに .texcache のキーが 2 種類でき、
//   同じテクスチャが二度 BC 圧縮される（実際にそうなっていた: 先読みが作ったキャッシュに
//   本読み込みが当たらず、49 秒のロードが 30 秒までしか縮まなかった）。
//   tests/texture_compress_test.cpp の Test_FileHashMatchesMemoryHash が両者の一致を見張る。
//
// tailAllowed=false のチャンク（= 最後以外）は必ず 8 の倍数であること。
// 8 バイト境界をまたいで状態を持ち越さない前提で、全体を 1 本で流したのと同じ値になる。
void HashChunkInto(uint64_t& h, const uint8_t* data, size_t len, bool isLastChunk)
{
    size_t i = 0;
    for (; i + 8 <= len; i += 8)
    {
        uint64_t block = 0;
        std::memcpy(&block, data + i, 8);
        h = (h ^ block) * kHashPrime;
        h ^= h >> 29;
    }
    // 端数は最終チャンクにしか現れない（呼び出し側が 8 の倍数で刻む）。
    assert(isLastChunk || i == len);
    (void)isLastChunk;
    for (; i < len; ++i)
        h = (h ^ data[i]) * kHashPrime;
}

uint64_t HashBytes(const uint8_t* data, size_t len)
{
    uint64_t h = kHashSeed;
    HashChunkInto(h, data, len, /*isLastChunk=*/true);
    return h;
}

uint64_t HashString(const std::string& s)
{
    return HashBytes(reinterpret_cast<const uint8_t*>(s.data()), s.size());
}

// ファイルの【中身】のハッシュ。
// ★ここは以前 "パス|サイズ|更新時刻" の文字列ハッシュだった。ファイルを開かずに済む代わりに
//   git checkout に極端に弱い: git は書き出したファイルの mtime を「その時刻」にするので、
//   ブランチを行き来してテクスチャが書き戻されるだけで、中身が 1 バイトも変わっていなくても
//   キーが変わって全キャッシュがミスする。1 枚あたり数秒の BC7 圧縮がやり直しになり、
//   「ブランチを切り替えるとシーンを開くのに数十秒かかる」の直接の原因だった。
//   中身を読んで FNV-1a を回すコストは 1MB あたり 1ms 程度で、再圧縮に比べれば無視できる。
//   LoadFromMemory 側は元から HashBytes(中身) を使っていたので、これで両経路の規則が揃う。
//
// 同一ファイルは (srgb, usage) の組み合わせ違いで何度も読まれるので、
// (パス, サイズ, 更新時刻) をキーにプロセス内でメモ化して再読み込みを避ける。
// プリウォーム用のワーカースレッドから同時に呼ばれるため mutex で保護する。
uint64_t HashFileContents(const std::wstring& filePath)
{
    namespace fs = std::filesystem;

    std::error_code ec;
    const auto size  = fs::file_size(filePath, ec);
    const auto mtime = fs::last_write_time(filePath, ec);
    if (ec) return 0;   // 読めないものはキャッシュしない（0 = キー無効）

    struct Stamp { uintmax_t size; int64_t mtime; uint64_t hash; };
    static std::mutex                                s_memoMutex;
    static std::unordered_map<std::wstring, Stamp>   s_memo;
    const int64_t mt = static_cast<int64_t>(mtime.time_since_epoch().count());
    {
        std::lock_guard<std::mutex> lock(s_memoMutex);
        auto it = s_memo.find(filePath);
        if (it != s_memo.end() && it->second.size == size && it->second.mtime == mt)
            return it->second.hash;
    }

    std::ifstream f(filePath, std::ios::binary);
    if (!f) return 0;

    // ★チャンク幅は 8 の倍数であること（HashChunkInto の前提）。
    //   これで「全バイトを 1 本で HashBytes した値」と必ず同じになる。
    uint64_t h = kHashSeed;
    std::vector<uint8_t> buf(1u << 16);
    static_assert((1u << 16) % 8 == 0, "chunk size must be a multiple of 8");
    uintmax_t readTotal = 0;
    while (f)
    {
        f.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
        const std::streamsize got = f.gcount();
        if (got <= 0) break;
        readTotal += static_cast<uintmax_t>(got);
        const bool isLast = (static_cast<size_t>(got) < buf.size());
        HashChunkInto(h, buf.data(), static_cast<size_t>(got), isLast);
    }

    // ★最後まで読み切れなかったら「キー無効(0)」を返す。
    //   途中までのバイト列でハッシュを作ると、同じファイルなのに読めた量によって
    //   キーが変わり、キャッシュが当たらず毎回 BC 圧縮をやり直すことになる
    //   （先読みと本読み込みで別々のキーができてしまい、実際にそうなっていた）。
    //   0 を返せば「今回はキャッシュを使わない」だけで、絵は正しく出る。
    if (readTotal != size)
    {
        Logger::Warn("テクスチャのハッシュ用読み込みが途中で終わりました（キャッシュ無しで続行）: "
                     "{} / {} バイト", readTotal, static_cast<uintmax_t>(size));
        return 0;
    }

    // ★「書いた直後」のファイルはメモ化しない（git の racily clean と同じ考え方）。
    //   更新時刻の分解能（OS の時計の刻み・FAT 系の 2 秒など）より短い間に同じサイズで書き直されると、
    //   (サイズ, 更新時刻) が前回と同じに見えて、古いハッシュを返してしまう。
    //   更新時刻が「いま」に近い（未来を含む）ものは毎回読み直す。1MB あたり 1ms 程度なので影響は無視できる。
    //   tests/texture_compress_test.cpp の Test_CacheKeyIgnoresMtime（末尾 1 バイトの書き換え）が見張る。
    constexpr auto kRacyWindow = std::chrono::seconds(2);
    const bool racy = (fs::file_time_type::clock::now() - mtime) < kRacyWindow;
    if (!racy)
    {
        std::lock_guard<std::mutex> lock(s_memoMutex);
        s_memo[filePath] = Stamp{size, mt, h};
    }
    return h;
}

// ビルド時の事前生成（bake）。環境変数 DX12E_TEXBAKE_DIR を付けて起動した配布ゲームは、
//   そのフォルダ（= エディタ側の assets/.texcache/）を平文 .dds のキャッシュとして読み書きし、
//   使ったキャッシュのファイル名を覚えておく（TextureLoader::WriteBakeList で書き出す）。
//   エディタは BuildGame で pak を作った後にこのゲームを隠し窓で 1 回走らせ、使われた .dds を
//   pak の "texcache/" へ暗号化して追記する。プレイヤーの PC では初回から pak の中の BC 画像が当たる。
//   環境変数が無ければ何も変わらない（通常の配布ゲーム / エディタには影響しない）。
const std::string& BakeDir()
{
    static const std::string dir = [] {
        char buf[1024] = {};
        std::string d;
        if (GetEnvironmentVariableA("DX12E_TEXBAKE_DIR", buf, sizeof(buf)) > 0) d = buf;
        for (char& c : d) if (c == '\\') c = '/';
        if (!d.empty() && d.back() != '/') d += '/';
        return d;
    }();
    return dir;
}
bool BakeActive() { return vfs::InGameMode() && !BakeDir().empty(); }

// キャッシュが平文 .dds か（エディタ / bake）、暗号化 .txc か（プレイヤーの PC 上のゲーム）。
bool PlainCache() { return !vfs::InGameMode() || BakeActive(); }

std::mutex                  g_bakeMutex;
std::set<std::string>       g_bakeUsed;   // 使われたキャッシュのファイル名（"t….dds"）
void RecordBakeUse(const std::string& stem)
{
    if (!BakeActive()) return;
    std::lock_guard<std::mutex> lock(g_bakeMutex);
    g_bakeUsed.insert(stem + ".dds");
}

// キャッシュ置き場（末尾 "/" 付き）。作成に失敗したら空文字を返す＝キャッシュ無しで動く。
std::string CacheDir()
{
    namespace fs = std::filesystem;
    // pak 配布では assets/ がディスクに存在しないので exe 隣へ。エディタは .thumbcache と同じ場所。
    const std::string dir = BakeActive() ? BakeDir()
        : vfs::InGameMode()
        ? (PathResolver::BaseDir() + ".texcache/")
        : (PathResolver::AssetsDir() + ".texcache/");

    std::error_code ec;
    if (!fs::exists(dir, ec))
        fs::create_directories(dir, ec);
    if (ec || !fs::exists(dir, ec))
    {
        if (!g_cacheDirWarned.exchange(true))
            Logger::Warn("BC 圧縮キャッシュのフォルダを作れません（毎回圧縮します）: {}", dir);
        return {};
    }
    return dir;
}

// ★配布ゲーム(pak モード)の BC 圧縮キャッシュは**暗号化して**書く。
//   以前は平文の .dds（BC7 の画像そのもの）を exe の隣の .texcache/ に書いていたので、
//   pak で守っているはずのテクスチャが実行するだけで 1 枚ずつ平文で出てきた（DDS ビューアで開ける）。
//   形式: "TXC1"(4) + nonce(12) + tag(16) + AES-256-GCM(DDS バイト列)。鍵は pak と同じ。
//   エディタ(ディスクモード)は従来どおり平文 .dds（開発者が自分のアセットを見られて構わない）。
constexpr char kEncCacheMagic[4] = { 'T', 'X', 'C', '1' };

bool SaveEncryptedCache(const std::string& path, const DirectX::ScratchImage& img)
{
    DirectX::Blob blob;
    if (FAILED(DirectX::SaveToDDSMemory(img.GetImages(), img.GetImageCount(), img.GetMetadata(),
                                        DirectX::DDS_FLAGS_NONE, blob)))
        return false;

    std::array<uint8_t, vfs::kKeyLen> key{};
    vfs::AssembleKey(key);
    uint8_t nonce[vfs::kNonceLen] = {};
    uint8_t tag[vfs::kTagLen]     = {};
    std::vector<uint8_t> cipher;
    const bool ok = vfs::AesGcmEncrypt(key.data(), static_cast<const uint8_t*>(blob.GetBufferPointer()),
                                       blob.GetBufferSize(), nonce, tag, cipher);
    SecureZeroMemory(key.data(), key.size());
    if (!ok) return false;

    // 書きかけを読まれないよう一時名へ書いてから差し替える（先読みスレッドと本読みが同じキーを触り得る）。
    const std::string tmp = path + ".tmp";
    {
        std::ofstream f(PathResolver::Utf8ToWide(tmp), std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f.write(kEncCacheMagic, sizeof(kEncCacheMagic));
        f.write(reinterpret_cast<const char*>(nonce), sizeof(nonce));
        f.write(reinterpret_cast<const char*>(tag), sizeof(tag));
        f.write(reinterpret_cast<const char*>(cipher.data()), static_cast<std::streamsize>(cipher.size()));
        if (!f) return false;
    }
    std::error_code ec;
    std::filesystem::rename(PathResolver::Utf8ToWide(tmp), PathResolver::Utf8ToWide(path), ec);
    if (ec)
    {
        std::filesystem::remove(PathResolver::Utf8ToWide(tmp), ec);
        return false;
    }
    return true;
}

bool LoadEncryptedCache(const std::string& path, DirectX::ScratchImage& out)
{
    std::ifstream f(PathResolver::Utf8ToWide(path), std::ios::binary | std::ios::ate);
    if (!f) return false;
    const std::streamoff size = f.tellg();
    constexpr std::streamoff kHead = sizeof(kEncCacheMagic) + vfs::kNonceLen + vfs::kTagLen;
    if (size <= kHead) return false;
    f.seekg(0);
    char magic[4] = {};
    uint8_t nonce[vfs::kNonceLen] = {};
    uint8_t tag[vfs::kTagLen]     = {};
    f.read(magic, sizeof(magic));
    f.read(reinterpret_cast<char*>(nonce), sizeof(nonce));
    f.read(reinterpret_cast<char*>(tag), sizeof(tag));
    std::vector<uint8_t> cipher(static_cast<size_t>(size - kHead));
    f.read(reinterpret_cast<char*>(cipher.data()), static_cast<std::streamsize>(cipher.size()));
    if (!f || std::memcmp(magic, kEncCacheMagic, sizeof(magic)) != 0) return false;

    std::array<uint8_t, vfs::kKeyLen> key{};
    vfs::AssembleKey(key);
    std::vector<uint8_t> plain;
    const bool ok = vfs::AesGcmDecrypt(key.data(), cipher.data(), cipher.size(), nonce, tag, plain);
    SecureZeroMemory(key.data(), key.size());
    if (!ok) return false;   // 改竄・壊れ・鍵違いは「キャッシュ無し」として作り直す
    return SUCCEEDED(DirectX::LoadFromDDSMemory(plain.data(), plain.size(), DirectX::DDS_FLAGS_NONE, nullptr, out));
}

// 圧縮前にソース形式を BC コーデックが素直に食える形へ揃える（BC6H=float16, それ以外=RGBA8）。
// リニアで読みたい（srgb=false）のに元画像のメタデータが _SRGB なら、印だけ外す（画素の値は変えない）。
// ★外さないと DirectXTex の Convert / GenerateMipMaps / Resize が【形式から】色空間を決め、
//   ConvertForCompression の R8G8B8A8_UNORM_SRGB → R8G8B8A8_UNORM で sRGB→リニアを値に掛けてから BC5/BC7 へ詰める。
//   ビューの形式（SelectViewFormat の MakeLinear）は正しくても中身が化けているので、法線の 0.5 が 0.21 になって
//   法線が約 55° 寝る → 日なたなのに直射光が消える（2026-10-17、Poly Haven の EXIF ColorSpace=sRGB 付き jpg の
//   法線マップで実測。同じ jpg でも EXIF の無いものは無事だった）。WIC は EXIF/ICC の sRGB を見て _SRGB を返す。
// 戻り値: 外したら true。圧縮キャッシュのキーを分けるのに使う（化けた古いキャッシュを読み続けないため）。
bool NeedsSrgbStrip(const DirectX::TexMetadata& meta, bool srgb)
{
    return TextureLoader::NeedsSrgbStrip(meta, srgb);
}
bool StripSrgbForLinear(DirectX::ScratchImage& scratch, bool srgb)
{
    return TextureLoader::StripSrgbForLinear(scratch, srgb);
}

bool ConvertForCompression(DirectX::ScratchImage& scratch, DXGI_FORMAT dstFormat)
{
    using namespace DirectX;
    const DXGI_FORMAT want = (dstFormat == DXGI_FORMAT_BC6H_UF16)
        ? DXGI_FORMAT_R16G16B16A16_FLOAT
        : DXGI_FORMAT_R8G8B8A8_UNORM;
    if (scratch.GetMetadata().format == want)
        return true;

    ScratchImage converted;
    const HRESULT hr = Convert(scratch.GetImages(), scratch.GetImageCount(), scratch.GetMetadata(),
                               want, TEX_FILTER_DEFAULT, TEX_THRESHOLD_DEFAULT, converted);
    if (FAILED(hr))
        return false;
    scratch = std::move(converted);
    return true;
}

// キャッシュキーの「パス」部分を、プロジェクト(assets/)からの相対へ揃える。
// ★以前は絶対パスをそのままキーに混ぜていたので、プロジェクトを別の場所へ移す / ビルドして
//   別の PC で動かすだけで全キャッシュがミスし、全テクスチャを BC 圧縮し直していた
//   （配布ゲームの初回起動が 60〜90 秒掛かる原因）。元データのハッシュが中身を、このパスが
//   名前空間（同じ中身の別用途の衝突回避）を受け持つ。大文字小文字と区切りも畳む。
//   assets/ の外のパス（エンジン内蔵など）は絶対のまま。
std::string NormalizeCacheKey(const std::string& key)
{
    std::string k = key;
    for (char& c : k) if (c == '\\') c = '/';
    std::string root = PathResolver::AssetsDir();
    for (char& c : root) if (c == '\\') c = '/';
    if (!root.empty() && root.back() != '/') root += '/';
    auto lower = [](std::string v) {
        for (char& c : v) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return v;
    };
    if (!root.empty() && k.size() > root.size() && lower(k.substr(0, root.size())) == lower(root))
        k.erase(0, root.size());
    // "a/../b" のような相対表記も畳む（pak と同じ正規化を使う）
    return vfs::Normalize(k);
}

// 圧縮キャッシュのファイル名の幹（拡張子なし）。空文字 = キャッシュ不使用。
// ★キーの材料は「デコードしなくても分かるもの」だけで構成すること。
//   （元バイトのハッシュ / 用途 / 出力形式 / 配列数 / 品質）
//   ここにデコード後にしか分からない値を混ぜると、下の事前ヒット判定が成立しなくなり
//   「キャッシュがあるのに PNG を毎回デコードしてから捨てる」に逆戻りする。
// ★ 品質をキーに含める（含めないと texture_compression を 1↔2 で切り替えても
//   古い品質のキャッシュを読み続けて設定が効かない）。
// srgbStripped: StripSrgbForLinear で sRGB の印を外した画像。キーを分ける（直す前に作った化けたキャッシュを読まない）。
//   false のときのキーは従来と 1 文字も変わらない＝既存のキャッシュはそのまま当たる。
std::string CacheStem(DXGI_FORMAT dst, size_t arraySize, TextureUsage usage,
                      uint64_t contentHash, const std::string& cacheKey, bool srgbStripped = false)
{
    if (cacheKey.empty())
        return {};
    const std::string key = NormalizeCacheKey(cacheKey) + "|" + std::to_string(contentHash)
                          + "|u" + std::to_string(static_cast<int>(usage))
                          + "|f" + std::to_string(static_cast<int>(dst))
                          + "|a" + std::to_string(static_cast<unsigned>(arraySize))
                          + "|q" + std::to_string(g_compressionMode.load()) + "|v3"
                          + (srgbStripped ? "|l1" : "");
    char name[32];
    snprintf(name, sizeof(name), "t%016llx", static_cast<unsigned long long>(HashString(key)));
    return name;
}

// 圧縮キャッシュのファイルパスを組む（空文字 = キャッシュ不使用）。
// 配布ゲームの暗号化キャッシュは .dds ではない（DDS ビューアで開けるものと取り違えない）。
std::string CompressedCachePath(const std::string& stem)
{
    if (stem.empty())
        return {};
    const std::string dir = CacheDir();
    if (dir.empty())
        return {};
    return dir + stem + (PlainCache() ? ".dds" : ".txc");
}

// 圧縮キャッシュを引く。ヒットしたら outScratch に BC 済み画像が入って true。
// srcMeta は「元画像のメタデータ」で、ヘッダだけ読んだもの（GetMetadataFromWIC*）でも
// デコード済みのものでも良い ── キーが依存するのは format/arraySize だけで、
// どちらの経路でも同じ値になる。
bool TryLoadCachedCompressed(const DirectX::TexMetadata& srcMeta, TextureUsage usage, bool srgb,
                             uint64_t contentHash, const std::string& cacheKey,
                             bool allowArray, bool srgbStripped, DirectX::ScratchImage& outScratch)
{
    using namespace DirectX;
    if (g_compressionMode.load() == 0 || usage == TextureUsage::Unknown)
        return false;
    if (IsCompressed(srcMeta.format))
        return false;   // 既に BC（DDS 入力）＝圧縮しないのでキャッシュも無い
    const bool sizeOk = allowArray
        ? (srcMeta.depth == 1 && srcMeta.width >= 4 && srcMeta.height >= 4
           && (srcMeta.width % 4) == 0 && (srcMeta.height % 4) == 0)
        : TextureLoader::IsCompressibleSize(srcMeta.width, srcMeta.height,
                                            srcMeta.arraySize, srcMeta.depth);
    if (!sizeOk)
        return false;

    const DXGI_FORMAT dst = TextureLoader::SelectCompressedFormat(usage, srcMeta.format, srgb);
    if (dst == DXGI_FORMAT_UNKNOWN)
        return false;

    const std::string stem = CacheStem(dst, srcMeta.arraySize, usage, contentHash, cacheKey, srgbStripped);
    if (stem.empty())
        return false;

    ScratchImage cached;
    bool loaded = false;
    bool fromPak = false;
    if (vfs::InGameMode())
    {
        // 1) ビルド時に pak へ焼いた BC 画像（暗号化は pak のエントリごとに掛かっている）
        const std::vector<uint8_t> baked = vfs::ReadAsset("texcache/" + stem + ".dds");
        if (!baked.empty())
            loaded = SUCCEEDED(LoadFromDDSMemory(baked.data(), baked.size(), DDS_FLAGS_NONE, nullptr, cached));
        fromPak = loaded;
    }
    if (!loaded)
    {
        const std::string cachePath = CompressedCachePath(stem);
        if (cachePath.empty())
            return false;
        std::error_code ec;
        if (!std::filesystem::exists(cachePath, ec))
        {
            ++g_cacheMiss;
            if (vfs::InGameMode() && g_cacheMiss.load() <= 3)   // 最初の数件だけ、キーの材料を残す（pak の texcache に当たらない原因の切り分け用）
                Logger::Debug("texcache ミス: stem={} key={} hash={:016x} usage={} q={}", stem, NormalizeCacheKey(cacheKey),
                              contentHash, static_cast<int>(usage), g_compressionMode.load());
            return false;
        }
        if (!PlainCache())
        {
            if (!LoadEncryptedCache(cachePath, cached))
                return false;   // 壊れた/改竄されたキャッシュは無視して作り直す
        }
        else if (FAILED(LoadFromDDSFile(PathResolver::Utf8ToWide(cachePath).c_str(),
                                        DDS_FLAGS_NONE, nullptr, cached)))
            return false;   // 壊れたキャッシュは無視して作り直す
    }

    const TexMetadata& cm = cached.GetMetadata();
    if (cm.format != dst || cm.width != srcMeta.width ||
        cm.height != srcMeta.height || cm.arraySize != srcMeta.arraySize)
        return false;   // 古い/食い違うキャッシュ

    RecordBakeUse(stem);
    if (fromPak) ++g_cachePakHit; else ++g_cacheDiskHit;
    outScratch = std::move(cached);
    return true;
}

// scratch を BC へ圧縮する（成功したら scratch を差し替える）。
// contentHash: 元データのハッシュ。cacheKey: キャッシュ名の衝突ドメインを分ける識別子（通常は元パス）。
// 失敗しても品質/VRAM が従来どおりになるだけなので、常に「何もしない」でフォールバックする。
// allowArray: 配列テクスチャ（地形レイヤー配列）も圧縮対象にする。既定は false ＝従来どおり
//   arraySize>1 は圧縮しない（IBL の焼き済み .dds を二重圧縮しないため）。

// ワーカー（Prepare ジョブ）の BC 圧縮は 1 本にまとめる（TEX_COMPRESS_PARALLEL を使わず、同時に 1 枚だけ）。
//   並列圧縮は全コアを掴むので、切替中のメインスレッド / 描画を巻き込む。キャッシュヒット（大半）はここを通らない。
//   ただし 1 スレッド固定にすると 2048x2816 の BC7 が 57 秒かかり、プロジェクトを開く待ちに直撃した（v3.2.0）。
//   そこで並列圧縮は残し、OpenMP のスレッド数だけ「全コア − 余裕」に絞る（既定 max(2, コア数 − 4)）。
thread_local bool t_compressOnWorker = false;
std::mutex        g_compressFunnel;
std::atomic<int>  g_workerCompressThreads{0};   // 0 = 自動、1 = 並列なし（従来のワーカー挙動）、n = n スレッド

int ResolveWorkerCompressThreads()
{
    const int cfg = g_workerCompressThreads.load();
    if (cfg > 0) return cfg;
    const int hc = static_cast<int>(std::thread::hardware_concurrency());
    return (std::max)(2, hc - 4);
}

// この呼び出しの間だけ、呼び出しスレッドの OpenMP スレッド数を絞る（DirectXTex.dll が使う vcomp140.dll の
// omp_set_num_threads は呼び出しスレッドごとの設定）。vcomp が見つからなければ何もしない（＝全コア並列のまま）。
class ScopedOmpThreads
{
public:
    explicit ScopedOmpThreads(int n)
    {
        HMODULE h = GetModuleHandleW(L"vcomp140.dll");
        if (!h) return;
        m_set = reinterpret_cast<SetFn>(GetProcAddress(h, "omp_set_num_threads"));
        auto get = reinterpret_cast<GetFn>(GetProcAddress(h, "omp_get_max_threads"));
        if (!m_set || !get) { m_set = nullptr; return; }
        m_prev = get();
        m_set(n);
    }
    ~ScopedOmpThreads() { if (m_set && m_prev > 0) m_set(m_prev); }
    ScopedOmpThreads(const ScopedOmpThreads&) = delete;
    ScopedOmpThreads& operator=(const ScopedOmpThreads&) = delete;
private:
    using SetFn = void(__cdecl*)(int);
    using GetFn = int(__cdecl*)();
    SetFn m_set  = nullptr;
    int   m_prev = 0;
};

void CompressInPlace(DirectX::ScratchImage& scratch, TextureUsage usage, bool srgb,
                     uint64_t contentHash, const std::string& cacheKey,
                     bool allowArray = false, bool srgbStripped = false)
{
    using namespace DirectX;
    const int quality = g_compressionMode.load();
    if (quality == 0 || usage == TextureUsage::Unknown)
        return;

    const TexMetadata& meta = scratch.GetMetadata();
    if (IsCompressed(meta.format))
        return;   // 既に BC（DDS 入力 or キャッシュ読み込み済み）
    const bool sizeOk = allowArray
        ? (meta.depth == 1 && meta.width >= 4 && meta.height >= 4
           && (meta.width % 4) == 0 && (meta.height % 4) == 0)
        : TextureLoader::IsCompressibleSize(meta.width, meta.height, meta.arraySize, meta.depth);
    if (!sizeOk)
        return;

    const DXGI_FORMAT dst = TextureLoader::SelectCompressedFormat(usage, meta.format, srgb);
    if (dst == DXGI_FORMAT_UNKNOWN)
        return;

    // ---- キャッシュヒット判定（形式まで含めてキーに入れるので、用途を変えたら自動で作り直る）----
    // 呼び出し側がデコード前に TryLoadCachedCompressed で当てていれば、ここは基本ミスする。
    // それでも残してあるのは、事前判定を通らない経路（配列テクスチャ等）のため。
    {
        ScratchImage cached;
        if (TryLoadCachedCompressed(meta, usage, srgb, contentHash, cacheKey, allowArray, srgbStripped, cached))
        {
            scratch = std::move(cached);
            return;
        }
    }
    const std::string stem      = CacheStem(dst, meta.arraySize, usage, contentHash, cacheKey, srgbStripped);
    const std::string cachePath = CompressedCachePath(stem);

    // ---- 圧縮（BC7/BC6H は重いので TEX_COMPRESS_PARALLEL 必須）----
    if (!ConvertForCompression(scratch, dst))
        return;

    const int workerThreads = t_compressOnWorker ? ResolveWorkerCompressThreads() : 0;
    TEX_COMPRESS_FLAGS flags = (t_compressOnWorker && workerThreads <= 1) ? TEX_COMPRESS_DEFAULT : TEX_COMPRESS_PARALLEL;
    if (IsSRGB(dst))
        flags |= TEX_COMPRESS_SRGB;   // 誤差評価を知覚空間で行う（sRGB 入力 → sRGB 出力）
    // 高速モードは BC7 の探索を mode6 だけに絞る（30〜35 倍速く、PSNR は 3〜4 dB 落ちる）。
    // このフラグは BC7 専用（BC6HBC7.cpp の D3DXEncodeBC7 でのみ参照される）。BC5/BC1 は元から一瞬。
    if (quality <= 1)
        flags |= TEX_COMPRESS_BC7_QUICK;

    ScratchImage compressed;
    std::unique_lock<std::mutex> funnel(g_compressFunnel, std::defer_lock);
    if (t_compressOnWorker) funnel.lock();
    std::optional<ScopedOmpThreads> ompScope;
    if (t_compressOnWorker && workerThreads > 1) ompScope.emplace(workerThreads);
    const auto t0 = std::chrono::steady_clock::now();
    const HRESULT hr = Compress(scratch.GetImages(), scratch.GetImageCount(), scratch.GetMetadata(),
                                dst, flags, TEX_THRESHOLD_DEFAULT, compressed);
    const double elapsedMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    if (elapsedMs > 1000.0)
    {
        // 1 秒を超えたら必ず記録に残す（「初回ロードが固まった」の切り分けが一瞬で済む）。
        // usage とキャッシュ先も出す。同じ画像が二度圧縮されたときに「キーのどこが
        // 違ったのか」をログだけで追えるようにするため（先読みの空振り調査で必要になった）。
        Logger::Info("BC 圧縮 {:.1f}s: {}x{} {} usage={} q={} arr={} hash={:016x} -> {} ({})",
                     elapsedMs / 1000.0,
                     static_cast<unsigned>(meta.width), static_cast<unsigned>(meta.height),
                     DxgiFormatName(dst), static_cast<int>(usage), quality,
                     static_cast<unsigned>(meta.arraySize), contentHash,
                     std::filesystem::path(cachePath).filename().string(), cacheKey);
    }
    if (FAILED(hr))
    {
        Logger::Warn("BC 圧縮に失敗しました（無圧縮のまま続行）: hr=0x{:08X} format={}",
                     static_cast<unsigned>(hr), DxgiFormatName(dst));
        return;
    }

    if (!cachePath.empty())
    {
        const bool saved = !PlainCache()
            ? SaveEncryptedCache(cachePath, compressed)
            : SUCCEEDED(SaveToDDSFile(compressed.GetImages(), compressed.GetImageCount(),
                                      compressed.GetMetadata(), DDS_FLAGS_NONE,
                                      PathResolver::Utf8ToWide(cachePath).c_str()));
        if (!saved)
            Logger::Warn("BC 圧縮キャッシュの保存に失敗しました: {}", cachePath);
        else
            RecordBakeUse(stem);
    }

    scratch = std::move(compressed);
}

// ---- 解析結果（透明の有無・G/B 平均）のディスクキャッシュ ----------------------------------
// 透明の有無（IsAlphaAllOpaque）は BC 画像を全ミップぶん展開して調べるので、4K の BC7 で 1 枚 80ms 前後かかる。
// BC キャッシュに当たってデコードを丸ごと省けても、ここだけで AssetBench の読み込みの 7 秒を占めていた。
// 結果は「元の中身 + 最終形（形式・大きさ・ミップ数）+ 用途」だけで決まるので、.texcache/analysis.txt に
// 1 行 1 件で追記しておき、2 回目からは引くだけにする。エディタ（平文キャッシュ）のときだけ使う。
struct TexAnalysis
{
    bool  hasAlpha = false;   // BaseColor: 不透明でない画素がある
    bool  hasGB    = false;   // NonColor: G/B の平均が取れた
    float g = 1.0f, b = 1.0f;
};

constexpr char kAnalysisFile[] = "analysis.txt";
std::mutex                               g_analysisMutex;
std::string                              g_analysisDir;   // 今読んでいる索引の置き場（プロジェクトを替えたら読み直す）
std::unordered_map<uint64_t, TexAnalysis> g_analysis;

uint64_t AnalysisKey(uint64_t contentHash, TextureUsage usage, bool srgb, const DirectX::TexMetadata& m)
{
    const uint64_t fields[] = { contentHash, static_cast<uint64_t>(usage), srgb ? 1ull : 0ull,
                                static_cast<uint64_t>(m.format), m.width, m.height, m.mipLevels, m.arraySize,
                                2 /* 解析の式の版。HasTransparentAlpha / AverageGB を変えたら上げる */ };
    return HashBytes(reinterpret_cast<const uint8_t*>(fields), sizeof(fields));
}

// 呼ぶ側が g_analysisMutex を持っていること。置き場が変わっていたら索引を読み直す。
bool EnsureAnalysisLoadedLocked()
{
    if (!PlainCache()) return false;
    const std::string dir = CacheDir();
    if (dir.empty()) return false;
    if (dir == g_analysisDir) return true;
    g_analysisDir = dir;
    g_analysis.clear();
    std::ifstream f(dir + kAnalysisFile);
    std::string line;
    while (std::getline(f, line))
    {
        unsigned long long key = 0;
        int alpha = 0, gb = 0;
        float g = 1.0f, b = 1.0f;
        if (sscanf_s(line.c_str(), "%llx %d %d %f %f", &key, &alpha, &gb, &g, &b) == 5)
            g_analysis[key] = TexAnalysis{ alpha != 0, gb != 0, g, b };
    }
    return true;
}

// 起動時の先読み（resource/AssetPrefetch）が裏のスレッドで済ませた解析。ディスクの解析索引（PlainCache 専用）とは別に、
// 配布ゲームでも使うためメモリだけに持つ。キー = 中身のハッシュ + 最終形の寸法・ミップ数・形式（sRGB は外した形に揃える）。
// 値は「用途ごとに ApplyAnalysis が求めるはずの値」をそのまま：アルファ有無は形式に依らず同じ、G/B 平均は
// 形式が sRGB のままの画像 / sRGB を外した画像のそれぞれ（Decompress の結果が形式で変わるため両方を持つ）。
struct PrefetchedAnalysis
{
    bool  hasAlpha = false;
    bool  gbOkSrgb = false, gbOkLin = false;
    float gSrgb = 1.0f, bSrgb = 1.0f, gLin = 1.0f, bLin = 1.0f;
};
std::mutex                                       g_prefAnMutex;
std::unordered_map<std::string, PrefetchedAnalysis> g_prefAnalysis;

std::string PrefetchAnalysisKey(uint64_t contentHash, const DirectX::TexMetadata& m)
{
    char buf[128];
    snprintf(buf, sizeof(buf), "%016llx/%zu/%zu/%zu/%zu/%d", static_cast<unsigned long long>(contentHash),
             m.width, m.height, m.mipLevels, m.arraySize, static_cast<int>(DirectX::MakeLinear(m.format)));
    return buf;
}

// 最終形の画像を解析して tex に控える（キャッシュがあれば引くだけ）。contentHash が 0 ならキャッシュしない。
void ApplyAnalysis(Texture& tex, const DirectX::ScratchImage& img, TextureUsage usage, bool srgb,
                   uint64_t contentHash)
{
    if (usage != TextureUsage::BaseColor && usage != TextureUsage::NonColor) return;
    loadprof::ScopedLoadTimer lt(loadprof::Slot::TexAnalyze);

    if (contentHash != 0 && img.GetImageCount() != 0)
    {
        PrefetchedAnalysis pa;
        bool have = false;
        {
            std::lock_guard lock(g_prefAnMutex);
            if (!g_prefAnalysis.empty())
            {
                const auto it = g_prefAnalysis.find(PrefetchAnalysisKey(contentHash, img.GetMetadata()));
                if (it != g_prefAnalysis.end()) { pa = it->second; have = true; }
            }
        }
        if (have)
        {
            // 検証用（環境変数 DX12E_VERIFY_PREFETCH=1）: 先読みの値を、本体の求め方（下）の結果と突き合わせて、食い違いを警告する。
            static const bool verify = [] { char b[8] = {}; return GetEnvironmentVariableA("DX12E_VERIFY_PREFETCH", b, sizeof(b)) > 0 && b[0] == '1'; }();
            if (verify)
            {
                static std::atomic<int> checked{0}, bad{0};
                bool same = true;
                if (usage == TextureUsage::BaseColor) same = (TextureLoader::HasTransparentAlpha(img) == pa.hasAlpha);
                else
                {
                    float g = 0, b = 0;
                    const bool ok = TextureLoader::AverageGB(img, g, b);
                    const bool s = DirectX::IsSRGB(img.GetMetadata().format);
                    same = (ok == (s ? pa.gbOkSrgb : pa.gbOkLin)) && (!ok || (g == (s ? pa.gSrgb : pa.gLin) && b == (s ? pa.bSrgb : pa.bLin)));
                }
                ++checked;
                if (!same) { ++bad; Logger::Warn("先読みの解析が本体の結果と食い違います（usage={}）", static_cast<int>(usage)); }
                if (checked % 100 == 0) Logger::Info("先読みの解析の検証: {} 件中 食い違い {} 件", checked.load(), bad.load());
            }
            if (usage == TextureUsage::BaseColor) tex.SetHasTransparentAlpha(pa.hasAlpha);
            else
            {
                const bool s = DirectX::IsSRGB(img.GetMetadata().format);
                if (s ? pa.gbOkSrgb : pa.gbOkLin) tex.SetChannelAverages(s ? pa.gSrgb : pa.gLin, s ? pa.bSrgb : pa.bLin);
            }
            return;
        }
    }

    const uint64_t key = contentHash ? AnalysisKey(contentHash, usage, srgb, img.GetMetadata()) : 0;
    TexAnalysis a;
    bool found = false;
    if (key != 0)
    {
        std::lock_guard lock(g_analysisMutex);
        if (EnsureAnalysisLoadedLocked())
            if (auto it = g_analysis.find(key); it != g_analysis.end()) { a = it->second; found = true; }
    }
    if (!found)
    {
        // アルベドだけ、最終形（キャッシュ読み込み / BC 圧縮後を含む）で判定する。
        if (usage == TextureUsage::BaseColor)
            a.hasAlpha = TextureLoader::HasTransparentAlpha(img);
        // metalRoughness 等の非カラー: G/B の平均を控える（G-Buffer の代表値。ModelLoader 参照）。
        if (usage == TextureUsage::NonColor)
            a.hasGB = TextureLoader::AverageGB(img, a.g, a.b);
        if (key != 0)
        {
            std::lock_guard lock(g_analysisMutex);
            if (EnsureAnalysisLoadedLocked())
            {
                g_analysis[key] = a;
                // 追記だけ（同じキーが重複しても読むときに後勝ち）。書けなくても次回また解析するだけ。
                if (std::ofstream f(g_analysisDir + kAnalysisFile, std::ios::app); f)
                {
                    char buf[96];
                    snprintf(buf, sizeof(buf), "%016llx %d %d %.6f %.6f\n",
                             static_cast<unsigned long long>(key), a.hasAlpha ? 1 : 0, a.hasGB ? 1 : 0, a.g, a.b);
                    f << buf;
                }
            }
        }
    }
    if (usage == TextureUsage::BaseColor) tex.SetHasTransparentAlpha(a.hasAlpha);
    if (usage == TextureUsage::NonColor && a.hasGB) tex.SetChannelAverages(a.g, a.b);
}

} // namespace

std::string TextureLoader::NormalizeCacheKeyPath(const std::string& key)
{
    return NormalizeCacheKey(key);
}

void TextureLoader::PrefetchAnalysis(const uint8_t* data, size_t size)
{
    using namespace DirectX;
    // BC 圧縮済みで、ミップ付きの DDS だけ（LoadFromMemory がそのまま使う形。読み込み後に形が変わるものは先読みしない）。
    if (!data || size < 4 || data[0] != 'D' || data[1] != 'D' || data[2] != 'S' || data[3] != ' ') return;
    ScratchImage img;
    if (FAILED(LoadFromDDSMemory(data, size, DDS_FLAGS_NONE, nullptr, img)) || img.GetImageCount() == 0) return;
    const TexMetadata meta = img.GetMetadata();
    if (!IsCompressed(meta.format) || meta.mipLevels <= 1 || meta.arraySize != 1 || meta.depth != 1) return;

    const uint64_t h = HashBytes(data, size);
    const std::string key = PrefetchAnalysisKey(h, meta);
    {
        std::lock_guard lock(g_prefAnMutex);
        if (g_prefAnalysis.count(key)) return;
    }
    PrefetchedAnalysis pa;
    pa.hasAlpha = TextureLoader::HasTransparentAlpha(img);
    pa.gbOkSrgb = TextureLoader::AverageGB(img, pa.gSrgb, pa.bSrgb);
    if (IsSRGB(meta.format))
    {
        ScratchImage lin;
        if (SUCCEEDED(lin.Initialize(meta)) && lin.GetPixelsSize() == img.GetPixelsSize())
        {
            std::memcpy(lin.GetPixels(), img.GetPixels(), img.GetPixelsSize());
            lin.OverrideFormat(MakeLinear(meta.format));
            pa.gbOkLin = TextureLoader::AverageGB(lin, pa.gLin, pa.bLin);
        }
        else
            return;   // 作れなければ先読みしない（本体が自分で解析する）
    }
    else
    {
        pa.gbOkLin = pa.gbOkSrgb; pa.gLin = pa.gSrgb; pa.bLin = pa.bSrgb;
    }
    std::lock_guard lock(g_prefAnMutex);
    g_prefAnalysis.emplace(key, pa);
}

void TextureLoader::ClearPrefetchedAnalysis()
{
    std::lock_guard lock(g_prefAnMutex);
    g_prefAnalysis.clear();
}

bool TextureLoader::WriteBakeList(const std::string& listPath)
{
    std::lock_guard<std::mutex> lock(g_bakeMutex);
    std::ofstream f(PathResolver::Utf8ToWide(listPath), std::ios::binary | std::ios::trunc);
    if (!f) return false;
    for (const std::string& n : g_bakeUsed) f << n << "\n";
    return static_cast<bool>(f);
}

uint64_t TextureLoader::ContentHashForCacheKey(const std::wstring& filePath)
{
    return HashFileContents(filePath);
}

TextureLoader::PrewarmResult TextureLoader::PrewarmCompressedCache(
    const std::wstring& filePath, bool srgb, TextureUsage usage, uint32_t maxDimension)
{
    // LoadFromFile の「デコード → 縮小 → ミップ生成 → BC 圧縮 → .texcache へ .dds を書く」
    // までをそのままやって、結果を捨てる関数。D3D12 には一切触らないので
    // どのスレッドからでも呼べる（ここが GPU リソースを作らないことがワーカー化の前提）。
    // 実際の読み込みはこの後 LoadFromFile が走ったときにキャッシュヒットで済む。

    const size_t dotPos = filePath.find_last_of(L'.');
    const std::wstring ext = (dotPos != std::wstring::npos) ? filePath.substr(dotPos) : L"";
    if (ext == L".dds" || ext == L".DDS") return PrewarmResult::Skipped;  // 既に BC
    if (usage == TextureUsage::Unknown)   return PrewarmResult::Skipped;  // 圧縮対象外

    std::string pathStr;
    {
        int sz = WideCharToMultiByte(CP_UTF8, 0, filePath.c_str(), -1, nullptr, 0, nullptr, nullptr);
        if (sz > 1)
        {
            pathStr.assign(static_cast<size_t>(sz), '\0');
            WideCharToMultiByte(CP_UTF8, 0, filePath.c_str(), -1, pathStr.data(), sz, nullptr, nullptr);
            pathStr.pop_back();
        }
    }
    if (pathStr.empty()) return PrewarmResult::Failed;

    const uint64_t contentHash = TextureLoader::ContentHashForCacheKey(filePath);
    if (contentHash == 0) return PrewarmResult::Failed;

    // 既にキャッシュがあるなら何もしない（起動のたびに全部を作り直さないための最重要分岐）。
    {
        DirectX::TexMetadata srcMeta{};
        DirectX::ScratchImage probe;
        if (SUCCEEDED(DirectX::GetMetadataFromWICFile(filePath.c_str(), DirectX::WIC_FLAGS_NONE, srcMeta))
            && TryLoadCachedCompressed(srcMeta, usage, srgb, contentHash, pathStr, false,
                                       NeedsSrgbStrip(srcMeta, srgb), probe))
        {
            return PrewarmResult::AlreadyCached;
        }
    }

    DirectX::ScratchImage scratch;
    if (FAILED(DirectX::LoadFromWICFile(filePath.c_str(), DirectX::WIC_FLAGS_NONE, nullptr, scratch)))
        return PrewarmResult::Failed;
    const bool srgbStripped = StripSrgbForLinear(scratch, srgb);   // ★縮小・ミップ・圧縮より前

    DownscaleIfLarger(scratch, maxDimension);
    EnsureMipChain(scratch, srgb);
    CompressInPlace(scratch, usage, srgb, contentHash, pathStr, false, srgbStripped);   // ここで .texcache へ書かれる
    return PrewarmResult::Compressed;
}

void TextureLoader::SetCompressionMode(int mode)
{
    g_compressionMode.store((mode < 0) ? 0 : (mode > 2 ? 2 : mode));
}

TextureLoader::CacheStats TextureLoader::TakeCacheStats()
{
    CacheStats s;
    s.pakHit       = g_cachePakHit.exchange(0);
    s.diskHit      = g_cacheDiskHit.exchange(0);
    s.miss         = g_cacheMiss.exchange(0);
    s.unknownUsage = g_cacheUnknownUsage.exchange(0);
    return s;
}

TextureLoader::CompressionMode TextureLoader::GetCompressionMode()
{
    return static_cast<CompressionMode>(g_compressionMode.load());
}

bool TextureLoader::IsCompressionEnabled()
{
    return g_compressionMode.load() != 0;
}

// 読み込み時に指定した色空間を、実際のリソース形式へ確定させる。
//
// ★ここが素直に見えて素直でない箇所。
//   以前は `srgb ? MakeSRGB(fmt) : fmt` だった。つまり srgb=false は
//   「sRGB を付けない」だけで「sRGB を外す」ことができなかった。
//   ソース画像のメタデータが最初から _SRGB だと（最近の書き出しツールは
//   法線や ORM にも sRGB チャンクを埋めてくる）、リニアで読んだつもりの
//   テクスチャが GPU 側で sRGB デコードされる。
//   法線なら 0.5 が 0.21 になり、ORM なら粗さと金属度がまるごとずれる。
//   ライティングが静かに壊れるだけでエラーは出ない。
//
//   ★BC 圧縮が効く経路も無事ではなかった（2026-10-17）。形式は SelectCompressedFormat が明示するが、
//   圧縮前の Convert（_SRGB → _UNORM）が値そのものを sRGB→リニアで化かしていた（128 → 55）。
//   そちらは読み込み直後の StripSrgbForLinear で塞いである。ここ（ビューの形式）は圧縮が省かれる経路
//   ――圧縮 OFF、4 の倍数でないサイズ、ConvertForCompression の失敗――の受け皿。
DXGI_FORMAT TextureLoader::SelectViewFormat(DXGI_FORMAT fmt, bool srgb)
{
    return srgb ? DirectX::MakeSRGB(fmt) : DirectX::MakeLinear(fmt);
}

// 理由は無名名前空間の NeedsSrgbStrip / StripSrgbForLinear のコメント（ConvertForCompression の直前）
bool TextureLoader::NeedsSrgbStrip(const DirectX::TexMetadata& meta, bool srgb)
{
    return !srgb && DirectX::IsSRGB(meta.format);
}

bool TextureLoader::StripSrgbForLinear(DirectX::ScratchImage& scratch, bool srgb)
{
    if (scratch.GetImageCount() == 0 || !NeedsSrgbStrip(scratch.GetMetadata(), srgb))
        return false;
    scratch.OverrideFormat(DirectX::MakeLinear(scratch.GetMetadata().format));
    return true;
}

DXGI_FORMAT TextureLoader::SelectCompressedFormat(TextureUsage usage, DXGI_FORMAT srcFormat, bool srgb)
{
    if (usage == TextureUsage::Unknown)
        return DXGI_FORMAT_UNKNOWN;

    // HDR(.hdr / float 系) は色数を潰さない BC6H へ。用途より元データの型を優先する。
    if (DirectX::FormatDataType(srcFormat) == DirectX::FORMAT_TYPE_FLOAT)
        return DXGI_FORMAT_BC6H_UF16;

    switch (usage)
    {
    case TextureUsage::BaseColor:
        // アルベドは BC7。sRGB で読む経路なら _SRGB 版（BC1 でも良いが画質重視でまず BC7）。
        return srgb ? DXGI_FORMAT_BC7_UNORM_SRGB : DXGI_FORMAT_BC7_UNORM;
    case TextureUsage::Normal:
        // 法線は 2ch の BC5（RG）。z は PBR.hlsli の PerturbNormal が再構成する。
        return DXGI_FORMAT_BC5_UNORM;
    case TextureUsage::NonColor:
        return DXGI_FORMAT_BC7_UNORM;
    default:
        return DXGI_FORMAT_UNKNOWN;
    }
}

bool TextureLoader::HasTransparentAlpha(const DirectX::ScratchImage& image)
{
    if (image.GetImageCount() == 0) return false;
    if (!DirectX::HasAlpha(image.GetMetadata().format)) return false;
    return !image.IsAlphaAllOpaque();
}

bool TextureLoader::AverageGB(const DirectX::ScratchImage& image, float& outG, float& outB)
{
    if (image.GetImageCount() == 0) return false;
    const DirectX::TexMetadata& md = image.GetMetadata();
    // 長辺 64 以下の最初の mip（無ければ最小 mip）。全画素を読むより桁違いに安く、平均はほぼ変わらない。
    size_t mip = md.mipLevels - 1;
    for (size_t m = 0; m < md.mipLevels; ++m)
        if ((std::max)(std::max<size_t>(md.width >> m, 1), std::max<size_t>(md.height >> m, 1)) <= 64) { mip = m; break; }
    const DirectX::Image* src = image.GetImage(mip, 0, 0);
    if (!src) return false;
    DirectX::ScratchImage tmp;
    const DirectX::Image* img = src;
    if (DirectX::IsCompressed(src->format))
    {
        if (FAILED(DirectX::Decompress(*src, DXGI_FORMAT_R32G32B32A32_FLOAT, tmp))) return false;
        img = tmp.GetImage(0, 0, 0);
    }
    else if (src->format != DXGI_FORMAT_R32G32B32A32_FLOAT)
    {
        if (FAILED(DirectX::Convert(*src, DXGI_FORMAT_R32G32B32A32_FLOAT, DirectX::TEX_FILTER_DEFAULT,
                                    DirectX::TEX_THRESHOLD_DEFAULT, tmp))) return false;
        img = tmp.GetImage(0, 0, 0);
    }
    if (!img || img->width == 0 || img->height == 0) return false;
    double g = 0.0, b = 0.0;
    for (size_t y = 0; y < img->height; ++y)
    {
        const float* row = reinterpret_cast<const float*>(img->pixels + y * img->rowPitch);
        for (size_t x = 0; x < img->width; ++x) { g += row[x * 4 + 1]; b += row[x * 4 + 2]; }
    }
    const double n = static_cast<double>(img->width * img->height);
    outG = static_cast<float>(g / n);
    outB = static_cast<float>(b / n);
    return true;
}

bool TextureLoader::IsCompressibleSize(size_t width, size_t height, size_t arraySize, size_t depth)
{
    // D3D12 はブロック圧縮テクスチャの最上位 mip に 4 の倍数を要求する。
    // キューブ/配列/3D はこのローダの圧縮対象外（IBL は別経路で焼き済み .dds を読む）。
    if (arraySize != 1 || depth != 1) return false;
    if (width < 4 || height < 4) return false;
    if ((width % 4) != 0 || (height % 4) != 0) return false;
    return true;
}

bool TextureLoader::ComputeDownscale(size_t width, size_t height, uint32_t maxDim,
                                     size_t& outWidth, size_t& outHeight)
{
    if (maxDim == 0 || width == 0 || height == 0) return false;

    const size_t longSide = (std::max)(width, height);
    if (longSide <= maxDim) return false;

    const double scale = static_cast<double>(maxDim) / static_cast<double>(longSide);
    size_t nw = static_cast<size_t>(static_cast<double>(width) * scale);
    size_t nh = static_cast<size_t>(static_cast<double>(height) * scale);
    // 極端なアスペクト比（8192x1 等）で短辺が 0 に落ちると Resize が失敗する
    if (nw < 1) nw = 1;
    if (nh < 1) nh = 1;

    outWidth  = nw;
    outHeight = nh;
    return true;
}

TextureProbeInfo TextureLoader::Probe(const std::wstring& filePath)
{
    TextureProbeInfo info;
    DirectX::TexMetadata meta{};
    const HRESULT hr = LoadMetadataByExt(filePath, meta);
    if (FAILED(hr))
    {
        char buf[64];
        snprintf(buf, sizeof(buf), "metadata load failed (hr=0x%08X)", static_cast<unsigned>(hr));
        info.error = buf;
        return info;
    }
    info.width     = static_cast<uint32_t>(meta.width);
    info.height    = static_cast<uint32_t>(meta.height);
    info.mipLevels = static_cast<uint32_t>(meta.mipLevels);
    info.arraySize = static_cast<uint32_t>(meta.arraySize);
    info.format    = DxgiFormatName(meta.format);
    info.isCubemap = meta.IsCubemap();
    info.ok = true;
    return info;
}

bool TextureLoader::ConvertToPng(const std::wstring& srcPath, const std::wstring& dstPngPath,
                                 uint32_t maxSize, std::string& outError,
                                 uint32_t& outWidth, uint32_t& outHeight)
{
    using namespace DirectX;
    ScratchImage scratch;
    HRESULT hr = LoadScratchByExt(srcPath, scratch);
    if (FAILED(hr)) { outError = "load failed"; return false; }

    // BC 圧縮はまずデコード
    if (IsCompressed(scratch.GetMetadata().format))
    {
        ScratchImage decompressed;
        hr = Decompress(scratch.GetImages(), scratch.GetImageCount(), scratch.GetMetadata(),
                        DXGI_FORMAT_R8G8B8A8_UNORM, decompressed);
        if (FAILED(hr)) { outError = "decompress failed"; return false; }
        scratch = std::move(decompressed);
    }
    // PNG 保存できる 8bit RGBA へ(HDR は 0..1 クランプ)
    if (scratch.GetMetadata().format != DXGI_FORMAT_R8G8B8A8_UNORM)
    {
        ScratchImage converted;
        hr = Convert(scratch.GetImages(), scratch.GetImageCount(), scratch.GetMetadata(),
                     DXGI_FORMAT_R8G8B8A8_UNORM, TEX_FILTER_DEFAULT, TEX_THRESHOLD_DEFAULT, converted);
        if (FAILED(hr)) { outError = "format convert failed"; return false; }
        scratch = std::move(converted);
    }
    // 長辺 maxSize 超は縮小(AI に見せる用途なのでフル解像度は不要)
    {
        const TexMetadata& meta = scratch.GetMetadata();
        const size_t longSide = (std::max)(meta.width, meta.height);
        if (maxSize > 0 && longSide > maxSize)
        {
            const double scale = static_cast<double>(maxSize) / static_cast<double>(longSide);
            size_t nw = static_cast<size_t>(static_cast<double>(meta.width) * scale);
            size_t nh = static_cast<size_t>(static_cast<double>(meta.height) * scale);
            if (nw < 1) nw = 1;
            if (nh < 1) nh = 1;
            ScratchImage resized;
            hr = Resize(scratch.GetImages(), scratch.GetImageCount(), meta,
                        nw, nh, TEX_FILTER_DEFAULT, resized);
            if (FAILED(hr)) { outError = "resize failed"; return false; }
            scratch = std::move(resized);
        }
    }
    const Image* img = scratch.GetImage(0, 0, 0);   // キューブ/配列は先頭面のみ
    if (!img) { outError = "no image"; return false; }
    hr = SaveToWICFile(*img, WIC_FLAGS_NONE, GetWICCodec(WIC_CODEC_PNG), dstPngPath.c_str());
    if (FAILED(hr)) { outError = "png save failed"; return false; }
    outWidth  = static_cast<uint32_t>(img->width);
    outHeight = static_cast<uint32_t>(img->height);
    return true;
}

// Prepare の成果物。ScratchImage が画素を持ち、subs はその中を指す（PreparedTexture を動かさない・shared_ptr のまま渡す）。
struct TextureLoader::PreparedTexture
{
    DirectX::ScratchImage              scratch;
    D3D12_RESOURCE_DESC                desc{};
    std::vector<D3D12_SUBRESOURCE_DATA> subs;
    bool  hasAlpha = false;      // ApplyAnalysis の結果（Commit で Texture へ写す）
    float avgG = 1.0f, avgB = 1.0f;
    uint64_t bytes = 0;
};

namespace
{
// 最終形の画像 → 転送の準備（desc / subresource / 解析）。Prepare 2 本の共通の後段。
std::shared_ptr<TextureLoader::PreparedTexture> BuildPrepared(DirectX::ScratchImage&& scratchImage, bool srgb,
                                                              TextureUsage usage, uint64_t contentHash)
{
    auto p = std::make_shared<TextureLoader::PreparedTexture>();
    p->scratch = std::move(scratchImage);

    const DirectX::TexMetadata meta = p->scratch.GetMetadata();
    const DXGI_FORMAT format = TextureLoader::SelectViewFormat(meta.format, srgb);

    D3D12_RESOURCE_DESC& rd = p->desc;
    rd.Dimension          = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Alignment          = 0;
    rd.Width              = static_cast<UINT64>(meta.width);
    rd.Height             = static_cast<UINT>(meta.height);
    rd.DepthOrArraySize   = static_cast<UINT16>(meta.arraySize);
    rd.MipLevels          = static_cast<UINT16>(meta.mipLevels);
    rd.Format             = format;
    rd.SampleDesc.Count   = 1;
    rd.SampleDesc.Quality = 0;
    rd.Layout             = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    rd.Flags              = D3D12_RESOURCE_FLAG_NONE;

    p->subs = BuildSubresources(p->scratch);
    if (p->subs.empty())
    {
        Logger::Error("ScratchImage から画像データを取得できません");
        return nullptr;
    }
    p->bytes = static_cast<uint64_t>(p->scratch.GetPixelsSize());

    // 透明の有無・G/B 平均（Texture へ直接書く ApplyAnalysis を、GPU を持たない入れ物へ書かせて値だけ控える）
    Texture holder;
    ApplyAnalysis(holder, p->scratch, usage, srgb, contentHash);
    p->hasAlpha = holder.HasTransparentAlpha();
    p->avgG     = holder.AverageG();
    p->avgB     = holder.AverageB();

    Logger::Debug("Texture prepared: {}x{}, mips={}, format={}",
                  static_cast<u32>(meta.width), static_cast<u32>(meta.height),
                  static_cast<u32>(meta.mipLevels), static_cast<u32>(format));
    return p;
}
} // namespace

void TextureLoader::SetCompressOnWorker(bool on) { t_compressOnWorker = on; }
void TextureLoader::SetWorkerCompressThreads(int n) { g_workerCompressThreads.store(n < 0 ? 0 : n); }

uint64_t TextureLoader::PreparedUploadBytes(const PreparedTexture& prepared) { return prepared.bytes; }

std::unique_ptr<Texture> TextureLoader::CommitPrepared(GraphicsDevice& device, ID3D12GraphicsCommandList* cmdList,
                                                       PreparedTexture& p)
{
    auto texture = std::make_unique<Texture>();
    {
        loadprof::ScopedLoadTimer lt(loadprof::Slot::TexUpload);
        texture->Initialize(device, cmdList, p.desc, p.subs.data(), static_cast<u32>(p.subs.size()));
    }
    texture->SetHasTransparentAlpha(p.hasAlpha);
    texture->SetChannelAverages(p.avgG, p.avgB);
    return texture;
}

std::unique_ptr<Texture> TextureLoader::LoadFromFile(
    GraphicsDevice& device,
    ID3D12GraphicsCommandList* cmdList,
    const std::wstring& filePath,
    bool srgb,
    TextureUsage usage,
    uint32_t maxDimension)
{
    auto prepared = PrepareFromFile(filePath, srgb, usage, maxDimension);
    if (!prepared) return nullptr;
    return CommitPrepared(device, cmdList, *prepared);
}

std::shared_ptr<TextureLoader::PreparedTexture> TextureLoader::PrepareFromFile(
    const std::wstring& filePath,
    bool srgb,
    TextureUsage usage,
    uint32_t maxDimension)
{
    DirectX::ScratchImage scratchImage;

    // 拡張子で読み込み方法を判定(拡張子なしパスでも out_of_range を投げない)
    const size_t dotPos = filePath.find_last_of(L'.');
    const std::wstring ext = (dotPos != std::wstring::npos) ? filePath.substr(dotPos) : L"";

    const bool isDds = (ext == L".dds" || ext == L".DDS");

    // wstring → UTF-8（ログ / 圧縮キャッシュのキーで使う）
    std::string pathStr;
    {
        int sz = WideCharToMultiByte(CP_UTF8, 0, filePath.c_str(), -1, nullptr, 0, nullptr, nullptr);
        if (sz > 1)
        {
            pathStr.assign(static_cast<size_t>(sz), '\0');
            WideCharToMultiByte(CP_UTF8, 0, filePath.c_str(), -1, pathStr.data(), sz, nullptr, nullptr);
            pathStr.pop_back();
        }
    }

    // キャッシュキー = ファイルの中身のハッシュ。パスや更新時刻は混ぜない
    //（混ぜると git checkout のたびに全ミスする。ContentHashForCacheKey のコメント参照）。
    uint64_t contentHash = 0;
    if (!isDds && usage != TextureUsage::Unknown)
    {
        loadprof::ScopedLoadTimer lt(loadprof::Slot::TexHash);
        contentHash = TextureLoader::ContentHashForCacheKey(filePath);
    }

    // ★ デコードより先に BC 圧縮キャッシュを引く（LoadFromMemory 側と同じ理由）。
    //   ヘッダだけ読めばキーが組めるので、ヒットすればデコードもミップ生成も不要。
    bool fromCache = false;
    if (!isDds && usage != TextureUsage::Unknown)
    {
        loadprof::ScopedLoadTimer lt(loadprof::Slot::TexCacheRead);
        DirectX::TexMetadata srcMeta{};
        fromCache = SUCCEEDED(DirectX::GetMetadataFromWICFile(
                        filePath.c_str(), DirectX::WIC_FLAGS_NONE, srcMeta))
                 && TryLoadCachedCompressed(srcMeta, usage, srgb, contentHash, pathStr,
                                            false, NeedsSrgbStrip(srcMeta, srgb), scratchImage);
    }

    if (!fromCache)
    {
        loadprof::ScopedLoadTimer lt(loadprof::Slot::TexDecode);
        HRESULT hr = isDds
            ? DirectX::LoadFromDDSFile(filePath.c_str(), DirectX::DDS_FLAGS_NONE, nullptr, scratchImage)
            : DirectX::LoadFromWICFile(filePath.c_str(), DirectX::WIC_FLAGS_NONE, nullptr, scratchImage);

        if (FAILED(hr))
        {
            Logger::Error("テクスチャの読み込みに失敗しました: {}", pathStr);
            return nullptr;
        }
        // ★リニアで読む画像の sRGB の印は、縮小・ミップ・圧縮より前に外す（StripSrgbForLinear のコメント）
        const bool srgbStripped = StripSrgbForLinear(scratchImage, srgb);

        // ★縮小はミップ生成より前。後だとフルサイズのミップ鎖を一度作ってから捨てることになる。
        DownscaleIfLarger(scratchImage, maxDimension);

        // mip が無ければ生成（メタデータは生成後に取り直す）
        EnsureMipChain(scratchImage, srgb);

        // BC 圧縮（キャッシュ経由）。キャッシュキーはファイルの中身のハッシュ。
        if (usage != TextureUsage::Unknown)
            CompressInPlace(scratchImage, usage, srgb, contentHash, pathStr, false, srgbStripped);
    }

    // 透明の有無・G/B 平均（解析キャッシュ経由）。DDS 入力は BC キャッシュのキーを作っていないのでここで中身を見る。
    if (contentHash == 0 && (usage == TextureUsage::BaseColor || usage == TextureUsage::NonColor))
        contentHash = TextureLoader::ContentHashForCacheKey(filePath);
    // 全 subresource（arraySize×mip）をアップロード用に控える
    return BuildPrepared(std::move(scratchImage), srgb, usage, contentHash);
}

std::unique_ptr<Texture> TextureLoader::LoadCubeFromFile(
    GraphicsDevice& device,
    ID3D12GraphicsCommandList* cmdList,
    const std::wstring& filePath,
    bool srgb)
{
    auto toUtf8 = [](const std::wstring& w) -> std::string {
        int sz = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
        if (sz <= 1) return std::string{};
        std::string s(static_cast<size_t>(sz), '\0');
        WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), sz, nullptr, nullptr);
        s.pop_back();
        return s;
    };

    const size_t dotPos = filePath.find_last_of(L'.');
    const std::wstring ext = (dotPos != std::wstring::npos) ? filePath.substr(dotPos) : L"";
    if (!(ext == L".dds" || ext == L".DDS"))
    {
        Logger::Error("LoadCubeFromFile: キューブマップは .dds のみ対応です: {}", toUtf8(filePath));
        return nullptr;
    }

    DirectX::ScratchImage scratchImage;
    HRESULT hr = DirectX::LoadFromDDSFile(filePath.c_str(),
        DirectX::DDS_FLAGS_NONE, nullptr, scratchImage);
    if (FAILED(hr))
    {
        Logger::Error("キューブマップ DDS の読み込みに失敗しました: {}", toUtf8(filePath));
        return nullptr;
    }

    DirectX::TexMetadata meta = scratchImage.GetMetadata();
    if (!meta.IsCubemap() || meta.arraySize != 6)
    {
        Logger::Error("LoadCubeFromFile: 6面キューブマップではありません: {}", toUtf8(filePath));
        return nullptr;
    }

    DXGI_FORMAT format = TextureLoader::SelectViewFormat(meta.format, srgb);

    D3D12_RESOURCE_DESC resourceDesc = {};
    resourceDesc.Dimension          = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    resourceDesc.Alignment          = 0;
    resourceDesc.Width              = static_cast<UINT64>(meta.width);
    resourceDesc.Height             = static_cast<UINT>(meta.height);
    resourceDesc.DepthOrArraySize   = 6;
    resourceDesc.MipLevels          = static_cast<UINT16>(meta.mipLevels);
    resourceDesc.Format             = format;
    resourceDesc.SampleDesc.Count   = 1;
    resourceDesc.SampleDesc.Quality = 0;
    resourceDesc.Layout             = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    resourceDesc.Flags              = D3D12_RESOURCE_FLAG_NONE;

    // 6 面 × 全 mip ぶんの subresource を ScratchImage から手動で組む。
    // D3D12 のサブリソース順序は item(face) major, mip minor:
    //   subresource = face * mipLevels + mip
    const size_t mipLevels = meta.mipLevels;
    std::vector<D3D12_SUBRESOURCE_DATA> subs(6 * mipLevels);
    for (size_t face = 0; face < 6; ++face)
    {
        for (size_t mip = 0; mip < mipLevels; ++mip)
        {
            const DirectX::Image* img = scratchImage.GetImage(mip, face, 0);
            if (!img)
            {
                Logger::Error("LoadCubeFromFile: 画像がありません（face={}, mip={}）: {}",
                              static_cast<u32>(face), static_cast<u32>(mip), toUtf8(filePath));
                return nullptr;
            }
            auto& sd      = subs[face * mipLevels + mip];
            sd.pData      = img->pixels;
            sd.RowPitch   = static_cast<LONG_PTR>(img->rowPitch);
            sd.SlicePitch = static_cast<LONG_PTR>(img->slicePitch);
        }
    }

    auto texture = std::make_unique<Texture>();
    texture->Initialize(device, cmdList, resourceDesc, subs.data(), static_cast<u32>(subs.size()));

    Logger::Debug("Cube texture loaded: {}x{}, mips={}, format={}",
                 static_cast<u32>(meta.width), static_cast<u32>(meta.height),
                 static_cast<u32>(meta.mipLevels), static_cast<u32>(format));

    return texture;
}

std::unique_ptr<Texture> TextureLoader::LoadFromMemory(
    GraphicsDevice& device,
    ID3D12GraphicsCommandList* cmdList,
    const uint8_t* data, size_t dataSize,
    const char* formatHint,
    bool srgb,
    TextureUsage usage,
    const std::string& cacheKey,
    uint32_t maxDimension)
{
    auto prepared = PrepareFromMemory(data, dataSize, formatHint, srgb, usage, cacheKey, maxDimension);
    if (!prepared) return nullptr;
    return CommitPrepared(device, cmdList, *prepared);
}

std::shared_ptr<TextureLoader::PreparedTexture> TextureLoader::PrepareFromMemory(
    const uint8_t* data, size_t dataSize,
    const char* formatHint,
    bool srgb,
    TextureUsage usage,
    const std::string& cacheKey,
    uint32_t maxDimension)
{
    DirectX::ScratchImage scratchImage;

    HRESULT hr = S_OK;
    std::string hint = formatHint ? formatHint : "";

    // 拡張子ヒントより中身を優先する（配布 pak に圧縮済み .dds を "foo.png" の名前で
    // 入れても読めるようにするため。DDS のマジックは先頭 4 バイトの "DDS "）。
    const bool ddsMagic = (dataSize >= 4 && data[0] == 'D' && data[1] == 'D' &&
                           data[2] == 'S' && data[3] == ' ');
    const bool isDds = (hint == "dds" || ddsMagic);

    // ★ BC 圧縮キャッシュは「デコードする前」に引く。
    //   ヒットするなら PNG のデコード(2048² で RGBA 16MB)とミップ生成が丸ごと不要になる。
    //   以前はデコード＋ミップ生成を済ませてから CompressInPlace の中で判定していたため、
    //   キャッシュが効いていても 1 枚あたり 143〜169ms 払って結果を捨てていた
    //   （Nocturne の 70 枚で実測 3.2 秒）。ヘッダだけ読めばキーは組める。
    bool fromCache = false;
    uint64_t contentHash = 0;
    if (!isDds && usage == TextureUsage::Unknown) ++g_cacheUnknownUsage;   // 用途不明 = BC キャッシュを引かず毎回デコード
    if (!isDds && usage != TextureUsage::Unknown)
    {
        loadprof::ScopedLoadTimer lt(loadprof::Slot::TexHash);
        contentHash = HashBytes(data, dataSize);
    }
    if (!isDds && usage != TextureUsage::Unknown)
    {
        loadprof::ScopedLoadTimer lt(loadprof::Slot::TexCacheRead);
        DirectX::TexMetadata srcMeta{};
        fromCache = SUCCEEDED(DirectX::GetMetadataFromWICMemory(
                        data, dataSize, DirectX::WIC_FLAGS_NONE, srcMeta))
                 && TryLoadCachedCompressed(srcMeta, usage, srgb, contentHash, cacheKey,
                                            false, NeedsSrgbStrip(srcMeta, srgb), scratchImage);
    }

    if (!fromCache)
    {
        loadprof::ScopedLoadTimer lt(loadprof::Slot::TexDecode);
        if (isDds)
        {
            hr = DirectX::LoadFromDDSMemory(data, dataSize,
                DirectX::DDS_FLAGS_NONE, nullptr, scratchImage);
        }
        else
        {
            // jpg, png 等は WIC で読める
            hr = DirectX::LoadFromWICMemory(data, dataSize,
                DirectX::WIC_FLAGS_NONE, nullptr, scratchImage);
        }

        if (FAILED(hr))
        {
            Logger::Error("埋め込みテクスチャの読み込みに失敗しました（format={}）", hint);
            return nullptr;
        }
        const bool srgbStripped = StripSrgbForLinear(scratchImage, srgb);   // ★縮小・ミップ・圧縮より前

        // ★縮小はミップ生成より前（LoadFromFile と同じ）
        DownscaleIfLarger(scratchImage, maxDimension);

        // mip が無ければ生成（メタデータは生成後に取り直す）
        EnsureMipChain(scratchImage, srgb);

        // BC 圧縮（キャッシュ経由）。元バイト列のハッシュをキーにするので、
        // ディスクモード(ルーズファイル)でも pak モードでも同じ判定になる。
        if (usage != TextureUsage::Unknown)
            CompressInPlace(scratchImage, usage, srgb, contentHash, cacheKey, false, srgbStripped);
    }

    // 透明の有無・G/B 平均（解析キャッシュ経由）。DDS 入力は BC キャッシュのキーを作っていないのでここで中身を見る。
    if (contentHash == 0 && (usage == TextureUsage::BaseColor || usage == TextureUsage::NonColor))
    {
        loadprof::ScopedLoadTimer lt(loadprof::Slot::TexHash);
        contentHash = HashBytes(data, dataSize);
    }
    return BuildPrepared(std::move(scratchImage), srgb, usage, contentHash);
}

bool TextureLoader::ComposeOrmPng(const uint8_t* mrData, size_t mrSize,
                                  const uint8_t* aoData, size_t aoSize,
                                  std::vector<uint8_t>& outPng, std::string& outError)
{
    using namespace DirectX;
    // 生バイトのまま RGBA8 へ。sRGB 指定の画像も変換（ガンマ解除）はしない（通常の NonColor 読み込みと同じ扱い）。
    auto decode = [&](const uint8_t* d, size_t n, ScratchImage& out) -> bool {
        ScratchImage raw;
        if (!d || n == 0 || FAILED(LoadFromWICMemory(d, n, WIC_FLAGS_NONE, nullptr, raw))) return false;
        raw.OverrideFormat(MakeLinear(raw.GetMetadata().format));
        if (raw.GetMetadata().format == DXGI_FORMAT_R8G8B8A8_UNORM) { out = std::move(raw); return true; }
        return SUCCEEDED(Convert(raw.GetImages(), raw.GetImageCount(), raw.GetMetadata(),
                                 DXGI_FORMAT_R8G8B8A8_UNORM, TEX_FILTER_DEFAULT, TEX_THRESHOLD_DEFAULT, out));
    };

    ScratchImage ao, mr;
    if (!decode(aoData, aoSize, ao)) { outError = "AO 画像をデコードできません"; return false; }
    const bool hasMr = (mrData != nullptr);
    if (hasMr && !decode(mrData, mrSize, mr)) { outError = "metallicRoughness 画像をデコードできません"; return false; }

    const size_t w = hasMr ? std::max(ao.GetMetadata().width,  mr.GetMetadata().width)  : ao.GetMetadata().width;
    const size_t h = hasMr ? std::max(ao.GetMetadata().height, mr.GetMetadata().height) : ao.GetMetadata().height;
    auto fit = [&](ScratchImage& img) -> bool {
        if (img.GetMetadata().width == w && img.GetMetadata().height == h) return true;
        ScratchImage resized;
        if (FAILED(Resize(*img.GetImage(0, 0, 0), w, h, TEX_FILTER_LINEAR, resized))) return false;
        img = std::move(resized);
        return true;
    };
    if (!fit(ao) || (hasMr && !fit(mr))) { outError = "画像のリサイズに失敗"; return false; }

    ScratchImage orm;
    if (FAILED(orm.Initialize2D(DXGI_FORMAT_R8G8B8A8_UNORM, w, h, 1, 1))) { outError = "ORM 画像の確保に失敗"; return false; }
    const Image* o = orm.GetImage(0, 0, 0);
    const Image* a = ao.GetImage(0, 0, 0);
    const Image* m = hasMr ? mr.GetImage(0, 0, 0) : nullptr;
    for (size_t y = 0; y < h; ++y)
    {
        uint8_t*       dst = o->pixels + y * o->rowPitch;
        const uint8_t* pa  = a->pixels + y * a->rowPitch;
        const uint8_t* pm  = m ? m->pixels + y * m->rowPitch : nullptr;
        for (size_t x = 0; x < w; ++x)
        {
            dst[x * 4 + 0] = pa[x * 4 + 0];               // R = AO
            dst[x * 4 + 1] = pm ? pm[x * 4 + 1] : 255;    // G = roughness
            dst[x * 4 + 2] = pm ? pm[x * 4 + 2] : 255;    // B = metallic
            dst[x * 4 + 3] = 255;
        }
    }

    Blob blob;
    if (FAILED(SaveToWICMemory(*o, WIC_FLAGS_NONE, GetWICCodec(WIC_CODEC_PNG), blob)))
    { outError = "ORM の PNG 書き出しに失敗"; return false; }
    outPng.assign(static_cast<const uint8_t*>(blob.GetBufferPointer()),
                  static_cast<const uint8_t*>(blob.GetBufferPointer()) + blob.GetBufferSize());
    return true;
}

std::unique_ptr<Texture> TextureLoader::CreateArrayFromRGBA(
    GraphicsDevice& device,
    ID3D12GraphicsCommandList* cmdList,
    const std::vector<const uint8_t*>& slices,
    uint32_t width, uint32_t height,
    bool srgb,
    TextureUsage usage,
    const std::string& cacheKey,
    uint64_t contentHash)
{
    using namespace DirectX;
    if (slices.empty() || width == 0 || height == 0) return nullptr;

    // 1. RGBA8 の配列 ScratchImage を組む（mip0 のみ）
    ScratchImage scratch;
    if (FAILED(scratch.Initialize2D(DXGI_FORMAT_R8G8B8A8_UNORM, width, height,
                                    slices.size(), 1)))
    {
        Logger::Error("テクスチャ配列の確保に失敗しました ({}x{} x{})", width, height,
                      static_cast<u32>(slices.size()));
        return nullptr;
    }
    const size_t rowBytes = static_cast<size_t>(width) * 4;
    for (size_t i = 0; i < slices.size(); ++i)
    {
        const Image* img = scratch.GetImage(0, i, 0);
        if (!img || !slices[i]) return nullptr;
        for (uint32_t y = 0; y < height; ++y)
        {
            std::memcpy(img->pixels + static_cast<size_t>(y) * img->rowPitch,
                        slices[i] + static_cast<size_t>(y) * rowBytes, rowBytes);
        }
    }

    // 2. ミップチェーン生成（配列でも一括で作れる）。sRGB はガンマ考慮フィルタで縮小する。
    {
        ScratchImage mipChain;
        const TEX_FILTER_FLAGS filter = srgb ? TEX_FILTER_SRGB : TEX_FILTER_DEFAULT;
        if (SUCCEEDED(GenerateMipMaps(scratch.GetImages(), scratch.GetImageCount(),
                                      scratch.GetMetadata(), filter, 0, mipChain)))
            scratch = std::move(mipChain);
    }

    // 3. BC 圧縮（.texcache 経由）。配列でも 1 枚の .dds にまとまる。
    if (contentHash != 0)
        CompressInPlace(scratch, usage, srgb, contentHash, cacheKey, /*allowArray=*/true);

    const TexMetadata meta = scratch.GetMetadata();
    const DXGI_FORMAT format = (srgb && !IsSRGB(meta.format)) ? MakeSRGB(meta.format) : meta.format;

    D3D12_RESOURCE_DESC resourceDesc{};
    resourceDesc.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    resourceDesc.Width            = static_cast<UINT64>(meta.width);
    resourceDesc.Height           = static_cast<UINT>(meta.height);
    resourceDesc.DepthOrArraySize = static_cast<UINT16>(meta.arraySize);
    resourceDesc.MipLevels        = static_cast<UINT16>(meta.mipLevels);
    resourceDesc.Format           = format;
    resourceDesc.SampleDesc.Count = 1;
    resourceDesc.Layout           = D3D12_TEXTURE_LAYOUT_UNKNOWN;

    auto subs = BuildSubresources(scratch);
    if (subs.empty()) return nullptr;

    auto texture = std::make_unique<Texture>();
    texture->Initialize(device, cmdList, resourceDesc, subs.data(), static_cast<u32>(subs.size()));

    Logger::Info("Texture array created: {}x{} x{} mips={} format={} ({})",
                 static_cast<u32>(meta.width), static_cast<u32>(meta.height),
                 static_cast<u32>(meta.arraySize), static_cast<u32>(meta.mipLevels),
                 static_cast<u32>(format), cacheKey);
    return texture;
}

namespace
{
// ScratchImage(キューブ・全ミップ)を GPU へ上げる。LoadCubeFromMemory と equirect 変換で共用。
std::unique_ptr<Texture> UploadCubeScratch(GraphicsDevice& device, ID3D12GraphicsCommandList* cmdList,
                                           const DirectX::ScratchImage& scratchImage, bool srgb,
                                           const char* label)
{
    const DirectX::TexMetadata& meta = scratchImage.GetMetadata();
    if (!meta.IsCubemap() || meta.arraySize != 6)
    {
        Logger::Error("UploadCubeScratch: 6面キューブマップではありません（arraySize={}）",
                      static_cast<u32>(meta.arraySize));
        return nullptr;
    }

    DXGI_FORMAT format = TextureLoader::SelectViewFormat(meta.format, srgb);

    D3D12_RESOURCE_DESC resourceDesc = {};
    resourceDesc.Dimension          = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    resourceDesc.Alignment          = 0;
    resourceDesc.Width              = static_cast<UINT64>(meta.width);
    resourceDesc.Height             = static_cast<UINT>(meta.height);
    resourceDesc.DepthOrArraySize   = 6;
    resourceDesc.MipLevels          = static_cast<UINT16>(meta.mipLevels);
    resourceDesc.Format             = format;
    resourceDesc.SampleDesc.Count   = 1;
    resourceDesc.SampleDesc.Quality = 0;
    resourceDesc.Layout             = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    resourceDesc.Flags              = D3D12_RESOURCE_FLAG_NONE;

    // 6 面 × 全 mip ぶんの subresource を ScratchImage から手動で組む。
    // D3D12 のサブリソース順序は item(face) major, mip minor:
    //   subresource = face * mipLevels + mip
    const size_t mipLevels = meta.mipLevels;
    std::vector<D3D12_SUBRESOURCE_DATA> subs(6 * mipLevels);
    for (size_t face = 0; face < 6; ++face)
    {
        for (size_t mip = 0; mip < mipLevels; ++mip)
        {
            const DirectX::Image* img = scratchImage.GetImage(mip, face, 0);
            if (!img)
            {
                Logger::Error("UploadCubeScratch: 画像がありません（face={}, mip={}）",
                              static_cast<u32>(face), static_cast<u32>(mip));
                return nullptr;
            }
            auto& sd      = subs[face * mipLevels + mip];
            sd.pData      = img->pixels;
            sd.RowPitch   = static_cast<LONG_PTR>(img->rowPitch);
            sd.SlicePitch = static_cast<LONG_PTR>(img->slicePitch);
        }
    }

    auto texture = std::make_unique<Texture>();
    texture->Initialize(device, cmdList, resourceDesc, subs.data(), static_cast<u32>(subs.size()));

    Logger::Debug("Cube texture loaded ({}): {}x{}, mips={}, format={}",
                 label, static_cast<u32>(meta.width), static_cast<u32>(meta.height),
                 static_cast<u32>(meta.mipLevels), static_cast<u32>(format));

    return texture;
}

} // namespace

std::unique_ptr<Texture> TextureLoader::LoadCubeFromMemory(
    GraphicsDevice& device,
    ID3D12GraphicsCommandList* cmdList,
    const uint8_t* data, size_t dataSize,
    bool srgb)
{
    DirectX::ScratchImage scratchImage;
    HRESULT hr = DirectX::LoadFromDDSMemory(data, dataSize,
        DirectX::DDS_FLAGS_NONE, nullptr, scratchImage);
    if (FAILED(hr))
    {
        Logger::Error("LoadCubeFromMemory: DDS バッファのデコードに失敗しました");
        return nullptr;
    }

    return UploadCubeScratch(device, cmdList, scratchImage, srgb, "memory");
}

struct TextureLoader::PreparedCube
{
    DirectX::ScratchImage cube;
    const char*           label = "equirect";
};

std::unique_ptr<Texture> TextureLoader::LoadCubeFromEquirectMemory(
    GraphicsDevice& device,
    ID3D12GraphicsCommandList* cmdList,
    const uint8_t* data, size_t dataSize,
    const std::string& ext,
    const std::string& cacheKey)
{
    const std::shared_ptr<PreparedCube> prepared = PrepareCubeFromEquirectMemory(data, dataSize, ext, cacheKey);
    if (!prepared) return nullptr;
    return UploadPreparedCube(device, cmdList, *prepared);
}

std::unique_ptr<Texture> TextureLoader::UploadPreparedCube(GraphicsDevice& device, ID3D12GraphicsCommandList* cmdList,
                                                           PreparedCube& prepared)
{
    return UploadCubeScratch(device, cmdList, prepared.cube, /*srgb=*/false, prepared.label);
}

// CPU だけの部分（ハッシュ・キャッシュ読み/変換・キャッシュ保存）。D3D のオブジェクトを触らない＝ワーカーで呼べる。
std::shared_ptr<TextureLoader::PreparedCube> TextureLoader::PrepareCubeFromEquirectMemory(
    const uint8_t* data, size_t dataSize,
    const std::string& ext,
    const std::string& cacheKey)
{
    using namespace DirectX;
    if (!data || dataSize == 0) return nullptr;
    std::string lext = ext;
    for (auto& c : lext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

    // キャッシュ名: 元の中身のハッシュ + 変換規則の版。中身が変われば自然に別名になる。
    const uint64_t contentHash = HashBytes(data, dataSize);
    const std::string key = "env|" + NormalizeCacheKey(cacheKey) + "|" + std::to_string(contentHash)
                          + "|" + lext + "|m" + std::to_string(envconv::kMaxFace) + "|v1";
    char nameBuf[32];
    snprintf(nameBuf, sizeof(nameBuf), "t%016llx", static_cast<unsigned long long>(HashString(key)));
    const std::string stem = nameBuf;

    // 1) キャッシュ(ビルド時に pak へ焼いた物 → ローカルキャッシュ)
    auto prepared = std::make_shared<PreparedCube>();
    ScratchImage& cube = prepared->cube;
    bool loaded = false;
    if (vfs::InGameMode())
    {
        const std::vector<uint8_t> baked = vfs::ReadAsset("texcache/" + stem + ".dds");
        if (!baked.empty())
            loaded = SUCCEEDED(LoadFromDDSMemory(baked.data(), baked.size(), DDS_FLAGS_NONE, nullptr, cube));
    }
    const std::string cachePath = CompressedCachePath(stem);
    if (!loaded && !cachePath.empty())
    {
        std::error_code ec;
        if (std::filesystem::exists(cachePath, ec))
        {
            if (!PlainCache())
                loaded = LoadEncryptedCache(cachePath, cube);
            else
                loaded = SUCCEEDED(LoadFromDDSFile(PathResolver::Utf8ToWide(cachePath).c_str(),
                                                   DDS_FLAGS_NONE, nullptr, cube));
        }
    }
    if (loaded)
    {
        const TexMetadata& m = cube.GetMetadata();
        loaded = m.IsCubemap() && m.arraySize == 6 && m.format == DXGI_FORMAT_R16G16B16A16_FLOAT;
    }
    if (loaded)
    {
        RecordBakeUse(stem);
        prepared->label = "equirect cache";
        return prepared;
    }

    // 2) 変換(equirect → キューブ fp16)
    const auto t0 = std::chrono::steady_clock::now();
    ScratchImage equirect;
    std::string err;
    if (!envconv::DecodeEquirect(data, dataSize, lext, equirect, err))
    {
        Logger::Error("環境マップ({})を読めません: {}", cacheKey, err);
        return nullptr;
    }
    const uint32_t srcW = static_cast<uint32_t>(equirect.GetMetadata().width);
    const uint32_t face = envconv::ChooseFaceSize(srcW);
    if (!envconv::EquirectToCube(equirect, face, cube, err))
    {
        Logger::Error("環境マップ({})のキューブ変換に失敗しました: {}", cacheKey, err);
        return nullptr;
    }
    Logger::Info("環境マップを変換: {} {}x{} → キューブ {}x{} fp16 ({:.2f}s)", cacheKey, srcW,
                 static_cast<uint32_t>(equirect.GetMetadata().height), face, face,
                 std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());

    // 3) キャッシュへ保存(失敗しても描画には影響しない)
    if (!cachePath.empty())
    {
        const bool saved = !PlainCache()
            ? SaveEncryptedCache(cachePath, cube)
            : SUCCEEDED(SaveToDDSFile(cube.GetImages(), cube.GetImageCount(), cube.GetMetadata(),
                                      DDS_FLAGS_NONE, PathResolver::Utf8ToWide(cachePath).c_str()));
        if (!saved) Logger::Warn("環境マップのキャッシュを保存できません: {}", cachePath);
        else        RecordBakeUse(stem);
    }
    return prepared;
}

} // namespace dx12e
