#include "editor/UndoSystem.h"
#include "ecs/components/EntityRefs.h"
#include "ecs/components/LuaScript.h"
#include "ecs/components/MeshRenderer.h"
#include "ecs/components/NameTag.h"
#include "ecs/components/NetworkIdentity.h"
#include "ecs/components/Transform.h"
#include "ecs/components/Trigger.h"
#include "scene/Scene.h"
#include "renderer/Mesh.h"   // MeshRendererLookCommand が ApplyUVScale を呼ぶ
#include "scene/Entity.h"
#include "scene/SceneSerializer.h"
#include "core/Logger.h"
#include "gui/UiClock.h"   // InstallUiUndoClock（履歴の時刻。W2-A1）
#include "editor/undo/GuidIndex.h"
#include "editor/undo/UndoSelectionBridge.h"

#include <optional>

namespace dx12e
{

// ── 履歴の時刻（W2-A1）──
namespace
{
u64 UiUndoClockMs()
{
    // --ui-deterministic: 実時間に依存しない「積んだ順の番号」（0 から 1 ずつ）。通常: ui::clock の秒をミリ秒に。
    static u64 s_seq = 0;
    if (ui::clock::Deterministic()) return s_seq++;
    return static_cast<u64>(ui::clock::Now() * 1000.0);
}
} // namespace

void InstallUiUndoClock() { SetUndoClock(&UiUndoClockMs); }

// ── TransformCommand ──
void TransformCommand::Undo()
{
    const entt::entity e = m_entity.Resolve(*m_reg);
    if (e != entt::null && m_reg->all_of<Transform>(e))
    {
        Transform& t = m_reg->get<Transform>(e);
        t = m_before;
        t.parent = m_beforeParent.Resolve(*m_reg);
    }
}

void TransformCommand::Redo()
{
    const entt::entity e = m_entity.Resolve(*m_reg);
    if (e != entt::null && m_reg->all_of<Transform>(e))
    {
        Transform& t = m_reg->get<Transform>(e);
        t = m_after;
        t.parent = m_afterParent.Resolve(*m_reg);
    }
}

// ── PBRCommand ──
void PBRCommand::Undo() { Apply(m_before); }
void PBRCommand::Redo() { Apply(m_after); }

void PBRCommand::Apply(const PbrOverrides& v)
{
    const entt::entity e = m_entity.Resolve(*m_reg);
    if (e != entt::null && m_reg->all_of<MeshRenderer>(e))
        v.ApplyTo(m_reg->get<MeshRenderer>(e));
}

// ── GroupCommand ──
void GroupCommand::Undo()
{
    for (const auto& [childRef, oldParentRef] : m_children)
    {
        const entt::entity child = childRef.Resolve(*m_reg);
        if (child != entt::null && m_reg->all_of<Transform>(child))
            m_reg->get<Transform>(child).parent = oldParentRef.Resolve(*m_reg);
    }
    const entt::entity group = m_group.Resolve(*m_reg);
    if (group != entt::null) m_reg->destroy(group);
    m_group.hint = entt::null;   // guid は残す（Redo の作り直しで同じ guid を付ける）
}

void GroupCommand::Redo()
{
    entt::entity group = m_group.Resolve(*m_reg);
    if (group == entt::null)   // Undo 後: 空の親を作り直す（同じ guid で）
    {
        group = m_reg->create();
        m_reg->emplace<NameTag>(group, NameTag{m_name});
        Transform gt{};
        // 元の入れ子位置を保つ。親が消えていればルートへ（安全側）。
        const entt::entity gp = m_groupParent.Resolve(*m_reg);
        if (gp != entt::null) gt.parent = gp;
        m_reg->emplace<Transform>(group, gt);
        m_group = AdoptRef(*m_reg, group, m_group.guid);
    }
    for (const auto& [childRef, oldParentRef] : m_children)
    {
        (void)oldParentRef;
        const entt::entity child = childRef.Resolve(*m_reg);
        if (child != entt::null && m_reg->all_of<Transform>(child))
            m_reg->get<Transform>(child).parent = group;
    }
}

// ── RenameRefsCommand ──
void RenameRefsCommand::Undo() { if (m_reg) RewriteEntityNameRefs(*m_reg, m_new, m_old); }
void RenameRefsCommand::Redo() { if (m_reg) RewriteEntityNameRefs(*m_reg, m_old, m_new); }

// ── AttachScriptCommand ──
void AttachScriptCommand::Undo()
{
    const entt::entity e = m_entity.Resolve(*m_reg);
    if (e == entt::null) return;
    if (m_hadBefore)
    {
        LuaScript ls;
        ls.scriptPath = m_oldPath;
        ls.enabled    = m_oldEnabled;
        m_reg->emplace_or_replace<LuaScript>(e, std::move(ls));
    }
    else
    {
        if (m_reg->all_of<LuaScript>(e))
            m_reg->remove<LuaScript>(e);
    }
}

void AttachScriptCommand::Redo()
{
    const entt::entity e = m_entity.Resolve(*m_reg);
    if (e == entt::null) return;
    LuaScript ls;
    ls.scriptPath = m_newPath;
    ls.enabled    = true;
    m_reg->emplace_or_replace<LuaScript>(e, std::move(ls));
}

// ── DetachScriptCommand ──
void DetachScriptCommand::Undo()
{
    const entt::entity e = m_entity.Resolve(*m_reg);
    if (e == entt::null) return;
    LuaScript ls;
    ls.scriptPath = m_oldPath;
    ls.enabled    = m_oldEnabled;
    ls.props      = m_oldProps;   // 詰めた値ごと戻す
    m_reg->emplace_or_replace<LuaScript>(e, std::move(ls));
}

void DetachScriptCommand::Redo()
{
    const entt::entity e = m_entity.Resolve(*m_reg);
    if (e == entt::null) return;
    if (m_reg->all_of<LuaScript>(e))
        m_reg->remove<LuaScript>(e);
}

// ── MeshRendererLook ──
MeshRendererLook MeshRendererLook::From(const MeshRenderer& mr)
{
    MeshRendererLook v;
    v.uvScaleU = mr.uvScaleU; v.uvScaleV = mr.uvScaleV;
    v.uvScrollU = mr.uvScrollU; v.uvScrollV = mr.uvScrollV;
    v.animFrames = mr.animFrames; v.animCols = mr.animCols; v.animRow = mr.animRow;
    v.animRows = mr.animRows; v.animMode = mr.animMode; v.animFps = mr.animFps;
    v.shaderPath = mr.shaderPath; v.shaderAlphaBlend = mr.shaderAlphaBlend;
    v.castShadows = mr.castShadows;
    v.effectValue = mr.effectValue; v.shaderParams = mr.shaderParams;
    v.shaderParamsB = mr.shaderParamsB;
    return v;
}

void MeshRendererLook::ApplyTo(MeshRenderer& mr) const
{
    mr.uvScaleU = uvScaleU; mr.uvScaleV = uvScaleV;
    mr.uvScrollU = uvScrollU; mr.uvScrollV = uvScrollV;
    mr.animFrames = animFrames; mr.animCols = animCols; mr.animRow = animRow;
    mr.animRows = animRows; mr.animMode = animMode; mr.animFps = animFps;
    mr.shaderPath = shaderPath; mr.shaderAlphaBlend = shaderAlphaBlend;
    mr.castShadows = castShadows;
    mr.effectValue = effectValue; mr.shaderParams = shaderParams;
    mr.shaderParamsB = shaderParamsB;
}

bool MeshRendererLook::operator==(const MeshRendererLook& o) const
{
    return uvScaleU == o.uvScaleU && uvScaleV == o.uvScaleV
        && uvScrollU == o.uvScrollU && uvScrollV == o.uvScrollV
        && animFrames == o.animFrames && animCols == o.animCols && animRow == o.animRow
        && animRows == o.animRows && animMode == o.animMode && animFps == o.animFps
        && shaderPath == o.shaderPath && shaderAlphaBlend == o.shaderAlphaBlend
        && castShadows == o.castShadows
        && effectValue == o.effectValue
        && shaderParams.x == o.shaderParams.x && shaderParams.y == o.shaderParams.y
        && shaderParams.z == o.shaderParams.z && shaderParams.w == o.shaderParams.w
        && shaderParamsB.x == o.shaderParamsB.x && shaderParamsB.y == o.shaderParamsB.y
        && shaderParamsB.z == o.shaderParamsB.z;
}

void MeshRendererLookCommand::Apply(const MeshRendererLook& v)
{
    if (!m_reg) return;
    const entt::entity e = m_entity.Resolve(*m_reg);
    if (e == entt::null || !m_reg->all_of<MeshRenderer>(e)) return;
    auto& mr = m_reg->get<MeshRenderer>(e);
    v.ApplyTo(mr);
    // ★uvScale は頂点へ焼く方式なので、値を戻すだけでは絵が戻らない。焼き直す。
    if (m_scene && m_scene->GetDevice())
        for (auto* mesh : mr.meshes)
            if (mesh) mesh->ApplyUVScale(*m_scene->GetDevice(), mr.uvScaleU, mr.uvScaleV);
}

void MeshRendererLookCommand::Undo() { Apply(m_before); }
void MeshRendererLookCommand::Redo() { Apply(m_after); }

// ── DeleteEntityCommand ──
namespace
{
entt::registry* RegistryOf(Scene* scene) { return scene ? &scene->GetRegistry() : nullptr; }
} // namespace

DeleteEntityCommand::DeleteEntityCommand(Scene* scene, std::string assetsDir,
                                         std::vector<DeletedEntityRecord> records,
                                         std::vector<entt::entity> entities,
                                         entt::entity externalParent)
    : m_scene(scene),
      m_assetsDir(std::move(assetsDir)),
      m_records(std::move(records)),
      m_entities(RegistryOf(scene), entities),
      m_externalParent(MakeRef(RegistryOf(scene), externalParent))
{
    // BUG-32: 削除の前の選択を guid で控える（呼び出し側は削除の「前」にこのコマンドを作る。選択はまだ生きている）。
    if (entt::registry* reg = RegistryOf(scene))
        m_selectionGuids = GetUndoSelectionBridge().Capture(*reg);
}

void DeleteEntityCommand::Undo()
{
    if (m_records.empty()) return;

    auto& reg = m_scene->GetRegistry();

    // 親→子の順でスナップショットから復元し、親子関係を張り直す
    std::vector<entt::entity> restored(m_records.size(),
                                       static_cast<entt::entity>(entt::null));
    // 大量の復元（巨大なグループの削除の Undo）で、名前の重複検査が体数の 2 乗にならないようにする
    std::optional<SceneSerializer::NameIndexScope> nameScope;
    if (m_records.size() > 32) nameScope.emplace(*m_scene);
    const entt::entity externalParent = m_externalParent.Resolve(reg);
    for (size_t i = 0; i < m_records.size(); ++i)
    {
        // ★同じエンティティの復元なので guid を引き継ぐ。落とすと、このエンティティを
        //   guid で指していた参照（Trigger の相手 / Lua の entity プロパティ /
        //   NetworkIdentity）が全部ぶら下がりになり、名前一致へ静かに格下げされる。
        entt::entity e = SceneSerializer::InstantiateEntity(
            *m_scene, m_records[i].snapshot, m_assetsDir, /*keepGuid=*/true);
        restored[i] = e;
        if (e == entt::null)
        {
            Logger::Warn("[Undo] スナップショットからのエンティティ復元に失敗しました");
            continue;
        }
        // スナップショットが guid を持たなかった（削除の直前まで guid の無いエンティティだった）ときは、
        // コマンドが作った時点で確定させた guid を付ける。以後の Undo / Redo は guid で引ける。
        if (i < m_entities.size())
            m_entities[i] = AdoptRef(reg, e, m_entities[i].guid);

        int pIdx = m_records[i].parentLocalIndex;
        entt::entity parent = entt::null;
        if (pIdx >= 0 && pIdx < static_cast<int>(restored.size()))
            parent = restored[static_cast<size_t>(pIdx)];
        else if (externalParent != entt::null)
            parent = externalParent;

        if (parent != entt::null && reg.all_of<Transform>(e))
            reg.get<Transform>(e).parent = parent;
    }

    // 復元に失敗した要素は参照をそのまま残す（Redo は解決できなければ何もしない）。
    // records と entities の並びが合わない呼び出し（テスト）は、復元した順に作り直す。
    if (m_entities.size() != m_records.size())
    {
        m_entities.clear();
        for (entt::entity e : restored) m_entities.push_back(MakeRef(reg, e));
    }
    Logger::Info("[Undo] Restored {} entity(ies)", m_entities.size());

    // BUG-32: 削除の前の選択を戻す。解決できない guid は捨てる（主選択が先頭）。
    if (!m_selectionGuids.empty())
    {
        std::vector<entt::entity> sel;
        for (u64 g : m_selectionGuids)
        {
            const entt::entity se = GuidIndex::Find(reg, g);
            if (se != entt::null) sel.push_back(se);
        }
        GetUndoSelectionBridge().Restore(sel);
    }
}

void DeleteEntityCommand::Redo()
{
    auto& reg = m_scene->GetRegistry();
    for (const auto& ref : m_entities)
    {
        const entt::entity e = ref.Resolve(reg);
        if (e != entt::null)
            m_scene->Remove(Entity(e, &reg));
    }
    Logger::Info("[Redo] Re-deleted {} entity(ies)", m_entities.size());
}

// ── SpawnEntityCommand ──
SpawnEntityCommand::SpawnEntityCommand(Scene* scene, std::string assetsDir, entt::entity entity)
    : m_scene(scene), m_assetsDir(std::move(assetsDir)), m_entity(MakeRef(RegistryOf(scene), entity))
{
}

void SpawnEntityCommand::Undo()
{
    auto& reg = m_scene->GetRegistry();
    const entt::entity e = m_entity.Resolve(reg);
    if (e != entt::null)
    {
        // SerializeEntity は外部親（サブツリー外の Transform::parent）を含めないため、
        // Redo で親子関係を復元できるよう削除前にここで捕捉する
        if (const auto* t = reg.try_get<Transform>(e))
            m_externalParent = MakeRef(reg, t->parent);
        // Redo 用にスナップショットを取ってから削除する
        m_snapshot = SceneSerializer::SnapshotEntity(*m_scene, e, m_assetsDir);   // §6.4: 型付きバイナリ
        m_scene->Remove(Entity(e, &reg));
    }
}

void SpawnEntityCommand::Redo()
{
    // 生成直後（まだ一度も Undo していない）はスナップショットが無いので何もしない
    if (m_snapshot.empty()) return;
    auto& reg = m_scene->GetRegistry();
    entt::entity e = SceneSerializer::InstantiateEntity(*m_scene, m_snapshot, m_assetsDir,
                                                        /*keepGuid=*/true);
    if (e != entt::null)
    {
        m_entity = AdoptRef(reg, e, m_entity.guid);   // 同じ guid のまま新しい ID に更新
        // 外部親を張り直す（親が既に消えていれば黙って null のまま＝安全）
        const entt::entity ep = m_externalParent.Resolve(reg);
        if (ep != entt::null && reg.all_of<Transform>(e))
            reg.get<Transform>(e).parent = ep;
    }
}

// ── SpawnPrefabCommand ──
SpawnPrefabCommand::SpawnPrefabCommand(Scene* scene, std::string assetsDir, std::vector<entt::entity> entities)
    : m_scene(scene), m_assetsDir(std::move(assetsDir)), m_entities(RegistryOf(scene), entities)
{
}

void SpawnPrefabCommand::Undo()
{
    auto& reg = m_scene->GetRegistry();
    // Redo 用にサブツリー全体をスナップショット（root から子孫を辿って自己完結 JSON 化）
    const entt::entity root = m_entities.empty() ? entt::null : m_entities[0].Resolve(reg);
    if (root != entt::null)
    {
        // SerializeSubtree は root の外部親（サブツリー外の Transform::parent）を含めない
        // ため、Redo で親子関係を復元できるよう削除前にここで捕捉する
        if (const auto* t = reg.try_get<Transform>(root))
            m_externalParent = MakeRef(reg, t->parent);
        m_snapshot = SceneSerializer::SnapshotSubtree(*m_scene, root, m_assetsDir);   // §6.4: 型付きバイナリ
    }

    // 子 → 親 の順で削除（Scene::Remove はカスケードしないので全要素を明示削除）
    for (auto it = m_entities.rbegin(); it != m_entities.rend(); ++it)
    {
        const entt::entity e = it->Resolve(reg);
        if (e != entt::null)
            m_scene->Remove(Entity(e, &reg));
    }
    m_entities.clear();
}

void SpawnPrefabCommand::Redo()
{
    if (m_snapshot.empty()) return;
    auto& reg = m_scene->GetRegistry();
    std::vector<entt::entity> all;
    // keepGuids=true: Undo/Redo で戻すのは「同じエンティティ」。guid を振り直すと、
    // 参照が guid を向いた瞬間に Undo のたびに黙って参照が切れる。
    SceneSerializer::InstantiateSubtree(*m_scene, m_snapshot, m_assetsDir, &all, /*keepGuids*/ true);
    m_entities = RefVec<EntityRef>(&reg, all);  // 同じ guid のまま新しい ID 群に更新
    // root（先頭）の外部親を張り直す（親が既に消えていれば黙って null のまま＝安全）
    const entt::entity root = m_entities.empty() ? entt::null : m_entities[0].Resolve(reg);
    const entt::entity ep = m_externalParent.Resolve(reg);
    if (root != entt::null && ep != entt::null && reg.all_of<Transform>(root))
        reg.get<Transform>(root).parent = ep;
}

// ── PrefabRevertCommand ──
namespace
{
// サブツリーを丸ごと差し替える共通処理。
// 「消す前に今の姿を JSON 化 → 子から順に削除 → 与えられた JSON を展開 → 外部親を復元」
// という Undo/Redo 対称の手順を 1 箇所にまとめたもの。
void SwapSubtree(Scene* scene, const std::string& assetsDir, const std::string& incomingJson,
                 std::string& outCapturedJson, RefVec<EntityRef>& entities,
                 const EntityRef& externalParentRef)
{
    auto& reg = scene->GetRegistry();
    const entt::entity root = entities.empty() ? entt::null : entities[0].Resolve(reg);
    if (root != entt::null)
        outCapturedJson = SceneSerializer::SnapshotSubtree(*scene, root, assetsDir);   // §6.4: 型付きバイナリ

    for (auto it = entities.rbegin(); it != entities.rend(); ++it)
    {
        const entt::entity e = it->Resolve(reg);
        if (e != entt::null) scene->Remove(Entity(e, &reg));
    }
    entities.clear();

    if (incomingJson.empty()) return;
    std::vector<entt::entity> all;
    // keepGuids=true: Undo/Redo で戻すのは「同じエンティティ」（上の Redo と同じ理由）。
    SceneSerializer::InstantiateSubtree(*scene, incomingJson, assetsDir, &all, /*keepGuids*/ true);
    entities = RefVec<EntityRef>(&reg, all);

    const entt::entity newRoot = entities.empty() ? entt::null : entities[0].Resolve(reg);
    const entt::entity externalParent = externalParentRef.Resolve(reg);
    if (newRoot != entt::null && externalParent != entt::null && reg.all_of<Transform>(newRoot))
        reg.get<Transform>(newRoot).parent = externalParent;
}
} // namespace

PrefabRevertCommand::PrefabRevertCommand(Scene* scene, std::string assetsDir, std::string beforeJson,
                                         std::vector<entt::entity> after, entt::entity externalParent)
    : m_scene(scene), m_assetsDir(std::move(assetsDir)), m_before(std::move(beforeJson)),
      m_entities(RegistryOf(scene), after), m_externalParent(MakeRef(RegistryOf(scene), externalParent))
{
}

void PrefabRevertCommand::Undo()
{
    SwapSubtree(m_scene, m_assetsDir, m_before, m_after, m_entities, m_externalParent);
}

void PrefabRevertCommand::Redo()
{
    SwapSubtree(m_scene, m_assetsDir, m_after, m_before, m_entities, m_externalParent);
}

// ── ModelSwapCommand ──
ModelSwapCommand::ModelSwapCommand(Scene* scene, std::string assetsDir, entt::entity entity,
                                   std::string oldModelPath, std::string newModelPath)
    : m_scene(scene), m_assetsDir(std::move(assetsDir)), m_entity(MakeRef(RegistryOf(scene), entity)),
      m_oldPath(std::move(oldModelPath)), m_newPath(std::move(newModelPath))
{
}

void ModelSwapCommand::Swap(const std::string& path)
{
    auto& reg = m_scene->GetRegistry();
    const entt::entity cur = m_entity.Resolve(reg);
    if (cur == entt::null) return;
    entt::entity ne = SceneSerializer::SwapEntityModel(*m_scene, cur, path, m_assetsDir);
    if (ne != entt::null)
        m_entity = AdoptRef(reg, ne, m_entity.guid);   // swap は guid を引き継がない（作り直す）ので同じ guid を付ける
    else
        Logger::Warn("[Undo/Redo] モデル差し替えに失敗しました: {}", path);
}

void ModelSwapCommand::Undo() { Swap(m_oldPath); }
void ModelSwapCommand::Redo() { Swap(m_newPath); }

} // namespace dx12e
