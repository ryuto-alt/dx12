// インスペクターの節: VFX（UnoFX の VfxComponent）。登録は InspectorSectionList.inc の lane-B ブロック。
//   値は VfxSystem が毎フレーム読むので、変えるとその場で絵に出る。編集は 1 ドラッグ = Undo 1 件（BeginEdit / EndEdit）。
#include "editor/panels/inspector/InspectorCommon.h"
#include "editor/UiWidgets.h"
#include "ecs/components/VfxComponent.h"

namespace dx12e
{

bool InspVfxApplies(const entt::registry& reg, const EditorContext& ctx)
{
    const entt::entity e = ctx.selectedEntity;
    return e != entt::null && reg.valid(e) && reg.all_of<VfxComponent>(e);
}

void DrawVfx(InspectorSectionCtx& c)
{
    entt::registry& reg = c.reg;
    EditorContext&  ctx = c.ctx;
    const entt::entity e = ctx.selectedEntity;
    if (e == entt::null || !reg.valid(e) || !reg.all_of<VfxComponent>(e)) return;

    static InspectorPanel::EditState<VfxComponent> s_edit;
    const EditorUiIcons* ic = ctx.icons;
    const bool open = IconHeader(ic, ic ? ic->entEmpty : 0, "エフェクト（UnoFX）");
    const bool removed = ComponentRemoveMenu<VfxComponent>(reg, ctx, e, "Vfx");
    if (!open || removed) return;

    BeginEdit(reg, e, s_edit);
    VfxComponent& v = reg.get<VfxComponent>(e);
    bool changed = false, active = false;
    ImGui::TextWrapped("%s", v.asset.empty() ? "（.uvfx が未設定）" : v.asset.c_str());
    if (pg::Begin("Vfx"))
    {
        changed |= pg::Checkbox("周りを照らす", &v.lights, "エフェクトの光（.uvfx の lights）で床や壁を照らす。古いシーンのものは OFF");
        changed |= pg::Checkbox("画面を揺らす・光らせる", &v.screen, "エフェクトの画面の反応（.uvfx の screen: 揺れ・閃光・暗転・放射ぼけ・色ずれ・スロー）。スローは Play 中だけ");
        changed |= pg::Checkbox("自動で再生", &v.autoplay, "OFF なら最初のコマで止めて置く");
        changed |= pg::Float("再生速度", &v.timeScale, 0.01f, 0.0f, 10.0f, "%.2f", &active, "1 が等速。0 で止まる");
        int seed = static_cast<int>(v.seed & 0x7FFFFFFFu);
        if (pg::Int("乱数の種", &seed, 1.0f, 0, 0x7FFFFFFF, &active, "同じ種なら同じ形になる。変えると最初から再生し直す"))
        {
            v.seed = static_cast<u32>(seed); changed = true;
        }
        pg::End();
    }
    EndEdit(reg, ctx, e, s_edit, changed, active, "Vfx");
}

} // namespace dx12e
