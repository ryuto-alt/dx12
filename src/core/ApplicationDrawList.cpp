// ===========================================================================
// Application: 描画リストの構築（BuildDrawList）と遮蔽カリングの状態 JSON
// ---------------------------------------------------------------------------
// ApplicationRender.cpp から関数単位で逐語に移した実装 TU（docs/REFACTOR_MAP.md の R5）。
// 共有の include / 入れ子型 / 補助関数は ApplicationRenderInternal.h。
// ===========================================================================
#include "core/ApplicationRenderInternal.h"

namespace dx12e
{
using namespace appdetail;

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

} // namespace dx12e
