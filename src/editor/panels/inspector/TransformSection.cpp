// インスペクターの節: Transform（W2-A8a。InspectorPanel.cpp のラムダだった節の本体を、そのまま member 関数へ移したもの）。
// 登録は InspectorSectionList.inc。状態（m_*Edit など）が InspectorPanel の member なので、節は InspectorPanel::Sec<名前> として定義する。
#include "editor/panels/inspector/InspectorCommon.h"

namespace dx12e
{

// Transform
// 複数選択: 触った軸だけを「その値」で全員へ書く（Unity / UE と同じ）。値がバラバラの軸は「—」。Undo は 1 エントリ。
void InspectorPanel::SecTransform(entt::registry& reg, EditorContext& ctx, Scene*)
{
    const EditorUiIcons* ic = ctx.icons;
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
                anyChanged |= pg::Float3("位置 Position", &t.position.x, 0.1f,  0, 0, "%.3f", &anyActive);
                anyChanged |= pg::Float3("回転 Rotation", &t.rotation.x, 1.0f,  0, 0, "%.2f", &anyActive);
                anyChanged |= pg::Float3("拡縮 Scale",    &t.scale.x,    0.01f, 0, 0, "%.3f", &anyActive);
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
