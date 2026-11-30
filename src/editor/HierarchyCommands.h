#pragma once

// ===== ヒエラルキーの Undo コマンド（フェーズ 1b）=====
//   EditorFlagCommand<T> … 非表示 / ロック / フォルダのタグの付け外し（複数対象を 1 エントリに束ねる）
// 親替え + 兄弟順は TransformCommand（Transform 丸ごと。parent と siblingOrder を含む）の CompositeCommand で積む。

#include <utility>
#include <vector>

#include <entt/entt.hpp>

#include "ecs/Components.h"
#include "editor/UndoCore.h"
#include "editor/undo/EntityRef.h"   // guid 参照（W2-A3。Stop で id が変わっても引ける）

namespace dx12e
{

template <class T>
class EditorFlagCommand : public IUndoCommand
{
public:
    struct Change { entt::entity e; bool before; bool after; };

    EditorFlagCommand(entt::registry* reg, std::vector<Change> changes, const char* name)
        : m_reg(reg), m_name(name)
    {
        m_items.reserve(changes.size());
        for (const Change& c : changes) m_items.push_back({ MakeRef(reg, c.e), c.before, c.after });
    }

    void Undo() override { for (const Item& c : m_items) Apply(c.ref, c.before); }
    void Redo() override { for (const Item& c : m_items) Apply(c.ref, c.after); }
    const char* GetName() const override { return m_name; }
    bool Empty() const { return m_items.empty(); }

private:
    struct Item { EntityRef ref; bool before; bool after; };

    void Apply(const EntityRef& ref, bool on)
    {
        const entt::entity e = ref.Resolve(*m_reg);
        if (e == entt::null) return;
        if (on) m_reg->template emplace_or_replace<T>(e);
        else    m_reg->template remove<T>(e);
    }

    entt::registry*   m_reg;
    std::vector<Item> m_items;
    const char*       m_name;   // 文字列リテラル
};

// ── フォルダ作成（空の親 + EditorFolder を作って選択をぶら下げる / Undo でフォルダを消して元へ戻す）──
// GroupCommand と同じ作りで、違いは EditorFolder タグと siblingOrder を持つことと、メンバーが空でもよいこと。
// Redo のたびにフォルダを作り直す（同じ guid を付け直す。子へ親を配り直す）。子自体は消さない。
class FolderCommand : public IUndoCommand
{
public:
    FolderCommand(entt::registry* reg, std::string name, entt::entity folder, entt::entity folderParent,
                  int siblingOrder, std::vector<std::pair<entt::entity, entt::entity>> children)
        : m_reg(reg), m_name(std::move(name)), m_folder(MakeRef(reg, folder)), m_folderParent(MakeRef(reg, folderParent)),
          m_order(siblingOrder)
    {
        m_children.reserve(children.size());
        for (const auto& [c, p] : children) m_children.push_back({ MakeRef(reg, c), MakeRef(reg, p) });
    }

    void Undo() override
    {
        for (const auto& [childRef, oldParentRef] : m_children)
        {
            const entt::entity child = childRef.Resolve(*m_reg);
            if (child != entt::null && m_reg->all_of<Transform>(child))
                m_reg->get<Transform>(child).parent = oldParentRef.Resolve(*m_reg);
        }
        const entt::entity folder = m_folder.Resolve(*m_reg);
        if (folder != entt::null) m_reg->destroy(folder);
        m_folder.hint = entt::null;   // guid は残す（Redo で同じ guid を付ける）
    }

    void Redo() override
    {
        entt::entity folder = m_folder.Resolve(*m_reg);
        if (folder == entt::null)
        {
            folder = m_reg->create();
            m_reg->emplace<NameTag>(folder, NameTag{m_name});
            Transform ft{};
            const entt::entity fp = m_folderParent.Resolve(*m_reg);
            if (fp != entt::null) ft.parent = fp;
            ft.siblingOrder = m_order;
            m_reg->emplace<Transform>(folder, ft);
            m_reg->emplace<EditorFolder>(folder);
            m_folder = AdoptRef(*m_reg, folder, m_folder.guid);
        }
        for (const auto& [childRef, oldParentRef] : m_children)
        {
            (void)oldParentRef;
            const entt::entity child = childRef.Resolve(*m_reg);
            if (child != entt::null && m_reg->all_of<Transform>(child))
                m_reg->get<Transform>(child).parent = folder;
        }
    }

    const char* GetName() const override { return "Folder"; }
    entt::entity Folder() const { return m_folder.Resolve(*m_reg); }

private:
    entt::registry* m_reg;
    std::string     m_name;
    EntityRef       m_folder;
    EntityRef       m_folderParent;
    int             m_order;
    std::vector<std::pair<EntityRef, EntityRef>> m_children;   // (子, 元の親)
};

// ── 空の子エンティティの作成（Undo で消す / Redo で作り直す）──
class CreateEmptyCommand : public IUndoCommand
{
public:
    CreateEmptyCommand(entt::registry* reg, std::string name, entt::entity e, entt::entity parent)
        : m_reg(reg), m_name(std::move(name)), m_e(MakeRef(reg, e)), m_parent(MakeRef(reg, parent)) {}

    void Undo() override
    {
        const entt::entity e = m_e.Resolve(*m_reg);
        if (e != entt::null) m_reg->destroy(e);
        m_e.hint = entt::null;   // guid は残す（Redo で同じ guid を付ける）
    }
    void Redo() override
    {
        if (m_e.Resolve(*m_reg) != entt::null) return;
        const entt::entity e = m_reg->create();
        m_reg->emplace<NameTag>(e, NameTag{m_name});
        Transform t{};
        const entt::entity p = m_parent.Resolve(*m_reg);
        if (p != entt::null) t.parent = p;
        m_reg->emplace<Transform>(e, t);
        m_e = AdoptRef(*m_reg, e, m_e.guid);
    }
    const char* GetName() const override { return "Create"; }

private:
    entt::registry* m_reg;
    std::string     m_name;
    EntityRef       m_e;
    EntityRef       m_parent;
};

} // namespace dx12e
