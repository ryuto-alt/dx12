#pragma once

#include <directx/d3d12.h>
#include <wrl/client.h>
#include <DirectXMath.h>
#include <atomic>
#include <deque>
#include <memory>
#include <unordered_map>
#include <vector>

#include "core/Types.h"
#include "graphics/FrameResources.h"
#include "renderer/AccelerationStructure.h"

namespace dx12e
{
class GraphicsDevice;
class Mesh;

// DXR の加速構造（BLAS / TLAS）のライフサイクルを持つクラス（計画09 Step 1）。
//
// 契約:
//  - BLAS は **Mesh 単位・LOD0 固定**でキャッシュする。LOD が切り替わるたびに
//    BLAS を作り直すのは論外だし、影 / GI の精度は LOD0 で持つべき。
//  - TLAS は **中身が変わったフレームだけ全再構築**（更新ではなく再構築なのは NVIDIA の
//    ベストプラクティス: "Build the Top-Level Acceleration Structure rather than Update"）。
//    中身が 1 ビットも変わらないフレームは ReuseLastFrame() で前フレームの TLAS を
//    そのまま使う。変化検知は呼び出し元（Application::BuildDrawList のハッシュ）の担当。
//  - **半透明は入れない。** 半透明を入れると any-hit が要る（2〜10 倍遅い）。
//    スキンドは変形後の頂点が GPU のどこにも存在しない（頂点シェーダ内スキニング）ので
//    compute スキニング（計画09 Step 4）が動いているフレームだけ入る。
//    → 影は「TLAS に入るもの = RT / 入らないもの = CSM」の**排他ハイブリッド**にする
//      （判定は DrawItem.h の IsRaytracedItem() に一本化してある）。
//  - W2-CF6: 静的 BLAS は ALLOW_COMPACTION で建て、ビルド時に COMPACTED_SIZE を読み戻しバッファへ書く。
//    そのフレームのフェンスが完了した後（DeferredRelease のコールバックで知る）、小さいバッファへ
//    CopyRaytracingAccelerationStructure(COMPACT) して差し替える。元のバッファは差し替えと同じフレームで
//    GpuResource::ReleaseResource → DeferredRelease に積まれる＝そのフレームまでの全 in-flight フレームが読み終えてから解放。
//    差し替えたフレームは TLAS のインスタンス記述（BLAS のアドレス）が変わるので、静的キャッシュと TLAS の使い回しを捨てる。
//    スキンドの BLAS は対象外（毎フレーム作り直すので）。
//  - 不透明材質のジオメトリは `D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE`（従来と同じ。any-hit 無し）。
//  - ★RT2: アルファテスト(MASK。葉・柵・金網)の材質だけ OPAQUE を外した BLAS を建てる（TLAS にも入る）。
//    RayQuery の候補ループ（shaders/raytracing/RtBindless.hlsli の RT_PROCEED_WITH_ALPHA）が
//    UV を補間して baseColor の α を見て、カットオフ未満なら素通しにする。
//    BLAS のキャッシュは **(Mesh*, 非不透明か)** の組。材質は Mesh ごとに固定だが、
//    MeshRenderer の alphaModeOverride で同じ Mesh が MASK/不透明どちらにもなり得るので、
//    フラグ違いの BLAS を別物として持つ（共有して取り違えると、葉が板になるか、不透明が重くなる）。
//
// 同期はすべて nullptr の UAV バリアで行う（AS は状態遷移できない）。RtUavBarrier() 参照。
//
// ★ECS に依存しない。DrawItem の走査は Application 側でやり、ここへは
//   「メッシュ + ワールド行列」だけを流し込む（DecalSystem と同じ流儀。
//   Renderer モジュールに entt を持ち込まないため）。
class RaytracingScene
{
public:
    // TLAS へ入れるインスタンスの上限。262144（Application::kMaxInstances）をそのまま流すと
    // INSTANCE_DESC だけで 16.8MB/フレームの UPLOAD 帯域になる。
    static constexpr u32 kMaxRtInstances = 32768;

    // レイのヒット点で頂点属性とマテリアルを引くための表（計画09 Step 5 / バインドレス）。
    // TLAS の InstanceID がそのままこの配列の添字になる。
    // ★shaders/raytracing/RtBindless.hlsli の GeometryInfo とバイト単位で一致させること。
    // ★マテリアル用の別テーブルは作らない。このエンジンは 1 Mesh = 1 Material なので
    //   分けても重複排除の利得が無く、ヒット点での依存ロードが 1 段増えるだけになる
    //   （NVIDIA: "Avoid indirections in accessing index, vertex, and material data"）。
    //
    // ★S0b: 16B → 48B に広げた。tint（packedTint の rgb = scene_spec の color）と自己発光を持つ。
    //   値は PtHost::ResolveHitMaterial（パストレーサーのスナップショットと共有）が解決したもの＝
    //   DDGI のヒットとパストレーサーのヒットは色 / 発光が同じ値になる（8bit 量子化込み）。
    //   A3 修正で 64B（metallic / roughness / MR SRV を追加）。
    //   RT 影 / RT-AO は GeometryInfo を読まない（TLAS だけ）ので影響しない。
    //   ★RT2: MASK のインスタンスに限り、RT 影 / RT-AO / DDGI もここを読む（RtAlphaTestPass）。
    struct GeometryInfo
    {
        u32 vbSrvIndex        = 0xFFFFFFFFu; // 属性用 VB（96B インターリーブ）の raw SRV。0xFFFFFFFF = 無効
        u32 ibSrvIndex        = 0xFFFFFFFFu; // u32 インデックスバッファの raw SRV
        u32 baseColorSrvIndex = 0xFFFFFFFFu; // アルベドテクスチャの SRV。0xFFFFFFFF = テクスチャ無し
        u32 flags             = 0;           // bit0 = スキンド（位置は変形後バッファ / 属性は元 VB）/ bit1 = 発光テクスチャあり / bit2 = MR あり / bit3 = アルファテスト(MASK)
        f32 tint[3]           = {1.0f, 1.0f, 1.0f}; // 色 tint（リニア。アルベドに乗る）
        u32 emissiveSrvIndex  = 0xFFFFFFFFu; // 発光テクスチャの SRV（flags bit1 が立つときだけ有効）
        f32 emissive[3]       = {0.0f, 0.0f, 0.0f}; // 放射輝度 = 色 × 強度（テクスチャ前。フォワードの packedEmissive と同じ量子化）
        // RT2: アルファテストのカットオフ（flags の kGeomFlagAlphaTest が立つときだけ有効）。
        //   CSM の ShadowMask と同じく 8bit に量子化した値（残り方がラスタの影と一致する）。
        f32 alphaCutoff       = 0.0f;
        // ★A3 修正: 48B → 64B。DDGI のヒット（GI New）が PT と同じ材質（金属度 / 粗さ / MR テクスチャ）で
        //   「方向平均した反射率」を作るために PtHost::ResolveHitMaterial の metallic / roughness を持つ。
        u32 mrSrvIndex        = 0xFFFFFFFFu; // MR テクスチャの SRV（flags bit2 が立つときだけ有効。G=粗さ / B=金属度）
        f32 metallic          = 0.0f;        // 材質の金属度（MR テクスチャが有れば乗算前）
        f32 roughness         = 0.5f;        // 材質の粗さ（MR テクスチャが有れば乗算前。下限 0.04 は読む側）
        u32 pad2              = 0;
    };
    static_assert(sizeof(GeometryInfo) == 64, "RtBindless.hlsli の GeometryInfo と一致させること");
    static constexpr u32 kGeomFlagSkinned     = 1u;
    static constexpr u32 kGeomFlagEmissiveTex = 2u;
    static constexpr u32 kGeomFlagMrTex       = 4u;
    static constexpr u32 kGeomFlagAlphaTest   = 8u;   // RT2: MASK。BLAS も非不透明で建つ

    struct Stats
    {
        u32 instances          = 0;   // TLAS に入ったインスタンス数
        u32 blasCount          = 0;   // キャッシュ中の BLAS 個数
        u32 blasBuiltThisFrame = 0;
        u32 skippedSkinned     = 0;   // スキンドで除外した DrawItem 数（compute スキニングが無い時のみ）
        u32 skippedTransparent = 0;   // 半透明で除外した DrawItem 数（CSM が担当する）
        // アルファテスト(MASK。葉・柵・金網)で除外した DrawItem 数。RT2 以降は TLAS に入れるので常に 0
        // （旧版は「全ジオメトリが OPAQUE なので矩形の影になる」ために除外していた。互換のためフィールドは残す）。
        u32 skippedAlphaTest   = 0;
        u32 alphaTestInstances = 0;   // RT2: TLAS に入ったアルファテスト(MASK)のインスタンス数（非不透明 BLAS を使うもの）
        u32 alphaTestBlasCount = 0;   // 同 BLAS の個数（キャッシュ中の非不透明 BLAS）
        u32 skinnedInstances   = 0;   // TLAS に入ったスキンドインスタンス数
        u32 skinnedRebuilds    = 0;   // このフレームで再構築したスキンド BLAS 数
        u32 skinnedStale       = 0;   // 予算切れで前フレームの BLAS を流用した数
        u64 skinnedBlasBytes   = 0;   // スキンド BLAS の実サイズ合計
        u64 skinnedTriangles   = 0;   // 同 三角形数
        // バインドレス（計画09 Step 5）
        u32 geoInfoWritten     = 0;   // GeometryInfo を書いたインスタンス数
        // うちアルベドが白ではない（テクスチャあり or tint ≠ 白）数。S0b 以前は「テクスチャあり」だけで、
        // 単色プリミティブ（テクスチャ無し）が全部 0 になっていた。
        u32 geoInfoWithAlbedo  = 0;
        u32 geoInfoWithTexture = 0;   // うちアルベドテクスチャの SRV が有効だった数
        u32 geoInfoWithTint    = 0;   // うち tint が白ではない数
        u32 geoInfoWithEmissive = 0;  // うち自己発光（放射輝度 > 0）がある数
        u32 droppedOverLimit   = 0;   // 上限超過で切った数
        // 前フレームの TLAS をそのまま使ったフレームが何連続しているか（ReuseLastFrame）。
        // 0 = このフレームは組み直した。静止シーンで 0 のままなら再利用が効いていない。
        u32 tlasReuseFrames    = 0;
        // 静的部分（インスタンス記述 / GeometryInfo）を CPU 側キャッシュから写して TLAS を組み直したフレームの連続数。
        // 0 = このフレームは静的も作り直した（スキンドがいて静的が不変なら 1,2,3... と増える）。
        u32 tlasStaticReuseFrames = 0;
        u64 blasBytes          = 0;   // BLAS 実サイズ合計（建てた直後は PrebuildInfo の値、コンパクション後は縮んだ値）
        u64 blasTriangles      = 0;   // BLAS に入っている三角形の総数
        u64 tlasBytes          = 0;
        u64 scratchBytes       = 0;
        u64 instanceDescBytes  = 0;
        // W2-CF6: 静的 BLAS のコンパクション。
        u32 compactedBlasCount   = 0;   // コンパクション済みで残っている静的 BLAS の個数
        u32 compactPendingCount  = 0;   // COMPACTED_SIZE の読み戻し待ち / コピー待ちの BLAS の個数
        u64 compactSavedBytes    = 0;   // コンパクションで減らした合計（blasBytes + これ = コンパクション無しだった場合の合計）
        u32 compactedThisFrame   = 0;   // このフレームでコピーした個数（0 以外のフレームは TLAS を組み直す）
        bool compactionActive    = false; // 今のデバイス・設定でコンパクションを仕掛けているか
    };

    // Gate 3（Device5）と Gate 6（AS バッファの確保）を見る。false = DXR を諦める。
    // ★ここで小さい AS バッファを 1 本確保して、D3D12MA が
    //   D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE を初期状態に取れることを確認する
    //   （計画09 §12 の未確認項目 7）。
    bool Initialize(GraphicsDevice& device);
    void Shutdown();

    // シーンを作り直したとき（Play/Stop / シーン切替）に呼ぶ。
    // entt は entity id を再利用するし、Mesh* も解放後に同じアドレスへ再確保され得るので、
    // 内容比較だけでは「別物なのに一致した」を防げない（00-COORDINATION N30 と同じ話）。
    void Invalidate();

    // 解放されたメッシュの BLAS を捨てる（Scene::CollectUnusedMeshes とセットで使う）。
    // ★m_blas のキーは Mesh*（+ 非不透明フラグ）なので、解放したまま残すと同じアドレスへ再確保された
    //   別メッシュが古い BLAS を掴む＝ラスタは正しいのにレイトレの影/反射だけ違う形になる。
    void RemoveBlas(const Mesh* mesh);

    bool IsInitialized() const { return m_initialized; }

    // --- 毎フレームの流し込み ---------------------------------------------
    // BeginFrame → AddInstance × N → Build の順で 1 回だけ呼ぶ。
    void BeginFrame(const DirectX::XMFLOAT3& cameraPos, u32 skippedSkinned, u32 skippedTransparent,
                    u32 skippedAlphaTest = 0);
    void AddInstance(const Mesh* mesh, const DirectX::XMMATRIX& world,
                     const DirectX::XMFLOAT3& center,
                     const GeometryInfo& geo = GeometryInfo{}, bool dynamic = false);

    // スキンド用（計画09 Step 4）。compute スキニングが書いた変形後頂点バッファを指定する。
    // key は「エンティティ × サブメッシュ」で一意な値を呼び出し側が作って渡すこと。
    //   ★Mesh* をキーにしてはいけない。ResourceManager がモデルパス単位で Mesh* を
    //     キャッシュしていて複数エンティティが共有するので、同じキャラ 10 体が
    //     全員同じポーズの BLAS を共有してしまう。
    // 変形後頂点はオブジェクトローカル空間なので、world は静的と同じものを渡す。
    // poseHash が前フレームと同じなら BLAS の再構築も省く（変形後頂点が変わっていないため）。
    void AddSkinnedInstance(u64 key, const Mesh* mesh,
                            D3D12_GPU_VIRTUAL_ADDRESS deformedVb, u32 vertexCount, u64 poseHash,
                            const DirectX::XMMATRIX& world, const DirectX::XMFLOAT3& center,
                            const GeometryInfo& geo = GeometryInfo{});

    struct BuildDesc
    {
        u32 frameIndex   = 0;
        u32 maxInstances = kMaxRtInstances;
        // 1 フレームで新規構築する BLAS の上限。シーンロード直後のスパイクを分散させる。
        u32 maxBlasBuildsPerFrame = 64;
        // 1 フレームで再構築するスキンド BLAS の三角形数の上限。
        // ★根拠: BLAS のリビルドは実測 ~100M tris/sec（SOTTR / GTC 2019）。RT の AS 構築に
        //   割ける予算を 2ms とすると 20 万三角形が上限になる。超過分はこのフレームの
        //   再構築を見送り、前フレームの BLAS をそのまま使う（＝ポーズが 1 フレーム古くなる）。
        //   Metro Exodus も 2 万インスタンス中 5〜6 千が古いまま出荷している。
        // ponytail: これを恒常的に超えるようになったら refit（PREFER_FAST_TRACE|ALLOW_UPDATE +
        //   PERFORM_UPDATE）へ移行すること。refit は ~1000M tris/sec で 10 倍速い。
        u32 maxSkinnedTrianglesPerFrame = 200000;
        // 静的部分のキャッシュ。staticHash != 0 のとき、静的を先頭・スキンドを後ろに並べて静的をキャッシュする。
        // reuseStatic = true は CanReuseStatic(staticHash) が true だったフレームだけ。このとき AddInstance は
        // スキンドしか呼ばないこと（静的はキャッシュから写す）。
        u64  staticHash   = 0;
        bool reuseStatic  = false;
    };
    // BLAS の遅延構築と TLAS 再構築を cmd へ積む。
    // 戻り値: この後 RayQuery を投げてよいか（TLAS が有効か）。
    bool Build(GraphicsDevice& device, ID3D12GraphicsCommandList* cmd, const BuildDesc& d);

    // 「シーンが 1 ビットも変わっていない」と呼び出し元が判断したフレームで、
    // BeginFrame / AddInstance / Build を丸ごと省いて前フレームの TLAS を使い回す。
    //   ★これが本命の最適化。dead_mall（静的メッシュ 13,522 体 / 20,346 インスタンス）では
    //     m_pending の作り直し・距離ソート・2 万回の BLAS ハッシュ検索・インスタンス記述の
    //     書き出し・TLAS 再構築で CPU 11ms/フレームを使っていて、静止シーンでは全部無駄だった。
    //   ★安全性: TLAS バッファ(m_tlas)は多重化されていない 1 本で、書かない限り前フレームの
    //     内容がそのまま残る＝GPU から読んでも問題ない（むしろ WAR ハザードが消える）。
    //     GeometryInfo テーブルだけはフレームリングだが、再利用中は**書かない**ので
    //     m_geoInfoAddress を前回書いたスロットのまま据え置く（下の m_writeSlot を参照）。
    // 戻り値 false = 使い回せない（前フレームの構築が中途半端 / まだ 1 度も建っていない）。
    //   その場合は従来どおり BeginFrame → AddInstance → Build を回すこと。
    bool ReuseLastFrame();

    // 直近の Build() の結果が次フレームで使い回せるか（スキンド無し・上限間引き無し・
    // BLAS の遅延構築が残っていない）。ReuseLastFrame() が内部で同じ判定をする。
    bool IsLastBuildCacheable() const { return m_cacheable; }

    // 静的キャッシュが staticHash で使えるか。BeginFrame の前に呼び、true なら Feed は静的を飛ばして Build に reuseStatic=true を渡す。
    // 使える = 同じハッシュで完全に（間引き無し・BLAS 遅延構築無しで）建てた静的キャッシュがある。
    bool CanReuseStatic(u64 staticHash) const;

    // W2-CF6: COMPACTED_SIZE が読めるようになった BLAS があるか（GPU が建て終えた＝フェンス完了）。
    // true の間は ReuseLastFrame() / CanReuseStatic() が false を返し、呼び出し元は組み直す経路へ入る
    // （Build の頭でコンパクション用のコピーを積み、新しいアドレスで TLAS を建て直すため）。
    bool HasCompactionReady() const;

    bool IsReady() const { return m_tlasValid; }
    D3D12_GPU_VIRTUAL_ADDRESS GetTlasAddress() const { return m_tlas.GetGpuAddress(); }
    // GeometryInfo テーブルの GPU アドレス（ルート SRV で渡す）。0 = このフレームは無効。
    // ★TLAS と同じくルート SRV にする。毎フレーム作り直してもディスクリプタを
    //   張り直さずに済むのが利点（RtCommon.hlsli の TLAS と同じ理由）。
    D3D12_GPU_VIRTUAL_ADDRESS GetGeometryInfoAddress() const { return m_geoInfoAddress; }
    const Stats& GetStats() const { return m_stats; }

private:
    struct BlasEntry
    {
        RtBuffer as;
        u32 geometryVersion = 0;   // Mesh::GetGeometryVersion()（VB 再作成の検出）
        D3D12_GPU_VIRTUAL_ADDRESS vbAddress = 0;   // 念のためのアドレス一致確認
        D3D12_GPU_VIRTUAL_ADDRESS ibAddress = 0;
        u32 indexCount  = 0;
        u32 triangles   = 0;
        u64 sizeInBytes = 0;
        u64 lastUsedFrame = 0;
        // W2-CF6: コンパクションの追跡（静的 BLAS だけ）。
        u64 serial = 0;                       // 建てるたびに一意（Mesh* の再利用で別物を取り違えない）
        u32 compactSlot = 0xFFFFFFFFu;        // 読み戻しバッファの添字。0xFFFFFFFF = 追跡していない
        u64 compactSaved = 0;                 // コンパクションで減らしたバイト数（0 = まだ / しなかった）
        RtBuffer asCompact;                   // 差し替えの一時置き場（差し替え後は元のバッファが入り、すぐ Release する）
        u64 poseHash    = 0;   // スキンドのみ。前フレームと同じなら再構築を省く
        bool nonOpaque  = false;   // RT2: GEOMETRY_FLAG_OPAQUE を付けずに建てた（アルファテスト材質）
    };

    // 静的 BLAS のキャッシュキー = (Mesh*, 非不透明か)。Mesh* は 8 バイト整列なので最下位ビットを使う。
    static uintptr_t BlasKey(const Mesh* mesh, bool nonOpaque)
    {
        return reinterpret_cast<uintptr_t>(mesh) | (nonOpaque ? 1u : 0u);
    }

    // 既にあれば返す。無ければ cmd にビルドを積んで作る。作れなければ nullptr。
    const BlasEntry* EnsureBlas(GraphicsDevice& device, ID3D12GraphicsCommandList4* cmd,
                                const Mesh* mesh, bool nonOpaque, u32& budget);

    // スキンド用。毎フレーム同じ AS バッファへ再構築する（変形後頂点が毎フレーム変わるため）。
    // triangleBudget を使い切ったら再構築を見送り、既存の BLAS をそのまま返す。
    const BlasEntry* EnsureSkinnedBlas(GraphicsDevice& device, ID3D12GraphicsCommandList4* cmd,
                                       u64 key, const Mesh* mesh,
                                       D3D12_GPU_VIRTUAL_ADDRESS deformedVb, u32 vertexCount,
                                       u64 poseHash, bool nonOpaque, u32& triangleBudget);

    // ---- W2-CF6: コンパクション ----
    // COMPACTED_SIZE の読み戻し。GPU 側の書き込み先（UAV）と CPU 側の読み戻し先を 1 本ずつ持ち、
    // 添字（スロット）は BLAS 1 本ごとに 1 つ。建てたフレームの終わりに 1 回だけ全体をコピーする。
    struct CompactJob { uintptr_t key = 0; u64 serial = 0; u32 slot = 0; };
    struct CompactBatch
    {
        std::shared_ptr<std::atomic<bool>> done;   // そのフレームのフェンス完了で true（DeferredRelease のコールバック）
        std::vector<CompactJob>            jobs;
        size_t                             next = 0;   // jobs[next..] が未処理（1 フレームのコピー数に上限があるため）
    };
    static constexpr u32 kCompactSlots         = 1024;   // 同時に追跡できる BLAS の数（超えたらコンパクションを見送る）
    static constexpr u32 kCompactMaxPerFrame   = 128;    // 1 フレームでコピーする BLAS の上限
    bool EnsureCompactionBuffers(GraphicsDevice& device);
    bool CompactionAvailable() const;
    void ProcessCompaction(GraphicsDevice& device, ID3D12GraphicsCommandList4* cmd);
    void FlushCompactionReadback(ID3D12GraphicsCommandList4* cmd);
    RtBuffer                 m_compactSizeGpu;     // UAV。ビルドの postbuild info の書き込み先
    RtBuffer                 m_compactSizeRb;      // READBACK。フェンス完了後に CPU が読む
    std::vector<u32>         m_compactFreeSlots;
    std::deque<CompactBatch> m_compactBatches;     // 送出済み（フェンス待ち）。古い順
    CompactBatch             m_compactOpen;        // 今フレームで積み中（Build の終わりに Flush で送出）
    bool                     m_compactBuffersFailed = false;
    u64                      m_blasSerial = 0;

    std::unordered_map<uintptr_t, BlasEntry>   m_blas;   // キーは BlasKey(mesh, nonOpaque)
    std::unordered_map<u64, BlasEntry>         m_skinnedBlas;   // キーは呼び出し側が作る u64
    RtBuffer m_blasScratch;                                 // BLAS ビルド用（連続ビルドは UAV バリアで直列化）
    RtBuffer m_tlas;
    RtBuffer m_tlasScratch;
    RtBuffer m_instanceDescs[FrameResources::kFrameCount];   // UPLOAD リング（CPU が毎フレーム書く）
    RtBuffer m_geoInfos[FrameResources::kFrameCount];        // 同上（GeometryInfo テーブル）
    D3D12_GPU_VIRTUAL_ADDRESS m_geoInfoAddress = 0;

    struct PendingInstance
    {
        const Mesh*         mesh;
        bool                nonOpaque = false;   // RT2: geo.flags の kGeomFlagAlphaTest から決める（BLAS の選択に使う）
        DirectX::XMFLOAT4X4 world;    // ノード変換合成済みのメッシュワールド
        float               distSq;   // カメラからの距離²（上限超過時の足切り用）
        // --- スキンドのみ（skinnedKey != 0 で判別）---
        bool                      dynamic = false;   // 静的キャッシュに入れず毎フレーム追記する（動いた物。スキンドは skinnedKey != 0 で動的）
        u64                       skinnedKey = 0;
        D3D12_GPU_VIRTUAL_ADDRESS deformedVb = 0;
        u32                       vertexCount = 0;
        u64                       poseHash = 0;
        // ★ここに持たせるのが必須。m_pending は Build 中に 2 回並べ替えられ、
        //   予算切れで要素も落ちるので、呼び出し順から添字を復元できない。
        GeometryInfo              geo{};
    };
    // 静的部分のキャッシュ（CPU 側コピー。アップロードヒープは write-combined なので読み戻さない）。
    // 添字 = InstanceID = GeometryInfo の添字（静的が先頭から同じ順、スキンドはその後ろ）。
    struct StaticStat { u32 alphaTest = 0, geoWritten = 0, albedo = 0, texture = 0, tint = 0, emissive = 0; };
    std::vector<D3D12_RAYTRACING_INSTANCE_DESC> m_staticDescs;
    std::vector<GeometryInfo>                   m_staticGeos;
    StaticStat m_staticStat;
    u64  m_staticHash   = 0;
    bool m_staticValid  = false;
    u32  m_staticStreak = 0;
    std::vector<PendingInstance> m_pending;
    DirectX::XMFLOAT3 m_cameraPos{0, 0, 0};

    bool  m_tlasValid      = false;
    bool  m_initialized    = false;
    bool  m_cmdList4Failed = false;   // Gate 4 に落ちた（以後 no-op）
    // 直近の Build() が「完全な」TLAS を作れたか。ReuseLastFrame() の前提条件。
    bool  m_cacheable      = false;
    u32   m_blasDeferred   = 0;       // 予算切れで今フレーム建てられなかった BLAS の数
    // インスタンス記述 / GeometryInfo のリング添字。★フレーム番号ではなく
    // 「実際に書いた回数」で回す。TLAS 再利用で書かないフレームが挟まると、
    // フレーム番号で回した場合に「再利用中の全フレームが読んでいるスロット」を
    // 上書きしてしまう（フェンス待ちは kFrameCount 前のフレームしか保証しない）。
    // 書いた回数で回せば、直前 kFrameCount-1 フレームが参照するスロットとは必ず別になる。
    u32   m_writeSlot      = 0;
    u64   m_frameCounter   = 0;
    Stats m_stats;
};

} // namespace dx12e
