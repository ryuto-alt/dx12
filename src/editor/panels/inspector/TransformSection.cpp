// インスペクターの節: Transform（W2-A8a。InspectorPanel.cpp のラムダだった節の本体を、そのまま member 関数へ移したもの）。
// 登録は InspectorSectionList.inc。状態（m_*Edit など）が InspectorPanel の member なので、節は InspectorPanel::Sec<名前> として定義する。
#include "editor/panels/inspector/InspectorCommon.h"
#include "editor/UiWidgets.h"
#include "editor/panels/WatchPanel.h"   // D5-3: ウォッチに追加
#include "ecs/components/EditorMarkers.h"
#include "ecs/components/Transform.h"
#include "editor/FolderStyle.h"
#include "editor/HierarchyActions.h"   // UngroupFolders
#include "editor/HierarchyGrouping.h"  // CountLeafDescendants

namespace dx12e
{

// フォルダ（整理専用）のインスペクター。Transform は持たない（常に単位）ので、Transform の節の代わりにこれを出す。
//   色（パレット 8 色 + なし）/ メモ / 中身の数 / 解除。どれも Undo 対応。
static void DrawFolderInspector(entt::registry& reg, EditorContext& ctx, entt::entity sel)
{
    const EditorUiIcons* ic = ctx.icons;
    const bool open = IconHeader(ic, ic ? ic->entEmpty : 0, "フォルダ", ImGuiTreeNodeFlags_DefaultOpen);
    if (!open) return;
    EditorFolder& fo = reg.get<EditorFolder>(sel);

    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("整理用のフォルダです。位置・回転・拡縮は持ちません（中身はそのままの場所に出ます）。");
    ImGui::PopStyleColor();
    {
        // 中身の数は索引を作り直して数える（10 万体では毎フレームだと重いので、30 フレームに 1 回・選択が替わったら即）
        static size_t s_count = 0;
        static entt::entity s_countFor = entt::null;
        static int s_countAge = 1 << 20;
        if (s_countFor != sel || ++s_countAge >= 30)
        {
            hier::Index idx; idx.Build(reg);
            s_count = hier::CountLeafDescendants(reg, idx, sel);
            s_countFor = sel;
            s_countAge = 0;
        }
        ImGui::Text("中身: %zu 個", s_count);
    }

    // 色
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("色");
    ImGui::SameLine();
    const float sw = ui::Px(18.0f);
    auto setColor = [&](int c) {
        if (fo.color == c) return;
        const EditorFolder before = fo;
        fo.color = c;
        ctx.undoSystem.PushCommand(std::make_unique<ComponentEditCommand<EditorFolder>>(&reg, sel, before, fo, "Folder Color"));
    };
    {
        ImGui::PushID("folderColor");
        if (ui::v2::Button(fo.color < 0 ? "なし *" : "なし")) setColor(-1);
        for (int i = 0; i < kFolderPaletteSize; ++i)
        {
            ImGui::SameLine(0.0f, ui::Px(4.0f));
            ImGui::PushID(i);
            const auto& s = folderstyle::kPalette[i];
            const ImVec4 col(s.r, s.g, s.b, 1.0f);
            if (ImGui::ColorButton("##c", col, ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoAlpha, ImVec2(sw, sw))) setColor(i);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", s.name);
            if (fo.color == i)
            {
                const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
                ImGui::GetWindowDrawList()->AddRect(a, b, ImGui::GetColorU32(theme::Text), ui::PxF(2.0f), 0, ui::PxF(1.5f));
            }
            ImGui::PopID();
        }
        ImGui::PopID();
    }

    // メモ
    static char s_note[256];
    static EditorFolder s_before;
    static entt::entity s_target = entt::null;
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("メモ");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-1.0f);
    if (!ImGui::IsAnyItemActive() || s_target != sel)
    {
        std::memset(s_note, 0, sizeof(s_note));
        strncpy_s(s_note, fo.note.c_str(), _TRUNCATE);
    }
    ui::InputText("##folderNote", s_note, sizeof(s_note));
    if (ImGui::IsItemActivated()) { s_before = fo; s_target = sel; }
    if (ImGui::IsItemDeactivatedAfterEdit() && s_target == sel)
    {
        fo.note = s_note;
        ctx.undoSystem.PushCommand(std::make_unique<ComponentEditCommand<EditorFolder>>(&reg, sel, s_before, fo, "Folder Note"));
        s_target = entt::null;
    }

    if (ui::v2::Button("フォルダを解除"))
    {
        const std::vector<entt::entity> moved = hier::UngroupFolders(reg, ctx, {sel});
        ctx.ClearSelection();
        for (entt::entity e : moved) ctx.AddToSelection(e);
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("中身を 1 段上へ出してフォルダを消します（ワールド位置は保たれます）");
}

// Transform
// 複数選択: 触った軸だけを「その値」で全員へ書く（Unity / UE と同じ）。値がバラバラの軸は「—」。Undo は 1 エントリ。
void InspectorPanel::SecTransform(entt::registry& reg, EditorContext& ctx, Scene*)
{
    const EditorUiIcons* ic = ctx.icons;
    // フォルダは Transform を持たない扱い（常に単位）。代わりにフォルダの節を出す。
    if (ctx.selectedEntity != entt::null && reg.valid(ctx.selectedEntity) && eflags::Self<EditorFolder>(reg, ctx.selectedEntity))
    {
        DrawFolderInspector(reg, ctx, ctx.selectedEntity);
        return;
    }
    if (Common<Transform>(reg, ctx))
    {
        const bool tOpen = IconHeader(ic, ic ? ic->entEmpty : 0, "Transform", ImGuiTreeNodeFlags_DefaultOpen);
        ComponentRemoveMenu<Transform>(reg, ctx, ctx.selectedEntity, "Transform", /*allowRemove=*/false);
        if (tOpen)
        {
            auto& t = reg.get<Transform>(ctx.selectedEntity);

            // 編集開始前にスナップショットを取る（毎フレーム、非編集中のみ）
            if (!m_transformEditing)
            {
                m_transformSnapshot = t;
                m_transformOthersBefore.clear();
            }

            bool anyActive = false, anyChanged = false;
            if (pg::Begin("Transform"))
            {
                WatchInstallInspectorHook(reg, ctx);   // D5-3: 右クリック「ウォッチに追加」
                pg::Watch().path = "Transform.position";
                anyChanged |= pg::Float3("位置 Position", &t.position.x, 0.1f,  0, 0, "%.3f", &anyActive);
                pg::Watch().path = "Transform.rotation";
                anyChanged |= pg::Float3("回転 Rotation", &t.rotation.x, 1.0f,  0, 0, "%.2f", &anyActive);
                pg::Watch().path = "Transform.scale";
                anyChanged |= pg::Float3("拡縮 Scale",    &t.scale.x,    0.01f, 0, 0, "%.3f", &anyActive);
                pg::Watch().path.clear();
                pg::End();
            }
            if (anyActive || anyChanged)   // 右クリックのリセット / 貼り付けは「押している間」が無い＝変化した瞬間に確定へ回す
                m_transformEditing = true;

            // 触った軸だけを他の選択へ書く（相手の編集前は初めて触った時に控える）
            if (anyChanged && ctx.selectedEntities.size() > 1)
            {
                using insp::Vec3;
                for (entt::entity o : ctx.selectedEntities)
                {
                    if (o == ctx.selectedEntity || !reg.valid(o) || !reg.all_of<Transform>(o)) continue;
                    if (eflags::Self<EditorFolder>(reg, o)) continue;   // フォルダの Transform は常に単位（書かない）
                    Transform& dst = reg.get<Transform>(o);
                    bool known = false;
                    for (const auto& kv : m_transformOthersBefore)
                        if (kv.first == o) { known = true; break; }
                    if (!known) m_transformOthersBefore.emplace_back(o, dst);
                    const Transform& b = m_transformSnapshot;
                    auto axes = [](const DirectX::XMFLOAT3& v) { return Vec3{v.x, v.y, v.z}; };
                    auto apply = [&](DirectX::XMFLOAT3& d, const DirectX::XMFLOAT3& before, const DirectX::XMFLOAT3& edited)
                    {
                        Vec3 dv = axes(d);
                        insp::ApplyTouchedAxes(dv, axes(before), axes(edited));
                        d = {dv.x, dv.y, dv.z};
                    };
                    apply(dst.position, b.position, t.position);
                    apply(dst.rotation, b.rotation, t.rotation);
                    apply(dst.scale,    b.scale,    t.scale);
                }
            }
        }

        // Transform 編集中 → 全ウィジェットが非アクティブになったら Undo に積む
        if (m_transformEditing && !ImGui::IsAnyItemActive())
        {
            auto& t = reg.get<Transform>(ctx.selectedEntity);
            auto differs = [](const Transform& a, const Transform& b)
            {
                return a.position.x != b.position.x || a.position.y != b.position.y || a.position.z != b.position.z
                    || a.rotation.x != b.rotation.x || a.rotation.y != b.rotation.y || a.rotation.z != b.rotation.z
                    || a.scale.x    != b.scale.x    || a.scale.y    != b.scale.y    || a.scale.z    != b.scale.z;
            };
            auto composite = std::make_unique<CompositeCommand>("Transform");
            if (differs(m_transformSnapshot, t))
                composite->Add(std::make_unique<TransformCommand>(&reg, ctx.selectedEntity, m_transformSnapshot, t));
            for (const auto& [o, before] : m_transformOthersBefore)
                if (reg.valid(o) && reg.all_of<Transform>(o) && differs(before, reg.get<Transform>(o)))
                    composite->Add(std::make_unique<TransformCommand>(&reg, o, before, reg.get<Transform>(o)));
            m_transformOthersBefore.clear();
            if (!composite->Empty())
                ctx.undoSystem.PushCommand(std::move(composite));
            m_transformEditing = false;
        }
    }
}
INSPECTOR_LEGACY_DRAW(Transform)

} // namespace dx12e
