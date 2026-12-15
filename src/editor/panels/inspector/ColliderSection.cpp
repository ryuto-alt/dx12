// インスペクターの節: BoxCollider, SphereCollider, CapsuleCollider, MeshCollider, ConvexHullCollider（W2-A8a。InspectorPanel.cpp のラムダだった節の本体を、そのまま member 関数へ移したもの）。
// 登録は InspectorSectionList.inc。状態（m_*Edit など）が InspectorPanel の member なので、節は InspectorPanel::Sec<名前> として定義する。
#include "editor/panels/inspector/InspectorCommon.h"
#include "ecs/components/Colliders.h"
#include "ecs/components/RigidBody.h"

namespace dx12e
{

// --- Colliders ---
void InspectorPanel::SecBoxCollider(entt::registry& reg, EditorContext& ctx, Scene*)
{
    const EditorUiIcons* ic = ctx.icons;
    if (Common<BoxCollider>(reg, ctx))
    {
        bool open = IconHeader(ic, ic ? ic->entCollider : 0, "Box Collider");
        bool removed = ComponentRemoveMenu<BoxCollider>(reg, ctx, ctx.selectedEntity, "Box Collider");
        if (open && !removed)
        {
            BeginEdit(reg, ctx.selectedEntity, m_boxColEdit);
            auto& col = reg.get<BoxCollider>(ctx.selectedEntity);
            bool changed = false, active = false;
            if (pg::Begin("BoxCollider"))
            {
                changed |= pg::Float3("半径 Half Extents", &col.halfExtents.x, 0.05f, 0.01f, 1000.0f, "%.2f", &active);
                changed |= pg::Float3("オフセット Offset", &col.offset.x, 0.05f, 0, 0, "%.2f", &active);
                pg::End();
            }
            EndEdit(reg, ctx, ctx.selectedEntity, m_boxColEdit, changed, active, "Box Collider");
        }
    }
}
INSPECTOR_LEGACY_DRAW(BoxCollider)

void InspectorPanel::SecSphereCollider(entt::registry& reg, EditorContext& ctx, Scene*)
{
    const EditorUiIcons* ic = ctx.icons;
    if (Common<SphereCollider>(reg, ctx))
    {
        bool open = IconHeader(ic, ic ? ic->entCollider : 0, "Sphere Collider");
        bool removed = ComponentRemoveMenu<SphereCollider>(reg, ctx, ctx.selectedEntity, "Sphere Collider");
        if (open && !removed)
        {
            BeginEdit(reg, ctx.selectedEntity, m_sphereColEdit);
            auto& col = reg.get<SphereCollider>(ctx.selectedEntity);
            bool changed = false, active = false;
            if (pg::Begin("SphereCollider"))
            {
                changed |= pg::Float("半径 Radius", &col.radius, 0.05f, 0.01f, 1000.0f, "%.2f", &active);
                changed |= pg::Float3("オフセット Offset", &col.offset.x, 0.05f, 0, 0, "%.2f", &active);
                pg::End();
            }
            EndEdit(reg, ctx, ctx.selectedEntity, m_sphereColEdit, changed, active, "Sphere Collider");
        }
    }
}
INSPECTOR_LEGACY_DRAW(SphereCollider)

void InspectorPanel::SecCapsuleCollider(entt::registry& reg, EditorContext& ctx, Scene*)
{
    const EditorUiIcons* ic = ctx.icons;
    if (Common<CapsuleCollider>(reg, ctx))
    {
        bool open = IconHeader(ic, ic ? ic->entCollider : 0, "Capsule Collider");
        bool removed = ComponentRemoveMenu<CapsuleCollider>(reg, ctx, ctx.selectedEntity, "Capsule Collider");
        if (open && !removed)
        {
            BeginEdit(reg, ctx.selectedEntity, m_capsuleColEdit);
            auto& col = reg.get<CapsuleCollider>(ctx.selectedEntity);
            bool changed = false, active = false;
            if (pg::Begin("CapsuleCollider"))
            {
                changed |= pg::Float("半径 Radius", &col.radius, 0.05f, 0.01f, 1000.0f, "%.2f", &active);
                changed |= pg::Float("半分高さ Half Height", &col.halfHeight, 0.05f, 0.01f, 1000.0f, "%.2f", &active);
                changed |= pg::Float3("オフセット Offset", &col.offset.x, 0.05f, 0, 0, "%.2f", &active);
                pg::End();
            }
            EndEdit(reg, ctx, ctx.selectedEntity, m_capsuleColEdit, changed, active, "Capsule Collider");
        }
    }
}
INSPECTOR_LEGACY_DRAW(CapsuleCollider)

void InspectorPanel::SecMeshCollider(entt::registry& reg, EditorContext& ctx, Scene*)
{
    const EditorUiIcons* ic = ctx.icons;
    if (Common<MeshCollider>(reg, ctx))
    {
        bool open = IconHeader(ic, ic ? ic->entCollider : 0, "Mesh Collider");
        bool removed = ComponentRemoveMenu<MeshCollider>(reg, ctx, ctx.selectedEntity, "Mesh Collider");
        if (open && !removed)
        {
            auto& col = reg.get<MeshCollider>(ctx.selectedEntity);
            bool changed = false, active = false;
            if (pg::Begin("MeshCollider"))
            {
                changed |= pg::Float3("オフセット Offset", &col.offset.x, 0.05f, 0, 0, "%.2f", &active);
                pg::End();
            }
            ImGui::TextDisabled("(メッシュの三角形そのまま。RigidBody は Static 推奨)");
            if (changed)
            {
                auto* rb = reg.try_get<RigidBody>(ctx.selectedEntity);
                if (rb) rb->bodyId = kInvalidBodyId;   // 次の Play で作り直す
            }
        }
    }
}
INSPECTOR_LEGACY_DRAW(MeshCollider)

void InspectorPanel::SecConvexHullCollider(entt::registry& reg, EditorContext& ctx, Scene*)
{
    const EditorUiIcons* ic = ctx.icons;
    if (Common<ConvexHullCollider>(reg, ctx))
    {
        bool open = IconHeader(ic, ic ? ic->entCollider : 0, "Convex Hull Collider");
        bool removed = ComponentRemoveMenu<ConvexHullCollider>(reg, ctx, ctx.selectedEntity, "Convex Hull Collider");
        if (open && !removed)
        {
            const auto& col = reg.get<ConvexHullCollider>(ctx.selectedEntity);
            if (pg::Begin("ConvexHull"))
            {
                pg::Text("頂点数 Points", "%d", static_cast<int>(col.points.size()));
                pg::End();
            }
            ImGui::TextDisabled("(メッシュから自動生成)");
        }
    }
}
INSPECTOR_LEGACY_DRAW(ConvexHullCollider)

} // namespace dx12e
