// W2-C4: AppAccess::ScreenSpaceShadowRun の本体（CF の所有。lane_c の cf ブロックで登録）。
//   RT の画面パスの直後に ApplicationRender.cpp（RQ-C17）が呼ぶ。ContactShadowPass::Generate（mode 1）が預けた入力で、
//   灯ごとに掃いて RGBA8 へ詰める。結果は AfterDepthPrepass の機能（MakeScreenSpaceShadowFeature）が t11 の差し込み口へ渡す。
//   フォワードが G/B/A を読む条件（t11 == m_contactLocalSrv）もここで揃える。
//   預けた深度が主ビューの深度でないとき（副ビュー）は何もしない（白＝影なしのまま）。
#include "core/ApplicationInternal.h"
#include "core/AppAccess.h"
#include "graphics/DescriptorHeap.h"
#include "graphics/GpuMarker.h"
#include "graphics/GpuTimer.h"
#include "renderer/ContactShadowPass.h"
#include "renderer/RtScreenPass.h"
#include "renderer/ScreenSpaceShadowPass.h"

namespace dx12e
{

void AppAccess::ScreenSpaceShadowRun(Application& app, ID3D12GraphicsCommandList* cmd, u32 /*frameIndex*/)
{
    if (!app.m_contactShadowPass || !app.m_srvHeap || !app.m_depthBuffer || app.m_depthSrvIndex == DescriptorHeap::kInvalidIndex) return;
    ScreenSpaceShadowPass* sss = app.m_contactShadowPass->Sss();
    if (!sss || !sss->Staged().valid) return;
    if (sss->Staged().depthSrv.ptr != app.m_srvHeap->GetGpuHandle(app.m_depthSrvIndex).ptr) return;
    u32 rtSun = ScreenSpaceShadowPass::kInvalid;
    if (app.m_rtScreenPass)
    {
        rtSun = app.m_rtScreenPass->LastShadowSrv(app.m_perfTotalFrames);
        // RT の太陽影は PS 読みの状態で返る。CSPack（compute）が t4 で読むので PS|NON_PS へ遷移させる。
        if (rtSun != ScreenSpaceShadowPass::kInvalid) app.m_rtScreenPass->MakeShadowComputeReadable(cmd);
    }
    GpuMarker::Begin(cmd, app.m_gpuTimer.get(), GpuTimer::ScreenShadow);
    const u32 srv = sss->Run(cmd, app.m_depthBuffer.Get(), rtSun);
    GpuMarker::End(cmd, app.m_gpuTimer.get(), GpuTimer::ScreenShadow);
    if (srv != ScreenSpaceShadowPass::kInvalid) app.m_contactLocalSrv = srv;
}

} // namespace dx12e
