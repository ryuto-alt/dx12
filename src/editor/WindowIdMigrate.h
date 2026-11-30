#pragma once

// 窓名を「表示名###旧ID」に改めたときの、imgui.ini の窓設定（位置・大きさ・ドック先・折りたたみ）の引き継ぎ。
// ImGui の窓 ID は「### から後ろ（### を含む）」のハッシュなので、旧名 "Post Process"（### 無し）と
// 新名 "Post Process###Post Process" では ID が変わり、保存済みの設定が外れる。
// 最初の Begin の前に呼ぶと、旧名の設定を新名の設定へ写す（旧名の設定は消す）。窓がすでにあれば何もしない。
#include <imgui.h>
#include <imgui_internal.h>

namespace dx12e::ui
{

inline void MigrateLegacyWindowSettings(const char* legacyName, const char* newName)
{
    ImGuiContext* g = ImGui::GetCurrentContext();
    if (g == nullptr || ImGui::FindWindowByName(newName) != nullptr) return;
    if (ImGui::FindWindowSettingsByID(ImHashStr(newName)) != nullptr) return;
    ImGuiWindowSettings* old = ImGui::FindWindowSettingsByID(ImHashStr(legacyName));
    if (old == nullptr || old->WantDelete) return;
    const ImGuiWindowSettings src = *old;   // CreateNewWindowSettings が領域を伸ばしても無効にならないよう先に写す
    ImGuiWindowSettings* now = ImGui::CreateNewWindowSettings(newName);
    now->Pos = src.Pos;
    now->Size = src.Size;
    now->ViewportPos = src.ViewportPos;
    now->ViewportId = src.ViewportId;
    now->DockId = src.DockId;
    now->ClassId = src.ClassId;
    now->DockOrder = src.DockOrder;
    now->Collapsed = src.Collapsed;
    now->IsChild = src.IsChild;
    now->WantApply = true;
    old = ImGui::FindWindowSettingsByID(ImHashStr(legacyName));
    if (old != nullptr) old->WantDelete = true;
}

} // namespace dx12e::ui
