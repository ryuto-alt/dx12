// ===========================================================================
// Application: 影と深度のパス（RenderDepthOnlyScene / ComputeCascades）
// ---------------------------------------------------------------------------
// ApplicationRender.cpp から関数単位で逐語に移した実装 TU（docs/REFACTOR_MAP.md の R5）。
// 共有の include / 入れ子型 / 補助関数は ApplicationRenderInternal.h。
// ===========================================================================
#include "core/ApplicationRenderInternal.h"

namespace dx12e
{
using namespace appdetail;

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

} // namespace dx12e
