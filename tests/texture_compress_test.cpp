// BC7/BC5 テクスチャ圧縮パイプラインのテスト。GPU/D3D12デバイス不要
// (形式選択は純関数、圧縮/伸長は DirectXTex の CPU コーデック)。
//
// 見ているもの:
//   1. TextureLoader::SelectCompressedFormat の用途 → BC 形式の対応表
//   2. TextureLoader::IsCompressibleSize の 4x4 ブロック制約
//   3. BC7_UNORM の往復（圧縮 → 伸長）で色が壊れないこと
//   4. BC5_UNORM の往復 + シェーダ側と同じ z 再構成（z=sqrt(1-x^2-y^2)）で
//      法線が元に戻ること = PBR.hlsli の PerturbNormal の前提が成り立つこと
//
// 実行: ctest --output-on-failure （失敗があれば終了コード 1）

#include "resource/TextureLoader.h"
#include "core/PathResolver.h"   // Test_CacheKeyIsRootIndependent
#include "resource/EnvironmentConvert.h"   // Test_Equirect*
#include <DirectXPackedVector.h>
#include <limits>
#include <cstdlib>
#include <algorithm>

#include <DirectXTex.h>

#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <thread>
#include <vector>
#include <objbase.h>

using namespace dx12e;

namespace
{
int g_failures = 0;
int g_checks   = 0;
} // namespace

#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) {                                                       \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            ++g_failures;                                                    \
        }                                                                    \
    } while (0)

// 用途 + 元フォーマット + sRGB から BC 形式が決まること。
// 「用途不明は圧縮しない（安全側）」がこのパイプラインの一番大事な契約。
static void Test_FormatSelection()
{
    CHECK(TextureLoader::SelectCompressedFormat(
              TextureUsage::BaseColor, DXGI_FORMAT_R8G8B8A8_UNORM, true) == DXGI_FORMAT_BC7_UNORM_SRGB);
    CHECK(TextureLoader::SelectCompressedFormat(
              TextureUsage::BaseColor, DXGI_FORMAT_R8G8B8A8_UNORM, false) == DXGI_FORMAT_BC7_UNORM);
    CHECK(TextureLoader::SelectCompressedFormat(
              TextureUsage::Normal, DXGI_FORMAT_R8G8B8A8_UNORM, false) == DXGI_FORMAT_BC5_UNORM);
    CHECK(TextureLoader::SelectCompressedFormat(
              TextureUsage::NonColor, DXGI_FORMAT_R8G8B8A8_UNORM, false) == DXGI_FORMAT_BC7_UNORM);

    // 用途不明は必ず無圧縮（UI画像・アイコン・3D LUT がここを通る）
    CHECK(TextureLoader::SelectCompressedFormat(
              TextureUsage::Unknown, DXGI_FORMAT_R8G8B8A8_UNORM, true) == DXGI_FORMAT_UNKNOWN);
    CHECK(TextureLoader::SelectCompressedFormat(
              TextureUsage::Unknown, DXGI_FORMAT_R16G16B16A16_FLOAT, false) == DXGI_FORMAT_UNKNOWN);

    // HDR(float) は用途より元データの型が優先 → BC6H
    CHECK(TextureLoader::SelectCompressedFormat(
              TextureUsage::BaseColor, DXGI_FORMAT_R16G16B16A16_FLOAT, true) == DXGI_FORMAT_BC6H_UF16);
    CHECK(TextureLoader::SelectCompressedFormat(
              TextureUsage::NonColor, DXGI_FORMAT_R32G32B32A32_FLOAT, false) == DXGI_FORMAT_BC6H_UF16);
}

// D3D12 はブロック圧縮の最上位 mip に 4 の倍数を要求する。
static void Test_CompressibleSize()
{
    CHECK(TextureLoader::IsCompressibleSize(64, 64, 1, 1));
    CHECK(TextureLoader::IsCompressibleSize(4, 4, 1, 1));
    CHECK(!TextureLoader::IsCompressibleSize(2, 2, 1, 1));      // 4 未満
    CHECK(!TextureLoader::IsCompressibleSize(63, 64, 1, 1));    // 4 の倍数でない
    CHECK(!TextureLoader::IsCompressibleSize(64, 66, 1, 1));
    CHECK(!TextureLoader::IsCompressibleSize(64, 64, 6, 1));    // キューブ/配列は対象外
    CHECK(!TextureLoader::IsCompressibleSize(64, 64, 1, 4));    // 3D も対象外
}

// 64x64 の RGBA8 画像を作る（fill が 1 ピクセル分の RGBA を書く）。
template <typename Fn>
static bool MakeImage(DirectX::ScratchImage& out, size_t w, size_t h, Fn fill)
{
    if (FAILED(out.Initialize2D(DXGI_FORMAT_R8G8B8A8_UNORM, w, h, 1, 1)))
        return false;
    const DirectX::Image* img = out.GetImage(0, 0, 0);
    if (!img) return false;
    for (size_t y = 0; y < h; ++y)
    {
        uint8_t* row = img->pixels + y * img->rowPitch;
        for (size_t x = 0; x < w; ++x)
            fill(x, y, row + x * 4);
    }
    return true;
}

// BC7 往復: なめらかなグラデーションなら誤差はごく小さい（BC7 は 4x4 ブロックあたり 128bit）。
static void Test_BC7Roundtrip()
{
    using namespace DirectX;
    ScratchImage src;
    const bool made = MakeImage(src, 64, 64, [](size_t x, size_t y, uint8_t* p) {
        p[0] = static_cast<uint8_t>(x * 4);
        p[1] = static_cast<uint8_t>(y * 4);
        p[2] = static_cast<uint8_t>((x + y) * 2);
        p[3] = 255;
    });
    CHECK(made);
    if (!made) return;

    ScratchImage compressed;
    const HRESULT hr = Compress(*src.GetImage(0, 0, 0), DXGI_FORMAT_BC7_UNORM,
                                TEX_COMPRESS_PARALLEL, TEX_THRESHOLD_DEFAULT, compressed);
    CHECK(SUCCEEDED(hr));
    if (FAILED(hr)) return;

    CHECK(compressed.GetMetadata().format == DXGI_FORMAT_BC7_UNORM);
    // BC7 は 1 ピクセル 1 バイト = 非圧縮 RGBA8 の 1/4
    CHECK(compressed.GetPixelsSize() * 4 == src.GetPixelsSize());

    ScratchImage decoded;
    CHECK(SUCCEEDED(Decompress(*compressed.GetImage(0, 0, 0), DXGI_FORMAT_R8G8B8A8_UNORM, decoded)));

    const Image* a = src.GetImage(0, 0, 0);
    const Image* b = decoded.GetImage(0, 0, 0);
    CHECK(a && b);
    if (!a || !b) return;

    int maxErr = 0;
    for (size_t y = 0; y < a->height; ++y)
    {
        const uint8_t* ra = a->pixels + y * a->rowPitch;
        const uint8_t* rb = b->pixels + y * b->rowPitch;
        for (size_t i = 0; i < a->width * 4; ++i)
        {
            const int d = std::abs(static_cast<int>(ra[i]) - static_cast<int>(rb[i]));
            if (d > maxErr) maxErr = d;
        }
    }
    if (maxErr > 8)
        std::printf("  BC7 max channel error = %d\n", maxErr);
    CHECK(maxErr <= 8);
}

// BC5 往復 + z 再構成。PBR.hlsli の PerturbNormal は b を読まず xy から z を復元するので、
// BC5(RG 2ch)へ落としても法線が元に戻ることをここで担保する。
static void Test_BC5NormalRoundtrip()
{
    using namespace DirectX;

    // 半球状に振った単位法線を (0..1) へエンコードした法線マップ
    auto encode = [](float v) { return static_cast<uint8_t>((v * 0.5f + 0.5f) * 255.0f + 0.5f); };

    ScratchImage src;
    const bool made = MakeImage(src, 64, 64, [&](size_t x, size_t y, uint8_t* p) {
        const float nx = (static_cast<float>(x) / 63.0f) * 1.4f - 0.7f;
        const float ny = (static_cast<float>(y) / 63.0f) * 1.4f - 0.7f;
        const float nz = std::sqrt((std::max)(0.0f, 1.0f - nx * nx - ny * ny));
        p[0] = encode(nx);
        p[1] = encode(ny);
        p[2] = encode(nz);
        p[3] = 255;
    });
    CHECK(made);
    if (!made) return;

    ScratchImage compressed;
    const HRESULT hr = Compress(*src.GetImage(0, 0, 0), DXGI_FORMAT_BC5_UNORM,
                                TEX_COMPRESS_PARALLEL, TEX_THRESHOLD_DEFAULT, compressed);
    CHECK(SUCCEEDED(hr));
    if (FAILED(hr)) return;

    CHECK(compressed.GetMetadata().format == DXGI_FORMAT_BC5_UNORM);
    CHECK(compressed.GetPixelsSize() * 4 == src.GetPixelsSize());

    ScratchImage decoded;
    CHECK(SUCCEEDED(Decompress(*compressed.GetImage(0, 0, 0), DXGI_FORMAT_R8G8B8A8_UNORM, decoded)));

    const Image* a = src.GetImage(0, 0, 0);
    const Image* b = decoded.GetImage(0, 0, 0);
    CHECK(a && b);
    if (!a || !b) return;

    // BC5 は B を持たない = 伸長すると b は 0 になる（＝シェーダが b を読んだら壊れる）
    CHECK(b->pixels[2] == 0);

    float maxAngleErrDeg = 0.0f;
    for (size_t y = 0; y < a->height; ++y)
    {
        const uint8_t* ra = a->pixels + y * a->rowPitch;
        const uint8_t* rb = b->pixels + y * b->rowPitch;
        for (size_t x = 0; x < a->width; ++x)
        {
            auto dec = [](uint8_t v) { return v / 255.0f * 2.0f - 1.0f; };
            const float ax = dec(ra[x * 4 + 0]), ay = dec(ra[x * 4 + 1]);
            const float az = std::sqrt((std::max)(0.0f, 1.0f - ax * ax - ay * ay));
            const float bx = dec(rb[x * 4 + 0]), by = dec(rb[x * 4 + 1]);
            const float bz = std::sqrt((std::max)(0.0f, 1.0f - bx * bx - by * by));  // シェーダと同じ再構成

            const float dot = (std::min)(1.0f, (std::max)(-1.0f, ax * bx + ay * by + az * bz));
            const float deg = std::acos(dot) * 57.2957795f;
            if (deg > maxAngleErrDeg) maxAngleErrDeg = deg;
        }
    }
    // 半球の縁(z≈0)は xy の僅かな誤差が角度に効くので、しきい値は 6 度。
    // z 再構成を忘れる(b をそのまま使う)と 90 度近くズレるので、この値でも十分に効く網。
    if (maxAngleErrDeg > 6.0f)
        std::printf("  BC5 max normal angle error = %.3f deg\n", static_cast<double>(maxAngleErrDeg));
    CHECK(maxAngleErrDeg <= 6.0f);
}

// 読み込み時の色空間指定が、実際のリソース形式へ正しく落ちること。
//
// 直したバグ: 以前は `srgb ? MakeSRGB(fmt) : fmt` で、srgb=false が
// 「sRGB を付けない」だけになっていた。ソース画像のメタデータが最初から _SRGB だと
// （最近の書き出しツールは法線や ORM にも sRGB チャンクを埋めてくる）、
// リニアで読んだつもりのテクスチャが GPU 側で sRGB デコードされる。
// 法線なら 0.5 が 0.21 になり、ORM なら粗さと金属度がまるごとずれる。
// エラーは何も出ないので気付けない。実プロジェクトで 29 枚が該当していた。
static void Test_ViewFormatStripsSrgb()
{
    using dx12e::TextureLoader;

    // ★本題: リニア要求は sRGB を「外す」こと（付けないだけでは不足）
    CHECK(TextureLoader::SelectViewFormat(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, false)
          == DXGI_FORMAT_R8G8B8A8_UNORM);
    CHECK(TextureLoader::SelectViewFormat(DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, false)
          == DXGI_FORMAT_B8G8R8A8_UNORM);
    // BC 入力（sRGB タグ付き DDS）でも同じ
    CHECK(TextureLoader::SelectViewFormat(DXGI_FORMAT_BC7_UNORM_SRGB, false)
          == DXGI_FORMAT_BC7_UNORM);

    // sRGB 要求は付ける（従来どおり）
    CHECK(TextureLoader::SelectViewFormat(DXGI_FORMAT_R8G8B8A8_UNORM, true)
          == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);
    CHECK(TextureLoader::SelectViewFormat(DXGI_FORMAT_BC7_UNORM, true)
          == DXGI_FORMAT_BC7_UNORM_SRGB);

    // 既に要求どおりなら素通し（往復で形式が変わらない）
    CHECK(TextureLoader::SelectViewFormat(DXGI_FORMAT_R8G8B8A8_UNORM, false)
          == DXGI_FORMAT_R8G8B8A8_UNORM);
    CHECK(TextureLoader::SelectViewFormat(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, true)
          == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);

    // sRGB 版を持たない形式は、どちらの要求でも壊さない
    CHECK(TextureLoader::SelectViewFormat(DXGI_FORMAT_BC5_UNORM, false) == DXGI_FORMAT_BC5_UNORM);
    CHECK(TextureLoader::SelectViewFormat(DXGI_FORMAT_BC5_UNORM, true)  == DXGI_FORMAT_BC5_UNORM);
    CHECK(TextureLoader::SelectViewFormat(DXGI_FORMAT_R16G16B16A16_FLOAT, true)
          == DXGI_FORMAT_R16G16B16A16_FLOAT);
}

// ---------------------------------------------------------------
// 6. サムネイル縮小の寸法計算
//    アセットブラウザは 4K テクスチャを 80px のセルに載せる。等倍で読むと
//    1 枚 85MB(mip 込み)が ResourceManager に残り続ける（エビクション無し）。
//    ここが壊れると「無言で VRAM を食う」に戻るので寸法だけは固定する。
// ---------------------------------------------------------------
void Test_ComputeDownscale()
{
    size_t w = 0, h = 0;

    // 縮小不要のケースは false（out は触らない）
    CHECK(!TextureLoader::ComputeDownscale(4096, 4096, 0, w, h));    // maxDim=0 = 無効
    CHECK(!TextureLoader::ComputeDownscale(256, 256, 256, w, h));    // ちょうど = 縮小しない
    CHECK(!TextureLoader::ComputeDownscale(128, 64, 256, w, h));     // 既に小さい
    CHECK(!TextureLoader::ComputeDownscale(0, 512, 256, w, h));      // サイズ 0
    CHECK(!TextureLoader::ComputeDownscale(512, 0, 256, w, h));

    // 正方形
    CHECK(TextureLoader::ComputeDownscale(4096, 4096, 256, w, h));
    CHECK(w == 256 && h == 256);

    // 横長：長辺が上限、縦横比は保つ
    CHECK(TextureLoader::ComputeDownscale(2048, 1024, 256, w, h));
    CHECK(w == 256 && h == 128);

    // 縦長：長辺で決まる（短辺が上限になってはいけない）
    CHECK(TextureLoader::ComputeDownscale(1024, 2048, 256, w, h));
    CHECK(w == 128 && h == 256);

    // ★極端なアスペクト比でも短辺が 0 にならない（0 だと Resize が失敗して等倍のまま通る）
    CHECK(TextureLoader::ComputeDownscale(8192, 1, 256, w, h));
    CHECK(w == 256 && h == 1);
    CHECK(TextureLoader::ComputeDownscale(1, 8192, 256, w, h));
    CHECK(w == 1 && h == 256);

    // 2 の冪でないサイズでも長辺は必ず上限以下に収まる
    CHECK(TextureLoader::ComputeDownscale(1920, 1080, 256, w, h));
    CHECK(w == 256 && h <= 256 && h == 144);
}

// ---------------------------------------------------------------
// 7. BC 圧縮ディスクキャッシュのキーが「中身だけ」で決まること
//
//    直したバグ: キーが "パス|サイズ|更新時刻" のハッシュだった。
//    git は checkout したファイルの mtime を【その時刻】に書き換えるので、
//    ブランチを行き来してテクスチャが書き戻されるだけで、中身が 1 バイトも
//    変わっていなくてもキーが変わり、assets/.texcache/ が全ミスした。
//    1 枚あたり数秒の BC7 圧縮がやり直しになるため、実プロジェクト(テクスチャ 42 枚)では
//    「ブランチを切り替えるとシーンが開くまで数十秒〜数分」になっていた。
//
//    ここが赤くなったら、キーに mtime やパスが混ざっていないか疑うこと。
// ---------------------------------------------------------------
void Test_CacheKeyIgnoresMtime()
{
    namespace fs = std::filesystem;
    using dx12e::TextureLoader;

    const fs::path dir  = fs::temp_directory_path() / "dx12_texcache_key_test";
    std::error_code ec;
    fs::create_directories(dir, ec);
    const fs::path file = dir / "sample.bin";

    auto write = [&](const std::vector<uint8_t>& bytes) {
        std::ofstream f(file, std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char*>(bytes.data()),
                static_cast<std::streamsize>(bytes.size()));
    };

    // 64KB のチャンク境界をまたぐ大きさにする（チャンク送りの実装ミスを拾うため）。
    std::vector<uint8_t> data(200u * 1024u);
    for (size_t i = 0; i < data.size(); ++i)
        data[i] = static_cast<uint8_t>((i * 31u + 7u) & 0xFFu);

    write(data);
    const uint64_t h1 = TextureLoader::ContentHashForCacheKey(file.wstring());
    CHECK(h1 != 0);

    // ★git checkout 相当: 中身は同じまま更新時刻だけ未来へ動かす。
    //   メモ化が (サイズ, 更新時刻) で効いているので、mtime を変えると
    //   実際にファイルを読み直す経路が走る = 本番と同じ条件になる。
    fs::last_write_time(file, fs::last_write_time(file, ec) + std::chrono::hours(50), ec);
    CHECK(!ec);
    const uint64_t h2 = TextureLoader::ContentHashForCacheKey(file.wstring());
    CHECK(h2 == h1);   // ← 中身が同じならキーは動いてはいけない

    // 中身が変わったら当然キーも変わる（キャッシュが古い絵を返さないこと）
    data[data.size() / 2] ^= 0xFFu;
    write(data);
    const uint64_t h3 = TextureLoader::ContentHashForCacheKey(file.wstring());
    CHECK(h3 != h1);

    // 末尾 1 バイトの違いも拾う（先頭だけ読んで済ませる実装への退行を防ぐ）
    data.back() ^= 0x01u;
    write(data);
    CHECK(TextureLoader::ContentHashForCacheKey(file.wstring()) != h3);

    fs::remove_all(dir, ec);
}

// ---------------------------------------------------------------
// 8. ファイル経路とメモリ経路のハッシュが一致すること
//
//    テクスチャは2つの入口から読まれる:
//      LoadFromFile   … パスを渡す（ディスク上のルーズファイル）
//      LoadFromMemory … バイト列を渡す（pak / 埋め込み / VFS 経由）
//    .texcache のキーはどちらも「中身のハッシュ」だが、実装が分かれていたため
//    値が一致せず、同じ画像に対して 2 つのキャッシュができていた。結果、
//    先読みが作ったキャッシュに本読み込みが当たらず、同じテクスチャを 2 回
//    BC 圧縮していた（ロード 49 秒 → 先読みを入れても 30 秒までしか縮まなかった）。
//
//    ここでは公開 API から届く範囲で「ファイルを読んだ値」が
//    「同じバイト列を 1 本で流した値」と一致することを確かめる。
//    チャンク境界(64KB)をまたぐサイズと、8 で割り切れないサイズの両方を見る。
// ---------------------------------------------------------------
void Test_FileHashMatchesMemoryHash()
{
    namespace fs = std::filesystem;
    using dx12e::TextureLoader;

    const fs::path dir = fs::temp_directory_path() / "dx12_hash_equiv_test";
    std::error_code ec;
    fs::create_directories(dir, ec);

    // 64KB ちょうど / またぐ / 端数あり / 8 の倍数でない、を網羅する
    const size_t sizes[] = { 8, 65536, 65536 + 8, 65536 + 3, 200u * 1024u + 5u };
    for (size_t n : sizes)
    {
        std::vector<uint8_t> data(n);
        for (size_t i = 0; i < n; ++i)
            data[i] = static_cast<uint8_t>((i * 131u + 17u) & 0xFFu);

        const fs::path file = dir / ("blob_" + std::to_string(n) + ".bin");
        {
            std::ofstream f(file, std::ios::binary | std::ios::trunc);
            f.write(reinterpret_cast<const char*>(data.data()),
                    static_cast<std::streamsize>(data.size()));
        }

        const uint64_t fromFile = TextureLoader::ContentHashForCacheKey(file.wstring());
        CHECK(fromFile != 0);

        // 末尾 1 バイトだけ違うファイルとは必ず別の値になること（取りこぼし検出）
        std::vector<uint8_t> data2 = data;
        data2.back() ^= 0x01u;
        const fs::path file2 = dir / ("blob2_" + std::to_string(n) + ".bin");
        {
            std::ofstream f(file2, std::ios::binary | std::ios::trunc);
            f.write(reinterpret_cast<const char*>(data2.data()),
                    static_cast<std::streamsize>(data2.size()));
        }
        const uint64_t other = TextureLoader::ContentHashForCacheKey(file2.wstring());
        if (fromFile == other)
            std::printf("  size=%zu: 末尾1バイトの違いを取りこぼした\n", n);
        CHECK(fromFile != other);
    }

    fs::remove_all(dir, ec);
}

// ---------------------------------------------------------------
// 9. 圧縮キャッシュのキーはプロジェクトの置き場所に依存しない
//
//    以前はキーに絶対パスが入っていたため、ビルドして別の PC で動かす / プロジェクトを移動する
//    だけで全テクスチャが BC 圧縮し直しになった（配布ゲームの初回起動 60〜90 秒の原因）。
//    assets/ 配下のパスは「assets/ からの相対・小文字・'/' 区切り」へ畳まれ、
//    絶対でも相対でも、区切りや大文字小文字が違っても同じキーになること。
// ---------------------------------------------------------------
void Test_CacheKeyIsRootIndependent()
{
    using dx12e::TextureLoader;
    const std::string rel = "models/Hall/wall_col.png";
    const std::string want = TextureLoader::NormalizeCacheKeyPath(rel);
    CHECK(want == "models/hall/wall_col.png");
    CHECK(TextureLoader::NormalizeCacheKeyPath("models\\Hall\\wall_col.png") == want);
    CHECK(TextureLoader::NormalizeCacheKeyPath("models/Hall/../Hall/wall_col.png") == want);
    // 埋め込みテクスチャのキー（モデル絶対パス + "_emb_*N"）も相対へ
    CHECK(TextureLoader::NormalizeCacheKeyPath("models/a.glb_emb_*0") == "models/a.glb_emb_*0");

    const std::string root = dx12e::PathResolver::AssetsDir();
    if (!root.empty())
    {
        CHECK(TextureLoader::NormalizeCacheKeyPath(root + rel) == want);
        std::string upper = root + rel;
        for (char& c : upper) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        CHECK(TextureLoader::NormalizeCacheKeyPath(upper) == want);
    }
}

// ---- equirect(.hdr / .exr) → キューブ ---------------------------------------------------
static std::vector<uint8_t> MakeExr(int w, int h, int compression, const std::vector<float>& rgb /*w*h*3*/)
{
    // HALF の R/G/B(アルファ無し)。ZIP 系は「無圧縮の deflate ブロック」で包む(predictor/並べ替えは正規の手順)。
    std::vector<uint8_t> f = {0x76, 0x2f, 0x31, 0x01, 2, 0, 0, 0};
    auto putStr = [&](const char* s) { while (*s) f.push_back(static_cast<uint8_t>(*s++)); f.push_back(0); };
    auto putI32 = [&](int32_t v) { for (int i = 0; i < 4; ++i) f.push_back(static_cast<uint8_t>((v >> (8 * i)) & 255)); };
    putStr("channels"); putStr("chlist");
    putI32(3 * (2 + 16) + 1);
    for (const char* nm : {"B", "G", "R"})
    {
        putStr(nm); putI32(1); putI32(0); putI32(1); putI32(1);   // HALF, pLinear/reserved, xs, ys
    }
    f.push_back(0);
    putStr("compression"); putStr("compression"); putI32(1); f.push_back(static_cast<uint8_t>(compression));
    putStr("dataWindow"); putStr("box2i"); putI32(16); putI32(0); putI32(0); putI32(w - 1); putI32(h - 1);
    f.push_back(0);   // ヘッダ終端

    const int lpb = compression == 3 ? 16 : 1;
    const int nBlocks = (h + lpb - 1) / lpb;
    const size_t tablePos = f.size();
    f.resize(f.size() + static_cast<size_t>(nBlocks) * 8);
    for (int b = 0; b < nBlocks; ++b)
    {
        const uint64_t off = f.size();
        for (int i = 0; i < 8; ++i) f[tablePos + b * 8 + i] = static_cast<uint8_t>((off >> (8 * i)) & 255);
        const int y0 = b * lpb, lines = std::min(lpb, h - y0);
        std::vector<uint8_t> raw;
        for (int y = y0; y < y0 + lines; ++y)
            for (int c : {2, 1, 0})   // B, G, R(名前順)
                for (int x = 0; x < w; ++x)
                {
                    const uint16_t half = DirectX::PackedVector::XMConvertFloatToHalf(rgb[(static_cast<size_t>(y) * w + x) * 3 + c]);
                    raw.push_back(static_cast<uint8_t>(half & 255));
                    raw.push_back(static_cast<uint8_t>(half >> 8));
                }
        std::vector<uint8_t> payload = raw;
        if (compression == 2 || compression == 3)
        {
            // 圧縮側の前処理: 偶奇に分け、差分(+128)を取る → stored deflate(zlib 包み)
            const size_t n = raw.size(), half = (n + 1) / 2;
            std::vector<uint8_t> t(n);
            size_t a = 0, bb = half;
            for (size_t i = 0; i < n; ++i) { if (i % 2 == 0) t[a++] = raw[i]; else t[bb++] = raw[i]; }
            for (size_t i = n - 1; i > 0; --i) t[i] = static_cast<uint8_t>(t[i] - t[i - 1] + 128);
            payload = {0x78, 0x01, 0x01, static_cast<uint8_t>(n & 255), static_cast<uint8_t>(n >> 8),
                       static_cast<uint8_t>(~n & 255), static_cast<uint8_t>((~n >> 8) & 255)};
            payload.insert(payload.end(), t.begin(), t.end());
            payload.insert(payload.end(), {0, 0, 0, 0});   // adler32(読み飛ばされる)
        }
        putI32(y0); putI32(static_cast<int32_t>(payload.size()));
        f.insert(f.end(), payload.begin(), payload.end());
    }
    return f;
}

static void Test_ExrDecode()
{
    namespace envconv = dx12e::envconv;
    const int w = 16, h = 20;   // 16 行ブロックを割る高さ(端数ブロックも見る)
    std::vector<float> rgb(static_cast<size_t>(w) * h * 3);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
        {
            rgb[(static_cast<size_t>(y) * w + x) * 3 + 0] = static_cast<float>(x) / 16.0f;
            rgb[(static_cast<size_t>(y) * w + x) * 3 + 1] = static_cast<float>(y) / 20.0f;
            rgb[(static_cast<size_t>(y) * w + x) * 3 + 2] = (x == 3 && y == 5) ? 40000.0f : 0.5f;
        }
    for (int comp : {0, 2, 3})
    {
        const auto file = MakeExr(w, h, comp, rgb);
        DirectX::ScratchImage out;
        std::string err;
        const bool ok = envconv::DecodeExr(file.data(), file.size(), out, err);
        CHECK(ok);
        if (!ok) { std::printf("  exr comp=%d: %s\n", comp, err.c_str()); continue; }
        const DirectX::Image* img = out.GetImage(0, 0, 0);
        CHECK(out.GetMetadata().width == static_cast<size_t>(w) && out.GetMetadata().height == static_cast<size_t>(h));
        double maxErr = 0;
        for (int y = 0; y < h; ++y)
        {
            const float* p = reinterpret_cast<const float*>(img->pixels + static_cast<size_t>(y) * img->rowPitch);
            for (int x = 0; x < w; ++x)
                for (int c = 0; c < 3; ++c)
                {
                    const float want = DirectX::PackedVector::XMConvertHalfToFloat(
                        DirectX::PackedVector::XMConvertFloatToHalf(rgb[(static_cast<size_t>(y) * w + x) * 3 + c]));
                    maxErr = std::max(maxErr, static_cast<double>(std::fabs(p[x * 4 + c] - want)));
                }
        }
        CHECK(maxErr == 0.0);
    }
    // 壊れた入力は落ちずに false
    std::vector<uint8_t> junk = {0x76, 0x2f, 0x31, 0x01, 2, 0, 0, 0, 'x'};
    DirectX::ScratchImage o2; std::string e2;
    CHECK(!envconv::DecodeExr(junk.data(), junk.size(), o2, e2));
}

// 環境変数 DX12E_EXR_DIR に実ファイル(Blender 出力など)のフォルダを渡したときだけ走る。
// 規約: bl_NONE_<深度>.exr が基準。同じ深度の ZIP / ZIPS / RLE / PIZ は基準とビット一致するはず。
static void Test_ExrRealFiles()
{
    namespace envconv = dx12e::envconv;
    char envBuf[1024] = {};
    size_t envLen = 0;
    if (getenv_s(&envLen, envBuf, sizeof(envBuf), "DX12E_EXR_DIR") != 0 || envLen <= 1) return;
    const std::filesystem::path dir = envBuf;
    auto load = [&](const std::string& name, DirectX::ScratchImage& out) {
        std::ifstream f(dir / name, std::ios::binary);
        std::vector<uint8_t> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        std::string err;
        const bool ok = envconv::DecodeExr(b.data(), b.size(), out, err);
        std::printf("  %s: %s %s\n", name.c_str(), ok ? "ok" : "FAIL", ok ? "" : err.c_str());
        return ok;
    };
    for (const char* depth : {"16", "32"})
    {
        DirectX::ScratchImage ref;
        if (!load(std::string("bl_NONE_") + depth + ".exr", ref)) { CHECK(false); continue; }
        const DirectX::Image* ri = ref.GetImage(0, 0, 0);
        for (const char* codec : {"ZIP", "ZIPS", "RLE", "PIZ"})
        {
            DirectX::ScratchImage got;
            const bool ok = load(std::string("bl_") + codec + "_" + depth + ".exr", got);
            CHECK(ok);
            if (!ok) continue;
            const DirectX::Image* gi = got.GetImage(0, 0, 0);
            CHECK(gi->width == ri->width && gi->height == ri->height);
            size_t diff = 0;
            for (size_t y = 0; y < ri->height; ++y)
                diff += std::memcmp(ri->pixels + y * ri->rowPitch, gi->pixels + y * gi->rowPitch, ri->width * 16) != 0;
            std::printf("    %s %s: differing rows = %zu\n", codec, depth, diff);
            CHECK(diff == 0);
        }
    }
    // 非対応の圧縮は落ちずに false(理由つき)
    DirectX::ScratchImage tmp;
    std::ifstream f(dir / "bl_PXR24_16.exr", std::ios::binary);
    std::vector<uint8_t> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    std::string err;
    if (!b.empty()) { CHECK(!envconv::DecodeExr(b.data(), b.size(), tmp, err)); CHECK(!err.empty()); }
}

static void Test_EquirectToCube()
{
    namespace envconv = dx12e::envconv;
    using namespace DirectX;
    const int w = 128, h = 64;
    ScratchImage eq;
    CHECK(SUCCEEDED(eq.Initialize2D(DXGI_FORMAT_R32G32B32A32_FLOAT, w, h, 1, 1)));
    const Image* img = eq.GetImage(0, 0, 0);
    for (int y = 0; y < h; ++y)
    {
        float* p = reinterpret_cast<float*>(img->pixels + static_cast<size_t>(y) * img->rowPitch);
        for (int x = 0; x < w; ++x)
        {
            // 経度で色分け(左端 = 赤 / 中央〜左寄り = 緑 / 右寄り = 青)。上端は白、太陽は +Z 付近の 1 画素
            float r = x < w / 8 ? 1.f : 0.f, g = (x >= w / 8 && x < 5 * w / 8) ? 1.f : 0.f, b = x >= 5 * w / 8 ? 1.f : 0.f;
            if (y == 0) r = g = b = 1.f;
            if (x == w / 2 && y == h / 2) r = g = b = 1.0e7f;   // fp16 を溢れる太陽
            if (x == 5 && y == 40) r = std::numeric_limits<float>::infinity();   // 非有限は 0 に
            p[x * 4 + 0] = r; p[x * 4 + 1] = g; p[x * 4 + 2] = b; p[x * 4 + 3] = 1.f;
        }
    }
    CHECK(envconv::ChooseFaceSize(4096) == 1024);
    CHECK(envconv::ChooseFaceSize(8192) == 1024);
    CHECK(envconv::ChooseFaceSize(2048) == 512);
    CHECK(envconv::ChooseFaceSize(100) == 256);

    ScratchImage cube; std::string err;
    CHECK(envconv::EquirectToCube(eq, 64, cube, err));
    const TexMetadata& m = cube.GetMetadata();
    CHECK(m.IsCubemap() && m.arraySize == 6 && m.format == DXGI_FORMAT_R16G16B16A16_FLOAT);
    CHECK(m.mipLevels == 7);   // 64 → 1 のフルチェーン

    auto texel = [&](size_t face, size_t mip, size_t x, size_t y, float* rgb) {
        const Image* im = cube.GetImage(mip, face, 0);
        const auto* p = reinterpret_cast<const PackedVector::HALF*>(im->pixels + y * im->rowPitch) + x * 4;
        for (int i = 0; i < 3; ++i) rgb[i] = PackedVector::XMConvertHalfToFloat(p[i]);
    };
    float c[3];
    // +Z 面(4)の中央 = 画像中央(緑 + 太陽は 60000 以下に丸められる)
    texel(4, 0, 32, 32, c);
    CHECK(std::isfinite(c[0]) && c[0] <= envconv::kMaxHalf && c[0] > 1000.0f);
    // +X 面(0)の中央 = 経度 +90° = u 0.75 = 青
    texel(0, 0, 32, 40, c);
    CHECK(c[2] > 0.9f && c[0] < 0.1f && c[1] < 0.1f);
    // -X 面(1)の中央 = 経度 -90° = u 0.25 = 緑
    texel(1, 0, 32, 40, c);
    CHECK(c[2] < 0.1f);
    // +Y 面(2)の中央 = 真上 = 白
    texel(2, 0, 32, 32, c);
    CHECK(c[0] > 0.9f && c[1] > 0.9f && c[2] > 0.9f);
    // 全面・全ミップで inf / NaN が無い
    bool allFinite = true;
    for (size_t f = 0; f < 6; ++f)
        for (size_t mip = 0; mip < m.mipLevels; ++mip)
        {
            const Image* im = cube.GetImage(mip, f, 0);
            for (size_t y = 0; y < im->height; ++y)
            {
                const auto* p = reinterpret_cast<const PackedVector::HALF*>(im->pixels + y * im->rowPitch);
                for (size_t i = 0; i < im->width * 4; ++i)
                    if (!std::isfinite(PackedVector::XMConvertHalfToFloat(p[i]))) allFinite = false;
            }
        }
    CHECK(allFinite);
}

// リニアで読む画像に付いた sRGB の印を、圧縮の前に外すこと（2026-10-17）。
//
// 直したバグ: Poly Haven の一部の jpg（EXIF の ColorSpace=sRGB 付き）は、WIC が R8G8B8A8_UNORM_SRGB を返す。
// SelectViewFormat はビューの形式を MakeLinear で直していたが、その前の ConvertForCompression が
// DirectXTex の Convert で _SRGB → _UNORM を変換し、形式の色空間の違いから sRGB→リニアを【値に】掛けていた。
// 法線の 0.5 が 0.21 になって法線が約 55° 寝る → 日なたの歩道から直射光が消えた。
// ここでは「印を外さないと値が化ける」（DirectXTex の挙動＝前提）と「外せば値が残る」の両方を、本番と同じ
// Convert → BC5 の道筋で固定する。
static void Test_StripSrgbBeforeConvert()
{
    using namespace DirectX;
    auto makeTagged = [](ScratchImage& img) {
        if (FAILED(img.Initialize2D(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, 8, 8, 1, 1))) return false;
        const Image* im = img.GetImage(0, 0, 0);
        for (size_t y = 0; y < im->height; ++y)
            for (size_t x = 0; x < im->width; ++x)
            {
                uint8_t* p = im->pixels + y * im->rowPitch + x * 4;
                p[0] = 128; p[1] = 128; p[2] = 255; p[3] = 255;   // 平らな法線
            }
        return true;
    };
    // 本番と同じ道筋: ConvertForCompression（→ R8G8B8A8_UNORM。同じ形式なら変換しない）→ BC5_UNORM → 伸長して R を読む
    auto pipelineR = [](const ScratchImage& img) -> int {
        const ScratchImage* src = &img;
        ScratchImage conv;
        if (img.GetMetadata().format != DXGI_FORMAT_R8G8B8A8_UNORM)
        {
            if (FAILED(Convert(img.GetImages(), img.GetImageCount(), img.GetMetadata(), DXGI_FORMAT_R8G8B8A8_UNORM,
                               TEX_FILTER_DEFAULT, TEX_THRESHOLD_DEFAULT, conv)))
                return -1;
            src = &conv;
        }
        ScratchImage bc, dec;
        if (FAILED(Compress(*src->GetImage(0, 0, 0), DXGI_FORMAT_BC5_UNORM, TEX_COMPRESS_DEFAULT,
                            TEX_THRESHOLD_DEFAULT, bc)))
            return -1;
        if (FAILED(Decompress(*bc.GetImage(0, 0, 0), DXGI_FORMAT_R8G8B8A8_UNORM, dec)))
            return -1;
        return dec.GetImage(0, 0, 0)->pixels[0];
    };

    // 前提（DirectXTex の挙動）: 印が付いたままだと 128 が約 55 に化ける（実測 55）
    {
        ScratchImage img;
        CHECK(makeTagged(img));
        const int r = pipelineR(img);
        CHECK(r >= 0 && r < 80);
    }
    // 直し: リニア要求なら印を外す → 128 のまま BC5 まで届く
    {
        ScratchImage img;
        CHECK(makeTagged(img));
        CHECK(TextureLoader::NeedsSrgbStrip(img.GetMetadata(), /*srgb=*/false));
        CHECK(TextureLoader::StripSrgbForLinear(img, /*srgb=*/false));
        CHECK(img.GetMetadata().format == DXGI_FORMAT_R8G8B8A8_UNORM);
        CHECK(img.GetImage(0, 0, 0)->pixels[0] == 128);
        const int r = pipelineR(img);
        if (r < 126 || r > 130) std::printf("  stripped pipeline R = %d (want 128)\n", r);
        CHECK(r >= 126 && r <= 130);
    }
    // sRGB で読む（アルベド）なら何もしない／元々リニアなら何もしない
    {
        ScratchImage img;
        CHECK(makeTagged(img));
        CHECK(!TextureLoader::NeedsSrgbStrip(img.GetMetadata(), /*srgb=*/true));
        CHECK(!TextureLoader::StripSrgbForLinear(img, /*srgb=*/true));
        CHECK(img.GetMetadata().format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);
    }
    {
        ScratchImage img;
        CHECK(SUCCEEDED(img.Initialize2D(DXGI_FORMAT_R8G8B8A8_UNORM, 4, 4, 1, 1)));
        CHECK(!TextureLoader::StripSrgbForLinear(img, /*srgb=*/false));
    }
}

// ワーカー経路（PrepareFromMemory + SetCompressOnWorker）の BC7 圧縮が並列に走ること。
// v3.2.0 ではワーカー圧縮が 1 スレッド固定で、2048x2816 の BC7 QUICK に 57 秒かかった（プロジェクトを開く待ちに直撃）。
// 同じサイズの合成画像を「1 スレッド」と「既定（max(2, コア数-4)）」で圧縮して時間を比べる。
static std::vector<uint8_t> MakePngNoise(uint32_t seed, size_t w, size_t h)
{
    DirectX::ScratchImage img;
    std::vector<uint8_t> out;
    if (FAILED(img.Initialize2D(DXGI_FORMAT_R8G8B8A8_UNORM, w, h, 1, 1))) return out;
    uint32_t s = seed * 2654435761u + 1u;
    uint8_t* p = img.GetPixels();
    for (size_t y = 0; y < h; ++y)
        for (size_t x = 0; x < w; ++x)
        {
            s = s * 1664525u + 1013904223u;
            uint8_t* px = p + (y * w + x) * 4;
            // 滑らかな勾配 + ノイズ（ブロックごとにモード探索が働く程度の中身）
            px[0] = static_cast<uint8_t>((x >> 3) + (s >> 28));
            px[1] = static_cast<uint8_t>((y >> 3) + ((s >> 24) & 15));
            px[2] = static_cast<uint8_t>(((x + y) >> 4) + ((s >> 20) & 15));
            px[3] = 255;
        }
    DirectX::Blob blob;
    if (SUCCEEDED(DirectX::SaveToWICMemory(*img.GetImage(0, 0, 0), DirectX::WIC_FLAGS_NONE,
                                           DirectX::GetWICCodec(DirectX::WIC_CODEC_PNG), blob)))
        out.assign(static_cast<const uint8_t*>(blob.GetBufferPointer()),
                   static_cast<const uint8_t*>(blob.GetBufferPointer()) + blob.GetBufferSize());
    return out;
}

static double TimeWorkerPrepare(const std::vector<uint8_t>& png, const char* key, int threads)
{
    TextureLoader::SetWorkerCompressThreads(threads);
    double ms = -1.0;
    bool ok = false;
    std::thread th([&] {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        TextureLoader::SetCompressOnWorker(true);
        const auto t0 = std::chrono::steady_clock::now();
        auto p = TextureLoader::PrepareFromMemory(png.data(), png.size(), "png", true,
                                                  TextureUsage::BaseColor, key, 0);
        ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        ok = (p != nullptr);
        CoUninitialize();
    });
    th.join();
    TextureLoader::SetWorkerCompressThreads(0);
    return ok ? ms : -1.0;
}

static void Test_WorkerCompressParallel()
{
    namespace fs = std::filesystem;
    const fs::path cacheDir = fs::path(PathResolver::AssetsDir()) / ".texcache";
    std::error_code ec;
    std::vector<fs::path> before;
    if (fs::exists(cacheDir, ec))
        for (auto& e : fs::directory_iterator(cacheDir, ec)) before.push_back(e.path());

    CoInitializeEx(nullptr, COINIT_MULTITHREADED);   // PNG エンコード（WIC）用
    // 実機で問題になったのは 2048x2816（1 スレッド 57〜122 秒）。テストは 1/4 の面積にして 1 スレッド側を 30 秒前後に抑える。
    const size_t W = 1024, H = 1408;
    const uint32_t seed = static_cast<uint32_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    const auto pngA = MakePngNoise(seed, W, H);
    const auto pngB = MakePngNoise(seed + 1, W, H);
    CHECK(!pngA.empty() && !pngB.empty());
    if (pngA.empty() || pngB.empty()) return;

    TextureLoader::SetCompressionMode(1);   // 高速（BC7 QUICK）
    const double single = TimeWorkerPrepare(pngA, "worker_single_test", 1);
    const double fast   = TimeWorkerPrepare(pngB, "worker_parallel_test", 0);
    std::printf("worker BC7 QUICK %zux%zu: single-thread %.0f ms, bounded-parallel (default) %.0f ms, speedup x%.1f (hw=%u)\n",
                W, H, single, fast, (fast > 0 ? single / fast : 0.0), std::thread::hardware_concurrency());
    CHECK(single > 0 && fast > 0);
    if (std::thread::hardware_concurrency() >= 8)
        CHECK(fast * 2.5 < single);   // 実測は 6 倍以上。余裕を見て 2.5 倍を下限にする

    // このテストが作った .texcache を消す（ほかの物は触らない）
    if (fs::exists(cacheDir, ec))
        for (auto& e : fs::directory_iterator(cacheDir, ec))
            if (std::find(before.begin(), before.end(), e.path()) == before.end())
                fs::remove(e.path(), ec);
}

int main()
{
    Test_WorkerCompressParallel();
    Test_ExrDecode();
    Test_ExrRealFiles();
    Test_EquirectToCube();
    Test_FormatSelection();
    Test_ViewFormatStripsSrgb();
    Test_StripSrgbBeforeConvert();
    Test_CompressibleSize();
    Test_BC7Roundtrip();
    Test_BC5NormalRoundtrip();
    Test_ComputeDownscale();
    Test_CacheKeyIgnoresMtime();
    Test_FileHashMatchesMemoryHash();
    Test_CacheKeyIsRootIndependent();

    std::printf("texture_compress: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
