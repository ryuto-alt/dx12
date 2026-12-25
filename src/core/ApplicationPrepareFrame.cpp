// ===========================================================================
// Application: フレームの準備（PrepareFrame）
// ---------------------------------------------------------------------------
// ApplicationRender.cpp から関数単位で逐語に移した実装 TU（docs/REFACTOR_MAP.md の R5）。
// 共有の include / 入れ子型 / 補助関数は ApplicationRenderInternal.h。
// ===========================================================================
#include "core/ApplicationRenderInternal.h"
#include "renderer/QualityLimits.h"
#include "renderer/TaaJitter.h"
#include "renderer/vfx/VfxRuntime.h"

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

} // namespace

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

    // 時間をかけて描く撮影（accumulate）の k 枚目の値。平均の最中でなければ、何もしない値になる
    const McpFinalShot& accumShot = Sub<McpIoState>().finalShot;
    const bool shotAccum = accumShot.Accumulating();
    vfx::Runtime::Get().SetShot(shotAccum ? vfx::MakeShotSample(accumShot.accum, static_cast<u32>(accumShot.accumIndex)) : vfx::ShotSample{});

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
            // 解像度の切り替えが控えている間（決定論の撮影の直後など、数フレーム）は作成を始めない。すぐ捨てる機能を作るだけで、絵は同じ TAA。
            // （オフスクリーン撮影の間は UpdateRenderResolution がこれらを更新しないので見ない）
            const bool resizePending = !Sub<McpIoState>().finalShot.OffscreenActive()
                                    && (m_renderResFlush || m_renderResizeSettle > 0
                                        || m_pendingRenderW != m_renderW || m_pendingRenderH != m_renderH);
            // 起動直後、ビューの大きさが決まる前の仮の大きさ（16x16）でも作成を始めない。NGX が InvalidParameter で失敗し、
            // 1 回の失敗で DLSS が無効になるので、その起動の間ずっと TAA のままになる。
            constexpr u32 kMinDlssSide = 128;
            const bool tooSmall = (std::min)({m_renderW, m_renderH, m_postW, m_postH}) < kMinDlssSide;
            const bool holdStart = resizePending || tooSmall;
            const bool ready = m_upscaler->PrepareDlssFeature(m_commandQueue->GetQueue(),
                AppAccess::DrsDlssQuality(upscale::ClampQuality(qualitytuning::DlssQuality(taaCfg.dlssQuality, m_postW, m_postH))), [this]() { m_commandQueue->WaitIdle(); }, !holdStart);
            if (!ready)
            {
                dlssBuilding = m_upscaler->DlssFeatureBuilding() || holdStart;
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
        && (m_scene->GetSsrSettings().enabled || m_scene->GetSsgiSettings().enabled || AppAccess::SsilvbWanted(*this));
    // ★FU-E-23: RT 影デノイザ / RT-AO / RT 反射も速度プリパスを要求する（velocityPrepass の条件と揃えること。renderer/VelocityPolicy.h）。
    //   ここに入れないと前ワールド VB が無いまま速度パスが個別ドローへ落ち、フォワードの自動インスタンシングと Z がずれて大きな面が欠ける。
    PrepareFrameVelocityInputs velIn;
    velIn.taaActive = taaActive;
    velIn.ssGiWantsPrepass = ssGiWantsPrepass;
    velIn.ssrEnabled = m_scene->GetSsrSettings().enabled;
    velIn.ssgiEnabled = m_scene->GetSsgiSettings().enabled || AppAccess::SsilvbWanted(*this);   // SSILVB も同じ入力（速度 + G-Buffer）を使う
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
    if (shotAccum && taaViewOk)   // 画素の中を samples 個の位置で埋める（平均すると、そのまま縁の階段が消える）
    {
        const TaaJitterNdc j = ComputeTaaJitterNdc(static_cast<u32>(accumShot.accumIndex), rW, rH, 1.0f);
        m_taaJitterNdc = accumShot.accum.samples > 1 ? XMFLOAT2{j.x, j.y} : XMFLOAT2{0.0f, 0.0f};
    }
    const XMFLOAT2 jitterNdc = m_taaJitterNdc;

    // ラスタライズ用（ジッタあり）と、計算用（ジッタなし）を明確に分ける。
    //   camVPJ … 深度プリパス/フォワード/パーティクル/スプライト＝実際に画を出すもの全部
    //   camVP  … 再投影・深度線形化・太陽投影・カスケード分割・ピッキング＝ジッタ厳禁のもの
    const XMMATRIX camVP  = m_camera->GetViewProjMatrix();
    const XMMATRIX camVPJ = (taaActive || shotAccum)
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

} // namespace dx12e
