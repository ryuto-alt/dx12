// ===========================================================================
// Application: フレーム定数・ライト・デカールの収集
// ---------------------------------------------------------------------------
// ApplicationRender.cpp から関数単位で逐語に移した実装 TU（docs/REFACTOR_MAP.md の R5）。
// 共有の include / 入れ子型 / 補助関数は ApplicationRenderInternal.h。
// ===========================================================================
#include "core/ApplicationRenderInternal.h"

namespace dx12e
{
using namespace appdetail;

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

} // namespace dx12e
