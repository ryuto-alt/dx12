#include "editor/UndoSystem.h"
#include "scene/Scene.h"
#include "renderer/Mesh.h"   // MeshRendererLookCommand が ApplyUVScale を呼ぶ
#include "scene/Entity.h"
#include "scene/SceneSerializer.h"
#include "core/Logger.h"
#include "gui/UiClock.h"   // InstallUiUndoClock（履歴の時刻。W2-A1）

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

// ── EntityRef（W2-A1。guid == 0 の間は hint をそのまま返す。guid を振って引き直すのは A3）──
static_assert(static_cast<entt::entity>(0xFFFFFFFFu) == static_cast<entt::entity>(entt::null),
              "EntityRef::hint の既定値は entt::null と同じでなければならない");
entt::entity EntityRef::Resolve(entt::registry&) const
{
    return hint;
}
bool operator==(const EntityRef& a, const entt::null_t& n) { return a.hint == n; }
bool operator!=(const EntityRef& a, const entt::null_t& n) { return a.hint != n; }

// ── TransformCommand ──
void TransformCommand::Undo()
{
    if (m_reg->valid(m_entity) && m_reg->all_of<Transform>(m_entity))
        m_reg->get<Transform>(m_entity) = m_before;
}

void TransformCommand::Redo()
{
    if (m_reg->valid(m_entity) && m_reg->all_of<Transform>(m_entity))
        m_reg->get<Transform>(m_entity) = m_after;
}

// ── PBRCommand ──
void PBRCommand::Undo() { Apply(m_before); }
void PBRCommand::Redo() { Apply(m_after); }

void PBRCommand::Apply(const PbrOverrides& v)
{
    if (m_reg->valid(m_entity) && m_reg->all_of<MeshRenderer>(m_entity))
        v.ApplyTo(m_reg->get<MeshRenderer>(m_entity));
}

// ── GroupCommand ──
void GroupCommand::Undo()
{
    for (const auto& [child, oldParent] : m_children)
        if (m_reg->valid(child) && m_reg->all_of<Transform>(child))
            m_reg->get<Transform>(child).parent = oldParent;
    if (m_reg->valid(m_group)) m_reg->destroy(m_group);
    m_group = entt::null;
}

void GroupCommand::Redo()
{
    if (!m_reg->valid(m_group))   // Undo 後: 空の親を作り直す
    {
        m_group = m_reg->create();
        m_reg->emplace<NameTag>(m_group, NameTag{m_name});
        Transform gt{};
        // 元の入れ子位置を保つ。親が消えていればルートへ（安全側）。
        if (m_groupParent != entt::null && m_reg->valid(m_groupParent))
            gt.parent = m_groupParent;
        m_reg->emplace<Transform>(m_group, gt);
    }
    for (const auto& [child, oldParent] : m_children)
    {
        (void)oldParent;
        if (m_reg->valid(child) && m_reg->all_of<Transform>(child))
            m_reg->get<Transform>(child).parent = m_group;
    }
}

// ── RenameRefsCommand ──
void RenameRefsCommand::Undo() { if (m_reg) RewriteEntityNameRefs(*m_reg, m_new, m_old); }
void RenameRefsCommand::Redo() { if (m_reg) RewriteEntityNameRefs(*m_reg, m_old, m_new); }

// ── AttachScriptCommand ──
void AttachScriptCommand::Undo()
{
    if (!m_reg->valid(m_entity)) return;
    if (m_hadBefore)
    {
        LuaScript ls;
        ls.scriptPath = m_oldPath;
        ls.enabled    = m_oldEnabled;
        m_reg->emplace_or_replace<LuaScript>(m_entity, std::move(ls));
    }
    else
    {
        if (m_reg->all_of<LuaScript>(m_entity))
            m_reg->remove<LuaScript>(m_entity);
    }
}

void AttachScriptCommand::Redo()
{
    if (!m_reg->valid(m_entity)) return;
    LuaScript ls;
    ls.scriptPath = m_newPath;
    ls.enabled    = true;
    m_reg->emplace_or_replace<LuaScript>(m_entity, std::move(ls));
}

// ── DetachScriptCommand ──
void DetachScriptCommand::Undo()
{
    if (!m_reg->valid(m_entity)) return;
    LuaScript ls;
    ls.scriptPath = m_oldPath;
    ls.enabled    = m_oldEnabled;
    ls.props      = m_oldProps;   // 詰めた値ごと戻す
    m_reg->emplace_or_replace<LuaScript>(m_entity, std::move(ls));
}

void DetachScriptCommand::Redo()
{
    if (!m_reg->valid(m_entity)) return;
    if (m_reg->all_of<LuaScript>(m_entity))
        m_reg->remove<LuaScript>(m_entity);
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
    if (!m_reg || !m_reg->valid(m_entity) || !m_reg->all_of<MeshRenderer>(m_entity)) return;
    auto& mr = m_reg->get<MeshRenderer>(m_entity);
    v.ApplyTo(mr);
    // ★uvScale は頂点へ焼く方式なので、値を戻すだけでは絵が戻らない。焼き直す。
    if (m_scene && m_scene->GetDevice())
        for (auto* mesh : mr.meshes)
            if (mesh) mesh->ApplyUVScale(*m_scene->GetDevice(), mr.uvScaleU, mr.uvScaleV);
}

void MeshRendererLookCommand::Undo() { Apply(m_before); }
void MeshRendererLookCommand::Redo() { Apply(m_after); }

// ── DeleteEntityCommand ──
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

        int pIdx = m_records[i].parentLocalIndex;
        entt::entity parent = entt::null;
        if (pIdx >= 0 && pIdx < static_cast<int>(restored.size()))
            parent = restored[static_cast<size_t>(pIdx)];
        else if (m_externalParent != entt::null && reg.valid(m_externalParent))
            parent = m_externalParent;

        if (parent != entt::null && reg.all_of<Transform>(e))
            reg.get<Transform>(e).parent = parent;
    }

    // 注意: 新しい entity ID になるため、スタック内の他コマンドが持つ
    // 旧 ID は無効化される（各コマンドは valid() ガードで no-op になる）
    m_entities = std::move(restored);
    Logger::Info("[Undo] Restored {} entity(ies)", m_entities.size());
}

void DeleteEntityCommand::Redo()
{
    auto& reg = m_scene->GetRegistry();
    for (auto e : m_entities)
    {
        if (reg.valid(e))
            m_scene->Remove(Entity(e, &reg));
    }
    Logger::Info("[Redo] Re-deleted {} entity(ies)", m_entities.size());
}

// ── SpawnEntityCommand ──
void SpawnEntityCommand::Undo()
{
    auto& reg = m_scene->GetRegistry();
    if (reg.valid(m_entity))
    {
        // SerializeEntity は外部親（サブツリー外の Transform::parent）を含めないため、
        // Redo で親子関係を復元できるよう削除前にここで捕捉する
        if (const auto* t = reg.try_get<Transform>(m_entity))
            m_externalParent = t->parent;
        // Redo 用にスナップショットを取ってから削除する
        m_snapshot = SceneSerializer::SerializeEntity(*m_scene, m_entity, m_assetsDir);
        m_scene->Remove(Entity(m_entity, &reg));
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
        m_entity = e;  // 新しい ID に更新
        // 外部親を張り直す（親が既に消えていれば黙って null のまま＝安全）
        if (m_externalParent != entt::null && reg.valid(m_externalParent)
            && reg.all_of<Transform>(e))
            reg.get<Transform>(e).parent = m_externalParent;
    }
}

// ── SpawnPrefabCommand ──
void SpawnPrefabCommand::Undo()
{
    auto& reg = m_scene->GetRegistry();
    // Redo 用にサブツリー全体をスナップショット（root から子孫を辿って自己完結 JSON 化）
    if (!m_entities.empty() && reg.valid(m_entities[0]))
    {
        // SerializeSubtree は root の外部親（サブツリー外の Transform::parent）を含めない
        // ため、Redo で親子関係を復元できるよう削除前にここで捕捉する
        if (const auto* t = reg.try_get<Transform>(m_entities[0]))
            m_externalParent = t->parent;
        m_snapshot = SceneSerializer::SerializeSubtree(*m_scene, m_entities[0], m_assetsDir);
    }

    // 子 → 親 の順で削除（Scene::Remove はカスケードしないので全要素を明示削除）
    for (auto it = m_entities.rbegin(); it != m_entities.rend(); ++it)
        if (reg.valid(*it))
            m_scene->Remove(Entity(*it, &reg));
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
    m_entities = std::move(all);  // 新しい ID 群に更新
    // root（先頭）の外部親を張り直す（親が既に消えていれば黙って null のまま＝安全）
    if (!m_entities.empty() && reg.valid(m_entities[0])
        && m_externalParent != entt::null && reg.valid(m_externalParent)
        && reg.all_of<Transform>(m_entities[0]))
        reg.get<Transform>(m_entities[0]).parent = m_externalParent;
}

// ── PrefabRevertCommand ──
namespace
{
// サブツリーを丸ごと差し替える共通処理。
// 「消す前に今の姿を JSON 化 → 子から順に削除 → 与えられた JSON を展開 → 外部親を復元」
// という Undo/Redo 対称の手順を 1 箇所にまとめたもの。
void SwapSubtree(Scene* scene, const std::string& assetsDir, const std::string& incomingJson,
                 std::string& outCapturedJson, RefVec<EntityRef>& entities,
                 entt::entity externalParent)
{
    auto& reg = scene->GetRegistry();
    if (!entities.empty() && reg.valid(entities[0]))
        outCapturedJson = SceneSerializer::SerializeSubtree(*scene, entities[0], assetsDir);

    for (auto it = entities.rbegin(); it != entities.rend(); ++it)
        if (reg.valid(*it)) scene->Remove(Entity(*it, &reg));
    entities.clear();

    if (incomingJson.empty()) return;
    std::vector<entt::entity> all;
    // keepGuids=true: Undo/Redo で戻すのは「同じエンティティ」（上の Redo と同じ理由）。
    SceneSerializer::InstantiateSubtree(*scene, incomingJson, assetsDir, &all, /*keepGuids*/ true);
    entities = std::move(all);

    if (!entities.empty() && reg.valid(entities[0]) && externalParent != entt::null
        && reg.valid(externalParent) && reg.all_of<Transform>(entities[0]))
        reg.get<Transform>(entities[0]).parent = externalParent;
}
} // namespace

void PrefabRevertCommand::Undo()
{
    SwapSubtree(m_scene, m_assetsDir, m_before, m_after, m_entities, m_externalParent);
}

void PrefabRevertCommand::Redo()
{
    SwapSubtree(m_scene, m_assetsDir, m_after, m_before, m_entities, m_externalParent);
}

// ── ModelSwapCommand ──
void ModelSwapCommand::Swap(const std::string& path)
{
    auto& reg = m_scene->GetRegistry();
    if (!reg.valid(m_entity)) return;
    entt::entity ne = SceneSerializer::SwapEntityModel(*m_scene, m_entity, path, m_assetsDir);
    if (ne != entt::null)
        m_entity = ne;   // 新しい ID に更新（失敗時は旧エンティティが残るので据え置き）
    else
        Logger::Warn("[Undo/Redo] モデル差し替えに失敗しました: {}", path);
}

void ModelSwapCommand::Undo() { Swap(m_oldPath); }
void ModelSwapCommand::Redo() { Swap(m_newPath); }

} // namespace dx12e
