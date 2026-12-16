// ===========================================================================
// Application: 反射プローブの撮影・カメラ RT・分割ビュー
// ---------------------------------------------------------------------------
// ApplicationRender.cpp から関数単位で逐語に移した実装 TU（docs/REFACTOR_MAP.md の R5）。
// 共有の include / 入れ子型 / 補助関数は ApplicationRenderInternal.h。
// ===========================================================================
#include "core/ApplicationRenderInternal.h"

namespace dx12e
{
using namespace appdetail;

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
