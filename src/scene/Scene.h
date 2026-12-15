#pragma once

#include <vector>
#include <memory>
#include <string>
#include <functional>
#include <unordered_map>
#include <entt/entt.hpp>
#include <DirectXMath.h>
#include "core/Types.h"
#include "ecs/components/AnimatorController.h"
#include "ecs/components/DecalComponent.h"
#include "ecs/components/FoliageLayer.h"
#include "ecs/components/MeshRenderer.h"
#include "ecs/components/NameTag.h"
#include "ecs/components/RigidBody.h"
#include "ecs/components/SculptMesh.h"
#include "ecs/components/Terrain.h"
#include "ecs/components/Transform.h"
#include "scene/Entity.h"
#include "renderer/PostProcessSettings.h"
#include "renderer/SSAOSettings.h"
#include "renderer/ContactShadowSettings.h"
#include "renderer/NormalFilterSettings.h"
#include "renderer/ShadingSettings.h"
#include "renderer/ShadowPcssSettings.h"
#include "renderer/RtSettings.h"
#include "renderer/DdgiSettings.h"   // DdgiSettings / GiSettings（R3: DdgiVolume.h から分離。DdgiVolume.h 本体は GPU クラス）
#include "renderer/vg/VgSettings.h"   // 仮想ジオメトリ（既定 OFF）
#include "renderer/foliage/SceneWindSettings.h"   // 植生 F1 の風（シーン設定。FoliageLayer が無ければ誰も読まない）
#include "renderer/atmosphere/AtmosphereSettings.h"   // 物理ベース大気 A1（既定 OFF＝従来の空）
#include "renderer/SsrSettings.h"
#include "renderer/SsgiSettings.h"
#include "renderer/TaaSettings.h"
#include "renderer/VolumetricFogSettings.h"
// SpawnSculpt の既定引数で SculptPrimitive の列挙子を使うため（前方宣言では足りない）。
#include "terrain/SculptTypes.h"
// 自作ナビメッシュ（シーン単位で 1 枚。設定はシーン JSON、実体は .nav サイドカー）。
#include "nav/NavTypes.h"

struct ID3D12GraphicsCommandList;

namespace dx12e
{

class Mesh;
class ResourceManager;
class GraphicsDevice;
class DescriptorHeap;

// envMapPath がこの値なら .dds を読まず、エンジンが手続きでグラデーションの空を作る。
// 新規プロジェクト / 新規シーンの既定＝アセットを 1 つも用意しなくても背景と IBL が効く。
inline constexpr const char* kProceduralSkyPath = "__procedural_sky__";

// シーン単位のスカイボックス / IBL 設定（per-entity component ではなく scene-level）。
struct SkyboxSettings
{
    // assets 相対 .dds / kProceduralSkyPath（手続きの空）/ 空文字（IBL・skybox 無効）
    std::string envMapPath = kProceduralSkyPath;
    float       iblIntensity   = 1.0f;
    float       skyboxIntensity = 1.0f;
    bool        drawSkybox     = true; // false=IBL のみ（背景は塗らない）
};

// シーケンサー(.dxseq)の自動再生設定（シーン単位）。Play 開始時に、ここに並べたシーケンスを順に再生する。
// 実体は assets/sequences/<sequence>.dxseq。既定の時計は実時間（タイムスケール非適用。設計書 §3.5）。
struct SequenceAutoPlay
{
    std::string sequence;         // assets/sequences/ の名前（または assets 相対の .dxseq パス）
    bool        loop = false;
    float       rate = 1.0f;
    float       startDelay = 0.0f;   // Play 開始からの待ち（秒）
    bool        clockGame = false;   // true = ゲーム時間（タイムスケール適用）。既定は実時間
};

// .animfsm のクリップイベント（足音等）が発火したときの通知。
// Scene::Update が積み、Application が EventBus へ流してから Clear する
// （Scene は EventBus を知らないので、UI アニメと同じく「積んで渡す」形にしている）。
struct SceneAnimEvent
{
    entt::entity entity = entt::null;
    std::string  name;          // EventBus のイベント名（eventChannel が付いた後の最終名）
    std::string  stringParam;
    f32          floatParam = 0.0f;
    std::string  clip;
    i32          layer = 0;
    f32          time = 0.0f;
};

class Scene
{
public:
    void Initialize(ResourceManager* resourceManager,
                    GraphicsDevice* device,
                    DescriptorHeap* srvHeap,
                    ID3D12GraphicsCommandList* cmdList);

    // 大量配置（シーン読み込み）の間は Spawn の「1 体ごとのログ」を出さず、End で「N 体配置」の 1 行にまとめる。
    // 1 体ごとの Logger::Info はファイルへ即フラッシュされ、数万体で読み込み時間の 1 割を占めていた。入れ子可。
    void BeginBulkSpawn() { ++m_bulkSpawnDepth; }
    void EndBulkSpawn();

    Entity Spawn(const std::string& name,
                 const std::string& modelPath,
                 DirectX::XMFLOAT3 position,
                 DirectX::XMFLOAT3 rotation = {0, 0, 0},
                 DirectX::XMFLOAT3 scale = {1, 1, 1});

    // subdivisions: 一辺あたりの分割数。既定 1 = 4 頂点の板。
    // ★頂点を動かすカスタムシェーダー（水/海/旗/布）を貼るなら必ず上げること。
    //   4 頂点の板では波も変位も一切出ない。64〜128 が目安。
    Entity SpawnPlane(const std::string& name,
                      DirectX::XMFLOAT3 position,
                      f32 size = 50.0f,
                      bool gridShader = false,
                      u32 subdivisions = 1);

    Entity SpawnBox(const std::string& name,
                    DirectX::XMFLOAT3 position,
                    DirectX::XMFLOAT3 rotation = {0, 0, 0},
                    DirectX::XMFLOAT3 scale = {1, 1, 1});

    // 球の分割数（BUG-45）。既定は従来の 16x16 のまま＝シーンの読み込み・スクリプト・既存の呼び出しは
    // 1 頂点も変わらない（既存のゴールデンはビット一致）。エディタ／MCP が「新しく作る」球だけが
    // kSphereSlicesNew / kSphereStacksNew を渡す（シルエットの角を 5.6 度刻みにする）。
    static constexpr u32 kSphereSlicesLegacy = 16;
    static constexpr u32 kSphereStacksLegacy = 16;
    static constexpr u32 kSphereSlicesNew    = 64;
    static constexpr u32 kSphereStacksNew    = 32;

    Entity SpawnSphere(const std::string& name,
                       DirectX::XMFLOAT3 position,
                       f32 radius = 0.5f,
                       u32 slices = kSphereSlicesLegacy,
                       u32 stacks = kSphereStacksLegacy);

    // --- ハイトフィールド地形 ---
    // params の resolution / worldSize / heightmapPath 等を元に HeightField を用意し、
    // CPU 生成メッシュを載せた「普通のエンティティ」を作る（+ 静的コライダー用の RigidBody）。
    // heightmapPath が空でなければ vfs 経由で .hf を読む（読めなければ平坦のまま警告）。
    // cmd = 記録中のコマンドリスト（null なら Initialize 時のものを使う。シーンロード中は
    // そのままで良いが、フレーム途中で呼ぶときは必ずその時点の cmdList を渡すこと）。
    Entity SpawnTerrain(const std::string& name,
                        DirectX::XMFLOAT3 position,
                        const Terrain& params,
                        ID3D12GraphicsCommandList* cmd = nullptr);

    // 高さ配列の変更をメッシュへ反映する（Terrain::_dirtyX0.. の矩形だけ差し替える）。
    // 頂点数が合わない（解像度が変わった）ときは丸ごと作り直す。
    // 呼んだあと Terrain::_meshDirty は落ちる（_colliderDirty は物理側が消費する）。
    void RebuildTerrainMesh(entt::entity e, ID3D12GraphicsCommandList* cmd = nullptr);

    // --- 頂点スカルプトメッシュ（洞窟・アーチ・岩などの異形）---
    // params.meshPath が空でなければ vfs 経由で .smsh を読む。空（または読めない）なら
    // fallbackPrimitive / fallbackSubdivisions / fallbackSize から素体を作る。
    // 地形と同じく「CPU 生成メッシュを載せた普通のエンティティ」+ 静的コライダー用 RigidBody。
    Entity SpawnSculpt(const std::string& name,
                       DirectX::XMFLOAT3 position,
                       const SculptMesh& params,
                       SculptPrimitive fallbackPrimitive = SculptPrimitive::Sphere,
                       u32 fallbackSubdivisions = 16,
                       f32 fallbackSize = 2.0f,
                       ID3D12GraphicsCommandList* cmd = nullptr);

    // 頂点の変更を GPU のメッシュへ反映する（トポロジは変わらないので頂点だけ送り直す）。
    // 頂点数が合わない（素体を作り直した）ときは丸ごと再初期化する。
    // 呼んだあと SculptMesh::_meshDirty は落ちる（_colliderDirty は物理側が消費する）。
    void RebuildSculptMesh(entt::entity e, ID3D12GraphicsCommandList* cmd = nullptr);

    void Remove(Entity entity);
    // Remove が destroy する「直前」に呼ばれるフック（ScriptEngine が OnDestroy(self) を呼ぶ安全な入口）。
    // registry の on_destroy シグナルの中でユーザーの Lua を走らせると、破棄の途中で scene:remove / spawn が
    // 再入して storage が壊れるので、ユーザーのコードはここ（まだ何も消していない時点）で走らせる。
    // フックの中でエンティティが消えた（自分を scene:remove した等）場合、Remove は二重に destroy しない。
    // registry を直接 destroy する経路・Clear はこのフックを通らない。
    void SetOnBeforeRemove(std::function<void(entt::entity)> fn) { m_onBeforeRemove = std::move(fn); }
    void Clear();
    // Clear のたびに増える世代。段階ロード（SceneSerializer::LoadIncremental）が「読み込み中に別の読み込み・新規・Clear が
    // 割り込んだ」ことを検出して中断するために使う。
    u64 Generation() const { return m_generation; }
    void Update(f32 dt);

    template<typename Fn>
    void ForEachEntity(Fn&& fn) const
    {
        auto view = m_registry.view<const NameTag, const Transform>();
        for (auto [entity, name, transform] : view.each())
        {
            (void)name;
            (void)transform;
            fn(m_registry, entity);
        }
    }

    Entity FindEntity(const std::string& name);
    size_t GetEntityCount() const;

    // 指定タグを持つ全エンティティのハンドルを返す（filter汎用化・RTS群管理・対象クエリ）。
    std::vector<entt::entity> QueryByTag(const std::string& tag) const;

    // XZ矩形 [minX,maxX]×[minZ,maxZ] 内のエンティティを返す。tag 非空ならそのタグ持ちに絞る。
    // RTS の矩形選択・範囲判定をゲーム側からエンジン無改造で使うための汎用クエリ。
    std::vector<entt::entity> QueryInBox(float minX, float minZ, float maxX, float maxZ,
                                         const std::string& tag = "") const;

    GraphicsDevice* GetDevice() const { return m_device; }
    entt::registry&       GetRegistry()       { return m_registry; }
    const entt::registry& GetRegistry() const { return m_registry; }

    PostProcessSettings&       GetPostSettings()       { return m_postSettings; }
    const PostProcessSettings& GetPostSettings() const { return m_postSettings; }

    SkyboxSettings&       GetSkyboxSettings()       { return m_skybox; }
    const SkyboxSettings& GetSkyboxSettings() const { return m_skybox; }

    SSAOSettings&       GetSSAOSettings()       { return m_ssao; }
    const SSAOSettings& GetSSAOSettings() const { return m_ssao; }

    ContactShadowSettings&       GetContactShadowSettings()       { return m_contactShadow; }
    const ContactShadowSettings& GetContactShadowSettings() const { return m_contactShadow; }

    // 法線マップフィルタリング（分散→ラフネス / 平均法線の復元）。既定 ON。
    NormalFilterSettings&       GetNormalFilterSettings()       { return m_normalFilter; }
    const NormalFilterSettings& GetNormalFilterSettings() const { return m_normalFilter; }
    ShadingSettings&            GetShadingSettings()            { return m_shading; }
    const ShadingSettings&      GetShadingSettings() const      { return m_shading; }

    // PCSS（ソフトシャドウ）。既定 OFF ＝ 従来の 3x3 PCF とビット一致。
    ShadowPcssSettings&       GetShadowPcssSettings()       { return m_shadowPcss; }
    const ShadowPcssSettings& GetShadowPcssSettings() const { return m_shadowPcss; }

    // スクリーン空間反射 / スクリーン空間GI（どちらも既定 OFF。深度プリパスの G-Buffer を使う）
    SsrSettings&        GetSsrSettings()        { return m_ssr; }
    const SsrSettings&  GetSsrSettings() const  { return m_ssr; }
    SsgiSettings&       GetSsgiSettings()       { return m_ssgi; }
    const SsgiSettings& GetSsgiSettings() const { return m_ssgi; }

    // DXR レイトレーシング（RT サン影 → t11 / RT-AO → t8）。既定 OFF。
    // DXR 非対応 GPU では Application が黙って無視する（ルートシグネチャは 1 DWORD も増えない）。
    RtSettings&         GetRtSettings()        { return m_rt; }
    const RtSettings&   GetRtSettings() const  { return m_rt; }

    // DDGI（world-space の拡散間接光）。既定 OFF。
    // ★SSGI とは役割分担。SSGI は画面内しか拾えないので、屋内では外した瞬間に
    //   間接光がゼロになる（このエンジンは屋内で envMap が空）。そこを DDGI が埋める。
    DdgiSettings&       GetDdgiSettings()       { return m_ddgi; }
    const DdgiSettings& GetDdgiSettings() const { return m_ddgi; }

    // GI モード（シーン単位）。Legacy = 従来どおり（キーが無い既存シーン。絵は 1 ビットも変わらない）/
    // New = 空の遮蔽つき GI（DDGI の分類・再配置・空の可視率・フォワードの環境光置換）。
    // JSON: root["gi"]["mode"] = "legacy" | "new"。MCP: set_gi_mode / get_gi_mode。
    GiSettings&         GetGiSettings()         { return m_gi; }
    const GiSettings&   GetGiSettings() const   { return m_gi; }

    // 仮想ジオメトリ（Nanite 風）。既定 OFF。P2 時点は GPU カリングの統計だけで描かない
    // （.vgeo のプロキシは従来経路で描かれる）。
    vg::VirtualGeometrySettings&       GetVirtualGeometrySettings()       { return m_vg; }
    const vg::VirtualGeometrySettings& GetVirtualGeometrySettings() const { return m_vg; }

    // シーンの風（植生 F1）。FoliageLayer の頂点アニメだけに効く。シーン JSON の "wind" に保存（既定と同じなら書かない）。
    foliage::SceneWind&       GetWind()       { return m_wind; }
    const foliage::SceneWind& GetWind() const { return m_wind; }

    // 物理ベース大気 A1（Hillaire 2020）。既定 OFF＝従来の空・従来の時刻曲線・従来の IBL でビット一致。シーン JSON の "atmosphere" に保存（既定と同じなら書かない）。
    AtmosphereSettings&       GetAtmosphereSettings()       { return m_atmosphere; }
    const AtmosphereSettings& GetAtmosphereSettings() const { return m_atmosphere; }

    TaaSettings&       GetTaaSettings()       { return m_taa; }
    const TaaSettings& GetTaaSettings() const { return m_taa; }

    // froxel ボリュメトリックフォグ（既定 OFF。有効時のみ 3D テクスチャ 28MB を確保する）
    VolumetricFogSettings&       GetVolumetricFogSettings()       { return m_volFog; }
    const VolumetricFogSettings& GetVolumetricFogSettings() const { return m_volFog; }

    // デカールアトラス（assets 相対）。DecalComponent の atlasUV はこの 1 枚の中の矩形を指す。
    // 空なら 1x1 の透明ダミーが貼られる＝デカールは描かれない。
    const std::string& GetDecalAtlasPath() const { return m_decalAtlasPath; }
    void SetDecalAtlasPath(const std::string& p) { m_decalAtlasPath = p; }

    // シーンファイルの分割保存（docs/SCENE_FORMAT_DESIGN.md §4.3）。セルの大きさ [m]。0 = 分割しない（1 ファイル）。
    // シーン JSON のルート "partition":{"cellSize":N} に保存される。
    float GetPartitionCellSize() const { return m_partitionCellSize; }
    void  SetPartitionCellSize(float s) { m_partitionCellSize = (s > 0.0f && s < 1.0e6f) ? s : 0.0f; }
    float& PartitionCellSizeRef() { return m_partitionCellSize; }   // MCP の Undo 追跡用（McpUndo().TrackSceneValue）

    // リアルタイム影(CSM)をこのシーンで描くか。false なら影パスを丸ごとスキップ
    // （トップダウン等で影が要らないシーンの FPS 向上用。シェーダは無影センチネルで全面ライト）。
    bool GetShadowsEnabled() const { return m_shadowsEnabled; }
    void SetShadowsEnabled(bool v) { m_shadowsEnabled = v; }

    // ===== ナビメッシュ（追いかける AI の経路探索）=====
    // 設定はシーン JSON の "navmesh" に、焼いた実体は assets/navmesh/<シーン名>.nav に置く。
    // シーンをロードすると .nav があれば自動で読む（無くてもエラーにはしない）。
    nav::NavBuildConfig&       GetNavConfig()       { return m_navConfig; }
    const nav::NavBuildConfig& GetNavConfig() const { return m_navConfig; }
    nav::NavMesh&              GetNavMesh()         { return m_navMesh; }
    const nav::NavMesh&        GetNavMesh()   const { return m_navMesh; }
    bool HasNavMesh() const { return !m_navMesh.Empty(); }
    // ===== シーケンサーの自動再生（シーン JSON の "sequencePlayers"。既定は空 = 何もしない）=====
    std::vector<SequenceAutoPlay>&       GetSequenceAutoPlay()       { return m_sequenceAutoPlay; }
    const std::vector<SequenceAutoPlay>& GetSequenceAutoPlay() const { return m_sequenceAutoPlay; }

    // シーンビューにナビメッシュのワイヤを重ねるか（デバッグ表示。シーンには保存しない）
    bool GetNavDebugDraw() const { return m_navDebugDraw; }
    void SetNavDebugDraw(bool v) { m_navDebugDraw = v; }

    // 今フレームの Update で発火したアニメイベント。Application が EventBus へ流したら
    // clear すること（Scene 自身は毎フレーム先頭で clear しない＝取りこぼしを見えるようにする）。
    std::vector<SceneAnimEvent>&       GetPendingAnimEvents()       { return m_pendingAnimEvents; }
    const std::vector<SceneAnimEvent>& GetPendingAnimEvents() const { return m_pendingAnimEvents; }

    // どの MeshRenderer からも参照されなくなった m_ownedMeshes を回収する。
    // ★以前は Scene::Clear（シーン開き直し / Play→Stop / 新規シーン）でしか解放されず、
    //   Del → Ctrl+Z を繰り返すと 1 往復ごとに Mesh が 1 個積まれた
    //   （箱なら数 KB だが 512² の地形は VB + 各キャッシュで 50MB 級）。
    // 呼ぶ場所は**フレーム末尾（コマンド送出後）**に限ること:
    //   - 描画リストは毎フレーム作り直すので、今フレームぶんを使い終えた後なら安全
    //   - GPU リソース自体は ~Mesh → GpuResource → DeferredRelease でフェンスまで守られる
    // 共有メッシュ（m_glowMeshCache）は誰も参照していなくても根として残す。
    // outFreed には解放したポインタが入る。**呼び出し側は必ず RaytracingScene の BLAS
    // キャッシュからも外すこと**（キーが Mesh* なので、同じアドレスに再確保された別メッシュが
    // 古い BLAS を掴んで、レイトレだけ違う形で映る）。
    void CollectUnusedMeshes(std::vector<const Mesh*>& outFreed);

    // W1-C13: 読み込み / 複製 / Undo で SphereSubdiv（applied=false）が付いた球のメッシュを、保存された分割数で作り直す。
    // フレームの頭（描画リストを作る前）に呼ぶ。古いメッシュは参照を外すだけ＝CollectUnusedMeshes が
    // 回収し、そのとき呼び出し側が BLAS キャッシュからも外す（既存の経路）。
    void ApplyPendingSphereSubdiv();

    // 上の回収が効いているかを外から見るための数（UI テスト / 診断用）。
    size_t GetOwnedMeshCount() const { return m_ownedMeshes.size(); }

private:
    Entity CreateEntityWithTransform(const std::string& name,
                                     DirectX::XMFLOAT3 position,
                                     DirectX::XMFLOAT3 rotation,
                                     DirectX::XMFLOAT3 scale);

    // AnimatorController を持つエンティティの .animfsm を進める（Update の先頭で呼ぶ）。
    // 未ロードならここで vfs からアセットを読み、クリップ名の解決とイベントの流し込みを行う。
    void UpdateAnimGraphs(f32 dt);

    // 発光弾(Pfx)など「同一形状を大量に出すプリミティブ」をサイズ別に共有して
    // インスタンシング可能にするキャッシュ。値は m_ownedMeshes が所有する Mesh*。
    Mesh* GetSharedGlowMesh(bool sphere, f32 radius);


    entt::registry m_registry;
    std::vector<std::unique_ptr<Mesh>> m_ownedMeshes;
    std::function<void(entt::entity)> m_onBeforeRemove;   // Remove の destroy 直前（SetOnBeforeRemove）
    std::unordered_map<uint64_t, Mesh*> m_glowMeshCache;
    PostProcessSettings m_postSettings;
    SkyboxSettings      m_skybox;
    SSAOSettings        m_ssao;
    ContactShadowSettings m_contactShadow;
    NormalFilterSettings  m_normalFilter;
    ShadingSettings       m_shading;   // 材質シェーディングのシーン設定（マルチスキャッタ補償）
    ShadowPcssSettings    m_shadowPcss;
    SsrSettings         m_ssr;
    SsgiSettings        m_ssgi;
    RtSettings          m_rt;
    DdgiSettings        m_ddgi;
    GiSettings          m_gi;
    vg::VirtualGeometrySettings m_vg;
    foliage::SceneWind          m_wind;
    AtmosphereSettings          m_atmosphere;
    TaaSettings         m_taa;
    VolumetricFogSettings m_volFog;
    std::string         m_decalAtlasPath;         // assets 相対。空 = デカール無効
    float               m_partitionCellSize = 0.0f;   // 分割保存のセルの大きさ [m]。0 = 分割しない
    bool                m_shadowsEnabled = true;  // 既定 ON（エディタ/従来シーン互換）
    nav::NavBuildConfig m_navConfig;               // シーン JSON に保存する生成パラメータ
    nav::NavMesh        m_navMesh;                 // 焼いた実体（.nav から読む / エディタで焼く）
    bool                m_navDebugDraw = false;    // ワイヤ表示（保存しない）
    std::vector<SequenceAutoPlay> m_sequenceAutoPlay;   // Play 開始時に再生するシーケンス（シーン JSON に保存）
    std::vector<SceneAnimEvent> m_pendingAnimEvents;

    ResourceManager*  m_resourceManager = nullptr;
    GraphicsDevice*   m_device          = nullptr;
    DescriptorHeap*   m_srvHeap         = nullptr;
    ID3D12GraphicsCommandList* m_cmdList = nullptr;
    int    m_bulkSpawnDepth = 0;   // >0 の間は Spawn が個別ログを出さず数だけ数える
    size_t m_bulkSpawnCount = 0;
    u64    m_generation = 0;       // Clear のたびに +1
};

} // namespace dx12e
