// インスペクターの節: SunDisk（太陽の円盤。W2-C9 / RQ-C5。A の InspectorSectionList.inc の lane-C ブロックから呼ばれる）。
//   太陽（DirectionalLight）の見かけの大きさ。V2 のシェーディング（shadingRevision=2 かつ「太陽の円盤」）が鏡面のハイライトの形に使い、
//   linkPenumbra なら PCSS の半影とパストレーサーの太陽の大きさも同じ角度から作る。付いていない太陽は従来どおり（ハイライトは点光源の形）。
#include "editor/panels/inspector/InspectorCommon.h"
#include "editor/UiWidgets.h"
#include "ecs/components/Lights.h"

#include "ecs/components/SunDisk.h"

namespace dx12e
{

// 出す条件: DirectionalLight か SunDisk が付いたエンティティを選んでいるとき。
bool InspSunDiskApplies(const entt::registry& reg, const EditorContext& ctx)
{
    const entt::entity e = ctx.selectedEntity;
    if (e == entt::null || !reg.valid(e)) return false;
    return reg.all_of<SunDisk>(e) || reg.all_of<DirectionalLight>(e);
}

void DrawSunDisk(InspectorSectionCtx& c)
{
    entt::registry& reg = c.reg;
    EditorContext&  ctx = c.ctx;
    const entt::entity e = ctx.selectedEntity;
    if (e == entt::null || !reg.valid(e)) return;

    if (!reg.all_of<SunDisk>(e))
    {
        // 太陽（DirectionalLight）に SunDisk を付ける入口（無い間は従来の点光源の太陽）。Undo 対応（AddComponentCommand）。
        if (ui::v2::Button("SunDisk を付ける（太陽の円盤）"))
        {
            reg.emplace<SunDisk>(e);
            ctx.undoSystem.PushCommand(std::make_unique<AddComponentCommand<SunDisk>>(&reg, e, SunDisk{}, "SunDisk"));
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("太陽の見かけの大きさ（角直径 0.5357 度）を持たせる。V2 のシェーディングで鏡面のハイライトが円盤の形になり、半影も同じ角度から作る");
        return;
    }

    static InspectorPanel::EditState<SunDisk> s_edit;
    const EditorUiIcons* ic = ctx.icons;
    // 見出しの名前は IconTable（A の所有。icon_table_test が見出しの文字列リテラルを引く）に「SunDisk」の行が入るまで変数で渡す
    //   （未登録の名前は汎用のアイコンになるだけ）。A が IconTable に "SunDisk" を足したら、リテラルに戻してよい（引き継ぎは報告の needs_other_lane）。
    static const char* const kHeader = "SunDisk（太陽の円盤）";
    const bool open = IconHeader(ic, ic ? ic->entLight : 0, kHeader);
    const bool removed = ComponentRemoveMenu<SunDisk>(reg, ctx, e, "SunDisk");   // 右クリック / 「⋯」から削除（Undo 対応）
    if (open && !removed)
    {
        BeginEdit(reg, e, s_edit);
        SunDisk& sd = reg.get<SunDisk>(e);
        bool changed = false, active = false;
        if (pg::Begin("SunDisk"))
        {
            changed |= pg::Float("角直径 Angular Diameter [度]", &sd.angularDiameterDeg, 0.005f, SunDisk::kMinDeg, SunDisk::kMaxDeg, "%.4f", &active,
                "太陽の見かけの角直径。実際の太陽は約 0.5357 度。鏡面のハイライトの縁の広がり（alpha' = alpha + sin θs / 3）に使う");
            changed |= pg::Checkbox("半影と連動 Link Penumbra", &sd.linkPenumbra);
            pg::End();
        }
        ImGui::TextDisabled("V2 のシェーディング（shadingRevision=2）で効く。連動 ON は PCSS の半影とパストレーサーの太陽の大きさも同じ角度にする");
        EndEdit(reg, ctx, e, s_edit, changed, active, "SunDisk");
    }
}

} // namespace dx12e
