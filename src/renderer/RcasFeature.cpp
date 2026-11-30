// RcasFeature（W2-BD-B7）: TAAU の後の RCAS（Rcas.hlsl）を AfterUpscale（表示解像度）で書く IRenderFeature。
//   TaaPass::Resolve が TAAU のとき RCAS の出力テクスチャの SRV を返し、書き込みはここで行う
//   （RCAS は GpuTimer::Upscale の区間に入れる。Taa の区間と重ならない）。
//   RCAS はトーンマップ前の HDR へ「可逆のトーンマップ x / (1 + max(rgb))」の中で当てる（Rcas.hlsl）。履歴は鮮鋭化しない。
//   このフレームに RCAS が要るか = TaaPass::PendingRcasOwner() が非 null（TAAU のフレームだけ。それ以外はスコープも記録されない）。
#include "renderer/RenderStageHooks.h"
#include "renderer/StagePriority.h"
#include "renderer/TaaPass.h"
#include "graphics/GpuTimer.h"

#include <memory>

namespace dx12e
{
namespace
{
class Impl final : public IRenderFeature
{
public:
    Impl() { TaaPass::SetRcasFeatureAlive(true); }
    ~Impl() override { TaaPass::SetRcasFeatureAlive(false); }

    const char* Name() const override { return "Rcas"; }
    StageMask Stages() const override { return StageBit(Stage::AfterUpscale); }
    i32 Priority(Stage) const override { return stage_priority::kDefault_BdB.lo; }   // 帯 200
    bool Active(Stage s) const override { return s == Stage::AfterUpscale && TaaPass::PendingRcasOwner() != nullptr; }

    void Record(Stage s, StageCtx& ctx) override
    {
        if (s != Stage::AfterUpscale || !ctx.cmd) return;
        TaaPass* taa = TaaPass::PendingRcasOwner();
        if (!taa) return;
        if (ctx.timer) ctx.timer->Begin(ctx.cmd, GpuTimer::Upscale);
        taa->RecordRcas(ctx.cmd);
        if (ctx.timer) ctx.timer->End(ctx.cmd, GpuTimer::Upscale);
    }
};
} // namespace

std::unique_ptr<IRenderFeature> MakeRcasFeature() { return std::make_unique<Impl>(); }

} // namespace dx12e
