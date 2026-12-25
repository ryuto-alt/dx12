// VfxFeature（W1-BD4 / UnoFX）: 描画ステージのフックに載る IRenderFeature。
//   AfterDepthPrepass で粒子を進め（シミュレーションを描画パスから切り離す。主ビューだけ。副ビューは同じプールを読むだけ）、
//   AfterTranslucent で描く（BD-VFX の帯の先頭）。登録は FeatureList.inc の lane-B ブロック。
#include "renderer/RenderStageHooks.h"
#include "renderer/StagePriority.h"
#include "renderer/vfx/VfxSystem.h"

namespace dx12e
{
namespace
{
class VfxFeature final : public IRenderFeature
{
public:
    const char* Name() const override { return "UnoFX"; }
    // W2-D3: BeforeShadows では velocity.write のエミッタがあるときだけ速度プリパスを要求する（コマンドは記録しない）
    StageMask   Stages() const override { return StageBit(Stage::BeforeShadows) | StageBit(Stage::AfterDepthPrepass) | StageBit(Stage::AfterTranslucent) | StageBit(Stage::PostPostUber); }
    i32         Priority(Stage s) const override
    {
        if (s == Stage::BeforeShadows || s == Stage::PostPostUber) return stage_priority::kDefault_Vfx.lo;
        return s == Stage::AfterDepthPrepass ? stage_priority::kAfterDepthPrepass_VfxSim.lo
                                             : stage_priority::kAfterTranslucent_Vfx.lo;
    }
    void Record(Stage s, StageCtx& ctx) override
    {
        if (s == Stage::BeforeShadows) m_sys.RequestVelocity(ctx);
        else if (s == Stage::AfterDepthPrepass) { if (ctx.primary) m_sys.Update(ctx); }
        else if (s == Stage::PostPostUber) m_sys.DrawScreen(ctx);
        else m_sys.Draw(ctx);
    }
    u64 VramBytes() const override { return m_sys.VramBytes(); }
    // 何も出さないフレームはコマンドを 1 つも記録しない（FeatureRegistry の Empty() / Run() が Active を見る。W2-D2 で override にした）
    bool Active(Stage s) const override
    {
        if (s == Stage::BeforeShadows) return m_sys.WantsVelocity();
        if (s == Stage::PostPostUber) return m_sys.WantsScreen();
        return s == Stage::AfterDepthPrepass ? m_sys.WantsUpdate() : m_sys.WantsDraw();
    }

private:
    vfx::VfxSystem m_sys;
};
} // namespace

std::unique_ptr<IRenderFeature> MakeVfxFeature() { return std::make_unique<VfxFeature>(); }

} // namespace dx12e
