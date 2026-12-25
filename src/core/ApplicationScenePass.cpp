// ===========================================================================
// Application: シーンの本パス（RenderSceneMeshes / DrawWorldSprites）
// ---------------------------------------------------------------------------
// ApplicationRender.cpp から関数単位で逐語に移した実装 TU（docs/REFACTOR_MAP.md の R5）。
// 共有の include / 入れ子型 / 補助関数は ApplicationRenderInternal.h。
// ===========================================================================
#include "core/ApplicationRenderInternal.h"

namespace dx12e
{
using namespace appdetail;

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
    // 非表示 / 無効は描画リスト（BuildDrawList）と同じ条件: 目のアイコンは編集モードだけ、「有効」は Play でも。親の印も効く。
    const bool hideActive     = m_engineMode == EngineMode::Editor && !m_isGameMode && eflags::AnyOf<EditorHidden>(sreg);
    const bool disabledActive = eflags::AnyOf<EntityDisabled>(sreg);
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
        if (hideActive && eflags::IsHidden(sreg, e)) continue;
        if (disabledActive && eflags::IsDisabled(sreg, e)) continue;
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

} // namespace dx12e
