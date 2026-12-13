#include "editor/panels/LuaProfileView.h"
#include "editor/UiWidgets.h"
#include "editor/EditorTheme.h"
#include "scripting/ScriptProfile.h"

#pragma warning(push)
#pragma warning(disable: 4100 4189 4201 4244 4267 4996)
#include <imgui.h>
#pragma warning(pop)

namespace dx12e
{

void RenderLuaProfileTable(float height)
{
    const auto top = scriptprofile::Top(30);
    if (top.empty())
    {
        ImGui::TextDisabled("Lua の処理時間はまだありません（Play すると集計が始まります）");
        return;
    }
    ImGui::TextDisabled("1 フレームの合計 %.3f ms（上位 %d 件。フレームあたりの大きい順）",
                        scriptprofile::TotalFrameMs(), static_cast<int>(top.size()));

    const ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
                                  ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingFixedFit |
                                  ImGuiTableFlags_Resizable;
    ui::PushTableStyle();
    const float h = height > 0.0f ? height - ImGui::GetTextLineHeightWithSpacing() : 0.0f;
    if (!ImGui::BeginTable("##luaprofile", 6, flags, ImVec2(0, h)))
    {
        ui::PopTableStyle();
        return;
    }
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("スクリプト", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("コールバック");
    ImGui::TableSetupColumn("平均 ms");
    ImGui::TableSetupColumn("最大 ms");
    ImGui::TableSetupColumn("回数");
    ImGui::TableSetupColumn("フレーム ms");
    ImGui::TableHeadersRow();
    for (const scriptprofile::Entry& e : top)
    {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(e.script.c_str());
        ImGui::TableNextColumn(); ImGui::TextUnformatted(e.callback.c_str());
        ImGui::TableNextColumn(); ImGui::Text("%.3f", e.avgMs);
        ImGui::TableNextColumn();
        if (e.maxMs >= 4.0) ImGui::TextColored(theme::Warn, "%.3f", e.maxMs);
        else ImGui::Text("%.3f", e.maxMs);
        ImGui::TableNextColumn(); ImGui::Text("%llu", static_cast<unsigned long long>(e.calls));
        ImGui::TableNextColumn();
        if (e.frameMs >= 1.0) ImGui::TextColored(theme::Warn, "%.3f", e.frameMs);
        else ImGui::Text("%.3f", e.frameMs);
    }
    ImGui::EndTable();
    ui::PopTableStyle();
}

} // namespace dx12e
