#pragma once

#include <cstdint>
#include <unordered_map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "core/Types.h"
#include "resource/TextureLoader.h"   // TextureUsage（BC 圧縮の形式選択に使う）
#include "core/jobs/JobSystem.h"      // テクスチャの Prepare ジョブ（設計書 §4.2）
#include <deque>

struct ID3D12GraphicsCommandList;

namespace dx12e
{

class Texture;
class Mesh;
struct Material;
class Skeleton;
class AnimationClip;
class NodeGraph;
class NodeAnimationClip;
class GraphicsDevice;
class DescriptorHeap;

// モデルキャッシュ（同一パスのモデルを共有）
struct CachedModel
{
    std::vector<std::unique_ptr<Mesh>>          meshes;
    std::vector<std::unique_ptr<Material>>      materials;
    std::unique_ptr<Skeleton>                   skeleton;   // null = static mesh
    std::vector<std::unique_ptr<AnimationClip>> animClips;

    // Node animation（skeleton が null でアニメーションがある場合）
    std::unique_ptr<NodeGraph>                         nodeGraph;
    std::vector<std::unique_ptr<NodeAnimationClip>>    nodeAnimClips;

    // ---- 仮想ジオメトリ ----
    // .vgeo（直接 / 自動 cook のどちらでも）のプロキシ: meshes[i] が .vgeo のどの材質番号か（ModelData::vgMaterialOfMesh）。
    std::vector<uint32_t> vgMaterialOfMesh;
    // 自動 cook（resource/VgAutoCook）で .glb / .fbx / .obj の代わりに読んだ .vgeo の絶対パス。空 = 自動 cook ではない。
    // MeshRenderer::vgAutoPath へ写され、VG がこのパスのアセットで描く（meshes はプロキシ）。
    std::string vgAutoVgeo;
    // 自動 cook の最中の仮表示（箱 1 個）。cook が終わったら ResourceManager::PumpVgAuto が差し替える。
    bool vgPlaceholder = false;
};

// dx12_reload_assets の結果。どれを読み直したか / どれを見送ったかを MCP へそのまま返す。
struct AssetReloadResult
{
    int checkedTextures = 0;
    int checkedModels   = 0;
    // 読み直したもの（assets 相対に直す前の実パス。呼び出し側が相対化する）
    std::vector<std::string> textures;
    std::vector<std::string> models;
    // 読み直せなかったもの（"パス: 理由"）。黙って飛ばすと「効かないツール」になる。
    std::vector<std::string> skipped;
};

class ResourceManager
{
public:
    void Initialize(GraphicsDevice* device, DescriptorHeap* srvHeap,
                    ID3D12GraphicsCommandList* cmdList);

    // usage は BC 圧縮の形式選択に使う（既定 Unknown = 圧縮しない＝従来どおり）。
    // マテリアルのスロットが分かっている呼び出し側（ModelLoader / .dxmat / Inspector の上書き）
    // だけが BaseColor / Normal / NonColor を渡すこと。
    // maxDimension > 0 = 長辺をそこまで縮めて読む（0 = 等倍）。アセットブラウザの
    // サムネイル専用。キャッシュキーにも混ぜてあるので、同じ画像を等倍で要求する経路
    // （UI 画像・マテリアル）が縮小版を掴むことはない。
    Texture* GetOrLoadTexture(
        const std::wstring& filePath,
        ID3D12GraphicsCommandList* cmdList,
        bool srgb = true,
        TextureUsage usage = TextureUsage::Unknown,
        u32 maxDimension = 0);

    // ---- テクスチャの Prepare / Commit（設計書 §4.2）----
    //   BeginTexturePrepare … メインスレッド。キャッシュに無く、準備中でもなければ Prepare ジョブ（Critical）を 1 本投げる。
    //                         ジョブはファイル読み・デコード・CPU ミップ・BC 圧縮（1 本にまとめる）・解析まで。GPU / SRV / キャッシュに触らない。
    //                         usage==Unknown の UI / スプライトもここでデコードする（切替中にメインでデコードしない）。
    //   PumpTextureCommits  … 毎フレーム（メインスレッド）。準備が済んだ物を、時間（budgetMs）と転送量（budgetBytes）の範囲で
    //                         SRV 確保・キャッシュ登録・UploadRing へ Commit する。超えた分は次のフレームへ回る。
    //                         リングの空きが足りないときも回す（専用 staging を増やさない）。1 件目は必ず進める。戻り値 = まだ準備中 / 待ちの件数。
    //   IsTextureResolved   … キャッシュにある（読めなかった印も含む）＝その参照は片づいた。
    //   GetOrLoadTexture は準備中の物があれば、そのジョブの完了を待って Commit する（同じ画像を 2 回デコードしない）。
    void   BeginTexturePrepare(const std::wstring& filePath, bool srgb = true,
                               TextureUsage usage = TextureUsage::Unknown, u32 maxDimension = 0);
    size_t PumpTextureCommits(ID3D12GraphicsCommandList* cmdList, double budgetMs, u64 budgetBytes);
    bool   IsTextureResolved(const std::wstring& filePath, bool srgb = true,
                             TextureUsage usage = TextureUsage::Unknown, u32 maxDimension = 0) const;
    size_t PendingTexturePrepares() const { return m_texPending.size(); }
    //   CancelTexturePrepares … 待ちの Prepare を全部捨てる（まだ着手していないジョブは走らせない。走行中のものは終わるまで待たず、結果は使われない）。
    //                           窓を閉じた / Play を止めたときのロード取り消し用（メインスレッド）。
    void   CancelTexturePrepares();

    // モデル読み込み（キャッシュ付き）
    const CachedModel* GetOrLoadModel(
        const std::string& filePath,
        ID3D12GraphicsCommandList* cmdList);

    // 埋め込みテクスチャ用（usage は GetOrLoadTexture と同じ意味＝BC 圧縮の形式選択）
    Texture* GetOrLoadEmbeddedTexture(
        const std::string& key,
        const uint8_t* data, size_t dataSize,
        const char* formatHint,
        ID3D12GraphicsCommandList* cmdList,
        bool srgb = true,
        TextureUsage usage = TextureUsage::Unknown);

    // ---- 読み込みの要約（設計書 §4.5。1 件ごとのログは Debug に下げ、区切りごとに 1 行の要約だけ Info で出す）----
    //   キャッシュにミスして読んだ件数と、その壁時間の合計（メインスレッドだけが呼ぶ）。TakeLoadSummary で取り出して 0 に戻す。
    struct LoadSummary
    {
        u32    textures = 0, models = 0;
        double textureMs = 0.0, modelMs = 0.0;
    };
    LoadSummary TakeLoadSummary();

    // 同じ絶対パスのモデルが読み込み済み（キャッシュにある）か。AssetPrefetch が「もう読んである物は先読みしない」の判定に使う。
    // 正規化キーの索引（m_normKeyCache）に載っている物だけを「あり」とする（無ければ false = 先読みする側に倒す＝無害）。
    bool IsModelCached(const std::string& filePath);

    Texture* GetDefaultWhiteTexture() const { return m_defaultWhite.get(); }
    Texture* GetDefaultNormalTexture() const { return m_defaultNormal.get(); }
    Texture* GetDefaultMetalRoughnessTexture() const { return m_defaultMetalRoughness.get(); }
    // 自己発光(emissive)の既定。材質 SRV ブロックの 4 枚目を必ず埋めるために使う。
    Texture* GetDefaultBlackTexture() const { return m_defaultBlack.get(); }
    // 既定の材質 SRV ブロック（白/平坦法線/既定MR/黒/黒 の 5 連続）。Material が無い描画のフォールバック用。
    u32 GetDefaultMaterialSrvBlock() const { return m_defaultMaterialBlock; }
    GraphicsDevice* GetDevice() const { return m_device; }
    DescriptorHeap* GetSrvHeap() const { return m_srvHeap; }

    // ---- バインドレス（SM 6.6 の ResourceDescriptorHeap[]）向け: テクスチャの永続 SRV 添字 --------------
    // ★マテリアルグラフ G2b: パラメータプールのテクスチャスロットへ書く値（設計書 §3.6）。
    //   ここでの「添字」は m_srvHeap（シェーダ可視の CBV/SRV/UAV ヒープ）の先頭からの番号で、
    //   HLSL の ResourceDescriptorHeap[添字] の添字そのもの（Texture::GetSrvIndex() と同じ値）。
    //   ★永続性の保証（G2a で確認済み。tests/resource_srv_index_test.cpp が機械的に見張る）:
    //     ・読み込んだテクスチャは AllocateIndex した添字を【プロセスの終わりまで】持つ
    //       （キャッシュから追い出さない・Free しない。読み込み失敗の nullptr だけは添字が無い）。
    //     ・ホットリロード（ReloadChangedAssets）は同じ Texture オブジェクトの中身を差し替えるだけで
    //       添字を変えない（Texture::AdoptFrom）。
    //     ・ヒープは起動時に 1 度作るだけで拡張も再作成もしない（GetCapacity() は不変）。
    //   ★シェーダは Texture2D<float4> として引く＝2D 単枚だけが対象。cube / 配列は kInvalidSrvIndex を返す。
    //   ★キャッシュキーは GetOrLoadTexture と同じ（パス文字列 + sRGB + usage + 最大寸法）。パスの表記
    //     （区切り文字・大小）は正規化しない＝呼び出し側（グラフのテクスチャパラメータ）が一貫した表記で渡すこと。
    static constexpr u32 kInvalidSrvIndex = UINT32_MAX;
    // GetOrLoadTexture して添字を返す（読めなければ kInvalidSrvIndex）。
    u32 GetOrLoadTextureSrvIndex(const std::wstring& filePath, ID3D12GraphicsCommandList* cmdList,
                                 bool srgb = true, TextureUsage usage = TextureUsage::Unknown,
                                 u32 maxDimension = 0);
    // 読み込み済みのときだけ添字を返す（ロードしない。未ロード / 失敗 / 2D 単枚でない = kInvalidSrvIndex）。
    u32 FindTextureSrvIndex(const std::wstring& filePath, bool srgb = true,
                            TextureUsage usage = TextureUsage::Unknown, u32 maxDimension = 0) const;

    // キャッシュ済みテクスチャ（+ 既定の 4 枚）の SRV 添字の点検。バインドレスが前提とする不変条件:
    //   ・添字が有効（UINT32_MAX でない）・ヒープ容量未満・互いに一意（同じ添字を 2 枚が共有していない）
    struct SrvIndexAudit
    {
        u32 textures   = 0;   // 点検した枚数（キャッシュの成功エントリ + 既定 4 枚）
        u32 invalid    = 0;   // 添字が未設定
        u32 outOfRange = 0;   // ヒープ容量以上
        u32 duplicates = 0;   // 他の 1 枚と添字が同じ
        u32 notPlain2d = 0;   // cube / 配列（Texture2D として引けない。エラーではなく情報）
        u32 capacity   = 0;   // ヒープ容量
        bool Ok() const { return invalid == 0 && outOfRange == 0 && duplicates == 0; }
    };
    SrvIndexAudit AuditTextureSrvIndices() const;
    // （キャッシュキー, 添字）の一覧。ホットリロードやシーン切替の前後で取って比べると、添字が動かないことを言える。
    std::vector<std::pair<std::wstring, u32>> SnapshotTextureSrvIndices() const;

    // ---- ホットリロード（dx12_reload_assets の実体）----------------------
    // ディスクの更新時刻が読み込み時より新しいキャッシュだけを読み直す（force で全件）。
    // prefixUtf8 が空でなければ、その前方一致のパスだけを対象にする（正規化済み generic 形式）。
    //
    // ★テクスチャは **同じ Texture オブジェクト / 同じ SRV インデックスのまま** 中身を
    //   差し替える（Texture::AdoptFrom）。Material の 3 連続 SRV ブロックはリソースを
    //   握り直す必要があるので、テクスチャを 1 枚でも読み直したらモデルキャッシュ側の
    //   マテリアルブロックを全部張り直す（3 回の CreateSRV だけ＝安い）。
    // ★モデルは CachedModel を作り直すので Mesh*/Material* が **全部変わる**。
    //   MeshRenderer の再バインドと BLAS キャッシュの無効化は呼び出し側
    //   （Application::McpReloadAssets）の仕事。ここは reloaded に載せて知らせるだけ。
    AssetReloadResult ReloadChangedAssets(ID3D12GraphicsCommandList* cmdList,
                                          const std::string& prefixUtf8, bool force);

    // GetOrLoadModel と同じ正規化（MeshRenderer.modelPath からキャッシュキーを引くのに使う）
    static std::string NormalizeModelKey(const std::string& filePath);

    // 読み直したモデルのキー → 新しい CachedModel（ReloadChangedAssets の後だけ有効）
    const CachedModel* FindModel(const std::string& key) const;

    // ---- 仮想ジオメトリの自動 cook（resource/VgAutoCook）----
    // 毎フレーム（メインスレッド）。cook が終わったモデル（仮の箱 / 手動 cook した通常モデル）をキャッシュから外し、
    // (キー = NormalizeModelKey, 読んだパス) を返す。★読み直しはしない（誰も使っていないモデルを読むと固まる。サムネイル等が
    // 読んだだけの物もある）。呼び出し側は、使っているエンティティがあれば GetOrLoadModel で読み直して張り替え、GPU の完了を
    // 待ってから ReleaseRetiredModels を呼ぶ（古い CachedModel をそこまで生かす）。
    std::vector<std::pair<std::string, std::string>> PumpVgAuto();
    void ReleaseRetiredModels();
    bool HasRetiredModels() const { return !m_vgRetiredModels.empty(); }
    // モデルの世代。ReloadChangedAssets が CachedModel を作り直すたびに +1。
    // Mesh* / Material* を永続的に握る側（植生・BLAS・PT など）は、自分が記録した世代と比べて
    // 違えば握っているポインタを捨てて組み直す（呼び出し側の「張り替え漏れ」をここで拾う）。
    u64 ModelGeneration() const { return m_modelGeneration; }

    void FinishUploads();
    // 直近のフレームで新しいアップロード(テクスチャ/モデル)を積んだか。
    // true のフレームだけ WaitIdle+FinishUploads する＝定常時の毎フレーム全同期を撤廃。
    bool HasPendingUploads() const { return m_uploadsPending; }

    // 毎フレーム末尾用: 今フレームで新規ロードされたテクスチャのステージングだけを
    // 遅延解放キューへ回す。FinishUploads(全キャッシュ走査)と違い O(新規ロード数)。
    void DeferPendingUploads();

private:
    GraphicsDevice*  m_device  = nullptr;
    DescriptorHeap*  m_srvHeap = nullptr;
    // キャッシュ 1 件。ホットリロードのために「どのファイルをどの設定で読んだか」と
    // 読んだ時点の更新時刻を控える（texture が null = ロード失敗を覚えている枠）。
    struct TextureCacheEntry
    {
        std::unique_ptr<Texture> texture;
        std::wstring  path;                       // 実ファイルの絶対パス（埋め込みは空 = 再読込対象外）
        bool          srgb  = true;
        TextureUsage  usage = TextureUsage::Unknown;
        u32           maxDimension = 0;
        int64_t       stamp = 0;                  // 読んだ時点の last_write_time（0 = 不明）
        bool          plain2d = true;             // 2D 単枚のみ張り直せる（cube/array は SRV の張り方が別）
    };
    std::unordered_map<std::wstring, TextureCacheEntry> m_textureCache;

    // Prepare ジョブの待ち行列（キー = キャッシュキー。メインスレッドだけが触る）
    struct PendingTexture
    {
        std::wstring path;
        bool         srgb = true;
        TextureUsage usage = TextureUsage::Unknown;
        u32          maxDimension = 0;
        jobs::JobHandle<std::shared_ptr<TextureLoader::PreparedTexture>> job;
    };
    std::unordered_map<std::wstring, PendingTexture> m_texPending;
    std::deque<std::wstring>                         m_texPendingOrder;   // 投げた順（Commit もこの順を優先）
    // 読み込み結果（nullptr = 失敗）をキャッシュへ載せる共通の後段（SRV 確保・登録・遅延解放の予約）
    Texture* FinishTextureLoad(const std::wstring& cacheKey, const std::wstring& filePath, bool srgb,
                               TextureUsage usage, u32 maxDimension, std::unique_ptr<Texture> texture);
    LoadSummary m_loadSummary;
    std::unique_ptr<Texture> m_defaultWhite;
    std::unique_ptr<Texture> m_defaultNormal;         // (128,128,255,255) = flat normal
    std::unique_ptr<Texture> m_defaultMetalRoughness; // (0,128,0,255) = non-metal, mid-rough
    u32 m_defaultMaterialBlock = 0xFFFFFFFFu;
    std::unique_ptr<Texture> m_defaultBlack;          // (0,0,0,255) = 無発光(emissive の既定)
    struct ModelCacheEntry
    {
        std::unique_ptr<CachedModel> model;
        std::string path;    // 実際に読んだファイルパス
        int64_t     stamp = 0;
    };
    std::unordered_map<std::string, ModelCacheEntry> m_modelCache;

    // 再読込で置き換えられた古い CachedModel / マテリアルの SRV ブロックは、すぐには壊さず
    // kRetireFrames フレーム保留する（DeferPendingUploads が毎フレーム数える）。
    // 万一どこかが古い Mesh* / Material* を握っていても、解放済みメモリを読んで GPU がハングする代わりに
    // 「古い絵が出る」だけで済む。フレーム多重化（最大 3）より十分長い値にしてある。
    static constexpr u32 kRetireFrames = 8;
    struct RetiredModel { std::unique_ptr<CachedModel> model; u32 framesLeft = kRetireFrames; };
    struct RetiredSrvBlock { u32 start = 0; u32 framesLeft = kRetireFrames; };
    std::vector<RetiredModel>    m_retiredModels;
    std::vector<RetiredSrvBlock> m_retiredSrvBlocks;
    u64 m_modelGeneration = 0;

    // 入力文字列 → NormalizeModelKey の結果（weakly_canonical がファイルシステムを叩いて 1 回 ~30µs かかるため、
    // 同じモデルを何千体も置くシーン読み込みで支配的だった）。★読み込みに成功したパスだけ入れる
    //（存在しなかった綴りの正規化結果は、ファイルができたあと変わりうる＝キャッシュしない）。
    // m_modelCache は削除されない（再読込は同じキーの実体を差し替えるだけ）ので無効化は要らない。
    std::unordered_map<std::string, std::string> m_normKeyCache;
    std::mutex m_normKeyMutex;

    // マテリアルの 3 連続 SRV ブロックを今のテクスチャ実体で張り直す（テクスチャ再読込後）
    void RefreshMaterialSrvBlocks();

    // 仮想ジオメトリの自動 cook: cook 中の仮表示（箱）/ 差し替えで外した古いモデル
    std::unique_ptr<CachedModel> MakeVgPlaceholder(const float bmin[3], const float bmax[3], ID3D12GraphicsCommandList* cmdList);
    std::vector<std::unique_ptr<CachedModel>> m_vgRetiredModels;   // ReleaseRetiredModels が GPU 待ちのあとで解放（再読込の m_retiredModels とは別）

    // 今フレームでロードされ、アップロードステージングが未回収のテクスチャ
    // (キャッシュは解放されないので生ポインタで安全)。毎フレーム末尾の
    // DeferPendingUploads がフェンス連動の遅延解放キューへ回す。
    std::vector<Texture*> m_pendingUploads;
    // 今フレームでロードされ、VB/IB ステージングが未回収のメッシュ（キャッシュ所有なので生ポインタ）
    std::vector<Mesh*> m_pendingMeshUploads;
    bool m_uploadsPending = false;  // FinishUploads/DeferPendingUploads で false に戻す
};

} // namespace dx12e
