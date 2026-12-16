#pragma once

#include <vector>
#include <memory>
#include <string>
#include <functional>
#include <DirectXMath.h>
#include <entt/entt.hpp>
#include "core/Types.h"
#include "ecs/components/LuaScript.h"
#include "ecs/components/MeshRenderer.h"
#include "ecs/components/NameTag.h"
#include "ecs/components/Transform.h"
#include "ecs/components/Trigger.h"
#include "renderer/ShadingExt.h"
#include "editor/UndoCore.h"
#include "editor/UndoValueTraits.h"
#include "editor/PlayEditSource.h"
#include "editor/undo/EntityRef.h"
#include <cstdio>
#include <type_traits>

namespace dx12e
{

class Scene;

// IUndoCommand / CompositeCommand / AiUndoEntry / UndoSystem は editor/UndoCore.h（依存ゼロ）。


// Undo の値の持ち方（UndoValueTraits / EmplaceValue）は editor/UndoValueTraits.h（MCP の Undo と共有）。

// ── 履歴の時刻（W2-A1）──
// UndoCore.h の UndoSystem は積んだ時刻を UndoClockFn から取る（UI の時計を include しないため）。起動時に 1 度これを呼ぶと
// ui::clock の時刻が入る（--ui-deterministic では呼ぶたびに 0 から 1 ずつ増える番号。UI ゴールデンが揺れない）。
// 呼ぶのは EditorLayer::Initialize。呼ばなければ時刻は 0 のまま。
void InstallUiUndoClock();

// ── EntityRef のコンテナ（W2-A1 → A3）──
// コマンドのコンストラクタは entt::entity の vector / pair の vector を受け取る。レジストリを渡して guid を確定させ、
// EntityRef の vector（pair の vector）へ変える（MakeRef。reg が nullptr なら hint だけ）。
inline EntityRef RefOf(entt::registry* reg, entt::entity e) { return MakeRef(reg, e); }
inline std::pair<EntityRef, EntityRef> RefOf(entt::registry* reg, const std::pair<entt::entity, entt::entity>& p)
{
    return { MakeRef(reg, p.first), MakeRef(reg, p.second) };
}
template<typename Elem>
struct RefVec : std::vector<Elem>
{
    RefVec() = default;
    template<typename Src>
    RefVec(entt::registry* reg, const std::vector<Src>& src)
    {
        this->reserve(src.size());
        for (const auto& e : src) this->push_back(RefOf(reg, e));
    }
};

// ── コンポーネント編集コマンドの「持つ値」のトレイト（W2-A1。特殊化は A3 の undo/ComponentEditTraits.h）──
// 実行時のハンドルを持つ型を JSON の断片で持つために、Stored（コマンドが持つ形）と Capture / Apply を型ごとに差し替えられる。
// 既定は今と同じ値のコピー（UndoValueTraits<T> の Capture / Merge）なので、特殊化が無い型の挙動は変わらない。
template<typename T>
struct UndoComponentTraits
{
    using Stored = T;
    static Stored Capture(const T& v) { return UndoValueTraits<T>::Capture(v); }
    static void   Apply(entt::registry&, entt::entity, T& live, const Stored& stored) { UndoValueTraits<T>::Merge(live, stored); }
};

// ── Transform 変更コマンド ──
class TransformCommand : public IUndoCommand, public IPlayEditSource
{
public:
    void DescribePlayEdit(IPlayEditSink& sink) const override
    {
        sink.OnMeta(m_entity.guid, entt::meta_any{ m_before }, entt::meta_any{ m_after });
    }
    TransformCommand(entt::registry* reg, entt::entity entity,
                     const Transform& before, const Transform& after)
        : m_reg(reg), m_entity(MakeRef(reg, entity)), m_before(before), m_after(after),
          m_beforeParent(MakeRef(reg, before.parent)), m_afterParent(MakeRef(reg, after.parent)) {}

    void Undo() override;
    void Redo() override;

    const char* GetName() const override { return "Transform"; }

private:
    entt::registry* m_reg;
    EntityRef    m_entity;
    Transform       m_before;
    Transform       m_after;
    // Transform::parent は entt の id なので、コピーした値のそれは Stop や削除の Undo で古くなる。guid で持ち、適用のたびに引き直す。
    EntityRef       m_beforeParent;
    EntityRef       m_afterParent;
};

// マテリアルの「エンティティ側の上書き」一式。負値 = 継承（モデル/マテリアルに従う）。
// ★透明（alphaMode / alphaCutoff / opacity）も metallic / roughness と同じ扱いなので
//   ここへ一緒に入れる。別コマンドに分けると「スライダーを 2 本動かすと Undo が 2 回要る」
//   になり、しかも片方だけ戻して食い違う状態が作れてしまう。
struct PbrOverrides
{
    float metallic    = -1.0f;
    float roughness   = -1.0f;
    int   alphaMode   = -1;      // -1=継承 / 0=opaque / 1=mask / 2=blend
    float alphaCutoff = -1.0f;   // <0=継承
    float opacity     = 1.0f;
    // 自己発光。色は x<0、強度は <0 が「継承」。透明と同じくここへ相乗りさせる
    // （別コマンドに分けると色と強度で Undo が 2 回要る＝片方だけ戻る状態が作れてしまう）。
    DirectX::XMFLOAT3 emissiveColor{-1.0f, -1.0f, -1.0f};
    float emissiveIntensity = -1.0f;
    // 拡張シェーディング（クリアコート / 異方性 / シーン / スペキュラ・IOR）の上書き。同じく相乗り。
    ShadingExtOverride shading;

    static PbrOverrides From(const MeshRenderer& mr)
    {
        PbrOverrides v;
        v.metallic    = mr.overrideMetallic;
        v.roughness   = mr.overrideRoughness;
        v.alphaMode   = mr.alphaModeOverride;
        v.alphaCutoff = mr.alphaCutoffOverride;
        v.opacity     = mr.opacity;
        v.emissiveColor     = mr.overrideEmissiveColor;
        v.emissiveIntensity = mr.overrideEmissiveIntensity;
        v.shading           = mr.overrideShading;
        return v;
    }
    void ApplyTo(MeshRenderer& mr) const
    {
        mr.overrideMetallic    = metallic;
        mr.overrideRoughness   = roughness;
        mr.alphaModeOverride   = alphaMode;
        mr.alphaCutoffOverride = alphaCutoff;
        mr.opacity             = opacity;
        mr.overrideEmissiveColor     = emissiveColor;
        mr.overrideEmissiveIntensity = emissiveIntensity;
        mr.overrideShading           = shading;
    }
    // XMFLOAT3 は operator== を持たないので明示比較（= default が使えない）。
    bool operator==(const PbrOverrides& o) const
    {
        return metallic == o.metallic && roughness == o.roughness
            && alphaMode == o.alphaMode && alphaCutoff == o.alphaCutoff
            && opacity == o.opacity && emissiveIntensity == o.emissiveIntensity
            && emissiveColor.x == o.emissiveColor.x && emissiveColor.y == o.emissiveColor.y
            && emissiveColor.z == o.emissiveColor.z
            && shading.clearCoat == o.shading.clearCoat && shading.clearCoatRoughness == o.shading.clearCoatRoughness
            && shading.anisotropySet == o.shading.anisotropySet && shading.anisotropy == o.shading.anisotropy
            && shading.anisotropyRotation == o.shading.anisotropyRotation
            && shading.sheenColor[0] == o.shading.sheenColor[0] && shading.sheenColor[1] == o.shading.sheenColor[1]
            && shading.sheenColor[2] == o.shading.sheenColor[2] && shading.sheenRoughness == o.shading.sheenRoughness
            && shading.specularFactor == o.shading.specularFactor
            && shading.specularColor[0] == o.shading.specularColor[0] && shading.specularColor[1] == o.shading.specularColor[1]
            && shading.specularColor[2] == o.shading.specularColor[2] && shading.ior == o.shading.ior;
    }
};

// ── PBR パラメータ変更コマンド（metallic / roughness / 透明の上書き）──
class PBRCommand : public IUndoCommand, public IPlayEditSource
{
public:
    void DescribePlayEdit(IPlayEditSink& sink) const override
    {
        auto num = [](float v) { char b[40]; std::snprintf(b, sizeof(b), "%.9g", static_cast<double>(v)); return std::string(b); };
        if (m_before.metallic != m_after.metallic)   sink.OnField(m_entity.guid, "MeshRenderer", "metallic", num(m_before.metallic), num(m_after.metallic));
        if (m_before.roughness != m_after.roughness) sink.OnField(m_entity.guid, "MeshRenderer", "roughness", num(m_before.roughness), num(m_after.roughness));
        if (m_before.opacity != m_after.opacity)     sink.OnField(m_entity.guid, "MeshRenderer", "opacity", num(m_before.opacity), num(m_after.opacity));
        if (m_before.emissiveIntensity != m_after.emissiveIntensity)
            sink.OnField(m_entity.guid, "MeshRenderer", "emissiveIntensity", num(m_before.emissiveIntensity), num(m_after.emissiveIntensity));
    }
    PBRCommand(entt::registry* reg, entt::entity entity,
               const PbrOverrides& before, const PbrOverrides& after)
        : m_reg(reg), m_entity(MakeRef(reg, entity)), m_before(before), m_after(after) {}

    void Undo() override;
    void Redo() override;

    const char* GetName() const override { return "PBR"; }

private:
    void Apply(const PbrOverrides& v);

    entt::registry* m_reg;
    EntityRef    m_entity;
    PbrOverrides    m_before;
    PbrOverrides    m_after;
};

// ── エンティティ削除コマンド（サブツリー対応。Undo で全コンポーネント復元） ──
// 削除前に SceneSerializer::SerializeEntity で取った JSON スナップショットを
// 親→子の順で保持し、Undo で InstantiateEntity により親子関係ごと復元する。
// 注意: 復元処理はモデル再ロードを伴うため、cmdList が有効なフレーム境界で実行すること
// （Application は pendingUndo/pendingRedo 経由で遅延実行する）。
struct DeletedEntityRecord
{
    std::string snapshot;          // SerializeEntity の JSON
    int         parentLocalIndex = -1;  // records 配列内の親 (-1 = サブツリー外)
};

class DeleteEntityCommand : public IUndoCommand
{
public:
    DeleteEntityCommand(Scene* scene, std::string assetsDir,
                        std::vector<DeletedEntityRecord> records,
                        std::vector<entt::entity> entities,
                        entt::entity externalParent);   // 本体は UndoSystem.cpp（guid を確定させ、削除の前の選択を控える）

    void Undo() override;   // スナップショットからサブツリー復元
    void Redo() override;   // 再削除

    const char* GetName() const override { return "Delete"; }

private:
    Scene*                           m_scene;
    std::string                      m_assetsDir;
    std::vector<DeletedEntityRecord> m_records;
    RefVec<EntityRef>        m_entities;       // 削除したエンティティ（records と同じ並び。guid で引く）
    EntityRef                m_externalParent; // ルートの親（サブツリー外）
    // BUG-32: 削除の前の選択（guid。主選択が先頭）。Undo で解決できたものだけ選択へ戻す（undo/UndoSelectionBridge.h）
    std::vector<u64>         m_selectionGuids;
};

// ── エンティティ生成コマンド（Undo で削除 / Redo で再生成） ──
// Undo 時に JSON スナップショットを取って削除し、Redo でそのスナップショットから
// 再生成する。これで生成 → Undo → Redo が往復できる。
class SpawnEntityCommand : public IUndoCommand
{
public:
    SpawnEntityCommand(Scene* scene, std::string assetsDir, entt::entity entity);   // 本体は UndoSystem.cpp

    void Undo() override;   // スナップショットを取って削除
    void Redo() override;   // スナップショットから再生成

    const char* GetName() const override { return "Spawn"; }

private:
    Scene*       m_scene;
    std::string  m_assetsDir;
    EntityRef m_entity;
    std::string  m_snapshot;                          // Undo 時に確定（Redo 用の JSON）
    EntityRef m_externalParent;       // ルートの親（サブツリー外）。Undo 時に捕捉
};

// ── グループ化コマンド（空の親を作って選択をぶら下げる / Undo で親を消して元へ戻す） ──
// SpawnEntityCommand + TransformCommand の合成では作れない: SpawnEntityCommand の Redo は
// スナップショットから作り直すため entity ID が変わり、子が古い ID を指してしまう。
// ここでは Redo のたびに親を作り直し、その場で子へ配り直す。子自体は消さないので
// 「グループを解いただけ」で中身が消える事故も起きない。
class GroupCommand : public IUndoCommand
{
public:
    GroupCommand(entt::registry* reg, std::string name, entt::entity group,
                 entt::entity groupParent,
                 std::vector<std::pair<entt::entity, entt::entity>> children)
        : m_reg(reg), m_name(std::move(name)), m_group(MakeRef(reg, group)),
          m_groupParent(MakeRef(reg, groupParent)), m_children(reg, children) {}

    void Undo() override;
    void Redo() override;

    const char* GetName() const override { return "Group"; }

private:
    entt::registry* m_reg;
    std::string     m_name;
    EntityRef    m_group;
    EntityRef    m_groupParent;   // グループ自身の親（全員同じ親だった場合のみ非 null）
    // (子, グループ化する前の親)。Undo で元の親へ戻すために両方持つ。
    RefVec<std::pair<EntityRef, EntityRef>> m_children;
};

// ── プレハブ生成コマンド（サブツリー対応。Undo で全エンティティ削除 / Redo で再生成） ──
// プレハブは複数エンティティ（親 + 子）を生成しうるため SpawnEntityCommand では
// 子が復元されない。Undo 時にサブツリー全体を JSON 化して保持し、root + 子孫を
// まとめて削除する。Redo はその JSON から再生成する。
class SpawnPrefabCommand : public IUndoCommand
{
public:
    SpawnPrefabCommand(Scene* scene, std::string assetsDir,
                       std::vector<entt::entity> entities);   // 本体は UndoSystem.cpp

    void Undo() override;   // サブツリーを JSON 化して全削除
    void Redo() override;   // JSON から再生成

    const char* GetName() const override { return "Spawn Prefab"; }

private:
    Scene*                    m_scene;
    std::string               m_assetsDir;
    RefVec<EntityRef> m_entities;   // 生成した全エンティティ（root 先頭）
    std::string               m_snapshot;   // Undo 時に確定（Redo 用のサブツリー JSON）
    EntityRef              m_externalParent;  // ルートの親（サブツリー外）。Undo 時に捕捉
};

// ── プレハブ Revert コマンド（サブツリーを丸ごと入れ替える） ──
// Revert は「古いサブツリーを消して .prefab から作り直す」なので、Undo するには
// 消す前の姿を持っておく必要がある。Undo/Redo は保持した 2 つの JSON を差し替えるだけ
// （SpawnPrefabCommand と同じ「削除は子から、外部親は別途復元」の流儀）。
class PrefabRevertCommand : public IUndoCommand
{
public:
    PrefabRevertCommand(Scene* scene, std::string assetsDir, std::string beforeJson,
                        std::vector<entt::entity> after, entt::entity externalParent);   // 本体は UndoSystem.cpp

    void Undo() override;   // 今のサブツリーを消して m_before を復元
    void Redo() override;   // 逆

    const char* GetName() const override { return "Revert Prefab"; }

private:
    Scene*                    m_scene;
    std::string               m_assetsDir;
    std::string               m_before;     // Revert 前のサブツリー JSON
    std::string               m_after;      // Undo 時に確定（Redo 用）
    RefVec<EntityRef> m_entities;   // 現在シーンにいるサブツリー（root 先頭）
    EntityRef              m_externalParent;
};

// ── モデル差し替えコマンド ──
// SceneSerializer::SwapEntityModel で新旧パスを行き来する。swap のたびに
// entity ID が変わるため m_entity を実行結果で更新し続ける。
// 注意: モデルロードを伴うため pendingUndo/pendingRedo 経由のフレーム境界で実行すること。
// ── MeshRenderer の見た目まわり（UVタイリング / 連番アニメ / カスタムシェーダー）──
//
// ★普通の ComponentEditCommand で戻せない。uvScale は Mesh::ApplyUVScale で
//   **頂点バッファへ焼き込む**方式なので、値を戻すだけでは絵が戻らない。
//   逆に「値は新しいのに絵は古い」という食い違いが残る。
//   戻すときに焼き直しまで面倒を見る専用コマンドにする。
// ★復元するのはこの Inspector 節が編集するフィールドだけ（modelPath や meshes は触らない）。
//   上にウィジェットを足したらここにも足すこと。
struct MeshRendererLook
{
    f32  uvScaleU = 1.0f, uvScaleV = 1.0f;
    f32  uvScrollU = 0.0f, uvScrollV = 0.0f;
    i32  animFrames = 0, animCols = 0, animRow = 0, animRows = 0, animMode = 0;
    f32  animFps = 0.0f;
    std::string shaderPath;
    bool shaderAlphaBlend = false;
    bool castShadows = true;
    f32  effectValue = 0.0f;
    DirectX::XMFLOAT3 shaderParamsB{0, 0, 0};
    DirectX::XMFLOAT4 shaderParams{0, 0, 0, 0};

    static MeshRendererLook From(const MeshRenderer& mr);
    void ApplyTo(MeshRenderer& mr) const;
    bool operator==(const MeshRendererLook& o) const;
};

class MeshRendererLookCommand : public IUndoCommand
{
public:
    MeshRendererLookCommand(Scene* scene, entt::registry* reg, entt::entity e,
                            MeshRendererLook before, MeshRendererLook after)
        : m_scene(scene), m_reg(reg), m_entity(MakeRef(reg, e)),
          m_before(std::move(before)), m_after(std::move(after)) {}

    void Undo() override;
    void Redo() override;
    const char* GetName() const override { return "MeshRenderer Look"; }

private:
    void Apply(const MeshRendererLook& v);

    Scene*           m_scene;
    entt::registry*  m_reg;
    EntityRef     m_entity;
    MeshRendererLook m_before, m_after;
};

class ModelSwapCommand : public IUndoCommand
{
public:
    ModelSwapCommand(Scene* scene, std::string assetsDir, entt::entity entity,
                     std::string oldModelPath, std::string newModelPath);   // 本体は UndoSystem.cpp

    void Undo() override;   // 旧モデルへ戻す
    void Redo() override;   // 新モデルへ差し替え直す

    const char* GetName() const override { return "Model Swap"; }

private:
    void Swap(const std::string& path);

    Scene*       m_scene;
    std::string  m_assetsDir;
    EntityRef m_entity;    // 現在の entity ID（swap ごとに更新）
    std::string  m_oldPath;
    std::string  m_newPath;
};

// ── リネームに追従する名前参照の書き換え ──
// エンティティ名で結ばれた参照（Lua の entity プロパティ / Trigger の filter・target）は
// リネームすると黙って切れる。ComponentEditCommand<NameTag> は NameTag しか戻さないので、
// 参照側の巻き戻しをこのコマンドが受け持つ（両方を CompositeCommand で束ねて使う）。
class RenameRefsCommand : public IUndoCommand
{
public:
    RenameRefsCommand(entt::registry* reg, std::string oldName, std::string newName)
        : m_reg(reg), m_old(std::move(oldName)), m_new(std::move(newName)) {}

    void Undo() override;
    void Redo() override;
    const char* GetName() const override { return "RenameRefs"; }

private:
    entt::registry* m_reg = nullptr;
    std::string m_old, m_new;
};

// ── 汎用コンポーネント編集コマンド（値のコピーで before/after を保持） ──
template<typename T>
class ComponentEditCommand : public IUndoCommand, public IPlayEditSource
{
public:
    // Play 中の変更を残す（E1）。値のコピーで持つ型だけ前後を教える（meta 未登録の型は観測側が無視する）。
    void DescribePlayEdit(IPlayEditSink& sink) const override
    {
        if constexpr (std::is_same_v<typename UndoComponentTraits<T>::Stored, T> && std::is_copy_constructible_v<T>)
            sink.OnMeta(m_entity.guid, entt::meta_any{ m_before }, entt::meta_any{ m_after });
    }
    ComponentEditCommand(entt::registry* reg, entt::entity entity,
                         const T& before, const T& after, const char* name)
        : m_reg(reg), m_entity(MakeRef(reg, entity)),
          m_before(UndoComponentTraits<T>::Capture(before)),
          m_after(UndoComponentTraits<T>::Capture(after)), m_name(name) {}

    void Undo() override { Apply(m_before); }
    void Redo() override { Apply(m_after); }

    const char* GetName() const override { return m_name; }

private:
    void Apply(const typename UndoComponentTraits<T>::Stored& v)
    {
        const entt::entity e = m_entity.Resolve(*m_reg);
        if (e != entt::null && m_reg->all_of<T>(e))
            UndoComponentTraits<T>::Apply(*m_reg, e, m_reg->get<T>(e), v);
    }

    entt::registry* m_reg;
    EntityRef    m_entity;
    typename UndoComponentTraits<T>::Stored m_before;
    typename UndoComponentTraits<T>::Stored m_after;
    const char*     m_name;
};

// ── 汎用コンポーネント追加コマンド ──
template<typename T>
class AddComponentCommand : public IUndoCommand
{
public:
    static_assert(UndoValueTraits<T>::kSupportsEmplace, "この型は純データから付け直せない（UndoValueTraits<T>::kSupportsEmplace）");
    AddComponentCommand(entt::registry* reg, entt::entity entity,
                        const T& value, const char* name)
        : m_reg(reg), m_entity(MakeRef(reg, entity)), m_value(UndoValueTraits<T>::Capture(value)), m_name(name) {}

    void Undo() override
    {
        const entt::entity e = m_entity.Resolve(*m_reg);
        if (e != entt::null && m_reg->all_of<T>(e))
            m_reg->remove<T>(e);
    }

    void Redo() override
    {
        const entt::entity e = m_entity.Resolve(*m_reg);
        if (e != entt::null)
            EmplaceValue<T>(*m_reg, e, m_value);
    }

    const char* GetName() const override { return m_name; }

private:
    entt::registry* m_reg;
    EntityRef    m_entity;
    T               m_value;
    const char*     m_name;
};

// ── 汎用コンポーネント削除コマンド ──
template<typename T>
class RemoveComponentCommand : public IUndoCommand
{
public:
    static_assert(UndoValueTraits<T>::kSupportsEmplace, "この型は純データから付け直せない（UndoValueTraits<T>::kSupportsEmplace）");
    RemoveComponentCommand(entt::registry* reg, entt::entity entity,
                           const T& removedValue, const char* name)
        : m_reg(reg), m_entity(MakeRef(reg, entity)), m_value(UndoValueTraits<T>::Capture(removedValue)), m_name(name) {}

    void Undo() override
    {
        const entt::entity e = m_entity.Resolve(*m_reg);
        if (e != entt::null)
            EmplaceValue<T>(*m_reg, e, m_value);
    }

    void Redo() override
    {
        const entt::entity e = m_entity.Resolve(*m_reg);
        if (e != entt::null && m_reg->all_of<T>(e))
            m_reg->remove<T>(e);
    }

    const char* GetName() const override { return m_name; }

private:
    entt::registry* m_reg;
    EntityRef    m_entity;
    T               m_value;
    const char*     m_name;
};

// ── LuaScript Attach コマンド ──
class AttachScriptCommand : public IUndoCommand
{
public:
    AttachScriptCommand(entt::registry* reg, entt::entity entity,
                        bool hadBefore, std::string oldPath, bool oldEnabled,
                        std::string newPath)
        : m_reg(reg), m_entity(MakeRef(reg, entity)),
          m_hadBefore(hadBefore), m_oldPath(std::move(oldPath)),
          m_oldEnabled(oldEnabled), m_newPath(std::move(newPath)) {}

    void Undo() override;
    void Redo() override;

    const char* GetName() const override { return "AttachScript"; }

private:
    entt::registry* m_reg;
    EntityRef    m_entity;
    bool            m_hadBefore;
    std::string     m_oldPath;
    bool            m_oldEnabled;
    // ★props も持つ。持たないと「別スクリプトへ差し替え → Undo」で
    //   パスは戻るのに**エンティティ個別に詰めた公開プロパティが全部消える**
    //   （AttachScriptToEntity は既存 props を残すのに、Undo 側が空の LuaScript で潰していた）。
    std::vector<ScriptProp> m_oldProps;
    std::string     m_newPath;

public:
    void SetOldProps(std::vector<ScriptProp> props) { m_oldProps = std::move(props); }
};

// ── LuaScript Detach コマンド ──
class DetachScriptCommand : public IUndoCommand
{
public:
    DetachScriptCommand(entt::registry* reg, entt::entity entity,
                        std::string oldPath, bool oldEnabled,
                        std::vector<ScriptProp> oldProps = {})
        : m_reg(reg), m_entity(MakeRef(reg, entity)),
          m_oldPath(std::move(oldPath)), m_oldEnabled(oldEnabled),
          m_oldProps(std::move(oldProps)) {}

    void Undo() override;
    void Redo() override;

    const char* GetName() const override { return "DetachScript"; }

private:
    entt::registry* m_reg;
    EntityRef    m_entity;
    std::string     m_oldPath;
    bool            m_oldEnabled;
    std::vector<ScriptProp> m_oldProps;   // Detach で失うのは主にここ（詰めた値）
};

} // namespace dx12e
