#include "editor/panels/InputActionsPanel.h"
#include "editor/UiWidgets.h"

#include <imgui.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

#include "editor/EditorTheme.h"
#include "editor/PropertyGrid.h"   // ui::Px
#include "engine/input/ActionMap.h"

namespace dx12e::editor
{
namespace
{
std::string g_newAction;
std::string g_addText;
std::string g_error;

// InputText 用（std::string を直接受ける）
bool InputStr(const char* id, const char* hint, std::string& s, float width)
{
    char buf[96] = {};
    std::memcpy(buf, s.data(), std::min(s.size(), sizeof(buf) - 1));
    ImGui::SetNextItemWidth(width);
    const bool entered = ImGui::InputTextWithHint(id, hint, buf, sizeof(buf), ImGuiInputTextFlags_EnterReturnsTrue);
    s = buf;
    return entered;
}
} // namespace

bool DrawInputActionsEditor(ActionMap& map, const std::function<void()>& save)
{
    bool changed = false;
    ImGui::PushID("input_actions");
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(theme::TextDim, "名前は KEY_SPACE / MOUSE_LEFT / PAD_A / PAD_LX+ の形。保存先: input_bindings.json");
    ImGui::PopTextWrapPos();

    std::vector<std::string> names;
    for (const auto& kv : map.Bindings()) names.push_back(kv.first);
    std::sort(names.begin(), names.end());

    for (const std::string& action : names)
    {
        const std::size_t count = map.BindingCount(action);
        const std::string header = action + "  (" + std::to_string(count) + ")###" + action;
        ImGui::PushID(action.c_str());
        if (ImGui::TreeNodeEx(header.c_str(), ImGuiTreeNodeFlags_DefaultOpen))
        {
            // 変更中に再構築されるので、一覧は先に写す
            const std::vector<ActionMap::Binding> list = map.Bindings().at(action);
            for (std::size_t i = 0; i < list.size(); ++i)
            {
                const ActionMap::Binding& b = list[i];
                ImGui::PushID(static_cast<int>(i));
                const bool hw = b.key >= kHwKeyBase;
                std::string text = hw ? std::string("ハードウェア") : inputbind::FormatBinding(b.key);
                ImGui::AlignTextToFramePadding();
                if (hw)
                {
                    ImGui::TextColored(theme::TextDim, "%s", text.c_str());
                }
                else
                {
                    if (InputStr("##b", "KEY_E", text, ui::Px(180.0f)))
                    {
                        const auto k = inputbind::ParseBinding(text);
                        if (k) { map.Rebind(action, i, *k, b.thr); changed = true; g_error.clear(); }
                        else g_error = "読めない名前: " + text;
                    }
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Enter で確定。表示名: %s", inputbind::GlyphLabel(b.key).c_str());
                    if (inputbind::IsPadAxisKey(b.key))
                    {
                        ImGui::SameLine(0.0f, ui::Px(8.0f));
                        float thr = b.thr;
                        ImGui::SetNextItemWidth(ui::Px(70.0f));
                        if (ImGui::SliderFloat("##thr", &thr, 0.05f, 0.95f, "%.2f"))
                        {
                            map.Rebind(action, i, b.key, thr);
                            changed = true;
                        }
                        if (ImGui::IsItemHovered()) ImGui::SetTooltip("しきい値（この値を越えると押した扱い）");
                    }
                    ImGui::SameLine(0.0f, ui::Px(8.0f));
                    if (ImGui::SmallButton("削除"))
                    {
                        map.RemoveAt(action, i);
                        changed = true;
                        ImGui::PopID();
                        break;   // 一覧が変わったので次のフレームで描き直す
                    }
                }
                ImGui::PopID();
            }
            if (map.HasAction(action))
            {
                InputStr("##add", "追加する割り当て", g_addText, ui::Px(180.0f));
                ImGui::SameLine(0.0f, ui::Px(8.0f));
                if (ui::v2::Button("追加"))
                {
                    const auto k = inputbind::ParseBinding(g_addText);
                    if (k) { map.Bind(action, *k); g_addText.clear(); changed = true; g_error.clear(); }
                    else g_error = "読めない名前: " + g_addText;
                }
            }
            ImGui::TreePop();
        }
        ImGui::PopID();
    }

    // ---- 軸アクション（読み取り専用）----
    if (!map.Axes().empty() && ImGui::TreeNodeEx("軸アクション", ImGuiTreeNodeFlags_DefaultOpen))
    {
        std::vector<std::string> axisNames;
        for (const auto& kv : map.Axes()) axisNames.push_back(kv.first);
        std::sort(axisNames.begin(), axisNames.end());
        for (const std::string& n : axisNames)
        {
            const ActionMap::AxisDef& d = map.Axes().at(n);
            std::string line = n + ":  -";
            for (const auto& b : d.neg) line += " " + inputbind::FormatBinding(b.key);
            line += "   +";
            for (const auto& b : d.pos) line += " " + inputbind::FormatBinding(b.key);
            if (d.axis >= 0) line += std::string("   ") + inputbind::kAxisIds[d.axis];
            ImGui::TextUnformatted(line.c_str());
        }
        ImGui::TreePop();
    }

    // ---- 新しいアクション ----
    ImGui::Spacing();
    InputStr("##newname", "新しいアクション名", g_newAction, ui::Px(180.0f));
    ImGui::SameLine(0.0f, ui::Px(8.0f));
    if (ui::v2::Button("作る") && !g_newAction.empty())
    {
        if (map.HasAction(g_newAction)) g_error = "同じ名前があります: " + g_newAction;
        else { map.Bind(g_newAction, 0x20); g_newAction.clear(); changed = true; g_error.clear(); }   // 空のアクションは持てないので Space で作り、直してもらう
    }
    if (!g_error.empty()) ImGui::TextColored(theme::Bad, "%s", g_error.c_str());

    ImGui::PopID();
    if (changed && save) save();
    return changed;
}

} // namespace dx12e::editor
