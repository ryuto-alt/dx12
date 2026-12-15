// ===========================================================================
// Application: フレーム描画（Render とその下請け）
// ---------------------------------------------------------------------------
// Application.cpp から機械分割した実装 TU。分割の全体像は ApplicationInternal.h。
// ===========================================================================
#include "core/AssetRelPath.h"
#include "core/sub/PlayState.h"
#include "core/sub/LightingState.h"
#include "renderer/DdgiVolume.h"
#include "renderer/PhysicalCameraApply.h"   // W3-B6: 物理カメラの反映
#include "terrain/SculptMesh.h"
#include "ecs/components/CameraComponent.h"
#include "ecs/components/CameraRenderTarget.h"
#include "ecs/components/DecalComponent.h"
#include "ecs/components/EditorMarkers.h"
#include "ecs/components/EntityGuid.h"
#include "ecs/components/FoliageLayer.h"
#include "ecs/components/Gimmick.h"
#include "ecs/components/GridPlane.h"
#include "ecs/components/InstanceGroupComp.h"
#include "ecs/components/Lights.h"
#include "ecs/components/AreaLight.h"       // W3-C4
#include "renderer/AreaLightPacking.h"      // W3-C4（面光源 → LightGPU の唯一の口）
#include "ecs/components/LuaScript.h"
#include "ecs/components/MeshRenderer.h"
#include "ecs/components/NameTag.h"
#include "ecs/components/NodeAnimationComp.h"
#include "ecs/components/ParticleEmitter.h"
#include "ecs/components/PrefabLink.h"
#include "ecs/components/SculptMesh.h"
#include "ecs/components/SkeletalAnimation.h"
#include "ecs/components/Sprite2D.h"
#include "ecs/components/Terrain.h"
#include "ecs/components/Transform.h"
#include "ecs/components/Trigger.h"
#include "ecs/components/UIButton.h"
#include "ecs/components/UICanvas.h"
#include "ecs/components/UIImage.h"
#include "ecs/components/UIRect.h"
#include "ecs/components/UIScrollView.h"
#include "ecs/components/UISlider.h"
#include "ecs/components/UIText.h"
#include "ecs/components/UIToggle.h"
#include "ecs/components/WaterBody.h"
#include "editor/HierarchyActions.h"   // フォルダにまとめる（Ctrl+G）
#include "core/DebugOut.h"           // §4.5: OutputDebugStringA はデバッガが付いているときだけ
#include "core/SceneSwitchProfile.h"   // 段 0: シーン切替の計測（Present の間隔 / IBL）
#include "core/SplitScreen.h"
#include "renderer/ShadingV2Math.h"
#include "renderer/EpicCsm.h"
#include "renderer/CsmStaticCache.h"   // W2-C5
#include "renderer/EditorFillPost.h"
#include "graphics/RenderBackendExt.h"
#include "core/AppAccess.h"
#include "renderer/VelocityPolicy.h"
#include "core/GameUiFont.h"
#include "core/SafeRemove.h"   // 再帰削除の最後の砦（ルート・ホームなどは消さない）
#include "editor/UiWidgets.h"
#include "editor/SelectionOutline.h"   // エディタ専用: 選択 / ホバーの輪郭・ワイヤ表示モード（最終画の撮影より後）
#include "editor/ViewportLogic.h"       // ビューモード → RenderDebugMode
#include "ecs/components/SphereSubdiv.h"   // W1-C13
#include "ecs/EditorFlags.h"            // [H] エディタ専用の非表示（BuildDrawList）
#include "ecs/InstanceGroup.h"         // インスタンス群の展開（BuildDrawList）
#include "editor/InstanceGroupCommand.h"   // インスタンス群: 変換 / 展開の Undo（エディタの「まとめる」「展開」）
#include "editor/Toast.h"
#include "editor/LightMath.h"   // 新規シーンの太陽の既定（W05-22）
#include "editor/LauncherScreen.h"   // プロジェクトランチャー
#include "core/ApplicationInternal.h"
#include "core/sub/LoadingState.h"
#include "core/sub/ProjectState.h"
#include "core/sub/GpuInstState.h"
#include "core/sub/VgState.h"
#include "core/sub/McpJobState.h"
#include "core/sub/McpIoState.h"
#include "core/mcp/McpScenePath.h"
#include "core/mcp/McpDlssWarn.h"
#include "core/FrameStepLogic.h"   // AutoExposureDt（FU-L-2）
#include "renderer/FrameConstants.h"
#include "renderer/FallbackLightSelect.h"
#include "editor/panels/HardwarePanel.h"
#include "core/VirtualGuard.h"   // 仮想入力モード中は ShellExecute / ダイアログを実行しない
#include "core/AtmosphereHost.h"   // 大気の空キューブ（DDGI のミスが引く放射輝度）
#include "core/PathTracerHost.h"   // DXR パストレーサー(リファレンスレンダー)。PtHost が無ければ何もしない
#include "core/SequencerHost.h"   // シーケンサー S1b: ポスト / DoF の描画時上書き
#include "scene/GiMigration.h"   // S5: 新規シーンの既定を GI モード「新」にする
#include "scene/SunDiskQuery.h"  // W2-C9: 太陽の円盤（SunDisk）

#include <cstring>
#include <unordered_set>
#include "core/Profiler.h"
#include "editor/PostPresets.h"
#include "editor/PostPresetSwatch.h"
#include "renderer/TransitionPresets.h"
#include "renderer/ViewDesc.h"
#include "renderer/RenderStageHooks.h"   // W05-25: ステージフック（FeatureRegistry）
#include "core/QualityPresetApply.h"
#include "renderer/ViewPasses.h"
#include "renderer/instancegpu/InstanceGpuMath.h"   // kLodScaleDefault
#include "editor/AssetDrop.h"
#include "editor/panels/NodeGraphSandboxPanel.h"   // ノードグラフ サンドボックス窓（マテリアルグラフ G0）
#include "editor/panels/MaterialGraphPanel.h"       // マテリアルグラフ G2c: プレビュー / サムネイルの GPU 描画（RenderGpu）
#include "graphics/GpuTimer.h"
#include "graphics/GpuMarker.h"
#include "renderer/StageReadOnlyDsv.h"
#include "project/LauncherLogic.h"   // launcher::SwitchAbortReason（Project 窓の切り替えを実行の直前に見直す）


namespace
{
// 新規シーン（new_scene / Ctrl+N）の太陽の既定: 方位 220°・高度 38°（影が斜めに落ちる）、色温度 5500K。
// tests/new_scene_defaults_test.cpp が同じ式を検証する（値を変えるときは両方）。
struct NewSceneSun
{
    DirectX::XMFLOAT3 direction{};   // 光が進む向き（正規化済み）
    DirectX::XMFLOAT3 rotation{};    // Transform の回転（度）。direction と同じ向き
    DirectX::XMFLOAT3 color{};
};

NewSceneSun MakeNewSceneSun()
{
    namespace lm = dx12e::lightmath;
    NewSceneSun d;
    const lm::SunAngles a{220.0f, 38.0f};
    d.direction = lm::SunAnglesToDirection(a);
    d.color     = lm::KelvinToRGB(5500.0f);
    d.rotation  = {a.elevationDeg, lm::WrapDeg180(a.azimuthDeg + 180.0f), 0.0f};
    return d;
}
}  // namespace


namespace dx12e
{
using namespace appdetail;

namespace
{
// ボーン行列列のハッシュ（FNV-1a 64、8 バイトずつ）。
// 「前フレームとポーズが同じか」だけを見るので暗号強度は不要。
// 256 ボーン = 16KB のスキャンで、SkinningBuffer::Update の memcpy と同程度のコスト。
u64 HashBonesFnv1a(const std::vector<DirectX::XMFLOAT4X4>& mats)
{
    u64 h = 1469598103934665603ull;
    const auto* p = reinterpret_cast<const u8*>(mats.data());
    const size_t len = mats.size() * sizeof(DirectX::XMFLOAT4X4);
    size_t i = 0;
    for (; i + 8 <= len; i += 8)
    {
        u64 block = 0;
        std::memcpy(&block, p + i, 8);
        h = (h ^ block) * 1099511628211ull;
        h ^= h >> 29;
    }
    for (; i < len; ++i)
        h = (h ^ p[i]) * 1099511628211ull;
    // 0 は「未計算」の意味で使うので避ける。
    return h ? h : 1ull;
}

// TLAS 再利用の変化検知用ハッシュ（FNV-1a 64）。1 フレームに 13,500 体 × 十数回混ぜるので、
// 1 バイトずつではなく 8 バイト単位で回す（同じ内容で 8 倍速い）。
inline void RtHashMix(u64& h, u64 v) { h = (h ^ v) * 1099511628211ull; }
inline void RtHashMixBytes(u64& h, const void* p, size_t len)
{
    const auto* q = static_cast<const u8*>(p);
    size_t i = 0;
    for (; i + 8 <= len; i += 8) { u64 b; std::memcpy(&b, q + i, 8); RtHashMix(h, b); }
    for (; i < len; ++i) RtHashMix(h, q[i]);
}

// フォワードと深度パスで共通の UV 変換（連番アニメ > UVスクロール > 恒等）。
// ★アルファクリップの影は「フォワードとまったく同じ UV で同じテクセル」を読まないと
//   本体と影の抜けがズレる。ここを 1 箇所にまとめておくこと。
void ComputeMeshUvScaleOffset(const MeshRenderer& r, float& sx, float& sy, float& ox, float& oy)
{
    sx = 1.0f; sy = 1.0f; ox = 0.0f; oy = 0.0f;
    if (r.animFrames > 0)
    {
        const SpriteUvRect uvr = ComputeFlipbookUvEx(r.animFrames, r.animFps, r.animCols,
                                                     r.animRow, r.animRows, r.animMode, r._animT);
        sx = uvr.u1 - uvr.u0; sy = uvr.v1 - uvr.v0; ox = uvr.u0; oy = uvr.v0;
    }
    else if (r.uvScrollU != 0.0f || r.uvScrollV != 0.0f)
    {
        const float du = r.uvScrollU * r._animT;
        const float dv = r.uvScrollV * r._animT;
        ox = du - std::floor(du);
        oy = dv - std::floor(dv);
    }
}

// FU-E-21: StageCtx::depthDsvReadOnly 用の読み取り専用 DSV。ステージの呼び出しごとに小さな CPU 専用 DSV ヒープの次の枠へ
// 作り直す（CPU ハンドルは記録時に消費されるので、数枠の輪で足りる）。ヒープは Application.h を変えないよう、ここに 1 つだけ持つ。
// 作れない深度（D32_FLOAT 以外・MSAA など）と失敗時は ptr==0。
D3D12_CPU_DESCRIPTOR_HANDLE AcquireStageReadOnlyDsv(ID3D12Device* dev, ID3D12Resource* depth)
{
    constexpr u32 kSlots = 8;
    static Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> s_heap;
    static ID3D12Device* s_dev = nullptr;
    static u32 s_next = 0;
    D3D12_CPU_DESCRIPTOR_HANDLE h{};
    if (!dev || !depth) return h;
    if (!dx12e::CanMakeReadOnlyDsv(depth->GetDesc())) return h;
    if (!s_heap || s_dev != dev)
    {
        s_heap.Reset();
        D3D12_DESCRIPTOR_HEAP_DESC hd{};
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
        hd.NumDescriptors = kSlots;
        hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
        if (FAILED(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&s_heap)))) return h;
        s_dev = dev;
        s_next = 0;
    }
    h = s_heap->GetCPUDescriptorHandleForHeapStart();
    h.ptr += SIZE_T(s_next) * dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
    s_next = (s_next + 1) % kSlots;
    const D3D12_DEPTH_STENCIL_VIEW_DESC dv = dx12e::MakeReadOnlyDsvDesc();
    dev->CreateDepthStencilView(depth, &dv, h);
    return h;
}
} // namespace

// フレーム描画リスト構築（Render() 先頭で1回）。要素の定義は renderer/DrawItem.h、
// 呼び出し文脈は Application.h の m_drawItems 直前のコメント参照。
void Application::BuildDrawList()
{
    // entity id をキーにした SRV キャッシュの世代掃除。
    // ★描画対象の有無に関わらず毎フレーム走らせる（各 Ensure〜 の中に置くと、
    //   次のシーンにその種類が 1 つも無いときに一度も走らずヒープが漏れる）。
    SweepSceneGenerationSrvCaches();

    using namespace DirectX;

    // 前フレームの描画統計を HUD へ引き渡してからリセット
    if (m_editorCtx)
    {
        m_editorCtx->statDraws  = m_statDraws;
        m_editorCtx->statCulled = m_statCulled;
    }
    m_statDraws  = 0;
    m_statCulled = 0;
    m_statTris   = 0;
    m_statPredicated = 0;
    m_passMain = {}; m_passShadow = {}; m_passOther = {};
    m_passBucket = &m_passOther;

    m_drawItems.clear();
    GpuInstBeginFrame(m_camera ? m_camera->GetPosition() : DirectX::XMFLOAT3{0.0f, 0.0f, 0.0f});   // GPU 駆動のインスタンス群（4-3）: 今フレームの GPU 経路の群をリセット
    if (!m_scene) return;
    VirtualGeometryCollectProxyHide();   // 仮想ジオメトリ P3: VG 本体が描くエンティティ（既定 OFF では空）

    // LOD 選択基準（メインカメラ位置。フレーム内は全パス共通＝深度プリパスとメインの整合を保つ）
    XMVECTOR camPos = XMVectorZero();
    if (m_camera)
    {
        const XMFLOAT3 cp = m_camera->GetPosition();
        camPos = XMLoadFloat3(&cp);
    }

    auto& reg = m_scene->GetRegistry();
    // GridPlane は view の exclude で弾く（1体ごとの all_of プローブぶんの
    // スパースセット参照が丸ごと消える。10万体規模では効く）。
    auto renderView = reg.view<const Transform, const MeshRenderer>(entt::exclude<GridPlane, InstanceGroup>);
    // インスタンス群（群のエンティティは renderView から除外し、下で DrawItem へ展開する）
    auto instGroupView = reg.view<const Transform, const MeshRenderer, const InstanceGroup>(entt::exclude<GridPlane>);
    m_statInstGroupItems = 0;
    // [H] エディタ専用の非表示（EditorHidden）。編集モードのときだけ、1 個でも立っていれば祖先まで辿って除外する。
    //     Play / ゲームモードでは無視（ゲームの絵に影響しない）。何も立っていなければ hideActive=false でコスト 0。
    const bool hideActive = m_engineMode == EngineMode::Editor && !m_isGameMode && eflags::AnyOf<EditorHidden>(reg);
    // [I] 無効（EntityDisabled）。Editor / Play 両方で描画から外す。1 個も無ければ false（走査コスト 0）。
    const bool disabledActive = eflags::AnyOf<EntityDisabled>(reg);

    // ---- TLAS 再利用のための内容ハッシュ（DXR/DDGI が要るフレームだけ計算する）----
    // ★ここで作るのが肝。RT ブロックで別ループを回すと、20,000 サブメッシュぶんの
    //   Mesh/Material へのランダムアクセスがもう 1 往復増えて 1ms 級になる。この走査は
    //   AABB とアルファ判定で既に同じ Mesh/Material を触っているので、混ぜるだけならほぼタダ。
    // ★カメラ位置は混ぜない（カメラが動いただけで TLAS を組み直す必要は無い）。
    const bool wantRtHash = m_dxrEnabled && m_rtScene && m_rtScene->IsInitialized()
                         && (m_scene->GetRtSettings().shadowEnabled
                             || m_scene->GetRtSettings().aoEnabled
                             || m_scene->GetRtSettings().forceBuildTlas
                             || m_scene->GetRtSettings().reflectionsEnabled
                             || (m_ddgi && m_scene->GetDdgiSettings().enabled));
    m_rtContentHashValid = wantRtHash;
    m_rtContentHash      = 1469598103934665603ull;
    m_rtSkinnedItems     = 0;
    m_rtSkinHash         = 1469598103934665603ull;
    m_rtDynamicItems     = 0;
    m_rtCurItemIds.clear();
    {
    CpuScopeTimer _scan(&m_cpuMs[CpuBuildList]); DX12_PROFILE_ZONE_N("BuildDrawList");   // 走査部（ソートは listSort で別計上）
    // 描画リストの対象にしてよいエンティティか（普通のエンティティも、インスタンス群のエンティティもここを通す）。
    auto passesEntityFilters = [&](entt::entity e, const Transform& transform, const MeshRenderer& renderer) -> bool
    {
        if (renderer.meshes.empty()) return false;
        // park 済み（scale≈0 で退避したプール要素）は全パスで不可視＝リストから除外。
        const auto& sc = transform.scale;
        if (sc.x * sc.x + sc.y * sc.y + sc.z * sc.z < 1e-8f) return false;
        if (hideActive && eflags::IsHidden(reg, e)) return false;   // [H] エディタ専用の非表示
        if (disabledActive && eflags::IsDisabled(reg, e)) return false;   // [I] 無効（インスペクタの「有効」OFF。Play にも効く）
        // 発光弾(Pfx*) はメインのパス3で instancing 描画・影/深度は落とさない（従来挙動）。
        // rfind より先頭3文字の直接比較の方が速い（10万体×毎フレームなので効く）。
        if (const auto* nt = reg.try_get<NameTag>(e))
        {
            const std::string& nm = nt->name;
            if (nm.size() >= 3 && nm[0] == 'P' && nm[1] == 'f' && nm[2] == 'x') return false;
        }
        return true;
    };

    // DrawItem を 1 つ作って積む本体。普通のエンティティと、インスタンス群の各インスタンスの両方がここを通る
    // （＝群のインスタンスは普通のエンティティと完全に同じ規則で分類・ソート・バッチされる）。
    //   prevWorldIn: 前フレームのワールド行列（無ければ nullptr＝world と同値）。guid: 並べ替え用。
    auto emitItem = [&](entt::entity e, const MeshRenderer& renderer, const XMMATRIX& world,
                        const XMFLOAT4X4* prevWorldIn, u32 instanceIndex, u64 guid)
    {
        renderer.RefreshMaterialRemap();   // 材質名による差し替え(materialRemap)の解決。表が空なら即 return
        DrawItem item{};
        item.e        = e;
        item.renderer = &renderer;
        item.instanceIndex = instanceIndex;
        // 並べ替え専用の安定キー（DrawItem.h の meshKey / guid の説明を参照）
        item.meshKey  = renderer.meshes[0] ? renderer.meshes[0]->GetStableKey() : 0ull;
        item.guid     = guid;
        XMStoreFloat4x4(&item.world, world);
        // 速度バッファ用の前フレームワールド行列。TAA 無効時は追跡しない＝world と同値（速度0）。
        // 新規スポーン直後も PrevWorldMatrix が無いので world と同値になり、初回のゴーストを防ぐ。
        if (m_trackPrevWorld && prevWorldIn) item.prevWorld = *prevWorldIn;
        else                                 item.prevWorld = item.world;

        auto* skel = reg.try_get<SkeletalAnimation>(e);
        item.skin        = skel ? skel->skinningBuffer.get() : nullptr;
        item.hasNodeAnim = reg.all_of<NodeAnimationComp>(e);

        // ワールドスケール＝ワールド行列の行ベクトル長の最大（親スケールも含む。
        // 旧実装のローカル transform.scale 参照より正確）。
        const f32 ms = (std::max)((std::max)(
            XMVectorGetX(XMVector3Length(world.r[0])),
            XMVectorGetX(XMVector3Length(world.r[1]))),
            XMVectorGetX(XMVector3Length(world.r[2])));
        // 全サブメッシュのローカル AABB を合成し、その中心を球の中心にする。
        // 原点にエンティティ位置を使うと、ジオメトリが原点から離れたモデル
        // (例: Stanford Dragon のように bake で位置がベイクされた glb)で
        // 球が実体を覆わず「近づくと消える」誤カリングが起きる。
        XMVECTOR lmn = XMVectorReplicate( FLT_MAX);
        XMVECTOR lmx = XMVectorReplicate(-FLT_MAX);
        bool hasAabb = false;
        // TLAS 再利用の変化検知用。メッシュの差し替え / 頂点バッファの作り直し
        // （地形スカルプト等の geometryVersion 更新）/ バインドレス SRV の張り直しを拾う。
        u64 rtItemHash = wantRtHash ? 1469598103934665603ull : 0;
        for (const auto* m : renderer.meshes)
        {
            if (!m) continue;
            XMFLOAT3 a = m->GetAABBMin(), b = m->GetAABBMax();
            lmn = XMVectorMin(lmn, XMLoadFloat3(&a));
            lmx = XMVectorMax(lmx, XMLoadFloat3(&b));
            hasAabb = true;
            if (wantRtHash)
            {
                RtHashMix(rtItemHash, reinterpret_cast<u64>(m));
                RtHashMix(rtItemHash, (static_cast<u64>(m->GetGeometryVersion()) << 32)
                                    | m->GetVbSrvIndex());
            }
        }
        f32 meshRadius = 1.0f;
        XMVECTOR localCenter = XMVectorZero();
        if (hasAabb)
        {
            localCenter = XMVectorScale(XMVectorAdd(lmn, lmx), 0.5f);
            meshRadius  = (std::max)(1.0f,
                0.5f * XMVectorGetX(XMVector3Length(XMVectorSubtract(lmx, lmn))));
        }
        XMStoreFloat3(&item.center, XMVector3Transform(localCenter, world));
        // スキンド/ノードアニメは変形でバインドポーズ球を超え得るので余裕を大きめに取る。
        const f32 bias = (item.skin || item.hasNodeAnim) ? 2.0f : 1.25f;
        item.radius = meshRadius * ms * bias;

        // ワールド AABB（オクルージョンカリング用）。上で合成したローカル AABB の
        // 8 隅をワールドへ移して min/max を取る。回転があると軸整列でなくなるため
        // 8 隅を全部回す必要がある（中心±半対角では回転時に実体をはみ出す）。
        // ★球側の max(1.0f, ...) 下限はここには持ち込まない。あれはフラスタムカリング
        //   では無害だが、遮蔽判定では小物のスクリーン矩形を不当に膨らませて
        //   「何もカリングされない」に直結する。
        if (hasAabb)
        {
            XMVECTOR wmn = XMVectorReplicate( FLT_MAX);
            XMVECTOR wmx = XMVectorReplicate(-FLT_MAX);
            const XMVECTOR lo = lmn, hi = lmx;
            for (int c = 0; c < 8; ++c)
            {
                const XMVECTOR corner = XMVectorSelect(lo, hi,
                    XMVectorSelectControl((c & 1) ? 1u : 0u, (c & 2) ? 1u : 0u,
                                          (c & 4) ? 1u : 0u, 0u));
                const XMVECTOR w = XMVector3Transform(corner, world);
                wmn = XMVectorMin(wmn, w);
                wmx = XMVectorMax(wmx, w);
            }
            // 変形ぶんの余裕。球と同じ理由（バインドポーズ AABB を超え得る）。
            if (item.skin || item.hasNodeAnim)
            {
                const XMVECTOR ctr  = XMVectorScale(XMVectorAdd(wmn, wmx), 0.5f);
                const XMVECTOR half = XMVectorScale(XMVectorSubtract(wmx, wmn), 0.5f * 2.0f);
                wmn = XMVectorSubtract(ctr, half);
                wmx = XMVectorAdd(ctr, half);
            }
            XMStoreFloat3(&item.aabbMin, wmn);
            XMStoreFloat3(&item.aabbMax, wmx);
        }
        else
        {
            // AABB を持たないメッシュは球から作る（この経路は保守的でよい）。
            const XMVECTOR c = XMLoadFloat3(&item.center);
            const XMVECTOR r = XMVectorReplicate(item.radius);
            XMStoreFloat3(&item.aabbMin, XMVectorSubtract(c, r));
            XMStoreFloat3(&item.aabbMax, XMVectorAdd(c, r));
        }

        // LOD 選択: 見かけの大きさ（半径/距離 ≒ 画面高さに占める割合）で段階を落とす。
        // LODが無い/浅いメッシュは Mesh 側で最終LODへクランプされる。
        // 距離もエンティティ原点ではなくバウンディング球の中心から測る
        // （原点からズレたモデルで LOD が不当に粗く選ばれるのを防ぐ）。
        // ★閾値は「人間が見て分かる距離では落とさない」側に振ってある(2026-07-26)。
        //   旧値 0.50/0.25/0.10/0.04 は 4m 幅の壁が 6.4m で LOD1 に落ちる= 一人称視点だと
        //   目の前でベベルの陰影が消えるのが見えてしまっていた。今の値なら同じ壁が
        //   LOD0 = 約 25m / LOD1 = 約 55m まで保つ。屋内の視距離ならほぼ常にフル解像度。
        //   遠景を大量に出すシーンで重くなったら kLodScale を下げる方向で調整すること。
        //   ★2026-10-17: 1.0 → 1.5（instgpu::kLodScaleDefault。GPU カリングと同じ値を共有）。
        //     半径 0.5m の物は LOD1 = 6m / LOD2 = 13m / LOD3 = 38m / LOD4 = 95m。オープンワールドで
        //     「近づくと形が出来上がる」見え方を避けるため。Mesh::GenerateLods の maxError も同じ基準。
        constexpr f32 kLodScale = instgpu::kLodScaleDefault;
        const f32 dist = XMVectorGetX(XMVector3Length(
            XMVectorSubtract(XMLoadFloat3(&item.center), camPos)));
        const f32 apparent = item.radius / (std::max)(dist, 1e-3f) * kLodScale;
        item.lod = (apparent < 0.008f) ? 4u
                 : (apparent < 0.020f) ? 3u
                 : (apparent < 0.055f) ? 2u
                 : (apparent < 0.125f) ? 1u : 0u;

        item.camDist = dist;

        // ---- 透明の分類（エンティティ単位）------------------------------------
        // サブメッシュごとに ResolveAlphaParams で実効モードを出し、その最大値を採る
        // （BLEND > MASK > OPAQUE）。ガラス 1 枚を含むモデルは全体が半透明バケツへ行くが、
        // PSO はサブメッシュ単位で選ぶので不透明部分は不透明のまま描かれる（割り切り）。
        // ★既定は全部 OPAQUE（Material もオーバーライドも既定値）＝既存シーンは alphaClass=0。
        {
            u32 aclass = 0;
            for (const auto* m : renderer.meshes)
            {
                if (!m) continue;
                const Material* mat = m->GetMaterial();
                const AlphaParams ap = ResolveAlphaParams(mat, renderer.alphaModeOverride,
                                                          renderer.alphaCutoffOverride, renderer.opacity);
                aclass = (std::max)(aclass, static_cast<u32>(ap.mode));
                // GeometryInfo.baseColorSrvIndex の材料。テクスチャの非同期ロードが
                // 終わって SRV ブロックが割り当たった瞬間を拾わないと、TLAS を使い回した
                // 場合に RT のアルベド（DDGI の色）が古いまま固定される。
                if (wantRtHash)
                {
                    RtHashMix(rtItemHash, mat ? ((static_cast<u64>(mat->srvBlockIndex) << 32)
                                                 ^ reinterpret_cast<u64>(mat->albedoTexture)) : 0ull);
                    // RT2: アルファテストの有無とカットオフは BLAS のフラグ / GeometryInfo.alphaCutoff に入る。
                    //   モード上書き（MASK⇔不透明）やカットオフを変えた瞬間に TLAS を組み直させる。
                    u32 cutBits; std::memcpy(&cutBits, &ap.cutoff, 4);
                    RtHashMix(rtItemHash, (static_cast<u64>(ap.mode) << 32) | cutBits);
                }
            }
            // S0b: GeometryInfo の tint / 自己発光（PtHost::ResolveHitMaterial の入力）。TLAS を使い回すと
            // GeometryInfo は書き直されないので、色 / 発光を変えた瞬間を拾わないと DDGI の色が古いまま固定される。
            if (wantRtHash)
            {
                auto bitsOf = [](f32 f) { u32 u; std::memcpy(&u, &f, 4); return static_cast<u64>(u); };
                RtHashMix(rtItemHash, renderer.hasColorTint ? 1ull : 0ull);
                // A3 修正: 金属度 / 粗さ（GeometryInfo へ入る）。変えた瞬間を拾う
                RtHashMix(rtItemHash, bitsOf(renderer.overrideMetallic) | (bitsOf(renderer.overrideRoughness) << 32));
                RtHashMix(rtItemHash, bitsOf(renderer.colorTint.x) | (bitsOf(renderer.colorTint.y) << 32));
                RtHashMix(rtItemHash, bitsOf(renderer.colorTint.z));
                RtHashMix(rtItemHash, bitsOf(renderer.overrideEmissiveColor.x) | (bitsOf(renderer.overrideEmissiveColor.y) << 32));
                RtHashMix(rtItemHash, bitsOf(renderer.overrideEmissiveColor.z) | (bitsOf(renderer.overrideEmissiveIntensity) << 32));
                RtHashMix(rtItemHash, HashShadingExtOverride(renderer.overrideShading));   // 拡張シェーディング（GeometryInfo.ext）
                for (u32 hmi = 0; hmi < static_cast<u32>(renderer.meshes.size()); ++hmi)
                {
                    const Material* hm = renderer.meshes[hmi] ? renderer.meshes[hmi]->GetMaterial() : nullptr;
                    if (hm)
                    {
                        RtHashMix(rtItemHash, bitsOf(hm->defaultMetallic) | (bitsOf(hm->defaultRoughness) << 32));
                        RtHashMix(rtItemHash, bitsOf(hm->emissiveColor.x) | (bitsOf(hm->emissiveColor.y) << 32));
                        RtHashMix(rtItemHash, bitsOf(hm->emissiveColor.z) | (bitsOf(hm->emissiveIntensity) << 32));
                        {
                            const PackedShadingExt pe = PackShadingExt(hm->shading);
                            for (u32 w = 0; w < 8; w += 2) RtHashMix(rtItemHash, pe[w] | (static_cast<u64>(pe[w + 1]) << 32));
                        }
                    }
                    const std::string& matPath = renderer.MaterialAssetOf(hmi);
                    if (!matPath.empty())
                    {
                        RtHashMix(rtItemHash, std::hash<std::string>{}(matPath));
                        if (m_materialAssetManager)
                            if (const auto* ent = m_materialAssetManager->FindLoaded(matPath))
                            {
                                RtHashMix(rtItemHash, (static_cast<u64>(ent->loadSerial) << 32) | ent->srvBlockStart);
                                RtHashMix(rtItemHash, bitsOf(ent->data.metallic) | (bitsOf(ent->data.roughness) << 32));
                                RtHashMix(rtItemHash, bitsOf(ent->data.emissiveColor[0]) | (bitsOf(ent->data.emissiveColor[1]) << 32));
                                RtHashMix(rtItemHash, bitsOf(ent->data.emissiveColor[2]) | (bitsOf(ent->data.emissiveIntensity) << 32));
                                const PackedShadingExt pe = PackShadingExt(ent->data.shading);
                                for (u32 w = 0; w < 8; w += 2) RtHashMix(rtItemHash, pe[w] | (static_cast<u64>(pe[w + 1]) << 32));
                            }
                    }
                    if (renderer.HasAnyTextureOverride(hmi))
                    {
                        RtHashMix(rtItemHash, std::hash<std::string>{}(MeshRenderer::SafeGetOverride(renderer.overrideAlbedoTexture, hmi)));
                        RtHashMix(rtItemHash, std::hash<std::string>{}(MeshRenderer::SafeGetOverride(renderer.overrideEmissiveTexture, hmi)));
                    }
                }
            }
            // エンティティ側で opacity を下げただけ（マテリアルは OPAQUE）でも半透明にする。
            // ★マテリアル焼き込みの baseColorAlpha ではこの昇格をしない（glTF の意味論では
            //   alphaMode=OPAQUE のとき baseColorFactor.a は無視されるため）。
            if (aclass == 0 && renderer.opacity < 0.999f) aclass = 2;
            item.alphaClass = static_cast<u8>(aclass);
        }

        // 0=既定static / 1=カスタム不透明 / 2=skinned / 3=半透明（不透明の後に描く。
        // 旧実装は entt 格納順で半透明の前後関係が運任せだったため、これはむしろ改善）。
        if (item.skin)                          item.sortKey = 2u;
        else if (renderer.shaderPath.empty())   item.sortKey = 0u;
        else                                    item.sortKey = renderer.shaderAlphaBlend ? 3u : 1u;
        // マテリアル由来の半透明も同じ最終バケツへ落とす（スキンド/カスタムを問わない）。
        // sortKey==3 は既に「深度プリパスから外す / TLAS に入れない」の判定に使われているので、
        // ここへ入れるだけで半透明の扱いが全パスで一貫する。
        if (item.alphaClass == 2u) item.sortKey = 3u;
        // マテリアルグラフ（G2b）: 同じグラフ HLSL の物を連続させて PSO 切替を減らす。グラフ材質を使わないシーンは 0 のまま（並び不変）。
        if (m_graphMaterials && renderer.HasMaterialAsset(0))
            item.graphHash = m_graphMaterials->PeekShaderHash(renderer.MaterialAssetOf(0));

        // ---- 自動インスタンシングの適格判定 ----
        // 「per-object 定数を一切必要としない静的メッシュ」だけを畳む。
        // アニメ/スキン/カスタムシェーダ/マテリアル差し替え/UVアニメがあると
        // インスタンス間で定数が違うので対象外（従来経路にフォールバック）。
        // ★レイヤーセット付きの地形は専用 PSO（Terrain.hlsl）で描くので、インスタンシングの
        //   対象から外す（インスタンス経路は ForwardInstanced_VS + Forward_PS 固定のため）。
        //   地形は 1 体 1 メッシュでバッチが 1 件しか集まらず、外しても性能は落ちない。
        //   レイヤーセット未設定の地形は判定に掛からない＝従来どおりインスタンス経路のまま。
        bool splatTerrain = false;
        if (const auto* tc = reg.try_get<Terrain>(e))
            splatTerrain = !tc->layerSetPath.empty();

        item.batchKey   = 0;
        item.batchOrder = 0;
        // サブメッシュ 1〜32。どのサブメッシュもテクスチャ上書き無し・メッシュ非 null が条件。
        //   材質アセット（個別 materialAsset / materialRemap）はサブメッシュごとにパスを鍵へ混ぜるので許す
        //   （従来は meshes[0] に材質アセットがあると不可だった）。
        bool batchMeshesOk = !renderer.meshes.empty() && renderer.meshes.size() <= 32;
        bool batchExt = renderer.meshes.size() > 1;   // 「拡張」= 複数サブメッシュ or 材質アセット付き（従来の鍵に無かった成分を混ぜる）
        if (batchMeshesOk)
            for (u32 bmi = 0; bmi < static_cast<u32>(renderer.meshes.size()); ++bmi)
            {
                if (!renderer.meshes[bmi] || renderer.HasAnyTextureOverride(bmi)) { batchMeshesOk = false; break; }
                if (renderer.HasMaterialAsset(bmi)) batchExt = true;
            }
        if (item.sortKey == 0u && !item.skin && !item.hasNodeAnim && !splatTerrain
            && batchMeshesOk
            && renderer.animFrames == 0
            && renderer.uvScrollU == 0.0f && renderer.uvScrollV == 0.0f)
        {
            // FNV-1a でメッシュ/LOD/PBR値/シェーダパラメータを 1 本の鍵に潰す。
            // ★メッシュは安定キーで混ぜる（並べ替え用の batchOrder）。実体の同一性は
            //   最後にポインタを混ぜた batchKey で判定する（鍵なしのメッシュ同士を畳まないため）。
            u64 k = 1469598103934665603ull;
            auto mix = [&k](u64 v) { k ^= v; k *= 1099511628211ull; };
            mix(item.meshKey);
            mix(item.lod);
            auto bits = [](f32 f) { u32 u; std::memcpy(&u, &f, 4); return static_cast<u64>(u); };
            mix(bits(renderer.overrideMetallic));
            mix(bits(renderer.overrideRoughness));
            // ★自己発光も混ぜる。混ぜないと「同じメッシュで emissive だけ違う N 体」が
            //   1 バッチに畳まれ、先頭の 1 体の発光で全部が描かれる（看板が全部同じ色に光る）。
            mix(bits(renderer.overrideEmissiveIntensity));
            mix(bits(renderer.overrideAoStrength));   // AO 強度の上書きが違う個体を 1 バッチに畳まない
            mix(HashShadingExtOverride(renderer.overrideShading));   // 拡張シェーディングの上書きが違う個体も畳まない（b0 の自由枠は 1 ドロー 1 値）
            mix(bits(renderer.overrideEmissiveColor.x));
            mix(bits(renderer.overrideEmissiveColor.y));
            mix(bits(renderer.overrideEmissiveColor.z));
            // ★カスタムシェーダーの自由枠 8 float を 1 つ残らず混ぜる。漏らすと「値だけ違う
            //   同じメッシュ」が同じバッチへ畳まれ、先頭の値で全部が描かれてしまう。
            for (u32 i = 0; i < shaderparams::kMeshFreeFloats; ++i)
                mix(bits(renderer.CustomParamBase()[i]));
            // ★透明パラメータも混ぜる。混ぜないと「MASK と OPAQUE が同じバッチに入り、
            //   先頭のマテリアルの cutoff で全部描かれる」＝葉が抜けたり抜けなかったりする。
            mix(item.alphaClass);
            mix(bits(renderer.alphaCutoffOverride));
            mix(bits(renderer.opacity));
            mix(static_cast<u64>(renderer.alphaModeOverride + 2));
            // ★拡張（複数サブメッシュ / 材質アセット付き）だけ追加の成分を混ぜる。従来の単一メッシュ・材質アセット無しの鍵と並びは不変。
            //   ・サブメッシュ数と、サブメッシュごとの材質アセットのパス（内容のハッシュ = 起動をまたいで安定）と remap 由来か
            //     （remap 由来のときだけ .dxmat の uvTiling が掛かる）、2 番目以降のメッシュの安定キー。
            //     同じ鍵 = 描画結果が同じ。混ぜ漏らすと先頭 1 体の材質で全部が描かれる。
            //   ・色ティントの値。拡張経路は per-instance 色ではなく b2.packedTint（バッチ内一様）で掛けるので、
            //     違う色を 1 バッチに畳めない（グラフ材質も 1 体ずつの経路と同じ packedTint 経由で色が付く）。
            if (batchExt)
            {
                mix(static_cast<u64>(renderer.meshes.size()) | 0x100000000ull);
                for (u32 bmi = 0; bmi < static_cast<u32>(renderer.meshes.size()); ++bmi)
                {
                    mix(std::hash<std::string>{}(renderer.MaterialAssetOf(bmi)));
                    mix(renderer.MaterialIsRemapped(bmi) ? 1ull : 2ull);
                    if (bmi > 0) mix(renderer.meshes[bmi]->GetStableKey());
                }
                mix(renderer.hasColorTint ? 1ull : 0ull);
                if (renderer.hasColorTint)
                {
                    mix(bits(renderer.colorTint.x)); mix(bits(renderer.colorTint.y));
                    mix(bits(renderer.colorTint.z));
                }
            }
            item.batchOrder = k | 1ull;   // 0 は「不可」の予約値なので必ず非 0 にする
            for (const auto* bm : renderer.meshes) mix(reinterpret_cast<u64>(bm));   // 全サブメッシュのポインタ（単一メッシュなら従来と同じ）
            item.batchKey   = k | 1ull;
        }

        // ---- TLAS 再利用の内容ハッシュ（TLAS に入る候補だけ混ぜる）----
        // 条件は IsRaytracedItem() のスキンド以外の部分と揃えること。半透明は TLAS に入らないので、
        // それが動いても組み直す必要は無い。アルファテスト(MASK)は RT2 以降 TLAS に入るので混ぜる
        // （カットオフ / モード上書きの変更は rtItemHash 側で拾う）。
        if (wantRtHash && item.sortKey != 3u)
        {
            // 動的側 = スキンド / ノードアニメ / 「前フレームの同じ並びの同じ物からワールド行列が変わった物」。
            // 動的は静的の鍵（m_rtContentHash）に混ぜず、別ハッシュに「数・エンティティ・メッシュ」だけ残す
            // （ワールド行列は入れない）。静的キャッシュの後ろに毎フレーム追記される。止まった物は次フレームから静的に戻る。
            u64 idH = rtItemHash;
            RtHashMix(idH, static_cast<u64>(entt::to_integral(e)));
            RtHashMix(idH, static_cast<u64>(instanceIndex));
            u64 worldH = 1469598103934665603ull;
            RtHashMixBytes(worldH, &item.world, sizeof(item.world));
            const size_t rtIdx = m_rtCurItemIds.size();
            m_rtCurItemIds.push_back({idH, worldH});
            const bool moved = rtIdx < m_rtPrevItemIds.size() && m_rtPrevItemIds[rtIdx].first == idH
                            && m_rtPrevItemIds[rtIdx].second != worldH;
            if (item.skin || item.hasNodeAnim || moved)
            {
                item.rtDynamic = true;
                ++m_rtDynamicItems;
                if (item.skin) ++m_rtSkinnedItems;   // TLAS 丸ごとの再利用はしない（ポーズが毎フレーム変わる）
                RtHashMix(m_rtSkinHash, idH);
            }
            else
            {
            RtHashMix(m_rtContentHash, rtItemHash);
            RtHashMix(m_rtContentHash, static_cast<u64>(entt::to_integral(e)));
            RtHashMix(m_rtContentHash, static_cast<u64>(instanceIndex));
            RtHashMixBytes(m_rtContentHash, &item.world, sizeof(item.world));
            }   // 静的
        }
        // 仮想ジオメトリ P3: VG 本体が描くエンティティはプロキシを主ビューの深度プリパス / フォワードから外す印を立てる。
        //   自動インスタンシングには混ぜない（バッチ単位で skip できないため）。影 / TLAS / ピッキングはこの印を見ない。
        if (!Sub<VgState>().hiddenEntities.empty() && Sub<VgState>().hiddenEntities.count(static_cast<u32>(entt::to_integral(e))))
        {
            item.vg = true;
            item.batchKey = 0;
            item.batchOrder = 0;
        }
        m_drawItems.push_back(item);
    };

    for (auto [e, transform, renderer] : renderView.each())
    {
        if (!passesEntityFilters(e, transform, renderer)) continue;
        XMMATRIX world = (transform.parent != entt::null)
            ? ComputeWorldMatrix(reg, e) : transform.GetWorldMatrix();
        u64 guid = 0;
        if (const auto* g = reg.try_get<EntityGuid>(e)) guid = g->value;
        const XMFLOAT4X4* pwIn = nullptr;
        if (m_trackPrevWorld)
            if (const auto* pw = reg.try_get<PrevWorldMatrix>(e)) pwIn = &pw->m;
        emitItem(e, renderer, world, pwIn, kNoInstance, guid);
    }

    // ---- インスタンス群（InstanceGroup）の展開 ----
    // 群のエンティティ自身は描かず、インスタンスごとに 1 つの DrawItem を積む。world は
    //   ((local * 群) * 祖先1) * 祖先2 ...（普通のエンティティの ComputeWorldMatrix と同じ掛け順＝ビット一致）
    // を、群側の行列列が変わらない間は InstanceSet にキャッシュして使い回す（静的なら毎フレームはコピーだけ）。
    m_instGroupPrev.clear();
    for (auto [e, transform, renderer, grp] : instGroupView.each())
    {
        if (!grp._set || grp._set->items.empty()) continue;
        if (!passesEntityFilters(e, transform, renderer)) continue;
        const instgroup::InstanceSet& set = *grp._set;

        // ワールド行列（群側の行列列が変わらない間は InstanceSet のキャッシュ。掛け順は ComputeWorldMatrix と同じ）
        // と、群自身のワールド（PrevWorldMatrix は群のエンティティに 1 つだけ持つ）。
        XMFLOAT4X4 groupWorld;
        const auto& instWorlds = instgroup::WorldMatrices(reg, e, set, &groupWorld);
        const XMMATRIX gw = XMLoadFloat4x4(&groupWorld);
        // 前フレームの群ワールドが今と同じなら速度 0（world をそのまま使う＝丸め誤差の速度を作らない）。違えば local * prevGroup。
        bool groupMoved = false;
        XMMATRIX prevGw = gw;
        if (m_trackPrevWorld)
        {
            if (const auto* pw = reg.try_get<PrevWorldMatrix>(e))
            {
                if (std::memcmp(&pw->m, &groupWorld, sizeof(XMFLOAT4X4)) != 0) { groupMoved = true; prevGw = XMLoadFloat4x4(&pw->m); }
            }
            m_instGroupPrev.push_back({e, groupWorld});
        }

        u64 guid = 0;
        if (const auto* g = reg.try_get<EntityGuid>(e)) guid = g->value;
        const u32 n = static_cast<u32>(set.items.size());
        auto emitInstance = [&](u32 i)
        {
            const XMMATRIX w = XMLoadFloat4x4(&instWorlds[i]);
            if (groupMoved)
            {
                XMFLOAT4X4 pwi;
                XMStoreFloat4x4(&pwi, instgroup::LocalMatrix(set.items[i]) * prevGw);
                emitItem(e, renderer, w, &pwi, i, guid);
            }
            else
                emitItem(e, renderer, w, nullptr, i, guid);
        };
        u32 firstInstance = 0;
        // GPU 駆動（4-3）: しきい値以上の不透明な群は DrawItem へ展開せず、描画パスが GPU でカリング → ExecuteIndirect する。
        // インスタンス 0 を普通に emitItem して（分類 = sortKey / alphaClass / スキン等 と TLAS ハッシュはここで確定する）、
        // 乗れるなら取り除く。乗れないなら 0 番はそのまま残して 1 番から展開を続ける（従来と完全に同じ並び）。
        if (Sub<GpuInstState>().threshold > 0 && n >= Sub<GpuInstState>().threshold && GpuInstUsable())
        {
            emitInstance(0);
            XMFLOAT4X4 prevGroupWorldF;
            XMStoreFloat4x4(&prevGroupWorldF, prevGw);
            if (GpuInstTakeGroup(e, renderer, m_drawItems.back(), grp._set, groupWorld, groupMoved, prevGroupWorldF, guid))
            {
                m_drawItems.pop_back();
                // TLAS 再利用の内容ハッシュ: 0 番ぶんは emitItem が混ぜた。他のインスタンスの変化は群の実体の番号 / 個数 / 群のワールドで拾う。
                if (wantRtHash)
                {
                    RtHashMix(m_rtContentHash, set.id);
                    RtHashMix(m_rtContentHash, static_cast<u64>(n));
                    RtHashMixBytes(m_rtContentHash, &groupWorld, sizeof(groupWorld));
                }
                continue;
            }
            firstInstance = 1;
        }
        m_drawItems.reserve(m_drawItems.size() + n);
        for (u32 i = firstInstance; i < n; ++i) emitInstance(i);
        m_statInstGroupItems += n;
    }
    }   // _scan
    m_rtPrevItemIds.swap(m_rtCurItemIds);   // 次フレームの「動いたか」判定用（並び順で突き合わせる）
    if (!wantRtHash) m_rtPrevItemIds.clear();

    // 速度バッファ用に「今フレームのワールド行列」を次フレームの prevWorld として記録する。
    // ★view 走査を抜けてから別ループで書く（走査中に別ストレージへ emplace すると entt の
    //   バージョン次第で挙動が怪しいため。ここなら確実に安全）。
    if (m_trackPrevWorld)
    {
        for (const auto& it : m_drawItems)
            if (it.instanceIndex == kNoInstance)
                reg.emplace_or_replace<PrevWorldMatrix>(it.e, PrevWorldMatrix{it.world});
        for (const auto& gp : m_instGroupPrev)   // インスタンス群は群のエンティティに 1 つだけ（群自身のワールド）
            reg.emplace_or_replace<PrevWorldMatrix>(gp.first, PrevWorldMatrix{gp.second});
    }

    CpuScopeTimer _sort(&m_cpuMs[CpuListSort]); DX12_PROFILE_ZONE_N("SortDrawList");
    // PSO バケツ → シェーダ → メッシュ → LOD → バッチ鍵 → エンティティ の順に整列。
    // 前半はパイプライン/マテリアル/VB の切替最小化（従来通り）、
    // 中ほどの LOD/batchOrder は「同一キーが連続する」ことを保証してインスタンシングの
    // ラン検出を O(n) の 1 パスにするため（ハッシュマップ不要）。
    // ★全部の段が起動をまたいで同じ値になる鍵（DrawItem.h）。かつては最後にメッシュの
    //   ポインタ値で並べていて、同じ深さの面の描画順が起動ごとに入れ替わり、ゴールデン画像が
    //   z-fight の画素だけ揺れていた。末尾の guid / entity で全順序になるので、入力順にも
    //   std::sort の不安定さにも依存しない。
    // ★batchKey（ポインタ入り）が同じ物は meshKey / lod / batchOrder も必ず同じなので連続する。
    //   逆は成り立たない（鍵なしの別メッシュ同士）が、それはラン検出が別バッチに割るだけで正しい。
    // ★DrawItem は約 250 B。10 万体を本体ごと std::sort すると移動コピーだけで 30 ms 級になる（実測 listSort 31 ms）。
    //   比較に使う鍵だけを詰めた小さい配列（56 B）を同じ比較順で整列し、結果の順に DrawItem を 1 回だけ並べ直す。
    //   比較は元と同一で全順序（末尾が entity 番号）なので、並びは本体を直接 sort した結果とビット単位で同じ。
    {
        struct SortRec
        {
            u64 meshKey, batchOrder, guid, graphHash;
            u32 sortKey, lod, instanceIndex, entity, idx;
            f32 camDist;
        };
        const size_t n = m_drawItems.size();
        static std::vector<SortRec> recs; recs.resize(n);   // 毎フレーム確保し直さない（メインスレッド専用）
        for (size_t i = 0; i < n; ++i)
        {
            const DrawItem& d = m_drawItems[i];
            recs[i] = { d.meshKey, d.batchOrder, d.guid, d.graphHash, d.sortKey, d.lod, d.instanceIndex,
                        static_cast<u32>(entt::to_integral(d.e)), static_cast<u32>(i), d.camDist };
        }
        const DrawItem* items = m_drawItems.data();
        std::sort(recs.begin(), recs.end(),
            [items](const SortRec& a, const SortRec& b) {
                if (a.sortKey != b.sortKey) return a.sortKey < b.sortKey;
                // ★半透明は「カメラから遠い順」＝後ろから前へ。アルファブレンドは
                //   非可換なので順番が絵そのもの（近い方を先に描くと後ろの物が消える）。
                //   エンティティ単位。サブメッシュ単位が要る形（コップの中にコップ）は
                //   モデルを分けること（今回の割り切り。docs/AUTHORING.md の「透明」節を参照）。
                if (a.sortKey == 3u && a.camDist != b.camDist) return a.camDist > b.camDist;
                if (a.sortKey == 1u || a.sortKey == 3u) {
                    const int c = items[a.idx].renderer->shaderPath.compare(items[b.idx].renderer->shaderPath);
                    if (c != 0) return c < 0;
                }
                if (a.graphHash != b.graphHash) return a.graphHash < b.graphHash;   // マテリアルグラフ（G2b）。全部 0 なら従来どおり
                if (a.meshKey != b.meshKey) return a.meshKey < b.meshKey;
                if (a.lod != b.lod) return a.lod < b.lod;
                if (a.batchOrder != b.batchOrder) return a.batchOrder < b.batchOrder;
                if (a.guid != b.guid) return a.guid < b.guid;
                if (a.instanceIndex != b.instanceIndex) return a.instanceIndex < b.instanceIndex;   // インスタンス群（普通のエンティティは全部同値）
                return a.entity < b.entity;
            });
        static std::vector<DrawItem> sorted; sorted.clear();   // m_drawItems と交互に使い回す（25 MB 級の確保を毎フレームしない）
        sorted.reserve(n);
        for (const SortRec& r : recs) sorted.push_back(items[r.idx]);
        m_drawItems.swap(sorted);
    }

    // ---- インスタンシングのバッチ区間を確定する（オクルージョンカリング用）----
    // ソート済みなので同一 batchKey は必ず連続している。ここで区間と合成 AABB を出しておくと、
    // 描画を記録し始める前に「バッチ全体が隠れているか」を GPU へ問い合わせられる。
    // ★バッチは 1 ドローコールなので述語もバッチ単位でしか張れない。合成 AABB は視錐台で
    //   落ちるぶんも含んだ上位集合＝これが隠れていれば中の 1 体 1 体も必ず隠れている（保守的）。
    m_drawBatches.clear();
    m_occlusionBounds.clear();
    m_occlusionSlot.assign(m_drawItems.size(), 0xFFFFFFFFu);
    {
        const size_t total = m_drawItems.size();
        for (size_t i = 0; i < total; )
        {
            const DrawItem& it = m_drawItems[i];
            if (it.batchKey == 0)
            {
                // インスタンシング不可＝1 ドロー 1 体なので個別に述語を張れる。
                m_occlusionSlot[i] = static_cast<u32>(m_occlusionBounds.size());
                m_occlusionBounds.push_back({it.aabbMin, it.aabbMax});
                ++i;
                continue;
            }
            // 同一 batchKey の連続区間 = 1 ドロー。合成 AABB を 1 件だけ判定へ出す。
            // ★区間内の個々のアイテムは出さない。述語を張る先が無いので、出しても
            //   判定コストと転送帯域を捨てるだけになる。
            size_t j = i;
            XMVECTOR mn = XMVectorReplicate( FLT_MAX);
            XMVECTOR mx = XMVectorReplicate(-FLT_MAX);
            for (; j < total && m_drawItems[j].batchKey == it.batchKey; ++j)
            {
                mn = XMVectorMin(mn, XMLoadFloat3(&m_drawItems[j].aabbMin));
                mx = XMVectorMax(mx, XMLoadFloat3(&m_drawItems[j].aabbMax));
            }
            DrawBatch b{};
            b.first = static_cast<u32>(i);
            b.count = static_cast<u32>(j - i);
            XMStoreFloat3(&b.aabbMin, mn);
            XMStoreFloat3(&b.aabbMax, mx);
            m_occlusionSlot[i] = static_cast<u32>(m_occlusionBounds.size());
            m_occlusionBounds.push_back({b.aabbMin, b.aabbMax});
            m_drawBatches.push_back(b);
            i = j;
        }
    }
}

// perf_stats / benchmark の "occlusion" ブロック。
// ★occluded / tested は GPU から数フレーム遅れて届く表示専用の値。描画判断には使わない。
//   applied=false の間は「もしカリングしたら何体消えるか」の観測値であって、
//   実際には 1 体も落としていない。
nlohmann::json Application::OcclusionReportJson() const
{
    const bool ready = m_hiZPass && m_hiZPass->IsReady()
                    && m_occlusionCull && m_occlusionCull->IsReady();
    nlohmann::json j{
        {"enabled", m_occlusionCulling},
        {"ready",   ready},
        // メインパスで述語を張って発行したドロー数。0 ならカリングは効いていない。
        {"predicatedDraws", m_statPredicated},
        {"batches",   static_cast<u32>(m_drawBatches.size())},
        {"drawItems", static_cast<u32>(m_drawItems.size())},
        {"note", "occluded は GPU からの読み戻し（数フレーム遅れ）。★tested はエンティティ数では"
                 "なく「個別に落とせるものの数」＝非インスタンスのアイテム + バッチ数。"
                 "バッチに属する個々のアイテムは判定しない（1 ドローに畳まれていて述語を張る先が"
                 "無いため）。したがってコストはエンティティ数ではなく描画コール数に比例する"},
    };
    if (m_occlusionCull)
    {
        const u32 tested   = m_occlusionCull->GetTested();
        const u32 occluded = m_occlusionCull->GetOccluded();
        j["tested"]   = tested;
        j["occluded"] = occluded;
        j["ratio"]    = (tested > 0)
            ? std::round(static_cast<double>(occluded) / tested * 1000.0) / 1000.0 : 0.0;
    }
    if (m_hiZPass && m_hiZPass->IsReady())
    {
        j["pyramid"] = {{"width",  m_hiZPass->GetWidth()},
                        {"height", m_hiZPass->GetHeight()},
                        {"mips",   m_hiZPass->GetMipCount()}};
    }
    return j;
}

// MCP get_occlusion / set_occlusion が返す状態。
nlohmann::json Application::OcclusionStateJson() const
{
    const bool ready = m_hiZPass && m_hiZPass->IsReady()
                    && m_occlusionCull && m_occlusionCull->IsReady();
    return {
        {"enabled", m_occlusionCulling},
        // ★enabled ではなく active を見ること。正射 / 2D ビューや PSO 未準備では
        //   enabled=true でも実際には走らない。
        {"active",  m_occlusionCulling && ready && ScreenSpaceViewSupported()},
        {"ready",   ready},
        {"pyramid", ready ? nlohmann::json{{"width",  m_hiZPass->GetWidth()},
                                           {"height", m_hiZPass->GetHeight()},
                                           {"mips",   m_hiZPass->GetMipCount()}}
                          : nlohmann::json(nullptr)},
        {"note", "深度プリパスの深度から階層 Z ピラミッドを作る。ON にすると深度プリパスも"
                 "自動的に走るので、TAA/SSAO/SSR/DXR がどれも無効なシーンでは"
                 "プリパスぶんの描画コールが増えて遅くなることがある。"
                 "実際に何体隠れたかは perf_stats の occlusion ブロックを見ること"}};
}

// フレーム末（Present/EndFrame 後）に1回。perf リング履歴の記録と benchmark の収集・完了を行う。
void Application::RecordPerfFrame()
{
    const auto now = std::chrono::high_resolution_clock::now();
    PerfFrame f{};
    f.frameMs = m_perfPrevFrameValid
        ? std::chrono::duration<f32, std::milli>(now - m_perfPrevFrame).count() : 0.0f;
    m_perfPrevFrame = now;
    m_perfPrevFrameValid = true;
    f.workMs      = std::chrono::duration<f32, std::milli>(now - m_frameStart).count();
    f.fenceWaitMs = m_perfFenceWaitMs;
    f.presentMs   = m_perfPresentMs;
    f.draws  = m_statDraws;
    f.culled = m_statCulled;
    f.tris   = m_statTris;
    f.passMain   = m_passMain;
    f.passShadow = m_passShadow;
    // gpuMs は先頭 kPerfGpuScopes 本だけ（worstFrames の内訳用）。全スコープの平均は GpuTimer の履歴から出す。
    for (u32 s = 0; s < kPerfGpuScopes && s < GpuTimer::Count; ++s)
        f.gpuMs[s] = m_gpuTimer ? m_gpuTimer->GetMs(static_cast<GpuTimer::Scope>(s)) : 0.0f;
    if (m_gpuTimer) m_gpuTimer->RecordHistory();
    for (u32 s = 0; s < CpuScopeCount; ++s) { f.cpuMs[s] = m_cpuMs[s]; m_cpuMs[s] = 0.0f; }
    // GpuTimer の履歴窓と PerfFrame の履歴窓は同じ長さでなければならない（perf_stats が窓 n を AverageHistory(n) に渡す）。
    static_assert(GpuTimer::kHistory == Application::kPerfHistory, "GpuTimer::kHistory と Application::kPerfHistory がずれている");
    m_perfHistory[static_cast<size_t>(m_perfTotalFrames % kPerfHistory)] = f;
    ++m_perfTotalFrames;
    if (f.frameMs > 0.0f) AppAccess::PlaylogFrameEnd(*this, static_cast<double>(f.frameMs));   // プレイ記録のヒッチ検出

    // benchmark 収集中: サンプルを貯め、満了したら遅延応答を返す
    if (m_benchFramesLeft > 0 && f.frameMs > 0.0f)
    {
        m_benchSamples.push_back(f.frameMs);
        // スパイクの内訳: 平均に畳むと「どの処理が一瞬だけ重くなったか」が消えるので、
        // 遅いフレームは丸ごと控えておく（frameMs の降順・上位 kBenchWorstFrames 件）。
        if (m_benchWorst.size() < kBenchWorstFrames || f.frameMs > m_benchWorst.back().frameMs)
        {
            auto it = std::upper_bound(m_benchWorst.begin(), m_benchWorst.end(), f,
                [](const PerfFrame& a, const PerfFrame& b) { return a.frameMs > b.frameMs; });
            m_benchWorst.insert(it, f);
            if (m_benchWorst.size() > kBenchWorstFrames) m_benchWorst.pop_back();
        }
        m_benchDraws += f.draws; m_benchCulled += f.culled; m_benchTris += f.tris;
        m_benchWork += f.workMs; m_benchFence += f.fenceWaitMs; m_benchPresent += f.presentMs;
        if (m_gpuTimer) m_gpuTimer->BenchAdd();   // 全スコープぶんの集計は GpuTimer 側（m_benchGpu は 24 本で足りない）
        for (u32 s = 0; s < CpuScopeCount; ++s)  m_benchCpu[s] += f.cpuMs[s];

        if (--m_benchFramesLeft == 0)
        {
            const size_t n = m_benchSamples.size();
            PerfSummary sum{};
            sum.samples = static_cast<int>(n);
            if (n > 0)
            {
                double total = 0; for (f32 v : m_benchSamples) total += v;
                sum.frameMs = total / static_cast<double>(n);
                sum.fps = (sum.frameMs > 0.0) ? 1000.0 / sum.frameMs : 0.0;
                std::vector<f32> tmp = m_benchSamples;
                sum.frameMsP95 = PerfPercentile(tmp, 0.95);   // 内部でソート
                sum.frameMsMin = tmp.front();
                sum.frameMsMax = tmp.back();
                const double inv = 1.0 / static_cast<double>(n);
                sum.workMs = m_benchWork * inv; sum.fenceWaitMs = m_benchFence * inv;
                sum.presentMs = m_benchPresent * inv;
                sum.draws = m_benchDraws * inv; sum.culled = m_benchCulled * inv;
                sum.tris = m_benchTris * inv;
                float benchMs[GpuTimer::Count] = {};
                if (m_gpuTimer) m_gpuTimer->BenchAverage(benchMs);
                for (u32 s = 0; s < GpuTimer::Count; ++s) sum.gpuMs[s] = benchMs[s];
                for (u32 s = 0; s < CpuScopeCount; ++s)  sum.cpuMs[s] = m_benchCpu[s] * inv;
            }
            nlohmann::json rep = PerfReportJson(sum, m_useVsync, m_fpsLimit);
            rep["frames"] = static_cast<int>(n);
            {   // W05-26: 予算ゲート（perf_gate）が葉の合計を読めるように、perf_stats と同じ葉の内訳を出す
                float msf[GpuTimer::Count];
                for (u32 g = 0; g < GpuTimer::Count; ++g) msf[g] = static_cast<float>(sum.gpuMs[g]);
                const u64 multi = m_gpuTimer ? m_gpuTimer->MultiWriteMask() : 0ull;
                GpuTimer::LeafEntry le[GpuTimer::kMaxScopes];
                const u32 ln = GpuTimer::LeafEntries(msf, multi, le);
                nlohmann::json leaf = nlohmann::json::object();
                for (u32 k = 0; k < ln; ++k)
                    leaf[std::string(GpuTimer::Name(le[k].scope)) + (le[k].self ? ".self" : "")] =
                        std::round(static_cast<double>(le[k].ms) * 100.0) / 100.0;
                rep["gpuLeafMs"]    = std::move(leaf);
                rep["gpuLeafSumMs"] = std::round(static_cast<double>(GpuTimer::LeafSumMs(msf, multi)) * 100.0) / 100.0;
            }
            rep["instancing"] = m_instancingEnabled;
            rep["clustered"]  = m_clusteredEnabled;
            rep["occlusion"]  = OcclusionReportJson();
            rep["upscaler"]   = UpscalerJson();   // 時間方向アップスケーラ（off/taa/dlss・内部/出力解像度）。gpuPassMs.upscale が DLSS の GPU 時間
            if (Sub<VgState>().vg) rep["virtualGeometry"] = VirtualGeometryStatsJson();   // 仮想ジオメトリ P2（有効化した後だけ出る）
            if (m_foliage) rep["foliage"] = FoliageStatsJson();               // 植生 F1（FoliageLayer があるときだけ出る）
            if (m_water) rep["water"] = WaterStatsJson();                    // 水面 W1（WaterBody があるときだけ出る）
            rep["renderScale"]      = m_renderScale;      // #16。GPU 時間の A/B ではここも見ること
            rep["depthPrepass"]     = m_forceDepthPrepass;
            rep["renderResolution"] = {{"width", m_renderW}, {"height", m_renderH}};
            // uncap で外していた FPS 上限/VSync を元に戻す（レポートには計測時の値=解除後を載せる）
            if (m_benchRestore)
            {
                m_benchRestore = false;
                m_fpsLimit = m_benchSavedFpsLimit;
                m_useVsync = m_benchSavedVsync;
                rep["uncapped"] = true;
            }
            // 1% low FPS（p99 フレーム時間の逆数。スパイクの体感指標）
            {
                std::vector<f32> tmp = m_benchSamples;
                const double p99 = PerfPercentile(tmp, 0.99);
                rep["fps1PercentLow"] = (p99 > 0.0) ? std::round(100000.0 / p99) / 100.0 : 0.0;
            }
            // 遅いフレームの内訳（0.05ms 未満の項は省く）。gpuPassMs は GpuTimer の読み戻しが
            // 数フレーム遅れるので、GPU 側のスパイクは前後のフレームにずれて出ることがある。
            {
                auto r2 = [](double v) { return std::round(v * 100.0) / 100.0; };
                nlohmann::json worst = nlohmann::json::array();
                for (const PerfFrame& w : m_benchWorst)
                {
                    nlohmann::json cpu = nlohmann::json::object();
                    for (u32 s = 0; s < CpuScopeCount; ++s)
                        if (w.cpuMs[s] >= 0.05f) cpu[appdetail::CpuScopeName(s)] = r2(w.cpuMs[s]);
                    nlohmann::json gpu = nlohmann::json::object();
                    for (u32 s = 0; s < kPerfGpuScopes && s < GpuTimer::Count; ++s)   // 先頭 24 本（旧 22 本 + shadowCsm/Local）だけ
                        if (w.gpuMs[s] >= 0.05f) gpu[GpuTimer::Name(s)] = r2(w.gpuMs[s]);
                    worst.push_back({{"frameMs", r2(w.frameMs)}, {"workMs", r2(w.workMs)},
                                     {"fenceWaitMs", r2(w.fenceWaitMs)}, {"presentMs", r2(w.presentMs)},
                                     {"drawCalls", w.draws}, {"cpuScopeMs", cpu}, {"gpuPassMs", gpu}});
                }
                rep["worstFrames"] = std::move(worst);
            }
            if (m_benchReply.client != 0)
                CompleteMcp(Sub<McpIoState>().bridge.get(), m_benchReply, std::move(rep));
            m_benchReply = {};
            m_benchSamples.clear();
            m_benchWorst.clear();
        }
    }
}

void Application::RenderSceneMeshes(ID3D12GraphicsCommandList* nativeCmdList, u32 frameIndex,
                                   DirectX::XMMATRIX viewProj, bool isGameView, u32 aoSrvIndex,
                                   bool depthPrepassActive, u32 contactShadowSrvIndex,
                                   u32 ssrSrvIndex, u32 ssgiSrvIndex, bool applyOcclusion)
{
    using namespace DirectX;
    auto& reg = m_scene->GetRegistry();
    auto renderView = reg.view<const Transform, const MeshRenderer>();

    // Hi-Z オクルージョンのプレディケーション。
    // ★compute が書いた可視性バッファをそのまま述語に使う（クエリも読み戻しも要らない）。
    //   0=隠れている → EQUAL_ZERO で描画が落ちる。
    // ★インスタンシングのバッチには適用しない。プレディケーションは 1 ドローコール単位なので
    //   「バッチ内の一部だけ隠れている」を表現できず、バッチ全体を落とすと見えている物まで
    //   消える。バッチ単位で落とすにはバッチの合成 AABB で別途判定する必要があり、
    //   それは今回の範囲外（インスタンス化された物はこれまで通り全部描く）。
    ID3D12Resource* predBuf = nullptr;
    u32             predSlots = 0;
    if (applyOcclusion && m_occlusionCull && m_occlusionCull->IsReady())
    {
        predBuf   = m_occlusionCull->GetVisibilityBuffer();
        predSlots = m_occlusionCull->GetSlotCount();
    }
    // 描画アイテム index → 判定スロット。範囲外/未割当なら述語を張らない（＝必ず描く）。
    auto predSlotOf = [&](size_t i) -> u32
    {
        if (!predBuf || i >= m_occlusionSlot.size()) return 0xFFFFFFFFu;
        const u32 s = m_occlusionSlot[i];
        return (s < predSlots) ? s : 0xFFFFFFFFu;
    };
    // 述語を張ったまま関数を抜けると、以降のグリッド / パーティクル / ImGui / ギズモまで
    // 巻き添えで消える。必ず最後に解除する。
    auto clearPredication = [&]()
    {
        if (predBuf) nativeCmdList->SetPredication(nullptr, 0, D3D12_PREDICATION_OP_EQUAL_ZERO);
    };

    // 視錐台カリング（全ビュー）。保守的球判定＝画面に少しでも掛かる物は必ず残るため、
    // 編集ビューでも見え方は不変のまま画面外ドローだけを省ける。
    const Frustum camFrustum = Frustum::FromViewProj(viewProj);

    // ループ内の冗長ステート切替スキップ用（この関数呼び出し内でのみ有効。
    // 描画リストはソート済みなので同一 PSO/マテリアル/VB が連続しやすい）。
    ID3D12PipelineState* lastPso    = nullptr;
    u64                  lastMatSrv = ~0ull;
    const Mesh*          lastVbMesh = nullptr;
    u32                  lastLod    = ~0u;

    // SSAO AO テーブル(t8)を1回バインド（無効/編集ビューは白=1.0 ダミー）。
    // 全 forward 系 PSO が同一 RootSig を共有するため、ここで一括バインドして hazard を防ぐ。
    if (aoSrvIndex != DescriptorHeap::kInvalidIndex)
        m_commandList->SetSRVTable(RootSignature::kSlotAOSRV,
            m_srvHeap->GetGpuHandle(aoSrvIndex));

    // コンタクトシャドウ(t11)も同じ理由でここで 1 回バインド。
    // PS が無条件で Load するので、無効時も白ダミー(1.0)を必ず張ること。
    {
        const u32 csIdx = (contactShadowSrvIndex != DescriptorHeap::kInvalidIndex)
            ? contactShadowSrvIndex : m_ssaoWhiteSrvIndex;
        if (csIdx != DescriptorHeap::kInvalidIndex)
            m_commandList->SetSRVTable(RootSignature::kSlotContactShadowSRV,
                m_srvHeap->GetGpuHandle(csIdx));
    }

    // SSR(t16) / SSGI(t17) も同形。PS が無条件で Load するので、無効時は必ず
    // 1x1 黒ダミー(RGBA16F)を張ること（1x1 なので範囲外 Load=0 ＝ 寄与ゼロになる）。
    {
        const u32 ssr  = (ssrSrvIndex  != DescriptorHeap::kInvalidIndex) ? ssrSrvIndex  : m_ssBlackSrvIndex;
        const u32 ssgi = (ssgiSrvIndex != DescriptorHeap::kInvalidIndex) ? ssgiSrvIndex : m_ssBlackSrvIndex;
        if (ssr != DescriptorHeap::kInvalidIndex)
            m_commandList->SetSRVTable(RootSignature::kSlotSsrSRV, m_srvHeap->GetGpuHandle(ssr));
        if (ssgi != DescriptorHeap::kInvalidIndex)
            m_commandList->SetSRVTable(RootSignature::kSlotSsgiSRV, m_srvHeap->GetGpuHandle(ssgi));
    }

    // パーティクル判定（名前が "Pfx" で始まる＝加算発光で描く。パス3の instancing 集約用）
    auto isPfx = [&](entt::entity e) -> bool {
        const auto* nt = reg.try_get<NameTag>(e);
        return nt && nt->name.rfind("Pfx", 0) == 0;
    };

    // 1エンティティ分の描画（パイプライン選択 + メッシュ描画）。
    // park除外/ワールド行列/カリングは呼び出し側（描画リスト or グリッド walk）で解決済み。
    auto drawEntity = [&](entt::entity e, const MeshRenderer& renderer, XMMATRIX world,
                          SkinningBuffer* skin, bool hasNodeAnim, bool isGrid, u32 lod)
    {
        // ★地形マテリアル（4 レイヤースプラット）のゲートはここ 1 箇所だけ。
        //   layerSetPath が空でなく、レイヤー配列とスプラットが両方揃った時にだけ地形経路へ入る。
        //   b2 の意味を読み替えているので「地形 PSO ではないのに地形の定数を詰める」
        //   逆条件が絶対に起きない書き方にしてある（terrainSrv が 0xFFFFFFFF なら丸ごと従来経路）。
        const Terrain* terrainMat = nullptr;
        u32 terrainSrv = 0xFFFFFFFF;
        if (!isGrid && !skin && m_terrainPipelineState)
        {
            const Terrain* tc = reg.try_get<Terrain>(e);
            if (tc && !tc->layerSetPath.empty())
            {
                terrainSrv = EnsureTerrainSrv(e, *tc, nativeCmdList);
                if (terrainSrv != 0xFFFFFFFF) terrainMat = tc;
            }
        }

        // PSO 選択。同一 PSO が連続する間はバインドをスキップ（リストはソート済み）。
        PipelineState* psoSel;
        bool usesCustomShader = false;
        if (isGrid)
        {
            psoSel = m_gridPipelineState.get();
        }
        else if (terrainMat)
        {
            psoSel = depthPrepassActive ? m_terrainPipelineStateLEqual.get()
                                        : m_terrainPipelineState.get();
        }
        else if (skin)
        {
            // 深度プリパス併用時は LESS_EQUAL バリアントで同一深度を通す。
            psoSel = depthPrepassActive ? m_skinnedPipelineStateLEqual.get()
                                        : m_skinnedPipelineState.get();
            // ★スキンドはこの分岐が先に勝つのでカスタムシェーダーが無視される。
            //   MCP の set_mesh_shader は値を書いて ok を返し、Inspector にも割当が出るのに
            //   エンジンは何も言わなかった＝「キャラにディゾルブを付けたのに何も起きない」。
            //   1 エンティティにつき 1 回だけ言う（毎フレームは出さない）。
            if (!renderer.shaderPath.empty())
            {
                static std::unordered_set<u32> warned;
                if (warned.insert(static_cast<u32>(e)).second)
                    Logger::Warn("スキンドメッシュではカスタムシェーダーは無視されます"
                                 "（既定のスキンド用シェーダーで描画）: {}", renderer.shaderPath);
            }
        }
        else
        {
            // カスタムシェーダー割当(静的メッシュのみ)。未コンパイル/生成失敗時は既定 Forward へフォールバック。
            CustomForwardPsos* custom = renderer.shaderPath.empty() ? nullptr : EnsureCustomPso(renderer.shaderPath);
            if (custom)
            {
                psoSel = renderer.shaderAlphaBlend
                    ? (depthPrepassActive ? custom->lequalBlend.get() : custom->lessBlend.get())
                    : (depthPrepassActive ? custom->lequal.get() : custom->less.get());
                usesCustomShader = true;
            }
            else
                psoSel = depthPrepassActive ? m_pipelineStateLEqual.get() : m_pipelineState.get();
        }
        // ---- 透明バリアントの PSO（サブメッシュ単位で切り替える）------------------
        // ★カスタムシェーダー / グリッド / 地形には触らない（作者の PSO をそのまま尊重する）。
        //   MASK は clip 入り PS、BLEND は深度書き込み OFF + アルファブレンド。
        PipelineState* maskPso  = nullptr;
        PipelineState* blendPso = nullptr;
        if (!isGrid && !usesCustomShader)
        {
            if (skin)
            {
                maskPso  = depthPrepassActive ? m_skinnedPipelineStateMaskLEqual.get()
                                              : m_skinnedPipelineStateMask.get();
                blendPso = m_skinnedPipelineStateBlend.get();
            }
            else
            {
                maskPso  = depthPrepassActive ? m_pipelineStateMaskLEqual.get()
                                              : m_pipelineStateMask.get();
                blendPso = m_pipelineStateBlend.get();
            }
            if (maskPso  && !maskPso->Get())  maskPso  = nullptr;
            if (blendPso && !blendPso->Get()) blendPso = nullptr;
        }
        if (psoSel->Get() != lastPso)
        {
            m_commandList->SetPipelineState(*psoSel);
            lastPso = psoSel->Get();
        }
        if (skin)
            m_commandList->SetSRVTable(RootSignature::kSlotBonesSRV,
                m_srvHeap->GetGpuHandle(skin->GetSrvIndex(frameIndex)));
        for (u32 mi = 0; mi < static_cast<u32>(renderer.meshes.size()); ++mi)
        {
            const auto* mesh = renderer.meshes[mi];

            XMMATRIX meshWorld = world;
            if (hasNodeAnim && mi < static_cast<u32>(renderer.meshNodeTransforms.size()))
            {
                XMMATRIX nodeMat = XMLoadFloat4x4(&renderer.meshNodeTransforms[mi]);
                meshWorld = nodeMat * world;
            }

            // pad は HLSL cbuffer のパッキング(float4 は 16 バイト境界)合わせ。RootSignature.cpp 参照。
            struct PerObjectData { XMMATRIX mvp; XMMATRIX mdl; float effect; XMFLOAT3 _pad; XMFLOAT4 params; } objData;
            // 自由枠(effect + _pad + params)を 1 本の float[8] として扱うので詰め物が無いこと。
            static_assert(sizeof(PerObjectData) == 40 * sizeof(float),
                          "PerObjectData must be exactly 40 DWORDs (RootSignature slot0)");
            objData.mvp = XMMatrixTranspose(meshWorld * viewProj);
            objData.mdl = XMMatrixTranspose(meshWorld);
            if (terrainMat)
            {
                // ★b0 の余り 8 float を地形用に読み替える（バイトレイアウトは 1 バイトも変えない）。
                //   effect → pomHeightScale / _pad(3) → pomFadeStart,End,normalStrength /
                //   params → terrainParams(.x=1/uvScale .y=distTilingStart .z=distTilingFarScale .w=macroStrength)
                objData.effect = terrainMat->pomHeightScale;
                objData._pad   = { terrainMat->pomFadeStart, terrainMat->pomFadeEnd,
                                   terrainMat->normalStrength };
                const f32 uvS  = (terrainMat->uvScale > 1e-4f) ? terrainMat->uvScale : 1.0f;
                objData.params = { 1.0f / uvS, terrainMat->distTilingStart,
                                   terrainMat->distTilingFarScale, terrainMat->macroStrength };
            }
            else
            {
                // ★カスタムシェーダーの自由枠 8 float をまとめて転送する。
                //   _pad(3) はかつて 0 埋めだったが、今は名前付きパラメーター
                //   (resource/ShaderParams.h)が使う枠なので MeshRenderer 側の値をそのまま送る。
                //   既定シェーダーはここを読まないので、0 のままなら従来と同じ結果になる。
                std::memcpy(&objData.effect, renderer.CustomParamBase(),
                            shaderparams::kMeshFreeFloats * sizeof(f32));
            }
            m_commandList->SetPerObjectConstants(RootSignature::kSlotPerObject, 40, &objData);

            const Material* mat = mesh->GetMaterial();

            // ---- 透明（サブメッシュ単位の実効値）----
            // ★合成規則は必ず ResolveAlphaParams に一本化する（描画・影・深度・保存で共通）。
            const AlphaParams alphaP = ResolveAlphaParams(mat, renderer.alphaModeOverride,
                                                          renderer.alphaCutoffOverride, renderer.opacity);
            // opacity を下げただけのときも BLEND として描く（BuildDrawList の分類と同じ規則）。
            const bool wantBlend = (alphaP.mode == AlphaMode::Blend)
                                || (alphaP.mode == AlphaMode::Opaque && renderer.opacity < 0.999f);
            const bool wantMask  = (alphaP.mode == AlphaMode::Mask);

            // マテリアルアセット(assets/materials/*.dxmat)割当があれば最優先で解決する。
            // 優先度: materialAsset > overrideXxxTexture(テクスチャ個別上書き) > モデル焼き込み Material。
            const MaterialAssetManager::Entry* matAsset = nullptr;
            if (renderer.HasMaterialAsset(mi))
            {
                const MaterialAssetManager::Entry* loaded = m_materialAssetManager->GetOrLoad(
                    renderer.MaterialAssetOf(mi), nativeCmdList);
                if (loaded && loaded->valid) matAsset = loaded;
            }

            // PBR テクスチャ SRV ブロックをバインド。インスタンス単位のテクスチャ上書き
            // (D&Dでのマテリアル割当、MeshRenderer::overrideAlbedoTexture 等)があれば
            // 専用ブロックを優先する(mat は同一モデルの全インスタンスで共有されるため直接は触らない)。
            u32 overrideBlock = EnsureMaterialOverrideSrv(e, mi, renderer, mat, nativeCmdList);
            D3D12_GPU_DESCRIPTOR_HANDLE matSrv;
            if (terrainMat)
                matSrv = m_srvHeap->GetGpuHandle(terrainSrv);   // t0/t1=レイヤー配列, t2=スプラット
            else if (matAsset)
                matSrv = m_srvHeap->GetGpuHandle(matAsset->srvBlockStart);
            else if (overrideBlock != 0xFFFFFFFF)
                matSrv = m_srvHeap->GetGpuHandle(overrideBlock);
            else if (mat && mat->srvBlockIndex != 0xFFFFFFFF)
                matSrv = m_srvHeap->GetGpuHandle(mat->srvBlockIndex);
            else
            {
                // 単独の SRV ではなく既定の材質ブロック(5 連続)を張る。t25(height) などブロック +4 まで読まれるため。
                matSrv = m_srvHeap->GetGpuHandle(m_resourceManager->GetDefaultMaterialSrvBlock());
            }
            // 同一マテリアル連続時はディスクリプタテーブル張り替えをスキップ
            if (matSrv.ptr != lastMatSrv)
            {
                m_commandList->SetSRVTable(RootSignature::kSlotSRVTable, matSrv);
                lastMatSrv = matSrv.ptr;
            }

            // ★地形は b2（8 DWORD）をまるごと TerrainMaterial として読み替える。
            //   Terrain.hlsl の cbuffer TerrainMaterial とバイト単位で一致させること。
            if (terrainMat)
            {
                const auto* ls = m_terrainLayerSets->GetOrLoad(terrainMat->layerSetPath, nativeCmdList);
                const u32 layerCount = (ls && ls->valid) ? ls->layerCount : 1u;
                u32 flags = terrainMat->terrainMatFlags & 0xFFu;
                flags |= (layerCount & 0xFu) << 8;
                flags |= (std::min)(terrainMat->pomMaxSteps, 255u) << 16;

                struct { float heightBlendDepth; float triplanarSharpness; u32 flags; float macroScale;
                         float tile0, tile1, tile2, tile3; } tp;
                tp.heightBlendDepth   = terrainMat->heightBlendDepth;
                tp.triplanarSharpness = (terrainMat->triplanarSharpness > 0.1f)
                                      ? terrainMat->triplanarSharpness : 4.0f;
                tp.flags              = flags;
                tp.macroScale         = (terrainMat->macroScale > 1e-3f) ? terrainMat->macroScale : 90.0f;
                tp.tile0 = ls ? ls->tiling[0] : 0.35f;
                tp.tile1 = ls ? ls->tiling[1] : 0.35f;
                tp.tile2 = ls ? ls->tiling[2] : 0.35f;
                tp.tile3 = ls ? ls->tiling[3] : 0.35f;
                // ★9 本目（packedEmissive）は書かない。Terrain.hlsl の cbuffer は 8 本で
                //   終わっていて読まないため、前のドローの残留値があっても影響しない。
                nativeCmdList->SetGraphicsRoot32BitConstants(RootSignature::kSlotPBRMaterial, 8, &tp, 0);

                if (mesh != lastVbMesh || lod != lastLod)
                {
                    m_commandList->SetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                    m_commandList->SetVertexBuffer(mesh->GetVertexBuffer().GetView());
                    m_commandList->SetIndexBuffer(mesh->GetIndexBufferLod(lod).GetView());
                    lastVbMesh = mesh;
                    lastLod    = lod;
                }
                m_commandList->DrawIndexedInstanced(mesh->GetIndexCountLod(lod));
                ++m_statDraws;
                m_statTris += mesh->GetIndexCountLod(lod) / 3;
                ++m_passBucket->draws;
                m_passBucket->tris += mesh->GetIndexCountLod(lod) / 3;
                continue;
            }

            // PBR Material Constants (Slot 5)
            // ★pad はエンティティ毎の一律色ティントに使う（b2 の空き 1 DWORD に RGB888）。
            //   以前 setColor は **共有 Mesh の頂点バッファ**を塗り替えていた。Mesh は
            //   ResourceManager がモデルパス単位でキャッシュして共有するので、1 体に色を付けると
            //   **同じモデルを使うエンティティが全部その色になる**。さらにシーン読み込みは
            //   エンティティ順に塗り直すので **最後に読まれた 1 体の色が全員に残る**
            //   （色違い 3 体を保存して開くと 3 体とも同じ色。色未指定の兄弟まで染まる）。
            //   ルート定数の予算（61/64）に余裕が無いので float4 は足せない。8bit×3 で十分。
            struct { float metallic; float roughness; u32 flags; u32 packedTint;
                     float uvScaleX, uvScaleY, uvOffsetX, uvOffsetY; u32 packedEmissive; } pbrParams;
            if (matAsset)
            {
                // MeshRenderer のスカラーオーバーライドは materialAsset の係数よりさらに優先
                // (エンティティ単位の微調整用。glTF 意味論なのでテクスチャの有無に関わらず係数は常に効く)。
                pbrParams.metallic  = (renderer.overrideMetallic  >= 0.0f) ? renderer.overrideMetallic  : matAsset->data.metallic;
                pbrParams.roughness = (renderer.overrideRoughness >= 0.0f) ? renderer.overrideRoughness : matAsset->data.roughness;
                pbrParams.flags = 0;
                if (matAsset->hasNormalTex) pbrParams.flags |= 1u;
                if (matAsset->hasMRTex)     pbrParams.flags |= 2u;
                if (matAsset->hasEmissiveTex) pbrParams.flags |= kPbrFlagEmissiveTex;
                // .dxmat の aoStrength > 0 = MR(ORM) の R を AO として読む（既定 0 = 読まない）。
                // エンティティ上書き(>=0)はモデル側と同じく強度だけを差し替える。
                pbrParams.flags = PackAoFlags(pbrParams.flags,
                    (matAsset->data.aoStrength > 0.0f)
                        ? ((renderer.overrideAoStrength >= 0.0f) ? renderer.overrideAoStrength : matAsset->data.aoStrength)
                        : 0.0f);
            }
            else
            {
                // MeshRenderer のオーバーライド値を優先、なければ Material の値
                pbrParams.metallic  = (renderer.overrideMetallic  >= 0.0f) ? renderer.overrideMetallic
                                    : (mat ? mat->defaultMetallic : 0.0f);
                pbrParams.roughness = (renderer.overrideRoughness >= 0.0f) ? renderer.overrideRoughness
                                    : (mat ? mat->defaultRoughness : 0.5f);
                pbrParams.flags     = 0;
                // ★上書きテクスチャ(MeshRenderer::overrideNormalTexture /
                //   overrideMetalRoughnessTexture)も見る。EnsureMaterialOverrideSrv は既に
                //   t1/t2 を差し替えているのに、ここが Material 側しか見ていなかったので
                //   「set_texture で法線/ORM を貼っても SRV だけ差し替わりシェーダが無視する」
                //   状態だった(#26)。ブロックが確保できた時だけ立てる(確保に失敗したら
                //   t1/t2 は 3 本ブロックではないので絶対にサンプルさせない)。
                const bool ovBlockOk = (overrideBlock != 0xFFFFFFFFu);
                const bool ovNormal  = ovBlockOk &&
                    !MeshRenderer::SafeGetOverride(renderer.overrideNormalTexture, mi).empty();
                const bool ovMR      = ovBlockOk &&
                    !MeshRenderer::SafeGetOverride(renderer.overrideMetalRoughnessTexture, mi).empty();
                if (ovNormal || (mat && mat->normalMapTexture))      pbrParams.flags |= 1u;
                // ★metallic/roughness のスカラーは glTF 意味論の「係数」として扱い、
                //   MR テクスチャを殺さない(matAsset 経路と同じ規則に揃えた)。
                //   SceneSerializer が全モデルに material{metallic,roughness} を必ず書くため、
                //   旧実装では「保存し直したシーンでは ORM テクスチャが必ず死ぬ」状態だった。
                if (ovMR || (mat && mat->metalRoughnessTexture))     pbrParams.flags |= 2u;
                // ★自己発光テクスチャ。上書き（dx12_set_texture slot:"emissive"）も見る。
                //   ブロックが取れなかったときは 4 枚目が別物なので絶対に立てない。
                const bool ovEmis = ovBlockOk &&
                    !MeshRenderer::SafeGetOverride(renderer.overrideEmissiveTexture, mi).empty();
                if (ovEmis || (mat && mat->emissiveTexture)) pbrParams.flags |= kPbrFlagEmissiveTex;
                // マテリアル AO（ORM の R）。モデルが AO を持つときだけ。flags の bit1（MR 有り）が前提。
                // ★MR テクスチャを set_texture で差し替えたときは R の中身が分からない（未使用=0 の素材が普通）ので読まない。
                pbrParams.flags = PackAoFlags(pbrParams.flags,
                    ovMR ? 0.0f : ResolveAoStrength(mat, renderer.overrideAoStrength));
            }
            // 一律色ティント（未指定は白＝従来と同じ絵）
            {
                const auto q = [](f32 v) {
                    return static_cast<u32>(static_cast<int>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f));
                };
                const DirectX::XMFLOAT4 tc = renderer.hasColorTint
                                           ? renderer.colorTint
                                           : DirectX::XMFLOAT4{1.0f, 1.0f, 1.0f, 1.0f};
                pbrParams.packedTint = (q(tc.x) << 16) | (q(tc.y) << 8) | q(tc.z);
            }
            // ★透明パラメータを b2 の空きビットへ詰める（レイアウトは 1 バイトも変えない）。
            //   packedTint の上位バイトは opacity。不透明でも 255 が入る＝従来と同じ絵。
            pbrParams.flags      = PackAlphaTestFlags(pbrParams.flags, alphaP);
            pbrParams.packedTint = PackTintWithOpacity(pbrParams.packedTint, alphaP.opacity);
            // ---- 視差オクルージョン（POM）: .dxmat の height + parallaxScale > 0、かつ不透明のときだけ ----
            // ★深度は書き換えない（プリパスと一致のまま）ので、プリパスや影には何も送らない。
            //   既定（parallaxScale=0 / height 無し / 非 matAsset）は flags に 1 ビットも足さない＝従来と同じ絵。
            if (matAsset && matAsset->hasHeightTex && alphaP.mode == AlphaMode::Opaque)
                pbrParams.flags = PackParallaxFlags(pbrParams.flags, matAsset->data.parallaxScale,
                                                    matAsset->data.parallaxSteps);

            // ---- 自己発光（emissive）----
            // 優先度は metallic/roughness と同じ（MeshRenderer 上書き > materialAsset > 焼き込み Material）。
            // ★未設定なら packedEmissive = 0 ＝シェーダ側が丸ごと分岐で抜ける＝絵は変わらない。
            {
                DirectX::XMFLOAT3 baseColor = mat ? mat->emissiveColor
                                                  : DirectX::XMFLOAT3{0.0f, 0.0f, 0.0f};
                f32 baseIntensity = mat ? mat->emissiveIntensity : 0.0f;
                if (matAsset)
                {
                    baseColor = { matAsset->data.emissiveColor[0], matAsset->data.emissiveColor[1],
                                  matAsset->data.emissiveColor[2] };
                    baseIntensity = matAsset->data.emissiveIntensity;
                }
                pbrParams.packedEmissive = PackEmissive(ResolveEmissiveParams(
                    baseColor, baseIntensity,
                    renderer.overrideEmissiveColor, renderer.overrideEmissiveIntensity));
            }

            // UV 変換: 連番アニメ > UVスクロール > 恒等 の優先順（renderer/SpriteAnim.h の純関数）
            pbrParams.uvScaleX = 1.0f; pbrParams.uvScaleY = 1.0f;
            pbrParams.uvOffsetX = 0.0f; pbrParams.uvOffsetY = 0.0f;
            if (renderer.animFrames > 0)
            {
                const SpriteUvRect r = ComputeFlipbookUvEx(
                    renderer.animFrames, renderer.animFps, renderer.animCols,
                    renderer.animRow, renderer.animRows, renderer.animMode, renderer._animT);
                // セル矩形へ写す: uv' = uv * (幅,高) + (左,上)
                pbrParams.uvScaleX  = r.u1 - r.u0;
                pbrParams.uvScaleY  = r.v1 - r.v0;
                pbrParams.uvOffsetX = r.u0;
                pbrParams.uvOffsetY = r.v0;
            }
            else if (renderer.uvScrollU != 0.0f || renderer.uvScrollV != 0.0f)
            {
                // オフセットは [0,1) に折り返す（長時間再生での float 精度劣化を防ぐ。
                // サンプラーは WRAP なので見た目は連続する）
                float du = renderer.uvScrollU * renderer._animT;
                float dv = renderer.uvScrollV * renderer._animT;
                pbrParams.uvOffsetX = du - std::floor(du);
                pbrParams.uvOffsetY = dv - std::floor(dv);
            }
            // materialRemap 由来の .dxmat は uvTiling を描画時に掛ける(頂点へ焼くと共有メッシュ・材質ごとに別値にできない)。
            // 個別 materialAsset の uvTiling は従来どおり無視(既存シーンの絵は変わらない)。
            if (matAsset && renderer.animFrames <= 0 && renderer.MaterialIsRemapped(mi))
            {
                pbrParams.uvScaleX *= matAsset->data.uvTilingU;
                pbrParams.uvScaleY *= matAsset->data.uvTilingV;
            }
            // ★マテリアルグラフ（G2b）。.dxmat が graph キーを持つ材質なら、グラフの PSO とパラメータプールのレコードで描く。
            //   b2 は同じ 9 DWORD を読み替える（DWORD0 = recordBase / DWORD1 = プールの SRV 添字 / DWORD2 = graphFlags。
            //   tint / uvScaleOffset / emissive はそのまま。ForwardGraph.hlsl の cbuffer GraphMaterial）。DWORD 数は増えない。
            //   準備中（DXC + PSO 待ち）・失敗・スキンドは Resolve が false / 対象外 = 従来の代理材質（単色）で描く。
            GraphMaterialSystem::DrawParams graphDraw;
            bool useGraph = false;
            if (matAsset && !skin && m_graphMaterials && matAsset->data.IsGraph())
            {
                useGraph = m_graphMaterials->Resolve(renderer.MaterialAssetOf(mi), *matAsset,
                                                     nativeCmdList, frameIndex, depthPrepassActive, graphDraw);
                if (useGraph)
                {
                    std::memcpy(&pbrParams.metallic,  &graphDraw.recordBase,   sizeof(u32));
                    std::memcpy(&pbrParams.roughness, &graphDraw.poolSrvIndex, sizeof(u32));
                    pbrParams.flags = 0;   // graphFlags（予約）
                }
            }
            nativeCmdList->SetGraphicsRoot32BitConstants(RootSignature::kSlotPBRMaterial, 9, &pbrParams, 0);

            // ---- 拡張シェーディング（クリアコート / 異方性 / シーン / スペキュラ）→ b0 の自由枠（offset 32..39 DWORD）----
            // ★既定シェーダ（Forward / ForwardSkinned）のドローだけ。カスタムシェーダ・グラフ材質は自由枠を作者の値として読むので触らない
            //   （グラフは ClearCoat 等のピンで持つ）。拡張が無ければ 0 を書く＝上の 40 DWORD に入った作者の自由枠の値を
            //   Forward が拡張と誤読しないよう、既定シェーダでは必ず上書きする。
            if (!useGraph && !usesCustomShader && !isGrid)
            {
                const ShadingExt baseExt = (matAsset && !matAsset->data.IsGraph()) ? matAsset->data.shading
                                         : (mat ? mat->shading : ShadingExt{});
                const PackedShadingExt ext = PackShadingExt(ResolveShadingExt(baseExt, renderer.overrideShading));
                nativeCmdList->SetGraphicsRoot32BitConstants(RootSignature::kSlotPerObject, 8, ext.data(), 32);
            }

            // 透明バリアントへ切り替える（サブメッシュ単位）。PSO が無ければ従来どおり不透明で描く。
            // グラフ材質は専用 PSO（v1 は不透明のみ。半透明 / マスクは G3b）。
            if (useGraph)
            {
                if (graphDraw.pso != lastPso)
                {
                    nativeCmdList->SetPipelineState(graphDraw.pso);
                    lastPso = graphDraw.pso;
                }
            }
            else
            {
                PipelineState* want = psoSel;
                if (wantBlend && blendPso)     want = blendPso;
                else if (wantMask && maskPso)  want = maskPso;
                if (want->Get() != lastPso)
                {
                    m_commandList->SetPipelineState(*want);
                    lastPso = want->Get();
                }
            }

            // 同一メッシュ・同一LOD連続時（同モデルの複数エンティティ等）は IA バインドをスキップ
            if (mesh != lastVbMesh || lod != lastLod)
            {
                m_commandList->SetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                m_commandList->SetVertexBuffer(mesh->GetVertexBuffer().GetView());
                m_commandList->SetIndexBuffer(mesh->GetIndexBufferLod(lod).GetView());
                lastVbMesh = mesh;
                lastLod    = lod;
            }
            m_commandList->DrawIndexedInstanced(mesh->GetIndexCountLod(lod));
            ++m_statDraws;
            m_statTris += mesh->GetIndexCountLod(lod) / 3;
            ++m_passBucket->draws;
            m_passBucket->tris += mesh->GetIndexCountLod(lod) / 3;
        }
    };

    // パス1: 不透明（グリッド・パーティクル以外）＝フレーム描画リスト（ソート済み）を
    // カメラ視錐台でカリングしながら描く。リストは Render() 先頭の BuildDrawList() で構築済み。
    //
    // ★自動インスタンシング: batchKey が同じ連続ラン（= 同メッシュ・同LOD・同マテリアル）は
    //   1 回の DrawIndexedInstanced に畳む。リストは batchKey が連続するようソート済みなので
    //   ハッシュマップ無しの 1 パスで検出できる。適格外(batchKey==0)は従来の per-object 描画。
    PipelineState* instPso = !m_instancingEnabled ? nullptr
                           : depthPrepassActive   ? m_pipelineStateInstLEqual.get()
                                                  : m_pipelineStateInst.get();
    const XMMATRIX passVpT = XMMatrixTranspose(viewProj);   // cbuffer 列優先再解釈で hlsl 上は VP

    // 描画は単一スレッドなので関数ローカル static で使い回す（毎フレームの再確保を避ける）。
    static std::vector<MeshInstanceData> instScratch;

    // 水面 W1: 水パスの前後で描く範囲を分ける（m_meshPhase: 0=全部 / 1=不透明 = 半透明（sortKey 3）の手前まで / 2=半透明以降）。
    //   既定の 0 は従来と同じ [0, itemCount)。リストは sortKey 昇順にソート済みなので sortKey==3 は末尾に固まっている。
    size_t itemCount = m_drawItems.size();
    size_t firstItem = 0;
    if (m_meshPhase != 0)
    {
        size_t firstTransparent = itemCount;
        for (size_t k = 0; k < itemCount; ++k)
            if (m_drawItems[k].sortKey == 3u) { firstTransparent = k; break; }
        if (m_meshPhase == 1) itemCount = firstTransparent;
        else firstItem = firstTransparent;
    }
    for (size_t i = firstItem; i < itemCount; )
    {
        const DrawItem& head = m_drawItems[i];
        // 仮想ジオメトリ P3: VG 本体が描くエンティティのプロキシは主ビューのフォワードから外す（Sub<VgState>().skipProxies は主ビューの間だけ true）。
        //   vg の物は batchKey = 0 なので、この 1 行でバッチ区間の心配は要らない。
        if (head.vg && Sub<VgState>().skipProxies) { ++i; continue; }
        if (head.batchKey == 0 || !instPso)
        {
            XMMATRIX world = XMLoadFloat4x4(&head.world);
            if (!camFrustum.SphereVisible(XMLoadFloat3(&head.center), head.radius)) ++m_statCulled;
            else
            {
                // Hi-Z の判定結果を述語として張る。0（隠れている）なら GPU 側で描画が落ちる。
                // ★述語は「ドローが実際に走ったか」を CPU へ返さないので、m_statDraws は
                //   減らない。実際に落ちた数は perf_stats の occlusion.occluded を見ること。
                // ★インスタンシング PSO が無い経路ではバッチのアイテムもここへ来る。その場合
                //   区間先頭が引くのはバッチの合成 AABB＝実体より大きい＝保守的なので安全。
                const u32 slot = predSlotOf(i);
                if (slot != 0xFFFFFFFFu)
                {
                    nativeCmdList->SetPredication(
                        predBuf, OcclusionCullPass::PredicateOffset(slot),
                        D3D12_PREDICATION_OP_EQUAL_ZERO);
                    ++m_statPredicated;
                }
                else
                {
                    clearPredication();
                }
                drawEntity(head.e, *head.renderer, world, head.skin, head.hasNodeAnim,
                           /*isGrid*/ false, head.lod);
            }
            ++i;
            continue;
        }

        // バッチ全体の合成 AABB が隠れているときだけ述語を張る。
        // ★アイテム単位の述語をここで使ってはいけない。バッチは 1 ドローで N 体まとめて
        //   描くので、1 体ぶんの判定で落とすと同じバッチの見えている物まで消える。
        //   合成 AABB は全インスタンスを包含するので、これが隠れていれば中身も全部隠れている。
        bool batchPredicated = false;
        {
            const u32 slot = predSlotOf(i);   // 区間先頭にはバッチの合成 AABB の枠が入っている
            if (slot != 0xFFFFFFFFu)
            {
                nativeCmdList->SetPredication(
                    predBuf, OcclusionCullPass::PredicateOffset(slot),
                    D3D12_PREDICATION_OP_EQUAL_ZERO);
                batchPredicated = true;
            }
            else
            {
                clearPredication();
            }
        }

        // 拡張（複数サブメッシュ / 材質アセット付き）の判定。batchKey に同じ判定の成分を混ぜてあるのでバッチ内で一様。
        bool batchExt = head.renderer->meshes.size() > 1;
        for (u32 bmi = 0; !batchExt && bmi < static_cast<u32>(head.renderer->meshes.size()); ++bmi)
            batchExt = head.renderer->HasMaterialAsset(bmi);

        // 同一 batchKey のランのうち「見えている物」だけインスタンスへ積む
        instScratch.clear();
        size_t j = i;
        for (; j < itemCount && m_drawItems[j].batchKey == head.batchKey; ++j)
        {
            XMMATRIX w = XMLoadFloat4x4(&m_drawItems[j].world);
            if (!camFrustum.SphereVisible(XMLoadFloat3(&m_drawItems[j].center), m_drawItems[j].radius)) { ++m_statCulled; continue; }
            XMMATRIX t = XMMatrixTranspose(w);
            MeshInstanceData d;
            XMStoreFloat4(&d.r0, t.r[0]);
            XMStoreFloat4(&d.r1, t.r[1]);
            XMStoreFloat4(&d.r2, t.r[2]);
            // ★エンティティ毎の一律色ティントを per-instance 色として渡す。
            //   以前は白固定で「非インスタンシング経路と同じ＝頂点色のみ」だった。
            //   これは色を**共有 Mesh の頂点バッファへ焼いていた**時代の前提で、
            //   焼くのをやめた今は白のままだと**インスタンス化された物だけ色が付かない**。
            //   バッチ鍵に colorTint は混ぜない（per-instance なので混ぜる必要が無く、
            //   混ぜると色違いというだけでバッチが割れて描画数が増える）。
            {
                const MeshRenderer* mrI = m_drawItems[j].renderer;
                // 拡張はティントを b2.packedTint で掛ける（鍵に混ぜてある）ので per-instance 色は白。
                d.color = (!batchExt && mrI && mrI->hasColorTint) ? mrI->colorTint
                                                                  : DirectX::XMFLOAT4{1.0f, 1.0f, 1.0f, 1.0f};
            }
            instScratch.push_back(d);
        }

        const u32 n = static_cast<u32>(instScratch.size());
        if (n == 0) { i = j; continue; }

        if (m_instanceCursor + n > kMaxInstances)
        {
            // リング溢れ: 見た目を保つため従来経路で描き切る（起きたら kMaxInstances を上げる）
            for (size_t k = i; k < j; ++k)
            {
                const DrawItem& it = m_drawItems[k];
                XMMATRIX w = XMLoadFloat4x4(&it.world);
                if (!camFrustum.SphereVisible(XMLoadFloat3(&it.center), it.radius)) continue;
                drawEntity(it.e, *it.renderer, w, it.skin, it.hasNodeAnim, false, it.lod);
            }
            i = j;
            continue;
        }

        const u32 base = m_instanceCursor;
        std::memcpy(m_instanceMapped[frameIndex] + static_cast<size_t>(base) * sizeof(MeshInstanceData),
                    instScratch.data(), static_cast<size_t>(n) * sizeof(MeshInstanceData));
        m_instanceCursor += n;

        // ---- バッチの描画（サブメッシュごとに 1 ドロー × n インスタンス）----
        //   バッチ内は batchKey で「全サブメッシュのポインタ・材質アセットのパス・透明パラメータ・PBR 上書き」が同一なので、
        //   先頭の 1 体で材質を解決すれば全体に正しい。サブメッシュごとの解決は 1 体ずつの経路（drawEntity）と同じ規則。
        const MeshRenderer& r = *head.renderer;
        const u32 subCount = static_cast<u32>(r.meshes.size());
        m_commandList->SetPerObjectConstants(RootSignature::kSlotPerObject, 16, &passVpT);

        D3D12_VERTEX_BUFFER_VIEW iv = m_instanceVbView[frameIndex];
        iv.BufferLocation += static_cast<u64>(base) * sizeof(MeshInstanceData);
        iv.SizeInBytes     = n * sizeof(MeshInstanceData);
        nativeCmdList->IASetVertexBuffers(1, 1, &iv);                                   // slot1

        for (u32 mi = 0; mi < subCount; ++mi)
        {
            const Mesh*     mesh = r.meshes[mi];
            const Material* mat  = mesh->GetMaterial();
            // ★batchKey にメッシュポインタと透明パラメータが入っている＝バッチ内で実効値は同一。
            const AlphaParams alphaP = ResolveAlphaParams(mat, r.alphaModeOverride, r.alphaCutoffOverride, r.opacity);

            const MaterialAssetManager::Entry* matAsset = nullptr;
            if (batchExt && m_materialAssetManager && r.HasMaterialAsset(mi))
            {
                const MaterialAssetManager::Entry* loaded = m_materialAssetManager->GetOrLoad(
                    r.MaterialAssetOf(mi), nativeCmdList);
                if (loaded && loaded->valid) matAsset = loaded;
            }

            D3D12_GPU_DESCRIPTOR_HANDLE matSrv;
            if (matAsset)
                matSrv = m_srvHeap->GetGpuHandle(matAsset->srvBlockStart);
            else if (mat && mat->srvBlockIndex != 0xFFFFFFFF)
                matSrv = m_srvHeap->GetGpuHandle(mat->srvBlockIndex);
            else
            {
                // 単独の SRV ではなく既定の材質ブロック(5 連続)を張る。t25(height) などブロック +4 まで読まれるため。
                matSrv = m_srvHeap->GetGpuHandle(m_resourceManager->GetDefaultMaterialSrvBlock());
            }
            if (matSrv.ptr != lastMatSrv)
            {
                m_commandList->SetSRVTable(RootSignature::kSlotSRVTable, matSrv);
                lastMatSrv = matSrv.ptr;
            }

            struct { float metallic; float roughness; u32 flags; u32 packedTint;
                     float uvScaleX, uvScaleY, uvOffsetX, uvOffsetY; u32 packedEmissive; } pbrParams;
            if (matAsset)
            {
                // drawEntity の matAsset 経路と同じ規則（テクスチャ上書きはバッチ対象外なので上書き分岐は無い）
                pbrParams.metallic  = (r.overrideMetallic  >= 0.0f) ? r.overrideMetallic  : matAsset->data.metallic;
                pbrParams.roughness = (r.overrideRoughness >= 0.0f) ? r.overrideRoughness : matAsset->data.roughness;
                pbrParams.flags = 0;
                if (matAsset->hasNormalTex)   pbrParams.flags |= 1u;
                if (matAsset->hasMRTex)       pbrParams.flags |= 2u;
                if (matAsset->hasEmissiveTex) pbrParams.flags |= kPbrFlagEmissiveTex;
                pbrParams.flags = PackAoFlags(pbrParams.flags,
                    (matAsset->data.aoStrength > 0.0f)
                        ? ((r.overrideAoStrength >= 0.0f) ? r.overrideAoStrength : matAsset->data.aoStrength)
                        : 0.0f);
            }
            else
            {
                pbrParams.metallic  = (r.overrideMetallic  >= 0.0f) ? r.overrideMetallic
                                                                    : (mat ? mat->defaultMetallic : 0.0f);
                pbrParams.roughness = (r.overrideRoughness >= 0.0f) ? r.overrideRoughness
                                                                    : (mat ? mat->defaultRoughness : 0.5f);
                pbrParams.flags = 0;
                if (mat && mat->normalMapTexture)      pbrParams.flags |= 1u;
                // ★metallic/roughness のスカラーは glTF 意味論の「係数」＝ MR テクスチャを殺さない
                //   （非インスタンス経路 / matAsset 経路と同じ規則。#26 で揃えた）
                if (mat && mat->metalRoughnessTexture) pbrParams.flags |= 2u;
                if (mat && mat->emissiveTexture)       pbrParams.flags |= kPbrFlagEmissiveTex;
                pbrParams.flags = PackAoFlags(pbrParams.flags, ResolveAoStrength(mat, r.overrideAoStrength));
            }
            if (batchExt)
            {
                // 拡張: 1 体ずつの経路と同じ packedTint（色はバッチ内一様 = 鍵に混ぜてある）。icolor は白。
                const auto q = [](f32 v) {
                    return static_cast<u32>(static_cast<int>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f));
                };
                const DirectX::XMFLOAT4 tc = r.hasColorTint ? r.colorTint : DirectX::XMFLOAT4{1.0f, 1.0f, 1.0f, 1.0f};
                pbrParams.packedTint = (q(tc.x) << 16) | (q(tc.y) << 8) | q(tc.z);
            }
            else
            {
                // ★インスタンス経路の色は per-instance 頂点ストリーム（inst.color）で掛かるのでここは白。
                //   b0 も同様に 16 DWORD しか書かないので、この経路では b0 の 16 番以降を読んではいけない。
                pbrParams.packedTint = 0x00FFFFFFu;
            }
            // 透明パラメータ（インスタンス経路は MASK のみ。BLEND は sortKey=3 でバッチ対象外）。
            pbrParams.flags      = PackAlphaTestFlags(pbrParams.flags, alphaP);
            pbrParams.packedTint = PackTintWithOpacity(pbrParams.packedTint, alphaP.opacity);
            if (matAsset && matAsset->hasHeightTex && alphaP.mode == AlphaMode::Opaque)
                pbrParams.flags = PackParallaxFlags(pbrParams.flags, matAsset->data.parallaxScale,
                                                    matAsset->data.parallaxSteps);
            pbrParams.uvScaleX = 1.0f; pbrParams.uvScaleY = 1.0f;
            pbrParams.uvOffsetX = 0.0f; pbrParams.uvOffsetY = 0.0f;
            // materialRemap 由来の .dxmat は uvTiling を描画時に掛ける（drawEntity と同じ。animFrames==0 はバッチ条件）
            if (matAsset && r.MaterialIsRemapped(mi))
            {
                pbrParams.uvScaleX *= matAsset->data.uvTilingU;
                pbrParams.uvScaleY *= matAsset->data.uvTilingV;
            }
            // 自己発光（バッチ内は batchKey で同値が保証されているので先頭の値でよい）
            {
                DirectX::XMFLOAT3 baseColor = mat ? mat->emissiveColor : DirectX::XMFLOAT3{0.0f, 0.0f, 0.0f};
                f32 baseIntensity = mat ? mat->emissiveIntensity : 0.0f;
                if (matAsset)
                {
                    baseColor = { matAsset->data.emissiveColor[0], matAsset->data.emissiveColor[1],
                                  matAsset->data.emissiveColor[2] };
                    baseIntensity = matAsset->data.emissiveIntensity;
                }
                pbrParams.packedEmissive = PackEmissive(ResolveEmissiveParams(
                    baseColor, baseIntensity, r.overrideEmissiveColor, r.overrideEmissiveIntensity));
            }

            // ---- マテリアルグラフ（G2b）のインスタンス描画 ----
            //   インスタンス版 PSO（VSMainInstanced）が揃っているときだけ。準備中 / 失敗 / インスタンス PSO 無しは
            //   Resolve が false か psoInst == null = 1 体ずつの経路と同じ代理材質（単色）で描く。
            GraphMaterialSystem::DrawParams graphDraw;
            bool useGraph = false;
            if (matAsset && m_graphMaterials && matAsset->data.IsGraph())
            {
                useGraph = m_graphMaterials->Resolve(r.MaterialAssetOf(mi), *matAsset,
                                                     nativeCmdList, frameIndex, depthPrepassActive, graphDraw)
                           && graphDraw.psoInst != nullptr;
                if (useGraph)
                {
                    std::memcpy(&pbrParams.metallic,  &graphDraw.recordBase,   sizeof(u32));
                    std::memcpy(&pbrParams.roughness, &graphDraw.poolSrvIndex, sizeof(u32));
                    pbrParams.flags = 0;   // graphFlags（予約）
                }
            }
            nativeCmdList->SetGraphicsRoot32BitConstants(RootSignature::kSlotPBRMaterial, 9, &pbrParams, 0);

            ID3D12PipelineState* wantPso = nullptr;
            if (useGraph)
            {
                // PS の ObjectParameter（b0 の自由枠）を 1 体ずつの経路と同じ位置に送る。先頭 16 DWORD = transpose(viewProj)。
                struct { XMMATRIX vpT; XMMATRIX unusedModel; f32 custom[shaderparams::kMeshFreeFloats]; } gb0;
                static_assert(sizeof(gb0) == 40 * sizeof(f32), "b0 は 40 DWORD");
                gb0.vpT = passVpT;
                gb0.unusedModel = XMMatrixIdentity();
                std::memcpy(gb0.custom, r.CustomParamBase(), sizeof(gb0.custom));
                m_commandList->SetPerObjectConstants(RootSignature::kSlotPerObject, 40, &gb0);
                wantPso = graphDraw.psoInst;
            }
            else
            {
                // 拡張シェーディング（b0 の自由枠 = offset 32..39 DWORD。この経路は先頭 16 DWORD しか書かないので必ず書く）。
                //   バッチ内は batchKey（メッシュ = 材質と、拡張の上書きのハッシュ）で同値が保証されている。
                {
                    const ShadingExt baseExt = (matAsset && !matAsset->data.IsGraph()) ? matAsset->data.shading
                                             : (mat ? mat->shading : ShadingExt{});
                    const PackedShadingExt ext = PackShadingExt(ResolveShadingExt(baseExt, r.overrideShading));
                    nativeCmdList->SetGraphicsRoot32BitConstants(RootSignature::kSlotPerObject, 8, ext.data(), 32);
                }
                PipelineState* batchPso = instPso;
                if (alphaP.mode == AlphaMode::Mask)
                {
                    PipelineState* mp = depthPrepassActive ? m_pipelineStateInstMaskLEqual.get()
                                                           : m_pipelineStateInstMask.get();
                    if (mp && mp->Get()) batchPso = mp;
                }
                wantPso = batchPso->Get();
            }
            if (wantPso != lastPso)
            {
                nativeCmdList->SetPipelineState(wantPso);
                lastPso = wantPso;
            }

            m_commandList->SetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            m_commandList->SetVertexBuffer(mesh->GetVertexBuffer().GetView());              // slot0
            m_commandList->SetIndexBuffer(mesh->GetIndexBufferLod(head.lod).GetView());
            lastVbMesh = mesh;
            lastLod    = head.lod;

            const u32 idx = mesh->GetIndexCountLod(head.lod);
            m_commandList->DrawIndexedInstanced(idx, n);
            ++m_statDraws;
            m_statTris += idx / 3 * n;
            ++m_passBucket->draws;
            m_passBucket->tris += idx / 3 * n;
        }
        // ★実際にドローを発行したときだけ数える。区間を訪れた回数を数えると、
        //   視錐台で全部落ちた区間まで「述語を張った」ことになって数字が嘘になる。
        if (batchPredicated) ++m_statPredicated;

        i = j;
    }

    // ★不透明パスはここで終わり。以降（グリッド / 半透明 / パーティクル / スプライト /
    //   ImGui / ギズモ）は Hi-Z の判定対象ではないので、述語を必ず解除する。
    //   張りっぱなしにすると「エディタ UI が丸ごと消える」という分かりにくい壊れ方をする。
    clearPredication();

    // GPU 駆動のインスタンス群（4-3）: DrawItem へ展開しなかった群を GPU カリング → ExecuteIndirect で描く。水パスの後（phase 2）は不透明を描かない。
    // ★上のループの「直前と同じなら張り直さない」キャッシュ（lastPso など）は、群の描画が PSO / VB を替えるので無効化する。
    if (m_meshPhase != 2 && !Sub<GpuInstState>().frame.empty())
    {
        GpuInstDrawMain(nativeCmdList, frameIndex, viewProj, depthPrepassActive);
        lastPso = nullptr; lastMatSrv = ~0ull; lastVbMesh = nullptr; lastLod = ~0u;
    }

    // 植生 F1: 不透明の植生を ExecuteIndirect で描く（グリッド / パーティクルより前）。FoliageLayer が無ければ何もしない。
    // ★上のループの「直前と同じなら張り直さない」キャッシュ（lastPso など）は、植生が PSO / VB を替えるので無効化する。
    if (m_meshPhase != 2 && m_foliage && FoliageActive())   // 水パスの後（phase 2）は描かない: 植生は水の前（phase 1）に描き終えている
    {
        FoliageDrawMain(nativeCmdList, viewProj, depthPrepassActive);
        lastPso = nullptr; lastMatSrv = ~0ull; lastVbMesh = nullptr; lastLod = ~0u;
    }

    // パス2: エディタ用グリッド。線だけを後描きする（ForwardGrid 側で線以外 alpha=0）。
    // 床全体へ半透明の膜を被せず、グリッド表示だけ維持する。
    // グリッドは描画リスト対象外なので従来どおり registry を直接走査（エディタのみ・少数）。
    // ★gizmos:false のスクショ中はグリッドも描かない（エディタ専用のデバッグ描画なので）。
    if (m_meshPhase != 1 && !isGameView && !McpHidingGizmos() && !AppAccess::EditorGridOverlayActive(*this))   // W2-RQ-C2: 後段のグリッドを描くときは旧グリッドを描かない。水パスの前（phase 1）は描かない（グリッドは半透明と同じ側 = 水の後）
    {
        for (auto [e, transform, renderer] : renderView.each())
        {
            const auto* gp = reg.try_get<GridPlane>(e);
            if (!gp || !gp->enabled) continue;
            XMMATRIX world = (transform.parent != entt::null)
                ? ComputeWorldMatrix(reg, e) : transform.GetWorldMatrix();
            drawEntity(e, renderer, world, nullptr, reg.all_of<NodeAnimationComp>(e), /*isGrid*/ true, /*lod*/ 0u);
        }
    }

    // パス3: 発光弾(Pfx) を GPU instancing で加算合成。同一メッシュ(共有)を1ドローに集約。
    // 弾が数百発でも「メッシュ種類ぶんのドロー」だけで済む（boss3 弾幕の draw 数を一定化）。
    if (m_meshPhase != 1)   // 発光弾は加算合成 = 半透明と同じ側（水の後）
    {
        std::unordered_map<const Mesh*, std::vector<MeshInstanceData>> byMesh;
        for (auto [e, transform, renderer] : renderView.each())
        {
            if (!isPfx(e)) continue;
            const auto& sc = transform.scale;
            if (sc.x * sc.x + sc.y * sc.y + sc.z * sc.z < 1e-8f) continue;   // park スキップ
            if (renderer.meshes.empty() || !renderer.meshes[0]) continue;

            XMMATRIX world = (transform.parent != entt::null)
                ? ComputeWorldMatrix(reg, e) : transform.GetWorldMatrix();
            XMMATRIX t = XMMatrixTranspose(world);
            MeshInstanceData inst;
            XMStoreFloat4(&inst.r0, t.r[0]);
            XMStoreFloat4(&inst.r1, t.r[1]);
            XMStoreFloat4(&inst.r2, t.r[2]);
            inst.color = renderer.instanceColor;
            byMesh[renderer.meshes[0]].push_back(inst);
        }

        if (!byMesh.empty())
        {
            struct InstBucket { const Mesh* mesh; u32 base; u32 count; };
            std::vector<InstBucket> buckets;
            u32 cursor = m_instanceCursor;   // メイン/プレビューで同フレームバッファを連番共有
            uint8_t* dst = m_instanceMapped[frameIndex];
            for (auto& [mesh, vec] : byMesh)
            {
                if (cursor >= kMaxInstances) break;
                u32 n = (std::min)(static_cast<u32>(vec.size()), kMaxInstances - cursor);
                if (n == 0) continue;
                memcpy(dst + static_cast<size_t>(cursor) * sizeof(MeshInstanceData),
                       vec.data(), static_cast<size_t>(n) * sizeof(MeshInstanceData));
                buckets.push_back({mesh, cursor, n});
                cursor += n;
            }
            m_instanceCursor = cursor;   // 次の RenderSceneMeshes 呼び出し（プレビュー）へ連番を引き継ぐ

            m_commandList->SetPipelineState(*m_emissivePipelineState);
            XMMATRIX vpT = XMMatrixTranspose(viewProj);   // cbuffer 列優先再解釈で hlsl 上は VP
            m_commandList->SetPerObjectConstants(RootSignature::kSlotPerObject, 16, &vpT);
            m_commandList->SetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            for (auto& b : buckets)
            {
                m_commandList->SetVertexBuffer(b.mesh->GetVertexBuffer().GetView());   // slot0
                m_commandList->SetIndexBuffer(b.mesh->GetIndexBuffer().GetView());
                D3D12_VERTEX_BUFFER_VIEW iv = m_instanceVbView[frameIndex];
                iv.BufferLocation += static_cast<u64>(b.base) * sizeof(MeshInstanceData);
                iv.SizeInBytes     = b.count * sizeof(MeshInstanceData);
                nativeCmdList->IASetVertexBuffers(1, 1, &iv);                          // slot1
                m_commandList->DrawIndexedInstanced(b.mesh->GetIndexCount(), b.count);
                ++m_statDraws;
                m_statTris += b.mesh->GetIndexCount() / 3 * b.count;
                ++m_passBucket->draws;
                m_passBucket->tris += b.mesh->GetIndexCount() / 3 * b.count;
            }
        }
    }
}

void Application::DrawWorldSprites(ID3D12GraphicsCommandList* cmd, DirectX::XMMATRIX viewProj,
                                  DirectX::XMFLOAT3 camRight, DirectX::XMFLOAT3 camUp,
                                  D3D12_CPU_DESCRIPTOR_HANDLE rtv, D3D12_CPU_DESCRIPTOR_HANDLE dsv,
                                  u32 vpX, u32 vpY, u32 vpW, u32 vpH, float time)
{
    using namespace DirectX;
    if (!m_spriteRenderer || !m_scene) return;

    auto& sreg = m_scene->GetRegistry();
    m_spriteRenderer->BeginWorldFrame();
    for (auto [e, sp] : sreg.view<const Sprite2D>().each())
    {
        // ★カスタムスプライトシェーダーはワールド空間スプライトにしか効かない
        //   （EnsureCustomSpritePso を呼ぶのがこのループの中だけ）。
        //   HUD（スクリーン空間）に割り当てても素の PSO で描かれるのに、
        //   MCP の set_sprite_shader は値を書いて ok を返すだけで実行時は何も言わなかった。
        if (!sp.worldSpace && !sp.shaderPath.empty())
        {
            static std::unordered_set<u32> warnedSprite;
            if (warnedSprite.insert(static_cast<u32>(e)).second)
                Logger::Warn("カスタムスプライトシェーダーはワールド空間スプライト専用です"
                             "（スクリーン空間では既定シェーダーで描画）: {}", sp.shaderPath);
        }
        if (!sp.worldSpace || sp.texturePath.empty()) continue;
        if (!sreg.all_of<Transform>(e)) continue;
        const std::string absPath = PathResolver::AssetsDir() + sp.texturePath;
        std::wstring wpath = PathResolver::Utf8ToWide(absPath);
        Texture* tex = m_resourceManager->GetOrLoadTexture(wpath, cmd);
        if (!tex) continue;

        WorldSpriteDesc d;
        XMStoreFloat4x4(&d.world, ComputeWorldMatrix(sreg, e));
        d.size      = sp.size;
        d.uvMin     = sp.uvMin;
        d.uvMax     = sp.uvMax;
        // フリップブック/UVスクロール（Editor 中もプレビュー再生。SpriteAnim.h の純関数）
        if (sp.animFrames > 0)
        {
            const SpriteUvRect r = ComputeFlipbookUvEx(sp.animFrames, sp.animFps, sp.animCols,
                                                       sp.animRow, sp.animRows, sp.animMode,
                                                       sp._animT);
            d.uvMin = {r.u0, r.v0}; d.uvMax = {r.u1, r.v1};
        }
        else if (sp.scrollU != 0.0f || sp.scrollV != 0.0f)
        {
            const SpriteUvRect r = ComputeScrollUv(sp.uvMin.x, sp.uvMin.y, sp.uvMax.x, sp.uvMax.y,
                                                   sp.scrollU, sp.scrollV, time);
            d.uvMin = {r.u0, r.v0}; d.uvMax = {r.u1, r.v1};
        }
        d.color     = sp.color;
        d.srvIndex  = tex->GetSrvIndex();
        d.layer     = static_cast<float>(sp.layer);
        d.billboard = sp.billboard;
        d.effect    = sp.effectValue;
        d.params    = sp.shaderParams;
        if (!sp.shaderPath.empty())
        {
            if (CustomSpritePsos* custom = EnsureCustomSpritePso(sp.shaderPath))
                d.customPso = sp.shaderAlphaBlend ? custom->blend->Get() : custom->opaque->Get();
        }
        m_spriteRenderer->SubmitWorld(d);
    }

    if (m_spriteRenderer->HasAnyWorld())
    {
        cmd->OMSetRenderTargets(1, &rtv, FALSE, &dsv);   // 深度テストのため DSV もバインド
        m_commandList->SetViewportAndScissor(vpX, vpY, vpW, vpH);
        m_commandList->SetDescriptorHeap(m_srvHeap->GetHeap());
        m_spriteRenderer->RenderWorld(cmd, viewProj, camRight, camUp, time);
    }
}

// CSM: カメラ視錐台を near→far で kNumCascades 分割し、各カスケードをライト視点へタイトフィット。
// 結果は m_cascadeViewProj[]（行優先 world*VP 用、非転置）と m_cascadeSplitsView[]（各遠端 view 深度）に格納。
// 深度専用シーン描画（CSM各カスケード/スポット影/ポイント影の各面/SSAOプリパスで共用）。
// RTVなし/DSVのみを前提に、Transform+MeshRenderer を全走査して viewProj で変換し描画する。
// GridPlane・park済み(scale≈0)・発光弾(Pfx*)は除外（元のシャドウパスのフィルタをそのまま踏襲）。
void Application::RenderDepthOnlyScene(DirectX::XMMATRIX viewProj, PipelineState& staticPSO,
                                       PipelineState& skinnedPSO, bool updateSkinning, u32 frameIndex,
                                       u32 lodBias, PipelineState* instPSO,
                                       const PrepassParams* prepass,
                                       bool skipRtCovered,
                                       f32 cascadeTexelWorld,
                                       const Application::DepthMaskPsos* maskPsos)
{
    using namespace DirectX;

    auto& reg = m_scene->GetRegistry();

    // 速度モード（PrepassMode::DepthVelocityGBuffer）。b0 のレイアウトが変わり、
    // インスタンシング経路は slot2 に前フレームワールドを積み、スキンドは t12 に前ボーンを張る。
    const bool velocityMode = prepass && prepass->mode == PrepassMode::DepthVelocityGBuffer;
    const XMMATRIX prevViewProj = velocityMode ? XMLoadFloat4x4(&prepass->prevViewProj)
                                               : XMMatrixIdentity();
    const XMFLOAT2 jitterNdc = prepass ? prepass->jitterNdc : XMFLOAT2{0.0f, 0.0f};
    const bool skipTransparent = prepass && prepass->skipTransparent;
    const bool shadowPass = (prepass == nullptr);   // 影マップ（CSM / スポット / ポイント）の呼び出し
    PipelineState* const instPsoForGpu = instPSO;   // GPU 駆動のインスタンス群（4-3）は専用の前フレームストリームを持つので、前ワールド VB の有無に依らない
    // ★FU-E-23: 速度パスを個別ドローへ落とさない。フォワードは同じ物を自動インスタンシングで描くので、
    //   ここだけ個別ドロー（world*viewProj を CPU で畳んだ MVP）にするとクリップ Z がずれ、LESS_EQUAL で大きな面が欠ける。
    //   前ワールド VB が無ければここで確保する（呼び出し側が先に確保済みなら何もしない）。
    if (velocityMode) EnsureInstancePrevBuffer();
    // （EnsureInstancePrevBuffer は確保に失敗すると例外を投げる。ここの null チェックは未確保の保険）
    if (velocityMode && !m_instancePrevMapped[frameIndex]) instPSO = nullptr;

    // 速度+G-Buffer パスの b0。静的/スキンドは 40 DWORD（ルート定数の上限ぴったり）、
    // インスタンシングは 36 DWORD（法線はインスタンスデータから取れるので行列を送らない）。
    // ★ 静的/スキンド版で prevMvp の z 列を送っていないのは、そこで浮いた 4 DWORD を
    //   法線行列(3x3=9)に回すため。prevClip は x/y/w しか使わないので情報は落ちていない。
    struct VelocityObjCB
    {
        XMMATRIX mvpJ;                        // 16  transpose(world * viewProjJittered)
        XMFLOAT4 prevC0, prevC1, prevC3;      // 12  transpose(prevWorld*prevVP) の row0/1/3
        XMFLOAT3 nrm0; float jitterX;         //  4  transpose(world).row0.xyz
        XMFLOAT3 nrm1; float jitterY;         //  4
        XMFLOAT3 nrm2; float matPacked;       //  4  round(rough*255)+round(metal*255)*256
    };
    static constexpr u32 kVelocityObjNum32 = 40;
    static_assert(sizeof(VelocityObjCB) == kVelocityObjNum32 * sizeof(float),
                  "VelocityObjCB は shaders/velocity/VelocityPrepass{,Skinned}.hlsl の cbuffer と一致させること");

    struct VelocityInstObjCB { XMMATRIX vpJ; XMMATRIX prevVp; XMFLOAT2 jitter; float matPacked; float pad; };
    static constexpr u32 kVelocityInstObjNum32 = 36;
    static_assert(sizeof(VelocityInstObjCB) == kVelocityInstObjNum32 * sizeof(float),
                  "VelocityInstObjCB は shaders/velocity/VelocityPrepassInstanced.hlsl と一致させること");

    // b0 の 1 float に roughness/metallic を詰める（ScreenSpaceCommon.hlsli の SS_UnpackMaterial と対）。
    auto packMaterial = [](float roughness, float metallic) -> float
    {
        const float r = std::round(std::clamp(roughness, 0.0f, 1.0f) * 255.0f);
        const float m = std::round(std::clamp(metallic,  0.0f, 1.0f) * 255.0f);
        return r + m * 256.0f;
    };
    // transpose(world) の row0/1/2 の xyz を取り出す（= world 3x3 の列）。
    // forward の mul(normal, (float3x3)model) と同じ値になる並び。
    auto fillNormalRows = [](VelocityObjCB& c, const XMMATRIX& worldT)
    {
        XMFLOAT4 r0, r1, r2;
        XMStoreFloat4(&r0, worldT.r[0]);
        XMStoreFloat4(&r1, worldT.r[1]);
        XMStoreFloat4(&r2, worldT.r[2]);
        c.nrm0 = {r0.x, r0.y, r0.z};
        c.nrm1 = {r1.x, r1.y, r1.z};
        c.nrm2 = {r2.x, r2.y, r2.z};
    };
    // transpose(prevMvp) の row0/1/3（= prevMvp の col0/1/3）。row2(z) は prevClip で使わない。
    auto fillPrevCols = [](VelocityObjCB& c, const XMMATRIX& prevMvpT)
    {
        XMStoreFloat4(&c.prevC0, prevMvpT.r[0]);
        XMStoreFloat4(&c.prevC1, prevMvpT.r[1]);
        XMStoreFloat4(&c.prevC3, prevMvpT.r[3]);
    };
    // G-Buffer に書く roughness/metallic。RenderSceneMeshes の PBR ルート定数と同じ優先順
    // （materialAsset > MeshRenderer のスカラー上書き > モデル焼き込み Material）。
    // v1 では metalRoughness テクスチャは読まない（プリパスで t0-t2 を毎ドロー貼らないため）。
    auto resolvePbr = [&](const MeshRenderer& r, const Mesh* m, u32 mi, float& rough, float& metal)
    {
        const Material* mat = m ? m->GetMaterial() : nullptr;
        float baseM = mat ? mat->defaultMetallic  : 0.0f;
        float baseR = mat ? mat->defaultRoughness : 0.5f;
        // ★MR テクスチャがあるなら、スカラーは「係数」（フォワードは tex × 係数）。係数だけを書くと
        //   glTF 既定の metallicFactor=1 や Specular→ORM（係数 1）のモデルが G-Buffer 上で全部金属・
        //   粗さ最大になり、SSR / SSGI / RT 反射が街全体を金属として扱っていた（Bistro、2026-10-14）。
        //   テクスチャを毎ドロー貼らずに済むよう、読み込み時に求めた G/B の平均を掛ける。
        if (mat && mat->metalRoughnessTexture
            && MeshRenderer::SafeGetOverride(r.overrideMetalRoughnessTexture, mi).empty())
        {
            baseM *= mat->metalRoughnessTexture->AverageB();
            baseR *= mat->metalRoughnessTexture->AverageG();
        }
        if (m_materialAssetManager && r.HasMaterialAsset(mi))
        {
            const MaterialAssetManager::Entry* loaded = m_materialAssetManager->GetOrLoad(
                r.MaterialAssetOf(mi), m_commandList->GetNative());
            if (loaded && loaded->valid) { baseM = loaded->data.metallic; baseR = loaded->data.roughness; }
        }
        metal = (r.overrideMetallic  >= 0.0f) ? r.overrideMetallic  : baseM;
        rough = (r.overrideRoughness >= 0.0f) ? r.overrideRoughness : baseR;
        rough = (std::max)(rough, 0.04f);   // Forward.hlsl:179 と同じ下限
    };

    // このパスの視錐台（ライト/カメラ視点）で描画リストを球カリングする。
    // CSM はタイトフィット正射 + DepthClipEnable=TRUE のため、落とすのは
    // 「現状でもラスタライザにクリップされている範囲」だけ＝影の見た目は不変。
    // W1-C6 pancaking: Epic の動的 CSM（影 PSO が DepthClipEnable=FALSE）のカスケードでは、光に近い側の遮蔽物を near 面で落とさない。
    //   近いだけで箱の外の物も z=0 に潰れて影を落とす。それ以外（旧経路・スポット・ポイント・プリパス）は従来どおり 6 面で判定する。
    // W2-C5: CSM の静的層。静的層の描き直し（StaticOnly。片の錐台で caster を絞る）と、動的 CSM から静的な物を外す（ExcludeStatic）。
    //   キャッシュが無い / 指示が無い（既定）ときは何も変わらない。
    const CsmStaticCache* const csmc = (shadowPass && m_backendExt && m_backendExt->csmCache) ? m_backendExt->csmCache.get() : nullptr;
    using CsmFilter = CsmStaticCache::PassOverride::Filter;
    const CsmFilter csmFilter = csmc ? csmc->Override().filter : CsmFilter::All;
    const std::vector<u8>* const csmFlags = csmc ? &csmc->StaticFlags() : nullptr;
    const auto csmSkip = [&](size_t idx) -> bool
    {
        if (csmFilter == CsmFilter::All) return false;
        const bool st = csmFlags && idx < csmFlags->size() && (*csmFlags)[idx] != 0;
        return csmFilter == CsmFilter::StaticOnly ? !st : st;
    };
    Frustum frustum = Frustum::FromViewProj((csmc && csmc->Override().hasCull) ? XMLoadFloat4x4(&csmc->Override().cullViewProj) : viewProj);
    if (shadowPass && cascadeTexelWorld > 0.0f && m_backendExt && m_backendExt->epicCsm.active && m_backendExt->epicCsm.psosValid && m_backendExt->epicCsm.pancake)
        epiccsm::DropNearPlane(frustum);

    // ★このパスで使う LOD。カメラ距離で決まる item.lod に加えて、
    //   「シャドウマップ上で何テクセルを占めるか」でも粗くする。
    //   遠カスケードはスライス錐台の外接球にフィットする都合で 1 テクセルが 20cm 級になり、
    //   半径 5m の物でも 40 テクセル幅しかない。そこへフル解像度のメッシュを投げると
    //   1 テクセルあたり数トライアングルになる（実測: stress_5000 で影が GPU の 45%）。
    //   ★max を取るので、現在より細かい LOD になることは無い。1 テクセルが 3cm の
    //     cascade0 では tl が常に 0 側に出るので近景の絵は変わらない。
    // 検証用: DX12_SHADOW_LOD0=1 で影マップの通常メッシュを LOD0（フル解像度）で描く（VG の影の正解を作るため。既定は従来どおり）
    static const bool kShadowLod0 = [] { char b[4]{}; size_t n = 0; return ::getenv_s(&n, b, sizeof(b), "DX12_SHADOW_LOD0") == 0 && n > 0 && b[0] == '1'; }();
    const auto passLod = [&](const DrawItem& it) -> u32
    {
        if (kShadowLod0 && shadowPass) return 0u;
        u32 lod = it.lod + lodBias;
        if (cascadeTexelWorld > 0.0f)
        {
            const f32 texels = 2.0f * it.radius / cascadeTexelWorld;   // 影マップ上の直径
            const u32 tl = (texels <  32.0f) ? 4u
                         : (texels <  96.0f) ? 3u
                         : (texels < 288.0f) ? 2u
                         : (texels < 864.0f) ? 1u : 0u;
            lod = (std::max)(lod, tl);
        }
        return lod;
    };

    ID3D12PipelineState* lastPso    = nullptr;
    const Mesh*          lastVbMesh = nullptr;
    u32                  lastLod    = ~0u;

    // ---- アルファクリップ(MASK)を深度パスでも抜く ----------------------------
    // ★これが無いと「葉は抜けているのに影は板」「プリパスが葉の隙間に深度を書いて
    //   その裏が真っ黒」になる。フォワードと同じ SRV・同じ cutoff・同じ UV を読ませること。
    // 速度+G-Buffer モード（velocityMode）も同じ（呼び出し側が速度パス用の PSO を渡す）。
    const bool maskEnabled = (maskPsos != nullptr);
    auto resolveAlphaOf = [&](const MeshRenderer& r, const Mesh* m) -> AlphaParams
    {
        return ResolveAlphaParams(m ? m->GetMaterial() : nullptr, r.alphaModeOverride,
                                  r.alphaCutoffOverride, r.opacity);
    };
    // MASK 用に t0..t2 と b2 を貼る（深度パスは通常どちらも貼らないので毎回貼る）。
    auto bindMaskMaterial = [&](entt::entity e, u32 mi, const MeshRenderer& r,
                                const Mesh* m, const AlphaParams& ap)
    {
        const Material* mat = m ? m->GetMaterial() : nullptr;
        D3D12_GPU_DESCRIPTOR_HANDLE srv{};
        const MaterialAssetManager::Entry* matAsset = nullptr;
        if (m_materialAssetManager && r.HasMaterialAsset(mi))
        {
            const auto* loaded = m_materialAssetManager->GetOrLoad(
                r.MaterialAssetOf(mi), m_commandList->GetNative());
            if (loaded && loaded->valid) matAsset = loaded;
        }
        const u32 ovBlock = EnsureMaterialOverrideSrv(e, mi, r, mat, m_commandList->GetNative());
        if (matAsset)                                   srv = m_srvHeap->GetGpuHandle(matAsset->srvBlockStart);
        else if (ovBlock != 0xFFFFFFFFu)                srv = m_srvHeap->GetGpuHandle(ovBlock);
        else if (mat && mat->srvBlockIndex != 0xFFFFFFFFu) srv = m_srvHeap->GetGpuHandle(mat->srvBlockIndex);
        else
        {
            // 単独の SRV ではなく既定の材質ブロック(5 連続)を張る。t25(height) などブロック +4 まで読まれるため。
                srv = m_srvHeap->GetGpuHandle(m_resourceManager->GetDefaultMaterialSrvBlock());
        }
        m_commandList->SetSRVTable(RootSignature::kSlotSRVTable, srv);

        struct { float metallic; float roughness; u32 flags; u32 packedTint;
                 float uvScaleX, uvScaleY, uvOffsetX, uvOffsetY; u32 packedEmissive; } cb{};
        cb.metallic = 0.0f; cb.roughness = 0.5f;
        cb.flags      = PackAlphaTestFlags(0u, ap);
        cb.packedTint = PackTintWithOpacity(0x00FFFFFFu, 1.0f);
        ComputeMeshUvScaleOffset(r, cb.uvScaleX, cb.uvScaleY, cb.uvOffsetX, cb.uvOffsetY);
        if (matAsset && r.animFrames <= 0 && r.MaterialIsRemapped(mi))   // フォワードと同じ remap 由来の uvTiling
        {
            cb.uvScaleX *= matAsset->data.uvTilingU;
            cb.uvScaleY *= matAsset->data.uvTilingV;
        }
        // 深度/影パスは自己発光を読まないが、ルート定数は残留するので 0 を明示的に書いておく。
        cb.packedEmissive = 0u;
        m_commandList->GetNative()->SetGraphicsRoot32BitConstants(
            RootSignature::kSlotPBRMaterial, 9, &cb, 0);
    };

    const size_t itemCount = m_drawItems.size();
    const XMMATRIX passVpT = XMMatrixTranspose(viewProj);   // instanced VS の b0 用
    // 描画は単一スレッドなので関数ローカル static で使い回す。
    static std::vector<MeshInstanceData>     depthInstScratch;
    static std::vector<MeshInstancePrevData> depthInstPrevScratch;
    bool instOverflow = false;   // リングが尽きたら以降このパスは従来経路のみ

    for (size_t i = 0; i < itemCount; ++i)
    {
        const DrawItem& item = m_drawItems[i];

        // 仮想ジオメトリ P3: VG 本体が描くエンティティのプロキシは主ビューの深度プリパスから外す（影パスでは Sub<VgState>().skipProxies = false）。
        if (item.vg && Sub<VgState>().skipProxies) continue;
        // 影（2026-11-10）: VG が CSM へ実ジオメトリを描くフレームは、CSM にプロキシを描かない（Sub<VgState>().shadowSkipProxies は CSM パスの間だけ）
        if (item.vg && shadowPass && Sub<VgState>().shadowSkipProxies && !VgShadowDrawsProxy(item.e, Sub<VgState>().shadowSlice)) continue;

        // 半透明（カスタムシェーダ + shaderAlphaBlend）はカメラのプリパスから除外する。
        // ＝プリパスが半透明の深度を書いてしまうと、その裏の不透明が forward の LESS_EQUAL で
        //   弾かれて「ガラス越しにクリア色が見える」（00-COORDINATION §6 B3）。
        // 影パスでは skipTransparent=false のままなので、半透明の影は従来どおり落ちる。
        // 半透明は velocity も書かない（TAA は背後の不透明の速度で再投影する＝標準的な扱い）。
        if (skipTransparent && item.sortKey == 3u) continue;

        // ★マテリアル由来の半透明(BLEND)はどの深度パスにも出さない。
        //   出すと「ガラスが真っ黒な板の影を落とす」。カスタムシェーダの shaderAlphaBlend は
        //   alphaClass=0 のままなので従来どおり影を落とす（既存シーンの非退行）。
        if (item.alphaClass == 2u) continue;

        // MeshRenderer::castShadows = false は影マップ（prepass == nullptr の呼び出し＝CSM / スポット / ポイント）に出さない。
        // カメラの深度プリパスには出す（本体は普通に描かれるので深度は要る）。
        if (shadowPass && item.renderer && !item.renderer->castShadows) continue;
        if (csmSkip(i)) continue;   // W2-C5

        // ★RT サン影が有効なとき、CSM は「DXR の TLAS に入っていないもの」だけを描く。
        //   CSM と RT で担当を排他にしておかないと、フォワードの
        //     shadow = min(csmShadow, contactShadowTex)
        //   が暗い方を採るせいで CSM のアクネ（本来明るいのに縞状に暗い）と
        //   カスケード境界の段差が残ってしまう（RT 影を入れる意味の半分がここ）。
        //   判定は必ず IsRaytracedItem()（renderer/DrawItem.h）に一本化すること。
        if (skipRtCovered && IsRaytracedItem(item, m_rtSkinnedActiveThisFrame)) continue;

        // ★自動インスタンシング: 同一 batchKey の連続ランを 1 ドローに畳む。
        //   batchKey は item.lod 込みなので、このパスの lodBias を足しても run 内は同一 LOD
        //   だった。**テクセル基準の LOD を足した今はそうではない**: batchKey に item.radius は
        //   入っていないので、同じメッシュでもワールドスケールが違えば passLod が割れる。
        //   ラン条件に passLod の一致を足さないと、先頭要素の LOD で全インスタンスを描く
        //   （＝スケールの違う物の影の形が変わる）。
        if (instPSO && m_instancingEnabled && item.batchKey != 0 && !instOverflow)
        {
            depthInstScratch.clear();
            depthInstPrevScratch.clear();
            const u32 runLod = passLod(item);
            size_t j = i;
            for (; j < itemCount && m_drawItems[j].batchKey == item.batchKey
                                 && passLod(m_drawItems[j]) == runLod; ++j)
            {
                XMMATRIX w = XMLoadFloat4x4(&m_drawItems[j].world);
                if (shadowPass && m_drawItems[j].renderer && !m_drawItems[j].renderer->castShadows) continue;   // 2 つの push_back より前（不変条件を崩さない）
                if (csmSkip(j)) continue;   // W2-C5（同上。2 つの push_back より前）
                if (!frustum.SphereVisible(XMLoadFloat3(&m_drawItems[j].center), m_drawItems[j].radius)) { ++m_statCulled; continue; }
                XMMATRIX t = XMMatrixTranspose(w);
                MeshInstanceData d;
                XMStoreFloat4(&d.r0, t.r[0]);
                XMStoreFloat4(&d.r1, t.r[1]);
                XMStoreFloat4(&d.r2, t.r[2]);
                d.color = {1.0f, 1.0f, 1.0f, 1.0f};
                // ★不変条件: depthInstScratch と depthInstPrevScratch は必ず同じ要素数・同じ順序。
                //   同じ base オフセットへ別々のストライドで memcpy し、slot1/slot2 として
                //   同じインスタンスに割り当てられるため。**この2つの push_back の間に
                //   early-continue を挟むと無言で対応がズレる**（前フレームのワールド行列が
                //   別のインスタンスに付き、そのオブジェクトだけ盛大にゴーストする）。
                depthInstScratch.push_back(d);
                if (velocityMode)
                {
                    XMMATRIX pt = XMMatrixTranspose(XMLoadFloat4x4(&m_drawItems[j].prevWorld));
                    MeshInstancePrevData p;
                    XMStoreFloat4(&p.p0, pt.r[0]);
                    XMStoreFloat4(&p.p1, pt.r[1]);
                    XMStoreFloat4(&p.p2, pt.r[2]);
                    depthInstPrevScratch.push_back(p);
                }
            }
            const u32 n = static_cast<u32>(depthInstScratch.size());
            if (n == 0) { i = j - 1; continue; }

            if (m_instanceCursor + n <= kMaxInstances)
            {
                const u32 base = m_instanceCursor;
                std::memcpy(m_instanceMapped[frameIndex] + static_cast<size_t>(base) * sizeof(MeshInstanceData),
                            depthInstScratch.data(), static_cast<size_t>(n) * sizeof(MeshInstanceData));
                if (velocityMode)
                    std::memcpy(m_instancePrevMapped[frameIndex] + static_cast<size_t>(base) * sizeof(MeshInstancePrevData),
                                depthInstPrevScratch.data(), static_cast<size_t>(n) * sizeof(MeshInstancePrevData));
                m_instanceCursor += n;

                // ---- バッチの深度描画: サブメッシュごとに 1 ドロー × n インスタンス ----
                //   材質が深度に効くのは MASK（アルファテスト）だけ。不透明サブメッシュは instPSO、MASK のサブメッシュは
                //   clip 入りの instance 版（maskPsos->inst）+ t0/b2 を貼る。batchKey に全サブメッシュのポインタ・材質アセットの
                //   パス・透明パラメータが入っているので、バッチ内の実効値は同一（先頭の 1 体で決めてよい）。
                //   ★depthInstScratch / depthInstPrevScratch は上で同数・同順に積み終えている（インスタンス VB は全サブメッシュで共用）。
                const MeshRenderer& rb = *item.renderer;
                const u32 subCount = static_cast<u32>(rb.meshes.size());
                if (!velocityMode)
                    m_commandList->SetPerObjectConstants(RootSignature::kSlotPerObject, 16, &passVpT);

                D3D12_VERTEX_BUFFER_VIEW iv = m_instanceVbView[frameIndex];
                iv.BufferLocation += static_cast<u64>(base) * sizeof(MeshInstanceData);
                iv.SizeInBytes     = n * sizeof(MeshInstanceData);
                m_commandList->GetNative()->IASetVertexBuffers(1, 1, &iv);
                if (velocityMode)
                {
                    D3D12_VERTEX_BUFFER_VIEW pv = m_instancePrevVbView[frameIndex];
                    pv.BufferLocation += static_cast<u64>(base) * sizeof(MeshInstancePrevData);
                    pv.SizeInBytes     = n * sizeof(MeshInstancePrevData);
                    m_commandList->GetNative()->IASetVertexBuffers(2, 1, &pv);
                }

                const u32 lodI = runLod;   // ラン条件で全要素が同一と保証済み
                for (u32 mi = 0; mi < subCount; ++mi)
                {
                    const Mesh* mesh = rb.meshes[mi];

                    PipelineState* usePso = instPSO;
                    if (maskEnabled && maskPsos->inst)
                    {
                        const AlphaParams ap = resolveAlphaOf(rb, mesh);
                        if (ap.mode == AlphaMode::Mask)
                        {
                            usePso = maskPsos->inst;
                            bindMaskMaterial(item.e, mi, rb, mesh, ap);
                        }
                    }
                    if (usePso->Get() != lastPso)
                    {
                        m_commandList->SetPipelineState(*usePso);
                        lastPso = usePso->Get();
                    }
                    if (velocityMode)
                    {
                        // 粗さ / 金属度はサブメッシュごと（材質が違う）。バッチ内は同一なので先頭の 1 体で決める。
                        float rough = 0.5f, metal = 0.0f;
                        resolvePbr(rb, mesh, mi, rough, metal);

                        VelocityInstObjCB vc;
                        vc.vpJ       = passVpT;                            // transpose(jittered VP)
                        vc.prevVp    = XMMatrixTranspose(prevViewProj);    // transpose(prev non-jittered VP)
                        vc.jitter    = jitterNdc;
                        vc.matPacked = packMaterial(rough, metal);
                        vc.pad       = 0.0f;
                        m_commandList->SetPerObjectConstants(RootSignature::kSlotPerObject, kVelocityInstObjNum32, &vc);
                    }

                    m_commandList->SetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                    m_commandList->SetVertexBuffer(mesh->GetVertexBuffer().GetView());
                    m_commandList->SetIndexBuffer(mesh->GetIndexBufferLod(lodI).GetView());
                    lastVbMesh = mesh;
                    lastLod    = lodI;

                    const u32 idx = mesh->GetIndexCountLod(lodI);
                    m_commandList->DrawIndexedInstanced(idx, n);
                    ++m_statDraws;
                    m_statTris += idx / 3 * n;
                    ++m_passBucket->draws;
                    m_passBucket->tris += idx / 3 * n;
                }

                i = j - 1;
                continue;
            }
            instOverflow = true;   // 以降は従来経路（見た目は同じ）
        }

        XMMATRIX world = XMLoadFloat4x4(&item.world);
        if (!frustum.SphereVisible(XMLoadFloat3(&item.center), item.radius)) { ++m_statCulled; continue; }
        const u32 lod = passLod(item);   // Mesh 側で最終LODへクランプ

        if (item.skin)
        {
            if (updateSkinning)
            {
                auto& skelAnim = reg.get<SkeletalAnimation>(item.e);
                skelAnim.skinningBuffer->Update(skelAnim.animator->GetSkinningMatrices(), frameIndex);
            }
            m_commandList->SetSRVTable(RootSignature::kSlotBonesSRV,
                m_srvHeap->GetGpuHandle(item.skin->GetSrvIndex(frameIndex)));
            if (velocityMode)
            {
                // SkinningBuffer は frameCount 枚を多重化していて毎フレーム frameIndex の
                // スロットだけを書く＝前フレームのスロットに前フレームの行列がそのまま残っている。
                // 履歴が無い初回は現フレームを前としても使う（＝速度0）。
                const u32 prevSlot = m_prevFrameIndexValid ? m_prevFrameIndex : frameIndex;
                m_commandList->SetSRVTable(RootSignature::kSlotPrevBonesSRV,
                    m_srvHeap->GetGpuHandle(item.skin->GetSrvIndex(prevSlot)));
            }
        }
        // ★PSO のバインドはサブメッシュのループの中へ移した。MASK はサブメッシュ単位で
        //   clip 入りの PSO に差し替える必要があるため（不透明サブメッシュは従来どおり）。
        PipelineState& basePso = item.skin ? skinnedPSO : staticPSO;

        const MeshRenderer& renderer = *item.renderer;
        for (u32 mi = 0; mi < static_cast<u32>(renderer.meshes.size()); ++mi)
        {
            const auto* mesh = renderer.meshes[mi];

            XMMATRIX meshWorld = world;
            if (item.hasNodeAnim && mi < static_cast<u32>(renderer.meshNodeTransforms.size()))
            {
                XMMATRIX nodeMat = XMLoadFloat4x4(&renderer.meshNodeTransforms[mi]);
                meshWorld = nodeMat * world;
            }

            if (velocityMode)
            {
                // 前フレームのメッシュワールド。ノードアニメ(meshNodeTransforms)は現在値しか
                // 持っていないので、そのメッシュの速度は「親のワールドの動き」だけの近似になる
                // （既知の制限。精密にやるなら MeshRenderer に prevMeshNodeTransforms が要る）。
                XMMATRIX prevMeshWorld = XMLoadFloat4x4(&item.prevWorld);
                if (item.hasNodeAnim && mi < static_cast<u32>(renderer.meshNodeTransforms.size()))
                    prevMeshWorld = XMLoadFloat4x4(&renderer.meshNodeTransforms[mi]) * prevMeshWorld;

                float rough = 0.5f, metal = 0.0f;
                resolvePbr(renderer, mesh, mi, rough, metal);

                VelocityObjCB vc;
                vc.mvpJ    = XMMatrixTranspose(meshWorld * viewProj);   // viewProj はジッタ込み
                fillPrevCols(vc, XMMatrixTranspose(prevMeshWorld * prevViewProj)); // 前は非ジッタ
                fillNormalRows(vc, XMMatrixTranspose(meshWorld));
                vc.jitterX   = jitterNdc.x;
                vc.jitterY   = jitterNdc.y;
                vc.matPacked = packMaterial(rough, metal);
                m_commandList->SetPerObjectConstants(RootSignature::kSlotPerObject, kVelocityObjNum32, &vc);
            }
            else
            {
                // ★深度専用パスは b0 の先頭 16 DWORD（mvp）しか読まない。
                //   ShadowPass / ShadowPassSkinned / ShadowMask / DepthPrepassSkinned は
                //   どれも `float4x4 model` を宣言はするが**一度も参照していない**
                //   （各シェーダ自身が "unused in shadow pass" と書いている）。
                //   それでも 32 DWORD = 128 バイトを毎サブメッシュ押し込み、
                //   使われない model の転置まで計算していた。
                //   ルート定数の更新はドローごとにルートシグネチャ全体のバージョンを
                //   切り替えさせるので、深度パスの per-draw コストとしては小さくない。
                //   カスケード 4 枚 + 深度プリパス + スポット影 + ポイント影(6面) に毎フレーム効く。
                //   （インスタンス経路は元から 16 DWORD しか書いていない＝こちらが揃った形）
                const XMMATRIX mvpT = XMMatrixTranspose(meshWorld * viewProj);
                m_commandList->SetPerObjectConstants(RootSignature::kSlotPerObject, 16, &mvpT);
            }

            PipelineState* usePso = &basePso;
            if (maskEnabled)
            {
                const AlphaParams ap = resolveAlphaOf(renderer, mesh);
                PipelineState* mp = item.skin ? maskPsos->skin : maskPsos->stat;
                if (ap.mode == AlphaMode::Mask && mp && mp->Get())
                {
                    usePso = mp;
                    bindMaskMaterial(item.e, mi, renderer, mesh, ap);
                }
            }
            if (usePso->Get() != lastPso)
            {
                m_commandList->SetPipelineState(*usePso);
                lastPso = usePso->Get();
            }

            if (mesh != lastVbMesh || lod != lastLod)
            {
                m_commandList->SetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                m_commandList->SetVertexBuffer(mesh->GetVertexBuffer().GetView());
                m_commandList->SetIndexBuffer(mesh->GetIndexBufferLod(lod).GetView());
                lastVbMesh = mesh;
                lastLod    = lod;
            }
            m_commandList->DrawIndexedInstanced(mesh->GetIndexCountLod(lod));
            ++m_statDraws;
            m_statTris += mesh->GetIndexCountLod(lod) / 3;
            ++m_passBucket->draws;
            m_passBucket->tris += mesh->GetIndexCountLod(lod) / 3;
        }
    }

    // GPU 駆動のインスタンス群（4-3）: DrawItem へ展開しなかった群をこのパスの視錐台で GPU カリング → ExecuteIndirect。
    // ★RT が担当するぶん（静的な不透明 = IsRaytracedItem）は CSM から外す規則を、群にも同じに適用する（skipRtCovered）。
    // W2-C5: 動いている群（moved）は動的な物として扱う。静的層の描き直し（StaticOnly）では描かず、動的 CSM が ExcludeStatic のときも描く。
    if (!Sub<GpuInstState>().frame.empty() && instPsoForGpu && !skipRtCovered)
    {
        if (csmFilter == CsmFilter::All)
            GpuInstDrawDepth(viewProj, instPsoForGpu, frameIndex, lodBias, cascadeTexelWorld, velocityMode, prevViewProj, jitterNdc);
        else
        {
            // 群が静的層にいるか = CsmStaticCache::UpdateGroups の 120 フレームのヒステリシスの結果（moved 単体では見ない）
            const bool wantStaticGroups = (csmFilter == CsmFilter::StaticOnly);
            const std::vector<u8>& gflags = csmc->StaticGroupFlags();
            std::vector<GpuInstFrameGroup> picked;
            for (size_t gi = 0; gi < Sub<GpuInstState>().frame.size(); ++gi)
            {
                const bool st = gi < gflags.size() && gflags[gi] != 0;
                if (st == wantStaticGroups) picked.push_back(Sub<GpuInstState>().frame[gi]);
            }
            if (!picked.empty())
            {
                Sub<GpuInstState>().frame.swap(picked);
                GpuInstDrawDepth(viewProj, instPsoForGpu, frameIndex, lodBias, cascadeTexelWorld, velocityMode, prevViewProj, jitterNdc);
                Sub<GpuInstState>().frame.swap(picked);
            }
        }
    }
}

// ---------------------------------------------------------------------------
// 知覚層（dx12_perceive）の ID パス。流れの全体は core/mcp/McpPerceive.h。
// ---------------------------------------------------------------------------
// ★深度プリパス（RenderDepthOnlyScene）と同じ m_drawItems を同じ LOD・同じ透明の扱いで回す:
//   ・半透明（マテリアル由来 alphaClass==2 / カスタムシェーダ sortKey==3）は【不透明の後に】描く。
//     深度テストあり・深度を書く＝「手前に見えている面」として ID を取る（JUNCTION の未完成の破片は
//     半透明の幽霊表示なので、除外すると肝心の対象が 0 画素になる）。includeTransparent:false なら
//     深度プリパスと同じく描かない
//   ・MASK（アルファクリップ）は同じ SRV・同じ cutoff・同じ UV で抜く（bindMaskMaterial と同じ優先順）
//   ・スキンドは同じフレームのボーン SRV、ノードアニメはサブメッシュの姿勢を掛ける
//   ・インスタンシングはしない（ID をドローごとに変えるため。要求時だけなので 1 体 1 ドローで足りる）
// ★呼ばれるのは Pending のフレームだけ。それ以外では 1 命令も積まない（＝最終画は変わらない）。
void Application::RecordPerceptionIds(ID3D12GraphicsCommandList* cmd, ID3D12Resource* backBuffer,
                                      D3D12_CPU_DESCRIPTOR_HANDLE rtv, u32 vpX, u32 vpY, u32 vpW, u32 vpH,
                                      u32 frameIndex)
{
    if (!Sub<McpJobState>().perceive || Sub<McpJobState>().perceive->phase != McpPerceiveJob::Phase::Pending) return;
    if (!cmd || !backBuffer || !m_perceptionPass || !m_scene || !m_camera) return;
    using namespace DirectX;
    McpPerceiveJob& job = *Sub<McpJobState>().perceive;
    const auto t0 = std::chrono::high_resolution_clock::now();

    auto fail = [&](const std::string& why)
    {
        FailMcp(Sub<McpIoState>().bridge.get(), job.reply, McpErr::Internal, "perceive: " + why);
        job.reply = {};
        EndPerception();
    };

    // ---- 解析解像度（既定 = 表示矩形。片方だけならアスペクトを保って決める）----
    u32 w = job.width, h = job.height;
    if (vpW == 0 || vpH == 0) { fail("viewport rect is empty"); return; }
    if (w == 0 && h == 0)  { w = vpW; h = vpH; }
    else if (h == 0)       h = (std::max)(1u, static_cast<u32>(std::lround(static_cast<double>(w) * vpH / vpW)));
    else if (w == 0)       w = (std::max)(1u, static_cast<u32>(std::lround(static_cast<double>(h) * vpW / vpH)));
    job.analysisW = w;
    job.analysisH = h;

    // ---- 対象（名前で指定）→ 描画アイテム（自分 + 子孫）----
    auto& reg = m_scene->GetRegistry();
    const u32 targetCount = static_cast<u32>(job.targetEntities.size());
    job.groupItems.assign(targetCount, {});
    job.groups.assign(targetCount, {});
    for (u32 t = 0; t < targetCount; ++t)
    {
        const entt::entity te = job.targetEntities[t];
        perception::Group& g = job.groups[t];
        g.name = job.targetNames[t];
        XMVECTOR mn = XMVectorReplicate(FLT_MAX), mx = XMVectorReplicate(-FLT_MAX);
        for (u32 i = 0; i < static_cast<u32>(m_drawItems.size()); ++i)
        {
            const DrawItem& it = m_drawItems[i];
            if (!reg.valid(te) || (it.e != te && !McpIsDescendantOf(reg, it.e, te))) continue;
            job.groupItems[t].push_back(i);
            g.ids.push_back(i + 1);
            mn = XMVectorMin(mn, XMLoadFloat3(&it.aabbMin));
            mx = XMVectorMax(mx, XMLoadFloat3(&it.aabbMax));
            g.hasAabb = true;
        }
        if (g.hasAabb)
        {
            XMFLOAT3 a, b;
            XMStoreFloat3(&a, mn);
            XMStoreFloat3(&b, mx);
            g.aabbMin = { a.x, a.y, a.z };
            g.aabbMax = { b.x, b.y, b.z };
        }
    }
    job.isolationUsed = targetCount;

    try { m_perceptionPass->EnsureTargets(*m_graphicsDevice, w, h, (std::max)(1u, targetCount)); }
    catch (const std::exception& e) { fail(std::string("render target alloc failed: ") + e.what()); return; }

    std::string err;
    if (!m_perceptionPass->CaptureColor(cmd, backBuffer, vpX, vpY, vpW, vpH, err)) { fail(err); return; }

    // ---- カメラ（ジッタなし。TAA の解決後の最終画と同じ視点）----
    const XMMATRIX viewProj = m_camera->GetViewProjMatrix();
    const XMFLOAT3 camPos   = m_camera->GetPosition();
    {
        XMFLOAT4X4 vp;
        XMStoreFloat4x4(&vp, viewProj);
        std::memcpy(job.camera.viewProj, &vp, sizeof(job.camera.viewProj));
        job.camera.position = { camPos.x, camPos.y, camPos.z };
        job.camForward = m_camera->GetForward();
        job.camFovDeg  = XMConvertToDegrees(m_camera->GetFovY());
    }
    const auto white = m_srvHeap->GetGpuHandle(m_resourceManager->GetDefaultWhiteTexture()->GetSrvIndex());
    m_perceptionPass->BeginIds(cmd, m_srvHeap->GetHeap(), viewProj, camPos, white);

    // MASK 用の albedo SRV（RenderDepthOnlyScene の bindMaskMaterial と同じ優先順）
    auto maskAlbedo = [&](entt::entity e, u32 mi, const MeshRenderer& r, const Mesh* m)
    {
        const Material* mat = m ? m->GetMaterial() : nullptr;
        const MaterialAssetManager::Entry* matAsset = nullptr;
        if (m_materialAssetManager && r.HasMaterialAsset(mi))
        {
            const auto* loaded = m_materialAssetManager->GetOrLoad(
                r.MaterialAssetOf(mi), cmd);
            if (loaded && loaded->valid) matAsset = loaded;
        }
        const u32 ovBlock = EnsureMaterialOverrideSrv(e, mi, r, mat, cmd);
        if (matAsset)                                      return m_srvHeap->GetGpuHandle(matAsset->srvBlockStart);
        if (ovBlock != 0xFFFFFFFFu)                        return m_srvHeap->GetGpuHandle(ovBlock);
        if (mat && mat->srvBlockIndex != 0xFFFFFFFFu)      return m_srvHeap->GetGpuHandle(mat->srvBlockIndex);
        Texture* tex = (mat && mat->albedoTexture) ? mat->albedoTexture : m_resourceManager->GetDefaultWhiteTexture();
        return m_srvHeap->GetGpuHandle(tex->GetSrvIndex());
    };
    auto drawItem = [&](const DrawItem& item, u32 id)
    {
        const MeshRenderer& r = *item.renderer;
        const XMMATRIX world = XMLoadFloat4x4(&item.world);
        D3D12_GPU_DESCRIPTOR_HANDLE bones = white;
        if (item.skin) bones = m_srvHeap->GetGpuHandle(item.skin->GetSrvIndex(frameIndex));
        float uv[4];
        ComputeMeshUvScaleOffset(r, uv[0], uv[1], uv[2], uv[3]);
        for (u32 mi = 0; mi < static_cast<u32>(r.meshes.size()); ++mi)
        {
            const Mesh* mesh = r.meshes[mi];
            if (!mesh) continue;
            XMMATRIX meshWorld = world;
            if (item.hasNodeAnim && mi < static_cast<u32>(r.meshNodeTransforms.size()))
                meshWorld = XMLoadFloat4x4(&r.meshNodeTransforms[mi]) * world;
            const AlphaParams ap = ResolveAlphaParams(mesh->GetMaterial(), r.alphaModeOverride,
                                                      r.alphaCutoffOverride, r.opacity);
            const bool mask = (ap.mode == AlphaMode::Mask);
            const D3D12_GPU_DESCRIPTOR_HANDLE albedo = mask ? maskAlbedo(item.e, mi, r, mesh) : white;
            m_perceptionPass->SetDraw(cmd, item.skin != nullptr, meshWorld, id, mask, ap.cutoff, uv, albedo, bones);
            const D3D12_VERTEX_BUFFER_VIEW vbv = mesh->GetVertexBuffer().GetView();
            const D3D12_INDEX_BUFFER_VIEW  ibv = mesh->GetIndexBufferLod(item.lod).GetView();
            cmd->IASetVertexBuffers(0, 1, &vbv);
            cmd->IASetIndexBuffer(&ibv);
            cmd->DrawIndexedInstanced(mesh->GetIndexCountLod(item.lod), 1, 0, 0, 0);
            ++job.drawCalls;
        }
    };
    auto isTransparent = [](const DrawItem& it) { return it.alphaClass == 2u || it.sortKey == 3u; };

    // ---- 1) ID パス（見えている物）。不透明 → 半透明の順（半透明は手前の面として上書きする）----
    const Frustum frustum = Frustum::FromViewProj(viewProj);
    for (int phase = 0; phase < 2; ++phase)
    {
        for (u32 i = 0; i < static_cast<u32>(m_drawItems.size()); ++i)
        {
            const DrawItem& it = m_drawItems[i];
            if (isTransparent(it) != (phase == 1)) continue;
            if (phase == 1)
            {
                ++job.transparentCount;
                if (!job.includeTransparent) continue;
            }
            if (!frustum.SphereVisible(XMLoadFloat3(&it.center), it.radius)) continue;
            drawItem(it, i + 1);
        }
    }
    m_perceptionPass->EndIds(cmd);

    // ---- 2) 被覆マスク（対象だけを深度なしで。遮蔽率の分母）----
    for (u32 t = 0; t < targetCount; ++t)
    {
        m_perceptionPass->BeginIsolation(cmd, t);
        for (u32 i : job.groupItems[t])
            if (job.includeTransparent || !isTransparent(m_drawItems[i])) drawItem(m_drawItems[i], 1u);
        m_perceptionPass->EndIsolation(cmd, t);
    }

    // ---- 後段（ImGui）のためにメインの状態へ戻す ----
    m_commandList->SetDescriptorHeap(m_srvHeap->GetHeap());
    m_commandList->SetRootSignature(*m_rootSignature);
    m_commandList->SetRenderTarget(rtv);
    m_commandList->SetViewportAndScissor(m_window->GetWidth(), m_window->GetHeight());

    job.phase    = McpPerceiveJob::Phase::Captured;
    job.recordMs = std::chrono::duration<double, std::milli>(std::chrono::high_resolution_clock::now() - t0).count();
}

void Application::ComputeCascades(const DirectX::XMVECTOR& lightDir, f32 camNear, f32 camFar)
{
    using namespace DirectX;
    // W1-C6: Epic の動的 CSM は 3 カスケード（残りは番兵 = 影なし）。
    const bool epicCsm = m_backendExt && m_backendExt->epicCsm.active;
    const u32 N = epiccsm::CascadeCount(epicCsm);

    // CSM は透視前提（スライス錐台を XMMatrixPerspectiveFovLH で復元する）。
    // 編集2Dビュー等でカメラが正射になると錐台復元が破綻し影が崩れるため、
    // 正射時は CSM を無効化（無影フォールバック）する。
    // cascadeViewProj=identity + cascadeSplitsView=巨大正値 で、PS の SelectCascade は
    // 必ず cascade0 を返し、identity 変換で UV が [0,1] 外へ出て SampleCascade が 1.0(無影)。
    // シーンで影を無効化した場合も同じ無影センチネルを書く＝シェーダは全面ライト(黒画面にならない)。
    const bool shadowsOff = !(m_scene && m_scene->GetShadowsEnabled());
    if (m_camera->IsOrthographic() || shadowsOff)
    {
        XMMATRIX id = XMMatrixIdentity();
        for (u32 i = 0; i < kNumCascades; ++i)
        {
            XMStoreFloat4x4(&m_cascadeViewProj[i], id);
            m_cascadeSplitsView[i] = 1e9f;  // 全成分を遠端 → cascade0 固定
            m_cascadeRadius[i]     = 0.0f;  // テクセル基準の LOD/棄却を無効化
        }
        return;
    }

    const f32 camFovY   = m_camera->GetFovY();
    const f32 camAspect = m_camera->GetAspect();

    // 1) 分割距離（対数 × 一様の混合, lambda）
    f32 splits[kNumCascades];
    f32 range = camFar - camNear;
    f32 ratio = camFar / (std::max)(camNear, 1e-4f);
    for (u32 i = 0; i < N; ++i)
    {
        f32 p    = (i + 1) / static_cast<f32>(N);
        f32 logS = camNear * std::pow(ratio, p);
        f32 uniS = camNear + range * p;
        splits[i] = m_cascadeSplitLambda * logS + (1.0f - m_cascadeSplitLambda) * uniS;
        m_cascadeSplitsView[i] = splits[i];  // PS のカスケード選択に渡す view 深度（正値）
    }

    // 2) カメラビュー（スライス錐台の隅を world へ戻すのに使用）
    XMMATRIX camView = m_camera->GetViewMatrix();

    XMVECTOR up = XMVectorSet(0, 1, 0, 0);
    // 退化回避: lightDir が up とほぼ平行なら up を Z 軸へ
    if (fabsf(XMVectorGetX(XMVector3Dot(lightDir, up))) > 0.99f)
        up = XMVectorSet(0, 0, 1, 0);

    f32 prevSplit = camNear;
    for (u32 ci = 0; ci < N; ++ci)
    {
        f32 n = prevSplit, f = splits[ci];

        // スライス専用の透視投影で NDC 隅 → world
        XMMATRIX sliceProj = XMMatrixPerspectiveFovLH(camFovY, camAspect, n, f);
        XMMATRIX invVP     = XMMatrixInverse(nullptr, camView * sliceProj);

        const XMVECTOR ndc[8] = {
            {-1, -1, 0, 1}, {1, -1, 0, 1}, {-1, 1, 0, 1}, {1, 1, 0, 1},
            {-1, -1, 1, 1}, {1, -1, 1, 1}, {-1, 1, 1, 1}, {1, 1, 1, 1}};
        XMVECTOR corners[8];
        XMVECTOR center = XMVectorZero();
        for (int k = 0; k < 8; ++k)
        {
            XMVECTOR w = XMVector4Transform(ndc[k], invVP);
            w = XMVectorScale(w, 1.0f / XMVectorGetW(w));
            corners[k] = w;
            center = XMVectorAdd(center, w);
        }
        center = XMVectorScale(center, 1.0f / 8.0f);

        // 包む球半径（回転不変＝テクセルスイム抑制）
        f32 radius = 0.0f;
        for (int k = 0; k < 8; ++k)
            radius = (std::max)(radius,
                XMVectorGetX(XMVector3Length(XMVectorSubtract(corners[k], center))));
        radius = std::ceil(radius * 16.0f) / 16.0f;
        m_cascadeRadius[ci] = radius;   // 1 テクセル = 2*radius / m_shadowMapSize [m]

        // ライトビュー: 球中心から -lightDir 方向へ後退
        XMVECTOR eye = XMVectorSubtract(center, XMVectorScale(lightDir, radius));
        XMMATRIX lightView = XMMatrixLookAtLH(eye, center, up);

        // タイトフィット正射（球で対称）
        XMMATRIX lightProj = XMMatrixOrthographicOffCenterLH(
            -radius, radius, -radius, radius, 0.0f, radius * 2.0f);

        // テクセルスナップ（シャドウのちらつき防止）
        XMMATRIX shadowVP = lightView * lightProj;
        XMVECTOR origin   = XMVector4Transform(XMVectorSet(0, 0, 0, 1), shadowVP);
        origin = XMVectorScale(origin, static_cast<f32>(m_shadowMapSize) / 2.0f);
        XMVECTOR rounded = XMVectorRound(origin);
        XMVECTOR offset  = XMVectorScale(XMVectorSubtract(rounded, origin),
                                         2.0f / static_cast<f32>(m_shadowMapSize));
        offset = XMVectorSetZ(XMVectorSetW(offset, 0.0f), 0.0f);
        XMMATRIX snap = XMMatrixTranslationFromVector(offset);
        shadowVP = shadowVP * snap;

        XMStoreFloat4x4(&m_cascadeViewProj[ci], shadowVP);  // 行優先（world*VP 用、非転置）
        prevSplit = f;
    }
    // 使わないカスケード（Epic は 4 本目）: 射影すると必ず UV が範囲外 = 影なし。選択は手前のカスケードの遠端のまま。
    for (u32 ci = N; ci < kNumCascades; ++ci)
    {
        m_cascadeViewProj[ci] = epiccsm::UnusedCascadeMatrix();
        m_cascadeSplitsView[ci] = m_cascadeSplitsView[N - 1];
        m_cascadeRadius[ci] = 0.0f;
    }
}

// ===========================================================================
// Render() の分割
// ---------------------------------------------------------------------------
// 以前は Render() 1 関数（約 5,400 行）に「遅延コマンドの消化 / フレームの準備 / 全パス /
// エディタ UI / 送信」が同居していた。ここでは振る舞いを 1 ビットも変えずに段へ分けてある
// （tools/bench/golden.mjs で bitExact を確認済み）。段の間で受け渡す値は RenderFrameContext。
// ===========================================================================

// b1 の CPU 側。★レイアウトは shaders/forward/Lighting.hlsli の PerFrameConstants と完全一致させること
// （サイズは 4 箇所で 1600B を static_assert。00-COORDINATION §4）。
// 以前は Render() の関数内ローカル型だったが、カメラプレビューが「メインビューの値を流用して
// 視点だけ差し替える」ために段をまたいで持ち回すので、Application の入れ子型にした。
struct Application::FrameConstants : FrameConstantsData
{
};
// ★サイズの static_assert は RenderMainView の fc の直前にある（private な入れ子型なので
//   名前空間スコープからは sizeof を取れない）。

// 段の間で受け渡す 1 フレームぶんの値。旧 Render() のローカル変数のうち、段をまたいで
// 読まれていたものだけをここへ移した（名前も旧ローカル変数に揃えてある）。
struct Application::RenderFrameContext
{
    // ---- BeginRenderFrame が決める ----
    ID3D12GraphicsCommandList* cmd = nullptr;   // 今フレームの記録先（フレームで 1 本だけ）

    // ---- PrepareFrame が決める（ビューに依らない、フレーム共通の値）----
    u32 frameIndex = 0;
    f32 totalTime  = 0.0f;
    u32 vpLeft = 0, vpTop = 0, vpW = 0, vpH = 0;   // 表示矩形（バックバッファ上。uber 以降だけが使う）
    u32 mainOutX = 0, mainOutY = 0, mainOutW = 0, mainOutH = 0;   // メインビューの出力矩形（画面分割中は区画 1。分割なしなら vp* と同じ）
    u32 rW = 0, rH = 0;                              // レンダー解像度（シーン系 RT の大きさ）
    DirectX::XMFLOAT3 lightDirF3{};        // 太陽の向き（正規化済み）
    DirectX::XMFLOAT3 lightColorF3{};      // 太陽の色 × 強さ（太陽が無ければ黒）
    f32      lightAmbient = 0.25f;
    bool     taaActive = false;   // TAA が今フレーム有効か（BuildDrawList より前に確定）
    DirectX::XMFLOAT2 jitterNdc{};         // 今フレームの NDC ジッタ（TAA 無効なら 0）
    DirectX::XMFLOAT4X4 camVP{};           // メインカメラの viewProj（ジッタなし）
    DirectX::XMFLOAT4X4 camVPJ{};          // 同（ジッタあり。ラスタライズ用）
    // メインカメラの確定値（投影の差し替え・非有限値ガードの後）。MakeMainViewDesc が詰める。
    DirectX::XMFLOAT4X4 camView{};
    DirectX::XMFLOAT4X4 camProj{};
    DirectX::XMFLOAT3   camPos{};
    f32  camNear  = 0.1f;
    f32  camFar   = 1000.0f;
    bool camOrtho = false;
    bool rtAoActive = false;      // TLAS が建ち RT-AO が有効（RT 影は m_rtShadowActiveThisFrame）
    bool ddgiTlasOk = false;      // DDGI 用に TLAS を持ち越せるか
    D3D12_GPU_VIRTUAL_ADDRESS ddgiTlas = 0, ddgiGeoInfo = 0;

    // ---- メインビューが決めて後段（オーバーレイ / ImGui / 送信）へ渡す ----
    ID3D12Resource*             backBuffer = nullptr;
    D3D12_CPU_DESCRIPTOR_HANDLE rtv{};
    FrameConstants              mainConstants{};   // メインビューの b1（カメラプレビューが流用する）
    // W2-C1（RQ-C1）: EditorOverlay のステージへ渡す主ビューの値。主ビューを描いたフレームだけ mainViewValid=true。
    //   mainView はジッタなしの ViewDesc のコピー（Render() の一時オブジェクトの寿命を超えて持つため）。深度は出口で DEPTH_WRITE に戻っている。
    ViewDesc                    mainView{};
    bool                        mainViewValid = false;
    ID3D12Resource*             mainDepth = nullptr;
    u32                         mainDepthSrvIndex = 0xFFFFFFFFu;
};

// RenderView → RenderPostChain へ渡す値（ポスト一式が読む RenderView のローカル変数だけ）。
struct Application::PostChainInputs
{
    ID3D12GraphicsCommandList* cmd = nullptr;
    const ViewDesc* view = nullptr;   // W05-25: ステージフックの ctx 用（主ビューの ViewDesc）
    u32 frameIndex = 0;
    f32 totalTime  = 0.0f;
    u32 vpLeft = 0, vpTop = 0, vpW = 0, vpH = 0;   // 出力矩形（バックバッファ上）
    u32 rW = 0, rH = 0;                              // レンダー解像度
    DirectX::XMFLOAT4X4 camVP{}, camView{}, camProj{};   // ジッタなし・非転置
    DirectX::XMFLOAT3   viewPos{};
    bool viewOrtho  = false;
    bool isGameView = false;
    RenderTarget*   sceneRT       = nullptr;
    ID3D12Resource* depthRes      = nullptr;
    u32             depthSrvIndex = 0xFFFFFFFFu;
    TrackedState*   depthState    = nullptr;
    bool taaActive            = false;
    bool taaResolveActive     = false;
    bool suppressGodRays      = false;   // W2-C7（godRaysAuto）: V2 のフォグが動いたフレームは画面空間のゴッドレイを走らせない
    bool dlssResolveActive    = false;   // TAA の解決の代わりに DLSS（出力はポスト解像度 m_postW x m_postH）
    bool velocityPrepass      = false;
    bool particleDistortDrawn = false;
    u32  hiZSrvIndex          = 0xFFFFFFFFu;   // W05-25: Hi-Z が作られたフレームだけ有効（ステージ ctx 用）
};

// W2-RQ-C4: 機能登録簿に "EditorIcons" があるか（Render() の初回に決める）
static bool s_editorIconsFeature = false;

void Application::Render()
{
    // W05-25: ステージフックの登録簿（初回のフレームで 1 回だけ作る。登録 0 件なら以後のフックは何も記録しない）
    if (!m_features)
    {
        m_features.reset(new FeatureRegistry());
        RegisterAllFeatures(*m_features);
        // W2-RQ-C4: "EditorIcons"（AV A6 の EditorIconsFeature の Name()）が登録されたか。登録時に 1 回だけ調べる（ヘッダは触らない）。
        s_editorIconsFeature = false;
        for (u32 st = 0; st < kStageCount && !s_editorIconsFeature; ++st)
            for (const char* n : m_features->OrderOf(static_cast<Stage>(st)))
                if (n && std::strcmp(n, "EditorIcons") == 0) { s_editorIconsFeature = true; break; }
    }
    AppAccess::WaitUploadPendingOnDirect(*this);   // W2-RQ-C16（CF4）: Copy キューの転送を Direct キューが GPU 側で待つ（このフレームのコマンドを積む前。CPU は待たない）
    RenderFrameContext frame{};
    BeginRenderFrame(frame);
    // ★MCP / エディタの遅延コマンド（生成・削除・複製・Undo・シーンロード等）のドレインは
    //   必ずここ＝Render のトップレベルから無条件に呼ぶこと。エディタ UI の分岐（ランチャー
    //   表示中は通らない）の中へ移すと、ランチャー表示中に MCP の遅延応答が返らず永久に
    //   待たせる（前例あり）。
    ProcessFrameBoundaryCommands(frame.cmd);   // ここでシーン読み込みの状態機械（PumpSceneLoad）が進む
    if (SceneBuilding())
    {
        // シーン読み込み中（S1〜S5）: 旧シーンは壊れ、新シーンはまだ無い。シーンは描かず、覆いの 1 フレーム（黒 + ImGui のローディング UI）だけを
        // 毎フレーム Present し続ける（メッセージポンプ・入力・窓の「応答なし」回避のため）。§4.7
        RenderCoverFrame(frame);
        RenderImGuiFrame(frame);
        SubmitFrame(frame);
        return;
    }
    PrepareFrame(frame);
    RenderView(MakeMainViewDesc(frame), frame);
    RenderSplitViews(frame);   // 画面分割: 区画 2..N（無効なら何もしない）
    RenderCameraRenderTargets(frame);   // カメラのレンダーターゲット rt:<name>（無ければ何もしない）。主ビューは前フレームまでの絵を読む
    RenderReflectionProbeCaptures(frame);   // 反射プローブ: 焼き待ちを撮る（無ければ何もしない）
    RenderViewportOverlays(frame);
    RenderImGuiFrame(frame);
    SubmitFrame(frame);
    SceneLoadReveal();   // S6: 新しいシーンの最初のフレームを Present した。表示側へ通知して読み込みを終える（読み込み中でなければ何もしない）
}

// シーン読み込み中の覆いの 1 フレーム。RenderView（ポスト → バックバッファ）の代わりに、バックバッファを PRESENT → RENDER_TARGET へ遷移して黒で塗る。
// 以降の RenderImGuiFrame / SubmitFrame が必要とする frame の値（表示矩形・バックバッファ・RTV）をここで埋める。
void Application::RenderCoverFrame(RenderFrameContext& frame)
{
    ID3D12GraphicsCommandList* const cmd = frame.cmd;
    frame.frameIndex = m_swapChain->GetCurrentBackBufferIndex();
    frame.totalTime  = m_gameClock.GetTotalTime();
    u32 vpLeft, vpTop, vpW, vpH;
    GetDisplayViewport(vpLeft, vpTop, vpW, vpH);
    frame.vpLeft = vpLeft;  frame.vpTop = vpTop;  frame.vpW = vpW;  frame.vpH = vpH;
    frame.backBuffer = m_swapChain->GetCurrentBackBuffer();
    frame.rtv        = m_swapChain->GetCurrentRTV();
    frame.mainViewValid = false;

    GpuMarker::Begin(cmd, m_gpuTimer.get(), GpuTimer::UI);   // RenderViewportOverlays が開く計測と同じ（SubmitFrame が閉じる）
    m_commandList->TransitionResource(frame.backBuffer, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
    const float black[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    cmd->ClearRenderTargetView(frame.rtv, black, 0, nullptr);
    m_commandList->SetRenderTarget(frame.rtv);
    m_commandList->SetViewportAndScissor(m_window->GetWidth(), m_window->GetHeight());
    m_commandList->SetDescriptorHeap(m_srvHeap->GetHeap());   // ImGui のバックエンドは SRV ヒープが張ってある前提で描く
}

// フェンス待ち → コマンドリストを開く → GPU 計測の開始 → ホットリロード監視。
// Skybox の再ベイク（専用 cmdList + WaitIdle）はコマンドリストを開く前にここで済ませる。
void Application::BeginRenderFrame(RenderFrameContext& frame)
{
    using namespace DirectX;

    // シーンの Skybox 設定 → ランタイム値を毎フレーム引き直す。
    // 以前は「Skybox / IBL 窓を開いている間」と再ベイク時しか同期しておらず、
    // ライティング・パネル / Lua の scene:setSkybox / MCP set_scene_settings で
    // 強度や背景 ON/OFF を変えても再ベイクするまで絵に出なかった（値の反映だけなので安い）。
    if (m_scene)
    {
        const auto& skyNow = m_scene->GetSkyboxSettings();
        m_iblIntensity    = skyNow.iblIntensity;
        m_skyboxIntensity = skyNow.skyboxIntensity;
        m_drawSkybox      = skyNow.drawSkybox;
    }
    // ライティング・パネルの「環境マップを適用 / 再ベイク」要求（envMapPath を変えた時だけ必要）
    if (m_editorCtx && m_editorCtx->pendingSkyboxRebake)
    {
        m_editorCtx->pendingSkyboxRebake = false;
        ForceSkyboxRebake();   // 旧パス一致による再ロードスキップを防ぐ + キャッシュを使わない
    }

    // スポットのクッキー / IES: 新しい画像が増えたときだけ WaitIdle して作る（Skybox 再ベイクと同じ作法）。
    SyncLightCookies();

    // Skybox 再ベイク要求（シーン切替 / エディタでパス変更時）。
    //   ★設計書 §4.4: 同じ環境なら何もしない / 焼き済みのセットがあれば切り替えるだけ（GPU 作業なし）。焼き直しが要るときだけ
    //   専用 cmdList を作り、WaitIdle はしない（焼き込み先は GPU が読んでいないセット。cmdList は同じ Direct キューで本体フレームより
    //   先に実行されるので GPU の順序はキューが保証する）。物理大気が環境の元のときだけ従来どおり WaitIdle で包む（大気の空キューブは
    //   毎フレーム書き換わるため、この変更では触らない）。
    if (m_skyboxDirty && m_iblBaker)
    {
        m_skyboxDirty = false;
        if (ResolveSkybox() == SkyAction::NeedBake)
        {
            loadprof::ScopedTrackedTimer iblTimer(loadprof::Slot::IblBake);   // 段 0 の計測（このブロックの終わりまで）
            sceneswitch::NoteIblBake();
            const bool atmoWait = AtmosphereWantsEnvironment() || m_loadedSkyboxPath == kAtmosphereSkyPath;
            if (atmoWait) m_commandQueue->WaitIdle();   // 前フレームの GPU 完了を待ってから SRV を入れ替える
            auto* bakeCmd = m_frameResources->BeginFrame(*m_commandQueue);
            LoadSkyboxIfNeeded(bakeCmd);
            ThrowIfFailed(bakeCmd->Close());
            m_commandQueue->ExecuteCommandList(bakeCmd);
            if (atmoWait) m_commandQueue->WaitIdle();
            m_frameResources->EndFrame(*m_commandQueue);
            if (m_envCubeTex) m_envCubeTex->FinishUpload();
            m_resourceManager->FinishUploads();
        }
    }

    // フェンス待ち時間を計測（GPU がフレームを消化しきれていないとここが伸びる＝GPUバウンドの指標）
    const auto perfFenceT0 = std::chrono::high_resolution_clock::now();
    // ★ここが長い = GPU バウンド（CPU が GPU の完了を待っている）。
    //   Update/記録より長いなら CPU 最適化をしても FPS は上がらない、の判断材料。
    auto* nativeCmdList = [&] {
        DX12_PROFILE_ZONE_N("Wait/Fence");
        return m_frameResources->BeginFrame(*m_commandQueue);
    }();
    m_perfFenceWaitMs = std::chrono::duration<f32, std::milli>(
        std::chrono::high_resolution_clock::now() - perfFenceT0).count();
    m_commandList->Wrap(nativeCmdList);

    // GPU パス計測: このスロットの前回結果（約3フレーム前）を読み戻してから今フレームの計測開始
    // ※ PerfFrame::gpuMs は 24 本固定（Application.h は凍結）。全スコープぶんの履歴 / ベンチ集計は GpuTimer が持つ。
    m_gpuTimer->NewFrame(m_swapChain->GetCurrentBackBufferIndex());
    GpuMarker::Begin(nativeCmdList, m_gpuTimer.get(), GpuTimer::Total);
    // オクルージョン統計も同じタイミングで回収する（このスロットの GPU 作業は
    // 上のフェンス待ちで完了済み。表示専用で描画には使わない）。
    if (m_occlusionCull)
        m_occlusionCull->CollectStats(m_swapChain->GetCurrentBackBufferIndex());

    // マテリアルアセット(.dxmat)のホットリロード監視。エディタのみ(内部で0.5秒間隔にスロットリング)。
    if (!m_isGameMode && m_materialAssetManager)
        m_materialAssetManager->PollHotReload(m_gameClock.GetDeltaTime(), nativeCmdList);
    // マテリアルグラフ（G2b）: ワーカー（DXC + PSO）の結果の取り込み・旧版 → 新版の切り替え・.dxmg のホットリロード・プールの複写。
    if (m_graphMaterials)
        m_graphMaterials->Update(m_gameClock.GetDeltaTime(), m_swapChain->GetCurrentBackBufferIndex(), nativeCmdList);
    // 地形レイヤーセット(.terrainlayers)のホットリロード監視（同上）。
    if (!m_isGameMode && m_terrainLayerSets)
        m_terrainLayerSets->PollHotReload(m_gameClock.GetDeltaTime(), nativeCmdList);

    frame.cmd = nativeCmdList;
}

// ---------------------------------------------------------------------------
// フレーム境界で消化する遅延コマンド（新規シーン / シーンロード / ネットスポーン / 生成 /
// 地形・スカルプト / グループ化 / プレハブ / 複製 / MCP の削除・複製 / ペースト /
// スクリプトアタッチ / モデル差し替え / マテリアル D&D / MCP の Undo）とサムネイル類。
// モデル・テクスチャのアップロードに記録中の cmdList が要るので Render の中で回す。
// ★呼び出しは Render のトップレベルから無条件に（Render() のコメント参照）。
// ---------------------------------------------------------------------------
void Application::ProcessFrameBoundaryCommands(ID3D12GraphicsCommandList* nativeCmdList)
{
    using namespace DirectX;

    // Deferred: new scene（描画前に処理しないと GPU リソース解放でクラッシュする）
    // 未保存なら先に確認する（保存 / 破棄 / 取り消し）。取り消されたら要求ごと捨てる。
    // モーダル表示中は pending を残して次フレームへ持ち越す。
    bool newSceneAllowed = false;
    // Sub<McpIoState>().loadReply は open_scene と共用。この新規シーンが MCP の new_scene のときだけ応答を扱う
    // （MCP は必ず SkipConfirm を立てるので、確認モーダルのキャンセル経路に MCP の応答は来ない。人の Ctrl+N では触らない）。
    const bool mcpNewScene = m_editorCtx->pendingNewScene && m_editorCtx->pendingNewSceneSkipConfirm;
    if (m_editorCtx->pendingNewScene && m_engineMode == EngineMode::Editor)
    {
        bool cancelled = false;
        newSceneAllowed = m_editorCtx->pendingNewSceneSkipConfirm || ConfirmDiscardScene(cancelled);
        if (cancelled)
        {
            m_editorCtx->pendingNewScene = false;
            SetNextNewSceneProfile("epic");   // 要求ごと捨てたら予約も戻す（後の Ctrl+N に classic が残らない）
        }
    }
    if (newSceneAllowed)
    {
        m_editorCtx->pendingNewScene        = false;
        m_editorCtx->pendingNewSceneSkipConfirm = false;
        // プロジェクト新規作成の初期シーンなら保存先が指定されている
        std::string starterPath = std::move(m_editorCtx->pendingNewScenePath);
        m_editorCtx->pendingNewScenePath.clear();
        m_editorCtx->ClearSelection();
        McpUndoAutoClose("scene_changed");   // 履歴ごと消えるので、開いているトランザクションは確定扱いで閉じる
        m_editorCtx->undoSystem.Clear();
        // 新規シーンは「作った直後」を基準にする（保存先が指定されていればこの後 Save される）
        MarkSceneClean();
        m_editorCtx->currentScenePath = starterPath;  // 空なら未保存の新規シーン
        m_scene->Clear();
        // Scene::Clear は大気設定を戻さないので、前のシーンの物理大気が太陽の向きを上書きしないよう既定へ戻す
        m_scene->GetAtmosphereSettings() = AtmosphereSettings{};
        m_scene->Initialize(m_resourceManager.get(), m_graphicsDevice.get(),
                            m_srvHeap.get(), nativeCmdList);
        // ---- 再生に必要な最低限のデフォルト配置 ----
        m_scene->SpawnPlane("Grid", {0, 0, 0}, kEditorGridSize, true);   // エディタ用グリッド
        m_scene->SpawnPlane("Ground", {0, 0, 0}, 20.0f, false); // 実体のある床
        m_scene->SpawnBox("Cube", {0, 0.5f, 0}, {0, 0, 0}, {1, 1, 1}); // サンプルオブジェクト
        {
            auto& reg = m_scene->GetRegistry();
            // 平行光源
            auto lightE = reg.create();
            reg.emplace<NameTag>(lightE, NameTag{"DirectionalLight"});
            // 太陽の向き: 方位 220° / 高度 38°（影が斜めに落ちる）、色温度 5500K。
            // Transform の回転と direction を同じ向きで作り、prevRot を初期化して初回フレームの動きを 0 にする。
            const NewSceneSun sun = MakeNewSceneSun();
            reg.emplace<Transform>(lightE, Transform{{0, 10, 0}, sun.rotation, {1,1,1}});
            DirectionalLight sunLight;
            sunLight.direction    = sun.direction;
            sunLight.color        = sun.color;
            sunLight._prevRot     = sun.rotation;
            sunLight._prevRotInit = true;
            reg.emplace<DirectionalLight>(lightE, sunLight);

            // メインカメラ（CameraComponent が無いと Play で映らないため必須）
            auto camE = reg.create();
            reg.emplace<NameTag>(camE, NameTag{"MainCamera"});
            reg.emplace<Transform>(camE, Transform{{0.0f, 6.0f, -12.0f}, {22.0f, 0.0f, 0.0f}, {1,1,1}});
            CameraComponent cam;
            cam.isActive = true;
            reg.emplace<CameraComponent>(camE, cam);
        }
        // 新規シーンの既定は GI モード「新」（S5）: DDGI 自動配置 + 環境光 0 + SSGI + RT 影。
        // 使えない環境（DXR 非対応 / DDGI 初期化失敗）は従来のまま作る（理由は起動時のログにも出している）。
        bool giNewApplied = false;
        {
            gi::Options go;
            go.dxrSupported = m_dxrEnabled && m_ddgi && m_ddgi->SupportsGiNew();
            if (!m_dxrEnabled)
                go.whyNot = "この GPU はレイトレーシング（DXR 1.1）に対応していないため、従来の GI で作りました";
            else
                go.whyNot = "DDGI（新モード）を初期化できなかったため、従来の GI で作りました";
            go.refitGrid = true;
            const gi::Result gr = gi::ApplyNew(*m_scene, go);
            giNewApplied = gr.applied;
            if (gr.applied)
                Logger::Info("新規シーン: GI モード「新」（DDGI {}x{}x{} 間隔 {:.2f}m）",
                             gr.ddgi.probeCountX, gr.ddgi.probeCountY, gr.ddgi.probeCountZ, gr.ddgi.spacing);
            else
                Logger::Info("新規シーン: GI モードは旧のまま（{}）", gr.reason);
        }
        // W1-C8 RM-C2: 新規シーンのルック（既定 Epic。MCP new_scene {profile:"classic"} なら従来のまま）。
        //   Epic = 品質プリセット Epic の構成 + 物理大気 + UE Filmic + 自動露出。DDGI が有効なら SSGI は OFF（BUG-04）。
        //   保存の前に当てる（starterPath があればこの後 Save する）。既存シーンを開くときは当てない。
        const std::string newSceneProfile = ApplyNewSceneProfile(*this, giNewApplied);
        Logger::Info("新規シーンのプロファイル: {}", newSceneProfile);
        if (!starterPath.empty())
            m_currentSceneRel = ToAssetRel(starterPath);
        // 作成と同時にシーンファイルを保存
        bool starterSaved = !starterPath.empty() ? true : false;   // 保存先が無ければ何も書いていない（false）
        if (!m_editorCtx->currentScenePath.empty())
        {
            if (SceneSerializer::Save(*m_scene, m_editorCtx->currentScenePath, PathResolver::AssetsDir()))
            {
                MarkSceneClean();
                ProjectManager::SaveLastOpenedScene(m_editorCtx->currentScenePath);
                m_editorCtx->Notify(ui::ToastKind::Success, "シーンを作成しました: " +
                    std::filesystem::path(m_editorCtx->currentScenePath).filename().string());
            }
            else
            {
                // 新規シーンのファイルを作れなかった。成功の通知を出すと
                // 「作られている」と誤解したまま作業が進む。
                Logger::Error("新規シーンを保存できませんでした: {}", m_editorCtx->currentScenePath);
                starterSaved = false;
                m_editorCtx->Notify(ui::ToastKind::Error, "シーンのファイルを作れませんでした（詳細は dx12_engine.log）");
            }
        }
        m_editorLayer->RefreshAssetBrowser();
        // 新シーンの SkyboxSettings で IBL/skybox を次フレーム冒頭に再ベイク。
        // ★パスは消さない（同じ環境なら焼き直さない。別の環境は ResolveSkybox が焼き済みのセット / 焼き直しを選ぶ）。
        RequestSkyboxSync();
        ++m_sceneGeneration;   // 古い entity id を無効化(MCP の STALE_SCENE 検出用)
        Sub<McpJobState>().idempotency.clear();   // 別シーンの entity を idempotentReplay で誤返却しないようクリア
        m_editorCtx->sceneLoadFailedPath.clear();   // 新しく作った＝開けなかったシーンの保存停止は解除
        Logger::Info("New scene created");
        // MCP new_scene の遅延応答（切り替え完了後の実際の結果）。人が始めた新規シーンでは、共用の Sub<McpIoState>().loadReply
        // （open_scene のもの）に触らない。
        if (mcpNewScene && Sub<McpIoState>().loadReply.client != 0)
        {
            int entityCount = 0;
            for (auto e : m_scene->GetRegistry().view<NameTag>()) { (void)e; ++entityCount; }
            const auto paths = mcpscene::Resolve(m_editorCtx->currentScenePath, PathResolver::AssetsDir(), PathResolver::BaseDir());
            nlohmann::json result{{"sceneName", paths.path ? std::filesystem::path(*paths.path).stem().string()
                                                           : (paths.projectPath ? std::filesystem::path(*paths.projectPath).stem().string()
                                                                                : std::string("Untitled"))},
                                  {"entityCount", entityCount},
                                  {"sceneGeneration", m_sceneGeneration},
                                  {"profile", newSceneProfile},
                                  {"saved", starterSaved}};   // savePath を渡してファイルを作れたときだけ true
            mcpscene::AddTo(result, paths);
            CompleteMcp(Sub<McpIoState>().bridge.get(), Sub<McpIoState>().loadReply, std::move(result));
            Sub<McpIoState>().loadReply = {};
        }
    }

    // Deferred: scene load（描画前に処理）
    // 参照アセットが多いシーンはここで一気に読まず、段階ロードのジョブへ積む。
    // （同期のまま読むとメッセージポンプが止まり「エンジンが固まった」ように見える）
    // オートセーブ復旧の選択を消化する（モーダルは ToolbarPanel が描く）。
    if (m_editorCtx->autosaveChoice != EditorContext::AutosaveChoice::None)
    {
        const auto choice = m_editorCtx->autosaveChoice;
        m_editorCtx->autosaveChoice       = EditorContext::AutosaveChoice::None;
        m_editorCtx->showAutosaveRecovery = false;

        // 復旧を聞いた退避（本体か世代フォルダ）。聞いた場所が分からなければ本体。
        const std::string topDir = AutosaveDir();
        const std::string dir    = m_autosaveRecoverDir.empty() ? topDir : m_autosaveRecoverDir;
        m_autosaveRecoverDir.clear();
        if (choice == EditorContext::AutosaveChoice::Restore)
        {
            // 本体ではなくオートセーブを読み込む。読み終わったら FinishSceneLoad が
            // currentScenePath を本来のシーンへ戻す（m_autosaveRestoreTarget）。
            m_autosaveRestoreTarget             = m_editorCtx->currentScenePath;
            m_editorCtx->pendingLoadPath        = autosave::ScenePath(dir);
            m_editorCtx->pendingLoadSkipConfirm = true;   // 本人が選んだ操作。二重に聞かない
        }
        else
        {
            // 破棄。消しておかないと次回起動でも同じことを聞き続ける。
            autosave::DiscardSlotDir(dir, topDir);   // 世代フォルダならフォルダごと（topDir の外は触らない）
            Logger::Info("自動保存を破棄しました: {}", dir);
        }
    }

    // 「以前の版に戻す」窓で選ばれた世代の復元（窓は ToolbarPanel が描く）。
    if (!m_editorCtx->sceneBackupRestoreId.empty())
    {
        const std::string id = std::move(m_editorCtx->sceneBackupRestoreId);
        m_editorCtx->sceneBackupRestoreId.clear();
        std::string err;
        if (!RestoreSceneBackup(id, m_editorCtx->sceneBackupTarget, err))
        {
            Logger::Error("以前の版へ戻せませんでした: {}", err);
            m_editorCtx->Notify(ui::ToastKind::Error, "以前の版へ戻せませんでした: " + err);
        }
        else m_editorCtx->showSceneBackups = false;
    }

    // 未保存なら先に確認する（別シーンを開くと今の変更は完全に消える）。
    bool loadAllowed = false;
    if (!m_editorCtx->pendingLoadPath.empty() && m_engineMode == EngineMode::Editor
        && !Sub<LoadingState>().sceneLoadJob)
    {
        bool cancelled = false;
        loadAllowed = m_editorCtx->pendingLoadSkipConfirm || ConfirmDiscardScene(cancelled);
        if (cancelled)
        {
            m_editorCtx->pendingLoadPath.clear();
            m_editorCtx->pendingLoadSkipConfirm = false;
            // 保険: 誰かが MCP の遅延応答を積んだままここへ来たら、必ず失敗を返して解放する。
            // 応答を宙に浮かせると Sub<McpIoState>().loadReply が残り、以後 open_scene が
            // 「already in progress」で永久に失敗する（設計を間違えて一度踏んだ）。
            if (Sub<McpIoState>().loadReply.client != 0)
            {
                FailMcp(Sub<McpIoState>().bridge.get(), Sub<McpIoState>().loadReply, McpErr::ModeConflict,
                        "scene load cancelled by the unsaved-changes prompt");
                Sub<McpIoState>().loadReply = {};
            }
        }
    }
    if (loadAllowed)
    {
        std::string loadPath = std::move(m_editorCtx->pendingLoadPath);
        m_editorCtx->pendingLoadPath.clear();
        m_editorCtx->pendingLoadSkipConfirm = false;

        // エディタでシーンを開く = 状態機械への要求（実際の段は下の PumpSceneLoad が進める。軽いシーンは同じフレームで S5 まで通る）
        loading::LoadRequest openReq;
        openReq.scene    = ToAssetRel(loadPath);
        openReq.runtime  = false;
        openReq.fullPath = loadPath;
        StartSceneLoad(openReq);
    }

    // Lua preloadScene: 次シーンが参照するテクスチャ/モデルをキャッシュへ先読み
    // (シーン切替はしない。トランジション中間点の同期ロードを軽くしてカクつきを消す)
    if (!Sub<LoadingState>().pendingScenePreloads.empty() && nativeCmdList)
    {
        for (const auto& rel : Sub<LoadingState>().pendingScenePreloads)
            DoScenePreload(rel, nativeCmdList);
        Sub<LoadingState>().pendingScenePreloads.clear();
    }

    // Lua preloadSceneAsync: 上と同じ先読みを【1フレーム数msずつ】進める非同期版。
    // ★段階シーンロード中は回さない。同じフレームで両方が予算を使うと 1 フレームが
    //   倍の長さになり、ロード画面のコマ落ちとして出る（どちらも「固まらせない」ための
    //   仕組みなのに、重なると目的を潰し合う）。
    if (!Sub<LoadingState>().sceneLoadJob) UpdateScenePreloadJob(nativeCmdList);

    // Play 中のシーン切替（Lua loadScene/nextScene、またはトランジション中間点）
    {
        // トランジションが中間点に達したら、保留中のターゲットをロード対象にする
        if (m_sceneTransition && m_sceneTransition->ConsumeHalfway() && !m_transitionTargetScene.empty())
        {
            m_editorCtx->pendingGameLoadPath = m_transitionTargetScene;
            m_transitionTargetScene.clear();
        }

        // 受け箱（pendingGameLoadPath。Lua / Trigger / シーケンサー / ネット / トランジションの中間点）→ 状態機械へ。
        // 読み込み中に来た要求は最後の 1 件だけ保留され、終わったあとに続けて行う（§4.7）。Play 中でなければ無視（誤発火防止）。
        // 重いシーンは段階ロード（ローディング UI を出しながら数フレームに分ける）。状態機械を 1 フレームぶん進める。
        PumpSceneLoad(nativeCmdList);
    }

    // ジョブ外で Prepare だけ投げて使われなかった物（軽いシーンの先行 Prepare の余り）を予算つきで片づける。
    if (!Sub<LoadingState>().sceneLoadJob && m_resourceManager && m_resourceManager->PendingTexturePrepares() > 0 && nativeCmdList)
        m_resourceManager->PumpTextureCommits(nativeCmdList, kSceneCommitBudgetMs, kSceneCommitBytesPerFrame);

    // ネットワーク複製: サーバーが RequestSpawn した(またはクライアントが Spawn パケットを
    // 受信した)エンティティをフレーム境界で実体化する。InstantiatePrefab はモデルロードに
    // 現在フレームの cmdList が要るため net:spawn 呼び出しの場では即時実行できない。
    if (m_networkSystem && m_engineMode == EngineMode::Playing)
    {
        auto netSpawns = m_networkSystem->ConsumePendingSpawns();
        if (!netSpawns.empty())
        {
            m_scene->Initialize(m_resourceManager.get(), m_graphicsDevice.get(),
                                m_srvHeap.get(), nativeCmdList);
            auto& netReg = m_scene->GetRegistry();
            for (auto& sp : netSpawns)
            {
                // 二重の防御: ネットワークから来たパス（Lua の net:spawn 経由も含む）を assets 相対に検査してから使う
                std::string prefabRel;
                const AssetRelPathError pe = ValidateAssetRelPath(sp.prefabPath, &prefabRel, /*strict*/ false);
                if (pe != AssetRelPathError::None)
                {
                    Logger::Warn("ネットワークスポーンのプレハブパスが不正なので無視しました: {}（{}）",
                                 sp.prefabPath, AssetRelPathErrorText(pe));
                    continue;
                }
                sp.prefabPath = prefabRel;
                entt::entity root = SceneSerializer::InstantiatePrefab(
                    *m_scene, PathResolver::AssetsDir() + sp.prefabPath, PathResolver::AssetsDir());
                if (root == entt::null)
                {
                    Logger::Warn("ネットワークスポーン失敗(プレハブ読込エラー): {}", sp.prefabPath);
                    continue;
                }
                if (netReg.all_of<Transform>(root))
                    netReg.get<Transform>(root).position = { sp.x, sp.y, sp.z };
                m_networkSystem->OnEntityInstantiated(sp.netId, sp.owner, root, netReg);
            }
        }
    }

    // Lua の scene:instantiate(prefab, ...): net:spawn と同じ理由（モデルロードに cmdList が要る）で、
    // Lua からはキューに積むだけにしてフレーム境界で実体化する。生成後にコールバック cb(entity) を呼ぶ。
    if (m_scriptEngine && m_scene && m_engineMode == EngineMode::Playing && m_scriptEngine->HasPendingInstantiates())
    {
        m_scene->Initialize(m_resourceManager.get(), m_graphicsDevice.get(), m_srvHeap.get(), nativeCmdList);
        m_scriptEngine->ProcessPendingInstantiates();
    }

    // W1-C13: 読み込み / 複製 / Undo された球の分割数を反映（描画リストを作る前＝フレームの頭）
    if (m_scene) m_scene->ApplyPendingSphereSubdiv();

    // エンティティ生成（前フレームのドラッグ&ドロップ等から遅延実行）
    if (!m_editorCtx->pendingSpawns.empty())
    {
        char dbgBuf[128];
        snprintf(dbgBuf, sizeof(dbgBuf), "[PendingSpawns] count=%zu mode=%s\n",
            m_editorCtx->pendingSpawns.size(),
            m_engineMode == EngineMode::Editor ? "Editor" : "Playing");
        DebugOutA(dbgBuf);
    }
    if (!m_editorCtx->pendingSpawns.empty() && m_engineMode == EngineMode::Editor)
    {
        auto spawns = std::move(m_editorCtx->pendingSpawns);
        m_editorCtx->pendingSpawns.clear();

        // Scene の内部 cmdList を今フレームのものに更新
        m_scene->Initialize(m_resourceManager.get(), m_graphicsDevice.get(),
                            m_srvHeap.get(), nativeCmdList);

        // 同名エンティティがいると Trigger / Lua の名前参照が区別できず、コピペ時の
        // 参照リマップも誤った相手に付く。生成時点で連番ユニーク化する。
        // ★プレハブ経路は「展開した後」に呼ぶ必要があるのでラムダに切り出してある。
        auto uniquify = [&](std::string n) -> std::string
        {
            auto& reg = m_scene->GetRegistry();
            auto exists = [&](const std::string& q)
            {
                for (auto [e, tag] : reg.view<const NameTag>().each())
                    if (tag.name == q) return true;
                return false;
            };
            if (!exists(n)) return n;
            std::string stem = n;
            auto p = stem.rfind(" (");
            if (p != std::string::npos && stem.back() == ')')
                stem = stem.substr(0, p);
            for (int i = 1; i < 1000; ++i)
            {
                std::string cand = stem + " (" + std::to_string(i) + ")";
                if (!exists(cand)) return cand;
            }
            return n;
        };

        for (auto& req : spawns)
        {
            // MCP 由来なら、ここで積まれる生成の Undo を「AI: <method>」1 エントリへまとめる
            // （トランザクション中ならそちらへ）。人の D&D / メニュー生成（client==0）は素通し。
            McpUndoRouter::CallScope undoScope(m_editorCtx->mcpUndo, req.mcp.client != 0,
                                               req.mcp.method, McpNowSec());
            // 後のフレームで実行される生成の起点を正しく記録する（W05-02 の依頼）
            EditOriginScope originScope(req.mcp.client ? EditOrigin::Mcp : EditOrigin::Human);
            std::string name = std::filesystem::path(req.modelPath).stem().string();
            if (!req.name.empty()) name = req.name;   // MCP 等からの任意名で上書き

            // マーカー生成物は stem だと "__primitive_box__" がそのまま名前になるので人間向けへ
            if (req.name.empty())
            {
                if      (req.modelPath == "__primitive_box__")    name = "Box";
                else if (req.modelPath == "__primitive_sphere__") name = "Sphere";
                else if (req.modelPath == "__primitive_plane__")  name = "Plane";
                else if (req.modelPath == "__empty__")            name = "Empty";
                else if (req.modelPath == "__camera__")           name = "Camera";
                else if (req.modelPath == "__directional_light__") name = "DirectionalLight";
                else if (req.modelPath == "__point_light__")      name = "PointLight";
                else if (req.modelPath == "__spot_light__")       name = "SpotLight";
                else if (req.modelPath == "__area_light_rect__")  name = "AreaLight";
                else if (req.modelPath == "__area_light_disk__")  name = "AreaLightDisk";
                else if (req.modelPath == "__area_light_tube__")  name = "AreaLightTube";
                else if (req.modelPath == "__particle_emitter__") name = "ParticleEmitter";
                else if (req.modelPath == "__trigger__")          name = "Trigger";
                else if (req.modelPath == "__decal__")            name = "Decal";
                else if (req.modelPath == "__water__")            name = "Water";
            }
            name = uniquify(name);
            entt::entity spawnedEntity = entt::null;
            entt::entity mcpPrefabRoot = entt::null;          // prefab 経路の MCP 応答用ルート
            std::vector<entt::entity> mcpPrefabAll;           // prefab 経路の全 entity
            entt::entity mcpUiPrimary = entt::null;           // __ui_*__ 経路の MCP 応答用本体
            std::vector<entt::entity> mcpUiCreated;           // 同・生成された全 entity(ラベル子等)

            if (req.modelPath == "__primitive_box__")
            {
                auto e = m_scene->SpawnBox(name, req.position);
                spawnedEntity = e.GetHandle();
            }
            else if (req.modelPath == "__primitive_sphere__")
            {
                // 新しく作る球だけ分割数を上げる（BUG-45）。読み込み経路は既定の 16x16 のまま。
                auto e = m_scene->SpawnSphere(name, req.position, 0.5f,
                                              Scene::kSphereSlicesNew, Scene::kSphereStacksNew);
                // 分割数を保存 / 複製 / Undo で引き継ぐ（applied=true＝メッシュは今の値で作成済み）。
                m_scene->GetRegistry().emplace_or_replace<SphereSubdiv>(
                    e.GetHandle(), SphereSubdiv{ Scene::kSphereSlicesNew, Scene::kSphereStacksNew, true });
                spawnedEntity = e.GetHandle();
            }
            else if (req.modelPath == "__primitive_plane__")
            {
                auto e = m_scene->SpawnPlane(name, req.position,
                                             req.planeSize > 0.0f ? req.planeSize : 50.0f,
                                             /*gridShader=*/false, req.planeSubdivisions);
                spawnedEntity = e.GetHandle();
            }
            else if (req.modelPath == "__empty__")
            {
                auto& reg = m_scene->GetRegistry();
                auto e = reg.create();
                reg.emplace<NameTag>(e, NameTag{name});
                // MCP の position 指定を反映（デフォルト Transform だと (0,0,0) 固定になってた）
                reg.emplace<Transform>(e, Transform{req.position, {0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}});
                spawnedEntity = e;
            }
            else if (req.modelPath == "__camera__")
            {
                auto& reg = m_scene->GetRegistry();
                auto e = reg.create();
                reg.emplace<NameTag>(e, NameTag{name});
                reg.emplace<Transform>(e, Transform{req.position, {0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}});
                // 他にアクティブカメラがなければ自動で isActive=true
                bool hasActive = false;
                for (auto [oe, oc] : reg.view<const CameraComponent>().each())
                    if (oc.isActive) { hasActive = true; break; }
                reg.emplace<CameraComponent>(e, CameraComponent{60.0f, 0.1f, 1000.0f, !hasActive});
                spawnedEntity = e;
            }
            else if (req.modelPath == "__directional_light__")
            {
                auto& reg = m_scene->GetRegistry();
                auto e = reg.create();
                reg.emplace<NameTag>(e, NameTag{name});
                reg.emplace<Transform>(e, Transform{req.position, {-30.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}});
                reg.emplace<DirectionalLight>(e, DirectionalLight{{0.0f, -1.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, 1.0f});
                spawnedEntity = e;
            }
            else if (req.modelPath == "__point_light__")
            {
                auto& reg = m_scene->GetRegistry();
                auto e = reg.create();
                reg.emplace<NameTag>(e, NameTag{name});
                reg.emplace<Transform>(e, Transform{req.position, {0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}});
                reg.emplace<PointLight>(e, PointLight{{1.0f, 1.0f, 1.0f}, 1.0f, 10.0f});
                spawnedEntity = e;
            }
            else if (req.modelPath == "__spot_light__")
            {
                auto& reg = m_scene->GetRegistry();
                auto e = reg.create();
                reg.emplace<NameTag>(e, NameTag{name});
                reg.emplace<Transform>(e, Transform{req.position, {-60.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}});
                reg.emplace<SpotLight>(e, SpotLight{});
                spawnedEntity = e;
            }
            else if (req.modelPath == "__area_light_rect__" || req.modelPath == "__area_light_disk__" || req.modelPath == "__area_light_tube__")
            {
                // W3-C4: 面光源。向きは放射の法線 = +Z。X 軸まわり +90°で真下（天井灯）を向く。
                auto& reg = m_scene->GetRegistry();
                auto e = reg.create();
                reg.emplace<NameTag>(e, NameTag{name});
                reg.emplace<Transform>(e, Transform{req.position, {90.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}});
                dx12e::AreaLight al;
                if (req.modelPath == "__area_light_disk__") { al.shape = dx12e::AreaLightShape::Disk; al.width = 1.0f; }
                else if (req.modelPath == "__area_light_tube__") { al.shape = dx12e::AreaLightShape::Tube; al.width = 2.0f; al.height = 0.1f; }
                else { al.width = 2.0f; al.height = 1.0f; }
                reg.emplace<dx12e::AreaLight>(e, al);
                spawnedEntity = e;
            }
            else if (req.modelPath == "__gimmick_spike__" || req.modelPath == "__gimmick_slide__" ||
                     req.modelPath == "__gimmick_wall__")
            {
                // ステージギミックのプリセット: 着色ボックス + Gimmick コンポーネント
                auto& reg = m_scene->GetRegistry();
                Gimmick g;
                const char* nm = "Gimmick";
                float sx = 2.0f, sy = 1.4f, sz = 1.2f, cr = 0.86f, cg = 0.16f, cb = 0.12f;
                if (req.modelPath == "__gimmick_spike__")
                {
                    nm = "Spike"; g.kind = 1; g.period = 3.6f; g.amplitude = 1.6f;
                    g.threshold = 0.5f; g.deadly = true;
                    sx = 2.0f; sy = 1.4f; sz = 1.2f; cr = 0.86f; cg = 0.16f; cb = 0.12f;
                }
                else if (req.modelPath == "__gimmick_slide__")
                {
                    nm = "SlideWall"; g.kind = 2; g.period = 5.0f; g.amplitude = 3.8f;
                    sx = 5.2f; sy = 1.5f; sz = 1.1f; cr = 0.72f; cg = 0.40f; cb = 0.14f;
                }
                else
                {
                    nm = "Wall"; g.kind = 0;
                    sx = 4.0f; sy = 1.6f; sz = 1.0f; cr = 0.30f; cg = 0.32f; cb = 0.40f;
                }
                auto e = m_scene->SpawnBox(nm, req.position);
                auto h = e.GetHandle();
                reg.get<Transform>(h).scale = {sx, sy, sz};
                // 共有 Mesh は塗らずエンティティ毎のティントとして持つ（setColor と同じ理由）
                if (auto* mr = reg.try_get<MeshRenderer>(h))
                { mr->colorTint = {cr, cg, cb, 1.0f}; mr->hasColorTint = true;
                  mr->instanceColor = mr->colorTint; }
                reg.emplace<Gimmick>(h, g);
                spawnedEntity = h;
            }
            else if (req.modelPath == "__particle_emitter__")
            {
                // 配置エフェクト: 空エンティティ + ParticleEmitter（エディタで即プレビュー表示）
                auto& reg = m_scene->GetRegistry();
                auto e = reg.create();
                reg.emplace<NameTag>(e, NameTag{name});
                reg.emplace<Transform>(e, Transform{req.position, {0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}});
                // layers が空の放出器は「何も出さない」ので既定のレイヤーを 1 枚入れる（Components.h の取り決め）。
                ParticleEmitter pe;
                pe.layers.emplace_back();
                pe.layers.back().name = "Layer 1";
                reg.emplace<ParticleEmitter>(e, std::move(pe));
                spawnedEntity = e;
            }
            else if (req.modelPath == "__trigger__")
            {
                // イベント範囲: 空エンティティ + Trigger（Inspector でアクションを組む）
                auto& reg = m_scene->GetRegistry();
                auto e = reg.create();
                reg.emplace<NameTag>(e, NameTag{name});
                reg.emplace<Transform>(e, Transform{req.position, {0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}});
                reg.emplace<Trigger>(e, Trigger{});
                spawnedEntity = e;
            }
            else if (req.modelPath == "__water__")
            {
                // 水面（W1）: 空エンティティ + WaterBody（湖のプリセット）。Transform の y が水面の高さ。
                auto& reg = m_scene->GetRegistry();
                auto e = reg.create();
                reg.emplace<NameTag>(e, NameTag{name});
                reg.emplace<Transform>(e, Transform{req.position, {0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}});
                WaterBody wb;
                water::ApplyPreset(wb, "lake");
                wb.size = {80.0f, 80.0f};
                reg.emplace<WaterBody>(e, wb);
                spawnedEntity = e;
            }
            else if (req.modelPath == "__decal__")
            {
                // 投影デカール: 空エンティティ + DecalComponent。
                // scale が投影ボックスなので、床向けに「広く薄く」を既定にする。
                auto& reg = m_scene->GetRegistry();
                auto e = reg.create();
                reg.emplace<NameTag>(e, NameTag{name});
                reg.emplace<Transform>(e, Transform{req.position, {0.0f, 0.0f, 0.0f}, {1.0f, 2.0f, 1.0f}});
                reg.emplace<DecalComponent>(e, DecalComponent{});
                spawnedEntity = e;
            }
            else if (req.modelPath == "__ui_canvas__" || req.modelPath == "__ui_image__" ||
                     req.modelPath == "__ui_text__"   || req.modelPath == "__ui_button__" ||
                     req.modelPath == "__ui_slider__" || req.modelPath == "__ui_toggle__" ||
                     req.modelPath == "__ui_scrollview__")
            {
                // ゲーム内UI: Canvas はルートに単体生成。Image/Text/Button は
                // 「選択中エンティティが UI ツリー内（自身か祖先に UICanvas）ならその子 →
                //  無ければシーン最初の UICanvas の子 → UICanvas 不在なら自動生成して子」に配置。
                auto& reg = m_scene->GetRegistry();
                std::vector<entt::entity> created;      // 生成順（root 先頭）。複数生成時の Undo 用
                entt::entity uiPrimary = entt::null;    // ユーザーが要求した本体（選択用）

                auto makeUiEntity = [&](const std::string& entName, entt::entity parent)
                {
                    auto e = reg.create();
                    reg.emplace<NameTag>(e, NameTag{entName});
                    Transform t{};
                    t.parent = parent;
                    reg.emplace<Transform>(e, t);
                    created.push_back(e);
                    return e;
                };

                if (req.modelPath == "__ui_canvas__")
                {
                    auto e = makeUiEntity(req.name.empty() ? std::string("UICanvas") : req.name,
                                          entt::null);
                    reg.emplace<UICanvas>(e, UICanvas{});
                    uiPrimary = e;
                }
                else
                {
                    // 配置先の親を解決（MCP の明示指定 > 選択中の UI ツリー > 最初の Canvas > 自動生成）
                    entt::entity uiParent = entt::null;
                    if (req.parent != entt::null && reg.valid(req.parent))
                    {
                        uiParent = req.parent;
                    }
                    else
                    {
                        const entt::entity sel = m_editorCtx->selectedEntity;
                        entt::entity it = sel;
                        for (int guard = 0; guard < 64 && it != entt::null && reg.valid(it); ++guard)
                        {
                            if (reg.all_of<UICanvas>(it))
                            {
                                // 入れ物（Canvas / ScrollView）が選択されていれば、その子にする。
                                // それ以外の UI 要素（直前に作った Image 等）が選択されているときは、
                                // 入れ子の鎖にならないよう、その要素の親に兄弟として付ける。
                                if (reg.all_of<UICanvas>(sel) || reg.all_of<UIScrollView>(sel))
                                {
                                    uiParent = sel;
                                }
                                else
                                {
                                    const auto* st = reg.try_get<Transform>(sel);
                                    uiParent = (st && st->parent != entt::null && reg.valid(st->parent))
                                                   ? st->parent : it;
                                }
                                break;
                            }
                            const auto* t = reg.try_get<Transform>(it);
                            it = t ? t->parent : entt::null;
                        }
                    }
                    if (uiParent == entt::null)
                    {
                        auto canvasView = reg.view<const UICanvas>();
                        if (canvasView.begin() != canvasView.end())
                            uiParent = *canvasView.begin();
                    }
                    if (uiParent == entt::null)
                    {
                        auto c = makeUiEntity("UICanvas", entt::null);
                        reg.emplace<UICanvas>(c, UICanvas{});
                        uiParent = c;
                    }

                    if (req.modelPath == "__ui_image__")
                    {
                        auto e = makeUiEntity(req.name.empty() ? std::string("UIImage") : req.name,
                                              uiParent);
                        reg.emplace<UIRect>(e, UIRect{});
                        reg.emplace<UIImage>(e, UIImage{});
                        uiPrimary = e;
                    }
                    else if (req.modelPath == "__ui_text__")
                    {
                        auto e = makeUiEntity(req.name.empty() ? std::string("UIText") : req.name,
                                              uiParent);
                        UIRect r{};
                        r.offsetMin = {-120.0f, -25.0f};
                        r.offsetMax = { 120.0f,  25.0f};
                        reg.emplace<UIRect>(e, r);
                        reg.emplace<UIText>(e, UIText{});
                        uiPrimary = e;
                    }
                    else if (req.modelPath == "__ui_scrollview__")
                    {
                        // スクロールビュー: UIRect(枠) + UIScrollView + 薄い背景 UIImage。
                        // 子はこの下にぶら下げる(UIエディタの階層ツリーで D&D)。
                        auto e = makeUiEntity(req.name.empty() ? std::string("UIScrollView")
                                                               : req.name, uiParent);
                        UIRect r{};
                        r.offsetMin = {-160.0f, -120.0f};
                        r.offsetMax = { 160.0f,  120.0f};
                        reg.emplace<UIRect>(e, r);
                        UIImage bg{};
                        bg.color = {0.0f, 0.0f, 0.0f, 0.25f};   // 枠が分かる薄い背景
                        bg.cornerRadius  = 6.0f;
                        bg.raycastBlock  = false;               // 背面のボタンを邪魔しない
                        reg.emplace<UIImage>(e, bg);
                        reg.emplace<UIScrollView>(e, UIScrollView{});
                        uiPrimary = e;
                    }
                    else if (req.modelPath == "__ui_slider__")
                    {
                        // スライダー: UIRect(横長) + UISlider（見た目は自前描画なので UIImage 不要）
                        auto e = makeUiEntity(req.name.empty() ? std::string("UISlider") : req.name,
                                              uiParent);
                        UIRect r{};
                        r.offsetMin = {-140.0f, -14.0f};
                        r.offsetMax = { 140.0f,  14.0f};
                        reg.emplace<UIRect>(e, r);
                        reg.emplace<UISlider>(e, UISlider{});
                        uiPrimary = e;
                    }
                    else if (req.modelPath == "__ui_toggle__")
                    {
                        // トグル: UIRect(正方形の箱) + UIToggle + 右隣に子ラベル UIText
                        auto e = makeUiEntity(req.name.empty() ? std::string("UIToggle") : req.name,
                                              uiParent);
                        UIRect r{};
                        r.offsetMin = {-18.0f, -18.0f};
                        r.offsetMax = { 18.0f,  18.0f};
                        reg.emplace<UIRect>(e, r);
                        reg.emplace<UIToggle>(e, UIToggle{});
                        uiPrimary = e;

                        auto label = makeUiEntity("Label", e);
                        UIRect lr{};
                        lr.anchorMin = {1.0f, 0.5f};   // 箱の右端に添える
                        lr.anchorMax = {1.0f, 0.5f};
                        lr.offsetMin = {10.0f, -14.0f};
                        lr.offsetMax = {210.0f, 14.0f};
                        reg.emplace<UIRect>(label, lr);
                        UIText lt{};
                        lt.text  = "トグル";
                        lt.alignH = 0;   // 左寄せ
                        reg.emplace<UIText>(label, lt);
                    }
                    else   // __ui_button__
                    {
                        // ボタン一式: UIRect + UIImage + UIButton + 子に UIText（ラベル）
                        auto e = makeUiEntity(req.name.empty() ? std::string("UIButton") : req.name,
                                              uiParent);
                        UIRect r{};
                        r.offsetMin = {-110.0f, -32.0f};
                        r.offsetMax = { 110.0f,  32.0f};
                        reg.emplace<UIRect>(e, r);
                        UIImage img{};
                        img.color = {0.22f, 0.35f, 0.62f, 1.0f};   // ラベルが読める濃さの青系
                        img.cornerRadius = 8.0f;
                        reg.emplace<UIImage>(e, img);
                        reg.emplace<UIButton>(e, UIButton{});
                        uiPrimary = e;

                        auto label = makeUiEntity("Label", e);
                        UIRect lr{};
                        lr.anchorMin = {0.0f, 0.0f};   // 親ボタン全面にストレッチ
                        lr.anchorMax = {1.0f, 1.0f};
                        lr.offsetMin = {0.0f, 0.0f};
                        lr.offsetMax = {0.0f, 0.0f};
                        reg.emplace<UIRect>(label, lr);
                        UIText lt{};
                        lt.text = "ボタン";
                        reg.emplace<UIText>(label, lt);
                    }
                }

                // Undo: 単体は下の共通 SpawnEntityCommand、複数生成（Canvas 自動生成 / Button の
                // ラベル子）はサブツリー対応の SpawnPrefabCommand でまとめて積む
                if (created.size() == 1)
                {
                    spawnedEntity = created[0];
                }
                else if (!created.empty())
                {
                    // 選択は生成の後処理（人の操作のときだけ mcpUiPrimary を選ぶ）。MCP の生成では変えない
                    m_editorCtx->undoSystem.PushCommand(
                        std::make_unique<SpawnPrefabCommand>(
                            m_scene.get(), PathResolver::AssetsDir(), created));
                }
                // MCP 応答用（単体でも複数でも「本体 + 生成された全 id」を返す）
                mcpUiPrimary = (uiPrimary != entt::null) ? uiPrimary
                             : (created.empty() ? entt::null : created[0]);
                mcpUiCreated = created;
            }
            else if (std::filesystem::path(req.modelPath).extension().string() == ".prefab")
            {
                // プレハブ（再利用テンプレート）を展開。子も含めてサブツリーごと生成する。
                // MCP spawn_prefab は assets 相対で来る(エディタUI経由は絶対)。相対のままだと
                // InstantiatePrefab のディスクフォールバックが CWD 基準になり開けないので絶対化する。
                std::string prefabPath = req.modelPath;
                if (std::filesystem::path(prefabPath).is_relative())
                    prefabPath = PathResolver::AssetsDir() + prefabPath;
                std::vector<entt::entity> all;
                entt::entity root = SceneSerializer::InstantiatePrefab(
                    *m_scene, prefabPath, PathResolver::AssetsDir(), &all);
                if (root != entt::null)
                {
                    auto& reg = m_scene->GetRegistry();
                    if (reg.all_of<Transform>(root))
                        reg.get<Transform>(root).position = req.position;

                    // ★要求された名前をルートへ付ける。ここが抜けていたので
                    //   dx12_spawn_prefab {name:"Enemy_A"} は {"ok":true,"name":"Enemy_A"} を
                    //   返しつつ実体は "enemy (3)" のままで、以後 name 指定の find_entity /
                    //   set_component が全部外れた（dx12_scatter の報告も丸ごと嘘になる）。
                    //   ユニーク化はプレハブ展開**後**に判定する（展開で名前が増えるため）。
                    if (!req.name.empty())
                    {
                        name = uniquify(req.name);
                        reg.get_or_emplace<NameTag>(root).name = name;
                    }
                    else if (reg.all_of<NameTag>(root))
                    {
                        name = reg.get<NameTag>(root).name;   // 応答は実体に合わせる
                    }

                    // UI エディタのキャンバスへドロップされた UI プレハブ:
                    // 親を指定の UI ノードにして、ドロップ位置（キャンバス px）へ移す。
                    // 矩形サイズはプレハブが持っているものを維持し、中心だけを合わせる。
                    if (req.placeInUiCanvas && req.parent != entt::null && reg.valid(req.parent))
                    {
                        if (reg.all_of<Transform>(root))
                            reg.get<Transform>(root).parent = req.parent;
                        if (auto* rect = reg.try_get<UIRect>(root))
                        {
                            // 親矩形の解決を通さずに済むよう、アンカーを左上に寄せて
                            // offset をキャンバス絶対座標として扱う（ドロップ直後の見た目を確定させる）
                            const f32 w = rect->offsetMax.x - rect->offsetMin.x;
                            const f32 h = rect->offsetMax.y - rect->offsetMin.y;
                            rect->anchorMin = {0.0f, 0.0f};
                            rect->anchorMax = {0.0f, 0.0f};
                            rect->offsetMin = {req.uiCanvasPos.x - w * 0.5f,
                                               req.uiCanvasPos.y - h * 0.5f};
                            rect->offsetMax = {rect->offsetMin.x + w, rect->offsetMin.y + h};
                        }
                    }
                    // 選択は生成の後処理（人の操作のときだけ mcpPrefabRoot を選ぶ）。MCP の spawn_prefab では変えない
                    m_editorCtx->undoSystem.PushCommand(
                        std::make_unique<SpawnPrefabCommand>(
                            m_scene.get(), PathResolver::AssetsDir(), all));
                    Logger::Info("Prefab instantiated ({} entities): {}", all.size(), req.modelPath);
                    mcpPrefabRoot = root;          // MCP 応答にルート + 全 id を返す
                    mcpPrefabAll  = std::move(all);
                }
                // spawnedEntity は null のまま（独自に Undo を積んだので下の汎用 SpawnEntityCommand はスキップ）
            }
            else
            {
                // 拡張子で振り分ける。画像を Assimp（モデルローダ）に食わせると
                // インポータ総当たりでフリーズ→クラッシュするため、モデル拡張子のみ Spawn へ。
                std::string ext = std::filesystem::path(req.modelPath).extension().string();
                for (auto& ch : ext) if (ch >= 'A' && ch <= 'Z') ch += 32;   // 小文字化
                auto extIs = [&ext](std::initializer_list<const char*> list) {
                    for (const char* s : list) if (ext == s) return true;
                    return false;
                };

                if (extIs({".png", ".jpg", ".jpeg", ".bmp", ".tga", ".dds", ".gif"}))
                {
                    // 画像 → ワールド空間の 2D スプライトとして配置（texturePath は assets 相対の規約）。
                    // D&D は絶対パス・MCP spawn_model は assets 相対で来るので両対応。
                    std::string relStr;
                    const std::filesystem::path inPath(req.modelPath);
                    if (inPath.is_absolute())
                    {
                        std::error_code rec;
                        auto rel = std::filesystem::relative(inPath, PathResolver::AssetsDir(), rec);
                        relStr = rec ? std::string() : rel.generic_string();
                    }
                    else
                    {
                        relStr = inPath.generic_string();
                    }
                    if (relStr.empty() || relStr.rfind("..", 0) == 0)
                    {
                        Logger::Warn("ドロップされた画像が assets/ の外にあるため、スプライトとして配置できません: {}",
                                     req.modelPath);
                    }
                    else
                    {
                        auto& reg = m_scene->GetRegistry();
                        auto e = reg.create();
                        reg.emplace<NameTag>(e, NameTag{name});
                        // 床(Y=0)ドロップだと Z ファイトするので、既定サイズ(1)の半分だけ持ち上げる
                        DirectX::XMFLOAT3 pos = req.position;
                        pos.y += 0.5f;
                        reg.emplace<Transform>(e, Transform{pos, {0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}});
                        Sprite2D sp{};
                        sp.texturePath = relStr;
                        sp.worldSpace  = true;
                        sp.billboard   = false;   // 既定はTransformの回転に従う（ビルボードはInspectorでON可）
                        reg.emplace<Sprite2D>(e, sp);
                        spawnedEntity = e;
                        Logger::Info("Placed world sprite: {}", relStr);
                    }
                }
                else if (extIs({".gltf", ".glb", ".obj", ".fbx", ".dae", ".stl", ".ply", ".3ds", ".vgeo"}))
                {
                    // MCP spawn_model は assets 相対で来る(D&D は絶対)。相対のままだと
                    // VfsIOSystem のディスクフォールバックが CWD 基準になり開けないので絶対化する。
                    std::string modelPath = req.modelPath;
                    if (std::filesystem::path(modelPath).is_relative())
                        modelPath = PathResolver::AssetsDir() + modelPath;
                    auto entity = m_scene->Spawn(name, modelPath, req.position);

                    // ★スケールは 1 のまま = ファイルが持っている実寸で置く（D&D も MCP も）。
                    //   昔ここに「AABB から自動スケーリング」と称して *無条件に* scale=0.01 を
                    //   入れる処理があった(maxExtent は計算するだけで捨てていた)。実体は
                    //   Fox.glb(約 155 単位)に合わせた決め打ちで、DamagedHelmet.glb(約 1.9m)は
                    //   2cm、1m の立方体は 1cm になっていた = 「モデルが極端に小さく読まれる」バグ。
                    //   単位の正規化は ModelLoader 側(FBX の cm→m)で済ませてあるので、
                    //   ここで見た目合わせをしてはいけない（オーサリングされた寸法が壊れる）。
                    //
                    //   ★ここに昔あった「glTF/glb は Z-up なので X 軸 90 度回転」も削除済み(B13)。
                    //     glTF 2.0 は仕様上 Y-up 固定で、assimp も軸変換を一切足さない。
                    //     Z-up でオーサリングされたファイル(CesiumMan.glb 等)は自分の中に
                    //     変換ノード("Z_UP")を持っており、それは ModelLoader が
                    //     BoneNode::preTransform として畳み込む。
                    spawnedEntity = entity.GetHandle();
                }
                else
                {
                    Logger::Warn("未対応のファイルがシーンにドロップされたためスキップしました: {} "
                                 "（モデル: gltf/glb/obj/fbx/dae/stl/ply/3ds, 画像: png/jpg/bmp/tga/dds）",
                                 req.modelPath);
                }
            }

            // MCP create_entity の parent / parentName（3D の種別）。UI 要素は上の分岐で親を解決済み。
            // set_parent と同じく、position は親からの相対（ローカル）として扱う。
            if (spawnedEntity != entt::null && req.mcp.client != 0 && req.parent != entt::null
                && req.modelPath.rfind("__", 0) == 0 && req.modelPath.rfind("__ui_", 0) != 0)
            {
                auto& preg = m_scene->GetRegistry();
                if (preg.valid(req.parent) && preg.valid(spawnedEntity) && req.parent != spawnedEntity)
                    preg.get_or_emplace<Transform>(spawnedEntity).parent = req.parent;
            }

            // Undo に Spawn コマンドを積む
            if (spawnedEntity != entt::null)
            {
                m_editorCtx->undoSystem.PushCommand(
                    std::make_unique<SpawnEntityCommand>(
                        m_scene.get(), PathResolver::AssetsDir(), spawnedEntity));
            }
            Logger::Info("Spawned: {}", name);

            // 人の操作（ヒエラルキーの「＋」/ Ctrl+K / .glb のダブルクリック等）で作ったものは、
            // 新しいエンティティ（階層なら親）を選択してヒエラルキーで見せる。MCP は選択を変えない。
            if (req.mcp.client == 0)
            {
                auto& selReg = m_scene->GetRegistry();
                entt::entity sel = entt::null;
                if (mcpPrefabRoot != entt::null)                                   sel = mcpPrefabRoot;
                else if (mcpUiPrimary != entt::null && selReg.valid(mcpUiPrimary)) sel = mcpUiPrimary;
                else if (spawnedEntity != entt::null && selReg.valid(spawnedEntity)) sel = spawnedEntity;
                if (sel != entt::null)
                {
                    m_editorCtx->Select(sel);
                    m_editorCtx->revealInHierarchy = true;
                }
            }

            // MCP create_entity / spawn_model / spawn_prefab の遅延応答(本物の entityId を返す)。
            if (req.mcp.client != 0)
            {
                auto& reg = m_scene->GetRegistry();
                if (mcpPrefabRoot != entt::null)
                {
                    nlohmann::json ids = nlohmann::json::array();
                    for (auto a : mcpPrefabAll) ids.push_back(static_cast<u32>(a));
                    CompleteMcp(Sub<McpIoState>().bridge.get(), req.mcp,
                        nlohmann::json{{"entityId", static_cast<u32>(mcpPrefabRoot)},
                                       {"rootEntityId", static_cast<u32>(mcpPrefabRoot)},
                                       {"entityIds", ids}, {"name", name},
                                       {"sceneGeneration", m_sceneGeneration}});
                    if (!req.mcp.idempotencyKey.empty())
                        Sub<McpJobState>().idempotency[req.mcp.idempotencyKey] = static_cast<u32>(mcpPrefabRoot);
                }
                else if (mcpUiPrimary != entt::null && reg.valid(mcpUiPrimary))
                {
                    // UI 要素: 本体 id + 一緒に生成された全 id(自動 Canvas / ラベル子)を返す
                    nlohmann::json ids = nlohmann::json::array();
                    for (auto a : mcpUiCreated) ids.push_back(static_cast<u32>(a));
                    CompleteMcp(Sub<McpIoState>().bridge.get(), req.mcp,
                        nlohmann::json{{"entityId", static_cast<u32>(mcpUiPrimary)},
                                       {"entityIds", ids}, {"name", name},
                                       {"sceneGeneration", m_sceneGeneration}});
                    if (!req.mcp.idempotencyKey.empty())
                        Sub<McpJobState>().idempotency[req.mcp.idempotencyKey] = static_cast<u32>(mcpUiPrimary);
                }
                else if (spawnedEntity != entt::null && reg.valid(spawnedEntity))
                {
                    CompleteMcp(Sub<McpIoState>().bridge.get(), req.mcp,
                        nlohmann::json{{"entityId", static_cast<u32>(spawnedEntity)},
                                       {"name", name}, {"sceneGeneration", m_sceneGeneration}});
                    if (!req.mcp.idempotencyKey.empty())
                        Sub<McpJobState>().idempotency[req.mcp.idempotencyKey] = static_cast<u32>(spawnedEntity);
                }
                else
                {
                    FailMcp(Sub<McpIoState>().bridge.get(), req.mcp, McpErr::Internal,
                            "spawn failed (model load error? check dx12_get_log): " + req.modelPath);
                }
            }
        }
    }

    // ---- MCP 由来のアセット再読込（dx12_reload_assets）----
    // テクスチャ/モデルのロードは GPU アップロードを伴うので、記録中の cmdList があるここで走らせる。
    ProcessMcpAssetReloads(nativeCmdList);
    // ---- 仮想ジオメトリの自動 cook が終わったモデルを差し替える（仮の箱 → .vgeo のプロキシ + VG / 対象外なら通常メッシュ）----
    ProcessVgAutoSwaps(nativeCmdList);

    // ---- MCP 由来の地形 / スカルプト生成（GPU メッシュ構築に cmdList が要るのでフレーム境界）----
    // pendingSpawns と同じ流儀。生成後に本物の entityId を遅延応答で返す。
    if (!m_editorCtx->mcpProcCreates.empty() && m_engineMode == EngineMode::Editor)
    {
        auto procReqs = std::move(m_editorCtx->mcpProcCreates);
        m_editorCtx->mcpProcCreates.clear();

        // Scene の内部 cmdList を今フレームのものに更新（pendingSpawns と同じ理由）
        m_scene->Initialize(m_resourceManager.get(), m_graphicsDevice.get(),
                            m_srvHeap.get(), nativeCmdList);
        auto& reg = m_scene->GetRegistry();

        for (const auto& req : procReqs)
        {
            McpUndoRouter::CallScope undoScope(m_editorCtx->mcpUndo, req.mcp.client != 0,
                                               req.mcp.method, McpNowSec());
            Entity      created{};
            std::string err;

            if (req.kind == McpPendingProcCreate::Kind::Terrain)
            {
                Terrain tp;
                tp.resolution = req.resolution;
                tp.worldSize  = req.worldSize;
                tp.maxHeight  = req.maxHeight;
                created = m_scene->SpawnTerrain(req.name, req.position, tp, nativeCmdList);
            }
            else if (req.kind == McpPendingProcCreate::Kind::Sculpt)
            {
                SculptMesh sp;   // meshPath 空 = 素体から作る
                created = m_scene->SpawnSculpt(req.name, req.position, sp,
                                               static_cast<SculptPrimitive>(req.primitive),
                                               req.subdivisions, req.size, nativeCmdList);
            }
            else   // SculptFromEntity: 既存モデルを「彫れるコピー」にする（元アセットは読むだけ）
            {
                if (!reg.valid(req.source))
                {
                    err = "source entity is gone (シーンを開き直した？ dx12_list_entities で取り直してくれ)";
                }
                else
                {
                    auto data = std::make_shared<SculptMeshData>();
                    if (!SculptPanel::MakeEditable(reg, req.source, *data))
                    {
                        err = "this model has no CPU vertex cache, so it cannot be made editable "
                              "(dx12_sculpt_create で素体から彫るか、別のモデルを使ってくれ)";
                    }
                    else
                    {
                        Transform         srcTf{};
                        DirectX::XMFLOAT3 pos{0.0f, 0.0f, 0.0f};
                        if (reg.all_of<Transform>(req.source))
                        {
                            srcTf = reg.get<Transform>(req.source);
                            pos   = srcTf.position;
                        }
                        SculptMesh sp;   // 素体は最小で作って直後に差し替える（SculptPanel と同じ手順）
                        created = m_scene->SpawnSculpt(req.name, pos, sp,
                                                       SculptPrimitive::Plane, 1u, 1.0f, nativeCmdList);
                        if (created.IsValid())
                        {
                            auto& sc = created.GetComponent<SculptMesh>();
                            sc._data = data;
                            sc.MarkDirty();
                            if (created.HasComponent<Transform>())
                            {
                                Transform&         tf          = created.GetComponent<Transform>();
                                const entt::entity keepParent = tf.parent;
                                tf        = srcTf;   // 元モデルと同じ姿勢へ（頂点はローカルのまま焼いてある）
                                tf.parent = keepParent;
                            }
                            m_scene->RebuildSculptMesh(created.GetHandle(), nativeCmdList);
                        }
                    }
                }
            }

            if (created.IsValid())
            {
                m_editorCtx->undoSystem.PushCommand(
                    std::make_unique<SpawnEntityCommand>(
                        m_scene.get(), PathResolver::AssetsDir(), created.GetHandle()));
                m_editorCtx->Select(created.GetHandle());
            }

            if (req.mcp.client != 0)
            {
                if (created.IsValid())
                {
                    const entt::entity ce = created.GetHandle();
                    nlohmann::json r{
                        {"entityId", static_cast<u32>(ce)},
                        {"name", reg.all_of<NameTag>(ce) ? reg.get<NameTag>(ce).name : req.name},
                        {"created", true},
                        {"sceneGeneration", m_sceneGeneration}};
                    if (req.kind == McpPendingProcCreate::Kind::Terrain)
                    {
                        const Terrain& t = reg.get<Terrain>(ce);
                        r["resolution"] = t.resolution;
                        r["worldSize"]  = t.worldSize;
                        r["maxHeight"]  = t.maxHeight;
                        r["note"] = "平坦な地形を作った(静的コライダー付き)。"
                                    "次は dx12_terrain_generate で山を作るか dx12_terrain_sculpt で彫る。";
                    }
                    else
                    {
                        const auto* sc = reg.try_get<SculptMesh>(ce);
                        r["vertexCount"]   = (sc && sc->_data) ? sc->_data->VertexCount()   : size_t{0};
                        r["triangleCount"] = (sc && sc->_data) ? sc->_data->TriangleCount() : size_t{0};
                        if (req.kind == McpPendingProcCreate::Kind::SculptFromEntity)
                            r["sourceEntityId"] = static_cast<u32>(req.source);
                        r["note"] = "dx12_sculpt_brush で彫る。当てる場所は dx12_pick / "
                                    "dx12_raycast_precise が返す worldPos をそのまま position に渡すのが確実。";
                    }
                    CompleteMcp(Sub<McpIoState>().bridge.get(), req.mcp, std::move(r));
                }
                else
                {
                    FailMcp(Sub<McpIoState>().bridge.get(), req.mcp, McpErr::Internal,
                            err.empty() ? "failed to create the procedural mesh (dx12_get_log を確認してくれ)"
                                        : err);
                }
            }
        }
    }

    // グループ化（Ctrl+G / 右クリック）: 選択をまとめる空の親を作ってぶら下げる。
    // 親は原点・無回転・スケール1なので子のワールド行列は変わらない＝見た目は一切動かない。
    if (m_editorCtx->pendingGroupSelection && m_engineMode == EngineMode::Editor)
    {
        m_editorCtx->pendingGroupSelection = false;
        auto& reg = m_scene->GetRegistry();

        // 「選択をフォルダにまとめる」: 整理用のフォルダ（Transform は単位）を作って選択を入れる。ワールド位置は保つ・1 回の Undo。
        if (!hier::TopLevelMembers(reg, m_editorCtx->selectedEntities).empty())
        {
            const size_t n = hier::TopLevelMembers(reg, m_editorCtx->selectedEntities).size();
            const entt::entity folder = hier::CreateFolder(reg, *m_editorCtx, m_editorCtx->selectedEntities);
            m_editorCtx->Select(folder);
            m_editorCtx->requestRenameEntity = folder;   // その場で名前を入力させる
            Logger::Info("フォルダにまとめる: {} 件をまとめました", n);
        }
    }

    // インスタンス群: 選択（2 つ以上）を 1 つの群へまとめる。条件を満たさないものは変換せず、理由をトーストで返す。
    if (m_editorCtx->pendingMakeInstanceGroup && m_engineMode == EngineMode::Editor)
    {
        m_editorCtx->pendingMakeInstanceGroup = false;
        instgroup::ConvertOptions opt;
        for (entt::entity e : m_editorCtx->selectedEntities)
            if (m_scene->GetRegistry().valid(e)) opt.targets.push_back(e);
        if (opt.targets.size() < 2)
        {
            ui::ToastWarn("インスタンス群にまとめるには 2 つ以上のエンティティを選んでください");
        }
        else
        {
            instgroup::ConvertResult r = instgroup::ConvertToGroups(*m_scene, PathResolver::AssetsDir(), opt);
            if (!r.undo.empty())
            {
                m_editorCtx->undoSystem.PushCommand(std::make_unique<InstanceGroupCommand>(
                    m_scene.get(), PathResolver::AssetsDir(), std::move(r.undo), /*exploded=*/false));
                m_editorCtx->selectedEntities.clear();
                if (r.groups.front().entity != entt::null) m_editorCtx->Select(r.groups.front().entity);
                ui::ToastSuccess("インスタンス群にまとめました: " + std::to_string(r.converted) + " 個 → " + std::to_string(r.groupsCreated) + " 群");
            }
            else
            {
                std::string why;
                for (const auto& [reason, n] : r.skipped) { if (!why.empty()) why += " / "; why += reason + " ×" + std::to_string(n); }
                ui::ToastWarn("まとめられませんでした" + (why.empty() ? std::string() : "（" + why + "）"));
            }
            if (!r.skipped.empty())
                for (const auto& [reason, n] : r.skipped) Logger::Info("インスタンス群: 変換しなかった理由: {} ×{}", reason, n);
        }
    }
    // インスタンス群: 選択中の群を個別エンティティへ展開する。
    if (m_editorCtx->pendingExplodeInstanceGroup && m_engineMode == EngineMode::Editor)
    {
        m_editorCtx->pendingExplodeInstanceGroup = false;
        auto& reg = m_scene->GetRegistry();
        std::vector<entt::entity> groups;
        for (entt::entity e : m_editorCtx->selectedEntities)
            if (reg.valid(e) && reg.all_of<InstanceGroup>(e)) groups.push_back(e);
        std::vector<instgroup::GroupUndoRecord> recs;
        u32 created = 0;
        for (entt::entity ge : groups)
        {
            instgroup::ExplodeResult r = instgroup::ExplodeGroup(*m_scene, ge, PathResolver::AssetsDir());
            if (!r.ok) { ui::ToastError("展開できませんでした: " + r.error); continue; }
            created += r.created;
            recs.push_back(std::move(r.undo));
        }
        if (!recs.empty())
        {
            m_editorCtx->undoSystem.PushCommand(std::make_unique<InstanceGroupCommand>(
                m_scene.get(), PathResolver::AssetsDir(), std::move(recs), /*exploded=*/true));
            m_editorCtx->selectedEntities.clear();
            ui::ToastSuccess("個別エンティティへ展開しました: " + std::to_string(created) + " 個");
        }
    }

    // プレハブ書き出し（選択エンティティ + 子孫を assets/prefabs/<name>.prefab へ保存）
    if (m_editorCtx->pendingCreatePrefab != entt::null && m_engineMode == EngineMode::Editor)
    {
        entt::entity root = m_editorCtx->pendingCreatePrefab;
        m_editorCtx->pendingCreatePrefab = entt::null;

        auto& reg = m_scene->GetRegistry();
        if (reg.valid(root) && reg.all_of<NameTag>(root))
        {
            namespace fs = std::filesystem;
            std::string base = reg.get<NameTag>(root).name;
            if (base.empty()) base = "Prefab";
            // UI 要素は assets/prefabs/ui/ へ分ける。UIエディタのパレットがこの階層を直接読むので、
            // 3D プレハブと混ざらないようにしておく。
            const bool isUi = reg.any_of<UIRect, UICanvas>(root);
            fs::path dir = fs::path(PathResolver::AssetsDir()) / "prefabs";
            if (isUi) dir /= "ui";
            std::error_code ec; fs::create_directories(dir, ec);
            fs::path file = dir / (base + ".prefab");
            for (int n = 1; fs::exists(file); ++n)
                file = dir / (base + " (" + std::to_string(n) + ").prefab");

            if (SceneSerializer::SavePrefab(*m_scene, root, file.string(), PathResolver::AssetsDir()))
            {
                // 作った元のエンティティを、そのプレハブの「インスタンス」に格上げする
                // （Unity と同じ挙動。以後この場で編集して「適用」で元へ戻せる）。
                std::string rel = fs::relative(file, fs::path(PathResolver::AssetsDir()), ec)
                                      .generic_string();
                if (ec) rel = file.filename().string();
                reg.emplace_or_replace<PrefabLink>(root, PrefabLink{rel});

                m_editorCtx->Notify(ui::ToastKind::Success, "プレハブを作成しました: " + file.filename().string());
                Logger::Info("Prefab created: {}", file.string());
            }
        }
    }

    // プレハブのリンク操作（適用 / 元に戻す / 他インスタンスへ伝播）。
    // Revert はエンティティを作り直すので、他の pending* と同じくフレーム境界で実行する。
    if (m_engineMode == EngineMode::Editor && m_scene)
    {
        auto& reg = m_scene->GetRegistry();
        const std::string assets = PathResolver::AssetsDir();

        for (entt::entity e : m_editorCtx->pendingPrefabApply)
        {
            if (!reg.valid(e)) continue;
            // 適用は他インスタンスへの伝播まで含む（各インスタンスの手直しは 3-way マージで残る）。
            // 伝播は元に戻せないので Undo 履歴は汚さず、件数をログへ残して何が起きたか追えるようにする。
            int propagated = 0;
            if (SceneSerializer::ApplyPrefabInstance(*m_scene, e, assets, &propagated))
            {
                m_editorCtx->Notify(ui::ToastKind::Success,
                    "プレハブへ適用しました（他 " + std::to_string(propagated) + " インスタンスへ反映）");
                Logger::Info("Prefab applied: {} (他 {} インスタンスへ反映)",
                             reg.get<PrefabLink>(e).sourcePath, propagated);
            }
        }
        m_editorCtx->pendingPrefabApply.clear();

        for (entt::entity e : m_editorCtx->pendingPrefabRevert)
        {
            if (!reg.valid(e) || !reg.all_of<PrefabLink>(e)) continue;

            // Undo 用に「戻す前の姿」と外部親を捕まえてから作り直す
            const std::string before = SceneSerializer::SnapshotSubtree(*m_scene, e, assets);
            const entt::entity extParent =
                reg.all_of<Transform>(e) ? reg.get<Transform>(e).parent : entt::null;

            const entt::entity newRoot = SceneSerializer::RevertPrefabInstance(*m_scene, e, assets);
            if (newRoot == entt::null) continue;

            // 新サブツリーの全エンティティを集める（コマンドが Undo 時に消す対象）
            std::vector<entt::entity> after{newRoot};
            for (size_t head = 0; head < after.size(); ++head)
                for (auto [child, tf] : reg.view<const Transform>().each())
                    if (tf.parent == after[head]
                        && std::find(after.begin(), after.end(), child) == after.end())
                        after.push_back(child);

            m_editorCtx->undoSystem.PushCommand(std::make_unique<PrefabRevertCommand>(
                m_scene.get(), assets, before, after, extParent));
            m_editorCtx->Select(newRoot);   // 元の ID は消えたので選択を張り替える
        }
        m_editorCtx->pendingPrefabRevert.clear();

        for (entt::entity e : m_editorCtx->pendingPrefabPropagate)
        {
            if (!reg.valid(e) || !reg.all_of<PrefabLink>(e)) continue;
            const std::string src = reg.get<PrefabLink>(e).sourcePath;
            // 伝播は元に戻せない（多数のサブツリーを作り直すため）。Undo 履歴は汚さず、
            // 代わりに件数をログへ残して何が起きたか追えるようにする。
            const int n = SceneSerializer::RefreshPrefabInstances(*m_scene, src, assets, e);
            Logger::Info("Prefab propagated to {} instance(s): {}", n, src);
            m_editorCtx->Notify(ui::ToastKind::Success, "プレハブの変更を " + std::to_string(n) + " インスタンスへ反映しました");
        }
        m_editorCtx->pendingPrefabPropagate.clear();
    }

    // ファイルメニュー「プロジェクトを閉じる」→ ランチャーに戻す。
    // 「ランチャーに戻る」ボタン（RenderProjectWindow）と同じ遷移＝ファイル削除等は一切不要。
    if (m_editorCtx->pendingCloseProject)
    {
        // ランチャーへ戻ると EditorLayer も TerrainPanel も呼ばれなくなる＝確認モーダルを
        // 出す場所が無くなる。だから m_showLauncher を立てる「前」に必ず聞く。
        bool cancelled = false;
        // ツール窓の未保存の編集も確認に含める（ランチャーへ戻ると窓は開き直せない / 次のプロジェクトでパスが食い違う）。
        if (ConfirmDiscardScene(cancelled, /*includeTools=*/true))
        {
            m_editorCtx->pendingCloseProject = false;
            ResetToolDocsForProjectChange(/*discardContent=*/true);   // 答えが出た（保存 / 破棄 / 未保存なし）。前のプロジェクトのパスを残さない
            RequestProjectThumbnail(/*force*/ true);   // 閉じる直前の絵をカードに残す（撮るのは次の Update）
            m_showLauncher = true;
        }
        else if (cancelled)
        {
            m_editorCtx->pendingCloseProject = false;
        }
    }

    // Project 窓から選んだ別プロジェクトへの切り替え。未保存のシーンは捨てる前に必ず確認する
    // （BeginProjectLoad は今のシーンを破棄して読み込み画面へ移る）。モーダル表示中は次フレームへ持ち越す。
    if (Sub<ProjectState>().pendingProjectSwitch.active)
    {
        // 確認を待つ間に状況が変わることがある（MCP が読み込みを始めた・Play が始まった・ビルドが始まった）。
        // BeginProjectLoad は今のシーンを破棄して読み込み画面へ移るので、確認に答えさせる前にも、実行の直前にも
        // 見直す。満たさなければ、保存も破棄もさせずに切り替えごと取りやめる（二重の読み込みで読み込みが取りこぼされない）。
        launcher::SwitchState swState;
        swState.editorMode      = m_engineMode == EngineMode::Editor;
        swState.loading         = m_loading;
        swState.sceneLoadJob    = static_cast<bool>(Sub<LoadingState>().sceneLoadJob);
        swState.mcpLoadReply    = Sub<McpIoState>().loadReply.client != 0;
        swState.pendingLoadPath = !m_editorCtx->pendingLoadPath.empty();
        swState.buildRunning    = IsBuildRunning();
        const char* abortWhy = launcher::SwitchAbortReason(swState);
        if (abortWhy)
        {
            Sub<ProjectState>().pendingProjectSwitch = {};
            // この切り替えのために開いていた確認モーダルがあれば閉じる（ほかの要求が使っているときは触らない）。
            if (m_editorCtx->showUnsavedConfirm && !m_editorCtx->pendingCloseProject && m_editorCtx->pendingLoadPath.empty())
            {
                m_editorCtx->showUnsavedConfirm = false;
                m_editorCtx->unsavedChoice      = EditorContext::UnsavedChoice::None;
                m_editorCtx->pendingDiscard     = {};
            }
            Logger::Warn("プロジェクトの切り替えを取りやめました（{}）", abortWhy);
            m_editorCtx->Notify(ui::ToastKind::Warn, std::string("プロジェクトの切り替えを取りやめました（") + abortWhy + "）", 8.0f);
        }
        else
        {
            bool cancelled = false;
            // ツール窓の未保存の編集も確認に含める。
            if (ConfirmDiscardScene(cancelled, /*includeTools=*/true))
            {
                const PendingProjectSwitch sw = std::move(Sub<ProjectState>().pendingProjectSwitch);
                Sub<ProjectState>().pendingProjectSwitch = {};
                ResetToolDocsForProjectChange(/*discardContent=*/true);   // 答えが出た。前のプロジェクトのパスを残さない
                BeginProjectLoad(sw.info, sw.isNew);
            }
            else if (cancelled)
            {
                Sub<ProjectState>().pendingProjectSwitch = {};
            }
        }
    }

    // Undo/Redo（エンティティ復元がモデル再ロードを伴うため cmdList 有効時に実行）
    if ((m_editorCtx->pendingUndo || m_editorCtx->pendingRedo)
        && m_engineMode == EngineMode::Editor)
    {
        m_scene->Initialize(m_resourceManager.get(), m_graphicsDevice.get(),
                            m_srvHeap.get(), nativeCmdList);
        // 人の Ctrl+Z / Ctrl+Y。AI のトランザクションが開いていたら確定扱いで閉じてから戻す
        // （閉じないと、人の Ctrl+Z が画面に見えている AI の変更を飛ばしてその下を戻してしまう）。
        McpUndoAutoClose("human_undo");
        if (m_editorCtx->pendingUndo) m_editorCtx->undoSystem.Undo();
        if (m_editorCtx->pendingRedo) m_editorCtx->undoSystem.Redo();
        m_editorCtx->pendingUndo = false;
        m_editorCtx->pendingRedo = false;
    }

    // エンティティ複製（Ctrl+D / 右クリック複製。全コンポーネントのディープコピー）
    if (!m_editorCtx->pendingDuplications.empty() && m_engineMode == EngineMode::Editor)
    {
        auto sources = std::move(m_editorCtx->pendingDuplications);
        m_editorCtx->pendingDuplications.clear();

        m_scene->Initialize(m_resourceManager.get(), m_graphicsDevice.get(),
                            m_srvHeap.get(), nativeCmdList);

        m_editorCtx->ClearSelection();
        // 削除と同じ理由で 1 エントリに束ねる（5 個複製したら Ctrl+Z 1 回で 5 個消える）。
        auto dupBatch = std::make_unique<CompositeCommand>("Duplicate");
        for (auto src : SceneSerializer::TopmostRoots(*m_scene, sources))
        {
            std::vector<entt::entity> all;
            entt::entity copy = SceneSerializer::DuplicateSubtree(
                *m_scene, src, PathResolver::AssetsDir(), &all);
            if (copy == entt::null) continue;

            m_editorCtx->AddToSelection(copy);
            dupBatch->Add(
                std::make_unique<SpawnPrefabCommand>(
                    m_scene.get(), PathResolver::AssetsDir(), std::move(all)));
            Logger::Info("Duplicated entity: {}",
                         m_scene->GetRegistry().get<NameTag>(copy).name);
        }
        if (!dupBatch->Empty())
            m_editorCtx->undoSystem.PushCommand(std::move(dupBatch));
    }

    // Deferred: MCP entity deletion（サブツリー削除後に deletedCount を遅延応答で返す）。
    // ★エディタUIブランチの中ではなく Render トップレベルに置く(mcpDuplications と同格)。
    //   ランチャー表示中でも drain され、MCP の delete_entity が未応答ハングしない。
    if (!m_editorCtx->mcpDeletions.empty() && m_engineMode == EngineMode::Editor)
    {
        auto dels = std::move(m_editorCtx->mcpDeletions);
        m_editorCtx->mcpDeletions.clear();
        auto& reg = m_scene->GetRegistry();
        for (auto& d : dels)
        {
            McpUndoRouter::CallScope undoScope(m_editorCtx->mcpUndo, d.mcp.client != 0,
                                               d.mcp.method, McpNowSec());
            const entt::entity root = d.entity;
            if (!reg.valid(root))
            {
                // 既に(先行サブツリー等で)削除済み。冪等に成功扱い(deletedCount=0)。
                CompleteMcp(Sub<McpIoState>().bridge.get(), d.mcp,
                    nlohmann::json{{"deletedEntityId", static_cast<u32>(root)},
                                   {"deletedCount", 0}, {"sceneGeneration", m_sceneGeneration}});
                continue;
            }
            // サブツリー収集（親→子の順。BFS）— 既存削除ブロックと同手順。
            std::vector<entt::entity> subtree{root};
            for (size_t i = 0; i < subtree.size(); ++i)
                for (auto [c, t] : reg.view<const Transform>().each())
                    if (t.parent == subtree[i]) subtree.push_back(c);

            std::vector<DeletedEntityRecord> records;
            records.reserve(subtree.size());
            entt::entity externalParent = reg.all_of<Transform>(root)
                ? reg.get<Transform>(root).parent : entt::null;
            for (auto e : subtree)
            {
                DeletedEntityRecord rec;
                rec.snapshot = SceneSerializer::SnapshotEntity(*m_scene, e, PathResolver::AssetsDir());
                if (reg.all_of<Transform>(e))
                {
                    auto parent = reg.get<Transform>(e).parent;
                    auto it = std::find(subtree.begin(), subtree.end(), parent);
                    if (it != subtree.end())
                        rec.parentLocalIndex = static_cast<int>(it - subtree.begin());
                }
                records.push_back(std::move(rec));
            }
            const int deletedCount = static_cast<int>(subtree.size());
            m_editorCtx->undoSystem.PushCommand(
                std::make_unique<DeleteEntityCommand>(
                    m_scene.get(), PathResolver::AssetsDir(),
                    std::move(records), subtree, externalParent));
            for (auto it = subtree.rbegin(); it != subtree.rend(); ++it)
                if (reg.valid(*it)) m_scene->Remove(Entity(*it, &reg));

            CompleteMcp(Sub<McpIoState>().bridge.get(), d.mcp,
                nlohmann::json{{"deletedEntityId", static_cast<u32>(root)},
                               {"deletedCount", deletedCount},
                               {"sceneGeneration", m_sceneGeneration}});
        }
        // 削除で無効になった選択をクリーンアップ
        auto& sel = m_editorCtx->selectedEntities;
        sel.erase(std::remove_if(sel.begin(), sel.end(),
                  [&](entt::entity e) { return !reg.valid(e); }), sel.end());
        if (m_editorCtx->selectedEntity != entt::null && !reg.valid(m_editorCtx->selectedEntity))
            m_editorCtx->selectedEntity = sel.empty() ? entt::null : sel.back();
    }

    // Deferred: MCP entity duplication（複製先 entityId を遅延応答で返す）
    if (!m_editorCtx->mcpDuplications.empty() && m_engineMode == EngineMode::Editor)
    {
        auto dups = std::move(m_editorCtx->mcpDuplications);
        m_editorCtx->mcpDuplications.clear();

        m_scene->Initialize(m_resourceManager.get(), m_graphicsDevice.get(),
                            m_srvHeap.get(), nativeCmdList);
        auto& reg = m_scene->GetRegistry();
        for (auto& d : dups)
        {
            McpUndoRouter::CallScope undoScope(m_editorCtx->mcpUndo, d.mcp.client != 0,
                                               d.mcp.method, McpNowSec());
            if (!reg.valid(d.entity))
            {
                FailMcp(Sub<McpIoState>().bridge.get(), d.mcp, McpErr::NotFound, "source entity no longer valid");
                continue;
            }
            std::vector<entt::entity> all;
            entt::entity copy = SceneSerializer::DuplicateSubtree(*m_scene, d.entity, PathResolver::AssetsDir(), &all);
            if (copy == entt::null)
            {
                FailMcp(Sub<McpIoState>().bridge.get(), d.mcp, McpErr::Internal, "duplicate failed");
                continue;
            }
            m_editorCtx->undoSystem.PushCommand(
                std::make_unique<SpawnPrefabCommand>(m_scene.get(), PathResolver::AssetsDir(), std::move(all)));
            std::string nm = reg.all_of<NameTag>(copy) ? reg.get<NameTag>(copy).name : std::string();
            Logger::Info("Duplicated entity (MCP): {}", nm);
            CompleteMcp(Sub<McpIoState>().bridge.get(), d.mcp,
                nlohmann::json{{"entityId", static_cast<u32>(copy)}, {"name", nm},
                               {"sceneGeneration", m_sceneGeneration}});
        }
    }

    // エンティティペースト（Ctrl+V。コピー時の JSON スナップショットから生成）
    if (!m_editorCtx->pendingPastes.empty() && m_engineMode == EngineMode::Editor)
    {
        auto pastes = std::move(m_editorCtx->pendingPastes);
        m_editorCtx->pendingPastes.clear();

        m_scene->Initialize(m_resourceManager.get(), m_graphicsDevice.get(),
                            m_srvHeap.get(), nativeCmdList);

        m_editorCtx->ClearSelection();
        // ★ルートごとに PushCommand していたので、5 個コピーして Ctrl+V すると Undo が
        //   5 エントリになり、Ctrl+Z 1 回では 1 個しか消えなかった。
        //   削除と複製は既に CompositeCommand で束ねてある（同じ指摘で直した箇所）。
        auto pasteBatch = std::make_unique<CompositeCommand>("Paste");
        for (const auto& snap : pastes)
        {
            std::vector<entt::entity> all;
            entt::entity e = SceneSerializer::InstantiateSubtree(
                *m_scene, snap, PathResolver::AssetsDir(), &all);
            if (e == entt::null) continue;

            auto& reg = m_scene->GetRegistry();
            // 元と重ならないよう root だけ少しずらして配置（子孫は相対のまま追従）
            if (reg.all_of<Transform>(e))
                reg.get<Transform>(e).position.x += 1.0f;

            m_editorCtx->AddToSelection(e);
            pasteBatch->Add(std::make_unique<SpawnPrefabCommand>(
                m_scene.get(), PathResolver::AssetsDir(), std::move(all)));
            Logger::Info("Pasted entity: {}", reg.get<NameTag>(e).name);
        }
        if (!pasteBatch->Empty())
            m_editorCtx->undoSystem.PushCommand(std::move(pasteBatch));
    }

    // スクリプトアタッチ遅延処理
    if (!m_editorCtx->pendingScriptAttachments.empty())
    {
        auto attachments = std::move(m_editorCtx->pendingScriptAttachments);
        m_editorCtx->pendingScriptAttachments.clear();

        char dbgBuf[128];
        snprintf(dbgBuf, sizeof(dbgBuf),
            "[PendingScriptAttachments] processing %zu\n", attachments.size());
        DebugOutA(dbgBuf);

        auto& reg = m_scene->GetRegistry();
        for (const auto& req : attachments)
        {
            if (!m_scriptEngine) break;
            if (!reg.valid(req.entity))
            {
                DebugOutA("[PendingScriptAttachments] SKIP invalid entity\n");
                continue;
            }

            // Undo 用に現状を保存
            bool        hadBefore  = reg.all_of<LuaScript>(req.entity);
            std::string oldPath;
            bool        oldEnabled = true;
            // ★props も退避する。無いと「別スクリプトへ差し替え → Undo」でパスは戻るのに
            //   エンティティ個別に詰めた公開プロパティが全部消える（シーン JSON に載る値）。
            std::vector<ScriptProp> oldProps;
            if (hadBefore)
            {
                const auto& cur = reg.get<LuaScript>(req.entity);
                oldPath    = cur.scriptPath;
                oldEnabled = cur.enabled;
                oldProps   = cur.props;
            }

            m_scriptEngine->AttachScriptToEntity(req.entity, req.scriptPath);

            auto attachCmd = std::make_unique<AttachScriptCommand>(
                &reg, req.entity,
                hadBefore, oldPath, oldEnabled,
                req.scriptPath);
            attachCmd->SetOldProps(std::move(oldProps));
            m_editorCtx->undoSystem.PushCommand(std::move(attachCmd));
        }
    }

    // モデル差し替え 遅延処理（Inspector の MeshRenderer へのD&D/コンボ選択）。
    // モデルロードを伴うため cmdList 有効なフレーム境界で SwapEntityModel を実行する。
    // ★以前は `&& m_engineMode == EngineMode::Editor` を条件に含めていたので、
    //   Play 中に積まれた要求が**キューに溜まったまま**になっていた。Inspector は Play 中も
    //   描かれるのでコンボや D&D は普通に push できる。そして Stop はシーンを丸ごと作り直して
    //   entity id を全部振り直すため、溜まっていた要求は Stop 後に
    //   **まったく別のエンティティ**へ着弾する（reg.valid() は再生成後の別 entity でも真）。
    //   Play 中の分は溜めずにここで捨て、理由を画面に出す。
    if (!m_editorCtx->pendingModelSwaps.empty() && m_engineMode != EngineMode::Editor)
    {
        Logger::Warn("Play 中のモデル差し替えは適用しません（{} 件を破棄）。"
                     "Stop してからやり直してください",
                     m_editorCtx->pendingModelSwaps.size());
        m_editorCtx->pendingModelSwaps.clear();
        m_editorCtx->errorMessage = "Play 中はモデルを差し替えられません（Stop してください）";
        m_editorCtx->errorFlash   = 3.0f;
    }
    if (!m_editorCtx->pendingModelSwaps.empty() && m_engineMode == EngineMode::Editor)
    {
        auto swaps = std::move(m_editorCtx->pendingModelSwaps);
        m_editorCtx->pendingModelSwaps.clear();

        m_scene->Initialize(m_resourceManager.get(), m_graphicsDevice.get(),
                            m_srvHeap.get(), nativeCmdList);
        auto& reg = m_scene->GetRegistry();
        for (const auto& req : swaps)
        {
            if (!reg.valid(req.entity) || !reg.all_of<MeshRenderer>(req.entity))
                continue;

            const std::string oldPath = reg.get<MeshRenderer>(req.entity).modelPath;
            const bool wasSelected = m_editorCtx->IsSelected(req.entity);

            entt::entity ne = SceneSerializer::SwapEntityModel(
                *m_scene, req.entity, req.newModelPath, PathResolver::AssetsDir());
            if (ne == entt::null)
            {
                m_editorCtx->errorMessage = "モデル差し替え失敗: " + req.newModelPath;
                m_editorCtx->errorFlash = 3.0f;
                continue;
            }

            if (wasSelected)
                m_editorCtx->Select(ne);
            m_editorCtx->undoSystem.PushCommand(std::make_unique<ModelSwapCommand>(
                m_scene.get(), PathResolver::AssetsDir(), ne,
                oldPath, req.newModelPath));
            Logger::Info("モデル差し替え: {} -> {}", oldPath, req.newModelPath);
        }
        // 差し替えで無効になった選択をクリーンアップ
        auto& sel = m_editorCtx->selectedEntities;
        sel.erase(std::remove_if(sel.begin(), sel.end(),
                  [&](entt::entity e) { return !reg.valid(e); }), sel.end());
        if (m_editorCtx->selectedEntity != entt::null && !reg.valid(m_editorCtx->selectedEntity))
            m_editorCtx->selectedEntity = sel.empty() ? entt::null : sel.back();
    }

    // マテリアルテクスチャD&D割当 遅延処理（アセットブラウザ→SceneView/Inspector）
    if (!m_editorCtx->pendingMaterialTextureDrops.empty())
    {
        auto drops = std::move(m_editorCtx->pendingMaterialTextureDrops);
        m_editorCtx->pendingMaterialTextureDrops.clear();

        auto& reg = m_scene->GetRegistry();
        std::string base = std::filesystem::path(PathResolver::AssetsDir()).lexically_normal().string();
        std::replace(base.begin(), base.end(), '\\', '/');

        for (const auto& req : drops)
        {
            if (!reg.valid(req.entity) || !reg.all_of<MeshRenderer>(req.entity))
                continue;

            // 絶対パス → assets 相対パスへ正規化(HierarchyPanel のスクリプトD&Dと同じ手順)
            std::string abs = std::filesystem::path(req.texturePath).lexically_normal().string();
            std::replace(abs.begin(), abs.end(), '\\', '/');
            std::string rel = (abs.rfind(base, 0) == 0) ? abs.substr(base.size()) : abs;

            auto& mr = reg.get<MeshRenderer>(req.entity);
            MeshRenderer before = mr;   // Undo 用スナップショット(値コピー、生ポインタは共有でOK)
            switch (req.slot)
            {
                case MaterialTextureSlot::Albedo:
                    MeshRenderer::SetOverride(mr.overrideAlbedoTexture, req.submeshIndex, rel);
                    break;
                case MaterialTextureSlot::Normal:
                    MeshRenderer::SetOverride(mr.overrideNormalTexture, req.submeshIndex, rel);
                    break;
                case MaterialTextureSlot::MetalRoughness:
                    MeshRenderer::SetOverride(mr.overrideMetalRoughnessTexture, req.submeshIndex, rel);
                    break;
                case MaterialTextureSlot::Emissive:
                    MeshRenderer::SetOverride(mr.overrideEmissiveTexture, req.submeshIndex, rel);
                    break;
            }
            m_editorCtx->undoSystem.PushCommand(std::make_unique<ComponentEditCommand<MeshRenderer>>(
                &reg, req.entity, before, mr, "Material Texture"));

            // キャッシュは消さない（EnsureMaterialOverrideSrv がパス不一致を検知して同じ
            // blockStart 上へ CreateSRV し直す。erase すると AllocateBlock が再度走り
            // 前のブロックを解放しないまま SRV ヒープを浪費するので避ける）。

            Logger::Info("マテリアルテクスチャ割当: entity={} submesh={} slot={} -> {}",
                static_cast<u32>(req.entity), req.submeshIndex, static_cast<int>(req.slot), rel);
        }
    }

    // MCP の undo / redo / transaction_commit / transaction_rollback。生成・削除・複製の
    // 遅延処理より後に置く（同じバッチで先に受けた生成が積む Undo まで含めて判定・確定するため）。
    ProcessMcpUndoRequests(nativeCmdList);

    // サムネイルテクスチャのロード（描画コマンドの前に実行）
    m_editorLayer->LoadPendingThumbnails(nativeCmdList);
    PumpGitUiImages(nativeCmdList);   // Git 差分窓の画像
    if (m_materialLibraryPanel)
        m_materialLibraryPanel->LoadPendingThumbnails(nativeCmdList);

    // モデルサムネイルのオフスクリーンレンダリング
    m_thumbRenderer->RenderPending(nativeCmdList, m_swapChain->GetCurrentBackBufferIndex());

    // マテリアル球体サムネイルのオフスクリーンレンダリング(アセットブラウザの .dxmat 表示用)。
    // ModelThumbnailRenderer と同様、後段のパスが自分でRT/ビューポートを設定するのでここで戻す必要はない。
    if (m_materialEditorPanel)
        m_materialEditorPanel->GetPreviewRenderer().RenderPendingThumbnails(*m_commandList);
}

// ---------------------------------------------------------------------------
// フレームの準備（ビューに依らない）: 決定論キャプチャ / フット IK / ボーン行列 /
// シャドウマップの作り直し / 表示矩形とレンダー解像度 / カメラ投影 / ライト / CSM 分割 /
// TAA の有効判定とジッタ / 描画リスト / DXR の TLAS。
// 結果は RenderFrameContext へ書き、RenderMainView 以降が読む。
// ---------------------------------------------------------------------------
void Application::PrepareFrame(RenderFrameContext& frame)
{
    using namespace DirectX;
    ID3D12GraphicsCommandList* const nativeCmdList = frame.cmd;

    u32 frameIndex = m_swapChain->GetCurrentBackBufferIndex();
    f32 totalTime = m_gameClock.GetTotalTime();

    // ★決定論キャプチャ（#31）: 時間依存の要素を全部固定する。
    //   totalTime は deband ディザ / フィルムグレイン / ウェーブ / グリッチ / パーティクル /
    //   カスタムシェーダの time が全部見ているので、ここ 1 箇所で止まる。
    //   TAA / フォグ / SSGI は位相カウンタを毎フレーム 0 へ戻して「常に同じジッタ」にする
    //   （＝時間蓄積は不動点へ収束する。数フレーム回してから撮ればビット再現する）。
    if (Sub<PlayState>().deterministicCapture)
    {
        totalTime = kDeterministicTime;
        if (m_taaPass)           m_taaPass->ResetJitter();
        if (m_volumetricFogPass) m_volumetricFogPass->ResetTemporalPhase();
        if (m_screenSpaceGi)     m_screenSpaceGi->ResetTemporalPhase();
    }

    // ===== フット IK（接地補正）=====
    // 物理ステップが終わった後・スキニングバッファのアップロード前に走らせる
    // （IK 後のボーン行列がアップロードされるように）。
    // Play 中だけ（PhysicsSystem が body を持つのが Play 中だけのため）。
    ApplyFootIkPass();

    // ===== スケルタルアニメのボーン行列を毎フレーム GPU へアップロード =====
    // 以前は CSM シャドウパス(ci==0)内でのみ skinningBuffer->Update していたため、
    // 影OFFシーンや正射カメラ(2Dゲーム。シャドウパスが丸ごとスキップされる)では
    // ボーン行列が一度もアップロードされず、Animator が進んでいてもポーズが凍結して見えた。
    // シャドウパスの有無に依存しないよう、ここで無条件に1回だけ更新する。
    {
        auto& skinReg = m_scene->GetRegistry();
        for (auto [se, skelAnim] : skinReg.view<SkeletalAnimation>().each())
        {
            if (skelAnim.animator && skelAnim.skinningBuffer)
                skelAnim.skinningBuffer->Update(skelAnim.animator->GetSkinningMatrices(), frameIndex);
        }
    }

    // シャドウマップ再作成（ImGuiで解像度変更時、前フレーム完了後に実行）
    if (m_shadowMapDirty)
    {
        m_shadowMapDirty = false;
        m_shadowMap.Reset();

        // W1-C6: Epic の動的 CSM は D16 × 3 スライス（TYPELESS、DSV = D16_UNORM、SRV = R16_UNORM）。旧経路は従来どおり D32 × 4。
        const bool epicMap = m_backendExt && m_backendExt->epicCsm.active;
        const epiccsm::DepthFormats shFmt = epiccsm::FormatsFor(epicMap);
        const u32 shCascades = epiccsm::CascadeCount(epicMap);
        D3D12_RESOURCE_DESC shadowDesc{};
        shadowDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        shadowDesc.Width = m_shadowMapSize;
        shadowDesc.Height = m_shadowMapSize;
        shadowDesc.DepthOrArraySize = static_cast<u16>(shCascades);
        shadowDesc.MipLevels = 1;
        shadowDesc.Format = shFmt.resource;
        shadowDesc.SampleDesc = {1, 0};
        shadowDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;

        D3D12_CLEAR_VALUE clearValue{};
        clearValue.Format = shFmt.dsv;
        clearValue.DepthStencil = {1.0f, 0};

        D3D12_HEAP_PROPERTIES heapProps{};
        heapProps.Type = D3D12_HEAP_TYPE_DEFAULT;

        ThrowIfFailed(m_graphicsDevice->GetDevice()->CreateCommittedResource(
            &heapProps, D3D12_HEAP_FLAG_NONE,
            &shadowDesc, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
            &clearValue, IID_PPV_ARGS(&m_shadowMap)));

        // DSV はハンドル再利用（初回 Allocate 済み）。スライス毎に再作成。
        for (u32 i = 0; i < shCascades; ++i)
        {
            D3D12_DEPTH_STENCIL_VIEW_DESC dsvDesc{};
            dsvDesc.Format = shFmt.dsv;
            dsvDesc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DARRAY;
            dsvDesc.Texture2DArray.FirstArraySlice = i;
            dsvDesc.Texture2DArray.ArraySize = 1;
            dsvDesc.Texture2DArray.MipSlice = 0;
            m_graphicsDevice->GetDevice()->CreateDepthStencilView(
                m_shadowMap.Get(), &dsvDesc, m_shadowDsvHandles[i]);
        }

        D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
        srvDesc.Format = shFmt.srv;
        srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
        srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srvDesc.Texture2DArray.MipLevels = 1;
        srvDesc.Texture2DArray.FirstArraySlice = 0;
        srvDesc.Texture2DArray.ArraySize = shCascades;
        m_graphicsDevice->GetDevice()->CreateShaderResourceView(
            m_shadowMap.Get(), &srvDesc, m_srvHeap->GetCpuHandle(m_shadowSrvIndex));
        Logger::Info("Shadow map resized ({}x{} x{} {})", m_shadowMapSize, m_shadowMapSize, shCascades, epicMap ? "D16 (Epic)" : "D32");
    }

    // ===== メインパスのビューポートとカメラ投影を先に確定 =====
    // 以降の CSM / SSAO / forward はすべてこの同じカメラ状態を前提にする。
    // ここがシャドウ計算より後だと、Scene カメラの投影で影を作って GameCamera で描くなどの
    // 経路差が起き、Scene/Game で光の強さが違って見える。
    // ★#16: 「表示（display）」と「レンダー（render）」の 2 つに分かれている。混ぜないこと。
    //   vpLeft/vpTop/vpW/vpH … バックバッファ上の矩形。uber パス以降だけが使う
    //   rW/rH               … シーン系 RT のサイズ。シーンは必ずその全面 (0,0,rW,rH) に描く
    u32 vpLeft, vpTop, vpW, vpH;
    GetDisplayViewport(vpLeft, vpTop, vpW, vpH);   // 全体（ゲーム内 UI / オーバーレイ用。画面分割でもこちらは全体のまま）
    u32 mainX, mainY, mainW, mainH;
    GetMainViewRect(mainX, mainY, mainW, mainH);   // メインカメラの矩形（画面分割中は区画 1）
    const u32 rW = (m_renderW > 0) ? m_renderW : mainW;
    const u32 rH = (m_renderH > 0) ? m_renderH : mainH;

    // アスペクトは**表示側**を使う（レンダー解像度は同じアスペクトで縮めるだけ。
    // ここをレンダー側にすると renderScale の丸め誤差で絵が伸びる）。
    // ★Q2: オフスクリーン撮影のフレームだけ、アスペクトは撮影解像度のもの（表示矩形と無関係）。
    const f32 renderAspect = OffscreenCaptureFrame()
        ? static_cast<f32>(Sub<McpIoState>().finalShot.offW) / static_cast<f32>(Sub<McpIoState>().finalShot.offH)
        : (m_viewSizeW > 0 && m_viewSizeH > 0)   // --view-size: 固定した描画解像度のアスペクト（パネルが違う比でも伸びない）
            ? static_cast<f32>(m_viewSizeW) / static_cast<f32>(m_viewSizeH)
            : static_cast<f32>(mainW) / static_cast<f32>(mainH);

    // ===== 2D ビューモード: エディタカメラを正射＋XY平面正対(forward +Z)へ固定 =====
    // 回転/ドリーは入力側で無効化済み。Play 中は CameraComponent 同期が優先する。
    // ★MCP screenshot_game_view（Editor 中）のフレームだけはエディタの投影を当てず、下の
    //   Play と同じ「アクティブな CameraComponent の投影」で描く。以前はここで毎フレーム 45 度へ
    //   戻していたので、ゲームカメラの位置から 45 度で撮っていた（fovDegrees が効かない）。
    //   2D ビュー中も同じ（正射＋XY 正対を当てると位置まで書き換わる）。撮った直後に
    //   Run ループが編集カメラを丸ごと復元するので、シーンビューの挙動は変わらない。
    const bool gameViewShot = (Sub<McpIoState>().gameViewReply.client != 0) && m_engineMode != EngineMode::Playing;
    if (!m_isGameMode && m_engineMode == EngineMode::Editor && !gameViewShot)
    {
        if (m_editorCtx->view2D)
        {
            // 3D→2D に入った瞬間だけ、3Dカメラの位置/向きを退避（戻した時に復元する）。
            if (!m_editorWas2D)
            {
                m_cam3DSnapshot.position = m_camera->GetPosition();
                m_cam3DSnapshot.yaw      = m_camera->GetYaw();
                m_cam3DSnapshot.pitch    = m_camera->GetPitch();
                m_has3DSnapshot = true;
            }
            m_camera->SetYaw(0.0f);
            m_camera->SetPitch(0.0f);
            XMFLOAT3 p = m_camera->GetPosition();
            p.z = -100.0f;                                   // XY 平面(z=0)を十分手前から見る
            m_camera->SetPosition(p);
            m_camera->SetOrthographic(2.0f * m_editorCtx->view2DZoom,
                                      renderAspect, 0.1f, 2000.0f);
        }
        else
        {
            // 2D→3D に戻った瞬間だけ、退避してあった 3Dカメラ状態を復元（視点が壊れないように）。
            if (m_editorWas2D && m_has3DSnapshot)
            {
                m_camera->SetPosition(m_cam3DSnapshot.position);
                m_camera->SetYaw(m_cam3DSnapshot.yaw);
                m_camera->SetPitch(m_cam3DSnapshot.pitch);
            }
            // 視野角は帯のカメラ設定（既定 45° = 従来の固定値。45° のときは定数そのままを使い、絵を 1 ulp も動かさない）
            const f32 edFov = m_editorCtx->vpPrefs.fovDeg;
            // 物理大気（atmosphere.enabled）のときだけ far を 20 km へ延ばす（地平線・遠景の霞まで見える。OFF のときは従来の 1000 m のまま）。
            m_camera->SetPerspective(edFov == 45.0f ? DirectX::XM_PIDIV4 : DirectX::XMConvertToRadians(edFov),
                                     renderAspect, 0.1f, AtmosphereActive() ? 20000.0f : 1000.0f);
        }
        m_editorWas2D = m_editorCtx->view2D;
    }
    else
    {
        // Play / 単体ゲーム / Editor 中の screenshot_game_view: アクティブな CameraComponent の
        // 投影（透視/正射・FOV・orthoSize・near/far）を実ビューポートのアスペクトで m_camera に反映する。
        bool applied = false;
        auto& reg = m_scene->GetRegistry();
        // ★シーケンサーのカットのカメラを優先する（FindActiveCameraEntity。カットが無ければ従来どおり isActive の先頭）
        if (const entt::entity ae = FindActiveCameraEntity(); ae != entt::null)
        {
            const auto& cam = reg.get<CameraComponent>(ae);
            if (cam.projection == CameraProjection::Orthographic)
                m_camera->SetOrthographic(2.0f * cam.orthoSize, renderAspect, cam.nearClip, cam.farClip);
            else
                m_camera->SetPerspective(DirectX::XMConvertToRadians(cam.fovDegrees),
                                         renderAspect, cam.nearClip, cam.farClip);
            applied = true;
        }
        if (!applied)
            m_camera->SetAspect(renderAspect);  // アクティブカメラが無ければアスペクトのみ更新
    }
    // dx12_perceive の視野角（要求中だけ。それ以外は何もしない）
    ApplyPerceptionProjection(renderAspect);

    // ===== カメラ非有限値ガード =====
    // スクリプト/物理の発散で NaN 化した Transform がカメラ同期・focus_camera 経由で m_camera に
    // 入ると、ビュー行列が NaN 化し全描画が消えて「シーンビューが真っ青」のまま戻らなくなる
    // (Stop してもエディタカメラは復元されない)。毎フレーム検査し、非有限になったら直近の
    // 正常姿勢へ戻して、原因調査用に直近の MCP コマンドと共にログを残す。
    {
        static XMFLOAT3 s_lastGoodCamPos{-14.7f, 9.6f, -9.0f};
        static f32  s_lastGoodCamYaw = 0.0f, s_lastGoodCamPitch = 0.0f;
        static bool s_camWasBad = false;
        const XMFLOAT3 cp = m_camera->GetPosition();
        const bool camFinite =
            std::isfinite(cp.x) && std::isfinite(cp.y) && std::isfinite(cp.z) &&
            std::isfinite(m_camera->GetYaw()) && std::isfinite(m_camera->GetPitch());
        if (camFinite)
        {
            s_lastGoodCamPos   = cp;
            s_lastGoodCamYaw   = m_camera->GetYaw();
            s_lastGoodCamPitch = m_camera->GetPitch();
            s_camWasBad = false;
        }
        else
        {
            if (!s_camWasBad)
            {
                std::string lastMcp = "(なし)";
                if (Sub<McpIoState>().bridge)
                {
                    const auto cmds = Sub<McpIoState>().bridge->RecentCommands();
                    if (!cmds.empty()) lastMcp = cmds.back().method;
                }
                Logger::Error("カメラが非有限値になりました pos=({}, {}, {}) yaw={} pitch={} "
                              "直近MCP={} — 直前の正常姿勢へ復元します",
                              cp.x, cp.y, cp.z, m_camera->GetYaw(), m_camera->GetPitch(), lastMcp);
                s_camWasBad = true;
            }
            m_camera->SetPosition(s_lastGoodCamPos);
            m_camera->SetYaw(s_lastGoodCamYaw);
            m_camera->SetPitch(s_lastGoodCamPitch);
        }
    }

    // ライトの向きを Transform 回転に追従させる（回転の変化分=デルタを direction に適用）。
    // これでインスペクターの Transform 回転でもギズモ回転でも光の向きが変わる。
    // direction を真実とし回転はデルタのみ与えるので、Direction 欄の直接編集とも共存できる。
    {
        auto& reg = m_scene->GetRegistry();
        auto eq = [](const XMFLOAT3& r) {
            return XMQuaternionRotationRollPitchYaw(
                XMConvertToRadians(r.x), XMConvertToRadians(r.y), XMConvertToRadians(r.z));
        };
        auto applyDelta = [&](XMFLOAT3& dir, XMFLOAT3& prevRot, bool& init, const XMFLOAT3& rot) {
            if (!init) { prevRot = rot; init = true; return; }
            if (rot.x == prevRot.x && rot.y == prevRot.y && rot.z == prevRot.z) return;
            XMVECTOR delta = XMQuaternionMultiply(XMQuaternionInverse(eq(prevRot)), eq(rot));
            XMVECTOR nd = XMVector3Normalize(XMVector3Rotate(XMLoadFloat3(&dir), delta));
            XMStoreFloat3(&dir, nd);
            prevRot = rot;
        };
        for (auto [e, dl, tf] : reg.view<dx12e::DirectionalLight, const Transform>().each())
            applyDelta(dl.direction, dl._prevRot, dl._prevRotInit, tf.rotation);
        for (auto [e, sl, tf] : reg.view<dx12e::SpotLight, const Transform>().each())
            applyDelta(sl.direction, sl._prevRot, sl._prevRotInit, tf.rotation);
    }

    // ライト方向/色: ECS の DirectionalLight から取得。
    // ★ DirectionalLight が無い場合は「太陽光なし」(色=黒) にする。
    //   以前はフル強度の既定太陽にフォールバックしていたため、ライトを消しても
    //   明るいまま＆既定方向の影が出る、という分かりにくい挙動だった。
    //   ambient だけ残すので真っ暗にはならない。
    XMFLOAT3 lightDirF3   = {-0.3f, -1.0f, -0.5f};  // 影の方向（色が黒なら影は出ない）
    XMFLOAT3 lightColorF3 = {0.0f, 0.0f, 0.0f};      // 既定=太陽なし
    float    lightAmbient = 0.25f;
    {
        auto& reg = m_scene->GetRegistry();
        auto dlView = reg.view<const dx12e::DirectionalLight>();
        // [I] 無効（EntityDisabled）の太陽は使わない。無効が 1 個も無ければ従来と同じ先頭の 1 灯（isDisabled は即 false）。
        entt::entity dlFirst = entt::null;
        for (auto d : dlView)
            if (!eflags::IsDisabled(reg, d)) { dlFirst = d; break; }
        if (dlFirst != entt::null)
        {
            auto first = dlFirst;
            const auto& dl = dlView.get<const dx12e::DirectionalLight>(first);
            lightDirF3 = dl.direction;
            lightColorF3 = {dl.color.x * dl.intensity,
                            dl.color.y * dl.intensity,
                            dl.color.z * dl.intensity};
            lightAmbient = dl.ambient;
        }
    }
    XMVECTOR lightDir = XMVector3Normalize(XMLoadFloat3(&lightDirF3));
    XMStoreFloat3(&lightDirF3, lightDir);  // 正規化した値を書き戻す
    // CSM: 確定済みの描画カメラ視錐台を 4 分割し、各カスケードをライト視点へタイトフィット。
    // 結果は m_cascadeViewProj[] / m_cascadeSplitsView[] に格納される。
    // CSM は透視前提。正射カメラでは ComputeCascades 側が無影センチネルへ切り替える。
    {
        f32 camNear = m_camera->GetNearZ();
        f32 camFar  = m_camera->GetFarZ();
        // 影が無限遠まで必要なわけではないので、現実的な距離にクランプ（タイトに保つ）。
        // ★2026-10-17: 200 → 400。200m だと通りの先の建物の影が「近づくと現れる」ように見えた
        //   （最終カスケードの外は無影）。近景の解像度を保つため分割は lambda 0.7（Application.h）で
        //   手前寄りに取る: 分割 ≒ 31/64/125/400m（旧 25/52/90/200m）。RT サン影が有効なら静的ジオメトリは
        //   無限遠まで RT が担当するので、CSM はスキンド / 半透明の分だけ。
        camFar = epiccsm::CascadeFar(camFar, m_backendExt && m_backendExt->epicCsm.active);
        ComputeCascades(lightDir, camNear, camFar);
    }

    // ★以前はここで「影パスのために」SRV ヒープとメインのルートシグネチャを張っていた。
    //   今は影 / 深度プリパスの段が入口で自分で張る（renderer/RenderPass.h の状態の契約）。
    //   間の TLAS 構築（SkinningCompute / AS ビルド）はルート記述子だけでヒープを使わない。

    // ===== TAA の有効判定（BuildDrawList より前に決めること）=====
    // 「速度バッファ用に前フレームのワールド行列を追跡するか」がここで決まるため、
    // 描画リスト構築より前に確定させる必要がある。
    // 正射（2D ビュー / 俯瞰ゲーム）では無効: サブピクセルジッタと深度再投影が透視前提で、
    // 深度プリパス自体も透視限定の運用になっている。
    const TaaSettings& taaCfg = m_scene->GetTaaSettings();
    const bool taaViewOk = !(m_editorCtx && m_editorCtx->view2D) && !m_camera->IsOrthographic();
    const bool taaActive = taaCfg.enabled && m_taaPass && m_taaPass->IsReady() && taaViewOk;
    // ===== 時間方向アップスケーラ（DLSS）=====
    // DLSS も「速度 + G-Buffer プリパス・前フレームのワールド行列の追跡・投影行列のジッタ」は TAA と同じ仕組みを使う
    // （DLSS を選んだシーンは taaCfg.enabled = true なので taaActive に含まれる）。違うのは解決（RenderPostChain）と
    // ジッタの位相数、テクスチャのミップバイアスだけ。使えないときは TAA のまま描き、理由を 1 回だけログに出す。
    {
        std::string why;
        m_dlssThisFrame = taaActive && DlssWanted(&why);
        // 機能（NGX）の作成は別スレッド。出来るまでの数十〜数百 ms（冷えた初回は数十秒）はこのフレームを TAA で描く
        // ＝フレームを止めない。出来たら次のフレームから DLSS（履歴は reset=1 で始める）。
        bool dlssBuilding = false;
        if (m_dlssThisFrame && m_upscaler && m_commandQueue)
        {
            const bool ready = m_upscaler->PrepareDlssFeature(m_commandQueue->GetQueue(),
                upscale::ClampQuality(taaCfg.dlssQuality), [this]() { m_commandQueue->WaitIdle(); });
            if (!ready)
            {
                dlssBuilding = m_upscaler->DlssFeatureBuilding();
                m_dlssThisFrame = false;
                if (!m_upscaler->DlssAvailable()) why = m_upscaler->DlssReason();   // 作成に失敗した（以後は TAA 固定）
            }
        }
        const bool asked = taaCfg.enabled && taaCfg.upscaler == static_cast<int>(upscale::Kind::Dlss);
        // 縮退の警告は「理由が変わったとき」だけ出す（dlss → off → dlss を繰り返しても同じ理由なら 1 回。R1-14）。
        // Application.h は凍結なので関数内 static。プロジェクトを開き直しても保持される（理由が変わるまで再警告しない）。
        static std::string s_lastDlssFallbackReason;
        if (m_dlssThisFrame) s_lastDlssFallbackReason.clear();
        if (asked && !m_dlssThisFrame && !dlssBuilding)
        {
            static const std::string kNoVelocity = "速度バッファが使えない";
            const std::string& reason = why.empty() ? kNoVelocity : why;   // 毎フレーム呼ぶので確保しない
            if (mcpdlss::ShouldLogFallback(s_lastDlssFallbackReason, reason))
                Logger::Warn("アップスケーラ: DLSS を使えないので TAA で描く（{}）", reason);
        }
        m_texMipBias = m_dlssThisFrame ? upscale::TextureMipBias(rW, (m_postW > 0) ? m_postW : rW) : 0.0f;
        if (m_dlssThisFrame)
        {
            // カメラカット（大きなワープ / 急な向きの変化）では DLSS の履歴を捨てる
            const XMMATRIX inv = XMMatrixInverse(nullptr, m_camera->GetViewMatrix());
            XMFLOAT3 fwd{};
            XMStoreFloat3(&fwd, XMVector3Normalize(inv.r[2]));
            m_upscaler->ObserveCamera(m_camera->GetPosition(), fwd);
        }
    }
    // SSR/SSGI も速度+G-Buffer プリパスを要求する（TAA が OFF でも）。速度バッファはヒット点の
    // 再投影に使うので、前フレームのワールド行列の追跡もインスタンス用の前ワールド VB も要る。
    // ★ここを taaActive だけにすると、SSR だけ ON のときに動く物体の速度が 0 になり、
    //   プリパスのインスタンシング経路も無効化されて無駄に遅くなる。
    const bool ssGiWantsPrepass =
        m_screenSpaceGi && m_screenSpaceGi->IsReady() && taaViewOk
        && (m_scene->GetSsrSettings().enabled || m_scene->GetSsgiSettings().enabled);
    // ★FU-E-23: RT 影デノイザ / RT-AO / RT 反射も速度プリパスを要求する（velocityPrepass の条件と揃えること。renderer/VelocityPolicy.h）。
    //   ここに入れないと前ワールド VB が無いまま速度パスが個別ドローへ落ち、フォワードの自動インスタンシングと Z がずれて大きな面が欠ける。
    PrepareFrameVelocityInputs velIn;
    velIn.taaActive = taaActive;
    velIn.ssGiWantsPrepass = ssGiWantsPrepass;
    velIn.ssrEnabled = m_scene->GetSsrSettings().enabled;
    velIn.ssgiEnabled = m_scene->GetSsgiSettings().enabled;
    velIn.rtSceneReady = m_rtScene != nullptr;
    velIn.taaPassExists = m_taaPass != nullptr;
    {
        const RtSettings& rtVel = m_scene->GetRtSettings();
        velIn.rtShadowEnabled = rtVel.shadowEnabled;
        velIn.rtShadowDenoise = rtVel.shadowDenoise;
        velIn.rtAoEnabled     = rtVel.aoEnabled;
        velIn.rtReflEnabled   = rtVel.reflectionsEnabled;
    }
    const VelocityPrepassReasons velReasons = MakePrepareFrameVelocityReasons(velIn);
    const bool wantsVelocityPrevWorld = WantsVelocityPrevWorld(velReasons);   // velocityPrepass の上位集合（理由は VelocityPolicy.h）
    if (wantsVelocityPrevWorld) EnsureInstancePrevBuffer();
    m_trackPrevWorld = wantsVelocityPrevWorld;

    // ★かつてここに「ビューポート矩形が変わったら履歴を捨てる」ブロックがあったが、
    //   #16 でシーンは常に RT 全面に描くようになり、履歴の UV 対応が表示矩形に依存しなくなった。
    //   レンダー解像度が変わったときは ApplyRenderResolution() が履歴を捨てる。

    // ===== TAA ジッタ =====
    // ハルトン(2,3)列で投影行列を ±0.5px ずらす。Camera 自体には一切入れない
    //   → エディタのピッキング / ギズモ / MCP project_world_to_screen が影響を受けない。
    // ★ジッタ行列の数学（DirectXMath は行ベクトル規約 v' = v * M）:
    //   clip = v * P の後に T = XMMatrixTranslation(jx, jy, 0) を掛けると
    //   clip' = clip * T で clip'.x = clip.x + clip.w * jx。
    //   透視では clip.w = z_view、正射では clip.w = 1 なので、どちらでも NDC が jx 平行移動する
    //   （_31/_32 を直接いじる透視専用の方法より汎用で安全）。
    // ★ジッタ幅は「レンダー解像度の 1px」基準（ラスタライズするのはレンダー解像度）。
    // ★DLSS のときは位相数を 8 ×（出力/内部）² に増やす（TAA の固定 8 では Quality で 18 位相に足りない）。
    //   ジッタ量は ±0.5px 固定（jitterScale は TAA 専用の調整）。
    if (m_dlssThisFrame)  m_taaJitterNdc = m_upscaler->NextJitterNdc(rW, rH, (m_postW > 0) ? m_postW : rW);
    else if (taaActive)   m_taaJitterNdc = m_taaPass->NextJitterNdc(
        AppAccess::TaauWanted(*this) ? upscale::JitterPhaseCount(rW, (m_postW > 0) ? m_postW : rW)   // W2-RQ-C9: TAAU は DLSS と同じ位相数（8 × (出力/内部)²）
                                     : static_cast<u32>(taaCfg.sampleCount), rW, rH, taaCfg.jitterScale);
    else                  m_taaJitterNdc = {0.0f, 0.0f};
    const XMFLOAT2 jitterNdc = m_taaJitterNdc;

    // ラスタライズ用（ジッタあり）と、計算用（ジッタなし）を明確に分ける。
    //   camVPJ … 深度プリパス/フォワード/パーティクル/スプライト＝実際に画を出すもの全部
    //   camVP  … 再投影・深度線形化・太陽投影・カスケード分割・ピッキング＝ジッタ厳禁のもの
    const XMMATRIX camVP  = m_camera->GetViewProjMatrix();
    const XMMATRIX camVPJ = taaActive
        ? XMMatrixMultiply(m_camera->GetViewMatrix(),
              XMMatrixMultiply(m_camera->GetProjectionMatrix(),
                               XMMatrixTranslation(jitterNdc.x, jitterNdc.y, 0.0f)))
        : camVP;

    // フレーム描画リストを構築（1回）。以降の影/プリパス/メイン/プレビューの全パスで共有する。
    BuildDrawList();   // 内部で buildList / listSort を別々に計時する

    // instancing リングのカーソルをフレーム先頭でリセット。
    // 影4カスケード → 深度プリパス → メイン → プレビューの順に連番で追記していく。
    m_instanceCursor = 0;

    // ===== DXR: BLAS の遅延構築 + TLAS の再構築（計画09 Step 1）=====
    // ★CSM のパスより前に建てる。RT サン影が有効かどうかが決まらないと、
    //   CSM が「RT の担当ぶんを描かない」排他モードに入れないため。
    m_rtShadowActiveThisFrame  = false;
    m_rtSkinnedActiveThisFrame = false;
    bool rtAoActive = false;
    // ★DDGI のプローブ更新は「ここ」では回せない。プローブが点光源/スポットを拾うには
    //   Sub<LightingState>().clusteredLighting->UploadLights() が済んでいる必要があり、それは後段（クラスタ
    //   カリング）で起きる。ここでは TLAS のアドレスだけ持ち越して、更新は後段でやる。
    bool ddgiTlasOk = false;
    D3D12_GPU_VIRTUAL_ADDRESS ddgiTlas = 0, ddgiGeoInfo = 0;
    if (m_dxrEnabled && m_rtScene && m_rtScreenPass && m_rtScreenPass->IsReady() && m_scene)
    {
        const RtSettings& rtCfg = m_scene->GetRtSettings();
        // 深度からワールドを復元する都合で透視カメラ限定（SSAO / コンタクトシャドウと同じ条件）。
        const bool rtViewOk = !(m_editorCtx && m_editorCtx->view2D) && !m_camera->IsOrthographic();
        const bool wantDebug = (m_renderDebugMode == static_cast<u32>(RenderDebugMode::RtHit)
                             || m_renderDebugMode == static_cast<u32>(RenderDebugMode::RtDiff)
                                 || m_renderDebugMode == static_cast<u32>(RenderDebugMode::RtAlbedo));
        // ★DDGI も TLAS が要る。ここに入れておかないと「ddgiEnabled:true にしたのに
        //   forceBuildTlas も一緒に立てないと何も起きない」という罠になる。
        //   DDGI はワールド空間なので rtViewOk（透視カメラ限定）は課さない。
        const bool ddgiWant = m_ddgi && m_scene->GetDdgiSettings().enabled;
        const bool want = (rtViewOk
                        && (rtCfg.shadowEnabled || rtCfg.aoEnabled || rtCfg.forceBuildTlas || wantDebug
                            || rtCfg.reflectionsEnabled))
                        || ddgiWant;
        if (want)
        {
            // シーンを作り直したら BLAS キャッシュを丸ごと捨てる。Mesh* は解放後に
            // 同じアドレスへ再確保され得るので、内容比較だけでは検出できない（N30 と同じ話）。
            if (m_rtSceneGenSeen != m_sceneGeneration)
            {
                m_rtScene->Invalidate();
                m_rtSceneGenSeen = m_sceneGeneration;
                m_rtBuiltHash    = 0;   // 前フレームの TLAS は死んだ BLAS を指している
            }

            const XMFLOAT3 camP = m_camera->GetPosition();

            // スキンドを TLAS に入れられるのは compute スキニングが生きているフレームだけ。
            // ★この 1 変数を IsRaytracedItem() の両方の呼び出し側が見る（CSM 排他 / TLAS 詰め込み）。
            const bool skinnedInTlas = (m_skinningCompute != nullptr);
            m_rtSkinnedActiveThisFrame = skinnedInTlas;
            // ヒット点で頂点属性 / アルベドを引く表（GeometryInfo）を作れる GPU か。
            const bool wantGeoInfo = m_graphicsDevice->SupportsDynamicResources();

            RaytracingScene::BuildDesc bd;
            bd.frameIndex   = frameIndex;
            bd.maxInstances = (rtCfg.maxInstances > 0)
                            ? static_cast<u32>(rtCfg.maxInstances) : RaytracingScene::kMaxRtInstances;

            // ===== シーンが動いていないフレームは TLAS を組み直さない =====
            // dead_mall（静的メッシュ 13,522 体 / TLAS 20,346 インスタンス）で計測すると、
            // 下の詰め込みループ(rtFeed)と Build(rtBuild)だけで CPU 11ms/フレーム 使っていた。
            // 全部静的なので 2 フレーム目以降はまるごと無駄。BuildDrawList が走査のついでに
            // 作った内容ハッシュ（ワールド行列・メッシュ・ジオメトリ版・マテリアル SRV）が
            // 前回の構築時と一致するなら、前フレームの TLAS をそのまま使う。
            // ★カメラが動いただけでは組み直さない（ハッシュにカメラを混ぜていない）。距離ソートは
            //   上限超過時の間引きにしか効かず、間引き中は IsLastBuildCacheable() が false を返す。
            // ★forceBuildTlas / スキンドがいるフレーム / ハッシュ未計算 は従来どおり毎フレーム構築。
            // staticKey = 静的部分の鍵（スキンドのワールド行列は入っていない）。スキンドがいるフレームでも
            // 静的インスタンス記述 / GeometryInfo のキャッシュ（RaytracingScene::CanReuseStatic）に使う。
            // rtHash = TLAS 丸ごと再利用の鍵（スキンドが 0 体のときだけ）。
            u64 staticKey = 0;
            if (m_rtContentHashValid && !rtCfg.forceBuildTlas)
            {
                staticKey = m_rtContentHash;
                RtHashMix(staticKey, bd.maxInstances);   // 上限が変われば入る中身も変わる
                RtHashMix(staticKey, (skinnedInTlas ? 1u : 0u) | (wantGeoInfo ? 2u : 0u));
                if (staticKey == 0) staticKey = 1;       // 0 は「使い回し不可」の予約値
            }
            const u64 rtHash = (m_rtDynamicItems == 0) ? staticKey : 0;

            bool tlasOk = false;
            if (rtHash != 0 && rtHash == m_rtBuiltHash && m_rtScene->ReuseLastFrame())
            {
                // コマンドを 1 本も積まない＝GPU の raytracing パスも 0ms になる。
                tlasOk = true;
            }
            else
            {
            // ★ここから下は BuildDrawList の計時ブロックと同じ流儀で、字下げを増やさずに
            //   スコープだけ開ける（従来経路の中身は 1 行も変えていない）。
            // 静的部分を CPU キャッシュから写せるか。Feed（下）と Build の両方へこの 1 変数を渡す。
            const bool staticReuse = (staticKey != 0) && m_rtScene->CanReuseStatic(staticKey);
            bd.staticHash  = staticKey;
            bd.reuseStatic = staticReuse;
            GpuMarker::Begin(nativeCmdList, m_gpuTimer.get(), GpuTimer::Raytracing);
            if (m_skinningCompute) m_skinningCompute->BeginFrame();
            {
            CpuScopeTimer _tRtFeed(&m_cpuMs[CpuRtFeed]); DX12_PROFILE_ZONE_N("Rt/Feed");

            // 除外された数は診断（dx12_diagnose の dxr 検査）で「なぜキャラの影が
            // RT に出ないのか」を説明するために数えておく。
            // アルファテスト(MASK)は RT2 以降 TLAS に入るので除外数は常に 0（互換のため引数は残す）。
            u32 skippedSkin = 0, skippedTransp = 0, skippedMask = 0;
            for (const DrawItem& it : m_drawItems)
            {
                if (it.skin && !skinnedInTlas)  ++skippedSkin;
                else if (it.sortKey == 3u)      ++skippedTransp;
            }
            m_rtScene->BeginFrame(camP, skippedSkin, skippedTransp, skippedMask);

            auto& rtReg = m_scene->GetRegistry();

            // レイのヒット点で頂点属性 / アルベドを引くための表（計画09 Step 5）。
            // ★SRV の払い出しはここが初回＝RT を使わないプロジェクトでは 1 個も消費しない。
            // ★スキンドでも「属性用 VB」は元メッシュのものを渡す。変形後バッファには
            //   位置しか入っていない（UV も法線も無い）が、インデックスは共有なので
            //   PrimitiveIndex と バリセントリック はそのまま使える。
            // ★S0b: 材質（tint / 自己発光 / テクスチャ SRV）はパストレーサーと【共有】の解決関数から取る
            //   （PtHost::ResolveHitMaterial。フォワードと同じ優先順・8bit 量子化込み）。
            //   ＝ DDGI のヒットとパストレーサーのヒットで色 / 発光が同じ値になる。
            auto makeGeoInfo = [&](const DrawItem& dit, u32 mi) -> RaytracingScene::GeometryInfo
            {
                RaytracingScene::GeometryInfo g{};
                Mesh* mesh = dit.renderer->meshes[mi];
                if (!wantGeoInfo || !mesh) return g;
                mesh->EnsureRaytracingSrvs(*m_graphicsDevice, *m_srvHeap);
                g.vbSrvIndex = mesh->GetVbSrvIndex();
                g.ibSrvIndex = mesh->GetIbSrvIndex();
                // RT2: アルファテスト(MASK)。ResolveAlphaParams が描画・影・深度と共通の合成規則
                // （マテリアル + MeshRenderer の alphaModeOverride / alphaCutoffOverride）。
                // カットオフは ShadowMask と同じ 8bit 量子化（PackAlphaTestFlags が焼く値）で渡す＝影の残り方が一致する。
                const AlphaParams ap = ResolveAlphaParams(mesh->GetMaterial(), dit.renderer->alphaModeOverride,
                                                          dit.renderer->alphaCutoffOverride, dit.renderer->opacity);
                if (ap.mode == AlphaMode::Mask)
                {
                    g.flags |= RaytracingScene::kGeomFlagAlphaTest;
                    g.alphaCutoff = static_cast<float>(QuantizeUnorm8(ap.cutoff)) / 255.0f;
                }
                pt::MaterialGpu pm{};
                float emLuma = 0.0f;
                PtHost::ResolveHitMaterial(*this, dit, mi, nativeCmdList, true, pm, emLuma);
                g.baseColorSrvIndex = pm.albedoSrv;                // pt::kNoIndex == 0xFFFFFFFF
                g.tint[0] = pm.tint[0]; g.tint[1] = pm.tint[1]; g.tint[2] = pm.tint[2];
                g.emissive[0] = pm.emissive[0]; g.emissive[1] = pm.emissive[1]; g.emissive[2] = pm.emissive[2];
                if ((pm.flags & pt::kMatEmissiveTex) != 0u && pm.emissiveSrv != pt::kNoIndex)
                {
                    g.flags |= RaytracingScene::kGeomFlagEmissiveTex;
                    g.emissiveSrvIndex = pm.emissiveSrv;
                }
                // A3 修正: PT と同じ金属度 / 粗さ（DDGI ヒットの方向平均反射率の入力）
                g.metallic = pm.metallic;
                g.roughness = pm.roughness;
                if ((pm.flags & pt::kMatMrTex) != 0u && pm.mrSrv != pt::kNoIndex)
                {
                    g.flags |= RaytracingScene::kGeomFlagMrTex;
                    g.mrSrvIndex = pm.mrSrv;
                }
                return g;
            };

            for (const DrawItem& it : m_drawItems)
            {
                if (staticReuse && !it.rtDynamic) continue;   // 静的は RaytracingScene のキャッシュから写す（動的 = スキンド / ノードアニメ / 動いた物は毎回流す）
                if (!IsRaytracedItem(it, skinnedInTlas)) continue;
                const MeshRenderer& r = *it.renderer;
                const XMMATRIX world = XMLoadFloat4x4(&it.world);

                // ---- スキンド: compute でローカル空間の変形後頂点を作ってから BLAS へ ----
                if (it.skin)
                {
                    const auto* skelAnim = rtReg.try_get<SkeletalAnimation>(it.e);
                    if (!skelAnim || !skelAnim->animator) continue;
                    // ポーズのハッシュ。前フレームと同じならスキニングも BLAS 再構築も省く。
                    const auto& mats = skelAnim->animator->GetSkinningMatrices();
                    const u64 poseHash = HashBonesFnv1a(mats);
                    const D3D12_GPU_VIRTUAL_ADDRESS bonesVa = it.skin->GetGpuAddress(frameIndex);
                    for (u32 mi = 0; mi < static_cast<u32>(r.meshes.size()); ++mi)
                    {
                        if (!r.meshes[mi]) continue;
                        // ★キーは (エンティティ, サブメッシュ)。Mesh* は複数エンティティで
                        //   共有されるのでキーに使えない（同じキャラ 10 体が同じポーズになる）。
                        const u64 key = (static_cast<u64>(entt::to_integral(it.e)) << 32) | (mi + 1);
                        const auto va = m_skinningCompute->Skin(nativeCmdList, *m_graphicsDevice,
                                                                key, *r.meshes[mi], bonesVa, poseHash);
                        if (va == 0) continue;
                        const auto& vbv = r.meshes[mi]->GetVertexBuffer().GetView();
                        const u32 vcount = (vbv.StrideInBytes != 0)
                                         ? vbv.SizeInBytes / vbv.StrideInBytes : 0;
                        // 変形後頂点はローカル空間なので world は静的とまったく同じものを渡す。
                        XMMATRIX meshWorld = world;
                        if (it.hasNodeAnim && mi < static_cast<u32>(r.meshNodeTransforms.size()))
                            meshWorld = XMLoadFloat4x4(&r.meshNodeTransforms[mi]) * world;
                        m_rtScene->AddSkinnedInstance(key, r.meshes[mi], va, vcount, poseHash,
                                                      meshWorld, it.center,
                                                      makeGeoInfo(it, mi));
                    }
                    continue;
                }

                for (u32 mi = 0; mi < static_cast<u32>(r.meshes.size()); ++mi)
                {
                    if (!r.meshes[mi]) continue;
                    // ノードアニメのメッシュ単位変換はラスタ側と同じ式で合成する
                    // （RenderSceneMeshes の meshWorld = nodeMat * world）。ここがズレると
                    // render_debug の rtDiff で一発で分かる。
                    XMMATRIX meshWorld = world;
                    if (it.hasNodeAnim && mi < static_cast<u32>(r.meshNodeTransforms.size()))
                        meshWorld = XMLoadFloat4x4(&r.meshNodeTransforms[mi]) * world;
                    m_rtScene->AddInstance(r.meshes[mi], meshWorld, it.center,
                                           makeGeoInfo(it, mi), it.rtDynamic);
                }
            }

            // GPU 駆動のインスタンス群（4-3）: DrawItem へ展開していない群のインスタンスを、群の実体（CPU 側のデータ）から TLAS へ入れる。
            // 不透明の静的メッシュだけが GPU 経路に乗る条件なので IsRaytracedItem は常に true。材質（GeometryInfo）は群で共通＝サブメッシュごとに 1 回だけ解決する。
            // 組み直す（TLAS の内容ハッシュが変わった）フレームだけここへ来る。
            for (const GpuInstFrameGroup& fg : Sub<GpuInstState>().frame)
            {
                if (staticReuse) break;   // GPU 駆動の群は静的＝キャッシュに入っている
                const MeshRenderer& r = *fg.renderer;
                DrawItem rep{};
                rep.e = fg.e;
                rep.renderer = &r;
                std::vector<RaytracingScene::GeometryInfo> gi(r.meshes.size());
                instgpu::LocalBounds lb;
                {
                    XMVECTOR lmn = XMVectorReplicate(FLT_MAX), lmx = XMVectorReplicate(-FLT_MAX);
                    for (u32 mi = 0; mi < static_cast<u32>(r.meshes.size()); ++mi)
                    {
                        if (!r.meshes[mi]) continue;
                        gi[mi] = makeGeoInfo(rep, mi);
                        const XMFLOAT3 a = r.meshes[mi]->GetAABBMin(), b = r.meshes[mi]->GetAABBMax();
                        lmn = XMVectorMin(lmn, XMLoadFloat3(&a)); lmx = XMVectorMax(lmx, XMLoadFloat3(&b));
                        lb.valid = true;
                    }
                    XMStoreFloat3(&lb.mn, lmn); XMStoreFloat3(&lb.mx, lmx);
                }
                const auto& worlds = instgroup::WorldMatrices(m_scene->GetRegistry(), fg.e, *fg.set);
                for (u32 i = 0; i < fg.count; ++i)
                {
                    const instgpu::InstanceRecord rec = instgpu::MakeRecord(worlds[i], lb);   // 中心（上限超過時の距離ソート用）は DrawItem::center と同じ式
                    const XMMATRIX world = XMLoadFloat4x4(&worlds[i]);
                    const XMFLOAT3 center{rec.center[0], rec.center[1], rec.center[2]};
                    for (u32 mi = 0; mi < static_cast<u32>(r.meshes.size()); ++mi)
                        if (r.meshes[mi]) m_rtScene->AddInstance(r.meshes[mi], world, center, gi[mi]);
                }
            }

            // compute の書き込みを AS ビルド入力（NON_PIXEL_SHADER_RESOURCE）へ遷移させる。
            // ★静的メッシュで「バリア不要」なのは VB が GENERIC_READ で置かれているからで、
            //   compute の出力には当てはまらない。ここを抜かすとゴミの BVH ができる。
            if (m_skinningCompute)
                m_skinningCompute->TransitionForAccelerationStructureBuild(nativeCmdList);
            }   // _tRtFeed

            {
            CpuScopeTimer _tRtBuild(&m_cpuMs[CpuRtBuild]); DX12_PROFILE_ZONE_N("Rt/Build");
            tlasOk = m_rtScene->Build(*m_graphicsDevice, nativeCmdList, bd);
            }   // _tRtBuild

            if (m_skinningCompute) m_skinningCompute->EndFrame();
            GpuMarker::End(nativeCmdList, m_gpuTimer.get(), GpuTimer::Raytracing);

            // 次フレームで使い回せるのは「欠けの無い TLAS が建った」ときだけ。
            // （スキンド / 上限間引き / BLAS の遅延構築が残っている場合は false が返る）
            m_rtBuiltHash = (tlasOk && m_rtScene->IsLastBuildCacheable()) ? rtHash : 0;
            }   // 従来経路

            if (tlasOk)
            {
                m_rtShadowActiveThisFrame = rtCfg.shadowEnabled;
                rtAoActive                = rtCfg.aoEnabled;

                // DDGI 用に TLAS を持ち越す（更新自体はライトが揃う後段で回す）。
                ddgiTlasOk  = true;
                ddgiTlas    = m_rtScene->GetTlasAddress();
                ddgiGeoInfo = m_rtScene->GetGeometryInfoAddress();
            }
        }
    }
    // DXR パストレーサー(リファレンスレンダー。既定 OFF)。要求が無ければ PtHost 自体が無く、ここは何もしない。
    // ★描画経路には触れない: ジョブ中だけ「GPU 時間の予算つき」のディスパッチをこのフレームのコマンドリストへ足す。
    PathTracerTick(nativeCmdList);
    // エディタのライティング窓へ実行時状態を流す（非対応 GPU で理由を出すため）。
    if (m_editorCtx)
    {
        m_editorCtx->dxrSupported   = m_dxrEnabled;
        m_editorCtx->dxrTier        = m_graphicsDevice
                                    ? static_cast<int>(m_graphicsDevice->GetRaytracingTier()) : 0;
        m_editorCtx->dxrShaderModel = m_graphicsDevice
                                    ? static_cast<int>(m_graphicsDevice->GetHighestShaderModel()) : 0;
        if (m_rtScene)
        {
            const auto& st = m_rtScene->GetStats();
            m_editorCtx->dxrInstances      = st.instances;
            m_editorCtx->dxrSkippedSkinned = st.skippedSkinned;
            m_editorCtx->dxrAsBytes        = st.blasBytes + st.tlasBytes
                                           + st.scratchBytes + st.instanceDescBytes;
        }
    }

    // ---- 後段（ビュー / オーバーレイ / ImGui / 送信）へ渡す ----
    frame.frameIndex = frameIndex;
    frame.totalTime  = totalTime;
    frame.vpLeft = vpLeft;  frame.vpTop = vpTop;  frame.vpW = vpW;  frame.vpH = vpH;
    frame.mainOutX = mainX;  frame.mainOutY = mainY;  frame.mainOutW = mainW;  frame.mainOutH = mainH;
    frame.rW = rW;  frame.rH = rH;
    frame.lightDirF3   = lightDirF3;
    frame.lightColorF3 = lightColorF3;
    frame.lightAmbient = lightAmbient;
    frame.taaActive    = taaActive;
    frame.jitterNdc    = jitterNdc;
    XMStoreFloat4x4(&frame.camVP,  camVP);
    XMStoreFloat4x4(&frame.camVPJ, camVPJ);
    XMStoreFloat4x4(&frame.camView, m_camera->GetViewMatrix());
    XMStoreFloat4x4(&frame.camProj, m_camera->GetProjectionMatrix());
    frame.camPos   = m_camera->GetPosition();
    frame.camNear  = m_camera->GetNearZ();
    frame.camFar   = m_camera->GetFarZ();
    frame.camOrtho = m_camera->IsOrthographic();
    frame.rtAoActive  = rtAoActive;
    frame.ddgiTlasOk  = ddgiTlasOk;
    frame.ddgiTlas    = ddgiTlas;
    frame.ddgiGeoInfo = ddgiGeoInfo;
}

// ---------------------------------------------------------------------------
// メインカメラの ViewDesc。PrepareFrame が確定したカメラ・ジッタ・解像度をそのまま詰める
// （行列は PrepareFrame が Camera から 1 回だけ取った値＝旧コードが各所で Camera から
//  取り直していた値とビット単位で同じ）。
// ---------------------------------------------------------------------------
ViewDesc Application::MakeMainViewDesc(const RenderFrameContext& frame) const
{
    ViewDesc v{};
    v.name             = "main";
    v.view             = frame.camView;
    v.proj             = frame.camProj;
    v.viewProj         = frame.camVP;
    v.position         = frame.camPos;
    v.nearZ            = frame.camNear;
    v.farZ             = frame.camFar;
    v.orthographic     = frame.camOrtho;
    v.jitterNdc        = frame.jitterNdc;
    v.viewProjJittered = frame.camVPJ;
    v.width            = frame.rW;
    v.height           = frame.rH;
    v.sceneColor       = m_sceneRT.get();
    v.depth            = m_depthBuffer.Get();
    v.depthDsv         = m_dsvHandle;
    v.depthSrvIndex    = m_depthSrvIndex;
    v.perFrameCB       = m_perFrameCB.get();
    v.outputToBackBuffer = true;
    v.outX = frame.mainOutX;  v.outY = frame.mainOutY;  v.outW = frame.mainOutW;  v.outH = frame.mainOutH;
    if (OffscreenCaptureFrame())   // Q2: 出力はオフスクリーン RT の全面（RenderPostChain が出力先を差し替える）
    { v.outX = 0; v.outY = 0; v.outW = Sub<McpIoState>().finalShot.offW; v.outH = Sub<McpIoState>().finalShot.offH; }
    v.features   = kViewAllFeatures;
    v.primary    = true;
    v.isGameView = (m_isGameMode || m_engineMode == EngineMode::Playing);
    return v;
}

// ---------------------------------------------------------------------------
// 1 ビューを描く: 影 → 深度プリパス群 → クラスタ / DDGI / デカール / フォグ →
// スカイ → Forward+ → デバッグ線 → パーティクル → ワールドスプライト → render_debug →
// ポスト（TAA → … → uber）→ 出力先。
// 何を走らせるかは view.features、フレームで 1 回だけの仕事（計測 / 統計 / シーン側の更新 /
// 履歴）は view.primary が決める（renderer/ViewDesc.h）。メインカメラは全部立てて呼ぶ。
// ---------------------------------------------------------------------------
void Application::RenderView(const ViewDesc& view, RenderFrameContext& frame)
{
    using namespace DirectX;
    ID3D12GraphicsCommandList* const nativeCmdList = frame.cmd;

    // MASK（アルファクリップ）マテリアルを影パスでも抜くための PSO 束。
    // ★これを渡さないと「葉は抜けているのに影は板」になる。ShadowMask.hlsl 参照。
    const DepthMaskPsos shadowMaskPsos{ m_shadowMaskPSO.get(), m_shadowMaskPSOInst.get(),
                                        m_shadowMaskPSOSkinned.get() };

    // ---- このビューの視点（Camera は読まない。ViewDesc だけが真実）----
    const XMMATRIX camView  = XMLoadFloat4x4(&view.view);
    const XMMATRIX camProj  = XMLoadFloat4x4(&view.proj);
    const XMFLOAT3 viewPos  = view.position;
    const f32      viewNear = view.nearZ;
    const f32      viewFar  = view.farZ;
    const bool     viewOrtho = view.orthographic;
    const bool     primary   = view.primary;
    // 仮想ジオメトリ P3: プロキシの skip は主ビューの深度プリパス〜フォワードの間だけ（影パスや別ビューへ漏らさない。どの出口でも戻す）。
    Sub<VgState>().skipProxies = false;
    struct VgSkipReset { bool& f; ~VgSkipReset() { f = false; } } vgSkipReset{Sub<VgState>().skipProxies};

    // PrepareFrame / ViewDesc が確定した値（名前は旧 Render() のローカル変数に揃えてある）
    const u32 frameIndex = frame.frameIndex;
    const f32 totalTime  = frame.totalTime;
    // 出力矩形（旧: 表示矩形 vpLeft/vpTop/vpW/vpH）とレンダー解像度（旧: rW/rH）
    const u32 vpLeft = view.outX, vpTop = view.outY, vpW = view.outW, vpH = view.outH;
    const u32 rW = view.width, rH = view.height;
    RenderTarget* const               sceneRT  = view.sceneColor;
    ID3D12Resource* const             depthRes = view.depth;
    const D3D12_CPU_DESCRIPTOR_HANDLE depthDsv = view.depthDsv;
    const u32                         depthSrvIndex = view.depthSrvIndex;
    const XMFLOAT3 lightDirF3   = frame.lightDirF3;
    const XMFLOAT3 lightColorF3 = frame.lightColorF3;
    const float    lightAmbient = frame.lightAmbient;
    // TAA は主ビューの履歴に紐づく（副ビューには履歴も速度バッファも無い）。
    const bool     taaActive    = frame.taaActive && primary
                               && view.Has(kViewScreenSpace | kViewPostChain);
    const XMFLOAT2 jitterNdc    = view.jitterNdc;
    const XMMATRIX camVP  = XMLoadFloat4x4(&view.viewProj);
    const XMMATRIX camVPJ = XMLoadFloat4x4(&view.viewProjJittered);
    const bool     rtAoActive   = frame.rtAoActive;
    const bool     ddgiTlasOk   = frame.ddgiTlasOk;
    const D3D12_GPU_VIRTUAL_ADDRESS ddgiTlas    = frame.ddgiTlas;
    const D3D12_GPU_VIRTUAL_ADDRESS ddgiGeoInfo = frame.ddgiGeoInfo;

    // GPU / CPU の計測と描画統計は主ビューだけ（GpuTimer は 1 スコープにつきフレーム 1 組しか
    // 記録できないので、副ビューが同じスコープを開くと主ビューの値を壊す）。
    auto gpuBegin = [&](GpuTimer::Scope s) { if (primary) GpuMarker::Begin(nativeCmdList, m_gpuTimer.get(), s); };
    auto gpuEnd   = [&](GpuTimer::Scope s) { if (primary) GpuMarker::End(nativeCmdList, m_gpuTimer.get(), s); };
    auto cpuSlot  = [&](CpuScope s) -> f32* { return primary ? &m_cpuMs[s] : nullptr; };

    // パス（renderer/RenderPass.h）が共有する実行文脈。深度はこのビューが追いかける（パスは入口で
    // 要る状態を Require する。追跡の外のコードへ渡す前にビューが DEPTH_WRITE へ戻す）。
    // ★深度プリパス群（まだパスになっていない）は生の遷移で往復して DEPTH_WRITE に戻して抜けるので、
    //   追跡の値（DEPTH_WRITE）とずれない。
    TrackedState depthState{depthRes, D3D12_RESOURCE_STATE_DEPTH_WRITE};
    RenderPassContext passCtx{};
    passCtx.cmd        = m_commandList.get();
    passCtx.native     = nativeCmdList;
    passCtx.srvHeap    = m_srvHeap.get();
    passCtx.frameIndex = frameIndex;
    passCtx.timer      = primary ? m_gpuTimer.get() : nullptr;
    passCtx.depth      = &depthState;

    // ---- W05-25: ステージフック（登録 0 件のステージは何も記録しない）----
    // b1 を作る前（影・深度プリパス）のステージでは perFrame は 0 / null。
    const FrameConstantsData* stagePfCpu = nullptr;
    D3D12_GPU_VIRTUAL_ADDRESS stagePfVa  = 0;
    // 機能から受け取るもの（灯・速度プリパス要求・コンタクトシャドウ差し込み）と、ステージで有効な資源の旗。
    struct StageWiring
    {
        Application*              app = nullptr;
        std::vector<ClusterLight> lights;          // AppendClusterLights の受け皿（ライト収集の後で Sub<LightingState>().clusterLights へ足す）
        bool                      velocityReq = false;
        ContactShadowWriter       contactShadow;
        bool                      sceneValid  = false;   // sceneRT が RENDER_TARGET で描画済みの位置か
        bool                      depthValid  = false;   // 今フレームの深度が出来ている位置か
        bool                      prepassActive = false; // 深度プリパスが走ったフレームか（PSO の LESS / LESS_EQUAL）
        u32                       hiZSrv      = 0xFFFFFFFFu;
        u32                       velocitySrv = 0xFFFFFFFFu;
        VolumetricFogView         fog{};                 // W2-C7: V2 が動いたフレームだけ（StageCtx::fog へ）
        bool                      fogValid    = false;
    } wiring;
    wiring.app = this;
    struct StageStateOps { CommandList* cl; RenderTarget* rt; TrackedState* depth; RenderTarget* vel; } stateOps{m_commandList.get(), sceneRT, &depthState, nullptr};   // vel: W2-C1（RQ-C13）AfterTranslucent の速度 RT
    auto runStage = [&](Stage st)
    {
        if (!m_features || m_features->Empty(st)) return;
        StageCtx sc{};
        sc.cmd        = nativeCmdList;
        sc.view       = &view;
        sc.internalW  = rW;  sc.internalH = rH;
        sc.outW       = m_postW; sc.outH = m_postH;
        sc.frameIndex = frameIndex;
        sc.primary    = primary;
        if (primary && m_backendExt && m_backendExt->csmCache) sc.csmStatic = m_backendExt->csmCache->View();   // W2-C5（null = 静的層なし）
        if (primary && wiring.fogValid) sc.fog = &wiring.fog;   // W2-C7（積分の SRV。V2 が動いたフレームだけ。null = 従来）
        // sceneColor は RENDER_TARGET に遷移してクリアした後（BeforeForwardOpaque 以降）だけ有効。それ以前は読み取り状態で未描画。
        if (wiring.sceneValid)
        {
            sc.sceneColor      = sceneRT->GetResource();
            sc.sceneRtv        = sceneRT->GetRtv();
            sc.sceneColorState = sceneRT->GetState();
            sc.TransitionSceneColorFn = [](void* u, D3D12_RESOURCE_STATES to)
            { auto* o = static_cast<StageStateOps*>(u); o->rt->Transition(*o->cl, to); };
        }
        if (wiring.depthValid)
        {
            sc.depth         = depthRes;
            sc.depthResState = depthState.state;
            if (depthSrvIndex != 0xFFFFFFFFu) sc.depthSrv = m_srvHeap->GetGpuHandle(depthSrvIndex);
            sc.TransitionDepthFn = [](void* u, D3D12_RESOURCE_STATES to)
            { auto* o = static_cast<StageStateOps*>(u); o->depth->Require(*o->cl, to); };
        }
        sc.stateUser = &stateOps;
        // FU-E-21: AfterTranslucent だけ、読み取り専用 DSV を渡す（VFX のハードウェア深度テスト用）。
        if (st == Stage::AfterTranslucent && wiring.depthValid && depthRes && m_graphicsDevice)
            sc.depthDsvReadOnly = AcquireStageReadOnlyDsv(m_graphicsDevice->GetDevice(), depthRes);
        if (wiring.hiZSrv != 0xFFFFFFFFu)      sc.hiZSrv      = m_srvHeap->GetGpuHandle(wiring.hiZSrv);
        if (wiring.velocitySrv != 0xFFFFFFFFu) sc.velocitySrv = m_srvHeap->GetGpuHandle(wiring.velocitySrv);
        // W2-C1 / RQ-C13: AfterTranslucent の主ビューで、速度プリパスがあるフレームだけ速度 RT へ書く口を渡す（読み取り専用 DSV と同じ場所）。
        //   入口は読み取り状態（velocitySrv と同じ）。機能は RequireVelocity(RENDER_TARGET) で遷移し、出口でここが入口の状態へ戻す。
        RenderTarget* const stageVelRt = (st == Stage::AfterTranslucent && primary && wiring.velocitySrv != 0xFFFFFFFFu && m_taaPass)
                                             ? m_taaPass->GetVelocityRT() : nullptr;
        const D3D12_RESOURCE_STATES entryVelState = stageVelRt ? stageVelRt->GetState() : D3D12_RESOURCE_STATE_COMMON;
        stateOps.vel = stageVelRt;
        if (stageVelRt)
        {
            sc.velocityRtv   = stageVelRt->GetRtv();
            sc.velocityState = entryVelState;
            sc.TransitionVelocityFn = [](void* u, D3D12_RESOURCE_STATES to)
            { auto* o = static_cast<StageStateOps*>(u); o->vel->Transition(*o->cl, to); };
        }
        sc.perFrameGpuVa = stagePfVa;
        sc.perFrameCpu   = stagePfCpu;   // const（読み取り専用）
        sc.descriptors   = m_srvHeap.get();
        sc.timer         = passCtx.timer;
        // コンタクトシャドウの差し込み口 / 今のフォワード PSO の選び方
        sc.contactShadow = &wiring.contactShadow;
        ForwardPsoProvider fpp;
        {
            auto P = [](const PipelineState* p) -> ID3D12PipelineState* { return p ? p->Get() : nullptr; };
            fpp.staticMesh = {P(m_pipelineState.get()), P(m_pipelineStateLEqual.get()), P(m_pipelineStateMask.get()),
                              P(m_pipelineStateMaskLEqual.get()), P(m_pipelineStateBlend.get())};
            fpp.skinned    = {P(m_skinnedPipelineState.get()), P(m_skinnedPipelineStateLEqual.get()), P(m_skinnedPipelineStateMask.get()),
                              P(m_skinnedPipelineStateMaskLEqual.get()), P(m_skinnedPipelineStateBlend.get())};
            fpp.depthPrepassActive = wiring.prepassActive;
        }
        sc.forwardPso = &fpp;
        // 灯の追加 / ミップバイアス / 速度プリパス要求。ライト収集・b1・速度判定より前のステージだけ効く（ヘッダに記載）。
        sc.self = &wiring;
        if (primary)
        {
            sc.AppendClusterLights = [](void* self, const ClusterLight* l, u32 n)
            { auto* w = static_cast<StageWiring*>(self); for (u32 i = 0; i < n; ++i) w->lights.push_back(l[i]); };
            sc.SetTexMipBiasFn = [](void* self, float b)
            { auto* w = static_cast<StageWiring*>(self); w->app->m_texMipBias = b; };
            sc.velocityPrepassRequest = &wiring.velocityReq;
        }
        const D3D12_RESOURCE_STATES entrySceneState = sceneRT->GetState();
        const D3D12_RESOURCE_STATES entryDepthState = depthState.state;
        m_features->Run(st, sc);
        // 機能が遷移していたら入口の状態へ戻す（後段の既存コードは入口の状態を前提にしている）。
        if (wiring.depthValid) depthState.Require(*m_commandList, entryDepthState);
        if (wiring.sceneValid) sceneRT->Transition(*m_commandList, entrySceneState);
        if (stageVelRt) stageVelRt->Transition(*m_commandList, entryVelState);   // W2-C1: 速度 RT も入口の状態へ（Transition は同じ状態なら何もしない）
        stateOps.vel = nullptr;
        // 機能が張り替えたかもしれないので、後段のために SRV ヒープだけ張り直す。
        m_commandList->SetDescriptorHeap(m_srvHeap->GetHeap());
    };
    if (primary && m_features) m_features->SyncResize(rW, rH, m_postW, m_postH);

    // ===== 物理ベース大気 A1: LUT 更新 + IBL 増分再ベイク（主ビューだけ・影パスより前）=====
    // ★atmosphere.enabled=false（既定）なら即 return ＝ コマンドは 1 命令も増えない。IBL の派生（t5..t7）は影・フォワード・SSGI・DDGI より前に更新される。
    if (primary) AtmosphereRecordFrame(view, frameIndex, nativeCmdList);

    // ===== GI S4: DDGI のカメラ追従（スクロール格子 + 2 カスケード）と更新の間引きの計画（主ビューだけ。b1 を書く前）=====
    // GI モード New のときだけ窓を動かす。Legacy は何もしない（従来の固定格子）。
    if (primary && m_ddgi)
    {
        // 前方向 = ビュー行列（LH・行優先）の第 3 列。窓を地面寄りへ置く地面レイが使う。
        const XMFLOAT3 viewFwd{view.view._13, view.view._23, view.view._33};
        m_ddgi->SetDeterministic(Sub<PlayState>().deterministicCapture);   // DF-W1-R1B-03: 撮影中は GPU 時間の実測で更新プローブ数を決めない
        m_ddgi->PlanFrame(m_scene->GetDdgiSettings(), m_scene->GetGiSettings().mode == GiMode::New, viewPos, viewFwd,
                          m_gpuTimer ? m_gpuTimer->GetMs(GpuTimer::Ddgi) : 0.0f);
    }

    // ===== 植生 F1: レイヤー収集 + GPU カリング（主ビュー + 影カスケード 0/1）。影パスより前 =====
    // ★FoliageLayer が 1 つも無いシーンでは foliageOn が false ＝ 以降の植生の呼び出しは全部スキップされ、コマンドは 1 命令も増えない。
    const bool foliageOn = FoliageActive();
    if (foliageOn)
    {
        const bool foliageShadows = view.Has(kViewShadows) && m_scene && m_scene->GetShadowsEnabled() && !viewOrtho;
        FoliageBeginAndCull(nativeCmdList, view, frameIndex, totalTime, foliageShadows);
    }

    if (view.Has(kViewShadows))
    {
        // ===== スポットライト影スロット割当（castShadows なライトをカメラに近い順で最大kMaxShadowSpot灯）=====
        // 結果は m_spotShadowViewProj[] / m_spotShadowEntity[] に格納し、直後の影パス描画と
        // 後段のライト収集(shadowIndex書き込み)の両方で使う。
        m_numSpotShadowSlots = 0;
        {
            auto& reg = m_scene->GetRegistry();
            struct SpotShadowCandidate { entt::entity e; f32 distSq; };
            std::vector<SpotShadowCandidate> candidates;
            XMFLOAT3 camPosF3 = viewPos;
            XMVECTOR camPos = XMLoadFloat3(&camPosF3);
            auto slView = reg.view<const dx12e::SpotLight, const Transform>();
            for (auto [e, sl, tf] : slView.each())
            {
                if (!sl.castShadows) continue;
                XMMATRIX world = (tf.parent != entt::null)
                    ? ComputeWorldMatrix(reg, e) : tf.GetWorldMatrix();
                XMVECTOR d = XMVectorSubtract(world.r[3], camPos);
                candidates.push_back({e, XMVectorGetX(XMVector3LengthSq(d))});
            }
            std::sort(candidates.begin(), candidates.end(),
                     [](const auto& a, const auto& b) { return a.distSq < b.distSq; });

            const u32 n = (std::min)(static_cast<u32>(candidates.size()), kMaxShadowSpot);
            for (u32 i = 0; i < n; ++i)
            {
                entt::entity e = candidates[i].e;
                const auto& sl = reg.get<const dx12e::SpotLight>(e);
                const auto& tf = reg.get<const Transform>(e);
                XMMATRIX world = (tf.parent != entt::null)
                    ? ComputeWorldMatrix(reg, e) : tf.GetWorldMatrix();
                XMVECTOR pos = world.r[3];
                XMVECTOR dir = XMVector3Normalize(XMLoadFloat3(&sl.direction));
                // dir がワールドYにほぼ平行だと LookToLH の up ベクトルが縮退するので切り替える。
                XMVECTOR up = (std::fabs(XMVectorGetY(dir)) > 0.99f)
                    ? XMVectorSet(0.0f, 0.0f, 1.0f, 0.0f) : XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f);

                f32 outerDeg = (std::max)(sl.outerConeDeg, sl.innerConeDeg);
                f32 fov = (std::min)(XMConvertToRadians(outerDeg) * 2.0f * 1.02f, XMConvertToRadians(170.0f));
                f32 range = (std::max)(sl.range, 0.2f);

                XMMATRIX lightView = XMMatrixLookToLH(pos, dir, up);
                XMMATRIX lightProj = XMMatrixPerspectiveFovLH(fov, 1.0f, 0.1f, range);
                XMStoreFloat4x4(&m_spotShadowViewProj[i], lightView * lightProj);
                m_spotShadowEntity[i] = e;
            }
            m_numSpotShadowSlots = n;
        }

        runStage(Stage::BeforeShadows);
        gpuBegin(GpuTimer::Shadows);
        m_passBucket = primary ? &m_passShadow : &m_passOther;
        // ヒープ / ルートシグネチャ / 遷移 / ビューポート / クリアは ShadowMapPass が張る
        // （RenderPass.h の状態の契約）。ここは「どのスライスをどの viewProj で描くか」だけ。
        // 描く中身は 3 種とも RenderDepthOnlyScene（影 PSO / 1 段粗い LOD / MASK は ShadowMask）。
        // W1-C6: epic=true は Epic の動的 CSM 用の D16 / DepthClip=FALSE の PSO 束（UpdateEpicCsm が作る）で描く。
        EpicCsmState* const epicSt = (m_backendExt && m_backendExt->epicCsm.active && m_backendExt->epicCsm.psosValid) ? &m_backendExt->epicCsm : nullptr;
        const DepthMaskPsos epicMaskPsos{ epicSt ? epicSt->maskStat.get() : nullptr, epicSt ? epicSt->maskInst.get() : nullptr,
                                          epicSt ? epicSt->maskSkin.get() : nullptr };
        auto shadowDepth = [&](bool skipRtCovered, bool epic = false)
        {
            return [&, skipRtCovered, epic](const ShadowMapPass::Slice& s)
            {
                if (epic && epicSt)
                {
                    RenderDepthOnlyScene(XMLoadFloat4x4(&s.viewProj), *epicSt->stat, *epicSt->skin,
                                         /*updateSkinning*/ false, frameIndex, /*lodBias*/ 1,
                                         epicSt->inst.get(), /*prepass*/ nullptr,
                                         skipRtCovered, /*cascadeTexelWorld*/ s.texelWorld,
                                         &epicMaskPsos);
                    return;
                }
                RenderDepthOnlyScene(XMLoadFloat4x4(&s.viewProj),
                                     *m_shadowPipelineState, *m_shadowSkinnedPipelineState,
                                     /*updateSkinning*/ false, frameIndex, /*lodBias*/ 1,
                                     m_shadowPipelineStateInst.get(), /*prepass*/ nullptr,
                                     skipRtCovered, /*cascadeTexelWorld*/ s.texelWorld,
                                     &shadowMaskPsos);
            };
        };

        // ===== スポットライト影パス =====
        if (m_scene && m_scene->GetShadowsEnabled() && m_numSpotShadowSlots > 0)
        {
            std::array<ShadowMapPass::Slice, kMaxShadowSpot> slices{};
            for (u32 i = 0; i < m_numSpotShadowSlots; ++i)
            {
                slices[i].dsv      = m_spotShadowDsvHandles[i];
                slices[i].viewProj = m_spotShadowViewProj[i];
            }
            ShadowMapPass::Inputs si{};
            si.name       = "SpotShadows";
            si.map        = m_spotShadowMap.Get();
            si.size       = kSpotShadowMapSize;
            si.rootSig    = m_rootSignature.get();
            si.slices     = slices.data();
            si.sliceCount = m_numSpotShadowSlots;
            si.drawDepth  = shadowDepth(/*skipRtCovered*/ false);
            ShadowMapPass(std::move(si)).Execute(passCtx);
        }

        // ===== ポイントライト影スロット割当 + 静的キャッシュ（2026-11-06 作り直し）=====
        // 旧: castShadows な灯をカメラに近い順で 2 灯、毎フレーム 12 面を描き直していた。
        //     → 屋内の天井灯 50 灯のうち影が付くのは 2 灯だけで、残りは壁を抜けて隣の部屋まで照らしていた。
        // 新: 最大 kMaxShadowPoint(16) 灯。スロットは詰めずに居座らせ、中身（灯の位置・range・範囲に入る
        //     描画物の guid とワールド行列）が前回と同じなら描き直さない。動く物・スキンドが範囲に入って
        //     いる灯だけ毎フレーム描く（上限 kMaxDynamicPointPerFrame 灯。超えた分は前の絵のまま）。
        // 優先度は「カメラが灯の影響球からどれだけ外にいるか」(max(0, dist - range))。中にいる灯が最優先。
        m_numPointShadowSlots = kMaxShadowPoint;
        m_pointShadowRenderedFaces = 0;
        std::array<bool, kMaxShadowPoint> pointNeedsRender{};
        {
            auto& reg = m_scene->GetRegistry();
            struct PointShadowCandidate { entt::entity e; f32 prio; XMFLOAT3 pos; f32 range; };
            std::vector<PointShadowCandidate> candidates;
            XMFLOAT3 camPosF3 = viewPos;
            XMVECTOR camPos = XMLoadFloat3(&camPosF3);
            auto plShadowView = reg.view<const dx12e::PointLight, const Transform>();
            for (auto [e, pl, tf] : plShadowView.each())
            {
                if (!pl.castShadows) continue;
                if (eflags::IsDisabled(reg, e)) continue;
                XMMATRIX world = (tf.parent != entt::null)
                    ? ComputeWorldMatrix(reg, e) : tf.GetWorldMatrix();
                PointShadowCandidate c{};
                c.e = e;
                XMStoreFloat3(&c.pos, world.r[3]);
                c.range = (std::max)(pl.range, 0.2f);
                const f32 dist = XMVectorGetX(XMVector3Length(XMVectorSubtract(world.r[3], camPos)));
                c.prio = (std::max)(0.0f, dist - c.range) * 1000.0f + dist;   // 球の外までの距離が主、実距離で同点を割る
                candidates.push_back(c);
            }
            std::sort(candidates.begin(), candidates.end(),
                      [](const auto& a, const auto& b) { return a.prio < b.prio; });
            if (candidates.size() > kMaxShadowPoint) candidates.resize(kMaxShadowPoint);

            // 居座り: 選ばれ続けている灯は前と同じスロット。外れた灯のスロットを空けて新顔へ回す。
            std::array<int, kMaxShadowPoint> slotOfCand; slotOfCand.fill(-1);
            std::array<bool, kMaxShadowPoint> slotTaken{};
            for (size_t ci = 0; ci < candidates.size(); ++ci)
                for (u32 s = 0; s < kMaxShadowPoint; ++s)
                    if (m_pointShadowCache[s].e == candidates[ci].e && !slotTaken[s])
                    { slotOfCand[ci] = static_cast<int>(s); slotTaken[s] = true; break; }
            for (size_t ci = 0; ci < candidates.size(); ++ci)
            {
                if (slotOfCand[ci] >= 0) continue;
                for (u32 s = 0; s < kMaxShadowPoint; ++s)
                    if (!slotTaken[s])
                    {
                        slotOfCand[ci] = static_cast<int>(s); slotTaken[s] = true;
                        m_pointShadowCache[s] = {candidates[ci].e, 0, false};
                        break;
                    }
            }
            for (u32 s = 0; s < kMaxShadowPoint; ++s)
            {
                if (!slotTaken[s]) m_pointShadowCache[s] = {};   // 空き（e=null で shadowIndex が付かない）
                m_pointShadowEntity[s] = m_pointShadowCache[s].e;
            }

            // 中身のハッシュ（FNV-1a 64）。範囲に入る描画物だけを見る（半透明 = alphaClass 2 は影に入らない）。
            auto fnv = [](u64 h, const void* p, size_t n) {
                const u8* b = static_cast<const u8*>(p);
                for (size_t i = 0; i < n; ++i) { h ^= b[i]; h *= 1099511628211ull; }
                return h;
            };
            constexpr u32 kMaxDynamicPointPerFrame = 6;
            u32 dynamicBudget = kMaxDynamicPointPerFrame;
            for (size_t ci = 0; ci < candidates.size(); ++ci)   // 優先度順 = 動的の予算も近い灯から使う
            {
                const auto& c = candidates[ci];
                const u32 s = static_cast<u32>(slotOfCand[ci]);
                u64 h = 1469598103934665603ull;
                h = fnv(h, &c.pos, sizeof(c.pos));
                h = fnv(h, &c.range, sizeof(c.range));
                bool dynamic = false;
                u64 itemSum = 0;
                const XMVECTOR lp = XMLoadFloat3(&c.pos);
                for (const DrawItem& it : m_drawItems)
                {
                    if (it.alphaClass == 2u) continue;
                    if (it.renderer && !it.renderer->castShadows) continue;   // 影に入らない物は動いても描き直さない
                    const f32 d = XMVectorGetX(XMVector3Length(XMVectorSubtract(XMLoadFloat3(&it.center), lp)));
                    if (d > c.range + it.radius) continue;
                    // ★描画リストの並び順に依存させない（1 個ずつのハッシュを足し合わせる）。並びは同点の
                    //   ソートで毎フレーム揺れることがあり、順に混ぜると鍵が毎フレーム変わって 16 灯 × 6 面を
                    //   全部描き直していた（UE 版の建築 3,472 体を入れたシーンで影の描画コール 5 万/フレーム）。
                    u64 hi = fnv(1469598103934665603ull, &it.guid, sizeof(it.guid));
                    hi = fnv(hi, &it.world, sizeof(it.world));
                    itemSum += hi * 0x9E3779B97F4A7C15ull + (hi >> 29);
                    if (it.skin || it.hasNodeAnim
                        || std::memcmp(&it.world, &it.prevWorld, sizeof(it.world)) != 0)
                        dynamic = true;
                }
                h = fnv(h, &itemSum, sizeof(itemSum));
                auto& cache = m_pointShadowCache[s];
                if (!cache.valid || cache.key != h)
                    pointNeedsRender[s] = true;                    // 新顔・配置が変わった（静的でも 1 回は描く）
                else if (dynamic && dynamicBudget > 0)
                {
                    pointNeedsRender[s] = true;                    // 中で何かが動いている（スキンド等）
                    --dynamicBudget;
                }
                cache.key = h;
            }
        }

        // ===== ポイントライト影パス（灯ごとに6面。D3Dキューブ面順: +X,-X,+Y,-Y,+Z,-Z）=====
        // 描くのは pointNeedsRender のスロットだけ。描かないスロットのスライスは前フレームの中身が残る
        // （ShadowMapPass はスライスごとにクリアするので、描かないスライスには触れない）。
        if (m_scene && m_scene->GetShadowsEnabled())
        {
            static const XMFLOAT3 kFaceDir[6] = {
                { 1,  0,  0}, {-1,  0,  0}, { 0,  1,  0}, { 0, -1,  0}, { 0,  0,  1}, { 0,  0, -1},
            };
            static const XMFLOAT3 kFaceUp[6] = {
                {0, 1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {0, 1, 0}, {0, 1, 0},
            };

            std::array<ShadowMapPass::Slice, kMaxShadowPoint * 6> slices{};
            u32 sliceCount = 0;
            auto& reg = m_scene->GetRegistry();
            for (u32 i = 0; i < kMaxShadowPoint; ++i)
            {
                if (!pointNeedsRender[i]) continue;
                entt::entity e = m_pointShadowEntity[i];
                if (e == entt::null || !reg.valid(e)) continue;
                const auto& pl = reg.get<const dx12e::PointLight>(e);
                const auto& tf = reg.get<const Transform>(e);
                XMMATRIX world = (tf.parent != entt::null)
                    ? ComputeWorldMatrix(reg, e) : tf.GetWorldMatrix();
                XMVECTOR pos = world.r[3];
                f32 range = (std::max)(pl.range, 0.2f);
                XMMATRIX faceProj = XMMatrixPerspectiveFovLH(XM_PIDIV2, 1.0f, 0.1f, range);

                for (u32 f = 0; f < 6; ++f)
                {
                    XMMATRIX faceView = XMMatrixLookToLH(pos, XMLoadFloat3(&kFaceDir[f]), XMLoadFloat3(&kFaceUp[f]));
                    const u32 slice = i * 6 + f;
                    slices[sliceCount].dsv = m_pointShadowDsvHandles[slice];
                    XMStoreFloat4x4(&slices[sliceCount].viewProj, faceView * faceProj);
                    ++sliceCount;
                }
                m_pointShadowCache[i].valid = true;
            }
            if (sliceCount > 0)
            {
                ShadowMapPass::Inputs pi{};
                pi.name       = "PointShadows";
                pi.map        = m_pointShadowMap.Get();
                pi.size       = kPointShadowMapSize;
                pi.rootSig    = m_rootSignature.get();
                pi.slices     = slices.data();
                pi.sliceCount = sliceCount;
                pi.drawDepth  = shadowDepth(/*skipRtCovered*/ false);
                ShadowMapPass(std::move(pi)).Execute(passCtx);
            }
            m_pointShadowRenderedFaces = sliceCount;
        }

        // ===== シャドウパス（CSM: カスケード毎に kNumCascades 回描画）=====
        // シーンで影 OFF / 正射カメラのときは丸ごとスキップ＝(全アクティブ敵 × 4カスケード)の
        // ドローと 2048²×4 のデプスフィルを撤廃（lv35 の主因）。m_shadowMap は生成時 PSR のまま＝
        // forward の t4 バインドは有効（センチネルで読まれないので未クリアでも安全）。
        if (m_scene && m_scene->GetShadowsEnabled() && !viewOrtho)
        {
            // W2-C5: 静的層（キャッシュ）の更新。mode 0（既定）は csmCache が null で何もしない。描くのは CsmStaticCache が決めた片だけ。
            if (primary && m_backendExt && m_backendExt->csmCache)
                AppAccess::CsmStaticCacheRecord(*this, nativeCmdList, frameIndex, lightDirF3, view.view, view.position, viewNear);
            // skinningBuffer はフレーム先頭で全 SkeletalAnimation を一括 Update 済み
            // （シャドウパスは影OFF/正射カメラでスキップされるため、ここでは更新しない）。
            // ★RT サン影が有効なフレームは、CSM は「RT が担当できないもの」だけを描く
            //   （スキンド / 半透明）。担当を排他にすることで、フォワードの min() 合成が
            //   静的ジオメトリのアクネ・peter-panning・カスケード境界を完全に消す。
            //   副産物として CSM のドロー数も大きく減る。
            // texelWorld = このカスケードの 1 テクセルが何メートルか。遠カスケードほど大きくなり、
            //   そこへフル解像度のメッシュを投げる無駄を passLod が落とす。
            const u32 csmCount = epiccsm::CascadeCount(epicSt != nullptr);   // Epic = 3（D16）、旧経路 = 4（D32）
            std::array<ShadowMapPass::Slice, kNumCascades> slices{};
            for (u32 ci = 0; ci < csmCount; ++ci)
            {
                slices[ci].dsv        = m_shadowDsvHandles[ci];
                slices[ci].viewProj   = m_cascadeViewProj[ci];
                slices[ci].texelWorld = 2.0f * m_cascadeRadius[ci] / static_cast<f32>(m_shadowMapSize);
            }
            ShadowMapPass::Inputs csmIn{};
            csmIn.name       = "Csm";
            csmIn.map        = m_shadowMap.Get();
            csmIn.size       = m_shadowMapSize;
            csmIn.rootSig    = m_rootSignature.get();
            csmIn.slices     = slices.data();
            csmIn.sliceCount = csmCount;
            csmIn.drawDepth  = shadowDepth(/*skipRtCovered*/ m_rtShadowActiveThisFrame, /*epic*/ epicSt != nullptr);
            // 植生: 近距離の 2 カスケードへ ExecuteIndirect で描く（遠い LOD は影を落とさない）。ShadowMapPass はスライスを 0..n-1 の順に呼ぶ。
            u32 foliageCsmSlice = 0;
            if (foliageOn)
            {
                auto baseDraw = csmIn.drawDepth;
                const bool epicMapOn = (epicSt != nullptr);
                csmIn.drawDepth = [this, nativeCmdList, baseDraw, &foliageCsmSlice, epicMapOn](const ShadowMapPass::Slice& sl)
                {
                    baseDraw(sl);
                    // PSO の DSV 形式が影マップ（D16 / D32）と合わないときは描かない（作成直後の 1 フレームの追従遅れ。UpdateEpicCsm が次の先頭で追いつく）
                    if (foliageCsmSlice < 2 && m_foliage && m_foliage->ShadowEpicOn() == epicMapOn) FoliageDrawShadow(nativeCmdList, foliageCsmSlice, sl.viewProj);
                    ++foliageCsmSlice;
                };
            }
            CpuScopeTimer _tShadow(cpuSlot(CpuShadowRec)); DX12_PROFILE_ZONE_N("Rec/Shadows");
            // 仮想ジオメトリの影（2026-11-10）: VG の物は CSM へ VG の実ジオメトリで描く（プロキシは外す）。
            //   ★RT サン影のフレームは CSM が静的物を描かない（skipRtCovered）＝ VG の影も描かない（RT は TLAS のプロキシ）。
            const bool vgShadow = primary && !m_rtShadowActiveThisFrame && PrepareVirtualGeometryShadow(viewPos);
            Sub<VgState>().shadowSkipProxies = vgShadow;
            Sub<VgState>().shadowSlice = 0;
            if (vgShadow)
            {
                // スライス番号（= カスケード番号）を RenderDepthOnlyScene へ渡す（そのカスケードで VG が描く物のプロキシを外す）
                auto inner = csmIn.drawDepth;
                csmIn.drawDepth = [this, inner, slice = 0u](const ShadowMapPass::Slice& sl) mutable { Sub<VgState>().shadowSlice = slice++; inner(sl); };
            }
            // W2-C5: 静的層が全カスケード有効なら、動的 CSM は静的な物を描かない（C6 が読む側を結んだときだけ true。C5 は常に false）
            CsmStaticCache* const csmCacheW = (m_backendExt && m_backendExt->csmCache) ? m_backendExt->csmCache.get() : nullptr;
            // W2-C6: High（mode 2）は、静的層を読む側（V2 のフォワード系）が全部そろっているときだけ動的 CSM から静的な物を外す。
            //   水とフォグ（froxel）は今は動的 CSM しか読まない（C7 が静的層を読むまで）ので、どちらかがあるフレームは外さない（影が消えない側へ倒す）。
            if (csmCacheW)
            {
                const ShadowPcssSettings& pcsC6 = m_scene->GetShadowPcssSettings();
                csmCacheW->SetDynamicSkipsStatic(epiccsm::StaticLayerReceives(epicSt != nullptr && pcsC6.epicDynamicCsm && AppAccess::EpicCsmSceneV2(), pcsC6.staticCacheMode, csmCacheW->Mode(), csmCacheW->Created())
                                                 && !m_water && !m_scene->GetVolumetricFogSettings().enabled);
            }
            if (csmCacheW && csmCacheW->DynamicSkipsStatic()) csmCacheW->Override().filter = CsmStaticCache::PassOverride::Filter::ExcludeStatic;
            ShadowMapPass(std::move(csmIn)).Execute(passCtx);
            if (csmCacheW) csmCacheW->Override() = CsmStaticCache::PassOverride{};
            Sub<VgState>().shadowSkipProxies = false;
            Sub<VgState>().shadowActiveThisFrame = false;
            if (vgShadow)
            {
                m_commandList->TransitionResource(m_shadowMap.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_DEPTH_WRITE);
                gpuBegin(GpuTimer::VgShadow);
                Sub<VgState>().shadowActiveThisFrame = RunVirtualGeometryShadowCsm(nativeCmdList, frameIndex);
                gpuEnd(GpuTimer::VgShadow);
                m_commandList->TransitionResource(m_shadowMap.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                // VG は専用のルートシグネチャ / ビューポートを張ったまま返る。以降のパスは自分で張り直す（DepthPrepassPass ほか）が、念のため戻す
                m_commandList->SetDescriptorHeap(m_srvHeap->GetHeap());
                m_commandList->SetRootSignature(*m_rootSignature);
            }
        }

        gpuEnd(GpuTimer::Shadows);
        m_passBucket = &m_passOther;
        runStage(Stage::AfterShadows);
    }   // kViewShadows

    // ===== メインパス（オフスクリーン RT へ描画）=====

    // ===== 深度プリパス → SSAO / コンタクトシャドウ（透視のみ。2D 正射ビューや無効時は素通し）=====
    // どちらもカメラ視点の深度を m_depthBuffer へ先に完成させてから、その深度を読んで作る。
    // プリパスは 1 回だけ走らせて 2 つのパスで共有する。
    const SSAOSettings& ssaoCfg = m_scene->GetSSAOSettings();
    const ContactShadowSettings& csCfg = m_scene->GetContactShadowSettings();
    // SSAO は透視前提（深度線形化が透視射影に依存）。正射カメラ（俯瞰ゲーム/2Dビュー）では
    // AO 計算が壊れて全面 AO≈0 になり、ambient を黒く潰す（ゲームだけ真っ暗の原因）。→ 正射は無効化。
    // コンタクトシャドウもビュー空間でレイを飛ばす＝同じ理由で透視限定。
    // ★view2D はエディタの主ビューの状態（2D ビューのトグル）なので主ビューにだけ効かせる。
    const bool screenSpaceOn = view.Has(kViewScreenSpace);
    const bool viewSupportsScreenSpace = screenSpaceOn
                                       && !(primary && m_editorCtx && m_editorCtx->view2D)
                                       && !viewOrtho;
    // DXR（計画09）。深度からワールドを復元してレイを飛ばすので、こちらも深度プリパスが要る。
    // ★m_rtShadowActiveThisFrame / rtAoActive は BuildDrawList 直後の TLAS 構築ブロックで
    //   既に確定している（CSM の排他描画の判定に先に必要だったため）。ここで作り直さないこと。
    // ★RT の画面パスの出力は主ビューの解像度で 1 枚ずつしか無いので、画面空間の機能が
    //   無いビュー（カメラプレビュー等）では走らせない（＝RT 影 / RT-AO の枠は白のまま）。
    const bool useRtShadow = screenSpaceOn && m_rtShadowActiveThisFrame && m_rtScene && m_rtScene->IsReady();
    const bool useRtAo     = screenSpaceOn && rtAoActive && m_rtScene && m_rtScene->IsReady();
    const bool useRtDebug  = screenSpaceOn && view.Has(kViewDebugDraw)
                           && m_rtScene && m_rtScene->IsReady() && m_rtScreenPass
                           && (m_renderDebugMode == static_cast<u32>(RenderDebugMode::RtHit)
                            || m_renderDebugMode == static_cast<u32>(RenderDebugMode::RtDiff)
                                || m_renderDebugMode == static_cast<u32>(RenderDebugMode::RtAlbedo));

    // ★RT-AO が走るフレームは SSAO を走らせない（どちらも同じ t8 枠へ書くので後勝ちになるだけ）。
    //   ただし aoCombineWithSsao のときは min 合成の相手として SSAO の結果が要るので走らせる。
    const bool useSSAO = ssaoCfg.enabled && m_ssaoPass && m_ssaoPass->IsReady()
                       && viewSupportsScreenSpace
                       && (!useRtAo || m_scene->GetRtSettings().aoCombineWithSsao);
    // ★RT 影が走るフレームはコンタクトシャドウを走らせない。どちらも同じ t11 枠へ書くので
    //   先に書いた方が捨てられるだけ（RT 影は接地の遮蔽も正しく拾うので上位互換）。
    const bool useContactShadow = (csCfg.enabled || csCfg.localLights) && m_contactShadowPass
                                && m_contactShadowPass->IsReady()
                                && viewSupportsScreenSpace && (!useRtShadow || csCfg.mode == 1);   // W2-RQ-C17: mode=1（LS-03）は RT 影と併用できる
    // 雲の影（atmosphere.clouds.enabled && shadows）。深度から世界位置を出して影マスク(t11)に掛けるので深度プリパスが要る。
    // RT 影 / コンタクトシャドウが無いフレームでも、このパスが作る R8 を t11 にする（フォワードのシェーダは無改造）。
    const bool useCloudShadow = primary && viewSupportsScreenSpace && AtmosphereCloudShadowWanted(view);
    // SSR / SSGI（計画04）。G-Buffer と前フレームカラーが要るので、有効なら速度プリパスを走らせる。
    const SsrSettings&  ssrCfg  = m_scene->GetSsrSettings();
    const SsgiSettings& ssgiCfg = m_scene->GetSsgiSettings();
    // m_iblBaker は SSGI のミス時フォールバック（TextureCube t5）のバインドに必須。
    // 未ベイクでも SRV ブロックは有効なので、居るかどうかだけ見る。
    const bool ssGiReady = m_screenSpaceGi && m_screenSpaceGi->IsReady()
                         && viewSupportsScreenSpace && m_iblBaker != nullptr;
    const bool useSsr    = ssrCfg.enabled  && ssGiReady;
    const bool useSsgi   = ssgiCfg.enabled && ssGiReady;
    // RT 反射（R2）。SSR の後段（DDGI 更新のあと）で、t16 と同じ形式の SSR + RT 合成を作る。主ビューだけ。
    // G-Buffer・速度が要るので速度プリパスを要求する。TLAS が建っていない / DXR 非対応 / 正射 / 2D ビューでは走らない。
    const bool useRtRefl = primary && viewSupportsScreenSpace && ddgiTlasOk
                         && m_scene->GetRtSettings().reflectionsEnabled
                         && m_rtReflection && m_rtReflection->IsReady() && m_ddgi
                         && m_rtScene && m_rtScene->IsReady() && m_gbufferRT && m_taaPass;

    // ★TAA 有効時は SSAO/コンタクトシャドウが無効でも必ずプリパスを走らせる（速度バッファのため）。
    //   新しく深度を要求するパスを足したら、この行に OR で足すこと（00-COORDINATION §2 H2）。
    // ★m_forceDepthPrepass（settings.json "render_depth_prepass" / MCP set_depth_prepass）は
    //   「深度プリパス単独の損得」を測るための A/B スイッチ（計画10 A2）。
    //   viewSupportsScreenSpace を必ず掛けること（正射 / 2D ビューでプリパスを走らせても
    //   意味が無く、LESS_EQUAL の PSO 選択だけが変わって z-fight の温床になる）。
    // Hi-Z オクルージョンカリング。プリパスの深度からピラミッドを作るのでプリパスが前提。
    const bool useHiZ = m_occlusionCulling && m_hiZPass && m_hiZPass->IsReady()
                      && viewSupportsScreenSpace;
    // ★Hi-Z を除いてもプリパスが要るか（診断用。ここが false のときに Hi-Z を ON にすると
    //   オクルージョンのためだけにプリパスが走って描画コールが増える＝損になる）。
    // 機能の速度プリパス要求（BeforeShadows / AfterShadows で RequestVelocityPrepass された）。TAA が無い / 2D ビューでは無視。
    const bool stageVelocityReq = wiring.velocityReq && m_taaPass && viewSupportsScreenSpace;
    const bool prepassWithoutHiZ = useSSAO || useContactShadow || taaActive || useSsr || useSsgi || useRtRefl
                                 || useRtShadow || useRtAo || useRtDebug || useCloudShadow
                                 || (m_forceDepthPrepass && viewSupportsScreenSpace) || stageVelocityReq;
    // 仮想ジオメトリ P2（GPU カリング・統計のみ）。既定 OFF。HZB の入力に深度が要るのでプリパスを走らせる。
    const bool useVgCull = viewSupportsScreenSpace && VirtualGeometryCullWanted(primary);
    // P3: メッシュシェーダで VG 本体を可視性バッファ + 深度へ描く（対応 GPU + raster=true）。true の間だけプロキシ（DrawItem::vg）を主ビューから外す。
    const bool useVgRaster = useVgCull && VirtualGeometryRasterWanted(primary);
    const bool useDepthPrepass = prepassWithoutHiZ || useHiZ || useVgCull;
    Sub<VgState>().skipProxies = useVgRaster;
    if (primary)
    {
        m_diagPrepassWithoutHiZ = prepassWithoutHiZ;
        m_diagOcclusionActive   = useHiZ;
    }
    // 速度＋G-Buffer モードで走らせるか（PSO 3 本が揃っていることが条件）。
    // ★SSR/SSGI は G-Buffer が必要なので TAA が OFF でもこのモードで走らせる。
    //   速度バッファは書かれるが TAA が読まないだけ（fp16×2ch のフィル 1 枚ぶん ≒ 0.05ms）。
    //   PSO を 3 モードに分けるより安い（00-COORDINATION §5.5）。
    // ★RT-AO も G-Buffer の法線を使う（レイ方向とデノイザの bilateral 重み）。
    //   ここに足さないと G-Buffer が書かれず、AO は ddx/ddy 法線へ落ち、
    //   空間デノイザは丸ごとスキップされる。
    // ★RT 影デノイザ（shadowDenoise）も速度（時間蓄積の再投影）と G-Buffer（空間フィルタの法線）を使う。
    const bool useRtShadowDenoise = useRtShadow && m_scene->GetRtSettings().shadowDenoise && m_taaPass;
    VelocityPrepassReasons velNow;   // 判定は renderer/VelocityPolicy.h（PrepareFrame の前ワールド追跡と同じ関数）
    velNow.taa = taaActive; velNow.stage = stageVelocityReq; velNow.ssr = useSsr; velNow.ssgi = useSsgi;
    velNow.rtAo = useRtAo; velNow.rtReflections = useRtRefl; velNow.rtShadowDenoise = useRtShadowDenoise;
    const bool velocityPrepass = WantsVelocityPrepass(velNow)
                               && m_velocityPSO && m_velocityPSOSkinned;
    // TAA 解決まで走らせるか。速度が書かれていないフレームでは絶対に解決しない
    // （履歴を速度なしで再投影すると全面がゴーストする）。
    // ★taaActive を必ず併記すること。SSR だけ ON のときに TAA が勝手に効いてしまう。
    // DLSS は主ビューだけ（PrepareFrame が m_dlssThisFrame を決める）。DLSS で解決するフレームは TAA の解決を走らせない。
    const bool dlssResolveActive = primary && m_dlssThisFrame && taaActive && velocityPrepass && m_upscaler != nullptr;
    const bool taaResolveActive = taaActive && velocityPrepass && m_taaPass->IsResolveReady() && !dlssResolveActive;
    // 走らないフレームでは履歴を捨てる。TAA を OFF→ON したり 2D ビューを往復したときに
    // 何十フレームも前の絵が半透明で残るのを防ぐ。★履歴は主ビューのものなので主ビューだけが触る。
    if (primary && !taaResolveActive && m_taaPass) m_taaPass->InvalidateHistory();
    u32 aoSrv = m_ssaoWhiteSrvIndex;  // 既定 = 白（AO=1.0 素通し）
    u32 csSrv = m_ssaoWhiteSrvIndex;  // 既定 = 白（遮蔽なし素通し。SSAO と同じ 1x1 白を共用）
    u32 ssrSrv  = DescriptorHeap::kInvalidIndex;   // 無効 = 黒ダミー（RenderSceneMeshes が差し替える）
    u32 ssgiSrv = DescriptorHeap::kInvalidIndex;
    u32 rtDebugSrv = DescriptorHeap::kInvalidIndex;   // render_debug の rt / rtDiff 用

    // ★RAII で囲まない: この関数の残り全部が生存範囲になり、後続の lights 等と
    //   二重計上になる（実際に踏んだ。lights+prepass の合計が workMs を超えた）。
    //   計りたいのは GpuTimer::PrepassSSAO の Begin..End と同じ区間なので明示的に取る。
    const auto _prepassT0 = std::chrono::high_resolution_clock::now();
    gpuBegin(GpuTimer::PrepassSSAO);
    if (primary && !useHiZ) m_foliageHzbValid = false;   // 植生: HZB を作らないフレームでは履歴を捨てる
    if (useDepthPrepass)
    {
        // --- 深度プリパス（カメラ視点で深度へ書く）---
        // ★ラスタライズは camVPJ（ジッタあり）。ここをジッタなしにするとフォワードと
        //   深度がビット一致せず LESS_EQUAL で面が欠落する。
        // 半透明（sortKey==3）はカメラのプリパスから除外する（00-COORDINATION §6 B3）。
        // 影パスは従来どおり半透明も描く＝影の見た目は不変。
        PrepassParams pp{};
        pp.skipTransparent = true;
        pp.jitterNdc       = jitterNdc;
        if (velocityPrepass)
        {
            // 前フレームは「ジッタなし」viewProj。履歴が無い初回は現フレームを使う＝速度0。
            pp.mode = PrepassMode::DepthVelocityGBuffer;
            XMStoreFloat4x4(&pp.prevViewProj,
                m_prevViewProjNJValid ? XMLoadFloat4x4(&m_prevViewProjNoJitter) : camVP);
        }
        {
            DepthPrepassPass::Inputs dp{};
            dp.rootSig         = m_rootSignature.get();
            dp.depthDsv        = depthDsv;
            dp.width           = rW;
            dp.height          = rH;
            dp.velocityGBuffer = velocityPrepass;
            dp.gbuffer         = m_gbufferRT.get();
            dp.taa             = m_taaPass.get();
            dp.drawDepth = [&]()
            {
                // ★MASK は速度パスでも抜くこと。抜かないと板の深度が書かれ、葉の隙間の背後が
                //   forward の LESS_EQUAL で弾かれて真っ黒になる（TAA を入れた時だけ出る不具合）。
                // skinningBuffer は毎フレーム1回どこかで Update されていれば良い（ここでは false）。
                if (velocityPrepass)
                {
                    const DepthMaskPsos velocityMaskPsos{ m_velocityMaskPSO.get(),
                                                          m_velocityMaskPSOInst.get(),
                                                          m_velocityMaskPSOSkinned.get() };
                    RenderDepthOnlyScene(camVPJ, *m_velocityPSO, *m_velocityPSOSkinned,
                                         /*updateSkinning*/ false, frameIndex, /*lodBias*/ 0,
                                         m_velocityPSOInst.get(), &pp,
                                         /*skipRtCovered*/ false, /*cascadeTexelWorld*/ 0.0f,
                                         &velocityMaskPsos);
                }
                else
                {
                    const DepthMaskPsos prepassMaskPsos{ m_depthPrepassMaskPSO.get(),
                                                         m_depthPrepassMaskPSOInst.get(),
                                                         m_depthPrepassMaskPSOSkinned.get() };
                    RenderDepthOnlyScene(camVPJ, *m_depthPrepassPSO, *m_depthPrepassSkinnedPSO,
                                         /*updateSkinning*/ false, frameIndex, /*lodBias*/ 0,
                                         m_depthPrepassPSOInst.get(), &pp,
                                         /*skipRtCovered*/ false, /*cascadeTexelWorld*/ 0.0f,
                                         &prepassMaskPsos);
                }
                // 植生: 深度（速度モードなら速度 + G-Buffer も）。本体と同じ位置・同じディザで描く（穴が開かないように）。
                if (foliageOn) FoliageDrawDepth(nativeCmdList, camVPJ, velocityPrepass, pp.prevViewProj, jitterNdc);
            };
            DepthPrepassPass(std::move(dp)).Execute(passCtx);
        }

        const D3D12_GPU_DESCRIPTOR_HANDLE depthSrvGpuPre = m_srvHeap->GetGpuHandle(depthSrvIndex);

        // --- Hi-Z 深度ピラミッド構築（オクルージョンカリングの入力）---
        // ★ここで作るピラミッドは「今フレーム・今のカメラ」の完全な不透明深度から来る。
        //   深度プリパスは前方パスとビット厳密に一致する（同じ m_drawItems / 同じジッタ付き
        //   camVPJ / 同じ LOD）ので、前フレーム深度の再投影も 2 フェーズ方式も要らない。
        if (useHiZ && primary)
        {
            // 植生の GPU カリングが次フレームの HZB（今フレームの深度から作る）を使えるよう、作った時のジッタ付き VP を覚える
            m_foliageHzbValid = true;
            XMStoreFloat4x4(&m_foliageHzbVP, camVPJ);
        }
        if (useHiZ)
        {
            HiZOcclusionPass::Inputs hz{};
            hz.hiz      = m_hiZPass.get();
            hz.depthSrv = depthSrvGpuPre;
            if (m_occlusionCull && m_occlusionCull->IsReady())
            {
                hz.occlusion = m_occlusionCull.get();
                hz.device    = m_graphicsDevice.get();
                hz.bounds    = &m_occlusionBounds;
                // ★プリパスと同じジッタ付き VP を渡すこと。素の VP を使うと半テクセルずれて、
                //   細い物（手すり・柵・ワイヤ）が明滅する。
                XMStoreFloat4x4(&hz.params.viewProj, camVPJ);
                hz.params.vpX = 0.0f;  hz.params.vpY = 0.0f;
                hz.params.vpW = static_cast<f32>(rW);
                hz.params.vpH = static_cast<f32>(rH);
                hz.params.hzbW = static_cast<f32>(m_hiZPass->GetWidth());
                hz.params.hzbH = static_cast<f32>(m_hiZPass->GetHeight());
                hz.params.mipCount = m_hiZPass->GetMipCount();
            }
            HiZOcclusionPass(hz).Execute(passCtx);
        }

        // --- 仮想ジオメトリ P2: GPU カリング（統計のみ・描かない。既定 OFF）---
        // 専用ルートシグネチャ・専用ヒープの compute。終わったらアプリのヒープを張り直す（中で）。
        if (useVgCull)
        {
            depthState.Require(*m_commandList, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            gpuBegin(GpuTimer::VgCull);   // ★P3 以降は「VG 全体」（カリング + ラスタ + HZB 再構築）。内訳は vg_stats.cullGpuMs / raster.gpuMs
            VgRasterIn vgRaster;
            if (useVgRaster)
            {
                vgRaster.active = true;
                vgRaster.depth  = depthRes;
                vgRaster.dsv    = depthDsv;
                vgRaster.toRaster = [&](ID3D12GraphicsCommandList*) { depthState.Require(*m_commandList, D3D12_RESOURCE_STATE_DEPTH_WRITE); };
                vgRaster.toSample = [&](ID3D12GraphicsCommandList*) { depthState.Require(*m_commandList, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE); };
            }
            RunVirtualGeometryCull(nativeCmdList, view, frameIndex, depthSrvGpuPre, /*depthReady*/ true, useVgRaster ? &vgRaster : nullptr);
            gpuEnd(GpuTimer::VgCull);
            // 仮想ジオメトリ P4（H2）: VG 画素の速度 + G-Buffer（プリパスが速度 + G-Buffer モードのフレームだけ）。
            //   SSAO / コンタクト / RT / SSR / SSGI / TAA が VG 画素を正しく扱うため、この後ろの全パスより前に書く。
            if (useVgRaster && velocityPrepass) RunVirtualGeometryGBuffer(frameIndex);
        }

        // --- SSAO 生成（depth SRV を読み AO→Blur）---
        if (useSSAO)
        {
            SsaoGeneratePass::Inputs si{};
            si.ssao     = m_ssaoPass.get();
            si.settings = &ssaoCfg;
            si.depthSrv = depthSrvGpuPre;
            si.proj     = view.proj;
            si.zNear    = viewNear;
            si.zFar     = viewFar;
            si.width    = rW;
            si.height   = rH;
            si.frameSeq = (taaActive && !Sub<PlayState>().deterministicCapture) ? static_cast<u32>(m_perfTotalFrames & 0xFFFFull) : 0u;
            SsaoGeneratePass ssaoPass(si);
            ssaoPass.Execute(passCtx);
            aoSrv = ssaoPass.ResultSrv();
            // 生成失敗（未準備）時は白ダミー(AO=1.0)へフォールバック。誤テクスチャの読み出しを防ぐ。
            if (aoSrv == DescriptorHeap::kInvalidIndex)
                aoSrv = m_ssaoWhiteSrvIndex;
        }

        // --- コンタクトシャドウ生成（同じ深度を太陽方向へレイマーチ）---
        if (useContactShadow)
        {
            ContactShadowGeneratePass::Inputs ci{};
            ci.pass     = m_contactShadowPass.get();
            ci.settings = &csCfg;
            ci.depthSrv = depthSrvGpuPre;
            ci.view     = view.view;
            ci.proj     = view.proj;
            ci.lightDir = lightDirF3;
            ci.width    = rW;
            ci.height   = rH;
            // ローカル光（影付きスポット / ポイントの先頭 3 灯）。G/B/A に出る。主ビューだけが灯の割当を持つ。
            ContactLocalLight localLights[3];
            BuildContactLocalLights(csCfg.localLights && primary);
            for (u32 li = 0; li < m_contactLocalCount; ++li)
            {
                localLights[li].posWorld = {m_contactLocalPosRange[li].x, m_contactLocalPosRange[li].y, m_contactLocalPosRange[li].z};
                localLights[li].range    = m_contactLocalPosRange[li].w;
            }
            ci.sunEnabled = csCfg.enabled;
            ci.locals     = localLights;
            ci.localCount = m_contactLocalCount;
            ContactShadowGeneratePass csPass(ci);
            csPass.Execute(passCtx);
            csSrv = csPass.ResultSrv();
            if (csSrv == DescriptorHeap::kInvalidIndex)
                csSrv = m_ssaoWhiteSrvIndex;
            else
                m_contactLocalSrv = csSrv;
        }

        // --- DXR: RT サン影 / RT-AO / RT デバッグ（同じ深度 + TLAS）---
        // ★出力先は既存の枠。RT 影 → コンタクトシャドウ枠(t11)、RT-AO → SSAO 枠(t8)。
        //   ルートシグネチャも b1 も 1 ビットも増えない。フォワード PS は無改造のまま。
        if (useRtShadow || useRtAo || useRtDebug)
        {
            RtScreenPass::GenerateDesc rd;
            rd.depthSrv  = depthSrvGpuPre;
            // SSAO が実際に生成されていれば min 合成の相手にする。
            // 白 1x1 ダミーのままだと範囲外 Load が 0 を返して画面が真っ黒になるので、
            // ssaoValid を必ず添えること。
            rd.ssaoSrv   = m_srvHeap->GetGpuHandle(aoSrv);
            rd.ssaoValid = (aoSrv != m_ssaoWhiteSrvIndex);
            rd.tlas      = m_rtScene->GetTlasAddress();
            rd.view      = camView;
            rd.proj      = camProj;   // ★ジッタなし
            rd.cameraPos = viewPos;
            rd.lightDir  = lightDirF3;
            rd.zNear     = viewNear;
            rd.zFar      = viewFar;
            rd.vpLeft = 0; rd.vpTop = 0; rd.vpW = rW; rd.vpH = rH;
            rd.frameIndex  = frameIndex;
            // 時間ディザは TAA が有効なときだけ回す（無効時に回すとチラつくだけ。PCSS と同じ方針）。
            //   決定論キャプチャ中は 0 に固定（DF-W1-R1B-03: 影デノイザの時間ディザが 2 回の撮影でずれていた）。
            rd.frameJitter = (taaActive && !Sub<PlayState>().deterministicCapture)
                ? std::fmod(static_cast<f32>(m_perfTotalFrames & 0xFFFFull) * 0.61803398875f, 1.0f)
                : 0.0f;
            rd.debugRange  = m_renderDebugDepthRange;
            // G-Buffer（xy=oct 法線）。velocityPrepass が走ったフレームだけ中身が正しい。
            rd.gbufferSrv   = m_gbufferRT ? m_srvHeap->GetGpuHandle(m_gbufferRT->GetSrvIndex())
                                          : rd.depthSrv;
            rd.gbufferValid = velocityPrepass && m_gbufferRT != nullptr;
            // ★TAA の有無に関係なく必ず回す連番。frameJitter（TAA 有効時のみ非0）とは別物で、
            //   これが止まっているとレイ方向が毎フレーム同じになり、デノイザが収束しない。
            //   決定論キャプチャ中は 0 に固定してビット再現させる。
            rd.denoiseFrame = Sub<PlayState>().deterministicCapture
                            ? 0u : static_cast<u32>(m_perfTotalFrames & 0xFFFFull);
            // GeometryInfo テーブル（Build() が毎フレーム詰め直す）。0 なら
            // ヒット点のバインドレス情報は使えない＝アルベド可視化は黒になる。
            rd.geometryInfo = m_rtScene->GetGeometryInfoAddress();
            // 影デノイザ: 速度バッファ（TAA と同じ）と通し番号。G-Buffer が書かれたフレームだけ有効。
            if (velocityPrepass && m_taaPass)
                rd.velocitySrv = m_srvHeap->GetGpuHandle(m_taaPass->GetVelocitySrvIndex());
            rd.frameSerial = m_perfTotalFrames;

            // W2-C9: 太陽に SunDisk（linkPenumbra）が付いていれば、RT 影の太陽の大きさ（gSunTan）も同じ θs（角直径）から作る。
            //   RtSettings::shadowSunAngle は書き換えず、このパスへ渡す写しだけ差し替える（付いていない太陽は従来のまま）。V2 のシーンだけ。
            RtSettings rtLinked;
            const RtSettings* rtUse = &m_scene->GetRtSettings();
            if (m_scene->GetShadingSettings().shadingRevision == 2)
                if (const SunDisk* sd = FindSunDisk(m_scene->GetRegistry()); sd && sd->linkPenumbra)
                {
                    rtLinked = *rtUse;
                    rtLinked.shadowSunAngle = sd->HalfAngleRad() * 2.0f * 57.29577951308232f;
                    rtUse = &rtLinked;
                }
            RtScreenGeneratePass::Inputs ri{};
            ri.rt          = m_rtScreenPass.get();
            ri.desc        = &rd;
            ri.settings    = rtUse;
            ri.shadow      = useRtShadow;
            ri.ao          = useRtAo;
            ri.debug       = useRtDebug;
            ri.debugAlbedo = (m_renderDebugMode == static_cast<u32>(RenderDebugMode::RtAlbedo));
            RtScreenGeneratePass rtPass(ri);
            rtPass.Execute(passCtx);
            if (rtPass.ShadowSrv() != DescriptorHeap::kInvalidIndex) csSrv = rtPass.ShadowSrv();
            if (rtPass.AoSrv()     != DescriptorHeap::kInvalidIndex) aoSrv = rtPass.AoSrv();
            if (useRtDebug) rtDebugSrv = rtPass.DebugSrv();
        }
        if (useContactShadow && csCfg.mode == 1)   // W2-RQ-C17: 波面方式の画面空間影（C4。本体は CF。RT の画面パスの直後）
            AppAccess::ScreenSpaceShadowRun(*this, nativeCmdList, frameIndex);

        // --- 雲の影: 影マスク(t11)に、雲層を太陽方向に通した透過率を掛ける ---
        //   RT 影 / コンタクトシャドウの結果(あれば)を読んで掛けた R8 を新しい t11 にする。どちらも無いフレームは白に掛ける。
        //   t11 の読み出しは contactShadowEnabled(csSrv != 白ダミー)で決まるので、ここで csSrv が差し替わればシェーダは自動で読む。
        if (useCloudShadow)
            csSrv = AtmosphereCloudShadow(view, passCtx, depthSrvIndex, csSrv);

        // --- SSR / SSGI 生成（深度 + G-Buffer + 速度 + 前フレームカラーをレイマーチ）---
        // ★前フレームカラーが無いフレーム（初回 / シーン切替直後 / リサイズ直後）は
        //   ScreenSpaceGiPass::Generate が何もせず kInvalidIndex を返す＝黒ダミーへフォールバック。
        {
            const bool runGi = (useSsr || useSsgi) && velocityPrepass && m_screenSpaceGi->HasHistory();
            ScreenSpaceGiPass::GenerateDesc gd;
            if (runGi)
            {
                gd.ssr        = useSsr  ? &ssrCfg  : nullptr;
                gd.ssgi       = useSsgi ? &ssgiCfg : nullptr;
                gd.view       = camView;
                gd.proj       = camProj;   // ジッタなし（深度線形化は無誤差）
                gd.zNear      = viewNear;
                gd.zFar       = viewFar;
                gd.vpLeft = 0; gd.vpTop = 0; gd.vpW = rW; gd.vpH = rH;
                gd.frameIndex = frameIndex;
                gd.hasIbl     = (m_iblReady && m_iblBaker != nullptr);
                gd.depthSrv     = depthSrvGpuPre;
                gd.gbufferSrv   = m_srvHeap->GetGpuHandle(m_gbufferRT->GetSrvIndex());
                gd.velocitySrv  = m_srvHeap->GetGpuHandle(m_taaPass->GetVelocitySrvIndex());
                // irradiance キューブ(t5)。IBLBaker が居れば SRV ブロックは常に有効なので
                // 未ベイクでも型の合った TextureCube を張れる（中身は hasIbl=0 で読まれない）。
                // ★ここに Texture2D の黒ダミーを張ってはいけない（TextureCube 宣言と型不一致）。
                gd.irradianceSrv = m_srvHeap->GetGpuHandle(m_iblBaker->GetIrradianceSrv());
                // 輝度クランプは従来単位の値 → 物理ライティング単位ではシーンの単位（nit）へ広げる
                gd.clampScale = (m_lightingUnitsApplied == 1) ? 1.0f / atmosphere::kClassicUnitScale : 1.0f;
                // GI モード New: ミスしたレイは IBL ではなくその画素の DDGI irradiance。条件はフォワード
                // （FillSceneFrameConstants の giNewActive）と同じ。ディスクリプタはクラスタテーブルの DDGI 3 本
                // （t22/t23/t30。DDGI が使えないフレームは黒ダミー）をそのまま指す。
                if (Sub<LightingState>().clusteredLighting && Sub<LightingState>().clusteredLighting->IsReady() && m_ddgi)
                {
                    const DdgiSettings& dgc = m_scene->GetDdgiSettings();
                    const u32 block = Sub<LightingState>().clusteredLighting->GetSrvTableIndex(frameIndex);
                    if (block != DescriptorHeap::kInvalidIndex)
                    {
                        gd.ddgiSrv = m_srvHeap->GetGpuHandle(block + ClusteredLightCulling::kDdgiSrvOffset);
                        gd.ddgiNew = dgc.enabled && dgc.intensity > 0.0f
                                  && m_scene->GetGiSettings().mode == GiMode::New
                                  && m_ddgi->SupportsGiNew()
                                  && m_ddgi->GetIrradianceSrvIndex() != DescriptorHeap::kInvalidIndex
                                  && m_ddgi->MatchesGrid(dgc);
                        // GI モード New: 窓はカメラに追従する（PlanFrame の結果）。カスケード 1・scroll 0 なら固定ボリュームと同じ。
                        const DdgiVolume::SampleParams sp = m_ddgi->GetSampleParams(dgc);
                        gd.ddgiOrigin  = {sp.origin0.x, sp.origin0.y, sp.origin0.z};
                        gd.ddgiSpacing = {sp.spacing0.x, sp.spacing0.y, sp.spacing0.z};
                        gd.ddgiCounts  = {sp.counts.x, sp.counts.y, sp.counts.z};
                        gd.ddgiC1Origin = {sp.c1.x, sp.c1.y, sp.c1.z};
                        gd.ddgiC1Spacing = sp.c1.w;
                        gd.ddgiScroll0 = {sp.scroll0.x, sp.scroll0.y, sp.scroll0.z};
                        gd.ddgiScroll1 = {sp.scroll1.x, sp.scroll1.y, sp.scroll1.z};
                        gd.ddgiC2Origin = {sp.c2.x, sp.c2.y, sp.c2.z}; gd.ddgiC2Spacing = sp.c2.w;
                        gd.ddgiC3Origin = {sp.c3.x, sp.c3.y, sp.c3.z}; gd.ddgiC3Spacing = sp.c3.w;
                        gd.ddgiScroll2 = {sp.scroll2.x, sp.scroll2.y, sp.scroll2.z};
                        gd.ddgiScroll3 = {sp.scroll3.x, sp.scroll3.y, sp.scroll3.z};
                        gd.ddgiCascades = sp.counts.w;
                        gd.ddgiViewBias   = DdgiVolume::kViewBiasRatio   * sp.spacing0.x;
                        gd.ddgiNormalBias = DdgiVolume::kNormalBiasRatio * sp.spacing0.x;
                        gd.ddgiInvUnitScale = (m_lightingUnitsApplied == 1) ? 1.0f / atmosphere::kClassicUnitScale : 1.0f;
                    }
                }
            }
            ScreenSpaceGiGeneratePass::Inputs gi{};
            gi.gi   = m_screenSpaceGi.get();
            gi.desc = &gd;
            gi.run  = runGi;
            ScreenSpaceGiGeneratePass giPass(gi);
            giPass.Execute(passCtx);
            ssrSrv  = giPass.SsrSrv();
            ssgiSrv = giPass.SsgiSrv();
        }

        // 深度プリパス群の出口: 追跡の外（Forward 以降の生のコード）は DEPTH_WRITE 前提。
        // ★Forward 用の RootSig / ヒープの張り直しは要らない（ForwardScenePass が入口で張る）。
        depthState.Require(*m_commandList, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    }
    gpuEnd(GpuTimer::PrepassSSAO);
    if (primary)
        m_cpuMs[CpuPrepass] += std::chrono::duration<f32, std::milli>(
            std::chrono::high_resolution_clock::now() - _prepassT0).count();
    // ---- W05-25: AfterDepthPrepass の ctx。深度はプリパスが走ったフレームだけ有効（無いフレームはこの後 Clear される）----
    wiring.depthValid    = useDepthPrepass;
    wiring.prepassActive = useDepthPrepass;
    if (useDepthPrepass && useHiZ && m_hiZPass) wiring.hiZSrv = m_hiZPass->GetSrvIndex();
    if (useDepthPrepass && velocityPrepass && m_taaPass)
    {
        const u32 vi = m_taaPass->GetVelocitySrvIndex();
        if (vi != DescriptorHeap::kInvalidIndex) wiring.velocitySrv = vi;
    }
    runStage(Stage::AfterDepthPrepass);
    // コンタクトシャドウの差し込み（機能が Provide したら、以後のフォワード系はその SRV を読む）
    if (wiring.contactShadow.Provided() != ContactShadowWriter::kNone)
        csSrv = wiring.contactShadow.Provided();

    sceneRT->Transition(*m_commandList, D3D12_RESOURCE_STATE_RENDER_TARGET);

    // ★背景は黒。skybox を描かないシーン(屋内)では、ここがそのまま「空の色」になる。
    //   以前はコーンフラワーブルーで、壁の穴やステージの外へ出た瞬間に青が見えていた。
    //   skybox を描くシーンでは全面塗り潰されるので、この値は見えない。
    constexpr float clearColor[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    m_commandList->ClearRenderTarget(sceneRT->GetRtv(), clearColor);
    // プリパス有効時は深度が完成済みなので forward では clear しない（再利用）。
    if (!useDepthPrepass)
        m_commandList->ClearDepthStencil(depthDsv);
    wiring.sceneValid = true;   // W05-25: ここから sceneColor / 深度が有効（BeforeForwardOpaque 以降）
    wiring.depthValid = true;
    // クリアした直後にこのビューの描画先（シーン RT + 深度）とビューポートを張っておく。
    // ★この先の段（IRenderPass）は使うものを入口で自分で張り直すので、状態の契約のためではない。
    //   これを抜くと、GPU 律速のシーンでクリアの後始末が次の計測区間（clusterCull）へ数えられ、
    //   perf_stats の内訳が狂う（実測 stress_5000: clusterCull 0.01 → 0.3ms。GPU 合計は同等）。
    //   PSO は張らない（旧コードはここでメインの PSO も張っていたが、計測にも絵にも効かない）。
    m_commandList->SetRenderTarget(sceneRT->GetRtv(), depthDsv);
    m_commandList->SetViewportAndScissor(rW, rH);

    // PerFrame CB（ライト本体はクラスタードライティングの StructuredBuffer(t13) 側）
    // レイアウトは shaders/forward/Lighting.hlsli の PerFrameConstants と完全一致させること
    // （型は Application::FrameConstants。このファイルの先頭で定義）。
    // ★副ビューは主ビューが作った b1 のシーン側（ライト / 影行列 / IBL / DDGI / 法線フィルタ /
    //   灯数）をそのまま流用し、視点に依る値（view / proj / cameraPos / PCSS / AO・影の読み分け /
    //   クラスタ）だけを差し替える。シーン側は下の if (primary) の中でしか書かない。
    static_assert(sizeof(FrameConstants) == 1600, "FrameConstants must be 1600 bytes");
    static_assert(kNumCascades == kFrameConstantsCascades && kMaxShadowSpot == kFrameConstantsSpotShadow,
                  "Application の定数と renderer/FrameConstants.h の配列長を揃えること");
    FrameConstants fc = primary ? FrameConstants{} : frame.mainConstants;
    // 反射プローブの撮影ビューは、プローブ自身を読まない（予約 16B のうち数を 0 にする。Multi-bounce の印は残す）
    if (view.noReflectionProbes) { fc._clusterReserved[34].x = 0.0f; }
    // シーン側（太陽 / CSM / DDGI / スポット影行列 / IBL / 法線フィルタ）はフレームで 1 回＝主ビューだけ。
    if (primary) FillSceneFrameConstants(fc, frame);

    // ---- ここから下は視点に依る値（副ビューも自分の視点で書き直す）----
    XMStoreFloat4x4(&fc.view, XMMatrixTranspose(camView));
    XMStoreFloat4x4(&fc.proj, XMMatrixTranspose(camProj));
    fc.cameraPos = viewPos;
    fc.spotShadowTexel = 1.0f / static_cast<f32>(kSpotShadowMapSize);
    fc.pointShadowNear = 0.1f;

    // ---- PCSS（ソフトシャドウ）----
    // .x = 0 なら HLSL 側は従来の 3x3 PCF 経路を通る＝絵はビット一致。
    // 時間ディザはフレーム連番 × 黄金比。★TAA が無効なときに回すとチラつくだけなので 0 にする
    //  （時間蓄積を持つパスはディザをフレーム連番×黄金比で回さないと収束しない、の裏返し）。
    {
        const ShadowPcssSettings& pcss = m_scene->GetShadowPcssSettings();
        const bool pcssOn = pcss.enabled && !viewOrtho
                         && m_scene->GetShadowsEnabled();
        f32 phase = 0.0f;
        // ★太陽の PCSS が OFF でも位相は回す: ローカルライトの柔らかい影（Lighting.hlsli の
        //   SamplePoint/SpotShadowSoft）が同じ .z で円盤を回して TAA に均させる（2026-11-06）。
        //   太陽側は .x = 0 なら .z を読まないので、ここを緩めても太陽の絵は変わらない。
        if (pcss.temporalDither && taaActive && !viewOrtho && !Sub<PlayState>().deterministicCapture)
            phase = std::fmod(static_cast<f32>(m_perfTotalFrames & 0xFFFFull) * 0.61803398875f, 1.0f);
        // W2-C9: 太陽に SunDisk（linkPenumbra）が付いていれば、半影の角度も同じ θs から作る（付いていない既存シーンの誇張した 0.05 は変えない）。
        f32 sunTan = pcss.lightTanAngle;
        if (const SunDisk* sd = FindSunDisk(m_scene->GetRegistry()); sd && sd->linkPenumbra)
            sunTan = std::tan(sd->HalfAngleRad());
        fc.pcssParams = {
            pcssOn ? (std::max)(sunTan, 1e-4f) : 0.0f,
            (std::max)(pcss.maxPenumbraTexels,   1.0f),
            phase,
            (std::max)(pcss.blockerSearchTexels, 1.0f)};
    }

    // AO: 実 AO テクスチャがバインドされている時だけシェーダで読む。SSAO 無効/正射/フォールバック時は
    // 白ダミー(1x1)で、Load は範囲外 0 を返して環境光を潰すため、シェーダ側で読まず ao=1 にする。
    fc.aoEnabled = (aoSrv != m_ssaoWhiteSrvIndex) ? 1.0f : 0.0f;

    // コンタクトシャドウも同じ規約（白ダミーが張られている時はシェーダ側で読まない）。
    fc.contactShadowEnabled = (csSrv != m_ssaoWhiteSrvIndex) ? 1.0f : 0.0f;
    // ローカル光のコンタクトシャドウ: t11 が ContactShadowPass の RGBA8 のままのときだけ G/B/A を読む
    // （雲の影など別パスが t11 を差し替えると 1 チャンネルしか無いので読ませない）。
    // .y = テクスチャのミップバイアス（アップスケーラが内部解像度 < 出力のときだけ負。Lighting.hlsli の UNO_TEX_MIP_BIAS）。
    //      主ビューだけ（副ビュー / プレビューはアップスケールしないので 0）。
    fc._clusterReserved[8] = {(m_contactLocalCount > 0 && csSrv == m_contactLocalSrv && fc.contactShadowEnabled > 0.5f) ? 1.0f : 0.0f,
                              primary ? m_texMipBias : 0.0f, 0.0f, 0.0f};

    // ===== ライト収集（point / spot を 1 本の配列へ統合してクラスタード用 SB へ送る）=====
    // 旧 8 灯固定配列は撤廃。上限は ClusteredLightCulling::kMaxSceneLights（1024）。
    // Sub<LightingState>().clusterLights はフレーム間で使い回すメンバ（毎フレーム malloc しない）。
    // ★ここは ECS を全走査して灯ごとに ComputeWorldMatrix を回す。灯が増えるほど効く。
    //   prepass と同じ理由で RAII を使わない（区間の外まで生きて二重計上になる）。
    const auto _lightsT0 = std::chrono::high_resolution_clock::now();
    // シーン側: ライト / デカールの収集（副ビューは主ビューの結果を読むだけ）
    if (primary) CollectLightsAndDecals(fc);
    // W05-25: 機能が AppendClusterLights で足した灯（ライト収集の後・灯数の確定の前に点光源として足す。上限を超えた分は捨てる）。
    if (primary && !wiring.lights.empty())
    {
        for (const ClusterLight& l : wiring.lights)
        {
            if (!lightbudget::IsLightEffective(l.color.x, l.color.y, l.color.z, l.intensity, l.range)) continue;
            if (Sub<LightingState>().clusterLights.size() >= ClusteredLightCulling::kMaxSceneLights) { ++m_lightsDroppedPoint; continue; }
            ClusteredLightCulling::LightGPU g{};
            g.position = l.position;
            g.range    = l.range;
            g.color    = {l.color.x * l.intensity, l.color.y * l.intensity, l.color.z * l.intensity};
            g.type     = 0.0f;
            g.direction = {0.0f, 0.0f, 1.0f};
            g.cosOuter = -1.0f;  g.cosInner = 1.0f;  g.sinOuter = 0.0f;
            g.shadowIndex = -1.0f;
            g.cookieIndex = -1.0f; g.iesIndex = -1.0f; g.cookieStrength = 0.0f; g.contactChannel = -1.0f;
            g.cookieTanOuter = 0.0f; g.axisRight = {1.0f, 0.0f, 0.0f};
            Sub<LightingState>().clusterLights.push_back(g);
            fc.numPointLights++;
        }
    }

    // 上限（合計 kMaxSceneLights）を超えて捨てたライトの警告（超過が出たとき 1 回だけ。毎フレームは出さない）。
    if (primary)
    {
        const u32 dropped = m_lightsDroppedPoint + m_lightsDroppedSpot;
        if (m_warnSceneLights.Update(dropped))
            Logger::Warn("ライトが上限を超えた: 効くライト {} 灯のうち {} 灯を捨てた（上限は点光源とスポットの合計 {} 灯。"
                         "捨てたのは点光源 {} 灯 / スポット {} 灯。配列の後ろから落ちるので、灯を減らすか range を広げてまとめること）",
                         static_cast<u32>(Sub<LightingState>().clusterLights.size()) + dropped, dropped, ClusteredLightCulling::kMaxSceneLights,
                         m_lightsDroppedPoint, m_lightsDroppedSpot);
    }

    // ===== クラスタードライティングのパラメータ =====
    // クラスタ AABB の構築が透視前提なので、正射カメラ（俯瞰ゲーム / 2D ビュー）と
    // 設定 OFF のときは「先頭 64 灯の総当たり」フォールバックへ倒す（旧 8 灯より緩い）。
    // ★クラスタのリスト（t14/t15）とデカールのビニングはフレームに 1 組しか無く、主ビューの視点で
    //   作る。副ビューは総当たりへ倒す（別視点でメインのクラスタを引くと完全に間違ったライトになる）。
    const u32 numClusterLights = static_cast<u32>(Sub<LightingState>().clusterLights.size());
    const bool clusterOn = primary && view.Has(kViewClustered)
                        && m_clusteredEnabled && Sub<LightingState>().clusteredLighting
                        && Sub<LightingState>().clusteredLighting->IsReady() && !viewOrtho;
    // ★クラスタードを使わないビューは、ライト配列の先頭 64 灯ではなく「このビューに効く最大 64 灯」をここで選ぶ
    //   （視錐台と交わるライトを、カメラからの球の表面までの距離の昇順 → 明るさの降順で。renderer/FallbackLightSelect.h）。
    //   添字は ClusteredLightCulling のフレームごとのリング（t50）へ書き、シェーダは g_fallbackLightIndex[base + k] を引く。
    //   base / count は PfSlot::FallbackLight（x=base y=count z=有効 1/0）。リングが足りないときは z=0 ＝従来の先頭 64 灯。
    {
        XMFLOAT4& fb = Pf(fc, PfSlot::FallbackLight);
        fb = {0.0f, 0.0f, 0.0f, 0.0f};
        if (!clusterOn && numClusterLights > 0 && Sub<LightingState>().clusteredLighting && Sub<LightingState>().clusteredLighting->IsReady())
        {
            static thread_local std::vector<fallbacklight::LightSphere> spheres;
            spheres.resize(numClusterLights);
            for (u32 i = 0; i < numClusterLights; ++i)
            {
                const auto& l = Sub<LightingState>().clusterLights[i];
                spheres[i] = {l.position.x, l.position.y, l.position.z, l.range,
                              (std::max)({l.color.x, l.color.y, l.color.z})};
            }
            const fallbacklight::Frustum fr = fallbacklight::ExtractFrustum(&view.viewProj._11);
            const float camPos[3] = {viewPos.x, viewPos.y, viewPos.z};
            u32 picked[cluster::kFallbackMaxLights];
            u32 candidates = 0;
            const u32 pn = fallbacklight::SelectFallbackLights(spheres.data(), numClusterLights, fr, camPos,
                                                               cluster::kFallbackMaxLights, picked, &candidates);
            // このビューに効く灯が 64 を超えて、選ばれなかった灯がある（ビュー名ごとに 1 回だけ警告）。
            if (candidates > pn && m_warnedFallbackViews.insert(view.name ? view.name : "view").second)
                Logger::Warn("ビュー「{}」（クラスタード無効）: 視錐台に入るライト {} 灯のうち {} 灯を評価できない（"
                             "カメラに近い順で最大 {} 灯まで）", view.name ? view.name : "view", candidates, candidates - pn,
                             cluster::kFallbackMaxLights);
            const u32 base = Sub<LightingState>().clusteredLighting->AllocFallbackIndices(frameIndex, m_perfTotalFrames, picked, pn);
            if (base != 0xFFFFFFFFu)
                fb = {static_cast<f32>(base), static_cast<f32>(pn), 1.0f, 0.0f};
        }
    }
    {
        const float zN    = (std::max)(viewNear, 0.001f);
        const float zFcam = (std::max)(viewFar, zN + 1.0f);
        const float zFcl  = (std::max)((std::min)(zFcam, cluster::kClusterFarLimit), zN + 1.0f);

        fc.clusterParams = {zN, zFcl,
                            cluster::SliceScale(zN, zFcl), cluster::SliceBias(zN, zFcl)};
        fc.clusterGrid   = {static_cast<f32>(cluster::kGridX),
                            static_cast<f32>(cluster::kGridY),
                            static_cast<f32>(cluster::kGridZ),
                            clusterOn ? 1.0f : 0.0f};
        // SV_Position.xy は RT 座標。#16 でシーンは RT 全面に描くようになったので原点は常に 0
        // （かつては m_sceneRT のサブ矩形に描いていたので vpLeft/vpTop を引いていた）。
        fc.clusterViewport = {0.0f, 0.0f,
                              static_cast<f32>(cluster::kGridX) / static_cast<f32>(rW),
                              static_cast<f32>(cluster::kGridY) / static_cast<f32>(rH)};
        // デバッグ表示はエディタのライティング窓から（ゲームモードは常に 0）
        if (primary) m_clusterDebugMode = m_editorCtx ? m_editorCtx->clusterDebugMode : 0u;
        // ★clusterExtra.w は計画02 が「予約」として空けておいた枠。
        //   計画06 のデカール数がここに入る（PerFrameConstants のレイアウトは 1 バイトも動かない）。
        //   0 ならフォワード PS のデカールブロックが [branch] で丸ごと飛ぶ。
        fc.clusterExtra    = {static_cast<f32>(numClusterLights),
                              static_cast<f32>(cluster::kMaxLightsPerCluster),
                              view.Has(kViewDebugDraw) ? static_cast<f32>(m_clusterDebugMode) : 0.0f,
                              clusterOn ? static_cast<f32>(Sub<LightingState>().decalGpu.size()) : 0.0f};
    }

    // b1 はビューごとに別バッファ（同じフレーム内で別視点を描くので主ビューの分を上書きできない）。
    ConstantBuffer* const frameCB = view.perFrameCB;
    frameCB->Update(&fc, sizeof(fc), frameIndex);
    stagePfCpu = &fc;
    stagePfVa  = frameCB->GetGpuAddress(frameIndex);

    // ===== ここから下の compute（クラスタ / DDGI / デカール / フォグ）はフレームで 1 回だけ ====
    // ＝主ビューの仕事。副ビューは主ビューが作ったライトリスト / プローブ / フォグを読むだけ。
    if (primary)   // フレームで 1 回: クラスタ / DDGI / デカール
    {

        // ===== クラスタライトカリング（compute 2 パス）=====
        // ライトを UPLOAD リングへ書いてから AABB 構築 → カリング。呼び出し後は
        // インデックス/カウントが PIXEL_SHADER_RESOURCE 状態になる。
        // ★compute が PSO を上書きしても、後段は入口で自分の状態を張るので張り直さない（RenderPass.h）。
        // 投影の _11/_22 はクラスタとデカールのカリングで共用する。
        XMFLOAT4X4 cullProjF;
        XMStoreFloat4x4(&cullProjF, camProj);
        u32 ddgiLightSrvIndex = DescriptorHeap::kInvalidIndex;   // DDGI が読む t13 の SRV index
        u32 ddgiLightCount    = 0;
        if (Sub<LightingState>().clusteredLighting && Sub<LightingState>().clusteredLighting->IsReady())
        {
            const u32 uploaded = Sub<LightingState>().clusteredLighting->UploadLights(
                Sub<LightingState>().clusterLights.data(), numClusterLights, frameIndex);
            ClusterCullPass::Inputs ci{};
            ci.culling     = Sub<LightingState>().clusteredLighting.get();
            ci.cull        = clusterOn;
            ci.view        = view.view;
            ci.proj11      = cullProjF._11;
            ci.proj22      = cullProjF._22;
            ci.zNear       = fc.clusterParams.x;
            ci.zFarCluster = fc.clusterParams.y;
            ci.zFarCamera  = viewFar;
            ci.lightCount  = uploaded;
            ClusterCullPass(ci).Execute(passCtx);
            ddgiLightSrvIndex = Sub<LightingState>().clusteredLighting->GetSrvTableIndex(frameIndex);  // = t13
            ddgiLightCount    = uploaded;
        }
        // ライト収集〜クラスタ転送まで（灯数に比例する CPU コスト）。
        m_cpuMs[CpuLights] += std::chrono::duration<f32, std::milli>(
            std::chrono::high_resolution_clock::now() - _lightsT0).count();

        // ===== DDGI: プローブ更新（計画09 Step 6）=====
        // ★必ず UploadLights の【後】に置くこと。プローブは点光源/スポットを t13 から
        //   総当たりで拾うので、ここより前で回すと前フレームの灯りを見てしまう
        //   （影スロットの割当も上のシャドウパスで初めて確定する）。
        // ★t14/t15（クラスタのインデックス/カウント）は使わない。あれは画面空間のクラスタで、
        //   視錐台の外にあるプローブには対応するクラスタが存在しないため。
        // プローブは画面空間ではないので compute。ヒット点は Step 5 のバインドレスを流用。
        // ★RT 反射（R2）もヒット点の shading に同じ記述（太陽・灯・空）を使うので、DDGI が使えないシーンでも作る。
        DdgiVolume::UpdateDesc dd{};
        const bool ddgiRuns = ddgiTlasOk && m_ddgi && m_ddgi->IsReady();
        if (ddgiRuns || (useRtRefl && velocityPrepass))
        {
            dd.tlas         = ddgiTlas;
            dd.geometryInfo = ddgiGeoInfo;
            dd.sunDir       = lightDirF3;
            // ★lightColorF3 には既に intensity が掛かっている（color * intensity）。
            //   ここで再度掛けると二重になるので 1.0 にする。
            dd.sunColor     = lightColorF3;
            dd.sunIntensity = 1.0f;
            // ミス時の放射輝度。envMap があるならフォワードの拡散 IBL と
            // 【同じ irradiance キューブ】を bindless で引かせる（段階1）。
            // ★これが無いと空の見えている面まで真っ暗になり、DDGI を ON にした
            //   瞬間にシーン全体が暗くなる（実機で踏んだ）。
            // envMap が無い屋内は従来どおり環境光の下限をスカラーで使う。
            //   ここを明るくしすぎると壁の外から光が漏れてくるので控えめに。
            dd.skyColor     = {lightAmbient, lightAmbient, lightAmbient};
            dd.skyCubeSrvIndex =
                (m_iblReady && m_iblBaker && m_iblBaker->HasEnvironment())
                    ? m_iblBaker->GetIrradianceSrv() : 0xFFFFFFFFu;
            // 点光源/スポット（t13 のライト配列を bindless で引く）。屋内はこれが本体。
            dd.lightSrvIndex = ddgiLightSrvIndex;
            dd.lightCount    = ddgiLightCount;
            // GI モード New（シーン単位）。Legacy では下の 3 つは使われない。
            dd.giNew = m_scene->GetGiSettings().mode == GiMode::New;
            // ミスしたレイが引く空の【放射輝度】キューブ（パストレーサーと同じ envCube）と、その強さ（iblIntensity）。
            dd.envCubeSrvIndex =
                (m_iblReady && m_iblBaker && m_iblBaker->HasEnvironment()
                 && m_envCubeSrvIndex != DescriptorHeap::kInvalidIndex)
                    ? m_envCubeSrvIndex : 0xFFFFFFFFu;
            // ★物理大気が環境の元（driveIBL）のときは m_envCubeSrvIndex が無い（大気は自前の空キューブから IBL を焼く）。
            //   放っておくと DdgiMissRadiance が irradiance キューブへ落ち、ミスしたレイの放射輝度として
            //   「コサインで畳み込み済みの空」を使う＝プローブの中でもう一度畳むので二重にぼける。
            //   天頂の青・地平の白・地平線より下の地面の向きの差が消え、上向きの面（床・葉・屋根）が灰色に濁って
            //   赤みが増す（検証シーンの日陰の床: R が PT の 1.7 倍）。パストレーサーと同じ AtEnvRadiance の空キューブを引かせる。
            if (dd.envCubeSrvIndex == 0xFFFFFFFFu && m_iblReady && m_loadedSkyboxPath == kAtmosphereSkyPath
                && m_atmo && m_atmo->renderer.SkyCubeResource())
                dd.envCubeSrvIndex = m_atmo->renderer.SkyCubeSrvIndex();
            dd.skyScale = m_iblReady ? m_iblIntensity : 0.0f;
            dd.giStage  = m_giDebugStage;
            dd.physicalUnits = (m_lightingUnitsApplied == 1);
            dd.unitScale     = dd.physicalUnits ? atmosphere::kClassicUnitScale : 1.0f;
            dd.ringIndex    = frameIndex;
            dd.frameIndex   = Sub<PlayState>().deterministicCapture
                            ? 0u : static_cast<u32>(m_perfTotalFrames & 0xFFFFull);
        }
        if (ddgiRuns)
        {
            DdgiUpdatePass::Inputs di{};
            di.ddgi     = m_ddgi.get();
            di.device   = m_graphicsDevice.get();
            di.settings = &m_scene->GetDdgiSettings();
            di.desc     = dd;
            // 大気の空キューブは PIXEL_SHADER_RESOURCE に置く約束（AtmosphereRenderer / IBLBaker::RebakeStage が前提にしている）。
            //   compute の DDGI が引く間だけ NON_PIXEL を足して、終わったら戻す（IBLBaker と同じ流儀）。
            ID3D12Resource* atmoCube = (m_atmo && dd.envCubeSrvIndex != 0xFFFFFFFFu
                                        && dd.envCubeSrvIndex == m_atmo->renderer.SkyCubeSrvIndex())
                                       ? m_atmo->renderer.SkyCubeResource() : nullptr;
            const auto cubeBarrier = [&](D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to)
            {
                D3D12_RESOURCE_BARRIER b{};
                b.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                b.Transition.pResource   = atmoCube;
                b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                b.Transition.StateBefore = from;
                b.Transition.StateAfter  = to;
                nativeCmdList->ResourceBarrier(1, &b);
            };
            constexpr D3D12_RESOURCE_STATES kCubeRead =
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            if (atmoCube) cubeBarrier(D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, kCubeRead);
            DdgiUpdatePass(di).Execute(passCtx);
            if (atmoCube) cubeBarrier(kCubeRead, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        }

        // ===== RT 反射（R2）: SSR の後段で、SSR が外れた画素だけ RayQuery。結果は t16 と同じ形式 =====
        // ★DDGI 更新の【後】に置く（今フレームのライト・アトラス・更新計画を引く）。フォワードの前ならどこでもよい。
        //   出力は SSR と合成済みの RGBA16F。ssrSrv をこれに差し替えるだけで、フォワード PS は無改造。
        if (useRtRefl && velocityPrepass)
        {
            alignas(16) u8 hitCb[DdgiVolume::kHitCbBytes]{};
            bool giNew = false;
            u32 gridUav = 0xFFFFFFFFu, probeDataSrv = 0xFFFFFFFFu;
            m_ddgi->FillHitShadeConstants(m_scene->GetDdgiSettings(), dd, m_scene->GetGiSettings().mode == GiMode::New,
                                          hitCb, giNew, gridUav, probeDataSrv);
            RtReflectionPass::Desc rf{};
            rf.depthSrv    = depthSrvIndex;
            rf.gbufferSrv  = m_gbufferRT->GetSrvIndex();
            rf.velocitySrv = m_taaPass->GetVelocitySrvIndex();
            rf.ssrSrv      = (ssrSrv != DescriptorHeap::kInvalidIndex) ? ssrSrv : m_ssBlackSrvIndex;
            rf.tlas        = ddgiTlas;
            rf.geometryInfo = ddgiGeoInfo;
            rf.hitCb       = hitCb;
            rf.giNew       = giNew;
            rf.gridUav     = gridUav;
            rf.probeDataSrv = probeDataSrv;
            rf.bounceScale = giNew ? (dd.unitScale > 0.0f ? 1.0f / dd.unitScale : 1.0f) : 1.0f;
            rf.skyScale    = (dd.skyCubeSrvIndex != 0xFFFFFFFFu) ? m_iblIntensity : 1.0f;
            if (m_iblReady && m_iblBaker && m_iblBaker->HasEnvironment())
            {
                rf.skyPrefilteredSrv = m_iblBaker->GetIrradianceSrv() + 1;   // t5 の次 = prefiltered（ブロック: irradiance / prefiltered / BRDF LUT）
                rf.skyMaxMip = static_cast<u32>(m_iblBaker->GetMaxPrefilterMip());
            }
            rf.view        = camView;
            rf.proj        = camProj;   // ★ジッタなし
            rf.cameraPos   = viewPos;
            rf.zNear       = viewNear;
            rf.vpLeft = 0; rf.vpTop = 0; rf.vpW = rW; rf.vpH = rH;
            rf.frameIndex  = frameIndex;
            rf.seq         = Sub<PlayState>().deterministicCapture ? 0u : static_cast<u32>(m_perfTotalFrames & 0xFFFFull);
            rf.gbufferValid = true;
            if (rf.ssrSrv != DescriptorHeap::kInvalidIndex)
            {
                depthState.Require(*m_commandList, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                gpuBegin(GpuTimer::RtReflection);
                const u32 out = m_rtReflection->Run(nativeCmdList, rf, m_scene->GetRtSettings());
                gpuEnd(GpuTimer::RtReflection);
                depthState.Require(*m_commandList, D3D12_RESOURCE_STATE_DEPTH_WRITE);
                if (out != DescriptorHeap::kInvalidIndex) ssrSrv = out;
            }
        }
        else if (m_rtReflection && primary)
        {
            m_rtReflection->InvalidateHistory();   // 走らないフレームを挟んだら、古い履歴で再投影しない
        }

        // ===== デカール: アトラス解決 → アップロード → クラスタへビニング =====
        // ★クラスタカリングの直後（同じ compute のかたまり）に置く。
        //   フォワード PS は t18..t21 を kSlotClusterSRV のテーブル越しに読むので、
        //   バインドはクラスタライトと同じ 1 本のままで増えない。
        if (Sub<LightingState>().decalSystem && Sub<LightingState>().decalSystem->IsReady()
            && Sub<LightingState>().clusteredLighting && Sub<LightingState>().clusteredLighting->IsReady())
        {
            // アトラスの解決（パスが変わったときだけ。空なら 1x1 黒ダミー＝アルファ 0 で不可視）。
            const std::string& atlasPath = m_scene->GetDecalAtlasPath();
            if (atlasPath != Sub<LightingState>().decalAtlasLoaded)
            {
                Sub<LightingState>().decalAtlasLoaded   = atlasPath;
                Sub<LightingState>().decalAtlasSrvIndex = DescriptorHeap::kInvalidIndex;
                Sub<LightingState>().decalAtlasTex      = nullptr;
                if (!atlasPath.empty() && m_resourceManager)
                {
                    const std::wstring wpath =
                        PathResolver::Utf8ToWide(PathResolver::AssetsDir() + atlasPath);
                    if (Texture* tex = m_resourceManager->GetOrLoadTexture(
                            wpath, nativeCmdList, /*srgb*/ true, TextureUsage::BaseColor))
                    {
                        Sub<LightingState>().decalAtlasSrvIndex = tex->GetSrvIndex();
                        Sub<LightingState>().decalAtlasTex      = tex;
                    }
                    if (Sub<LightingState>().decalAtlasSrvIndex == DescriptorHeap::kInvalidIndex)
                        Logger::Warn("デカールアトラスを読めませんでした: {}", atlasPath);
                }
                Sub<LightingState>().decalSrvDirty = true;
            }
            if (Sub<LightingState>().decalSrvDirty)
            {
                Texture* atlasTex = Sub<LightingState>().decalAtlasTex ? Sub<LightingState>().decalAtlasTex : m_ssBlackTex.get();
                if (atlasTex)
                {
                    for (u32 f = 0; f < DecalSystem::kFrameCount; ++f)
                    {
                        const u32 block = Sub<LightingState>().clusteredLighting->GetSrvTableIndex(f);
                        Sub<LightingState>().decalSystem->WriteSrvsInto(*m_graphicsDevice, *m_srvHeap, block, f, atlasTex);
                    }
                    Sub<LightingState>().decalSrvDirty = false;
                }
            }

            const u32 uploadedDecals =
                Sub<LightingState>().decalSystem->Upload(Sub<LightingState>().decalGpu.data(), static_cast<u32>(Sub<LightingState>().decalGpu.size()), frameIndex);
            DecalCullPass::Inputs dci{};
            dci.decals      = Sub<LightingState>().decalSystem.get();
            dci.cull        = clusterOn && uploadedDecals > 0;   // 0 個 / 総当たりなら読取状態にするだけ
            dci.view        = view.view;
            dci.proj11      = cullProjF._11;
            dci.proj22      = cullProjF._22;
            dci.zNear       = fc.clusterParams.x;
            dci.zFarCluster = fc.clusterParams.y;
            dci.zFarCamera  = viewFar;
            dci.decalCount  = uploadedDecals;
            gpuBegin(GpuTimer::Decals);   // W05-26 T-00: デカールの GPU 時間（Total 直下の葉）
            DecalCullPass(dci).Execute(passCtx);
            gpuEnd(GpuTimer::Decals);
        }
    }   // primary: クラスタ / DDGI / デカール

    // ===== ボリュメトリックフォグ: froxel ボリュームの構築（compute 3 パス）=====
    // クラスタカリングの直後に置く理由: 散乱パスがクラスタライトリストを読むため。
    // ここは (1) CSM が完成済み・(2) カスケード行列/分割が確定済み・(3) 深度は DEPTH_WRITE のまま
    // ＝ フォグの compute が誰の状態も壊さない位置。合成はパーティクル直前で行う（下）。
    // ★compute が PSO を上書きしても張り直さない（後段は入口で自分の状態を張る。RenderPass.h）。
    const VolumetricFogSettings& fogCfg = m_scene->GetVolumetricFogSettings();
    // 透視限定（froxel の Z 分布と深度線形化が透視前提）。正射 / 2D ビューでは丸ごと素通し。
    // ★クラスタライトリスト（t3..t5）は散乱シェーダが必ず参照する＝テーブルを必ずバインドする
    //   必要があるので、クラスタードライティングが生きていることをフォグの前提条件にしている。
    //   （生きていないのは初期化に失敗したときだけ。その場合フォグを諦める方が安全。）
    // ★froxel ボリュームと履歴は主ビューの解像度で 1 組だけ＝主ビューだけが作る。
    const bool volFogActive = primary && view.Has(kViewVolumetricFog)
                            && fogCfg.enabled && fogCfg.density > 0.0f
                            && m_volumetricFogPass && m_volumetricFogPass->IsReady()
                            && Sub<LightingState>().clusteredLighting && Sub<LightingState>().clusteredLighting->IsReady()
                            && viewSupportsScreenSpace;
    bool volFogBuilt = false;
    bool fogV2Built  = false;   // W2-C7: V2 が今フレーム動いた（合成順 / ゴッドレイの自動停止の判定）
    // ViewParams は XMMATRIX を持つのでパスに値で持たせず、ここのローカルを Execute の間だけ貸す。
    VolumetricFogPass::ViewParams fv{};
    if (volFogActive)
    {
        fv.view         = camView;          // ジッタなし
        fv.prevViewProj = m_prevViewProjNJValid ? XMLoadFloat4x4(&m_prevViewProjNoJitter) : camVP;
        {
            XMFLOAT4X4 projF;
            XMStoreFloat4x4(&projF, camProj);
            fv.proj11 = projF._11;
            fv.proj22 = projF._22;
        }
        fv.cameraPos        = fc.cameraPos;
        fv.sunDir           = lightDirF3;
        fv.sunColor         = lightColorF3;
        fv.cascadeViewProj  = m_cascadeViewProj;              // 非転置（パス内で転置する）
        fv.cascadeSplits    = fc.cascadeSplitsView;
        fv.shadowParams     = fc.shadowParams;
        fv.clusterParams    = fc.clusterParams;
        fv.clusterGrid      = fc.clusterGrid;
        fv.vpLeft = 0; fv.vpTop = 0; fv.vpW = rW; fv.vpH = rH;
        fv.nearZ = viewNear;
        fv.farZ  = viewFar;
        fv.numLights     = numClusterLights;
        fv.maxPerCluster = cluster::kMaxLightsPerCluster;
        fv.physicalUnits = (m_lightingUnitsApplied == 1);
        fv.spotShadowMatrixTransposed = fc.spotShadowMatrix;   // ★転置済み（未使用枠は単位行列）
        fv.spotShadowTexel = fc.spotShadowTexel;
        fv.pointShadowNear = fc.pointShadowNear;
        fv.csmSrv          = m_srvHeap->GetGpuHandle(m_shadowSrvIndex);
        fv.clusterSrv      = Sub<LightingState>().clusteredLighting->GetSrvTable(frameIndex);
        // t9,t10 と同じ「スポット影配列 → ポイント影キューブ配列」の 2 本連番。
        fv.punctualShadowSrv = m_srvHeap->GetGpuHandle(m_spotShadowSrvIndex);

        // ---- W2-C7 LS-05a: version=2 の入力（V1 は下を 1 つも読まない。version=1 のときはここを通らない）----
        if (fogCfg.version == 2)
        {
            fv.sliceCount        = static_cast<u32>(std::clamp(fogCfg.sliceCount, 8, 128));
            fv.csmSrvIndex       = m_shadowSrvIndex;
            fv.clusterSrvIndex   = Sub<LightingState>().clusteredLighting->GetSrvTableIndex(frameIndex);
            fv.punctualSrvIndex  = m_spotShadowSrvIndex;
            fv.deterministic     = Sub<PlayState>().deterministicCapture;
            fv.skyIblIntensity   = fc.iblIntensity;   // DDGI の有無に関わらず空の SH（ambientMode 1 / 2）へ掛ける
            // 静的 CSM 層（C5。Epic の RT ON では RT が担当する静的な影はここにしか無い = AUD-03）
            if (m_backendExt && m_backendExt->csmCache)
            {
                const CsmStaticCache* cache = m_backendExt->csmCache.get();
                const CsmStaticView*  sv = cache->View();
                if (sv && sv->viewProj && cache->SrvIndex() != 0xFFFFFFFFu)
                {
                    const u32 mask = cache->ValidMask();
                    fv.csmStaticSrvIndex = cache->SrvIndex();
                    for (u32 c = 0; c < 3; ++c)
                    {
                        fv.staticViewProj[c] = sv->viewProj[c];
                        const XMFLOAT4 w = cache->WrapOffsets()[c];
                        fv.staticWrap[c] = {w.x, w.y, ((mask >> c) & 1u) ? 1.0f : 0.0f, 0.0f};
                    }
                    fv.staticCsmValid = mask != 0;
                    fv.AddExtra(cache->Resource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                }
            }
            // 大気（太陽の色づけ / 雲の影 / 空の SH）
            if (m_atmo && AtmosphereSkyUsable(view))
            {
                const AtmosphereSettings& as = m_scene->GetAtmosphereSettings();
                fv.atmosphereOn      = true;
                fv.atmosphereSrvBase = m_atmo->renderer.SrvBlockBase();
                if (fogCfg.cloudShadow && AtmosphereCloudShadowWanted(view) && m_atmo->clouds.ShadowMapReady())
                {
                    fv.cloudShadowSrvIndex  = m_atmo->clouds.ShadowMapSrvIndex();
                    fv.cloudBaseKm          = as.clouds.baseAltitudeKm;
                    fv.cloudThickKm         = as.clouds.thicknessKm;
                    fv.cloudShadowStrength  = as.clouds.shadowStrength;
                    // 雲の影マップは PIXEL | NON_PIXEL の読み取り状態（RecordShadow の出口）なのでバリアは要らない
                }
                if (as.driveIBL && m_atmo->iblValid && m_atmo->renderer.SkyCubeResource())
                {
                    fv.skyCubeSrvIndex = m_atmo->renderer.SkyCubeSrvIndex();
                    fv.skyCubeMip      = 2.0f;
                    fv.AddExtra(m_atmo->renderer.SkyCubeResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                }
            }
            // DDGI（GI モード「新」だけ。プローブデータが無い従来の固定ボリュームは読まない）
            if (m_ddgi && m_ddgiActiveThisFrame && fc.ddgiOrigin.w > 0.0f && fc.giParams.x > 0.5f)
            {
                const u32 blk = Sub<LightingState>().clusteredLighting->GetSrvTableIndex(frameIndex);
                fv.ddgiActive          = true;
                fv.ddgiIrradianceIndex = blk + ClusteredLightCulling::kDdgiSrvOffset;
                fv.ddgiDistanceIndex   = blk + ClusteredLightCulling::kDdgiDistSrvOffset;
                fv.ddgiProbeDataIndex  = blk + ClusteredLightCulling::kDdgiProbeSrvOffset;
                fv.ddgi[0] = fc.ddgiOrigin;  fv.ddgi[1] = fc.ddgiSpacing; fv.ddgi[2] = fc.ddgiCounts;
                fv.ddgi[3] = fc.ddgiC1;      fv.ddgi[4] = fc.ddgiScroll0; fv.ddgi[5] = fc.ddgiScroll1;
                fv.ddgi[6] = fc.ddgiC2;      fv.ddgi[7] = fc.ddgiC3;      fv.ddgi[8] = fc.ddgiScroll2; fv.ddgi[9] = fc.ddgiScroll3;
                fv.ddgiViewBias   = fc.giParams.y;
                fv.ddgiNormalBias = fc.giParams.z;
                fv.ddgiUnitScale  = (fc.giParams2.w > 0.0f) ? fc.giParams2.w : 1.0f;
                fv.AddExtra(m_ddgi->IrradianceResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                fv.AddExtra(m_ddgi->DistanceResource(),   D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                fv.AddExtra(m_ddgi->ProbeDataResource(),  D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            }
        }

        // 影マップ 3 種の NON_PIXEL 往復はパスの中（出口で PIXEL_SHADER_RESOURCE へ戻す）。
        VolumetricFogBuildPass::Inputs fi{};
        fi.fog          = m_volumetricFogPass.get();
        fi.device       = m_graphicsDevice.get();
        fi.settings     = &fogCfg;
        fi.params       = &fv;
        fi.csm          = m_shadowMap.Get();
        fi.spotShadows  = m_spotShadowMap.Get();
        fi.pointShadows = m_pointShadowMap.Get();
        VolumetricFogBuildPass(fi).Execute(passCtx);
        volFogBuilt = m_volumetricFogPass->VolumesAllocated();
        fogV2Built  = volFogBuilt && m_volumetricFogPass->V2Active();
        if (fogV2Built)
        {
            // StageCtx::fog（VFX-05 と BD の VFX が読む積分の SRV）。V2 が動いたフレームだけ。
            wiring.fog.integratedSrv = m_volumetricFogPass->IntegratedSrvGpu();
            wiring.fog.dims[0] = VolumetricFogPass::kFroxelX;
            wiring.fog.dims[1] = VolumetricFogPass::kFroxelY;
            wiring.fog.dims[2] = m_volumetricFogPass->SliceCount();
            wiring.fog.farDist   = (std::max)(fogCfg.distance, 1.0f);
            wiring.fog.depthDist = std::clamp(fogCfg.depthDistribution, 1.0f, 4.0f);
            wiring.fogValid = true;
        }
    }

    // ===== Skybox（不透明描画の前に全画面塗り。深度テスト OFF なので後続不透明が上書き）=====
    // RT / ビューポート / ヒープはパスが自分で張る。後始末（メインの RootSig/PSO の張り直し）は要らない。
    // 物理大気（atmosphere.enabled）のときは、従来のスカイボックスの代わりに大気の空を描く（空パス = Sky-View LUT + 太陽円盤 + 星）。
    const bool atmoSky = AtmosphereSkyUsable(view);
    if (atmoSky)
    {
        gpuBegin(GpuTimer::Atmosphere);   // W05-26 T-00: 空パスだけ（AP / 雲は Particles 区間の中）
        AtmosphereDrawSky(view, passCtx);
        gpuEnd(GpuTimer::Atmosphere);
    }
    if (!atmoSky && view.Has(kViewSkybox) &&
        m_iblReady && m_drawSkybox && m_skyboxIntensity > 0.0f && m_skyboxRenderer &&
        m_iblBaker && m_iblBaker->HasEnvironment() &&
        m_envCubeSrvIndex != DescriptorHeap::kInvalidIndex)
    {
        SkyboxPass::Inputs si{};
        si.sky        = m_skyboxRenderer.get();
        si.envCube    = m_srvHeap->GetGpuHandle(m_envCubeSrvIndex);
        // スカイボックスもジッタさせる（させないと TAA で空だけ滲む）。
        XMStoreFloat4x4(&si.invViewProjT, XMMatrixTranspose(XMMatrixInverse(nullptr, camVPJ)));
        si.intensity  = m_skyboxIntensity;
        si.sceneRtv   = sceneRT->GetRtv();
        si.depthDsv   = depthDsv;
        si.sceneColor = sceneRT->GetResource();
        si.width  = rW;
        si.height = rH;
        SkyboxPass(si).Execute(passCtx);
    }

    // ===== 仮想ジオメトリ P4（H3）: 材質 resolve（スカイの上・非 VG のフォワードの下）=====
    // 可視性バッファの VG 画素を、フォワードと同じライティング（ForwardShade.hlsli）で塗る。VG 画素だけ塗り（空は discard）、
    // 深度テスト無し: 非 VG のフォワードは LESS_EQUAL で VG より奥の画素を落とす。
    // resolve が使えない / resolve:false のときは P3 の暫定シェーディング（面法線ランバート）。
    if (useVgRaster && primary)
    {
        VgResolveIn rv;
        rv.frameIndex = frameIndex;
        rv.rtv = sceneRT->GetRtv();
        rv.width = rW; rv.height = rH;
        rv.perFrameCB = frameCB->GetGpuAddress(frameIndex);
        XMStoreFloat4x4(&rv.viewProjJ, camVPJ);
        rv.aoSrv = aoSrv; rv.csSrv = csSrv; rv.ssrSrv = ssrSrv; rv.ssgiSrv = ssgiSrv;
        if (!DrawVirtualGeometryResolve(nativeCmdList, rv))
            DrawVirtualGeometryDebug(nativeCmdList, frameIndex, /*VG_DBG_SHADE*/ 0u, sceneRT->GetRtv(), rW, rH, viewFar);
    }

    runStage(Stage::BeforeForwardOpaque);

    // ===== Forward+（全Entity。メインパスなら編集カメラ視点）=====
    // AO / コンタクトシャドウは有効時のみ実テクスチャ、無効時は白（＝素通し）。深度プリパスが
    // 走ったときだけ深度が完成済み → LESS_EQUAL forward PSO で再利用する。
    // ★Forward の PS が読むもの（ヒープ / RootSig / RT / b1 / 影 / IBL / クラスタ）はパスが張る。
    //   メッシュごとのもの（AO / 影の読み分け / SSR / SSGI / マテリアル / ボーン）は RenderSceneMeshes。
    {
        ForwardScenePass::Inputs fwd{};
        fwd.rootSig             = m_rootSignature.get();
        fwd.perFrameCB          = frameCB->GetGpuAddress(frameIndex);
        fwd.csmTable            = m_srvHeap->GetGpuHandle(m_shadowSrvIndex);
        fwd.punctualShadowTable = m_srvHeap->GetGpuHandle(m_spotShadowSrvIndex);
        fwd.hasIblTable         = (m_iblReady && m_iblBaker);
        if (fwd.hasIblTable)
        {
            // W2-C9: V2 のビュー（shadingRevision=2 かつ brdfV2）だけが LUT v2 入りのブロックを張る（PfSlot::ShadingV2b のフラグと同じ判定。RS の DWORD も t7 の宣言も同じ）。
            const bool lutV2 = AppAccess::LutV2Usable(*this);   // V1 の PSO が 1 本でも混ざるときは V1 のブロック
            fwd.iblTable        = m_srvHeap->GetGpuHandle(lutV2 ? m_iblBaker->GetIrradianceSrvV2() : m_iblBaker->GetIrradianceSrv());
        }
        fwd.hasClusterTable     = (Sub<LightingState>().clusteredLighting && Sub<LightingState>().clusteredLighting->IsReady());
        if (fwd.hasClusterTable)
            fwd.clusterTable    = Sub<LightingState>().clusteredLighting->GetSrvTable(frameIndex);
        fwd.sceneRtv   = sceneRT->GetRtv();
        fwd.depthDsv   = depthDsv;
        fwd.sceneColor = sceneRT->GetResource();
        fwd.width  = rW;
        fwd.height = rH;
        fwd.drawMeshes = [&]()
        {
            // フォワード本体はジッタあり（深度プリパスとビット一致させる）。
            const XMMATRIX viewProj = camVPJ;
            m_passBucket = primary ? &m_passMain : &m_passOther;
            {
                CpuScopeTimer _tMain(cpuSlot(CpuMainRec)); DX12_PROFILE_ZONE_N("Rec/Main");
                // ★applyOcclusion はここ（メインカメラ視点）でだけ true。Hi-Z はこの視点の
                //   深度プリパスから作られているので、別視点の呼び出しで適用してはいけない。
                RenderSceneMeshes(nativeCmdList, frameIndex, viewProj,
                                  view.isGameView, aoSrv,
                                  useDepthPrepass, csSrv, ssrSrv, ssgiSrv, /*applyOcclusion*/ useHiZ);
            }
            m_passBucket = &m_passOther;
        };
        // ===== 水面 W1: 不透明 → 水（専用パス）→ 半透明 =====
        // ★WaterBody が 1 つも無いシーンは waterPass=false ＝ 従来と同じ 1 回の Execute（コマンドは 1 命令も変わらない）。
        //   水があるときだけ Forward+ を 2 回に割り、間に水を挟む（水の専用ルートシグネチャは Record が張り、2 回目の Execute が全部張り直す）。
        const bool waterPass = primary && !viewOrtho && WaterActive() && WaterBeginFrame(nativeCmdList, view, frameIndex, totalTime);
        if (!waterPass)
        {
            ForwardScenePass(std::move(fwd)).Execute(passCtx);
            // 水が無いときは不透明と半透明が 1 つのパスなので、境の 2 つのステージは続けて呼ぶ。
            runStage(Stage::AfterForwardOpaque);
            runStage(Stage::BeforeTranslucent);
        }
        else
        {
            m_meshPhase = 1;   // 不透明（+ 植生）
            ForwardScenePass(fwd).Execute(passCtx);
            m_meshPhase = 0;
            runStage(Stage::AfterForwardOpaque);
            water::PassIn wp{};
            wp.cmd = nativeCmdList;
            wp.wrap = m_commandList.get();
            wp.sceneRT = sceneRT;
            wp.dsv = depthDsv;
            wp.depthRes = depthRes;
            wp.depthState = &depthState;
            wp.heap = m_srvHeap->GetHeap();
            wp.perFrameCB = fwd.perFrameCB;
            wp.csm = fwd.csmTable;
            wp.punctual = fwd.punctualShadowTable;
            wp.hasIbl = fwd.hasIblTable;
            wp.ibl = fwd.iblTable;
            wp.hasCluster = fwd.hasClusterTable;
            wp.cluster = fwd.clusterTable;
            wp.width = rW;
            wp.height = rH;
            m_water->Record(wp);
            runStage(Stage::BeforeTranslucent);
            m_meshPhase = 2;   // 半透明 + グリッド + 発光弾（GPU タイマーは 1 回目で計測済み）
            RenderPassContext ctxNoTimer = passCtx;
            ctxNoTimer.timer = nullptr;
            ForwardScenePass(std::move(fwd)).Execute(ctxNoTimer);
            m_meshPhase = 0;
        }
    }

    // ---- Physics / NavMesh Debug Draw（オフスクリーン RT へ・同じ線パイプラインを共有）----
    // ナビメッシュのワイヤは物理デバッグとは独立にトグルできる（別々に見たいので）。
    {
        const bool physDraw = m_physicsDebugDraw && m_physicsDebugRenderer->IsEnabled();
        const bool navDraw  = m_scene && m_scene->GetNavDebugDraw() && m_scene->HasNavMesh();
        // D5: Lua debug.* の線（キューが空・無効なら従来どおり何もしない＝ゴールデン不変）
        const bool luaDraw  = m_debugDraw.Enabled() && !m_debugDraw.lines().empty();
        if (view.Has(kViewDebugDraw) && (physDraw || navDraw || luaDraw)
            && !McpHidingGizmos())   // gizmos:false のスクショ中は止める
        {
            m_physicsDebugRenderer->BeginFrame();
            if (luaDraw) m_physicsDebugRenderer->AppendQueue(m_debugDraw);
            // 選択中のエンティティとカメラ位置を渡す＝「選択中のみ」「カメラの近くだけ」で絞れる。
            // ★全部出すと壁と床の線で画面が埋まって読めないので、実シーンではほぼ必須。
            if (physDraw)
                m_physicsDebugRenderer->CollectFromRegistry(
                    m_scene->GetRegistry(),
                    m_editorCtx ? m_editorCtx->selectedEntity : entt::null,
                    viewPos);
            if (navDraw)
            {
                // 壁の辺（隣が無い＝そこから先へ行けない）は明るく、
                // ポリゴン同士のポータルは暗く描く＝「どこが通れるか」が一目で分かる。
                const nav::NavMesh& nm = m_scene->GetNavMesh();
                const XMFLOAT3 kWallCol   { 0.20f, 0.95f, 1.00f };
                const XMFLOAT3 kPortalCol { 0.10f, 0.35f, 0.45f };
                const f32 lift = 0.03f;   // 床とのZファイト防止に少し浮かせる
                for (const nav::NavPoly& p : nm.Polys())
                {
                    for (u32 e = 0; e < p.vertCount; ++e)
                    {
                        f32 a[3], b[3];
                        nm.GetPolyVert(p, e, a);
                        nm.GetPolyVert(p, (e + 1) % p.vertCount, b);
                        const bool wall = nm.Neis()[p.firstNei + e] == 0xffffffffu;
                        m_physicsDebugRenderer->AddLine(
                            XMFLOAT3{ a[0], a[1] + lift, a[2] },
                            XMFLOAT3{ b[0], b[1] + lift, b[2] },
                            wall ? kWallCol : kPortalCol);
                    }
                }
            }

            // 線は Forward と同じ RT + 深度へ（PSO は kSceneColorFormat + D32。RootSig/PSO は自前）。
            m_commandList->SetRenderTarget(sceneRT->GetRtv(), depthDsv);
            m_commandList->SetViewportAndScissor(rW, rH);
            XMFLOAT4X4 vp;
            XMStoreFloat4x4(&vp, XMMatrixTranspose(camVPJ));
            m_physicsDebugRenderer->Render(nativeCmdList, vp);
        }
    }

    // ---- フォグ合成 + パーティクル（プロシージャル質感ビルボード）: HDR scene RT へ ----
    // エディタ編集中も描画する（配置エミッタ/トレイルの常時プレビュー。従来は Play/ゲームのみ）
    // ★どちらも深度を SRV で読む（DSV は張らない）。深度の遷移は depthState に対する Require で、
    //   フォグ合成 → パーティクルと続くときは往復のバリアを出さない（旧コードと同じ 1 往復）。
    // ★合成の GPU 時間は GpuTimer::Particles の内数になる（GpuTimer は 1 スコープにつき
    //   フレーム 1 回の Begin/End しか記録できないので、volFog スコープは compute 3 パス専用）。
    gpuBegin(GpuTimer::Particles);
    bool particleDistortDrawn = false;
    // パーティクルより「前」なので、加算合成のパーティクルにはフォグがかからない（意図どおり）。
    const auto composeFog = [&]()
    {
        FogCompositePass::Inputs ci{};
        ci.fog        = m_volumetricFogPass.get();
        ci.depthSrv   = m_srvHeap->GetGpuHandle(depthSrvIndex);
        ci.sceneRtv   = sceneRT->GetRtv();
        ci.sceneColor = sceneRT->GetResource();
        ci.width  = rW;
        ci.height = rH;
        FogCompositePass(ci).Execute(passCtx);
    };
    // W2-C7（MOD-SKY-02、composeOrderV2）: V2 のフォグが動いたフレームだけ 雲 → AP → froxel の順にする（手前のフォグが雲に掛かる）。
    //   それ以外（version=1 / composeOrderV2=false / フォグ無し）は従来の froxel → AP → 雲のまま（コマンドは 1 つも変わらない）。
    const bool composeOrderV2 = fogV2Built && fogCfg.composeOrderV2;
    if (volFogBuilt && !composeOrderV2) composeFog();
    // 物理大気のエアリアルパースペクティブ（遠景の霞）。フォグ合成の直後・同じ合成の作法（Forward は触らない）。
    // 二重に霞まない規則: 物理大気の AP は froxel フォグ / 距離フォグとは独立に掛かる（AP は大気の光、froxel フォグはユーザーが置く局所のフォグ）。
    // 遠景まで froxel フォグを伸ばす（extendBeyondRange）と両方が掛かるので、大気モードでは volumetricFog.extendBeyondRange を切るか density を下げること。
    //   （V2 は大気が ON なら extendBeyondRange を自動で切る。VolumetricFogPass::BuildVolumesV2）
    if (composeOrderV2)
    {
        if (atmoSky) AtmosphereDrawClouds(view, passCtx, depthSrvIndex);
        if (atmoSky) AtmosphereDrawAerialPerspective(view, passCtx, depthSrvIndex);
        composeFog();
    }
    else
    {
        if (atmoSky) AtmosphereDrawAerialPerspective(view, passCtx, depthSrvIndex);
        if (atmoSky) AtmosphereDrawClouds(view, passCtx, depthSrvIndex);   // ボリュメトリッククラウド（clouds.enabled のときだけ。OFF なら即 return）
    }
    // W2-C1 / RQ-C6: フォグ・AP・雲の合成の全部の後、粒子の前（BD-B2 の TAA v2 のリアクティブの前のコピーがここで取られる）。
    //   フォグ合成の順を変える項目（C7）も、この呼び出しは合成の全部の後に置いたままにすること。登録 0 件なら何も記録しない。
    runStage(Stage::BeforeParticles);
    if (view.Has(kViewParticles) && m_particleSystem)
    {
        ParticlesPass::Inputs pi{};
        pi.particles    = m_particleSystem.get();
        pi.gpuParticles = m_gpuParticles.get();
        pi.distortRT    = m_distortRT.get();
        pi.sceneRtv     = sceneRT->GetRtv();
        pi.sceneColor   = sceneRT->GetResource();
        pi.width  = rW;
        pi.height = rH;

        XMMATRIX invView = XMMatrixInverse(nullptr, camView);
        XMStoreFloat3(&pi.camRight, invView.r[0]);
        XMStoreFloat3(&pi.camUp,    invView.r[1]);
        XMStoreFloat3(&pi.camPos,   invView.r[3]);

        XMFLOAT4X4 proj; XMStoreFloat4x4(&proj, camProj);
        pi.hasDepthSrv = (depthSrvIndex != DescriptorHeap::kInvalidIndex);
        if (pi.hasDepthSrv) pi.depthSrv = m_srvHeap->GetGpuHandle(depthSrvIndex);
        pi.projA    = proj._33;
        pi.projB    = proj._43;
        pi.rtWidth  = static_cast<float>(sceneRT->GetWidth());
        pi.rtHeight = static_cast<float>(sceneRT->GetHeight());
        XMStoreFloat4x4(&pi.viewProjJittered, camVPJ);
        pi.time  = totalTime;
        // 決定論キャプチャ中は dt=0（#31。GPU 粒子が前進すると 2 枚が一致しない）。
        pi.gpuDt = Sub<PlayState>().deterministicCapture ? 0.0f : m_gameClock.GetDeltaTime();

        ParticlesPass pp(pi);
        pp.Execute(passCtx);
        particleDistortDrawn = pp.DistortionDrawn();
    }
    // 追跡の外（ワールドスプライト / render_debug / ポスト）は深度が DEPTH_WRITE で置かれている前提。
    depthState.Require(*m_commandList, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    gpuEnd(GpuTimer::Particles);

    // ---- ワールド空間 2D スプライト（Sprite2D, worldSpace=true）: HDR scene RT へ ----
    // 各スプライトをエンティティのワールド行列で配置（3D 空間の任意位置/向き/スケール、billboard 可）。
    // layer 昇順ソート・アルファブレンド・深度テスト(書込みOFF)。PostProcess 前なのでブルーム等の対象。
    // ゲームビュー/Play に加え、エディタのシーンビュー(編集中)でも描画して配置を可視化する。
    // ★頂点リングの巻き戻しはフレームで 1 回だけ（副ビューは主ビューの後ろへ追記する）。
    if (primary && m_spriteRenderer) m_spriteRenderer->BeginWorldVertexFrame();  // 本フレームの頂点書込みを先頭へ
    if (view.Has(kViewWorldSprites))
    {
        XMMATRIX invView = XMMatrixInverse(nullptr, camView);
        XMFLOAT3 camRight, camUp;
        XMStoreFloat3(&camRight, invView.r[0]);
        XMStoreFloat3(&camUp,    invView.r[1]);
        DrawWorldSprites(nativeCmdList, camVPJ, camRight, camUp,
                         sceneRT->GetRtv(), depthDsv, 0u, 0u, rW, rH, totalTime);
    }

    // 半透明・パーティクル・ワールドスプライトまで終わった位置（VFX の合成などの帯）。
    runStage(Stage::AfterTranslucent);

    // ===== 中間バッファ可視化（dx12_render_debug）=====
    // ★ここに挿す理由: シーン RT がまだ RENDER_TARGET で、ポストチェーンより前。
    //   readback（CaptureSceneScreenshot）は m_sceneRT を読むので必ず絵に写る（B5 の罠を回避）。
    //   フォワード PS には 1 行も足していない（N24: [branch] でも occupancy が落ちる）。
    // ★エディタのビューモード（帯 > ビューモード）: MCP の render_debug が出していない間だけ、エディタ中の主ビューへ被せる
    //   （既定 = ライティングあり = 0 で何も変わらない。Play / ゲームでは使わない）。
    static_assert(static_cast<u32>(RenderDebugMode::Normal) == vp::ViewModeToDebugPass(vp::kViewModeNormal)
               && static_cast<u32>(RenderDebugMode::Roughness) == vp::ViewModeToDebugPass(vp::kViewModeRoughness)
               && static_cast<u32>(RenderDebugMode::Metallic) == vp::ViewModeToDebugPass(vp::kViewModeMetallic)
               && static_cast<u32>(RenderDebugMode::Depth) == vp::ViewModeToDebugPass(vp::kViewModeDepth)
               && static_cast<u32>(RenderDebugMode::Ao) == vp::ViewModeToDebugPass(vp::kViewModeAo),
                  "ViewportLogic.h の ViewModeToDebugPass が RenderDebugMode と食い違っている");
    u32 dbgModeNow = m_renderDebugMode;
    if (dbgModeNow == 0 && m_editorCtx && m_engineMode == EngineMode::Editor && !m_isGameMode)
        dbgModeNow = vp::ViewModeToDebugPass(m_editorCtx->vpPrefs.viewMode);
    // 仮想ジオメトリ P3: 可視性バッファの可視化（クラスタ / LOD / 三角形 / 深度 / オーバードロー / 被覆）。VG のラスタが動いているフレームだけ。
    if (primary && view.Has(kViewDebugDraw) && useVgRaster
        && dbgModeNow >= static_cast<u32>(RenderDebugMode::VgCluster) && dbgModeNow <= static_cast<u32>(RenderDebugMode::VgNormal)
        && depthSrvIndex != DescriptorHeap::kInvalidIndex)
    {
        depthState.Require(*m_commandList, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);   // 深度 / 被覆モードが読む
        DrawVirtualGeometryDebug(nativeCmdList, frameIndex, dbgModeNow - 20u, sceneRT->GetRtv(), rW, rH, viewFar);
    }
    if (primary && view.Has(kViewDebugDraw)
        && dbgModeNow != 0 && m_renderDebugPass && m_renderDebugPass->IsReady()
        && depthSrvIndex != DescriptorHeap::kInvalidIndex)
    {
        const auto dbgMode = static_cast<RenderDebugMode>(dbgModeNow);
        u32 srcIdx = DescriptorHeap::kInvalidIndex;
        switch (dbgMode)
        {
        case RenderDebugMode::Normal:
        case RenderDebugMode::Roughness:
        case RenderDebugMode::Metallic:
            if (velocityPrepass && m_gbufferRT) srcIdx = m_gbufferRT->GetSrvIndex();
            break;
        case RenderDebugMode::Depth:          srcIdx = depthSrvIndex; break;   // t0 は使わないが有効な物を渡す
        case RenderDebugMode::Ao:             srcIdx = aoSrv; break;
        case RenderDebugMode::ContactShadow:  srcIdx = csSrv; break;
        case RenderDebugMode::Velocity:
            if (velocityPrepass && m_taaPass) srcIdx = m_taaPass->GetVelocitySrvIndex();
            break;
        case RenderDebugMode::Ssr:            srcIdx = ssrSrv;  break;
        case RenderDebugMode::Ssgi:           srcIdx = ssgiSrv; break;
        case RenderDebugMode::RtHit:
        case RenderDebugMode::RtDiff:
        case RenderDebugMode::RtAlbedo:       srcIdx = rtDebugSrv; break;
        default: break;
        }

        if (srcIdx != DescriptorHeap::kInvalidIndex)
        {
            // 深度を PS から読める状態へ（戻すのはビューの出口。続くポストも深度を読むことが多い）。
            depthState.Require(*m_commandList, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

            auto drtv = sceneRT->GetRtv();
            nativeCmdList->OMSetRenderTargets(1, &drtv, FALSE, nullptr);   // DSV は張らない
            m_commandList->SetDescriptorHeap(m_srvHeap->GetHeap());

            XMFLOAT4X4 dbgProj; XMStoreFloat4x4(&dbgProj, camProj);

            RenderDebugPass::DrawDesc dd{};
            dd.mode       = dbgMode;
            dd.sourceSrv  = m_srvHeap->GetGpuHandle(srcIdx);
            dd.depthSrv   = m_srvHeap->GetGpuHandle(depthSrvIndex);
            dd.vpLeft = 0; dd.vpTop = 0; dd.vpW = rW; dd.vpH = rH;
            dd.gain       = m_renderDebugGain;
            dd.projA      = dbgProj._33;
            dd.projB      = dbgProj._43;
            dd.depthRange = m_renderDebugDepthRange;
            dd.exposure   = m_renderDebugExposure;
            m_renderDebugPass->Draw(*m_commandList, dd);
        }
    }

    // ===== 次フレームの SSR/SSGI 用に、このフレームの HDR シーンカラーを退避 =====
    // ★ポストチェーン（DoF/モーションブラー/ブルーム/トーンマップ）より前でなければならない。
    //   トーンマップ後の絵を GI ソースにすると露出変動でフィードバックが暴れる。
    //   m_sceneRT はリニア HDR で露出が焼き込まれていないので、その事故が構造的に起きない。
    //   この位置ならパーティクル / ワールドスプライト / 歪みまで含んだ「見えている絵」が入る。
    // ★m_sceneRT の ping-pong 化は禁止（33 参照あり）。CopyResource 1 発が唯一安全な手段。
    // ===== ポストプロセス: オフスクリーン RT → バックバッファ =====
    gpuBegin(GpuTimer::PostFX);
    if (m_screenSpaceGi && (useSsr || useSsgi))
        m_screenSpaceGi->CaptureSceneColor(*m_commandList, *sceneRT);
    ID3D12Resource*             backBuffer = nullptr;
    D3D12_CPU_DESCRIPTOR_HANDLE rtv{};
    // ポスト一式は主ビューだけ（TAA / DoF / ブルーム等の中間 RT と履歴は主ビューの解像度で 1 組）。
    if (!(primary && view.Has(kViewPostChain) && view.outputToBackBuffer))
    {
        // ---- トーンマップだけ（副ビュー: カメラプレビュー等）→ view.output ----
        // ImGui へ FP16 の SRV を直接渡すとトーンマップ / ガンマ無しで暗く表示されるため LDR へ解決する。
        // enabled=false → mask=0 = PostProcess はトーンマップ + ガンマのみ適用。
        // 露出は主ビューの自動露出を読む（プレビューと本画面の明るさを揃える）。
        sceneRT->Transition(*m_commandList, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        // 画面分割の区画 2..N（outputToBackBuffer=true の副ビュー）は LDR RT を経由せず、主ビューの
        // ポストが済んだバックバッファ（RENDER_TARGET のまま SubmitFrame まで続く）の区画へ直接書く。
        const bool toBackBuffer = !primary && view.outputToBackBuffer && frame.rtv.ptr != 0;
        if ((toBackBuffer || view.output) && m_postProcess && m_postProcess->IsReady())
        {
            D3D12_CPU_DESCRIPTOR_HANDLE outRtv{};
            if (toBackBuffer)
            {
                outRtv = frame.rtv;
                nativeCmdList->OMSetRenderTargets(1, &outRtv, FALSE, nullptr);  // 深度なし
                m_commandList->SetViewportAndScissor(vpLeft, vpTop, vpW, vpH);
            }
            else
            {
                view.output->Transition(*m_commandList, D3D12_RESOURCE_STATE_RENDER_TARGET);
                outRtv = view.output->GetRtv();
                nativeCmdList->OMSetRenderTargets(1, &outRtv, FALSE, nullptr);  // 深度なし
                m_commandList->SetViewportAndScissor(vpW, vpH);
            }

            PostProcessSettings pvPost{};
            pvPost.enabled = false;
            // トーンマッパはシーン設定と揃える（プレビューと本画面の見た目一致）
            pvPost.tonemapper = m_scene->GetPostSettings().tonemapper;
            {   // Q2: UE Filmic のパラメータと物理露出（EV100）も揃える（プレビューと本画面の明るさを一致させる）
                const PostProcessSettings& sp = m_scene->GetPostSettings();
                pvPost.filmSlope = sp.filmSlope; pvPost.filmToe = sp.filmToe; pvPost.filmShoulder = sp.filmShoulder;
                pvPost.filmBlackClip = sp.filmBlackClip; pvPost.filmWhiteClip = sp.filmWhiteClip;
                pvPost.exposureMode = sp.exposureMode; pvPost.ev100 = sp.ev100; pvPost.evComp = sp.evComp;
            }
            // 画面分割の区画 2..N は、色の調整（露出・コントラスト・彩度・色温度・色合い・周辺減光など uber の
            // 画素ごとの処理）も区画 1 と揃える（揃えないと人によって色味が違って見える）。
            // 別パスの結果が要るもの（ブルーム・ゴッドレイ・レンズフレア・LUT）は区画 2..N には無いので切る。
            if (toBackBuffer)
            {
                pvPost = m_scene->GetPostSettings();
                pvPost.bloomOn = false; pvPost.godraysOn = false; pvPost.lensflareOn = false; pvPost.lutOn = false;
            }
            const auto pvDummy = m_srvHeap->GetGpuHandle(m_ssaoWhiteSrvIndex);
            PostProcess::Inputs pvIn{};
            pvIn.sceneSrv   = m_srvHeap->GetGpuHandle(sceneRT->GetSrvIndex());
            pvIn.bloomSrv   = pvDummy;
            pvIn.lutSrv     = pvDummy;
            pvIn.godraysSrv = pvDummy;
            pvIn.flareSrv   = pvDummy;
            pvIn.distortSrv = pvDummy;
            pvIn.exposureVA = m_autoExposure ? m_autoExposure->GetExposureBufferVA() : 0;
            m_postProcess->Apply(nativeCmdList, pvIn, pvPost,
                1.0f / static_cast<f32>(rW), 1.0f / static_cast<f32>(rH), totalTime, frameIndex);

            if (!toBackBuffer)
                view.output->Transition(*m_commandList, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        }
    }
    else   // ポスト一式（主ビュー → バックバッファ）
    {
        PostChainInputs pci{};
        pci.cmd        = nativeCmdList;
        pci.view       = &view;
        pci.frameIndex = frameIndex;
        pci.totalTime  = totalTime;
        pci.vpLeft = vpLeft;  pci.vpTop = vpTop;  pci.vpW = vpW;  pci.vpH = vpH;
        pci.rW = rW;  pci.rH = rH;
        pci.camVP      = view.viewProj;
        pci.camView    = view.view;
        pci.camProj    = view.proj;
        pci.viewPos    = viewPos;
        pci.viewOrtho  = viewOrtho;
        pci.isGameView = view.isGameView;
        pci.sceneRT       = sceneRT;
        pci.depthRes      = depthRes;
        pci.depthSrvIndex = depthSrvIndex;
        pci.depthState    = &depthState;
        pci.taaActive            = taaActive;
        pci.taaResolveActive     = taaResolveActive;
        pci.dlssResolveActive    = dlssResolveActive;
        pci.suppressGodRays      = fogV2Built && fogCfg.godRaysAuto;   // W2-C7
        pci.velocityPrepass      = velocityPrepass;
        pci.particleDistortDrawn = particleDistortDrawn;
        if (useDepthPrepass && useHiZ && m_hiZPass) pci.hiZSrvIndex = m_hiZPass->GetSrvIndex();
        RenderPostChain(pci, backBuffer, rtv);
    }
    // ビューの出口の契約: 深度は DEPTH_WRITE（次フレームのプリパス / Forward と、ビューの外の
    // コードはこの置き場を前提にする）。render_debug / ポストが PIXEL にしていればここで戻す。
    depthState.Require(*m_commandList, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    gpuEnd(GpuTimer::PostFX);

    // ---- 後段（オーバーレイ / ImGui / 送信 / 副ビュー）へ渡す ----
    if (primary)
    {
        frame.backBuffer    = backBuffer;
        frame.rtv           = rtv;
        frame.mainConstants = fc;
        frame.mainView          = view;          // W2-C1（RQ-C1）: EditorOverlay の ctx 用
        frame.mainViewValid     = true;
        frame.mainDepth         = depthRes;
        frame.mainDepthSrvIndex = depthSrvIndex;
    }
}

// ---------------------------------------------------------------------------
// ポスト一式（主ビュー → バックバッファ）: TAA → DoF → モーションブラー → 自動露出 → ブルーム →
// ゴッドレイ → レンズフレア → LUT → uber → スクリーンシェーダー → 速度の可視化、と
// 次フレーム用の前フレーム行列の保存。中間 RT と履歴は主ビューの解像度で 1 組しか無いので、
// 主ビューだけが呼ぶ（副ビューは RenderView の中でトーンマップだけを通る）。
// ★深度は in.depthState に対して読む前に PIXEL を Require するだけ（戻すのは RenderView の出口）。
// ---------------------------------------------------------------------------
void Application::RenderPostChain(const PostChainInputs& in, ID3D12Resource*& outBackBuffer,
                                  D3D12_CPU_DESCRIPTOR_HANDLE& outRtv)
{
    using namespace DirectX;
    // RenderView から受けた値（名前は RenderView のローカル変数に揃えてある＝本体は無改変）
    ID3D12GraphicsCommandList* const nativeCmdList = in.cmd;
    const u32 frameIndex = in.frameIndex;
    const f32 totalTime  = in.totalTime;
    const u32 vpLeft = in.vpLeft, vpTop = in.vpTop, vpW = in.vpW, vpH = in.vpH;
    const u32 rW = in.rW, rH = in.rH;
    const XMMATRIX camVP   = XMLoadFloat4x4(&in.camVP);
    const XMMATRIX camView = XMLoadFloat4x4(&in.camView);
    const XMMATRIX camProj = XMLoadFloat4x4(&in.camProj);
    const XMFLOAT3 viewPos   = in.viewPos;
    const bool     viewOrtho = in.viewOrtho;
    RenderTarget* const   sceneRT       = in.sceneRT;
    ID3D12Resource* const depthRes      = in.depthRes;
    const u32             depthSrvIndex = in.depthSrvIndex;
    TrackedState&         depthState    = *in.depthState;
    const TaaSettings& taaCfg           = m_scene->GetTaaSettings();
    const bool taaActive            = in.taaActive;
    const bool taaResolveActive     = in.taaResolveActive;
    const bool velocityPrepass      = in.velocityPrepass;
    const bool particleDistortDrawn = in.particleDistortDrawn;
    ID3D12Resource*             backBuffer = nullptr;
    D3D12_CPU_DESCRIPTOR_HANDLE rtv{};
    // W05-26 T-00: ポスト各パスの GPU 計測（PostFX の内数。RenderPostChain は主ビューだけが通る）。
    auto postGpuBegin = [&](GpuTimer::Scope s) { if (m_gpuTimer) GpuMarker::Begin(nativeCmdList, m_gpuTimer.get(), s); };
    auto postGpuEnd   = [&](GpuTimer::Scope s) { if (m_gpuTimer) GpuMarker::End(nativeCmdList, m_gpuTimer.get(), s); };

    backBuffer = m_swapChain->GetCurrentBackBuffer();
    rtv        = m_swapChain->GetCurrentRTV();

    // ---- W05-25: ポストのステージフック（登録 0 件なら何も記録しない）----
    // ポスト中は sceneRT が読み取り状態なので sceneRtv は 0。sceneColorSrv が「今のチェーンの絵」。
    // finalOut != nullptr のとき（PostPostUber）は sceneColor / sceneRtv が uber の最終出力先（RENDER_TARGET）を指す。
    struct PostOut { ID3D12Resource* res; D3D12_CPU_DESCRIPTOR_HANDLE rtv; u32 w, h; };
    struct PostStateOps { CommandList* cl; RenderTarget* rt; TrackedState* depth; } postOps{m_commandList.get(), sceneRT, in.depthState};
    auto postStage = [&](Stage st, D3D12_GPU_DESCRIPTOR_HANDLE chainSrv, const PostOut* finalOut, bool depthSrvReady,
                         D3D12_GPU_DESCRIPTOR_HANDLE depthSrvH)
    {
        if (!m_features || m_features->Empty(st)) return;
        StageCtx sc{};
        sc.cmd        = nativeCmdList;
        sc.view       = in.view;
        sc.internalW  = rW;  sc.internalH = rH;
        sc.outW       = m_postW; sc.outH = m_postH;
        sc.frameIndex = frameIndex;
        sc.primary    = true;
        const D3D12_RESOURCE_STATES entrySceneState = sceneRT->GetState();
        const D3D12_RESOURCE_STATES entryDepthState = in.depthState ? in.depthState->state : D3D12_RESOURCE_STATE_COMMON;
        if (finalOut)
        {
            sc.sceneColor = finalOut->res;
            sc.sceneRtv   = finalOut->rtv;
            sc.sceneColorState = D3D12_RESOURCE_STATE_RENDER_TARGET;
            sc.outW = finalOut->w;  sc.outH = finalOut->h;
        }
        else
        {
            sc.sceneColor      = sceneRT->GetResource();
            sc.sceneColorState = entrySceneState;
            sc.TransitionSceneColorFn = [](void* u, D3D12_RESOURCE_STATES to)
            { auto* o = static_cast<PostStateOps*>(u); o->rt->Transition(*o->cl, to); };
        }
        sc.sceneColorSrv = chainSrv;
        sc.depth      = depthRes;
        sc.depthResState = entryDepthState;
        if (in.depthState)
            sc.TransitionDepthFn = [](void* u, D3D12_RESOURCE_STATES to)
            { auto* o = static_cast<PostStateOps*>(u); o->depth->Require(*o->cl, to); };
        sc.stateUser = &postOps;
        if (depthSrvReady) sc.depthSrv = depthSrvH;
        if (in.hiZSrvIndex != 0xFFFFFFFFu) sc.hiZSrv = m_srvHeap->GetGpuHandle(in.hiZSrvIndex);
        if (velocityPrepass && m_taaPass)
        {
            const u32 vi = m_taaPass->GetVelocitySrvIndex();
            if (vi != DescriptorHeap::kInvalidIndex) sc.velocitySrv = m_srvHeap->GetGpuHandle(vi);
        }
        if (in.view && in.view->perFrameCB) sc.perFrameGpuVa = in.view->perFrameCB->GetGpuAddress(frameIndex);   // b1 は RenderView で上げ済み
        sc.descriptors = m_srvHeap.get();
        sc.timer       = m_gpuTimer.get();
        if (finalOut) { sc.vpLeft = vpLeft; sc.vpTop = vpTop; sc.vpW = vpW; sc.vpH = vpH; }
        m_features->Run(st, sc);
        // 機能が遷移していたら入口の状態へ戻す（後段の既存コードは入口の状態を前提にしている）。
        if (in.depthState) in.depthState->Require(*m_commandList, entryDepthState);
        if (!finalOut) sceneRT->Transition(*m_commandList, entrySceneState);
        m_commandList->SetDescriptorHeap(m_srvHeap->GetHeap());
    };

    // シーンRT は PS（ブルーム/uber）と CS（自動露出）の両方から読むので複合読取状態へ遷移
    sceneRT->Transition(*m_commandList,
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    m_commandList->TransitionResource(backBuffer,
        D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);

    {
        m_commandList->SetDescriptorHeap(m_srvHeap->GetHeap());

        // ★#16: シーンは RT 全面に描かれているので「サブ矩形の UV」は常に (0,0,1,1)。
        //   かつてここで計算していた uvOfs/uvScl は 7 パスから丸ごと消えた。
        //   テクセルサイズの供給元は postW/postH（アップスケーラの後ろ。DLSS でなければ = レンダー解像度）。
        const auto sceneSrvGpu = m_srvHeap->GetGpuHandle(sceneRT->GetSrvIndex());

        // ポストエフェクトも Scene/Game で同じ設定を適用する。
        // ここを分けると「Scene では明るいのに Play すると暗い」など、ライティング調整が破綻する。
        PostProcessSettings ppApplied = m_scene->GetPostSettings();
        const bool isGameView = in.isGameView;

        // 編集用の照らし込み（viewportFill）が ON のとき、エディタのシーンビューの描画用コピーだけ
        // 周辺減光/グレイン等を外して露出を上げる。シーンの設定は書き換えない。Play 中・ゲームビュー・配布ランタイムは対象外。
        if (m_engineMode == EngineMode::Editor && m_editorCtx && m_editorCtx->viewportFill > 0.0f && !isGameView)
            ApplyEditorFillToPost(ppApplied, m_editorCtx->viewportFill);

        // ヒット時の画面インパクト（fx:pulse）: クロマ + 放射ブラーを瞬間的に上乗せ
        if (isGameView && m_particleSystem)
        {
            float pulse = m_particleSystem->GetPulse();
            if (pulse > 0.001f)
            {
                ppApplied.chromaticOn = true;
                ppApplied.chromatic   = (std::max)(ppApplied.chromatic, pulse * 1.2f);
                ppApplied.radialOn    = true;
                ppApplied.radial      = (std::max)(ppApplied.radial, pulse * 0.8f);
            }
        }

        // シーケンサーのポスト / DoF（描画時のコピーへの上書き = シーンの設定は書き換えない）。
        // エディタの自由カメラのビューには DoF を掛けない（フォーカス距離はカットのカメラ基準のため）。
        if (m_sequencer) m_sequencer->ApplyPostOverrides(ppApplied, /*cameraView=*/isGameView);
        // W3-B6: 物理カメラ（アクティブカメラの PhysicalCameraComponent。描画用の写しにだけ書く。エディタの自由カメラのビューには掛けない）
        if (isGameView)
            ApplyPhysicalCamera(ppApplied, m_scene->GetRegistry(), FindActiveCameraEntity(), DirectX::XMFLOAT3{}, m_gameClock.GetFPS());

        // ---- TAA と FXAA の排他 ----
        // TAA 解決済みの絵に FXAA を掛けると輪郭が二重にぼける。TAA が走るなら FXAA は落とす。
        const bool taaResolve = taaResolveActive;
        if (taaResolve) ppApplied.fxaaOn = false;
        // W2-C7（MOD-PI-17、godRaysAuto）: V2 のフォグが動いたフレームは画面空間のゴッドレイを走らせない（体積光が光芒を出すので二重にしない）。
        //   適用後のコピー（ppApplied）だけ落とす。PostProcessSettings 本体は変えない。version=1 / godRaysAuto=false は従来どおり。
        if (in.suppressGodRays) ppApplied.godraysOn = false;

        // ---- 画面全体のカスタムシェーダー（CameraComponent::screenShaderPath）----
        // ★ポストと同じ思想で Scene ビューにも同じものを掛ける。
        //   「エディタでは素の絵なのに Play すると別物」を作らないため
        //   （＝割り当てた瞬間に結果が見えるので、そもそも試行錯誤が成立する）。
        //   採用するのは【アクティブなカメラ】1 つだけ。複数のカメラが持っていても
        //   合成はしない（順序が決まらず、事故のもとにしかならない）。
        std::string screenShaderRel;
        DirectX::XMFLOAT4 screenShaderParams{0.0f, 0.0f, 0.0f, 0.0f};
        f32  screenCamNear = 0.1f, screenCamFar = 1000.0f, screenCamFov = 60.0f;
        bool screenCamOrtho = false;
        if (m_scene)
        {
            auto camEnts = m_scene->GetRegistry().view<const CameraComponent>();
            // シーケンサーのカットが有効なら、そのカメラだけを見る（それ以外の isActive は無視）
            const entt::entity seqCut = m_sequencer ? m_sequencer->CutCameraEntity() : entt::null;
            const bool seqCutValid = seqCut != entt::null && camEnts.contains(seqCut);
            for (auto ce : camEnts)
            {
                const auto& cc = camEnts.get<const CameraComponent>(ce);
                if (seqCutValid ? (ce != seqCut) : !cc.isActive) continue;
                if (!cc.screenShaderEnabled || cc.screenShaderPath.empty())
                    continue;
                screenShaderRel   = cc.screenShaderPath;
                screenShaderParams = cc.screenShaderParams;
                screenCamNear = cc.nearClip; screenCamFar = cc.farClip;
                screenCamFov  = cc.fovDegrees;
                screenCamOrtho = (cc.projection == CameraProjection::Orthographic);
                break;
            }
        }
        ID3D12PipelineState* screenPso =
            screenShaderRel.empty() ? nullptr : EnsureScreenShaderPso(screenShaderRel);
        // Q2: オフスクリーン撮影では画面全体のカスタムシェーダーは走らせない（中間 RT が表示解像度のため）。
        const bool useScreenShader = (screenPso != nullptr) && m_screenShaderRT
                                  && m_screenShaderPass && m_screenShaderPass->IsReady()
                                  && !OffscreenCaptureFrame();

        // ---- 深度依存パス（TAA/DoF/モーションブラー/ゴッドレイ）の準備 ----
        // 透視カメラのみ（正射は CoC/再投影/太陽投影が破綻するため無効）
        const bool persp = !viewOrtho;
        const bool wantDepthPost = ppApplied.enabled && persp &&
            depthRes && depthSrvIndex != DescriptorHeap::kInvalidIndex &&
            (ppApplied.dofOn || ppApplied.motionBlurOn || ppApplied.godraysOn);
        // TAA も深度を読む（空の速度再構成 + closest-depth dilation）。
        // スクリーンシェーダーも t1 で深度を受け取る（霧・被写界深度・輪郭を自分で書けるように）。
        // ★深度の遷移はビューの状態追跡（depthState）に任せる。読む前に PIXEL を要求するだけで、
        //   戻すのはビューの出口（uber とスクリーンシェーダーの後）。以前は「スクリーンシェーダーが
        //   深度を読むかどうか」で戻す場所を 2 通りに書き分けていた。
        const bool screenShaderWantsDepth =
            useScreenShader && depthRes && depthSrvIndex != DescriptorHeap::kInvalidIndex;
        const bool needDepthSrv = wantDepthPost || taaResolve || screenShaderWantsDepth || in.dlssResolveActive;
        D3D12_GPU_DESCRIPTOR_HANDLE depthSrvGpu{};
        if (needDepthSrv)
        {
            depthState.Require(*m_commandList, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            depthSrvGpu = m_srvHeap->GetGpuHandle(depthSrvIndex);
        }

        // ---- シーン変換チェーン: TAA → DoF → モーションブラー（結果を以降の「シーン」として使う）----
        D3D12_GPU_DESCRIPTOR_HANDLE curSceneSrv = sceneSrvGpu;
        postStage(Stage::BeforeTemporal, curSceneSrv, nullptr, needDepthSrv, depthSrvGpu);

        // ★TAA はチェーンの先頭。トーンマップ前のリニア HDR に対して解決する。
        //   露出に依存するアーティファクトを避けるためと、以降の DoF / モーションブラー /
        //   自動露出 / ブルーム / レンズフレアが「安定した絵」を入力に取れるようにするため
        //   （ブルームとレンズフレアのちらつきが目に見えて減る）。
        if (taaResolve)
        {
            XMFLOAT4X4 invVpT, prevVpT;
            XMStoreFloat4x4(&invVpT, XMMatrixTranspose(XMMatrixInverse(nullptr, camVP)));
            XMStoreFloat4x4(&prevVpT, XMMatrixTranspose(
                m_prevViewProjNJValid ? XMLoadFloat4x4(&m_prevViewProjNoJitter) : camVP));
            postGpuBegin(GpuTimer::Taa);
            const u32 o = m_taaPass->Resolve(*m_commandList, curSceneSrv, depthSrvGpu,
                invVpT, prevVpT, rW, rH, taaCfg);
            if (o != DescriptorHeap::kInvalidIndex)
                curSceneSrv = m_srvHeap->GetGpuHandle(o);
            // TaaPass は自前のルートシグネチャ/PSO を張るので、後段のために SRV ヒープを張り直す。
            m_commandList->SetDescriptorHeap(m_srvHeap->GetHeap());
            postGpuEnd(GpuTimer::Taa);
        }

        // ---- 時間方向アップスケーラ（DLSS）: TAA の解決と同じ位置（トーンマップ前・露出前のリニア HDR）----
        // 内部解像度 (rW,rH) → 出力 (m_postW,m_postH)。ここから後ろ（DoF / モーションブラー / 自動露出 / ローカル露出 /
        // ブルーム / ゴッドレイ / レンズフレア / uber）は出力解像度で走る（ApplyRenderResolution がその寸法で確保済み）。
        // 失敗したフレームは内部解像度の絵のまま後段へ流す（uber が表示矩形へ拡大する＝真っ黒にはしない）。
        u32 pW = rW, pH = rH;
        if (taaResolve)   // W2-RQ-C10: TAAU は TaaPass が表示解像度へ解決する（DLSS の pW = m_upscaler->OutW() と同じ形）
        {
            u32 taauW = 0, taauH = 0;
            if (AppAccess::TaauWanted(*this) && AppAccess::TaauOutputSize(*this, taauW, taauH)) { pW = taauW; pH = taauH; }
        }
        if (in.dlssResolveActive && m_upscaler)
        {
            if (m_gpuTimer) GpuMarker::Begin(nativeCmdList, m_gpuTimer.get(), GpuTimer::Upscale);
            depthState.Require(*m_commandList,
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            UpscalerPass::DlssFrame df{};
            df.color    = sceneRT;
            df.depth    = depthRes;
            df.depthSrv = m_srvHeap->GetGpuHandle(depthSrvIndex);
            df.velocity = m_taaPass ? m_taaPass->GetVelocityRT() : nullptr;
            XMStoreFloat4x4(&df.invViewProjT, XMMatrixTranspose(XMMatrixInverse(nullptr, camVP)));
            XMStoreFloat4x4(&df.prevViewProjT, XMMatrixTranspose(
                m_prevViewProjNJValid ? XMLoadFloat4x4(&m_prevViewProjNoJitter) : camVP));
            df.jitterNdc = m_taaJitterNdc;
            df.frameMs   = (std::max)(0.1f, m_gameClock.GetDeltaTime() * 1000.0f);
            df.quality   = upscale::ClampQuality(taaCfg.dlssQuality);
            df.waitIdle  = [this]() { m_commandQueue->WaitIdle(); };
            const u32 o = m_upscaler->EvaluateDlss(*m_commandList, df);
            // NGX は自前のヒープ / ルートシグネチャ / PSO を張るので、後段のために張り直す。
            m_commandList->SetDescriptorHeap(m_srvHeap->GetHeap());
            if (m_gpuTimer) GpuMarker::End(nativeCmdList, m_gpuTimer.get(), GpuTimer::Upscale);
            if (o != DescriptorHeap::kInvalidIndex)
            {
                curSceneSrv = m_srvHeap->GetGpuHandle(o);
                pW = m_upscaler->OutW();
                pH = m_upscaler->OutH();
            }
            ppApplied.fxaaOn = false;   // DLSS 済みの絵に FXAA を重ねると輪郭が二重にぼける（TAA と同じ扱い）
        }
        // 時間方向の解決（TAA / DLSS）が終わった位置（解決が無効でも呼ぶ）。
        postStage(Stage::AfterUpscale, curSceneSrv, nullptr, needDepthSrv, depthSrvGpu);
        const f32 postW = static_cast<f32>(pW), postH = static_cast<f32>(pH);

        if (wantDepthPost && ppApplied.dofOn && m_dofPass)
        {
            XMFLOAT4X4 projF;
            XMStoreFloat4x4(&projF, camProj);
            // ★合焦をエンティティに任せる（dofFocusName）。毎フレームその子孫込みのワールド位置を
            //   ビュー空間へ落として z を取る＝「被写体に合焦したまま寄る/回る」が Lua 無しで作れる。
            //   見つからない/名前が空なら -1 を渡して dofFocusDist にフォールバックする。
            float focusOverride = -1.0f;
            if (!ppApplied.dofFocusName.empty() && m_scene)
            {
                Entity fe = m_scene->FindEntity(ppApplied.dofFocusName);
                if (fe.IsValid())
                {
                    const XMMATRIX w = ComputeWorldMatrix(m_scene->GetRegistry(), fe.GetHandle());
                    const XMVECTOR vp = XMVector3TransformCoord(w.r[3], camView);
                    const float vz = XMVectorGetZ(vp);
                    if (vz > 0.0f) focusOverride = vz;
                }
            }
            postGpuBegin(GpuTimer::Dof);
            const u32 o = m_dofPass->Apply(*m_commandList, m_srvHeap.get(),
                curSceneSrv, depthSrvGpu, projF._33, projF._43, projF._22,
                ppApplied, focusOverride);
            postGpuEnd(GpuTimer::Dof);
            if (o != DescriptorHeap::kInvalidIndex)
                curSceneSrv = m_srvHeap->GetGpuHandle(o);
        }
        if (wantDepthPost && ppApplied.motionBlurOn && m_motionBlurPass && m_prevViewProjValid)
        {
            // モーションブラーの再投影はジッタなし（ジッタ込みだと毎フレーム微ブラーが乗る）。
            const XMMATRIX vp  = camVP;
            const XMMATRIX inv = XMMatrixInverse(nullptr, vp);
            XMFLOAT4X4 invT, prevT;
            XMStoreFloat4x4(&invT,  XMMatrixTranspose(inv));
            XMStoreFloat4x4(&prevT, XMMatrixTranspose(XMLoadFloat4x4(&m_prevViewProj)));
            // 速度バッファが今フレーム書かれていれば、それを使って「オブジェクト毎の」
            // モーションブラーにする（従来の深度再構成はカメラの動きしか拾えない）。
            // 使えない時は深度 SRV をダミーとして張る（params.w=0 なのでシェーダは読まない）。
            const u32 velIdx = velocityPrepass ? m_taaPass->GetVelocitySrvIndex()
                                               : DescriptorHeap::kInvalidIndex;
            const bool mbUseVelocity = (velIdx != DescriptorHeap::kInvalidIndex);
            const auto velSrvGpu = mbUseVelocity ? m_srvHeap->GetGpuHandle(velIdx) : depthSrvGpu;
            postGpuBegin(GpuTimer::MotionBlur);
            const u32 o = m_motionBlurPass->Apply(*m_commandList, m_srvHeap.get(),
                curSceneSrv, depthSrvGpu, velSrvGpu, mbUseVelocity, invT, prevT,
                pW, pH, ppApplied);
            postGpuEnd(GpuTimer::MotionBlur);
            if (o != DescriptorHeap::kInvalidIndex)
                curSceneSrv = m_srvHeap->GetGpuHandle(o);
        }

        // ---- 自動露出（compute。ビューポート矩形のヒストグラム→露出値を GPU 内バッファへ）----
        // Q2: 露出モード 2（自動 EV100）はマスター(enabled)が OFF でも走らせる。0 は従来どおり。
        if (m_autoExposure && ((ppApplied.enabled && ppApplied.autoExposureOn && ppApplied.exposureMode == 0)
                               || ppApplied.exposureMode == 2))
        {
            postGpuBegin(GpuTimer::AutoExposure);
            // FU-L-2: 決定論キャプチャでは適応の時間刻みを実時間にしない（実時間だと撮るたびに露出がずれ、
            //   Epic の自動露出の絵が毎回違う）。即適応（dt 無限大）にして露出を「そのフレームの絵」だけで決める
            //   ＝履歴の収束と同じ不動点になり、ビット再現する。通常描画の適応は変えない。
            const float exposureDt = AutoExposureDt(Sub<PlayState>().deterministicCapture, m_gameClock.GetDeltaTime());
            m_autoExposure->Generate(nativeCmdList, curSceneSrv, 0u, 0u, pW, pH,
                                     exposureDt, ppApplied);
            postGpuEnd(GpuTimer::AutoExposure);
        }
        D3D12_GPU_VIRTUAL_ADDRESS exposureVA = 0;
        if (m_autoExposure)
        {
            m_autoExposure->EnsureReadable(nativeCmdList);
            exposureVA = m_autoExposure->GetExposureBufferVA();
        }

        // ---- Q2: 線形 HDR スクリーンショット（screenshot_final {format:"pfm"|"exr"}）----
        // トーンマップ前・露出前のシーン色（TAA / DoF / モーションブラー後）を、撮影の要求があるフレームだけ読み出す。
        // 自動露出と同じ位置・同じ SRV（同じ読み取り状態）。要求が無ければ 1 命令も記録しない。
        if (Sub<McpIoState>().finalShot.pending && Sub<McpIoState>().finalShot.WantLinear() && Sub<McpIoState>().finalShot.reply.client != 0)
            RecordLinearCapture(nativeCmdList, curSceneSrv, pW, pH);

        // ---- ローカル露出（UE5 Local Exposure 相当。露出測光の後・ブルームの前）----
        // 露出後の対数輝度で明部 / 暗部のコントラストだけを局所的に縮めた「シーン」を作り、以降（ブルーム / uber）の入力にする。
        // OFF・恒等（コントラスト / ディテールが全部 1）なら NeedsRun が false ＝ 1 命令も記録しない（絵は従来と不変）。
        // 線形 HDR スクリーンショット（上）は補正前のシーンを撮る。
        if (m_localExposurePass && LocalExposurePass::NeedsRun(ppApplied))
        {
            postGpuBegin(GpuTimer::LocalExposure);
            const u32 o = m_localExposurePass->Apply(*m_commandList, curSceneSrv, exposureVA,
                                                     pW, pH, ppApplied);
            postGpuEnd(GpuTimer::LocalExposure);
            if (o != DescriptorHeap::kInvalidIndex)
                curSceneSrv = m_srvHeap->GetGpuHandle(o);
            // 自前のルートシグネチャ / 出力先を張るので、後段のために SRV ヒープを張り直す。
            m_commandList->SetDescriptorHeap(m_srvHeap->GetHeap());
        }

        postStage(Stage::PostPreBloom, curSceneSrv, nullptr, needDepthSrv, depthSrvGpu);

        // ---- ブルーム（レンズフレアの入力も兼ねる。内部で RT/ビューポート切替）----
        u32 bloomSrv = DescriptorHeap::kInvalidIndex;
        if (m_bloomPass && ppApplied.enabled && (ppApplied.bloomOn || ppApplied.lensflareOn))
        {
            postGpuBegin(GpuTimer::Bloom);
            bloomSrv = m_bloomPass->Generate(*m_commandList, m_srvHeap.get(), curSceneSrv,
                                             1.0f / postW, 1.0f / postH, ppApplied);
            postGpuEnd(GpuTimer::Bloom);
        }
        const bool bloomReady = (bloomSrv != DescriptorHeap::kInvalidIndex);
        const auto bloomSrvGpu = m_srvHeap->GetGpuHandle(bloomReady ? bloomSrv : m_ssaoWhiteSrvIndex);

        // ---- ゴッドレイ（太陽=最初の平行光源をスクリーンへ投影）----
        u32 godraysSrv = DescriptorHeap::kInvalidIndex;
        if (wantDepthPost && ppApplied.godraysOn && m_godRaysPass)
        {
            XMFLOAT3 sunDir{}; XMFLOAT3 sunColI{}; bool hasSun = false;
            auto& greg = m_scene->GetRegistry();
            auto dlView = greg.view<DirectionalLight>();
            if (dlView.begin() != dlView.end())
            {
                const auto& dl = dlView.get<DirectionalLight>(*dlView.begin());
                sunDir  = dl.direction;
                sunColI = XMFLOAT3(dl.color.x * dl.intensity,
                                   dl.color.y * dl.intensity,
                                   dl.color.z * dl.intensity);
                hasSun = true;
            }
            if (hasSun)
            {
                // 太陽ワールド位置 ≒ カメラ位置 - 光方向×遠距離 → スクリーン投影
                const XMFLOAT3 camPos = viewPos;
                XMVECTOR d  = XMVector3Normalize(XMLoadFloat3(&sunDir));
                XMVECTOR wp = XMVectorSubtract(XMLoadFloat3(&camPos), XMVectorScale(d, 5000.0f));
                XMVECTOR clip = XMVector4Transform(XMVectorSetW(wp, 1.0f), camVP);  // 太陽投影はジッタなし
                const f32 cw = XMVectorGetW(clip);
                if (cw > 0.01f)
                {
                    const f32 lu = XMVectorGetX(clip) / cw * 0.5f + 0.5f;   // ローカルUV
                    const f32 lv = 0.5f - XMVectorGetY(clip) / cw * 0.5f;
                    // 画面中心からの距離でフェード（画面外に離れると消える）
                    const f32 dc = std::sqrt((lu - 0.5f) * (lu - 0.5f) + (lv - 0.5f) * (lv - 0.5f));
                    const f32 fade = (std::min)((std::max)((1.1f - dc) / 0.4f, 0.0f), 1.0f);
                    if (fade > 0.001f)
                    {
                        // ★#16: シーンは RT 全面なので、ローカル UV がそのまま RT の UV。
                        //   （かつては lu * uvScl + uvOfs でサブ矩形へ写していた）
                        postGpuBegin(GpuTimer::GodRays);
                        godraysSrv = m_godRaysPass->Generate(*m_commandList, m_srvHeap.get(),
                            depthSrvGpu, pW, pH, lu, lv, fade, sunColI, ppApplied);
                        postGpuEnd(GpuTimer::GodRays);
                    }
                }
            }
        }
        const bool grReady = (godraysSrv != DescriptorHeap::kInvalidIndex);

        // ---- レンズフレア（ブルームチェーンの縮小ミップから生成）----
        u32 flareSrv = DescriptorHeap::kInvalidIndex;
        if (m_lensFlarePass && ppApplied.enabled && ppApplied.lensflareOn && bloomReady)
        {
            const u32 mip = m_bloomPass->GetMipSrvIndex(1);
            if (mip != DescriptorHeap::kInvalidIndex)
            {
                postGpuBegin(GpuTimer::LensFx);
                flareSrv = m_lensFlarePass->Generate(*m_commandList, m_srvHeap.get(),
                    m_srvHeap->GetGpuHandle(mip), ppApplied);
                postGpuEnd(GpuTimer::LensFx);
            }
        }
        const bool lfReady = (flareSrv != DescriptorHeap::kInvalidIndex);


        // ---- 3D LUT（assets 相対パス。sRGB 無効=バイト列そのままロード。ストリップ形式 N*N x N）----
        auto lutSrvGpu = m_srvHeap->GetGpuHandle(m_ssaoWhiteSrvIndex);
        f32  lutSize   = 0.0f;
        if (ppApplied.enabled && ppApplied.lutOn && !ppApplied.lutPath.empty() && m_resourceManager)
        {
            const std::string lutAbs = PathResolver::AssetsDir() + ppApplied.lutPath;
            if (Texture* lut = m_resourceManager->GetOrLoadTexture(
                    PathResolver::Utf8ToWide(lutAbs), nativeCmdList, /*srgb=*/false))
            {
                if (lut->GetHeight() >= 2 &&
                    lut->GetWidth() == lut->GetHeight() * lut->GetHeight())
                {
                    lutSrvGpu = m_srvHeap->GetGpuHandle(lut->GetSrvIndex());
                    lutSize   = static_cast<f32>(lut->GetHeight());
                }
            }
        }

        postStage(Stage::PostPreUber, curSceneSrv, nullptr, needDepthSrv, depthSrvGpu);

        // ---- 最終(uber)パス: バックバッファへ ----
        // ★スクリーンシェーダーがある回だけ、ここの出力先を中間 RT へ差し替える
        //   （中間 RT はバックバッファと同じ寸法・同じビューポートで描くので、
        //     後段はピクセル位置がそのまま一致する）。
        constexpr float bbClear[4] = {0.05f, 0.05f, 0.06f, 1.0f};
        m_commandList->ClearRenderTarget(rtv, bbClear);   // 表示矩形の外（ImGui の下地）は常に塗る
        D3D12_CPU_DESCRIPTOR_HANDLE postRtv = rtv;
        if (useScreenShader)
        {
            m_screenShaderRT->Transition(*m_commandList, D3D12_RESOURCE_STATE_RENDER_TARGET);
            postRtv = m_screenShaderRT->GetRtv();
            m_commandList->ClearRenderTarget(postRtv, bbClear);
        }
        // Q2: オフスクリーン撮影のフレームは、uber の出力先を専用の LDR RT（撮影解像度）へ差し替える。
        //     バックバッファは上で通常どおり遷移・クリア済み（ImGui の下地）で、撮影には写らない。
        if (OffscreenCaptureFrame())
        {
            m_offscreenOutRT->Transition(*m_commandList, D3D12_RESOURCE_STATE_RENDER_TARGET);
            postRtv = m_offscreenOutRT->GetRtv();
        }
        nativeCmdList->OMSetRenderTargets(1, &postRtv, FALSE, nullptr);  // 深度なし
        m_commandList->SetViewportAndScissor(vpLeft, vpTop, vpW, vpH);

        const auto whiteDummy = m_srvHeap->GetGpuHandle(m_ssaoWhiteSrvIndex);
        PostProcess::Inputs pin{};
        pin.sceneSrv     = curSceneSrv;
        pin.bloomSrv     = bloomSrvGpu;
        pin.lutSrv       = lutSrvGpu;
        pin.godraysSrv   = grReady ? m_srvHeap->GetGpuHandle(godraysSrv) : whiteDummy;
        pin.flareSrv     = lfReady ? m_srvHeap->GetGpuHandle(flareSrv)   : whiteDummy;
        pin.distortSrv   = (particleDistortDrawn && m_distortRT)
                         ? m_srvHeap->GetGpuHandle(m_distortRT->GetSrvIndex()) : whiteDummy;
        pin.lutSize      = lutSize;
        pin.exposureVA   = exposureVA;
        pin.bloomReady   = bloomReady;
        pin.godraysReady = grReady;
        pin.flareReady   = lfReady;
        pin.distortReady = particleDistortDrawn;

        // ★ここが唯一の「レンダー解像度 → 表示解像度」の橋渡し。ビューポートが表示矩形で、
        //   シーン RT の全面をサンプルする＝renderScale < 1 なら自動的にバイリニア拡大になる。
        postGpuBegin(GpuTimer::Uber);
        m_postProcess->Apply(nativeCmdList, pin, ppApplied,
            1.0f / postW, 1.0f / postH, totalTime, frameIndex);
        postGpuEnd(GpuTimer::Uber);

        // ---- 画面全体のカスタムシェーダー（中間 RT → バックバッファ）----
        if (useScreenShader)
        {
            m_screenShaderRT->Transition(*m_commandList, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            nativeCmdList->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
            m_commandList->SetViewportAndScissor(vpLeft, vpTop, vpW, vpH);

            const f32 rtW = static_cast<f32>(m_screenShaderRT->GetWidth());
            const f32 rtH = static_cast<f32>(m_screenShaderRT->GetHeight());
            ScreenShaderPass::Constants sc{};
            sc.resolution[0] = static_cast<f32>(vpW);
            sc.resolution[1] = static_cast<f32>(vpH);
            sc.resolution[2] = (vpW > 0) ? 1.0f / static_cast<f32>(vpW) : 0.0f;
            sc.resolution[3] = (vpH > 0) ? 1.0f / static_cast<f32>(vpH) : 0.0f;
            sc.timeParams[0] = totalTime;
            sc.timeParams[1] = m_gameClock.GetDeltaTime();
            sc.timeParams[2] = (vpH > 0) ? static_cast<f32>(vpW) / static_cast<f32>(vpH) : 1.0f;
            sc.timeParams[3] = static_cast<f32>(frameIndex);
            sc.params[0] = screenShaderParams.x; sc.params[1] = screenShaderParams.y;
            sc.params[2] = screenShaderParams.z; sc.params[3] = screenShaderParams.w;
            sc.cameraParams[0] = screenCamNear;  sc.cameraParams[1] = screenCamFar;
            sc.cameraParams[2] = screenCamFov;   sc.cameraParams[3] = screenCamOrtho ? 1.0f : 0.0f;
            // 中間 RT はウィンドウ全面で、絵は表示矩形にしか入っていない。
            // uv(0..1) → テクセルの写像を CB で渡し、雛形の SampleScreen() が内部で掛ける。
            sc.uvOffsetScale[0] = (rtW > 0.0f) ? static_cast<f32>(vpLeft) / rtW : 0.0f;
            sc.uvOffsetScale[1] = (rtH > 0.0f) ? static_cast<f32>(vpTop)  / rtH : 0.0f;
            sc.uvOffsetScale[2] = (rtW > 0.0f) ? static_cast<f32>(vpW)    / rtW : 1.0f;
            sc.uvOffsetScale[3] = (rtH > 0.0f) ? static_cast<f32>(vpH)    / rtH : 1.0f;

            const auto colorSrv = m_srvHeap->GetGpuHandle(m_screenShaderRT->GetSrvIndex());
            const auto dSrv = screenShaderWantsDepth ? depthSrvGpu
                                                     : m_srvHeap->GetGpuHandle(m_ssaoWhiteSrvIndex);
            m_screenShaderPass->Apply(nativeCmdList, screenPso, colorSrv, dSrv, sc);
        }

        // uber（と画面全体のカスタムシェーダー）の後。出力先は、画面全体のカスタムシェーダーがあればバックバッファ、
        // 無くてオフスクリーン撮影のフレームなら撮影用 RT（uber の出力先と同じ）、それ以外はバックバッファ。
        if (m_features && !m_features->Empty(Stage::PostPostUber))
        {
            PostOut po{backBuffer, rtv, m_window->GetWidth(), m_window->GetHeight()};
            if (!useScreenShader && OffscreenCaptureFrame() && m_offscreenOutRT)
                po = PostOut{m_offscreenOutRT->GetResource(), m_offscreenOutRT->GetRtv(),
                             m_offscreenOutRT->GetWidth(), m_offscreenOutRT->GetHeight()};
            postStage(Stage::PostPostUber, {}, &po, false, {});
        }

        // ---- 速度バッファのデバッグ可視化（ポスト後のバックバッファを上書き）----
        // 静止時に全面が均一な (0.5,0.5,0.5) グレーになるのが「ジッタが正しく除去されている」証拠。
        if (taaActive && taaCfg.debugVelocity && m_taaPass)
        {
            const u32 velSrv = m_taaPass->GetVelocitySrvIndex();
            if (velSrv != DescriptorHeap::kInvalidIndex)
            {
                nativeCmdList->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
                m_taaPass->DrawVelocityDebug(*m_commandList, m_srvHeap->GetGpuHandle(velSrv),
                    vpLeft, vpTop, vpW, vpH, /*scale*/ 20.0f);
            }
        }

        // 次フレームのモーションブラー用に今フレームの viewProj を保存
        XMStoreFloat4x4(&m_prevViewProj, camVP);   // ジッタなし（従来より正確になる）
        m_prevViewProjValid = true;
        // 速度バッファ/TAA 用に「ジッタなし」viewProj と frameIndex を保存する。
        // frameIndex は SkinningBuffer の前フレームスロットを指すため
        //（GetCurrentBackBufferIndex() の巡回順は DXGI 仕様上保証されないので明示記録）。
        XMStoreFloat4x4(&m_prevViewProjNoJitter, camVP);
        m_prevViewProjNJValid = true;
        m_prevFrameIndex      = frameIndex;
        m_prevFrameIndexValid = true;
    }

    outBackBuffer = backBuffer;
    outRtv        = rtv;
}

// ---------------------------------------------------------------------------
// b1 のシーン側（太陽 / CSM / DDGI / スポット影行列 / IBL / 法線フィルタ）を書く。
// フレームで 1 回＝主ビューの仕事。副ビューは主ビューの b1 を写してから視点に依る値だけ書き直す。
// ★DDGI の t22/t23 はクラスタの SRV テーブルの中なので、ここでディスクリプタも書き直す（CPU だけ）。
// ---------------------------------------------------------------------------
void Application::FillSceneFrameConstants(FrameConstants& fc, const RenderFrameContext& frame)
{
    using namespace DirectX;
    const u32 frameIndex = frame.frameIndex;

    fc.lightDir = frame.lightDirF3;
    fc.time = frame.totalTime;
    fc.lightColor = frame.lightColorF3;
    fc.ambientStrength = frame.lightAmbient;
    // 編集用の照らし込み（Shift+F2 / 表示メニュー）。シーンの環境光へ「下限」として被せるだけなので、
    // 元から明るいシーンでは何も起きない。加えて、エディタのシーンビューの描画だけ周辺減光/グレイン等を外して
    // 露出を上げる（ポスト側。ApplyEditorFillToPost）。★Editor モード限定＝ゲームの絵は絶対に変わらないし、
    // DirectionalLight.ambient もポスト設定自体も触っていないのでシーンにも保存されない。
    if (m_engineMode == EngineMode::Editor && m_editorCtx && m_editorCtx->viewportFill > 0.0f)
        fc.ambientStrength = (std::max)(fc.ambientStrength, m_editorCtx->viewportFill);
    // CSM: カスケード行列（HLSL は列優先 mul(row,mat) なので転置して格納）
    for (u32 i = 0; i < kNumCascades; ++i)
        XMStoreFloat4x4(&fc.cascadeViewProj[i],
            XMMatrixTranspose(XMLoadFloat4x4(&m_cascadeViewProj[i])));
    fc.cascadeSplitsView = {m_cascadeSplitsView[0], m_cascadeSplitsView[1],
                            m_cascadeSplitsView[2], m_cascadeSplitsView[3]};
    fc.shadowParams = {1.0f / static_cast<f32>(m_shadowMapSize), m_shadowDepthBias,
                       m_cascadeBlendBand, m_showCascadeDebug ? 1.0f : 0.0f};

    // ===== DDGI: フォワード PS へのバインド（計画09 Step 6 / 段階1）=====
    // ★プローブ更新（TLAS 直後）はもう終わっているので、ここでは「今フレーム読めるか」
    //   だけを見る。読めないなら 1x1 黒ダミーで t22 を埋めて ddgiOrigin.w=0 にする
    //   ＝ PS は 1 テクセルも読まず、絵は DDGI 導入前とビット一致する。
    {
        const DdgiSettings& ddgiCfg = m_scene->GetDdgiSettings();
        // ★MatchesGrid: 格子の大きさが変わった最初のフレームは、旧アトラスを指したまま b1 / t22 を書いてしまい、
        //   直後の DdgiVolume::Update が旧アトラスを作り直す＝同じフレームの PS が解放済みを読む（TDR の原因 3）。
        //   対応していない間は読まない（1 フレームだけ DDGI 無し）。
        const bool ddgiActive = m_ddgi && ddgiCfg.enabled && ddgiCfg.intensity > 0.0f
                             && m_ddgi->GetIrradianceSrvIndex() != DescriptorHeap::kInvalidIndex
                             && m_ddgi->MatchesGrid(ddgiCfg);
        // GI モード New は DDGI が実際に使える間だけ（DDGI が無いときは IBL のまま）。
        const bool giNewActive = ddgiActive && m_ddgi->SupportsGiNew()
                              && m_scene->GetGiSettings().mode == GiMode::New;

        // t22 は slot11 テーブルの中（＝専用 SRV index では届かない）。毎フレーム書き直す。
        // ディスクリプタ 1 本の CreateSRV は数百 ns なので、変化検出を持つより安い。
        // ★BeginFrame がこのフレームの GPU 完了を待っているので、いま書いて安全。
        if (Sub<LightingState>().clusteredLighting && Sub<LightingState>().clusteredLighting->IsReady() && m_srvHeap)
        {
            const u32 block = Sub<LightingState>().clusteredLighting->GetSrvTableIndex(frameIndex);
            if (block != DescriptorHeap::kInvalidIndex)
            {
                const auto dst = m_srvHeap->GetCpuHandle(
                    block + ClusteredLightCulling::kDdgiSrvOffset);
                const bool wrote = ddgiActive
                                && m_ddgi->WriteIrradianceSrv(*m_graphicsDevice, dst);
                if (!wrote && m_ssBlackTex)
                    m_ssBlackTex->CreateSRV(*m_graphicsDevice, dst);   // 1x1 黒 RGBA16F

                // t23: 距離モーメント（段階2 の Chebyshev 可視性）。同じ扱い。
                const auto dstDist = m_srvHeap->GetCpuHandle(
                    block + ClusteredLightCulling::kDdgiDistSrvOffset);
                const bool wroteDist = ddgiActive
                                    && m_ddgi->WriteDistanceSrv(*m_graphicsDevice, dstDist);
                if (!wroteDist && m_ssBlackTex)
                    m_ssBlackTex->CreateSRV(*m_graphicsDevice, dstDist);

                // t30: プローブデータ（GI モード New の再配置オフセット + 状態）。同じ扱い。
                const auto dstPd = m_srvHeap->GetCpuHandle(
                    block + ClusteredLightCulling::kDdgiProbeSrvOffset);
                const bool wrotePd = ddgiActive
                                  && m_ddgi->WriteProbeDataSrv(*m_graphicsDevice, dstPd);
                if (!wrotePd && m_ssBlackTex)
                    m_ssBlackTex->CreateSRV(*m_graphicsDevice, dstPd);
            }
        }

        if (ddgiActive)
        {
            // .w は「読むか」の 1/0 だけ。★intensity は BlendCS がアトラスへ書く時点で
            //   既に掛かっているので、ここで渡すと 2 乗になる（実機で踏んだ）。
            //   その代わり intensity の変更は hysteresis ぶんかけて絵に効く。
            if (giNewActive)
            {
                // GI モード New: 窓はカメラに追従する（PlanFrame の結果）。固定ボリュームはカスケード 1・scroll 0。
                const DdgiVolume::SampleParams sp = m_ddgi->GetSampleParams(ddgiCfg);
                fc.ddgiOrigin = sp.origin0; fc.ddgiSpacing = sp.spacing0; fc.ddgiCounts = sp.counts;
                fc.ddgiC1 = sp.c1; fc.ddgiScroll0 = sp.scroll0; fc.ddgiScroll1 = sp.scroll1;
                fc.ddgiC2 = sp.c2; fc.ddgiC3 = sp.c3; fc.ddgiScroll2 = sp.scroll2; fc.ddgiScroll3 = sp.scroll3;
            }
            else
            {
                fc.ddgiOrigin  = {ddgiCfg.originX, ddgiCfg.originY, ddgiCfg.originZ, 1.0f};
                fc.ddgiSpacing = {ddgiCfg.spacing, ddgiCfg.spacing, ddgiCfg.spacing,
                                  (std::max)(ddgiCfg.normalBias, 0.0f)};
                fc.ddgiCounts  = {static_cast<f32>(ddgiCfg.probeCountX),
                                  static_cast<f32>(ddgiCfg.probeCountY),
                                  static_cast<f32>(ddgiCfg.probeCountZ), 0.0f};
            }
        }
        else
        {
            fc.ddgiOrigin = fc.ddgiSpacing = fc.ddgiCounts = {0.0f, 0.0f, 0.0f, 0.0f};
        }
        // GI モード（giParams.x=0 なら Legacy＝シェーダは従来経路。バイアスはプローブ更新と同じ式）。
        fc.giParams  = {0.0f, 0.0f, 0.0f, 0.0f};
        fc.giParams2 = {0.0f, 0.0f, 0.0f, 0.0f};
        if (giNewActive)
            fc.giParams2 = {(m_giDebugStage & 8u) ? 1.0f : 0.0f,
                            static_cast<f32>((m_giDebugStage >> 5) & 7u),   // 検証用: 項を 1 つだけ出す（ForwardShade.hlsli）
                            0.0f,
                            // 物理ライティング単位: DDGI の内部単位 → シーンの単位へ戻す倍率（従来単位は 1）
                            (m_lightingUnitsApplied == 1) ? 1.0f / atmosphere::kClassicUnitScale : 1.0f};   // 検証用: プローブ状態の可視化
        if (giNewActive)
            fc.giParams = {1.0f,
                           DdgiVolume::kViewBiasRatio   * fc.ddgiSpacing.x,
                           DdgiVolume::kNormalBiasRatio * fc.ddgiSpacing.x,
                           1.0f};
        m_ddgiActiveThisFrame = ddgiActive;
    }

    // スポット影行列（HLSL は列優先 mul(row,mat) なので転置して格納。影の段で割り当てたスロット分だけ埋める）
    for (u32 i = 0; i < kMaxShadowSpot; ++i)
        XMStoreFloat4x4(&fc.spotShadowMatrix[i],
            i < m_numSpotShadowSlots ? XMMatrixTranspose(XMLoadFloat4x4(&m_spotShadowViewProj[i])) : XMMatrixIdentity());

    // 反射プローブ（b1 の予約 16B + プローブ情報 / テーブルの t33,t34）。プローブが 0 個なら .x=0 ＝ フォワードは何も読まない。
    FillReflectionProbeFrame(&fc._clusterReserved[34], frameIndex);

    // IBL 制御
    fc.iblIntensity    = m_iblReady ? m_iblIntensity : 0.0f;
    fc.maxPrefilterMip = m_iblBaker ? m_iblBaker->GetMaxPrefilterMip() : 4.0f;
    fc.hasIBL          = (m_iblReady && m_iblBaker && m_iblBaker->HasEnvironment()) ? 1u : 0u;
    fc.skyboxIntensity = m_skyboxIntensity;

    // 法線マップフィルタリング（分散→ラフネス / 平均法線の復元）。強さ 0 でシェーダは恒等。
    {
        const NormalFilterSettings nf = m_scene ? m_scene->GetNormalFilterSettings()
                                                : NormalFilterSettings{};
        fc.normalFilterParams = XMFLOAT3(
            nf.enabled ? (std::max)(nf.strength, 0.0f) : 0.0f,
            (std::max)(nf.varianceClamp, 0.0f),
            (std::max)(nf.geometricBlend, 0.0f));
    }

    // 材質シェーディング: マルチスキャッタのエネルギー補償（_clusterReserved[9].x = 1 で無効。0 埋めの既定は有効）。
    //   ★BRDF LUT（t7）が焼けていないときは必ず無効にする（未初期化の LUT の E で割ると金属が飛ぶ）。
    {
        const bool lutOk = m_iblReady && m_iblBaker && m_iblBaker->IsBrdfLutReady();
        const bool msOn  = m_scene ? m_scene->GetShadingSettings().multiScatter : true;
        fc._clusterReserved[9] = {(msOn && lutOk) ? 0.0f : 1.0f, 0.0f, 0.0f, 0.0f};
    }

    // UNO_SHADING_V2（W1-C5）: マイクロシャドウ / 地平線 / GTSO のフラグと強さ。shadingRevision != 2 は x = 0（全機能 OFF）。
    //   W1-C6: Epic の動的 CSM のビット（受光側の法線オフセット / Gather PCSS）も x へ足し、w に法線オフセットの係数とフィルタタップ数を詰める。
    //   V1 の .cso はこの欄を読まない。
    {
        const ShadingSettings& shs = m_scene ? m_scene->GetShadingSettings() : ShadingSettings{};
        const ShadowPcssSettings& pcs = m_scene ? m_scene->GetShadowPcssSettings() : ShadowPcssSettings{};
        const shadingv2::SlotValue v2 = shadingv2::PackSlot(shs);
        DirectX::XMFLOAT4& slot = Pf(fc, PfSlot::ShadingV2);
        slot.x = std::bit_cast<float>(shadingv2::PackFlags(shs, pcs));
        slot.y = v2.y; slot.z = v2.z;
        const bool epicRecv = (shs.shadingRevision == 2) && pcs.epicDynamicCsm;
        slot.w = epicRecv ? std::bit_cast<float>(epiccsm::PackReceiver(pcs.receiverNormalOffsetBase, pcs.receiverNormalOffsetSlope, pcs.gatherFilterTaps)) : 0.0f;
        // W2-C9 / MH-2: BRDF v2 のフラグと太陽の円盤（PfSlot::ShadingV2b。x = θs[rad] / y = sin θs / z = フラグ（asuint）。V1 は読まない）。
        //   LUT v2 が焼けていなければ bit0 / bit2 を立てない（IBL のテーブルを張る側 = UsesLutV2 と同じ判定）。
        {
            DirectX::XMFLOAT4& b2 = Pf(fc, PfSlot::ShadingV2b);
            b2 = {0.0f, 0.0f, 0.0f, 0.0f};
            if (shs.shadingRevision == 2)
            {
                const bool lutV2 = AppAccess::LutV2Usable(*this);   // テーブルを張る側（fwd.iblTable）と同じ判定
                const std::uint32_t bf = shadingv2::PackBrdfFlags(shs, lutV2);
                b2.z = std::bit_cast<float>(bf);
                if (m_scene && (bf & shadingv2::kBrdfSunDisk) != 0u)
                {
                    if (const SunDisk* sd = FindSunDisk(m_scene->GetRegistry()))
                    {
                        const float th = sd->HalfAngleRad();
                        b2.x = th;
                        b2.y = std::sin(th);
                    }
                }
            }
        }
        // W2-C6: High の静的層（staticCacheMode=2）を主の影として読む。枠は PfSlot::CsmStaticMat..CsmStaticInfo。無効なフレームは info 枠を 0 にする（シェーダは読まない）。
        {
            DirectX::XMFLOAT4& w1 = Pf(fc, PfSlot::CsmStaticWrap1);
            DirectX::XMFLOAT4& inf = Pf(fc, PfSlot::CsmStaticInfo);
            w1 = {}; inf = {};
            const CsmStaticCache* const sc = (m_backendExt && m_backendExt->csmCache) ? m_backendExt->csmCache.get() : nullptr;
            const CsmStaticView* const sv = sc ? sc->View() : nullptr;
            const bool sceneV2 = m_backendExt && m_backendExt->epicCsm.active && AppAccess::EpicCsmSceneV2();
            if (sv && sv->viewProj && sc->ZSpan() > 0.0f && m_scene && m_scene->GetShadowsEnabled() && !m_shadowMapDirty &&
                epiccsm::StaticLayerReceives(epicRecv && sceneV2, pcs.staticCacheMode, sc->Mode(), sc->Created()))
            {
                const u32 mask = sc->ValidMask();
                for (u32 c = 0; c < csmcache::kCascades; ++c)
                {
                    const DirectX::XMFLOAT4X4& m = sv->viewProj[c];
                    Pf(fc, static_cast<PfSlot>(static_cast<u32>(PfSlot::CsmStaticMat) + 3 * c + 0)) = {m._11, m._21, m._31, m._41};
                    Pf(fc, static_cast<PfSlot>(static_cast<u32>(PfSlot::CsmStaticMat) + 3 * c + 1)) = {m._12, m._22, m._32, m._42};
                    Pf(fc, static_cast<PfSlot>(static_cast<u32>(PfSlot::CsmStaticMat) + 3 * c + 2)) = {m._13, m._23, m._33, m._43};
                }
                const DirectX::XMFLOAT4* wr = sc->WrapOffsets();
                Pf(fc, PfSlot::CsmStaticWrap0) = {wr[0].x, wr[0].y, wr[1].x, wr[1].y};
                w1 = {wr[2].x, wr[2].y, std::bit_cast<float>(epiccsm::PackStaticInfo(mask, pcs.receiverPlaneBias)), static_cast<f32>(sc->Res())};
                inf = {epiccsm::StaticTexelRatio(static_cast<f32>(m_shadowMapSize), static_cast<f32>(sc->Res()), csmcache::kWindowMargin), sc->ZSpan(), 0.0f, 0.0f};
            }
        }
        // 各カスケードの 1 テクセルが何 m か（受光側の法線オフセット用。V1 は読まない）
        DirectX::XMFLOAT4& tx = Pf(fc, PfSlot::CsmTexel);
        const f32 invSize = 2.0f / static_cast<f32>((std::max)(m_shadowMapSize, 1u));
        tx = {m_cascadeRadius[0] * invSize, m_cascadeRadius[1] * invSize, m_cascadeRadius[2] * invSize, m_cascadeRadius[3] * invSize};
    }
    // 植生 F1: 風のフレーム共通値を予約領域 [0..1] へ（FoliageLayer があるときだけ書く。他の誰も読まない領域）
    FoliageFillFrameConstants(fc._clusterReserved);
}

// ---------------------------------------------------------------------------
// ライト（点光源 → スポット → パーティクル発光の順）とデカールを ECS から集める。
// Sub<LightingState>().clusterLights / Sub<LightingState>().decalEntries / Sub<LightingState>().decalGpu と fc の灯数（統計用）を書く。
// フレームで 1 回＝主ビューの仕事（副ビューは主ビューの結果を読む）。GPU 命令は積まない。
// 影スロット（m_*ShadowEntity）は影の段で確定済みであること（shadowIndex の突き合わせに使う）。
// ---------------------------------------------------------------------------
void Application::CollectLightsAndDecals(FrameConstants& fc)
{
    using namespace DirectX;
    using ClusterLightGPU = ClusteredLightCulling::LightGPU;

    Sub<LightingState>().clusterLights.clear();
    Sub<LightingState>().clusterLights.reserve(64);
    fc.numPointLights = 0;
    fc.numSpotLights  = 0;
    m_lightsDroppedPoint = 0;
    m_lightsDroppedSpot  = 0;

    // PointLight を ECS から収集
    {
        auto& reg = m_scene->GetRegistry();
        auto plView = reg.view<const dx12e::PointLight, const Transform>();
        for (auto [e, pl, tf] : plView.each())
        {
            if (eflags::IsDisabled(reg, e)) continue;   // [I] 無効（インスペクタの「有効」OFF）のライトは寄与しない
            // 効かないライト（明るさ 0 / range 0 以下）は配列にも上限の数にも入れない（renderer/LightBudget.h）。
            if (!lightbudget::IsLightEffective(pl.color.x, pl.color.y, pl.color.z, pl.intensity, pl.range)) continue;
            if (Sub<LightingState>().clusterLights.size() >= ClusteredLightCulling::kMaxSceneLights) { ++m_lightsDroppedPoint; continue; }   // 上限超過: 数だけ数えて警告へ
            ClusterLightGPU pld{};
            XMMATRIX world = (tf.parent != entt::null)
                ? ComputeWorldMatrix(reg, e) : tf.GetWorldMatrix();
            XMStoreFloat3(&pld.position, world.r[3]);
            pld.range = pl.range;
            pld.color = {pl.color.x * pl.intensity,
                         pl.color.y * pl.intensity,
                         pl.color.z * pl.intensity};
            pld.type      = 0.0f;   // point
            pld.direction = {0.0f, 0.0f, 1.0f};
            pld.cosOuter  = -1.0f;
            pld.cosInner  = 1.0f;
            pld.sinOuter  = 0.0f;
            pld.sourceRadius = pl.sourceRadius;   // Q2: 物理ライティング単位の .cso だけが読む（従来 .cso では未使用の padding）
            pld.cookieIndex = -1.0f; pld.iesIndex = -1.0f; pld.cookieStrength = 0.0f; pld.cookieTanOuter = 0.0f; pld.axisRight = {1.0f, 0.0f, 0.0f};
            pld.contactChannel = -1.0f;
            for (u32 ci = 0; ci < m_contactLocalCount; ++ci)
                if (m_contactLocalEntity[ci] == e) { pld.contactChannel = static_cast<f32>(ci + 1); break; }

            // 影スロット割当（上で計算済みの m_pointShadowEntity[]）と突合
            pld.shadowIndex = -1.0f;
            for (u32 si = 0; si < m_numPointShadowSlots; ++si)
            {
                if (m_pointShadowEntity[si] == e && m_pointShadowCache[si].valid)
                { pld.shadowIndex = static_cast<f32>(si); break; }
            }

            Sub<LightingState>().clusterLights.push_back(pld);
            fc.numPointLights++;
        }
    }

    // SpotLight を ECS から収集（位置=Transform、軸=direction、内外コーン角を cos へ）
    {
        auto& reg = m_scene->GetRegistry();
        auto slView = reg.view<const dx12e::SpotLight, const Transform>();
        for (auto [e, sl, tf] : slView.each())
        {
            if (eflags::IsDisabled(reg, e)) continue;   // [I] 無効（インスペクタの「有効」OFF）のライトは寄与しない
            if (!lightbudget::IsLightEffective(sl.color.x, sl.color.y, sl.color.z, sl.intensity, sl.range)) continue;
            if (Sub<LightingState>().clusterLights.size() >= ClusteredLightCulling::kMaxSceneLights) { ++m_lightsDroppedSpot; continue; }
            ClusterLightGPU sld{};
            XMMATRIX world = (tf.parent != entt::null)
                ? ComputeWorldMatrix(reg, e) : tf.GetWorldMatrix();
            XMStoreFloat3(&sld.position, world.r[3]);
            sld.range = sl.range;
            sld.type  = 1.0f;   // spot

            XMVECTOR dir = XMVector3Normalize(XMLoadFloat3(&sl.direction));
            XMStoreFloat3(&sld.direction, dir);

            // outer >= inner を保証してから cos 化（cos は単調減少なので inner の cos の方が大きい）
            float outerDeg = (std::max)(sl.outerConeDeg, sl.innerConeDeg);
            sld.cosInner = std::cos(XMConvertToRadians(sl.innerConeDeg));
            sld.cosOuter = std::cos(XMConvertToRadians(outerDeg));
            // 円錐カリング用の sin（GPU で acos を回さないよう CPU で 1 回だけ）
            sld.sinOuter = std::sqrt((std::max)(0.0f, 1.0f - sld.cosOuter * sld.cosOuter));

            sld.color = {sl.color.x * sl.intensity,
                         sl.color.y * sl.intensity,
                         sl.color.z * sl.intensity};
            sld.sourceRadius = sl.sourceRadius;   // Q2: 同上

            // クッキー / IES（LightCookieSystem のスライス / 行。無い・読めない・満杯は -1）
            sld.cookieIndex = -1.0f; sld.iesIndex = -1.0f; sld.cookieStrength = 0.0f;
            sld.cookieTanOuter = std::tan(XMConvertToRadians((std::min)(outerDeg, 89.0f)));
            if (Sub<LightingState>().lightCookies)
            {
                const int ck = Sub<LightingState>().lightCookies->CookieSlot(sl.cookiePath);
                const int ie = Sub<LightingState>().lightCookies->IesSlot(sl.iesPath);
                if (ck >= 0) { sld.cookieIndex = static_cast<f32>(ck); sld.cookieStrength = std::clamp(sl.cookieStrength, 0.0f, 1.0f); }
                if (ie >= 0) sld.iesIndex = static_cast<f32>(ie);
            }
            // クッキーの横軸 = Transform の X 軸を direction に直交化し、軸まわりに cookieRotationDeg 回す。
            {
                XMVECTOR right = XMVector3Normalize(world.r[0]);
                right = XMVectorSubtract(right, XMVectorScale(dir, XMVectorGetX(XMVector3Dot(right, dir))));
                if (XMVectorGetX(XMVector3LengthSq(right)) < 1.0e-6f)
                {
                    const XMVECTOR helper = (std::fabs(XMVectorGetY(dir)) < 0.99f) ? XMVectorSet(0, 1, 0, 0) : XMVectorSet(1, 0, 0, 0);
                    right = XMVector3Cross(helper, dir);
                }
                right = XMVector3Normalize(right);
                if (sl.cookieRotationDeg != 0.0f)
                    right = XMVector3Rotate(right, XMQuaternionRotationAxis(dir, XMConvertToRadians(sl.cookieRotationDeg)));
                XMStoreFloat3(&sld.axisRight, right);
            }
            sld.contactChannel = -1.0f;
            for (u32 ci = 0; ci < m_contactLocalCount; ++ci)
                if (m_contactLocalEntity[ci] == e) { sld.contactChannel = static_cast<f32>(ci + 1); break; }

            // 影スロット割当（上で計算済みの m_spotShadowEntity[]）と突合
            sld.shadowIndex = -1.0f;
            for (u32 si = 0; si < m_numSpotShadowSlots; ++si)
            {
                if (m_spotShadowEntity[si] == e) { sld.shadowIndex = static_cast<f32>(si); break; }
            }

            Sub<LightingState>().clusterLights.push_back(sld);
            fc.numSpotLights++;
        }
    }

    // W3-C4 / LS-06: 面光源（AreaLight）。V2 の PSO が全部載っているシーンは type 2/3/4（LTC。上限 maxLtcLights 灯、超えた灯は代表点）、
    // それ以外（V1 のシーン、mode=1、表が読めない）は中心のスポットへ縮退して送る（V1 の .cso は type 2 以上を知らない）。
    // AreaLight が 1 つも無いシーンは何も足さない（ライト列も統計も従来のまま）。
    Sub<LightingState>().areaLightsTotal = Sub<LightingState>().areaLightsLtc = 0;
    Sub<LightingState>().areaLightsRepPoint = Sub<LightingState>().areaLightsV1Fallback = 0;
    {
        auto& reg = m_scene->GetRegistry();
        auto alView = reg.view<const dx12e::AreaLight, const Transform>();
        const auto& shd = m_scene->GetShadingSettings();
        const bool v2Area = AppAccess::AreaLightsV2Ready(*this);
        const bool tableOk = Sub<LightingState>().ltcTables && Sub<LightingState>().ltcTables->IsReady()
                          && Sub<LightingState>().ltcTableWritten;   // 表は SyncLightCookies が先に作る（無ければ代表点）
        const u32  maxLtc  = shd.maxLtcLights ? shd.maxLtcLights : 16u;
        const bool wantLtc = v2Area && shd.areaLightsMode == 0 && tableOk;
        for (auto [e, al, tf] : alView.each())
        {
            if (eflags::IsDisabled(reg, e)) continue;
            const f32 k = al.Intensity();
            if (!lightbudget::IsLightEffective(al.color.x, al.color.y, al.color.z, k, 1.0f)) continue;
            if (Sub<LightingState>().clusterLights.size() >= ClusteredLightCulling::kMaxSceneLights) { ++m_lightsDroppedPoint; continue; }
            const XMMATRIX world = (tf.parent != entt::null) ? ComputeWorldMatrix(reg, e) : tf.GetWorldMatrix();
            XMFLOAT3 p, xa, ya, za;
            XMStoreFloat3(&p, world.r[3]); XMStoreFloat3(&xa, world.r[0]);
            XMStoreFloat3(&ya, world.r[1]); XMStoreFloat3(&za, world.r[2]);
            const arealight::Basis basis = arealight::MakeBasis(p, xa, ya, za);
            ++Sub<LightingState>().areaLightsTotal;
            ClusterLightGPU g{};
            if (wantLtc && Sub<LightingState>().areaLightsLtc < maxLtc)
            {
                g = arealight::PackAreaLight(al, basis);
                ++Sub<LightingState>().areaLightsLtc;
            }
            else
            {
                g = arealight::PackAreaLightAsSpotV1(al, basis);
                if (v2Area) ++Sub<LightingState>().areaLightsRepPoint; else ++Sub<LightingState>().areaLightsV1Fallback;
            }
            Sub<LightingState>().clusterLights.push_back(g);
            fc.numPointLights++;
        }
    }

    // パーティクルライト: light=true の明るい粒子上位を空き枠へ注ぐ
    // （炎や魔法が実際に周囲を照らす。シーン配置のライトが優先）
    if (m_particleSystem && Sub<LightingState>().clusterLights.size() < ClusteredLightCulling::kMaxSceneLights)
    {
        const u32 room = ClusteredLightCulling::kMaxSceneLights
                       - static_cast<u32>(Sub<LightingState>().clusterLights.size());
        // 粒子ライトは実用上せいぜい数十灯。1024 枠ぶんの一時配列をスタックへ積むのは
        // 無駄なので受け皿は 64 で頭打ちにする（従来は 8 だった）。
        constexpr u32 kMaxParticleLights = 64;
        ParticleSystem::LightInfo pls[kMaxParticleLights];
        const u32 want = (std::min)(room, kMaxParticleLights);
        const u32 got = m_particleSystem->CollectLights(want, pls);
        for (u32 li = 0; li < got; ++li)
        {
            ClusterLightGPU pld{};
            pld.position    = pls[li].pos;
            pld.range       = pls[li].range;
            pld.color       = pls[li].color;
            pld.type        = 0.0f;
            pld.direction   = {0.0f, 0.0f, 1.0f};
            pld.cosOuter    = -1.0f;
            pld.cosInner    = 1.0f;
            pld.sinOuter    = 0.0f;
            pld.shadowIndex = -1.0f;
            pld.cookieIndex = -1.0f; pld.iesIndex = -1.0f; pld.cookieStrength = 0.0f; pld.contactChannel = -1.0f;
            pld.cookieTanOuter = 0.0f; pld.axisRight = {1.0f, 0.0f, 0.0f};
            Sub<LightingState>().clusterLights.push_back(pld);
            fc.numPointLights++;
        }
    }

    // ===== デカールの収集（sortOrder 昇順）=====
    // ★クラスタのフォールバック経路（正射 / プレビュー / 設定 OFF）にはデカールリストが無いので、
    //   そのときは 0 個扱いにしてフォワード PS の分岐ごと切る。
    Sub<LightingState>().decalEntries.clear();
    if (Sub<LightingState>().decalSystem && Sub<LightingState>().decalSystem->IsReady())
    {
        auto& reg = m_scene->GetRegistry();
        auto dView = reg.view<const Transform, const DecalComponent>();
        for (auto [e, tf, dc] : dView.each())
        {
            if (Sub<LightingState>().decalEntries.size() >= DecalSystem::kMaxDecals) break;
            if (dc.opacity <= 0.0f) continue;

            XMMATRIX world = (tf.parent != entt::null)
                ? ComputeWorldMatrix(reg, e) : tf.GetWorldMatrix();

            LightingState::DecalEntry entry{};
            entry.sortOrder = dc.sortOrder;
            auto& d = entry.gpu;
            XMStoreFloat4x4(&d.invWorld, XMMatrixTranspose(XMMatrixInverse(nullptr, world)));
            // 投影軸 = ローカル +Y のワールド方向 / 接線 = ローカル +X のワールド方向。
            // invWorld から逆算せずここで直接送る（PS 側の逆行列計算を丸ごと省ける）。
            XMStoreFloat3(&d.axisW,    XMVector3Normalize(world.r[1]));
            XMStoreFloat3(&d.tangentW, XMVector3Normalize(world.r[0]));
            d.atlasUV        = dc.atlasUV;
            d.atlasUVNormal  = dc.atlasUVNormal;
            d.tint           = dc.tint;
            d.opacity        = dc.opacity;
            d.emissive       = dc.emissive;
            d.normalStrength = dc.normalStrength;
            d.roughness      = dc.roughness;
            d.metallic       = dc.metallic;
            // cos は CPU で 1 回だけ（GPU で acos/cos を回さない。クラスタライトの sinOuter と同じ流儀）
            const f32 fadeDeg = (std::min)((std::max)(dc.angleFadeDeg, 0.0f), 89.0f);
            d.cosAngleFade   = std::cos(XMConvertToRadians(fadeDeg));
            d.fadeEdge       = (std::max)(dc.fadeEdge, 0.001f);
            Sub<LightingState>().decalEntries.push_back(entry);
        }
        std::stable_sort(Sub<LightingState>().decalEntries.begin(), Sub<LightingState>().decalEntries.end(),
                         [](const LightingState::DecalEntry& a, const LightingState::DecalEntry& b) { return a.sortOrder < b.sortOrder; });
        Sub<LightingState>().decalGpu.clear();
        Sub<LightingState>().decalGpu.reserve(Sub<LightingState>().decalEntries.size());
        for (const auto& en : Sub<LightingState>().decalEntries) Sub<LightingState>().decalGpu.push_back(en.gpu);
    }
}

// ---------------------------------------------------------------------------
// スポットのクッキー / IES: 要求を集計し、画像が増えたときだけ GPU テクスチャを作り直す。
// WaitIdle して専用 cmdList で作る（スカイボックスの再ベイクと同じ作法）ので 3 フレームぶんのテーブルを安全に書き換えられる。
// 増えるのは「新しい画像を割り当てた」ときだけ（インスペクタで画像を選んだ瞬間 / シーンを開いた瞬間）。
// ---------------------------------------------------------------------------
void Application::SyncLightCookies()
{
    if (!Sub<LightingState>().lightCookies || !m_scene || !Sub<LightingState>().clusteredLighting || !Sub<LightingState>().clusteredLighting->IsReady()
        || !m_graphicsDevice || !m_frameResources || !m_commandQueue || !m_srvHeap)
        return;
    // W3-C4 / LS-06: 面光源の LTC の表（t35）。V2 の PSO が載っているシーンに AreaLight が現れた最初のフレームに 1 回だけ作る
    //   （WaitIdle して専用 cmdList で作る。クッキーと同じ作法）。AreaLight の無いシーンは作らない・何も足さない。
    {
        auto& ls = Sub<LightingState>();
        if (!ls.ltcTableWritten && !(ls.ltcTables && ls.ltcTables->Failed())
            && AppAccess::AreaLightsV2Ready(*this) && !m_scene->GetRegistry().view<const dx12e::AreaLight>().empty())
        {
            if (!ls.ltcTables) ls.ltcTables = std::make_unique<LtcTables>();
            m_commandQueue->WaitIdle();
            auto* cmd = m_frameResources->BeginFrame(*m_commandQueue);
            const bool ok = ls.ltcTables->Build(*m_graphicsDevice, cmd);
            ThrowIfFailed(cmd->Close());
            m_commandQueue->ExecuteCommandList(cmd);
            m_commandQueue->WaitIdle();
            m_frameResources->EndFrame(*m_commandQueue);
            if (ok)
            {
                for (u32 f = 0; f < ClusteredLightCulling::kFrameCount; ++f)
                {
                    const u32 block = ls.clusteredLighting->GetSrvTableIndex(f);
                    if (block == DescriptorHeap::kInvalidIndex) continue;
                    ls.ltcTables->WriteSrv(*m_graphicsDevice, m_srvHeap->GetCpuHandle(block + ClusterTableOffsetOf(35)));
                }
                ls.ltcTableWritten = true;
            }
        }
    }
    {
        auto& reg = m_scene->GetRegistry();
        Sub<LightingState>().lightCookies->BeginRequests();
        for (auto [e, sl] : reg.view<const dx12e::SpotLight>().each())
        {
            (void)e;
            if (!sl.cookiePath.empty() || !sl.iesPath.empty())
                Sub<LightingState>().lightCookies->Request(sl.cookiePath, sl.iesPath);
        }
    }
    if (!Sub<LightingState>().lightCookies->NeedsRebuild()) return;

    m_commandQueue->WaitIdle();
    auto* cmd = m_frameResources->BeginFrame(*m_commandQueue);
    Sub<LightingState>().lightCookies->Rebuild(*m_graphicsDevice, cmd);
    ThrowIfFailed(cmd->Close());
    m_commandQueue->ExecuteCommandList(cmd);
    m_commandQueue->WaitIdle();
    m_frameResources->EndFrame(*m_commandQueue);
    for (u32 f = 0; f < ClusteredLightCulling::kFrameCount; ++f)
    {
        const u32 block = Sub<LightingState>().clusteredLighting->GetSrvTableIndex(f);
        if (block == DescriptorHeap::kInvalidIndex) continue;
        Sub<LightingState>().lightCookies->WriteSrvs(*m_graphicsDevice,
            m_srvHeap->GetCpuHandle(block + ClusteredLightCulling::kCookieSrvOffset),
            m_srvHeap->GetCpuHandle(block + ClusteredLightCulling::kIesSrvOffset));
    }
}

// ローカル光のコンタクトシャドウの割当: 影スロットを持つ灯を G/B/A（最大 3 灯）へ。スポット → ポイントの順。
// 影スロットは影の段で確定済みであること。on=false なら 0 灯（パスは R だけを書く）。
void Application::BuildContactLocalLights(bool on)
{
    using namespace DirectX;
    m_contactLocalCount = 0;
    for (auto& e : m_contactLocalEntity) e = entt::null;
    if (!on || !m_scene) return;
    auto& reg = m_scene->GetRegistry();
    auto add = [&](entt::entity e, f32 range)
    {
        if (m_contactLocalCount >= 3 || !reg.valid(e) || !reg.all_of<Transform>(e)) return;
        const auto& tf = reg.get<Transform>(e);
        const XMMATRIX world = (tf.parent != entt::null) ? ComputeWorldMatrix(reg, e) : tf.GetWorldMatrix();
        XMFLOAT3 p{};
        XMStoreFloat3(&p, world.r[3]);
        m_contactLocalEntity[m_contactLocalCount]   = e;
        m_contactLocalPosRange[m_contactLocalCount] = {p.x, p.y, p.z, range};
        ++m_contactLocalCount;
    };
    for (u32 si = 0; si < m_numSpotShadowSlots; ++si)
    {
        const entt::entity e = m_spotShadowEntity[si];
        if (reg.valid(e) && reg.all_of<dx12e::SpotLight>(e)) add(e, reg.get<dx12e::SpotLight>(e).range);
    }
    for (u32 si = 0; si < m_numPointShadowSlots; ++si)
    {
        const entt::entity e = m_pointShadowEntity[si];
        if (m_pointShadowCache[si].valid && reg.valid(e) && reg.all_of<dx12e::PointLight>(e))
            add(e, reg.get<dx12e::PointLight>(e).range);
    }
}

// ---------------------------------------------------------------------------
// 画面分割: 区画 2..N（Lua: scene:setSplitView で姿勢を毎フレーム渡す）。
// 主ビューの後（バックバッファは主ビューのポストで RENDER_TARGET + 全面クリア済み）・オーバーレイの前に呼ぶ。
// 各区画は専用の HDR RT / 深度 / b1 へ描き、トーンマップだけを通してバックバッファの区画へ直接出す。
// 影は主ビューが作ったものを読むだけ（kViewShadows なし）。ポスト（ブルーム / TAA 等）とパーティクルは出ない。
// ---------------------------------------------------------------------------
void Application::RenderSplitViews(RenderFrameContext& frame)
{
    using namespace DirectX;
    const u32 n = SplitScreenCount();
    if (n < 2 || !m_split || frame.rtv.ptr == 0) return;

    u32 fx = 0, fy = 0, fw = 0, fh = 0;
    GetDisplayViewport(fx, fy, fw, fh);

    for (u32 i = 1; i < n; ++i)
    {
        const SplitPose& pose = m_split->req.poses[i];
        SplitAreaGpu& g = m_split->areas[i - 1];
        if (!pose.set || !g.rt || !g.depth || !g.frameCB) continue;

        const SplitRect r = ComputeSplitRect(SplitRect{fx, fy, fw, fh}, n, i, m_split->req.layout);
        const XMVECTOR eye    = XMVectorSet(pose.pos[0], pose.pos[1], pose.pos[2], 1.0f);
        const XMVECTOR target = XMVectorSet(pose.target[0], pose.target[1], pose.target[2], 1.0f);
        const XMVECTOR dir    = XMVectorSubtract(target, eye);
        const float dirLen = XMVectorGetX(XMVector3Length(dir));
        if (!(dirLen > 1e-5f) || !std::isfinite(dirLen)) continue;   // 位置 = 注視点 / NaN は描かない
        // 真上・真下を向くと up=+Y が縮退するので +Z へ逃がす
        const bool vertical = std::fabs(XMVectorGetY(dir)) > 0.9999f * dirLen;
        const XMVECTOR up = vertical ? XMVectorSet(0, 0, 1, 0) : XMVectorSet(0, 1, 0, 0);
        const XMMATRIX view = XMMatrixLookAtLH(eye, target, up);
        const f32 aspect = static_cast<f32>(r.w) / static_cast<f32>(r.h);
        const f32 farZ   = (std::max)(frame.camFar, 1.0f);
        const XMMATRIX proj = XMMatrixPerspectiveFovLH(XMConvertToRadians(pose.fovDeg), aspect, 0.1f, farZ);

        ViewDesc v{};
        v.name = "splitView";
        XMStoreFloat4x4(&v.view, view);
        XMStoreFloat4x4(&v.proj, proj);
        XMStoreFloat4x4(&v.viewProj, view * proj);
        v.viewProjJittered = v.viewProj;   // ジッタなし（TAA は主ビューだけ）
        v.position = XMFLOAT3(pose.pos[0], pose.pos[1], pose.pos[2]);
        v.nearZ = 0.1f;
        v.farZ  = farZ;
        v.width  = g.w;
        v.height = g.h;
        v.sceneColor    = g.rt.get();
        v.depth         = g.depth.Get();
        v.depthDsv      = g.dsv;
        v.depthSrvIndex = DescriptorHeap::kInvalidIndex;   // 深度を読む機能は無い
        v.perFrameCB    = g.frameCB.get();                 // 区画ごとに専用（共有すると先に記録した区画の描画まで巻き込む）
        v.outputToBackBuffer = true;
        v.output = nullptr;
        v.outX = r.x;  v.outY = r.y;  v.outW = r.w;  v.outH = r.h;
        v.features   = kViewSkybox | kViewWorldSprites;
        v.primary    = false;
        v.isGameView = true;
        RenderView(v, frame);
    }

    // 区画の描画で RT / ビューポートを切り替えたので、バックバッファ全体へ戻す（オーバーレイ / ImGui のため）。
    m_commandList->SetRenderTarget(frame.rtv);
    m_commandList->SetViewportAndScissor(m_window->GetWidth(), m_window->GetHeight());
}

// ---------------------------------------------------------------------------
// ポスト後のバックバッファへ重ねるもの（ImGui より前）: エディタアイコン / 2D スプライト・
// ゲーム内 UI 画像 / カメラプレビュー / 各エディタのオフスクリーンプレビュー /
// 最終画の撮影（screenshot_final）/ 知覚層の ID パス（dx12_perceive）。
// ---------------------------------------------------------------------------
void Application::RenderViewportOverlays(RenderFrameContext& frame)
{
    using namespace DirectX;
    ID3D12GraphicsCommandList* const nativeCmdList = frame.cmd;
    const u32 frameIndex = frame.frameIndex;
    const f32 totalTime  = frame.totalTime;
    const u32 vpLeft = frame.vpLeft, vpTop = frame.vpTop, vpW = frame.vpW, vpH = frame.vpH;
    const XMMATRIX camVP = XMLoadFloat4x4(&frame.camVP);
    ID3D12Resource* const             backBuffer = frame.backBuffer;
    const D3D12_CPU_DESCRIPTOR_HANDLE rtv        = frame.rtv;

    GpuMarker::Begin(nativeCmdList, m_gpuTimer.get(), GpuTimer::UI);

    // W05-25: エディタのオーバーレイのフック（ポスト後のバックバッファ。アイコンや ImGui より前）。
    if (m_features && !m_features->Empty(Stage::EditorOverlay))
    {
        StageCtx sc{};
        sc.cmd = nativeCmdList; sc.frameIndex = frameIndex; sc.primary = true;
        sc.outW = m_window->GetWidth(); sc.outH = m_window->GetHeight();
        sc.sceneColor = backBuffer; sc.sceneRtv = rtv;
        sc.descriptors = m_srvHeap.get(); sc.timer = m_gpuTimer.get();
        sc.vpLeft = vpLeft; sc.vpTop = vpTop; sc.vpW = vpW; sc.vpH = vpH;
        // W2-C1 / RQ-C1: 主ビューの view（ジッタなし）・深度・レンダー解像度。主ビューを描かなかったフレームは null / 0 のまま。
        //   深度の入口の状態は DEPTH_WRITE（RenderView の出口の契約）。機能が RequireDepth で遷移したら、出口でここが DEPTH_WRITE へ戻す。
        struct OverlayDepthOps { CommandList* cl; TrackedState* depth; };
        TrackedState overlayDepth{frame.mainDepth, D3D12_RESOURCE_STATE_DEPTH_WRITE};
        OverlayDepthOps overlayOps{m_commandList.get(), &overlayDepth};
        if (frame.mainViewValid)
        {
            sc.view      = &frame.mainView;
            sc.internalW = frame.rW; sc.internalH = frame.rH;
            if (frame.mainDepth)
            {
                sc.depth         = frame.mainDepth;
                sc.depthResState = D3D12_RESOURCE_STATE_DEPTH_WRITE;
                if (frame.mainDepthSrvIndex != 0xFFFFFFFFu && m_srvHeap) sc.depthSrv = m_srvHeap->GetGpuHandle(frame.mainDepthSrvIndex);
                sc.TransitionDepthFn = [](void* u, D3D12_RESOURCE_STATES to)
                { auto* o = static_cast<OverlayDepthOps*>(u); o->depth->Require(*o->cl, to); };
                sc.stateUser = &overlayOps;
            }
        }
        GpuMarker::Begin(nativeCmdList, m_gpuTimer.get(), GpuTimer::EditorOverlay);   // UI の内数（W05-26 で予約済みのスコープ）
        m_features->Run(Stage::EditorOverlay, sc);
        GpuMarker::End(nativeCmdList, m_gpuTimer.get(), GpuTimer::EditorOverlay);
        if (frame.mainViewValid && frame.mainDepth) overlayDepth.Require(*m_commandList, D3D12_RESOURCE_STATE_DEPTH_WRITE);
        m_commandList->SetDescriptorHeap(m_srvHeap->GetHeap());
        m_commandList->SetRenderTarget(rtv);
        m_commandList->SetViewportAndScissor(m_window->GetWidth(), m_window->GetHeight());
    }

    // ---- Editor Icon Draw（ポスト後のバックバッファへ, エディタモード + 一時停止中）----
    // ★一時停止(F1)中も描く。シーンビューを飛び回って「ゲームカメラが今どこを向いているか」を
    //   見るための機能なので、ここで切ると一時停止の意味が半分無くなる。
    const bool iconsWhilePaused = (m_engineMode == EngineMode::Playing
                                   && m_editorCtx && m_editorCtx->paused);
    // ★gizmos:false のスクショ中だけ丸ごと止める（カメラ視錐台の水色の線 / 選択枠 /
    //   ライトのハンドルがここ。選択を外しても「アクティブなカメラ」は描かれ続けるので、
    //   選択解除では消せなかったのが元の痛み）。撮り終われば自動で戻る。
    if ((m_engineMode == EngineMode::Editor || iconsWhilePaused) && !m_isGameMode
        && !McpHidingGizmos()
        && !s_editorIconsFeature   // W2-RQ-C4: EditorIconsFeature（AV A6）が登録されていれば旧アイコン描画は呼ばない
        && (!m_editorCtx || m_editorCtx->vpPrefs.showIcons))   // 帯 > 表示 > ライト・カメラのアイコン
    {
        // ★DSV は張らない。アイコンは DepthEnable=FALSE で深度テストをしないうえ、
        //   #16 でメイン深度はレンダー解像度に縮んだので、表示解像度のバックバッファへ
        //   束ねると RTV より小さい DSV になる（PSO 側も DSVFormat=UNKNOWN にしてある）。
        m_commandList->SetRenderTarget(rtv);
        m_commandList->SetViewportAndScissor(vpLeft, vpTop, vpW, vpH);

        m_editorIconRenderer->BeginFrame();
        // いまビューがそのカメラの視点のままなら（一時停止した直後など）、そのカメラ自身の視錐台は描かない。
        // 飛び回って視点が離れたら、従来どおり枠を描く（ゲームカメラの向きを外から確かめる機能）。
        entt::entity viewThroughCam = entt::null;
        if (m_engineMode == EngineMode::Playing && m_viewLockCamEntity != entt::null && m_scene->GetRegistry().valid(m_viewLockCamEntity))
        {
            const XMFLOAT3 cp = m_camera->GetPosition();
            const f32 dp = std::fabs(cp.x - m_viewLockPos.x) + std::fabs(cp.y - m_viewLockPos.y) + std::fabs(cp.z - m_viewLockPos.z);
            const f32 da = std::fabs(m_camera->GetYaw() - m_viewLockYaw) + std::fabs(m_camera->GetPitch() - m_viewLockPitch);
            if (dp < 1e-3f && da < 1e-3f) viewThroughCam = m_viewLockCamEntity;
        }
        m_editorIconRenderer->CollectFromRegistry(m_scene->GetRegistry(), *m_editorCtx, viewThroughCam);

        XMFLOAT4X4 vpIcon;
        // エディタアイコンはポスト後のバックバッファ＝TAA の対象外なのでジッタなし
        // （ジッタさせると選択アイコンだけが 1px 揺れる）。
        XMStoreFloat4x4(&vpIcon, XMMatrixTranspose(camVP));
        m_editorIconRenderer->Render(nativeCmdList, vpIcon, vpW, vpH);
    }

    // ---- 2D スプライト / ゲーム内 UI 画像（バックバッファ全面へ）----
    if (m_spriteRenderer && (m_isGameMode || m_engineMode == EngineMode::Playing))
    {
        m_spriteRenderer->BeginFrame();
        // Lua の ui:image() コマンドをテクスチャ読み込み＋サブミット
        for (const auto& c : m_uiCommands)
        {
            if (c.type != UICommand::Type::Image || c.text.empty()) continue;
            std::wstring wpath = PathResolver::Utf8ToWide(c.text);
            Texture* tex = m_resourceManager->GetOrLoadTexture(wpath, nativeCmdList);
            if (!tex) continue;
            SpriteDesc s;
            s.pos      = {c.x, c.y};
            s.size     = {c.w, c.h};
            s.color    = {c.r, c.g, c.b, c.a};
            s.srvIndex = tex->GetSrvIndex();
            m_spriteRenderer->Submit(s);
        }

        // Sprite2D(worldSpace=false): HUD として画面ピクセル座標で描く。
        // 位置は Transform の並進 x/y を「画面ピクセル中心」とみなす（ワールド側と同じく中心基準で
        // size を展開）。Transform が無ければ画面左上(0,0)中心。layer 昇順は Render 内でソート。
        if (m_scene)
        {
            auto& sreg = m_scene->GetRegistry();
            for (auto [e, sp] : sreg.view<const Sprite2D>().each())
            {
                if (sp.worldSpace || sp.texturePath.empty()) continue;
                const std::string absPath = PathResolver::AssetsDir() + sp.texturePath;
                std::wstring wpath = PathResolver::Utf8ToWide(absPath);
                Texture* tex = m_resourceManager->GetOrLoadTexture(wpath, nativeCmdList);
                if (!tex) continue;
                float cx = 0.0f, cy = 0.0f;
                if (sreg.all_of<Transform>(e))
                {
                    XMFLOAT3 wp; XMStoreFloat3(&wp, ComputeWorldMatrix(sreg, e).r[3]);
                    cx = wp.x; cy = wp.y;
                }
                SpriteDesc s;
                s.pos      = {cx - sp.size.x * 0.5f, cy - sp.size.y * 0.5f};
                s.size     = sp.size;
                s.uvMin    = sp.uvMin;
                s.uvMax    = sp.uvMax;
                // フリップブック/UVスクロール（ワールド側 DrawWorldSprites と同じ純関数を適用）
                if (sp.animFrames > 0)
                {
                    const SpriteUvRect r = ComputeFlipbookUvEx(sp.animFrames, sp.animFps, sp.animCols,
                                                               sp.animRow, sp.animRows, sp.animMode,
                                                               sp._animT);
                    s.uvMin = {r.u0, r.v0}; s.uvMax = {r.u1, r.v1};
                }
                else if (sp.scrollU != 0.0f || sp.scrollV != 0.0f)
                {
                    const SpriteUvRect r = ComputeScrollUv(sp.uvMin.x, sp.uvMin.y, sp.uvMax.x, sp.uvMax.y,
                                                           sp.scrollU, sp.scrollV, totalTime);
                    s.uvMin = {r.u0, r.v0}; s.uvMax = {r.u1, r.v1};
                }
                s.color    = sp.color;
                s.srvIndex = tex->GetSrvIndex();
                s.layer    = static_cast<float>(sp.layer);
                m_spriteRenderer->Submit(s);
            }
        }

        if (m_spriteRenderer->HasAny())
        {
            nativeCmdList->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
            // ゲームビューポート矩形に合わせる（エディタ Play の 16:9 中央矩形でも UI 画像が
            // テキスト/矩形と同じ座標系になり、ずれない）。
            m_commandList->SetViewportAndScissor(vpLeft, vpTop, vpW, vpH);
            m_spriteRenderer->Render(nativeCmdList, vpW, vpH);
        }
    }

    // ===== カメラプレビュー（選択カメラ視点を小窓へ）=====
    // 選択中エンティティにカメラがあれば、その視点でシーンを専用 RT に再描画。
    // EditorLayer がシーンビュー隅に小窓表示する（Play を押さずに見える）。
    m_editorCtx->cameraPreviewTexHandle = 0;
    if (m_engineMode == EngineMode::Editor && !m_isGameMode && m_cameraPreviewRT)
    {
        auto& reg = m_scene->GetRegistry();
        entt::entity camEnt = entt::null;
        for (auto e : m_editorCtx->selectedEntities)
            if (reg.valid(e) && reg.all_of<CameraComponent, Transform>(e)) { camEnt = e; break; }

        if (camEnt != entt::null)
        {
            const auto& tf  = reg.get<Transform>(camEnt);
            const auto& cam = reg.get<CameraComponent>(camEnt);

            // 回転（quat）からビュー行列を構築（カメラアイコン/フラスタムと同じ向き）
            XMFLOAT4 q;
            if (tf.useQuaternion)
                q = tf.quaternion;
            else
                XMStoreFloat4(&q, XMQuaternionRotationRollPitchYaw(
                    XMConvertToRadians(tf.rotation.x),
                    XMConvertToRadians(tf.rotation.y),
                    XMConvertToRadians(tf.rotation.z)));
            XMMATRIX rot  = XMMatrixRotationQuaternion(XMLoadFloat4(&q));
            XMVECTOR eye  = XMLoadFloat3(&tf.position);
            XMMATRIX view = XMMatrixLookToLH(eye, rot.r[2], rot.r[1]);

            const u32 pw = m_cameraPreviewRT->GetWidth();
            const u32 ph = m_cameraPreviewRT->GetHeight();
            const f32 paspect = static_cast<f32>(pw) / static_cast<f32>(ph);
            // 正射カメラはプレビューも正射投影に（ゲームの SetOrthographic と同じ: 縦=2*orthoSize）。
            XMMATRIX proj = (cam.projection == CameraProjection::Orthographic)
                ? XMMatrixOrthographicLH(2.0f * cam.orthoSize * paspect, 2.0f * cam.orthoSize,
                                         cam.nearClip, cam.farClip)
                : XMMatrixPerspectiveFovLH(XMConvertToRadians(cam.fovDegrees), paspect,
                                           cam.nearClip, cam.farClip);
            XMMATRIX camViewProj = view * proj;

            // ★以前はここに「機能を削ったメインパスの複製」（b1 の流用・バインド・RenderSceneMeshes・
            //   ワールドスプライト・トーンマップ）が 120 行あった。今は ViewDesc を詰めて
            //   RenderView を呼ぶだけ。削っていた機能は features のビットで表す:
            //     影マップは描かない（主ビューが作った影を読む）/ 画面空間（SSAO 等）なし /
            //     クラスタなし（総当たり。デカールも出ない）/ フォグ・パーティクル・デバッグ線なし /
            //     ポストはトーンマップだけ（LDR へ解決して ImGui に渡す）。
            //   スカイボックスは描く（Play のゲーム画面には空が出るのに、複製コードが描き忘れていて
            //   プレビューだけ空が黒かった。「Play を押さずにゲームカメラの見え方を確かめる窓」なので
            //   空が出る方が正しい）。
            ViewDesc pv{};
            pv.name = "cameraPreview";
            XMStoreFloat4x4(&pv.view, view);
            XMStoreFloat4x4(&pv.proj, proj);
            XMStoreFloat4x4(&pv.viewProj, camViewProj);
            pv.viewProjJittered = pv.viewProj;   // ジッタなし（TAA は主ビューだけ）
            pv.position     = tf.position;
            pv.nearZ        = cam.nearClip;
            pv.farZ         = cam.farClip;
            pv.orthographic = (cam.projection == CameraProjection::Orthographic);
            pv.width  = pw;
            pv.height = ph;
            pv.sceneColor    = m_cameraPreviewRT.get();
            pv.depth         = m_previewDepthBuffer.Get();
            pv.depthDsv      = m_previewDsvHandle;
            pv.depthSrvIndex = DescriptorHeap::kInvalidIndex;   // 深度を読む機能は無い
            pv.perFrameCB    = m_previewFrameCB.get();           // 主ビューの b1 を上書きしない
            pv.outputToBackBuffer = false;
            pv.output = m_cameraPreviewLdrRT.get();
            pv.outX = 0;  pv.outY = 0;  pv.outW = pw;  pv.outH = ph;
            pv.features   = kViewSkybox | kViewWorldSprites;
            pv.primary    = false;
            pv.isGameView = true;   // グリッドは出さない
            RenderView(pv, frame);

            // LDR へ解決できたらそれを、できなければ HDR をそのまま小窓へ（従来どおり）。
            m_editorCtx->cameraPreviewTexHandle =
                (m_cameraPreviewLdrRT && m_postProcess && m_postProcess->IsReady())
                    ? m_srvHeap->GetGpuHandle(m_cameraPreviewLdrRT->GetSrvIndex()).ptr
                    : m_srvHeap->GetGpuHandle(m_cameraPreviewRT->GetSrvIndex()).ptr;

            // プレビュー描画でRT/ビューポートを切り替えたので、バックバッファへ戻す。
            // これをしないと直後の ImGui がプレビューRTへ描かれ、画面に出なくなる。
            m_commandList->SetRenderTarget(rtv);   // 深度は張らない（#16: メイン深度はレンダー解像度）
            m_commandList->SetViewportAndScissor(m_window->GetWidth(), m_window->GetHeight());
        }
    }

    // W05-25: エディタのプレビュー系（パーティクル / トランジション / マテリアル）の前のフック。
    //   機能は自前のオフスクリーン RT へ描く。出口でバックバッファへ戻す。
    if (m_features && !m_features->Empty(Stage::EditorPreview))
    {
        StageCtx sc{};
        sc.cmd = nativeCmdList; sc.frameIndex = frameIndex; sc.primary = true;
        sc.outW = m_window->GetWidth(); sc.outH = m_window->GetHeight();
        sc.sceneColor = backBuffer; sc.sceneRtv = rtv;
        sc.descriptors = m_srvHeap.get(); sc.timer = m_gpuTimer.get();
        sc.vpLeft = vpLeft; sc.vpTop = vpTop; sc.vpW = vpW; sc.vpH = vpH;
        m_features->Run(Stage::EditorPreview, sc);
        m_commandList->SetDescriptorHeap(m_srvHeap->GetHeap());
        m_commandList->SetRenderTarget(rtv);
        m_commandList->SetViewportAndScissor(m_window->GetWidth(), m_window->GetHeight());
    }

    // ===== パーティクルエディタのプレビュー（専用オフスクリーンRT。UI本体は後段のImGuiパスで描く）=====
    if (m_vfxEditorPanel && m_editorCtx->showVfxEditor)
    {
        m_vfxEditorPanel->RenderPreview3D(*m_editorCtx, *m_commandList, m_gameClock.GetDeltaTime());
        // プレビュー描画でRT/ビューポートを切り替えたので、バックバッファへ戻す。
        m_commandList->SetRenderTarget(rtv);   // 深度は張らない（#16: メイン深度はレンダー解像度）
        m_commandList->SetViewportAndScissor(m_window->GetWidth(), m_window->GetHeight());
    }

    // ===== トランジションのプレビュー（専用オフスクリーンRT。UI本体は後段のImGuiパスで描く）=====
    // 「トランジション」窓の大プレビューと、プリセット全件のサムネイルアトラスを焼く。
    // Scene Flow 窓は選択中プリセットのサムネイルをアトラスから切り出すので、
    // どちらかが開いていれば焼く必要がある。
    if (m_transitionPreviewPanel
        && (m_editorCtx->showTransitionPreview || m_editorCtx->showSceneFlow))
    {
        m_transitionPreviewPanel->RenderOffscreen(*m_commandList, m_gameClock.GetDeltaTime());
        // プレビュー描画でRT/ビューポートを切り替えたので、バックバッファへ戻す。
        m_commandList->SetRenderTarget(rtv);   // 深度は張らない（#16: メイン深度はレンダー解像度）
        m_commandList->SetViewportAndScissor(m_window->GetWidth(), m_window->GetHeight());
    }

    // ===== マテリアルエディタの3Dプレビュー（専用オフスクリーンRT。UI本体は後段のImGuiパスで描く）=====
    if (m_materialEditorPanel && m_editorCtx->showMaterialEditor)
    {
        m_materialEditorPanel->RenderPreview3D(*m_editorCtx, *m_commandList);
        // プレビュー描画でRT/ビューポートを切り替えたので、バックバッファへ戻す。
        m_commandList->SetRenderTarget(rtv);   // 深度は張らない（#16: メイン深度はレンダー解像度）
        m_commandList->SetViewportAndScissor(m_window->GetWidth(), m_window->GetHeight());
    }

    // ---- MCP screenshot_final: ImGui を描く前のバックバッファ（＝ポスト適用後の絵だけ）を撮る ----
    //   ここより後は ImGui のパネル / ギズモ / オーバーレイが乗るので、必ずこの位置で撮ること（§6 B5）。
    if (OffscreenCaptureFrame())   // Q2: 任意解像度のオフスクリーン RT（uber の出力）を読む
        CaptureFinalBackBufferRegion(nativeCmdList, m_offscreenOutRT->GetResource(), 0, 0,
                                     Sub<McpIoState>().finalShot.offW, Sub<McpIoState>().finalShot.offH);
    else
        CaptureFinalBackBufferRegion(nativeCmdList, backBuffer, vpLeft, vpTop, vpW, vpH);
    // ---- MCP dx12_perceive: 同じ位置の最終画 + エンティティ ID パス（要求があるフレームだけ）----
    RecordPerceptionIds(nativeCmdList, backBuffer, rtv, vpLeft, vpTop, vpW, vpH, frameIndex);

    // ---- エディタ専用: 選択 / ホバーの輪郭 + ワイヤ表示モード（★最終画の撮影・知覚層より後）----
    //   screenshot_final / dx12_perceive はこの前に撮り終えているので、ゲームの絵は 1 ビットも変わらない。
    //   選択もワイヤも無ければ 1 命令も記録しない。ImGui のスクショ（dx12_imgui_screenshot）には写る。
    if (m_engineMode == EngineMode::Editor && !m_isGameMode && m_editorCtx && m_camera && m_scene && !McpHidingGizmos())
    {
        EditorViewFrame ev;
        ev.device = m_graphicsDevice.get();
        ev.srvHeap = m_srvHeap.get();
        ev.backBufferFormat = m_swapChain->GetFormat();
        ev.shaderDir = PathResolver::ShaderDirW();
        ev.cmd = nativeCmdList;
        ev.backBuffer = backBuffer;
        ev.backBufferRtv = rtv;
        ev.vpX = vpLeft; ev.vpY = vpTop; ev.vpW = vpW; ev.vpH = vpH;
        ev.viewProj = m_camera->GetViewProjMatrix();   // ジッタなし
        ev.frameIndex = frameIndex;
        ev.whiteSrv = m_srvHeap->GetGpuHandle(m_resourceManager->GetDefaultWhiteTexture()->GetSrvIndex());
        ev.reg = &m_scene->GetRegistry();
        ev.items = GpuInstOverlayItems();   // GPU 駆動のインスタンス群（4-3）: 選択 / ホバー中の群は輪郭用に展開（普通は m_drawItems のまま）
        ev.uiScale = theme::Scale();
        if (RecordEditorViewOverlays(*m_editorCtx, ev))
        {
            // 後段（ImGui）のためにメインの状態へ戻す（RecordPerceptionIds と同じ）
            m_commandList->SetDescriptorHeap(m_srvHeap->GetHeap());
            m_commandList->SetRootSignature(*m_rootSignature);
            m_commandList->SetRenderTarget(rtv);
            m_commandList->SetViewportAndScissor(m_window->GetWidth(), m_window->GetHeight());
        }
    }
}

// ---------------------------------------------------------------------------
// ImGui フレーム（ランチャー / エディタ UI / 各種設定窓 / ゲーム内 UI）とシーントランジション。
// ---------------------------------------------------------------------------
void Application::RenderImGuiFrame(RenderFrameContext& frame)
{
    using namespace DirectX;
    ID3D12GraphicsCommandList* const nativeCmdList = frame.cmd;
    const u32 vpLeft = frame.vpLeft, vpTop = frame.vpTop, vpW = frame.vpW, vpH = frame.vpH;
    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = frame.rtv;

    // ---- ImGui フレーム ----
    m_imguiManager->BeginFrame();
    ImGuizmo::BeginFrame();

    // フローティングツール窓のホバー判定ラッチ。各窓は ImGui パス後半(EditorLayer::Render より後)で
    // ThisFrame を立てるため、読む側(HandleCameraNavigation 等)は前フレームの確定値を参照する。
    m_editorCtx->floatingToolWindowHovered = m_editorCtx->floatingToolWindowHoveredThisFrame;
    m_editorCtx->floatingToolWindowHoveredThisFrame = false;

    // 版が変わった初回起動だけ「更新内容」モーダルを最前面に出す（ランチャー/エディタの上）。
    RenderWhatsNewPopup();

    if (!m_isGameMode && m_loading)
    {
        // ---- ローディングオーバーレイ（プロジェクト作成/読込中）----
        RenderLoadingOverlay();
    }
    else if (!m_isGameMode && m_showLauncher)
    {
        // ---- プロジェクトランチャー（起動直後 / 「ランチャーに戻る」選択時）----
        // カスタムタイトルバー有効時、ツールバー(タイトルバー役)が無いこの画面でも
        // ウィンドウの移動/最小化/閉じるができるよう、最小限の操作を上端に重ねる。
        if (m_window->IsCustomTitleBar())
        {
            const ImGuiIO& lio = ImGui::GetIO();
            const ImGuiViewport* mainVp = ImGui::GetMainViewport();
            const float kBarH = ui::Px(36.0f), kBtnW = ui::Px(44.0f);   // DPI
            ImGui::SetNextWindowPos(ImVec2(mainVp->Pos.x + mainVp->Size.x - kBtnW * 2.0f, mainVp->Pos.y),
                                    ImGuiCond_Always);
            ImGui::SetNextWindowSize(ImVec2(kBtnW * 2.0f, kBarH), ImGuiCond_Always);
            ImGui::SetNextWindowViewport(mainVp->ID);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
            ImGui::Begin("##LauncherCaption", nullptr,
                ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoSavedSettings |
                ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoDocking);
            ImDrawList* dl = ImGui::GetWindowDrawList();
            auto capBtn = [&](const char* id, bool isClose) -> bool
            {
                const ImVec2 p0 = ImGui::GetCursorScreenPos();
                bool clicked = ImGui::InvisibleButton(id, ImVec2(kBtnW, kBarH));
                const bool hovered = ImGui::IsItemHovered();
                const ImVec2 p1(p0.x + kBtnW, p0.y + kBarH);
                if (hovered)
                    dl->AddRectFilled(p0, p1, isClose ? IM_COL32(232, 17, 35, 255)
                                                      : IM_COL32(255, 255, 255, 16));
                const ImU32 fg = (isClose && hovered) ? IM_COL32(255, 255, 255, 255)
                                                      : IM_COL32(198, 200, 207, 255);
                const ImVec2 c((p0.x + p1.x) * 0.5f, (p0.y + p1.y) * 0.5f);
                const float r = ui::Px(5.0f);
                if (isClose)
                {
                    dl->AddLine(ImVec2(c.x - r, c.y - r), ImVec2(c.x + r, c.y + r), fg, ui::Px(1.0f));
                    dl->AddLine(ImVec2(c.x - r, c.y + r), ImVec2(c.x + r, c.y - r), fg, ui::Px(1.0f));
                }
                else
                    dl->AddLine(ImVec2(c.x - r, c.y), ImVec2(c.x + r, c.y), fg, ui::Px(1.0f));
                ImGui::SameLine(0.0f, 0.0f);
                return clicked;
            };
            if (capBtn("##ln_min", false)) m_window->Minimize();
            if (capBtn("##ln_close", true)) m_window->RequestClose();
            ImGui::End();
            ImGui::PopStyleVar();

            // 上端帯(ボタン部を除く)をドラッグ可能として報告(マウスはビューポート相対へ変換)
            const ImVec2 mp(lio.MousePos.x - mainVp->Pos.x, lio.MousePos.y - mainVp->Pos.y);
            const bool inBand = mp.y >= 0.0f && mp.y < kBarH
                             && mp.x >= 0.0f && mp.x < mainVp->Size.x - kBtnW * 2.0f;
            m_window->SetCaptionInfo(static_cast<u32>(kBarH), inBand);
        }

        // ランチャー画面（editor/LauncherScreen.cpp）。画像は Application がロードして返す。
        //   ・同じファイルは更新日時 + サイズをキーにキャッシュ（サムネイルが更新されたら別物として読み直す）
        //   ・呼ばれるのは ImGui フレーム中（nativeCmdList が開いている間）
        LauncherHost host;
        host.hwnd      = m_window->GetHwnd();
        host.logo      = m_icons.logo;
        // ★エンジン組み込みの assets/。プロジェクトを開くと PathResolver::AssetsDir() はそのプロジェクトの assets/ へ
        //   切り替わるので、ランチャーへ「戻った」あとはそこにヒーロー画像などが無い。exe の位置から引き直して固定する
        //   （配布 = exe 隣の assets/、開発 = build/release の 2 つ上のリポジトリ直下 assets/）。
        static const std::string s_engineAssets = []() -> std::string
        {
            namespace fs = std::filesystem;
            wchar_t exe[MAX_PATH] = {};
            GetModuleFileNameW(nullptr, exe, MAX_PATH);
            const fs::path dir = fs::path(exe).parent_path();
            std::error_code ec;
            for (const fs::path& c : { dir / "assets", dir / ".." / ".." / "assets", dir / ".." / "assets" })
                if (fs::exists(c / "editor" / "icons" / "logo.png", ec))
                    return launcher::PathToUtf8(fs::weakly_canonical(c, ec)) + "/";
            return PathResolver::AssetsDir();
        }();
        host.assetsDir = s_engineAssets;
        host.loadImage = [this, nativeCmdList](const std::string& abs) -> LauncherImage
        {
            LauncherImage out;
            if (!m_resourceManager || !m_srvHeap) return out;
            namespace fs = std::filesystem;
            const fs::path p = launcher::PathFromUtf8(abs);
            std::error_code ec;
            const auto sz = fs::file_size(p, ec);
            if (ec || sz == 0 || sz > (64u << 20)) return out;
            const auto mt = fs::last_write_time(p, ec);
            std::ifstream f(p, std::ios::binary);
            if (!f) return out;
            std::vector<uint8_t> bytes(static_cast<size_t>(sz));
            f.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            if (!f) return out;
            const std::string key = "launcher:" + abs + "|" + std::to_string(sz) + "|"
                                  + std::to_string(static_cast<long long>(mt.time_since_epoch().count()));
            Texture* t = m_resourceManager->GetOrLoadEmbeddedTexture(key, bytes.data(), bytes.size(), "png", nativeCmdList, /*srgb*/ true);
            if (!t) return out;
            out.id = m_srvHeap->GetGpuHandle(t->GetSrvIndex()).ptr;
            out.w  = static_cast<int>(t->GetWidth());
            out.h  = static_cast<int>(t->GetHeight());
            return out;
        };

        ProjectInfo selected;
        LauncherAction action = LauncherScreen::Render(selected, host);
        if (action == LauncherAction::CreateNew)
            BeginProjectLoad(selected, /*isNew=*/true);
        else if (action == LauncherAction::OpenExisting)
            BeginProjectLoad(selected, /*isNew=*/false);
        else if (action == LauncherAction::Skip)
        {
            LoadProject(selected);
            m_showLauncher = false;
        }
    }
    else if (!m_isGameMode)
    {
        // 持ち越し中の要求（読み込み中に来た Play は Run() が読み終えるまで保留する）を初期値にする。
        // false 固定だと、ボタンを押していないフレームの下の上書きで保留中の Play が Stop に化ける。
        bool pendingPlayMode = m_modeChangeRequested && m_pendingMode == EngineMode::Playing;
        CpuScopeTimer _tUi(&m_cpuMs[CpuEditorUi]); DX12_PROFILE_ZONE_N("EditorUI");
        m_editorLayer->Render(
            m_engineMode == EngineMode::Playing,
            m_scene.get(), m_camera.get(), m_window.get(),
            m_scriptEngine.get(), m_audioSystem.get(),
            m_physicsDebugRenderer.get(), m_physicsDebugDraw,
            m_useVsync, m_shadowQualityIndex, m_shadowMapSize,
            m_shadowMapDirty, m_cascadeSplitLambda, m_cascadeBlendBand,
            m_showCascadeDebug, &m_gameClock,
            m_modeChangeRequested, pendingPlayMode,
            PathResolver::AssetsDir(), kLeftPanelWidth, kToolbarHeight,
            m_resourceManager.get(), m_srvHeap.get(), nativeCmdList);

        // ★エンジン設定の VSync チェックボックスは m_useVsync を参照で直接書くだけで、
        //   settings.json へは保存されていなかった（PersistSet("video_vsync") を呼ぶのは
        //   Lua の display:setVSync だけ。ApplicationScene.cpp:397）。
        //   結果「エディタで VSync を切っても次の起動で戻る」。Inspector 側に
        //   コールバックを引き回すより、変わった時にここで 1 回書く方が短い。
        //   ベンチ中(m_benchRestore)は VSync を一時的に外しているので書かない。
        //   書くと計測の途中でユーザーの設定が一瞬 OFF で保存され、そこで落ちると戻らない。
        if (m_useVsync != m_persistedVsync && !m_benchRestore)
        {
            m_persistedVsync = m_useVsync;
            PersistSet("video_vsync", m_useVsync ? 1.0 : 0.0);
        }

        // ★影の解像度と CSM の調整値も同じ流儀で保存する。
        //   これまでどこにも永続化されておらず（settings.json にもシーン JSON にも無い）、
        //   8192 に上げて分割 λ を詰めても**次の起動で既定へ戻り、配布ゲームにも届かない**。
        //   シーンではなくプロジェクトの描画品質設定なので settings.json 側が正しい。
        if (m_shadowQualityIndex != m_persistedShadowQuality)
        {
            m_persistedShadowQuality = m_shadowQualityIndex;
            PersistSet("shadow_quality", static_cast<double>(m_shadowQualityIndex));
        }
        if (m_cascadeSplitLambda != m_persistedSplitLambda)
        {
            m_persistedSplitLambda = m_cascadeSplitLambda;
            PersistSet("shadow_csm_lambda", static_cast<double>(m_cascadeSplitLambda));
        }
        if (m_cascadeBlendBand != m_persistedBlendBand)
        {
            m_persistedBlendBand = m_cascadeBlendBand;
            PersistSet("shadow_csm_band", static_cast<double>(m_cascadeBlendBand));
        }
        if (m_shadowDepthBias != m_persistedDepthBias)
        {
            m_persistedDepthBias = m_shadowDepthBias;
            PersistSet("shadow_depth_bias", static_cast<double>(m_shadowDepthBias));
        }

        if (m_modeChangeRequested)
            m_pendingMode = pendingPlayMode ? EngineMode::Playing : EngineMode::Editor;

        // ---- ポストプロセス / Skybox / SSAO / SSR / Fog の設定窓 ----
        // 中身は ApplicationPostWindows.cpp（フェーズ 1b: pg:: 2 カラム化のため移設。窓名・値・挙動は不変）
        RenderPostProcessWindows();
        RenderSceneSettingsWindows();

        // ---- Scene Flow 設定ウィンドウ（シーンの流れ・トグル表示）----
        if (m_sceneFlow && m_editorCtx->showSceneFlow)
        {
            namespace fs = std::filesystem;
            std::vector<std::string> scenes;
            std::string scenesDir = PathResolver::AssetsDir() + "scenes";
            if (fs::exists(scenesDir))
            {
                for (auto& e : fs::directory_iterator(scenesDir))
                    if (e.is_regular_file() && e.path().extension() == ".json")
                        scenes.push_back("scenes/" + e.path().filename().string());
            }

            ImGui::Begin("Scene Flow");
            ImGui::TextWrapped("ゲーム開始シーンと、各シーンの次シーンを設定する。");

            std::string start = m_sceneFlow->Start();
            if (ui::BeginCombo("Start Scene", start.empty() ? "(none)" : start.c_str()))
            {
                for (auto& s : scenes)
                    if (ImGui::Selectable(s.c_str(), s == start))
                        m_sceneFlow->SetStart(s);
                ImGui::EndCombo();
            }

            ImGui::SeparatorText("Next scene");
            for (auto& s : scenes)
            {
                std::string nx = m_sceneFlow->Next(s);
                ImGui::PushID(s.c_str());
                if (ui::BeginCombo(s.c_str(), nx.empty() ? "(none)" : nx.c_str()))
                {
                    if (ImGui::Selectable("(none)", nx.empty()))
                        m_sceneFlow->SetNext(s, "");
                    for (auto& t : scenes)
                        if (ImGui::Selectable(t.c_str(), t == nx))
                            m_sceneFlow->SetNext(s, t);
                    ImGui::EndCombo();
                }
                ImGui::PopID();
            }

            if (ImGui::Button("Save sceneflow.json"))
                m_sceneFlow->Save(PathResolver::AssetsDir() + "sceneflow.json");

            // ---- 既定トランジション（現在の選択の確認 + 専用窓への入口）----
            // ★以前はここに全プリセットのタイルを並べ、押すと**編集中のシーンの上で**
            //   実物が再生された。作りかけのシーンと暗幕が混ざって形が読めず、
            //   中間点で本当にシーンが切り替わるわけでもないので確認にならなかった。
            //   選択とプレビューは「トランジション」窓（専用の架空ゲーム画面で再生する）へ移し、
            //   ここには「いま何が選ばれているか」と入口だけを残す。
            ImGui::SeparatorText("トランジション（既定の演出）");
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextDisabled("Trigger の「FadeToScene」と Lua の sceneTransition(rel) が"
                                "これを使います。Lua で演出を指定したいときは "
                                "transitionToScene(rel, \"iris\") のように ID を渡してください。");
            ImGui::PopTextWrapPos();

            {
                const int cur = FindTransitionPresetIndexByType(
                    static_cast<TransitionType>(m_defaultTransitionType));

                // 選択中プリセットのサムネイル（アトラスの切り出し＝実物と同じシェーダーの絵）
                const ImVec2 p0 = ImGui::GetCursorScreenPos();
                const ImVec2 thumb = ui::Px(160.0f, 90.0f);
                ImGui::InvisibleButton("##transCurrent", thumb);
                const bool thumbClicked = ImGui::IsItemClicked();
                ImDrawList* dl = ImGui::GetWindowDrawList();
                if (m_transitionPreviewPanel)
                    m_transitionPreviewPanel->DrawPresetThumb(
                        dl, p0, ImVec2(p0.x + thumb.x, p0.y + thumb.y), cur);
                dl->AddRect(p0, ImVec2(p0.x + thumb.x, p0.y + thumb.y),
                            IM_COL32(64, 65, 74, 200), ui::Px(4.0f));

                ImGui::SameLine();
                ImGui::BeginGroup();
                ImGui::TextColored(ImVec4(0.47f, 0.75f, 1.0f, 1.0f), "%s（%.2f 秒）",
                                   cur >= 0 ? kTransitionPresets[cur].label : "(不明)",
                                   static_cast<double>(m_defaultTransitionDur));
                if (cur >= 0)
                    ImGui::TextDisabled("ID: \"%s\"", kTransitionPresets[cur].id);

                ImGui::SetNextItemWidth(ui::Px(200.0f));
                ui::SliderFloat("長さ（秒）", &m_defaultTransitionDur, 0.2f, 3.0f, "%.2f");
                // スライダーは掴んでいる間ずっと値が変わる。PersistSet は毎回ディスクへ
                // 書くので、離した時だけ保存する。
                if (ImGui::IsItemDeactivatedAfterEdit())
                    PersistSet("scene_transition_dur", static_cast<double>(m_defaultTransitionDur));

                const bool openClicked = ImGui::Button("演出を選ぶ / プレビュー…");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("専用の「トランジション」窓を開きます。\n"
                                      "編集中のシーンではなく架空のゲーム画面 2 枚で再生するので、\n"
                                      "幕の形と、隠れている間にシーンが入れ替わる様子まで分かります。");
                if (openClicked || thumbClicked)
                {
                    m_editorCtx->showTransitionPreview = true;
                    if (m_transitionPreviewPanel)
                        m_transitionPreviewPanel->Focus(m_defaultTransitionType,
                                                        m_defaultTransitionDur);
                    ImGui::SetWindowFocus("トランジション");
                }
                ImGui::EndGroup();
            }

            ImGui::End();
        }

        // ---- ビルド設定ウィンドウ（構成/開始シーン/出力先 → ビルド実行・トグル表示）----
        RenderBuildSettingsWindow();

        // Deferred: game build
        // ビルド設定パネルの「ビルド」で pendingBuildGame が立つ。配置先などは buildConfig から読む。
        // ビルド本体は裏ジョブ（ApplicationBuild.cpp。エディタは操作できるまま、進捗はビルド設定窓とステータスバー）。
        // 完了の通知（成功トースト / 失敗モーダル / 成果物フォルダを開く）は PollBuildGame が出す。
        if (m_editorCtx->pendingBuildGame)
        {
            m_editorCtx->pendingBuildGame = false;
            std::string buildErr;
            if (!StartBuildGame(/*fromUi=*/true, buildErr))
            {
                m_editorCtx->buildErrorFlash = 6.0f;
                m_editorCtx->errorMessage = buildErr.empty() ? std::string("ビルドを開始できません") : buildErr;
                m_editorCtx->buildErrorMsg.clear();
                m_editorCtx->errorFlash = 1.0f;
            }
        }
        PollBuildGame();

        // Deferred: entity deletion
        if (!m_editorCtx->pendingDeletions.empty())
        {
            // ★祖先も削除対象に入っている子を先に除外する（TopmostRoots）。
            //   残しておくと「子だけの削除コマンド」と「親の削除コマンド」が別々に積まれ、
            //   Undo は逆順なので**親が先に新しいハンドルで復元される**。その後に子の
            //   コマンドが走ると `reg.valid(externalParent)` が false（entt は destroy で
            //   version を進める）になり、子は**シーンのルートとして復元**される
            //   ＝親から外れてワールド位置ごと飛ぶ。
            //   しかも Ctrl+クリックの順番（子を先に選んだか親を先に選んだか）で
            //   出たり出なかったりするので、再現条件が分からない不具合になっていた。
            //   親のサブツリー削除で子も一緒に消えるので、除外しても消し漏れは起きない。
            auto deletions = SceneSerializer::TopmostRoots(
                *m_scene, std::move(m_editorCtx->pendingDeletions));
            m_editorCtx->pendingDeletions.clear();
            // ★ルートごとに PushCommand していたので、5 個選んで Del すると
            //   Undo エントリが 5 個できて Ctrl+Z 1 回では 1 個しか戻らなかった
            //   （残りは消えたまま。ユーザーから見れば「Undo が壊れている」）。
            //   1 回の操作は 1 エントリに束ねる（マルチ選択ギズモは既にそうしている）。
            auto deleteBatch = std::make_unique<CompositeCommand>("Delete");
            for (auto root : deletions)
            {
                auto& reg = m_scene->GetRegistry();
                if (!reg.valid(root)) continue;  // 先行削除のサブツリーに含まれていた場合

                // サブツリー収集（親→子の順。BFS）。壊れたデータで親子が相互参照して
                // いても止まるよう、訪問済み集合で重複追加を弾く（無いと無限膨張する）
                std::vector<entt::entity> subtree{root};
                std::unordered_set<entt::entity> visited{root};
                for (size_t i = 0; i < subtree.size(); ++i)
                {
                    for (auto [c, t] : reg.view<const Transform>().each())
                    {
                        if (t.parent == subtree[i] && visited.insert(c).second)
                            subtree.push_back(c);
                    }
                }

                // Undo 用スナップショット（全コンポーネント + ローカル親インデックス）
                std::vector<DeletedEntityRecord> records;
                records.reserve(subtree.size());
                entt::entity externalParent = reg.all_of<Transform>(root)
                    ? reg.get<Transform>(root).parent : entt::null;
                for (auto e : subtree)
                {
                    DeletedEntityRecord rec;
                    rec.snapshot = SceneSerializer::SnapshotEntity(
                        *m_scene, e, PathResolver::AssetsDir());
                    if (reg.all_of<Transform>(e))
                    {
                        auto parent = reg.get<Transform>(e).parent;
                        auto it = std::find(subtree.begin(), subtree.end(), parent);
                        if (it != subtree.end())
                            rec.parentLocalIndex = static_cast<int>(it - subtree.begin());
                    }
                    records.push_back(std::move(rec));
                }

                deleteBatch->Add(
                    std::make_unique<DeleteEntityCommand>(
                        m_scene.get(), PathResolver::AssetsDir(),
                        std::move(records), subtree, externalParent));

                // 子から順に削除
                for (auto it = subtree.rbegin(); it != subtree.rend(); ++it)
                {
                    if (reg.valid(*it))
                        m_scene->Remove(Entity(*it, &reg));
                }
            }
            if (!deleteBatch->Empty())
                m_editorCtx->undoSystem.PushCommand(std::move(deleteBatch));

            // 削除で無効になった選択をクリーンアップ
            {
                auto& reg = m_scene->GetRegistry();
                auto& sel = m_editorCtx->selectedEntities;
                sel.erase(std::remove_if(sel.begin(), sel.end(),
                          [&](entt::entity e) { return !reg.valid(e); }),
                          sel.end());
                if (m_editorCtx->selectedEntity != entt::null
                    && !reg.valid(m_editorCtx->selectedEntity))
                {
                    m_editorCtx->selectedEntity =
                        sel.empty() ? entt::null : sel.back();
                }
            }
        }

        // ---- プロジェクト / バージョン管理(Git) ウィンドウ（トグル表示）----
        if (m_editorCtx->showProject)        RenderProjectWindow();
        if (m_editorCtx->showVersionControl) RenderVersionControlWindow();
        RenderGitUiWindows();   // Git 差分 / 履歴 / シーンの競合（各窓は自分のフラグで描くか決める）
        RenderGitTeamWindow();  // 窓が閉じていても呼ぶ（自動の保存点・結果の通知のため。描画は開いているときだけ）
        RenderGitHubWindow();   // 窓が閉じていても呼ぶ（書き込みの結果の通知・プロジェクト切り替えの後始末のため。描画は開いているときだけ）
        RenderSceneDiskChangeModal();   // 1-E: Git の操作や外部ツールでシーンが書き換わったときの確認（窓が閉じていても出す）
        if (m_editorCtx->showMcpBridge && Sub<McpIoState>().bridge)
            McpBridgePanel::Render(*Sub<McpIoState>().bridge, *m_editorCtx);
        if (m_networkPanel && m_networkSystem)
        {
            if (m_editorCtx->showNetworkStatus)
                m_networkPanel->RenderStatus(*m_networkSystem, m_scene->GetRegistry(), *m_editorCtx);
            if (m_editorCtx->showNetworkSettings)
                m_networkPanel->RenderSettings(*m_networkSystem, *m_editorCtx, PathResolver::AssetsDir());
        }
        if (m_vfxEditorPanel)
            m_vfxEditorPanel->RenderWindow(m_scene->GetRegistry(), *m_editorCtx, PathResolver::AssetsDir(),
                                           m_scene.get());
        // トランジション窓。プリセットを選び直した / 長さを変えたら settings.json へ書く
        // （＝ BuildGame が同梱する ＝ 配布ゲームでもそのまま出る）。
        if (m_transitionPreviewPanel
            && m_transitionPreviewPanel->RenderWindow(*m_editorCtx, m_defaultTransitionType,
                                                      m_defaultTransitionDur))
        {
            PersistSet("scene_transition_type", static_cast<double>(m_defaultTransitionType));
            PersistSet("scene_transition_dur",  static_cast<double>(m_defaultTransitionDur));
        }
        if (m_uiEditorPanel)
            m_uiEditorPanel->RenderWindow(m_scene->GetRegistry(), *m_editorCtx, PathResolver::AssetsDir(),
                                          m_resourceManager.get(), m_srvHeap.get(), nativeCmdList);
        if (m_animEditorPanel)
            m_animEditorPanel->RenderWindow(m_scene->GetRegistry(), *m_editorCtx,
                                            PathResolver::AssetsDir(), m_uiAnimRuntime.get());
        if (m_spriteSheetEditorPanel)
            m_spriteSheetEditorPanel->RenderWindow(m_scene->GetRegistry(), *m_editorCtx,
                                                   PathResolver::AssetsDir(), m_resourceManager.get(),
                                                   m_srvHeap.get(), nativeCmdList,
                                                   m_uiAnimRuntime.get());
        if (m_materialEditorPanel)
            m_materialEditorPanel->RenderWindow(*m_editorCtx, PathResolver::AssetsDir());
        if (m_materialLibraryPanel)
            m_materialLibraryPanel->RenderWindow(*m_editorCtx, PathResolver::AssetsDir());
        // 地形ツール（ハイトフィールドのスカルプト）。窓が閉じていても呼ぶ＝Undo で戻した
        // 高さがメッシュへ反映される（中で _meshDirty を見て作り直している）。
        TerrainPanel::Render(*m_scene, *m_editorCtx, PathResolver::AssetsDir(), nativeCmdList);
        FoliagePanel::Render(*m_scene, *m_editorCtx, PathResolver::AssetsDir());   // 植生ツール窓 + ブラシ（窓が閉じていれば何もしない）
        // スカルプト窓（任意メッシュの頂点スカルプト）。地形ツールと同じ理由で
        // 窓が閉じていても呼ぶ＝Undo で戻した頂点がメッシュへ反映される。
        SculptPanel::Render(*m_scene, *m_editorCtx, PathResolver::AssetsDir(), nativeCmdList);
        // ナビメッシュ窓（追いかける AI 用の経路探索メッシュ）。中で showNavMesh を見て早期 return する。
        NavMeshPanel::Render(*m_scene, *m_editorCtx);
        // リファレンスレンダー窓（DXR パストレーサー。入力と進捗は m_editorCtx->ptUi 越し）。中で showPathTracer を見て早期 return する。
        PathTracerPanel::Render(*m_editorCtx);
        // ハードウェア窓（Arduino / ESP32 の接続状態と一発書き込み。入力と状態は m_editorCtx->hwUi 越し）。中で showHardware を見て早期 return する。
        HardwarePanel::Render(*m_editorCtx);
        // ノードグラフ サンドボックス窓（開発用。マテリアルグラフ G0 の汎用ノードグラフ UI）。中で showNodeGraphSandbox を見て早期 return する。
        NodeGraphSandboxPanel::Render(*m_editorCtx);
        // マテリアルグラフ窓の GPU 側（G2c）: プレビューの RT とノード内サムネイルのアトラスを描く（窓が閉じていれば何もしない。UI の直後 = 同フレームの ImGui 描画より前）。
        MaterialGraphPanel::RenderGpu(nativeCmdList, m_swapChain->GetCurrentBackBufferIndex());
        // ★RenderGpu はプレビュー RT / サムネイルのアトラスへ OMSetRenderTargets するので、そのままだと直後の ImGui 描画が
        //   バックバッファではなくそれらの RT へ出てしまい、画面に UI が一切出なくなる（マテリアルグラフ窓を開くと全 UI が消える不具合）。
        //   ImGui（EndFrame）の前にバックバッファへ戻す。
        nativeCmdList->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
        m_commandList->SetViewportAndScissor(0, 0, m_window->GetWidth(), m_window->GetHeight());
    }

    // ---- ゲーム内 UI: テキスト/ボタン（ImGui オーバーレイ・ゲーム/Play 中のみ）----
    if (m_isGameMode || m_engineMode == EngineMode::Playing)
    {
        // multi-viewport有効時、ImGui座標はスクリーン座標になるためメインビューポート原点基準で置く
        const ImGuiViewport* mainVp = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(mainVp->Pos);
        ImGui::SetNextWindowSize(mainVp->Size);
        ImGui::SetNextWindowViewport(mainVp->ID);
        ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize
            | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar
            | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground
            | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNav;
        // ボーダー無効化必須: ImGui はウィンドウ外周に 1px の枠を描くため、フルスクリーンの
        // ##GameUI では画面の最外周 1px に線が出る（ゲーム画面を縁取る「余白」に見える）
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::Begin("##GameUI", nullptr, flags);
        ImGui::PopStyleVar();

        auto* dl = ImGui::GetWindowDrawList();
        // ゲーム UI はビューポート原点へオフセットし、矩形でクリップ＝パネル下に潜らない
        // (vpLeft/vpTop はクライアント基準なので ImGui 座標へはメインビューポート原点を足す)
        const float ox = mainVp->Pos.x + static_cast<float>(vpLeft);
        const float oy = mainVp->Pos.y + static_cast<float>(vpTop);
        dl->PushClipRect(ImVec2(ox, oy),
                         ImVec2(ox + static_cast<float>(vpW), oy + static_cast<float>(vpH)), true);

        // retained-mode UI（UICanvas ツリー）を即時 UI コマンドより先に描く＝即時 ui:* が手前。
        // クリック確定はここでは配信せず、次フレーム Update 冒頭（Lua OnUpdate より前）で
        // EventBus へ Emit される（UISystem::DispatchPendingClicks）。
        if (m_uiSystem && m_scene)
        {
            // フォーカスナビ入力（キーボード矢印/Enter/Space + パッド0 の D-pad/左スティック/A）。
            // 押しっぱなし状態を渡すだけ（エッジ/リピートは UISystem 側）。
            UiNavInput nav;
            if (m_inputSystem)
            {
                auto& in = *m_inputSystem;
                constexpr float kStick = 0.5f;   // スティックの方向判定しきい値
                nav.left    = in.IsKeyDown(VK_LEFT)  || in.IsPadButtonDown(0, XINPUT_GAMEPAD_DPAD_LEFT)
                           || in.GetPadLeftStickX(0) < -kStick;
                nav.right   = in.IsKeyDown(VK_RIGHT) || in.IsPadButtonDown(0, XINPUT_GAMEPAD_DPAD_RIGHT)
                           || in.GetPadLeftStickX(0) >  kStick;
                nav.up      = in.IsKeyDown(VK_UP)    || in.IsPadButtonDown(0, XINPUT_GAMEPAD_DPAD_UP)
                           || in.GetPadLeftStickY(0) >  kStick;
                nav.down    = in.IsKeyDown(VK_DOWN)  || in.IsPadButtonDown(0, XINPUT_GAMEPAD_DPAD_DOWN)
                           || in.GetPadLeftStickY(0) < -kStick;
                nav.confirm = in.IsKeyDown(VK_RETURN) || in.IsKeyDown(VK_SPACE)
                           || in.IsPadButtonDown(0, XINPUT_GAMEPAD_A);
            }
            m_uiSystem->RenderAndUpdateInput(m_scene->GetRegistry(), dl, ox, oy,
                                             static_cast<float>(vpW), static_cast<float>(vpH),
                                             m_resourceManager.get(), m_srvHeap.get(),
                                             nativeCmdList, nav);
            // UIButton の hover/click 効果音（UISystem は AudioSystem 非依存なのでここで配信）
            if (m_audioSystem)
                for (const std::string& sfx : m_uiSystem->TakePendingSfx())
                    m_audioSystem->PlaySFX(sfx);
        }

        std::unordered_set<std::string> nowPressed;
        for (const auto& c : m_uiCommands)
        {
            if (c.type == UICommand::Type::Rect)
            {
                ImU32 col = ImGui::ColorConvertFloat4ToU32(ImVec4(c.r, c.g, c.b, c.a));
                dl->AddRectFilled(ImVec2(ox + c.x, oy + c.y),
                                  ImVec2(ox + c.x + c.w, oy + c.y + c.h), col, c.size);
            }
            else if (c.type == UICommand::Type::Text)
            {
                ImU32 col = ImGui::ColorConvertFloat4ToU32(ImVec4(c.r, c.g, c.b, c.a));
                dl->AddText(GameUiDefaultFont() ? GameUiDefaultFont() : ImGui::GetFont(), c.size,
                            ImVec2(ox + c.x, oy + c.y), col, c.text.c_str());
            }
            else if (c.type == UICommand::Type::Button)
            {
                // SetCursorPos はウィンドウローカル座標(窓原点=メインビューポート原点)なので
                // スクリーン座標の ox/oy ではなくクライアント基準の vpLeft/vpTop を使う
                ImGui::SetCursorPos(ImVec2(static_cast<float>(vpLeft) + c.x,
                                           static_cast<float>(vpTop)  + c.y));
                if (ImGui::Button(c.text.c_str(), ImVec2(c.w, c.h)))
                    nowPressed.insert(c.text);
            }
        }
        dl->PopClipRect();
        ImGui::End();
        m_pressedButtons = std::move(nowPressed);
    }
    else
    {
        m_pressedButtons.clear();
    }
    m_uiCommands.clear();

    // 段階ロード中のローディング UI。パネルより手前に出すため ImGui の最後に描く。
    RenderSceneLoadingOverlay();

    // エンジン診断パネル(ツール > エンジン診断)。ImGui の最後に描く
    if (m_uiTests) m_uiTests->DrawDiagnosticsPanel(&m_editorCtx->showEngineDiagnostics,
                                                   &m_editorCtx->floatingToolWindowHoveredThisFrame);

    { CpuScopeTimer _tImGui(&m_cpuMs[CpuImGui]); DX12_PROFILE_ZONE_N("Rec/ImGui");
      m_imguiManager->EndFrame(nativeCmdList); }

    // ---- シーントランジション オーバーレイ（ImGui の上に被せる）----
    // フェードは 3D ビューにだけ適用する:
    //   エディタ/Play 中 … 中央ビューポート矩形だけにスシザーを絞り、周りの
    //                      エディタUI（パネル/ツールバー）には掛からないようにする。
    //   ゲーム単体       … ウィンドウ全体。
    // 段階ロード中の扱いはモードで分かれる:
    //   エディタ … 描かない。このオーバーレイは ImGui より後＝ローディング UI を塗り潰して
    //              しまう。目隠しはローディング UI 自身の不透明な背景で足りている。
    //   ゲーム   … 描く。ゲーム側の目隠しは黒一枚だけ（進捗 UI を出さない）なので、
    //              トランジションの絵をそのまま出したままロードを終えられる。
    //              ★Seek のように中間点が真っ黒でない型（紺地＋シークバー）があるため、
    //                ここで止めると「遷移の絵 → 黒 → 遷移の絵」と一瞬戻って見える。
    //              ロード中は SetHold で中間点に固定されている＝画面は覆われたまま。
    if (m_sceneTransition && m_sceneTransition->IsActive() && (!SceneBuilding() || m_isGameMode))
    {
        u32 tLeft = 0, tTop = 0;
        u32 tW = m_window->GetWidth(), tH = m_window->GetHeight();
        if (!m_isGameMode && m_editorLayer)
        {
            auto vpos  = m_editorLayer->GetViewportPos();
            auto vsize = m_editorLayer->GetViewportSize();
            tLeft = static_cast<u32>(vpos.x);
            tTop  = static_cast<u32>(vpos.y);
            tW    = static_cast<u32>(vsize.x);
            tH    = static_cast<u32>(vsize.y);
            if (tW < 1) tW = 1;
            if (tH < 1) tH = 1;
        }

        nativeCmdList->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
        m_commandList->SetViewportAndScissor(tLeft, tTop, tW, tH);
        float aspect = (tH > 0) ? static_cast<f32>(tW) / static_cast<f32>(tH) : 1.0f;
        m_sceneTransition->Render(nativeCmdList, aspect);
    }
}

// ---------------------------------------------------------------------------
// GPU 計測の締め → バックバッファを PRESENT へ → 送信 → Present → 遅延解放 → 性能記録。
// ---------------------------------------------------------------------------
void Application::SubmitFrame(RenderFrameContext& frame)
{
    ID3D12GraphicsCommandList* const nativeCmdList = frame.cmd;
    ID3D12Resource* const            backBuffer    = frame.backBuffer;

    GpuMarker::End(nativeCmdList, m_gpuTimer.get(), GpuTimer::UI);
    GpuMarker::End(nativeCmdList, m_gpuTimer.get(), GpuTimer::Total);
    m_gpuTimer->Resolve(nativeCmdList);

    // ---- MCP dx12_imgui_screenshot: ImGui（パネル / ギズモ / 仮想カーソル）まで描き終えた後の
    //   バックバッファ全面を撮る。Present の直前なので、窓が背面 / 画面外 / 最小化でも撮れる
    //   （PrintWindow を使わない）。pending が立っているフレームだけ 1 命令も増やさない範囲で動く。
    if (Sub<McpIoState>().finalShot.pending && Sub<McpIoState>().finalShot.withImGui && !SceneBuilding())   // 覆いのフレームは撮らない（pending は残して、読み込み後の最初の絵で撮る）
    {
        const D3D12_RESOURCE_DESC bbd = backBuffer->GetDesc();
        CaptureFinalBackBufferRegion(nativeCmdList, backBuffer, 0, 0,
                                     static_cast<u32>(bbd.Width), bbd.Height, /*afterImGui=*/true);
    }

    m_commandList->TransitionResource(backBuffer, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
    m_commandList->Close();

    m_commandQueue->ExecuteCommandList(nativeCmdList);
    // multi-viewport: 引き出したフローティング窓(セカンダリスワップチェイン)の描画+Present。
    // メインリストのExecute後に呼ぶことで、メインリスト内で遷移したテクスチャの状態が正しく見える。
    m_imguiManager->RenderPlatformWindows();
    const auto perfPresentT0 = std::chrono::high_resolution_clock::now();
    sceneswitch::OnPresent();   // 段 0 の計測: Present の間隔と、窓を閉じる判定（計測していなければ atomic の読み取りだけ）
    { DX12_PROFILE_ZONE_N("Present");
      m_swapChain->Present(m_useVsync && !m_bgOptions.Active()); }
    m_frameResources->EndFrame(*m_commandQueue);
    m_perfPresentMs = std::chrono::duration<f32, std::milli>(
        std::chrono::high_resolution_clock::now() - perfPresentT0).count();

    // UI 自動テスト: Present 後にテストのコルーチンを進める(--ui-tests-run-all なら完走で終了要求)
    if (m_uiTests)
    {
        m_uiTests->PostRender();
        if (m_uiTests->WantsExit())
        {
            m_uiTestExitCode = m_uiTests->ExitCode();
            PostQuitMessage(0);
        }
    }

    // フェンス連動の遅延解放（DeferredRelease）。リモート側の「アップロードを積んだ
    // フレームだけ WaitIdle」方式より強い保証:
    //   - アップロードのあるフレームでも GPU 全停止しない（スポーン時のヒッチ無し）
    //   - メッシュ再生成/シーンClear/RT再作成など GpuResource 系の解放も
    //     フェンス完了までキューで保護される
    //   1. 今フレームでロードされたテクスチャのアップロードステージングを解放キューへ
    //   2. キュー内の未確定分に今フレームの Signal 値を刻む
    //   3. GPU が完了したフェンス値以下の分を実際に解放
    m_resourceManager->DeferPendingUploads();

    // 参照されなくなったシーン所有メッシュの回収。**Stamp より前**に走らせること:
    // ~Mesh が DeferredRelease へ積んだ分に今フレームの Signal 値が刻まれ、
    // GPU が今フレームを描き終えるまで実解放が待たれる。
    // ponytail: 60 フレームに 1 回。毎フレーム走らせても MeshRenderer の view を
    //           1 周するだけだが、これは「長時間の積み上がり」対策なので頻度は要らない。
    if (m_scene && (m_framesSinceStart % 60u) == 0u)
    {
        std::vector<const Mesh*> freed;
        m_scene->CollectUnusedMeshes(freed);
        // ★BLAS キャッシュのキーは Mesh*。外さないと、同じアドレスへ再確保された別メッシュが
        //   古い BLAS を掴んで「ラスタは正しいのにレイトレの影/反射だけ前の形」になる。
        if (m_rtScene)
            for (const Mesh* m : freed) m_rtScene->RemoveBlas(m);
        // パストレーサーの専用スナップショットは解放されたメッシュの VB / IB を指せない＝ジョブを中止する。
        if (m_ptHost && !freed.empty()) m_ptHost->Invalidate("シーンのメッシュが解放された");
    }

    DeferredRelease::Stamp(m_commandQueue->GetLastSignaledValue());
    DeferredRelease::Collect(m_commandQueue->GetCompletedValue());

    RecordPerfFrame();
}


constexpr u32 kReflProbeMaxCapturesPerFrame = 2;   // 1 フレームに撮る上限（1 個 = 6 回のシーン描画）

// ---------------------------------------------------------------------------
// 主ビューの後（RenderSplitViews の後）に呼ぶ。焼き待ち（wait=0）のプローブを撮る。
// ---------------------------------------------------------------------------
void Application::RenderReflectionProbeCaptures(RenderFrameContext& frame)
{
    if (!m_reflProbes || !m_reflProbes->IsReady() || !m_scene || frame.rtv.ptr == 0) return;

    if (m_editorCtx)   // Inspector のボタン
    {
        if (m_editorCtx->reflProbeCaptureAll) { m_editorCtx->reflProbeCaptureAll = false; RequestReflectionProbeCapture(entt::null); }
        if (m_editorCtx->reflProbeCaptureEntity != entt::null)
        {
            RequestReflectionProbeCapture(m_editorCtx->reflProbeCaptureEntity);
            m_editorCtx->reflProbeCaptureEntity = entt::null;
        }
        // Inspector の表示用（選択中 1 個分）
        m_editorCtx->reflProbeStatusEntity = entt::null;
        if (m_editorCtx->selectedEntity != entt::null)
        {
            const int s = m_reflProbes->FindSlot(m_editorCtx->selectedEntity);
            if (s >= 0)
            {
                const auto& sl = m_reflProbes->Slots()[s];
                m_editorCtx->reflProbeStatusEntity = m_editorCtx->selectedEntity;
                m_editorCtx->reflProbeStatusState = sl.captured ? 2 : 1;
                m_editorCtx->reflProbeAgeSec = sl.captured
                    ? static_cast<float>(ReflectionProbeSystem::NowSec() - sl.capturedAtSec) : 0.0f;
            }
        }
    }

    // ロード中・Play の切り替え中などは撮らない（レンダー状態が落ち着いてから）
    u32 done = 0;
    for (u32 i = 0; i < ReflectionProbeSystem::kMaxProbes && done < kReflProbeMaxCapturesPerFrame; ++i)
    {
        auto& s = m_reflProbes->Slots()[i];
        if (!s.used || !s.pending || s.wait > 0 || s.disabled) continue;
        CaptureReflectionProbe(frame, i);
        ++done;
    }
    if (done > 0)
    {
        // 撮影でバインドした RT / ビューポートを、バックバッファへ戻す（オーバーレイ / ImGui のため）
        m_commandList->SetRenderTarget(frame.rtv);
        m_commandList->SetViewportAndScissor(m_window->GetWidth(), m_window->GetHeight());
    }
}

void Application::CaptureReflectionProbe(RenderFrameContext& frame, u32 slot)
{
    using namespace DirectX;
    auto& sys = *m_reflProbes;
    auto& sl = sys.Slots()[slot];
    ID3D12GraphicsCommandList* const cmd = frame.cmd;

    // D3D のキューブ面の向き（IBLCommon.hlsli の DirectionFromFaceUV と同じ: +X,-X,+Y,-Y,+Z,-Z）
    static const f32 kFwd[6][3] = { {1,0,0}, {-1,0,0}, {0,1,0}, {0,-1,0}, {0,0,1}, {0,0,-1} };
    static const f32 kUp[6][3]  = { {0,1,0}, {0,1,0},  {0,0,-1}, {0,0,1}, {0,1,0}, {0,1,0} };

    const f32 farZ = (std::max)(frame.camFar, 100.0f);
    const XMVECTOR eye = XMLoadFloat3(&sl.pos);
    const XMMATRIX proj = XMMatrixPerspectiveFovLH(XM_PIDIV2, 1.0f, 0.05f, farZ);

    sys.BeginCapture(cmd);
    for (u32 f = 0; f < 6; ++f)
    {
        const XMMATRIX view = XMMatrixLookToLH(eye, XMVectorSet(kFwd[f][0], kFwd[f][1], kFwd[f][2], 0.0f),
                                               XMVectorSet(kUp[f][0], kUp[f][1], kUp[f][2], 0.0f));
        ViewDesc v{};
        v.name = "reflectionProbe";
        XMStoreFloat4x4(&v.view, view);
        XMStoreFloat4x4(&v.proj, proj);
        XMStoreFloat4x4(&v.viewProj, view * proj);
        v.viewProjJittered = v.viewProj;   // ジッタなし（TAA は主ビューだけ）
        v.position = sl.pos;
        v.nearZ = 0.05f;
        v.farZ  = farZ;
        v.width = v.height = ReflectionProbeSystem::kCaptureSize;
        v.sceneColor    = sys.CaptureColor();
        v.depth         = sys.CaptureDepth();
        v.depthDsv      = sys.CaptureDsv();
        v.depthSrvIndex = DescriptorHeap::kInvalidIndex;   // 深度を読む機能は無い
        v.perFrameCB    = sys.FaceCB(f);                   // 面ごとに専用（共有すると先に記録した面まで巻き込む）
        v.outputToBackBuffer = false;
        v.output = nullptr;                                // トーンマップしない: sceneColor（線形 HDR）をそのまま使う
        // 空 + 不透明 + 影マップ（主ビューが作った物を読む）。ポスト・SSR・パーティクル・フォグは掛けない。
        v.features   = kViewSkybox;
        v.primary    = false;
        v.isGameView = true;
        v.noReflectionProbes = true;                       // 自分自身のキューブ（前回分）を映さない
        RenderView(v, frame);
        sys.CopyFace(cmd, f);
    }
    sys.EndCapture(cmd, slot);

    sl.captured = true;
    sl.pending = false;
    sl.capturedPos = sl.pos;
    sl.capturedAtSec = ReflectionProbeSystem::NowSec();
    ++sl.captureCount;
}

// ---------------------------------------------------------------------------
// カメラのレンダーターゲット（CameraRenderTarget。材質のテクスチャ "rt:<name>" で貼る）。
// 主ビュー / 画面分割の後に、有効なカメラの視点を ViewDesc に詰めて RenderView で描く（資源は SyncCameraRenderTargets が用意）。
// 主ビューが読むのは前フレームまでの絵（1 フレーム遅れ）。LDR 出力は常に PIXEL_SHADER_RESOURCE で置かれ、描くときだけ RENDER_TARGET。
// ---------------------------------------------------------------------------
void Application::RenderCameraRenderTargets(RenderFrameContext& frame)
{
    using namespace DirectX;
    if (!m_camRt || m_camRt->UsedCount() == 0 || !m_scene || frame.rtv.ptr == 0) return;
    if (!(m_isGameMode || m_engineMode == EngineMode::Playing)) return;
    if (!m_postProcess || !m_postProcess->IsReady()) return;

    auto& reg = m_scene->GetRegistry();
    ++m_camRtFrameNo;
    bool drew = false;

    for (u32 i = 0; i < camrt::kMaxTargets; ++i)
    {
        CameraRenderTargetPool::Slot* s = m_camRt->At(i);
        if (!s || !s->Ready()) continue;
        if (!camrt::ShouldRender(s->enabled, s->every, s->counter)) continue;

        const entt::entity e = static_cast<entt::entity>(s->owner);
        if (!reg.valid(e)) continue;
        const auto* cam = reg.try_get<CameraComponent>(e);
        const auto* tf  = reg.try_get<Transform>(e);
        if (!cam || !tf) continue;

        // 位置・向きは親階層込みのワールド行列から取る（親にアタッチしたカメラ・動くカメラに追従）。
        const XMMATRIX world = (tf->parent != entt::null) ? ComputeWorldMatrix(reg, e) : tf->GetWorldMatrix();
        const XMVECTOR eye = world.r[3];
        const XMVECTOR fwd = XMVector3Normalize(world.r[2]);
        const XMVECTOR up  = XMVector3Normalize(world.r[1]);
        if (!(XMVectorGetX(XMVector3LengthSq(fwd)) > 0.5f) || !(XMVectorGetX(XMVector3LengthSq(up)) > 0.5f)) continue;   // 縮退（スケール 0 / NaN）
        const XMMATRIX view = XMMatrixLookToLH(eye, fwd, up);

        const u32 w = s->width, h = s->height;
        const f32 aspect = static_cast<f32>(w) / static_cast<f32>(h);
        const f32 nearZ = (std::max)(cam->nearClip, 0.001f);
        const f32 farZ  = (std::max)(cam->farClip, nearZ + 0.01f);
        const bool ortho = (cam->projection == CameraProjection::Orthographic);
        const XMMATRIX proj = ortho
            ? XMMatrixOrthographicLH(2.0f * cam->orthoSize * aspect, 2.0f * cam->orthoSize, nearZ, farZ)
            : XMMatrixPerspectiveFovLH(XMConvertToRadians(std::clamp(cam->fovDegrees, 5.0f, 150.0f)), aspect, nearZ, farZ);

        ViewDesc v{};
        v.name = "cameraRenderTarget";
        XMStoreFloat4x4(&v.view, view);
        XMStoreFloat4x4(&v.proj, proj);
        XMStoreFloat4x4(&v.viewProj, view * proj);
        v.viewProjJittered = v.viewProj;   // ジッタなし（TAA は主ビューだけ）
        XMStoreFloat3(&v.position, eye);
        v.nearZ = nearZ;
        v.farZ  = farZ;
        v.orthographic = ortho;
        v.width  = w;
        v.height = h;
        v.sceneColor    = s->hdr.get();
        v.depth         = s->depth.Get();
        v.depthDsv      = s->dsv;
        v.depthSrvIndex = DescriptorHeap::kInvalidIndex;   // 深度を読む機能は無い
        v.perFrameCB    = s->frameCB.get();                // ビューごとに専用（共有すると先に記録したビューまで巻き込む）
        v.outputToBackBuffer = false;
        v.output = s->ldr.get();                           // トーンマップ + ガンマ済みの LDR。出口で PIXEL_SHADER_RESOURCE
        v.outX = 0;  v.outY = 0;  v.outW = w;  v.outH = h;
        // 空 + 不透明 + ワールドスプライト + 影マップ（主ビューが作った物を読む）。
        // TAA / SSAO / SSR / DXR / ブルーム / フォグ / パーティクルは掛けない。
        v.features   = kViewSkybox | kViewWorldSprites;
        v.primary    = false;
        v.isGameView = true;

        // この RT を描いている間、この RT を参照する材質は黒へ差し替える（読みながら書く事故を避ける）。
        m_camRtWriting = s->name;
        RenderView(v, frame);
        m_camRtWriting.clear();

        ++s->renderedCount;
        s->lastRenderedFrame = m_camRtFrameNo;
        if (auto* crt = reg.try_get<CameraRenderTarget>(e)) ++crt->_renderedCount;
        drew = true;
    }

    if (drew)
    {
        // 描画で切り替えた RT / ビューポートを、バックバッファ全体へ戻す（オーバーレイ / ImGui のため）。
        m_commandList->SetRenderTarget(frame.rtv);
        m_commandList->SetViewportAndScissor(m_window->GetWidth(), m_window->GetHeight());
    }
}

} // namespace dx12e
