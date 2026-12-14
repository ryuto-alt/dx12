#pragma once

// インスペクターの上部ヘッダ / Add Component が使う編集の道具（W2-A8a。InspectorPanel.cpp の無名名前空間にあったものを移した）。
// 名前の変更の Undo、タグの有無の Undo、Add Component の目録（AddOp）、タグの編集。InspectorPanel.cpp だけが include する。

#include "editor/panels/inspector/InspectorCommon.h"
#include "ecs/components/AnimatorController.h"
#include "ecs/components/AudioReverbZone.h"
#include "ecs/components/AudioSource.h"
#include "ecs/components/Brain.h"
#include "ecs/components/CameraComponent.h"
#include "ecs/components/CharacterController.h"
#include "ecs/components/Colliders.h"
#include "ecs/components/DecalComponent.h"
#include "ecs/components/EditorMarkers.h"
#include "ecs/components/EntityRefs.h"
#include "ecs/components/FoliageLayer.h"
#include "ecs/components/FootIK.h"
#include "ecs/components/Gimmick.h"
#include "ecs/components/Lights.h"
#include "ecs/components/MeshRenderer.h"
#include "ecs/components/NameTag.h"
#include "ecs/components/NetworkIdentity.h"
#include "ecs/components/NetworkTransform.h"
#include "ecs/components/ParticleEmitter.h"
#include "ecs/components/ReflectionProbe.h"
#include "ecs/components/RigidBody.h"
#include "ecs/components/Sprite2D.h"
#include "ecs/components/SpriteAnimator.h"
#include "ecs/components/Tag.h"
#include "ecs/components/TrailRenderer.h"
#include "ecs/components/Transform.h"
#include "ecs/components/Trigger.h"
#include "ecs/components/UIAnimPlayer.h"
#include "ecs/components/UIAnimator.h"
#include "ecs/components/UIButton.h"
#include "ecs/components/UICanvas.h"
#include "ecs/components/UIImage.h"
#include "ecs/components/UILayout.h"
#include "ecs/components/UIRect.h"
#include "ecs/components/UIScrollView.h"
#include "ecs/components/UISlider.h"
#include "ecs/components/UIText.h"
#include "ecs/components/UIToggle.h"
#include "ecs/components/VirtualGeometry.h"

namespace dx12e
{
namespace inspcommon
{

// 名前の変更を 1 コマンドで積む（HierarchyPanel と同じ規約）。
// ★NameTag を書き換えるだけだと、名前で結ばれた参照（Lua の entity プロパティ / Trigger の filter・target）が
//   無言で切れる。参照の書き換えと、その巻き戻しを CompositeCommand で束ねて「1 回の Undo で全部戻る」形にする。
inline void PushInspectorRename(entt::registry& reg, EditorContext& ctx, entt::entity e, NameTag& tag, const char* newName)
{
    NameTag before = tag;
    const std::string oldName = before.name;
    tag.name = newName;
    RewriteEntityNameRefs(reg, oldName, tag.name);

    auto composite = std::make_unique<CompositeCommand>("Rename");
    composite->Add(std::make_unique<ComponentEditCommand<NameTag>>(&reg, e, before, tag, "Rename"));
    composite->Add(std::make_unique<RenameRefsCommand>(&reg, oldName, tag.name));
    ctx.undoSystem.PushCommand(std::move(composite));
}

// 中身の無いタグ型（EntityDisabled 等）の付け外しの Undo。汎用の Add/RemoveComponentCommand は値を渡す形なので空の型には使えない。
template<typename T>
class TagPresenceCommand : public IUndoCommand
{
public:
    TagPresenceCommand(entt::registry* reg, entt::entity e, bool presentAfter, const char* name)
        : m_reg(reg), m_e(MakeRef(reg, e)), m_after(presentAfter), m_name(name) {}
    void Undo() override { Apply(!m_after); }
    void Redo() override { Apply(m_after); }
    const char* GetName() const override { return m_name; }
private:
    void Apply(bool present)
    {
        const entt::entity e = m_e.Resolve(*m_reg);
        if (e == entt::null) return;
        if (present) m_reg->emplace_or_replace<T>(e);
        else         m_reg->remove<T>(e);
    }
    entt::registry* m_reg;
    EntityRef       m_e;
    bool            m_after;
    const char*     m_name;
};

// 選択の全員の「有効」を揃える（EntityDisabled タグの付け外し）。Undo は 1 エントリ。
inline void SetDisabledOnSelection(entt::registry& reg, EditorContext& ctx, bool disabled)
{
    auto composite = std::make_unique<CompositeCommand>(disabled ? "無効化" : "有効化");
    for (entt::entity t : ctx.selectedEntities)
    {
        if (!reg.valid(t)) continue;
        if (eflags::Self<EntityDisabled>(reg, t) == disabled) continue;
        if (disabled)
        {
            reg.emplace_or_replace<EntityDisabled>(t);
            composite->Add(std::make_unique<TagPresenceCommand<EntityDisabled>>(&reg, t, true, "無効化"));
        }
        else
        {
            reg.remove<EntityDisabled>(t);
            composite->Add(std::make_unique<TagPresenceCommand<EntityDisabled>>(&reg, t, false, "有効化"));
        }
    }
    if (!composite->Empty()) ctx.undoSystem.PushCommand(std::move(composite));
}

// 剛体 + 凸包コライダーの自動付与（Add Component の「Physics」項目。既存の「Physics」チェックボックスと同じ結果）。
inline void AddPhysicsAuto(entt::registry& reg, entt::entity e, CompositeCommand& out)
{
    if (reg.all_of<MeshRenderer>(e) && !reg.all_of<ConvexHullCollider>(e))
    {
        auto* mr = &reg.get<MeshRenderer>(e);
        auto* tf = &reg.get<Transform>(e);
        std::vector<DirectX::XMFLOAT3> allPoints;
        for (const auto* mesh : mr->meshes)
        {
            if (!mesh) continue;
            for (const auto& p : mesh->GetPositions())
                allPoints.push_back({ p.x * tf->scale.x, p.y * tf->scale.y, p.z * tf->scale.z });
        }
        allPoints = collider::ReduceHullPoints(allPoints, 256);   // 方向ごとの極値を残す（外形を保つ）
        if (!allPoints.empty())
        {
            ConvexHullCollider col;
            col.points = std::move(allPoints);
            reg.emplace_or_replace<ConvexHullCollider>(e, col);
            out.Add(std::make_unique<AddComponentCommand<ConvexHullCollider>>(&reg, e, std::move(col), "Convex Hull Collider"));
        }
    }
    if (!reg.all_of<RigidBody>(e))
    {
        reg.emplace<RigidBody>(e, NewRigidBody());   // 新規は落ち着く既定（摩擦 0.6 / 反発 0.1 / CCD ON）
        out.Add(std::make_unique<AddComponentCommand<RigidBody>>(&reg, e, reg.get<RigidBody>(e), "RigidBody"));
    }
}

// Add Component の 1 行ぶんの操作（id は insp::kCatalog[i].id と一致させる）。
struct AddOp
{
    const char* id;
    bool (*has)(const entt::registry&, entt::entity);
    void (*add)(entt::registry&, entt::entity, CompositeCommand&, const char* label);   // 1 体へ付ける。Undo は out へ足す
};

template<typename T>
constexpr AddOp MakeAddOp(const char* id)
{
    return AddOp{
        id,
        [](const entt::registry& reg, entt::entity e) { return reg.all_of<T>(e); },
        [](entt::registry& reg, entt::entity e, CompositeCommand& out, const char* label)
        {
            reg.emplace<T>(e, T{});
            out.Add(std::make_unique<AddComponentCommand<T>>(&reg, e, T{}, label));
        }};
}

inline const AddOp* FindAddOp(std::string_view id)
{
    static const AddOp kOps[] = {
        MakeAddOp<PointLight>("PointLight"),
        MakeAddOp<DirectionalLight>("DirectionalLight"),
        MakeAddOp<SpotLight>("SpotLight"),
        MakeAddOp<CameraComponent>("CameraComponent"),
        MakeAddOp<Sprite2D>("Sprite2D"),
        MakeAddOp<ParticleEmitter>("ParticleEmitter"),
        MakeAddOp<TrailRenderer>("TrailRenderer"),
        MakeAddOp<DecalComponent>("DecalComponent"),
        MakeAddOp<ReflectionProbe>("ReflectionProbe"),
        MakeAddOp<VirtualGeometry>("VirtualGeometry"),
        MakeAddOp<FoliageLayer>("FoliageLayer"),
        MakeAddOp<AudioSource>("AudioSource"),
        MakeAddOp<AudioReverbZone>("AudioReverbZone"),
        AddOp{"Physics",
              [](const entt::registry& reg, entt::entity e) { return reg.all_of<RigidBody>(e); },
              [](entt::registry& reg, entt::entity e, CompositeCommand& out, const char*) { AddPhysicsAuto(reg, e, out); }},
        AddOp{"RigidBody",
              [](const entt::registry& reg, entt::entity e) { return reg.all_of<RigidBody>(e); },
              [](entt::registry& reg, entt::entity e, CompositeCommand& out, const char* label)
              {
                  reg.emplace<RigidBody>(e, NewRigidBody());   // 新規は落ち着く既定（摩擦 0.6 / 反発 0.1 / CCD ON）
                  out.Add(std::make_unique<AddComponentCommand<RigidBody>>(&reg, e, reg.get<RigidBody>(e), label));
              }},
        MakeAddOp<BoxCollider>("BoxCollider"),
        MakeAddOp<SphereCollider>("SphereCollider"),
        MakeAddOp<CapsuleCollider>("CapsuleCollider"),
        MakeAddOp<CharacterController>("CharacterController"),
        MakeAddOp<UICanvas>("UICanvas"),
        MakeAddOp<UIRect>("UIRect"),
        MakeAddOp<UIImage>("UIImage"),
        MakeAddOp<UIText>("UIText"),
        MakeAddOp<UIButton>("UIButton"),
        MakeAddOp<UISlider>("UISlider"),
        MakeAddOp<UIToggle>("UIToggle"),
        MakeAddOp<UIScrollView>("UIScrollView"),
        MakeAddOp<UILayout>("UILayout"),
        MakeAddOp<UIAnimator>("UIAnimator"),
        MakeAddOp<UIAnimPlayer>("UIAnimPlayer"),
        MakeAddOp<SpriteAnimator>("SpriteAnimator"),
        MakeAddOp<AnimatorController>("AnimatorController"),
        MakeAddOp<FootIK>("FootIK"),
        MakeAddOp<Gimmick>("Gimmick"),
        MakeAddOp<Trigger>("Trigger"),
        MakeAddOp<Brain>("Brain"),
        MakeAddOp<NetworkIdentity>("NetworkIdentity"),
        MakeAddOp<NetworkTransform>("NetworkTransform"),
    };
    for (const AddOp& op : kOps)
        if (id == op.id) return &op;
    return nullptr;
}

// タグの追加 / 削除を Undo 1 エントリで積む（Tag コンポーネントが無ければ足す。空になったら外す）。
inline void EditTags(entt::registry& reg, EditorContext& ctx, entt::entity e, bool add, const std::string& tagName)
{
    const Tag* cur = reg.try_get<Tag>(e);
    Tag before = cur ? *cur : Tag{};
    Tag after = before;
    const bool ok = add ? insp::AddTag(after.tags, tagName) : insp::RemoveTag(after.tags, tagName);
    if (!ok) return;
    if (!cur)
    {
        reg.emplace<Tag>(e, after);
        ctx.undoSystem.PushCommand(std::make_unique<AddComponentCommand<Tag>>(&reg, e, after, "タグ追加"));
    }
    else if (after.tags.empty())
    {
        ctx.undoSystem.PushCommand(std::make_unique<RemoveComponentCommand<Tag>>(&reg, e, before, "タグ削除"));
        reg.remove<Tag>(e);
    }
    else
    {
        reg.get<Tag>(e) = after;
        ctx.undoSystem.PushCommand(std::make_unique<ComponentEditCommand<Tag>>(&reg, e, before, after, add ? "タグ追加" : "タグ削除"));
    }
}

} // namespace inspcommon
} // namespace dx12e
