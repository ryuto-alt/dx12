// インスペクターの節: RigidBody, CharacterController（W2-A8a。InspectorPanel.cpp のラムダだった節の本体を、そのまま member 関数へ移したもの）。
// 登録は InspectorSectionList.inc。状態（m_*Edit など）が InspectorPanel の member なので、節は InspectorPanel::Sec<名前> として定義する。
#include "editor/panels/inspector/InspectorCommon.h"
#include "editor/panels/PhysicsLayersPanel.h"
#include "ecs/components/AudioSource.h"
#include "ecs/components/CharacterController.h"
#include "ecs/components/Colliders.h"
#include "ecs/components/EditorMarkers.h"
#include "ecs/components/MeshRenderer.h"
#include "ecs/components/RigidBody.h"
#include "ecs/components/Transform.h"

namespace dx12e
{

// オーディオ（AudioSource）は上部の専用ヒーローカード（RenderAudioHero）で編集する。
// --- Physics ---
void InspectorPanel::SecRigidBody(entt::registry& reg, EditorContext& ctx, Scene*)
{
    {
        bool hasRb = reg.all_of<RigidBody>(ctx.selectedEntity);
        const bool isFolder = reg.all_of<EditorFolder>(ctx.selectedEntity);   // フォルダは整理専用（物理を付けない）
        if (!isFolder && ctx.selectedEntities.size() <= 1 && (!pg::FilterActive() || insp::PropertyMatches(g_ui.filter, "Physics"))
            && ui::Checkbox("Physics", &hasRb))
        {
            if (hasRb)
            {
                // Add physics: auto collider + RigidBody
                if (reg.all_of<MeshRenderer>(ctx.selectedEntity))
                {
                    auto* mr = &reg.get<MeshRenderer>(ctx.selectedEntity);
                    auto* tf = &reg.get<Transform>(ctx.selectedEntity);
                    std::vector<DirectX::XMFLOAT3> allPoints;
                    for (const auto* mesh : mr->meshes)
                    {
                        if (!mesh) continue;
                        for (const auto& p : mesh->GetPositions())
                            allPoints.push_back({
                                p.x * tf->scale.x,
                                p.y * tf->scale.y,
                                p.z * tf->scale.z });
                    }
                    allPoints = collider::ReduceHullPoints(allPoints, 256);   // 方向ごとの極値を残す（外形を保つ）
                    if (!allPoints.empty())
                    {
                        ConvexHullCollider col;
                        col.points = std::move(allPoints);
                        reg.emplace_or_replace<ConvexHullCollider>(ctx.selectedEntity, col);
                        ctx.undoSystem.PushCommand(std::make_unique<AddComponentCommand<ConvexHullCollider>>(
                            &reg, ctx.selectedEntity, std::move(col), "Convex Hull Collider"));
                    }
                }
                reg.emplace_or_replace<RigidBody>(ctx.selectedEntity, NewRigidBody());   // 新規は落ち着く既定
                ctx.undoSystem.PushCommand(std::make_unique<AddComponentCommand<RigidBody>>(
                    &reg, ctx.selectedEntity, reg.get<RigidBody>(ctx.selectedEntity), "RigidBody"));
            }
            else
            {
                auto pushRemove = [&]<typename T>(const char* name)
                {
                    if (reg.all_of<T>(ctx.selectedEntity))
                    {
                        ctx.undoSystem.PushCommand(std::make_unique<RemoveComponentCommand<T>>(
                            &reg, ctx.selectedEntity, reg.get<T>(ctx.selectedEntity), name));
                        reg.remove<T>(ctx.selectedEntity);
                    }
                };
                pushRemove.template operator()<RigidBody>("RigidBody");
                pushRemove.template operator()<ConvexHullCollider>("Convex Hull Collider");
                pushRemove.template operator()<MeshCollider>("Mesh Collider");
                pushRemove.template operator()<BoxCollider>("Box Collider");
                pushRemove.template operator()<SphereCollider>("Sphere Collider");
                pushRemove.template operator()<CapsuleCollider>("Capsule Collider");
            }
        }

        if (Common<RigidBody>(reg, ctx))
        {
            BeginEdit(reg, ctx.selectedEntity, m_rbEdit);
            auto& rb = reg.get<RigidBody>(ctx.selectedEntity);
            bool changed = false, active = false;

            if (pg::Begin("RigidBody"))
            {
                const char* motionTypes[] = { "Static", "Kinematic", "Dynamic" };
                int motionIdx = static_cast<int>(rb.motionType);
                if (pg::Combo("挙動 Motion", &motionIdx, motionTypes, 3))
                {
                    rb.motionType = static_cast<MotionType>(motionIdx);
                    // ★静的で作った剛体（v2 の既定は mass:0 の静的）を動的へ切り替えると、質量 0 のまま Play で
                    //   Jolt の質量計算が落ちていた。動的にするとき質量が 0 以下なら既定質量へ補正する。
                    if (rb.motionType == MotionType::Dynamic && !(rb.mass > 0.0f))
                        rb.mass = collider::kDefaultBodyMass;
                    changed = true;
                }
                // 質量の下限は 0.001（0 は Jolt を落とす。物理側も入口で 1 へ読み替えるが、入力の時点で防ぐ）
                changed |= pg::Float("質量 Mass", &rb.mass, 0.5f, 0.001f, 10000.0f, "%.1f", &active);
                changed |= pg::Float("摩擦 Friction", &rb.friction, 0.01f, 0.0f, 2.0f, "%.2f", &active);
                changed |= pg::Float("反発 Bounce", &rb.restitution, 0.01f, 0.0f, 1.0f, "%.2f", &active);
                {
                    int layer = rb.layer;
                    if (editor::LayerCombo("レイヤー Layer", &layer))
                    {
                        rb.layer = static_cast<uint8_t>(layer);
                        changed = true;
                    }
                }
                changed |= pg::Checkbox("重力 Gravity", &rb.useGravity);
                changed |= pg::Checkbox("すり抜け防止 CCD", &rb.continuousCollision);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("弾丸や投擲物のように 1 フレームで自分の厚みより長く動く物だけ ON。\n"
                                      "OFF だと薄い壁をすり抜ける。ON はコストが高いので普通の物には不要。");
                pg::End();
            }
            EndEdit(reg, ctx, ctx.selectedEntity, m_rbEdit, changed, active, "RigidBody");
        }
    }
}
INSPECTOR_LEGACY_DRAW(RigidBody)

void InspectorPanel::SecCharacterController(entt::registry& reg, EditorContext& ctx, Scene*)
{
    const EditorUiIcons* ic = ctx.icons;
    if (Common<CharacterController>(reg, ctx))
    {
        bool open = IconHeader(ic, ic ? ic->entPhysics : 0, "Character Controller");
        bool removed = ComponentRemoveMenu<CharacterController>(reg, ctx, ctx.selectedEntity, "Character Controller");
        if (open && !removed)
        {
            BeginEdit(reg, ctx.selectedEntity, m_ccEdit);
            auto& cc = reg.get<CharacterController>(ctx.selectedEntity);
            bool changed = false, active = false;
            if (pg::Begin("CharacterController"))
            {
                changed |= pg::Float("半径 Radius",       &cc.radius,       0.02f, 0.05f, 5.0f,    "%.2f", &active);
                changed |= pg::Float("半分高さ Half Height", &cc.halfHeight, 0.02f, 0.05f, 5.0f,    "%.2f", &active);
                changed |= pg::Float3("オフセット Offset", &cc.offset.x,     0.02f, 0, 0,           "%.2f", &active);
                changed |= pg::Float("質量 Mass",         &cc.mass,         1.0f,  1.0f, 1000.0f,  "%.0f", &active);
                changed |= pg::Float("最大斜度 (deg)",     &cc.maxSlopeDeg,  0.5f,  0.0f, 89.0f,    "%.1f", &active);
                changed |= pg::Float("段差高さ Step",      &cc.stepHeight,   0.01f, 0.0f, 2.0f,     "%.2f", &active);
                changed |= pg::Float("ジャンプ速度",       &cc.jumpSpeed,    0.1f,  0.0f, 50.0f,    "%.1f", &active);
                changed |= pg::Float("重力スケール",       &cc.gravityScale, 0.05f, 0.0f, 5.0f,     "%.2f", &active);
                {
                    int layer = cc.layer;
                    if (editor::LayerCombo("レイヤー Layer", &layer))
                    {
                        cc.layer = static_cast<uint8_t>(layer);
                        changed = true;
                    }
                }
                pg::End();
            }
            EndEdit(reg, ctx, ctx.selectedEntity, m_ccEdit, changed, active, "Character Controller");
        }
    }
}
INSPECTOR_LEGACY_DRAW(CharacterController)

} // namespace dx12e
