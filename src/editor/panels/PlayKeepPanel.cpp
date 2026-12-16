#include "editor/panels/PlayKeepPanel.h"

#include "editor/EditorContext.h"
#include "editor/EditorTheme.h"
#include "editor/PlayKeepWorld.h"
#include "editor/UiWidgets.h"
#include "editor/UiWidgetsGg.h"
#include "gui/VirtualInputImGui.h"
#include "scene/Scene.h"

#pragma warning(push)
#pragma warning(disable: 4201)
#include <imgui.h>
#pragma warning(pop)

#include <string>

namespace dx12e
{

namespace
{
constexpr const char* kModalId = "Play 中の変更を残しますか##PlayKeep";
}

void RenderPlayKeepModal(EditorContext& ctx, Scene* scene)
{
    auto& pk = ctx.playKeep;
    if (!pk.modalOpen) return;
    if (pk.pending.empty()) { pk.modalOpen = false; return; }

    if (!ImGui::IsPopupOpen(kModalId)) ImGui::OpenPopup(kModalId);
    const ImVec2 c = ImGui::GetMainViewport()->GetCenter();
    ImGui::SetNextWindowPos(c, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ui::Px(760.0f, 0.0f), ImGuiCond_Appearing);
    if (!ui::BeginModal(kModalId, ImGuiWindowFlags_AlwaysAutoResize)) return;

    ImGui::TextUnformatted("Play 中に変えた値を、編集シーンへ反映できます。残したものは 1 回の Undo で戻せます。");
    ImGui::Spacing();

    // 行数に合わせる（空白だらけにしない）。多いときは画面の半分までで、中をスクロール
    const float rowsH = static_cast<float>(pk.pending.size() + 1) * ImGui::GetFrameHeightWithSpacing() + ui::Px(12.0f);
    const float listH = (std::min)((std::min)(ImGui::GetMainViewport()->Size.y * 0.5f, ui::Px(420.0f)), rowsH);
    if (ImGui::BeginChild("##pkList", ImVec2(0.0f, listH), false))
    {
        if (ImGui::BeginTable("##pkTable", 4, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY))
        {
            ImGui::TableSetupColumn("##keep", ImGuiTableColumnFlags_WidthFixed, ui::Px(28.0f));
            ImGui::TableSetupColumn("エンティティ", ImGuiTableColumnFlags_WidthFixed, ui::Px(170.0f));
            ImGui::TableSetupColumn("部品 / 項目", ImGuiTableColumnFlags_WidthFixed, ui::Px(190.0f));
            ImGui::TableSetupColumn("編集前 → Play 中の値", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableHeadersRow();
            for (size_t i = 0; i < pk.pending.size(); ++i)
            {
                playkeep::Candidate& cand = pk.pending[i];
                ImGui::PushID(static_cast<int>(i));
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                if (cand.Applicable()) ImGui::Checkbox("##k", &cand.keep);
                ImGui::TableSetColumnIndex(1);
                ImGui::TextUnformatted(cand.entity.empty() ? "(不明)" : cand.entity.c_str());
                ImGui::TableSetColumnIndex(2);
                const std::string label = cand.comp + (cand.field.empty() ? std::string() : "." + cand.field);
                ImGui::TextUnformatted(label.c_str());
                ImGui::TableSetColumnIndex(3);
                if (cand.Applicable())
                {
                    const std::string v = playkeep::Format(cand.before) + "  →  " + playkeep::Format(cand.after)
                                        + (cand.pinned && !cand.human ? "   （指定）" : std::string());
                    ImGui::TextUnformatted(v.c_str());
                }
                else
                {
                    ImGui::PushStyleColor(ImGuiCol_Text, theme::TextDim);
                    ImGui::TextUnformatted(cand.skip.c_str());
                    ImGui::PopStyleColor();
                }
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
    }
    ImGui::EndChild();

    ImGui::Separator();
    const size_t sel = playkeep::CountSelected(pk.pending);
    const std::string keepLabel = "残す（" + std::to_string(sel) + " 件）";
    ImGui::BeginDisabled(sel == 0);
    const bool keep = ui::v2::Button(keepLabel.c_str(), ui::Px(160.0f, 0.0f));
    vinput_gui::AnchorLastItem("button", "playkeep.keep");   // dx12_imgui_find 用
    ImGui::EndDisabled();
    ImGui::SameLine();
    const bool discard = ui::v2::Button("捨てる", ui::Px(120.0f, 0.0f)) || ImGui::IsKeyPressed(ImGuiKey_Escape);
    vinput_gui::AnchorLastItem("button", "playkeep.discard");

    if (keep && scene)
    {
        const size_t n = playkeep::ApplyAndPush(scene->GetRegistry(), pk.pending, &ctx.undoSystem);
        pk.lastKeptCount = n;
        pk.lastNote = std::to_string(n) + " 件の Play 中の変更を残しました（1 回の Undo で戻せます）";
        ctx.Notify(ui::ToastKind::Info, pk.lastNote);
        pk.pending.clear();
        pk.modalOpen = false;
        ImGui::CloseCurrentPopup();
    }
    else if (discard)
    {
        pk.pending.clear();
        pk.modalOpen = false;
        pk.lastNote = "Play 中の変更を捨てました";
        ImGui::CloseCurrentPopup();
    }
    ui::EndModal();
}

} // namespace dx12e
