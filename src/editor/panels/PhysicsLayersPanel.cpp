#include "editor/panels/PhysicsLayersPanel.h"
#include "editor/UiWidgets.h"

#include <imgui.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "core/Logger.h"
#include "editor/EditorTheme.h"
#include "editor/PropertyGrid.h"
#include "physics/PhysicsLayersIo.h"

namespace dx12e::editor
{
namespace
{
using physlayers::kLayerCount;

std::string g_lastError;   // 直近の保存失敗（空 = 無し）

bool SaveNow(const std::string& assetsDir)
{
    std::string err;
    if (physlayers::SaveLayersFile(assetsDir, physlayers::Project(), &err))
    {
        g_lastError.clear();
        return true;
    }
    g_lastError = "保存できません: " + err;
    Logger::Warn("physics_layers.json を保存できません: {}", err);
    return false;
}
} // namespace

bool LayerCombo(const char* label, int* layer)
{
    const physlayers::LayerTable& lt = physlayers::Project();
    static thread_local std::vector<std::string> names;
    static thread_local std::vector<const char*> ptrs;
    names.assign(kLayerCount, std::string());
    ptrs.assign(kLayerCount, nullptr);
    for (int i = 0; i < kLayerCount; ++i)
    {
        names[static_cast<size_t>(i)] = std::to_string(i) + "  " + lt.DisplayName(i);
    }
    for (int i = 0; i < kLayerCount; ++i) ptrs[static_cast<size_t>(i)] = names[static_cast<size_t>(i)].c_str();
    int v = *layer < 0 ? 0 : (*layer >= kLayerCount ? kLayerCount - 1 : *layer);
    const bool ch = pg::Combo(label, &v, ptrs.data(), kLayerCount,
                              "物理のレイヤー。どのレイヤーと当たるかは「エンジン設定 > 物理レイヤー」の表で決める。レイキャストの mask にも使う");
    if (ch) *layer = v;
    return ch;
}

bool DrawPhysicsLayersEditor(const std::string& assetsDir)
{
    physlayers::LayerTable& lt = physlayers::Project();
    bool saved = false;
    bool changed = false;

    ImGui::PushID("physics_layers");
    ImGui::TextColored(theme::TextDim, "名前を付けたレイヤーが衝突の表に出る。保存先: assets/physics_layers.json");

    // ---- 名前（0〜31）----
    if (ImGui::TreeNodeEx("名前", ImGuiTreeNodeFlags_DefaultOpen))
    {
        for (int i = 0; i < kLayerCount; ++i)
        {
            ImGui::PushID(i);
            ImGui::TextColored(theme::TextDim, "%2d", i);
            ImGui::SameLine(0.0f, ui::Px(8.0f));   // 木の字下げに左右されないよう、直前の字からの相対で置く
            ImGui::SetNextItemWidth(ui::Px(200.0f));
            char buf[64] = {};
            {
                const std::string cur = lt.Name(i);
                std::memcpy(buf, cur.data(), std::min(cur.size(), sizeof(buf) - 1));
            }
            if (ImGui::InputTextWithHint("##name", ("Layer " + std::to_string(i)).c_str(), buf, sizeof(buf)))
            {
                lt.SetName(i, buf);
                changed = true;
            }
            ImGui::PopID();
        }
        ImGui::TreePop();
    }

    // ---- 衝突の表（名前のあるレイヤーだけ。三角形）----
    if (ImGui::TreeNodeEx("衝突の表", ImGuiTreeNodeFlags_DefaultOpen))
    {
        std::vector<int> shown;
        for (int i = 0; i < kLayerCount; ++i)
            if (!lt.Name(i).empty()) shown.push_back(i);

        if (shown.empty())
        {
            ImGui::TextColored(theme::TextDim, "名前を付けたレイヤーがありません");
        }
        else
        {
            ImGui::TextColored(theme::TextDim, "チェック = 衝突する。外すと、その 2 つのレイヤーは素通りする");
            const int n = static_cast<int>(shown.size());
            // 横が足りなければ横スクロール。高さは行数ぶんを明示する（ScrollX だけだと高さが 0 に潰れる）
            const ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_SizingFixedFit |
                                          ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY;
            const float rowH  = ImGui::GetFrameHeight() + ImGui::GetStyle().CellPadding.y * 2.0f;
            const float tableH = rowH * static_cast<float>(n + 1) + ui::Px(14.0f);   // 見出し + n 行 + 横スクロールバー
            if (ImGui::BeginTable("matrix", n + 1, flags, ImVec2(0.0f, tableH)))
            {
                ImGui::TableSetupColumn("##row", ImGuiTableColumnFlags_WidthFixed, ui::Px(130.0f));
                for (int c = 0; c < n; ++c)
                {
                    const std::string hd = std::to_string(shown[static_cast<size_t>(c)]);
                    ImGui::TableSetupColumn(hd.c_str(),ImGuiTableColumnFlags_WidthFixed, ui::Px(30.0f));
                }
                ImGui::TableHeadersRow();
                for (int r = 0; r < n; ++r)
                {
                    const int a = shown[static_cast<size_t>(r)];
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    ImGui::Text("%d  %s", a, lt.Name(a).c_str());
                    for (int c = 0; c <= r; ++c)   // 下三角（c <= r）
                    {
                        const int b = shown[static_cast<size_t>(c)];
                        ImGui::TableSetColumnIndex(c + 1);
                        ImGui::PushID(a * 64 + b);
                        bool on = lt.Collides(a, b);
                        // チェックの ✓ は onAccent（アクセント塗り用）なので、入っているときはアクセントで塗って読めるようにする
                        const bool wasOn = on;
                        if (wasOn) ImGui::PushStyleColor(ImGuiCol_FrameBg, theme::Accent);
                        const bool toggled = ImGui::Checkbox("##c", &on);
                        if (wasOn) ImGui::PopStyleColor();
                        if (toggled)
                        {
                            lt.SetCollides(a, b, on);
                            changed = true;
                        }
                        if (ImGui::IsItemHovered())
                            ImGui::SetTooltip("%s と %s: %s", lt.DisplayName(a).c_str(), lt.DisplayName(b).c_str(),
                                              on ? "衝突する" : "素通り");
                        ImGui::PopID();
                    }
                }
                ImGui::EndTable();
            }
        }
        ImGui::TreePop();
    }

    if (ui::v2::Button("既定に戻す"))
    {
        lt.Reset();
        changed = true;
    }
    if (!g_lastError.empty()) ImGui::TextColored(theme::Bad, "%s", g_lastError.c_str());

    if (changed)
    {
        lt.Touch();
        saved = SaveNow(assetsDir);
    }
    ImGui::PopID();
    return saved;
}

} // namespace dx12e::editor
