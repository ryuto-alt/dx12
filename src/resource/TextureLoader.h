#pragma once

#include <dxgiformat.h>

#include <string>
#include <memory>
#include <vector>
#include <cstdint>

struct ID3D12GraphicsCommandList;
namespace DirectX { class ScratchImage; struct TexMetadata; }

namespace dx12e
{

class Texture;
class GraphicsDevice;

// テクスチャの用途。BC 圧縮の形式選択に使う。
// 用途が分かっている経路(モデルのマテリアル / .dxmat / Inspector のテクスチャ上書き)だけ圧縮し、
// 判定できない経路(UI 画像・アイコン・スプライト・3D LUT 等)は Unknown = 無圧縮で安全側に倒す。
enum class TextureUsage
{
    Unknown = 0,  // 用途不明 → 圧縮しない
    BaseColor,    // アルベド / ベースカラー(sRGB) → BC7_UNORM_SRGB
    Normal,       // 法線マップ(linear, xy のみ) → BC5_UNORM（z はシェーダで再構成）
    NonColor,     // ORM / metallic-roughness / マスク(linear) → BC7_UNORM
};

// MCP asset_info 用: GPU を使わずテクスチャのメタ情報だけ読む(DirectXTex のみ)。
struct TextureProbeInfo
{
    bool        ok = false;
    std::string error;
    uint32_t width = 0, height = 0, mipLevels = 0, arraySize = 0;
    std::string format;      // DXGI_FORMAT 名(未知の値は数値)
    bool isCubemap = false;
};

class TextureLoader
{
public:
    // ---- BC 圧縮（取り込み時に DirectXTex の Compress を通し、結果を .dds でディスクキャッシュする）----
    // settings.json の "texture_compression" で切り替える。
    //   0 = 無圧縮（ハードウェア/ツール差で絵が壊れた時の逃げ道。従来の R8G8B8A8 で読む）
    //   1 = 高速（既定。BC7 は TEX_COMPRESS_BC7_QUICK ＝ mode6 のみ）
    //   2 = 高品質（BC7 の全モード探索。実測で 1 の 30〜35 倍遅い）
    // ★ 1 と 2 は .texcache のキーが別なので、切り替えると一度だけ作り直しになる。
    enum class CompressionMode : int { Off = 0, Fast = 1, HighQuality = 2 };
    static void SetCompressionMode(int mode);
    static CompressionMode GetCompressionMode();

    // ---- BC キャッシュの当たり具合（診断。設計書 §4.5 の読み込み要約と、pak の texcache が効いているかの確認用）----
    //   pakHit = ビルド時に pak へ焼いた "texcache/" に当たった / diskHit = 実行時のローカルキャッシュに当たった /
    //   miss = どちらにも無くデコード + 圧縮した（BC 対象のテクスチャだけ数える。usage==Unknown・DDS は対象外）/
    //   unknownUsage = usage==Unknown のためキャッシュを引かずに毎回デコードした枚数（UI 画像・スプライト）。
    struct CacheStats { uint32_t pakHit = 0, diskHit = 0, miss = 0, unknownUsage = 0; };
    static CacheStats TakeCacheStats();   // 取り出して 0 に戻す（どのスレッドからでも）
    static bool IsCompressionEnabled();

    // 用途 + 元フォーマットから BC 形式を決める純関数（DXGI_FORMAT_UNKNOWN = 圧縮しない）。
    // float 系(HDR)は用途に関わらず BC6H_UF16。テストから直接叩けるよう public にしてある。
    // 読み込み時の色空間指定を、実際のリソース形式へ確定させる。
    // srgb=false は「sRGB を付けない」ではなく「sRGB を外す」でなければならない。
    // 詳しい理由は .cpp 側の実装コメントを参照。
    static DXGI_FORMAT SelectViewFormat(DXGI_FORMAT fmt, bool srgb);

    // リニアで読む（srgb=false）画像の sRGB の印を、読み込み直後（縮小・ミップ・BC 圧縮より前）に外す。値は変えない。
    // ビューの形式だけ直しても、DirectXTex の Convert が形式から色空間を決めて圧縮前に値を化かす。.cpp のコメント参照。
    // 戻り値: 外したら true（圧縮キャッシュのキーを分ける）。テストから叩けるよう public。
    static bool NeedsSrgbStrip(const DirectX::TexMetadata& meta, bool srgb);
    static bool StripSrgbForLinear(DirectX::ScratchImage& scratch, bool srgb);

    static DXGI_FORMAT SelectCompressedFormat(TextureUsage usage, DXGI_FORMAT srcFormat, bool srgb);

    // BC の 4x4 ブロック制約 / 2D 単体かどうかで圧縮可否を判定する純関数。
    // 画像が「実際に不透明でないピクセルを含む」か。BC 圧縮済みでも判定できる（DirectXTex の
    // IsAlphaAllOpaque）。アルファの無い形式（BC1 のアルファ無し含む）は false。GPU 不要の純関数。
    static bool HasTransparentAlpha(const DirectX::ScratchImage& image);

    // G / B チャンネルの画像全体の平均（0..1）。BC 圧縮済みでも、長辺 64 以下の小さい mip を展開して求める。
    // metalRoughness テクスチャの代表値（G=roughness / B=metallic）。求められなければ false。GPU 不要の純関数。
    static bool AverageGB(const DirectX::ScratchImage& image, float& outG, float& outB);

    // 起動時の先読み用（裏のスレッドから呼んでよい。GPU 不要）: BC 圧縮済みの DDS の解析（透明の有無・G/B 平均）を先に済ませて
    // メモリへ置く。LoadFromMemory が同じ中身を読んだとき、同じ値をそのまま使う（結果は本体が求めるものと同一）。形が合わなければ何もしない。
    static void PrefetchAnalysis(const uint8_t* data, size_t size);
    static void ClearPrefetchedAnalysis();   // 先読みの解析を捨てる（読み込みが終わったあと）

    static bool IsCompressibleSize(size_t width, size_t height, size_t arraySize, size_t depth);

    // 長辺を maxDim に収めるサイズを縦横比を保って求める純関数。
    // 縮小が不要（maxDim==0 / 既に収まっている / サイズ 0）なら false を返し out は触らない。
    static bool ComputeDownscale(size_t width, size_t height, uint32_t maxDim,
                                 size_t& outWidth, size_t& outHeight);

    // BC 圧縮ディスクキャッシュ（assets/.texcache/）のキーに使う「ファイルの中身」のハッシュ。
    // 読めない/空なら 0（= キャッシュしない）。
    //
    // ★このキーに**パスや更新時刻を混ぜてはいけない**。git は checkout したファイルの
    //   mtime をその時刻に書き換えるので、mtime が入っているとブランチを行き来するだけで
    //   中身が同じでも全ミスし、1 枚あたり数秒の BC7 圧縮がやり直しになる。
    //   （回帰テスト: tests/texture_compress_test.cpp の Test_CacheKeyIgnoresMtime）
    //
    // 同じファイルは (srgb, usage) 違いで何度も読まれるため、実装側で
    // (パス, サイズ, 更新時刻) をキーにメモ化してある。スレッドセーフ。
    static uint64_t ContentHashForCacheKey(const std::wstring& filePath);

    // ビルド時の事前生成（DX12E_TEXBAKE_DIR 付きで起動した配布ゲーム）が使った BC キャッシュ
    // （"t<hex>.dds"）の一覧を 1 行 1 件で書き出す。BuildGame が pak の "texcache/" へ追記する元。
    static bool WriteBakeList(const std::string& listPath);

    // テクスチャ圧縮キャッシュのキーに使う「パス」の正規化（assets/ 相対・小文字・"/" 区切り・".." 畳み込み）。
    // プロジェクトの置き場所が違っても同じ値になることを回帰テストが見張る。
    static std::string NormalizeCacheKeyPath(const std::string& key);

    // BC 圧縮ディスクキャッシュだけを先に作る（GPU リソースは作らない）。
    //
    // 「デコード → 縮小 → ミップ生成 → BC 圧縮 → assets/.texcache へ .dds を書く」までを
    // 実行して結果を捨てる。D3D12 に一切触れないので【ワーカースレッドから呼べる】。
    // これを事前に回しておくと、後から LoadFromFile が走ったときにキャッシュヒットになり、
    // メインスレッドはアップロードだけで済む。
    //
    // 引数は LoadFromFile と同じ意味にすること。特に srgb / usage / maxDimension が
    // 実際の読み込みとズレるとキャッシュキーが変わり、先読みが無駄になる。
    //
    // ★呼び出し側はスレッドごとに CoInitializeEx を済ませておくこと（WIC が要求する）。
    // ★同じファイルを複数スレッドから同時に渡さないこと（同一 .dds へ同時に書き込む）。
    enum class PrewarmResult
    {
        Compressed,     // 圧縮してキャッシュを作った（時間がかかったのはこれ）
        AlreadyCached,  // 既にキャッシュがあった（何もしていない）
        Skipped,        // 対象外（.dds / 用途不明）
        Failed,         // 読めなかった
    };
    static PrewarmResult PrewarmCompressedCache(const std::wstring& filePath, bool srgb,
                                                TextureUsage usage, uint32_t maxDimension = 0);

    static TextureProbeInfo Probe(const std::wstring& filePath);

    // MCP read_texture 用: 対応形式(dds/tga/hdr/WIC 系)を PNG へ変換して保存する。
    // 長辺が maxSize を超える場合はアスペクト比を保って縮小。成功で true。
    static bool ConvertToPng(const std::wstring& srcPath, const std::wstring& dstPngPath,
                             uint32_t maxSize, std::string& outError,
                             uint32_t& outWidth, uint32_t& outHeight);

    // maxDimension > 0 なら、長辺がそれを超える画像を読み込み時点で縮小する（0 = 等倍＝従来どおり）。
    // 用途はサムネイル。80px のセルに 4K テクスチャを等倍で置くと VRAM が一瞬で溶ける。
    // ★BC 圧縮済み / 配列 / ボリュームは縮小しない（DirectXTex の Resize が扱えない）。
    static std::unique_ptr<Texture> LoadFromFile(
        GraphicsDevice& device,
        ID3D12GraphicsCommandList* cmdList,
        const std::wstring& filePath,
        bool srgb = true,   // false = linear (normal/metalRoughness maps)
        TextureUsage usage = TextureUsage::Unknown,
        uint32_t maxDimension = 0);

    // IBL 環境キューブ用：.dds の TEXTURECUBE を 6 面×全 mip でロードする。
    // SRV(TextureCube) は呼び出し側で Texture::CreateCubeSRV を使って張ること。
    static std::unique_ptr<Texture> LoadCubeFromFile(
        GraphicsDevice& device,
        ID3D12GraphicsCommandList* cmdList,
        const std::wstring& filePath,
        bool srgb = false);

    // FBX 埋め込みテクスチャ / VFS(pak・ルーズファイル)用：メモリバッファから読み込み。
    // cacheKey は BC 圧縮結果のディスクキャッシュを引くための識別子（通常は元ファイルのパス）。
    // 空文字なら圧縮はするがキャッシュしない（＝毎回圧縮する。用途不明なら usage=Unknown で圧縮自体しない）。
    static std::unique_ptr<Texture> LoadFromMemory(
        GraphicsDevice& device,
        ID3D12GraphicsCommandList* cmdList,
        const uint8_t* data, size_t dataSize,
        const char* formatHint,
        bool srgb = true,
        TextureUsage usage = TextureUsage::Unknown,
        const std::string& cacheKey = std::string(),
        uint32_t maxDimension = 0);

    // ---- Prepare / Commit（設計書 §4.2。LoadFromMemory / LoadFromFile を「CPU の部分」と「GPU へ上げる部分」に割った物）----
    //   Prepare … ファイル / メモリ → BC キャッシュ引き or デコード → 縮小 → ミップ → BC 圧縮 → 透明・G/B 解析。D3D に一切触れない
    //             （ワーカーから呼んでよい。usage==Unknown の UI / スプライトもここで CPU ミップまで済む）。失敗は nullptr。
    //   Commit  … メインスレッド。Texture::Initialize（UploadContext の中なら UploadRing へ出る）。
    //   LoadFromMemory / LoadFromFile = Prepare + Commit（従来の呼び出し側はそのまま動く）。
    //   ★ワーカーから使うときは、先にそのスレッドで SetCompressOnWorker(true)（BC 圧縮を 1 本に絞り、TEX_COMPRESS_PARALLEL を使わない）。
    struct PreparedTexture;
    static std::shared_ptr<PreparedTexture> PrepareFromMemory(
        const uint8_t* data, size_t dataSize, const char* formatHint,
        bool srgb = true, TextureUsage usage = TextureUsage::Unknown,
        const std::string& cacheKey = std::string(), uint32_t maxDimension = 0);
    static std::shared_ptr<PreparedTexture> PrepareFromFile(
        const std::wstring& filePath, bool srgb = true, TextureUsage usage = TextureUsage::Unknown,
        uint32_t maxDimension = 0);
    static std::unique_ptr<Texture> CommitPrepared(GraphicsDevice& device, ID3D12GraphicsCommandList* cmdList,
                                                   PreparedTexture& prepared);
    static uint64_t PreparedUploadBytes(const PreparedTexture& prepared);   // GPU へ送るバイト数の目安（Commit の予算用）
    static void SetCompressOnWorker(bool on);                               // 今のスレッドの BC 圧縮を「同時 1 枚（funnel）・スレッド数を絞った並列」モードにする
    // ワーカー圧縮の OpenMP スレッド数。0 = 自動 max(2, コア数-4)、1 = 並列なし、n = n スレッド（テスト/調整用）。
    static void SetWorkerCompressThreads(int n);

    // glTF の occlusionTexture が metallicRoughness と別画像のとき、読み込み時に ORM（R=AO / G=roughness /
    // B=metallic）を 1 枚へ詰める。入力はエンコード済みバイト列（PNG/JPG 等の WIC 形式）。
    //   ao  : AO 画像（R を AO として使う。グレースケールも R に入る）
    //   mr  : metallicRoughness 画像（G/B を使う）。mrData == nullptr なら G=B=255（＝係数がそのまま効く）
    //   解像度が違えば大きい方へ DirectXTex でリサイズして揃える。色空間は解釈しない（リニアの生バイト）。
    // 結果は PNG（RGBA8, A=255）。呼び出し側は NonColor でそのまま GetOrLoadEmbeddedTexture へ渡せる。
    // GPU に触れない純関数（単体テスト可）。要 CoInitializeEx（WIC）。
    static bool ComposeOrmPng(const uint8_t* mrData, size_t mrSize,
                              const uint8_t* aoData, size_t aoSize,
                              std::vector<uint8_t>& outPng, std::string& outError);

    // 地形レイヤー配列用：CPU 側で組み上げた RGBA8 スライス列から Texture2DArray を作る。
    //   ミップ生成 → BC 圧縮（.texcache にキャッシュ）→ GPU アップロードまで一括で行う。
    // slices の各要素は width*height*4 バイトの RGBA8（先頭 = スライス 0）。
    // SRV は呼び出し側が Texture::CreateArraySRV で張ること。
    // contentHash は「元素材が変わったらキャッシュを捨てる」ための識別子（0 ならキャッシュしない）。
    static std::unique_ptr<Texture> CreateArrayFromRGBA(
        GraphicsDevice& device,
        ID3D12GraphicsCommandList* cmdList,
        const std::vector<const uint8_t*>& slices,
        uint32_t width, uint32_t height,
        bool srgb,
        TextureUsage usage,
        const std::string& cacheKey,
        uint64_t contentHash);

    // VFS / pak 経由キューブマップ用：メモリバッファから .dds キューブマップを読み込む。
    // IsCubemap() && arraySize==6 でなければ nullptr を返す。
    static std::unique_ptr<Texture> LoadCubeFromMemory(
        GraphicsDevice& device,
        ID3D12GraphicsCommandList* cmdList,
        const uint8_t* data, size_t dataSize,
        bool srgb = false);

    // equirect(正距円筒)の .hdr / .exr をキューブマップ(fp16・全ミップ)へ変換して読み込む。
    // ext は ".hdr" / ".exr"。変換結果は BC 圧縮キャッシュと同じ置き場(pak の texcache/・.texcache/)に
    // キューブの .dds として保存し、次回以降は変換せずに読む(ビルド時の bake にも乗る)。
    // fp16 の上限(65504)を超える画素(太陽)は 60000 に丸める。失敗は nullptr(ログに理由)。
    static std::unique_ptr<Texture> LoadCubeFromEquirectMemory(
        GraphicsDevice& device,
        ID3D12GraphicsCommandList* cmdList,
        const uint8_t* data, size_t dataSize,
        const std::string& ext,
        const std::string& cacheKey);

    // 上の LoadCubeFromEquirectMemory を「CPU の部分」と「GPU へ上げる部分」に割った物（設計書 §4.4: デコード + ハッシュを job へ）。
    //   Prepare … ハッシュ → キャッシュ読み / デコード + キューブ変換 → キャッシュ保存。D3D に触らないのでワーカーから呼んでよい。
    //   Upload  … メインスレッドで GPU へ上げる（cmdList へ記録）。2 つを続けて呼ぶと LoadCubeFromEquirectMemory と同じ結果。
    //   ★data は Prepare が戻るまで生きていること。戻り値は中身を隠した不透明型（DirectXTex のヘッダを引かないため）。
    struct PreparedCube;
    static std::shared_ptr<PreparedCube> PrepareCubeFromEquirectMemory(
        const uint8_t* data, size_t dataSize,
        const std::string& ext,
        const std::string& cacheKey);
    static std::unique_ptr<Texture> UploadPreparedCube(
        GraphicsDevice& device,
        ID3D12GraphicsCommandList* cmdList,
        PreparedCube& prepared);
};

} // namespace dx12e
