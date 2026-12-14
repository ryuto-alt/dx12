// ===========================================================================
// Application: カメラのレンダーターゲット（CameraRenderTarget。材質のテクスチャ "rt:<name>" で貼る）
//   ・SyncCameraRenderTargets   … カメラの要求 → CameraRenderTargetPool のスロット（Run ループのフレーム外・必要なときだけ WaitIdle）
//   ・描画（RenderCameraRenderTargets）は RenderFrameContext が ApplicationRender.cpp の中で定義されているため、そちらにある
//   ・材質への貼り付けは ApplicationPipeline.cpp の EnsureMaterialOverrideSrv（rt: を解決する）
// ★CameraRenderTarget が 1 つも無いシーンでは m_camRt が作られず、描画コマンドは 1 命令も増えない。
// ★Play と配布ビルドだけ。エディタの編集中は資源も確保しない（材質は黒のまま）。
// ===========================================================================
#include "core/ApplicationInternal.h"
#include "ecs/components/CameraComponent.h"
#include "ecs/components/CameraRenderTarget.h"
#include "ecs/components/Transform.h"

#include "ecs/EditorFlags.h"

namespace dx12e
{
using namespace appdetail;

void Application::SyncCameraRenderTargets()
{
    // ★WaitIdle はしない（設計書 §4.4）。資源は DeferredRelease でフェンス連動に返し、スロットの再利用は退役フェンスの完了後。
    //   シーン切替の窓で GPU を丸ごと待っていた（実測 4.3 ms ほか）のをやめる。
    const CameraRenderTargetPool::Fence fence{
        m_commandQueue ? m_commandQueue->GetCompletedValue() : ~0ull,
        m_commandQueue ? m_commandQueue->GetLastSignaledValue() : 0ull };
    const bool playing = (m_isGameMode || m_engineMode == EngineMode::Playing) && m_scene && m_graphicsDevice && m_srvHeap;
    if (!playing)
    {
        if (m_camRt) m_camRt->ReleaseAll(fence);   // 停止 / ランチャー: 資源を持ち越さない
        m_camRtSceneGen = -1;
        return;
    }

    auto& reg = m_scene->GetRegistry();
    std::vector<camrt::Request> reqs;
    for (auto [e, crt, cam, tf] : reg.view<const CameraRenderTarget, const CameraComponent, const Transform>().each())
    {
        (void)cam; (void)tf;
        if (crt.name.empty()) continue;
        camrt::Request r;
        r.name    = crt.name;
        r.width   = crt.width;
        r.height  = crt.height;
        r.enabled = crt.enabled && !eflags::IsDisabled(reg, e);
        r.every   = crt.everyNFrames;
        r.owner   = static_cast<u32>(e);
        reqs.push_back(std::move(r));
    }
    if (reqs.empty() && !m_camRt) return;   // 使っていないシーン: 何も確保しない

    if (!m_camRt)
    {
        m_camRt = std::make_unique<CameraRenderTargetPool>();
        m_camRt->Initialize(*m_graphicsDevice, m_srvHeap.get());
    }

    // シーンが作り直された（open_scene / Play の開始・停止 / ランタイムのシーン切替）: 前のシーンの RT は捨てる。
    // 同じ名前のカメラが次のシーンにあっても、前のシーンの最後の絵を持ち越さない。
    if (m_camRtSceneGen != m_sceneGeneration)
    {
        m_camRt->ReleaseAll(fence);
        m_camRtSceneGen = m_sceneGeneration;
    }
    // 持ち主のカメラが消えた / CameraRenderTarget を外した（シーン切替で registry ごと作り直された場合を含む）スロットは捨てる。
    for (u32 i = 0; i < camrt::kMaxTargets; ++i)
    {
        const auto* s = m_camRt->At(i);
        if (!s || !s->used) continue;
        const entt::entity owner = static_cast<entt::entity>(s->owner);
        if (!reg.valid(owner) || !reg.all_of<CameraRenderTarget, CameraComponent>(owner))
            m_camRt->ReleaseSlot(i, fence);
    }

    m_camRt->Sync(reqs, fence);

    // ready の旗をコンポーネントへ返す（Lua の getRenderTarget / テスト用）
    for (auto [e, crt] : reg.view<CameraRenderTarget>().each())
    {
        const auto* s = crt.name.empty() ? nullptr : m_camRt->Find(crt.name);
        crt._ready = s && s->owner == static_cast<u32>(e);
    }
}

} // namespace dx12e
