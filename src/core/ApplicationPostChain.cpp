// ===========================================================================
// Application: ポストチェーン（RenderPostChain）
// ---------------------------------------------------------------------------
// ApplicationRender.cpp から関数単位で逐語に移した実装 TU（docs/REFACTOR_MAP.md の R5）。
// 共有の include / 入れ子型 / 補助関数は ApplicationRenderInternal.h。
// ===========================================================================
#include "core/ApplicationRenderInternal.h"
#include "renderer/FrameAccumPass.h"
#include "renderer/QualityLimits.h"

namespace dx12e
{
using namespace appdetail;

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
                invVpT, prevVpT, rW, rH, AppAccess::DrsTaaSettings(taaCfg));   // 動的解像度の間は TAAU で解く（それ以外は写しのまま）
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
            df.quality   = AppAccess::DrsDlssQuality(upscale::ClampQuality(qualitytuning::DlssQuality(taaCfg.dlssQuality, m_postW, m_postH)));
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
        if (auto& shot = Sub<McpIoState>().finalShot; shot.Accumulating() && !shot.captured)   // 時間をかけて描く撮影: ここまでの線形の色を平均し、後段は平均した絵を受け取る
        {
            auto& pass = Sub<McpIoState>().frameAccum;
            if (!pass) pass = std::make_shared<FrameAccumPass>();
            const u32 src = static_cast<u32>((curSceneSrv.ptr - m_srvHeap->GetGpuHandle(0).ptr) / m_srvHeap->GetDescriptorSize());
            const u32 o = pass->Add(*m_graphicsDevice, nativeCmdList, *m_srvHeap, PathResolver::ShaderDirW(), src, pW, pH, static_cast<u32>(shot.accumIndex), shot.accumErr);
            m_commandList->SetDescriptorHeap(m_srvHeap->GetHeap());
            if (o != DescriptorHeap::kInvalidIndex) curSceneSrv = m_srvHeap->GetGpuHandle(o);
            ppApplied.fxaaOn = false;
        }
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

} // namespace dx12e
