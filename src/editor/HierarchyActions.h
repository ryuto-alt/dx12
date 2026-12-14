#pragma once

// ===== ヒエラルキーの操作（Undo つき）=====
// パネルのボタン・右クリックメニュー・ショートカット・コマンドパレットが共通で呼ぶ。
//   ToggleFlag<T>   … 非表示 / ロック / フォルダを、対象すべてに同じ状態で付ける・外す（1 エントリの Undo）
//   ApplyIsolate<T> … Alt+クリック: 「これだけ残す」/ もう一度で全部降ろす
//   ApplyDrop       … ドロップ計画（親替え + 兄弟順）を適用して Undo を積む
//   CreateFolder    … 選択（無ければ空）を中に入れるフォルダを作る
// 純ロジックは HierarchyLogic.h。ここは registry + Undo に触る層（ImGui には依存しない）。

#include <algorithm>
#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

#include <entt/entt.hpp>

#include "scene/FolderOps.h"
#include "ecs/components/EditorMarkers.h"
#include "ecs/components/GridPlane.h"
#include "ecs/components/NameTag.h"
#include "ecs/components/Transform.h"

#include "editor/EditorContext.h"
#include "editor/HierarchyCommands.h"
#include "editor/HierarchyLogic.h"
#include "editor/TransformMath.h"
#include "editor/UndoSystem.h"

namespace dx12e::hier
{

// 対象すべてを want にする。すでに want のものは触らない。積んだら true。
template <class T>
inline bool ToggleFlag(entt::registry& reg, EditorContext& ctx, const std::vector<entt::entity>& targets,
                       bool want, const char* undoName)
{
    std::vector<typename EditorFlagCommand<T>::Change> ch;
    for (entt::entity e : targets)
    {
        if (!reg.valid(e)) continue;
        const bool now = eflags::Self<T>(reg, e);
        if (now == want) continue;
        ch.push_back({e, now, want});
    }
    if (ch.empty()) return false;
    auto cmd = std::make_unique<EditorFlagCommand<T>>(&reg, std::move(ch), undoName);
    cmd->Redo();
    ctx.undoSystem.PushCommand(std::move(cmd));
    return true;
}

// Alt+クリック。今「e だけ」ならすべて降ろす / そうでなければ e だけ残す。
// 戻り値: 実際にやった動作（テストが見る）。
template <class T>
inline AltAction ApplyIsolate(entt::registry& reg, EditorContext& ctx, const Index& idx, entt::entity e, const char* undoName)
{
    const AltAction act = AltClickAction<T>(reg, idx, e);
    std::vector<typename EditorFlagCommand<T>::Change> ch;
    if (act == AltAction::ClearAll)
    {
        for (entt::entity x : PlanClearAll<T>(reg)) ch.push_back({x, true, false});
    }
    else
    {
        const FlagPlan<T> plan = PlanIsolate<T>(reg, idx, e);
        for (entt::entity x : plan.clear) ch.push_back({x, true, false});
        for (entt::entity x : plan.set)   ch.push_back({x, false, true});
    }
    if (!ch.empty())
    {
        auto cmd = std::make_unique<EditorFlagCommand<T>>(&reg, std::move(ch), undoName);
        cmd->Redo();
        ctx.undoSystem.PushCommand(std::move(cmd));
    }
    return act;
}

// ドロップ計画を適用する。keepWorld=true ならワールド位置を保って親を替える（Shift でローカル値そのまま）。
// 触った全エンティティの Transform（parent / siblingOrder / 位置…）を before / after で 1 エントリの Undo に積む。
// 戻り値: 何か変わったか。
inline void ReparentKeepWorldExact(entt::registry& reg, entt::entity e, entt::entity np);   // 下で定義（フォルダの出入りは値をそのまま使う）

inline bool ApplyDrop(entt::registry& reg, EditorContext& ctx, const DropPlan& plan, bool keepWorld)
{
    if (!plan.ok) return false;
    std::vector<std::pair<entt::entity, Transform>> before;
    auto remember = [&](entt::entity e) {
        for (const auto& p : before) if (p.first == e) return;
        before.emplace_back(e, reg.get<Transform>(e));
    };
    for (entt::entity m : plan.moving) remember(m);
    for (const OrderChange& o : plan.orders) remember(o.e);

    for (entt::entity m : plan.moving)
        if (reg.get<Transform>(m).parent != plan.newParent)
        {
            if (keepWorld) ReparentKeepWorldExact(reg, m, plan.newParent);
            else           xform::Reparent(reg, m, plan.newParent, false);
        }
    for (const OrderChange& o : plan.orders)
        reg.get<Transform>(o.e).siblingOrder = o.order;

    auto composite = std::make_unique<CompositeCommand>("Reparent");
    for (const auto& [e, b] : before)
    {
        const Transform& a = reg.get<Transform>(e);
        const bool changed = b.parent != a.parent || b.siblingOrder != a.siblingOrder
            || b.position.x != a.position.x || b.position.y != a.position.y || b.position.z != a.position.z
            || b.rotation.x != a.rotation.x || b.rotation.y != a.rotation.y || b.rotation.z != a.rotation.z
            || b.scale.x != a.scale.x || b.scale.y != a.scale.y || b.scale.z != a.scale.z;
        if (changed) composite->Add(std::make_unique<TransformCommand>(&reg, e, b, a));
    }
    if (composite->Empty()) return false;
    ctx.undoSystem.PushCommand(std::move(composite));
    return true;
}

// 選択のうち最上位だけ（祖先も選ばれている子・重複・無効・内部用グリッドは除く）。選択順を保つ。
inline std::vector<entt::entity> TopLevelMembers(const entt::registry& reg, const std::vector<entt::entity>& selection)
{
    std::unordered_set<entt::entity> sel(selection.begin(), selection.end());
    std::unordered_set<entt::entity> seen;
    std::vector<entt::entity> out;
    for (entt::entity e : selection)
    {
        if (!reg.valid(e) || !reg.all_of<Transform>(e) || reg.all_of<GridPlane>(e)) continue;
        bool anc = false;
        const auto* t = reg.try_get<Transform>(e);
        entt::entity cur = t ? t->parent : entt::null;
        for (int d = 0; cur != entt::null && reg.valid(cur) && d < 4096; ++d)
        {
            if (sel.count(cur)) { anc = true; break; }
            const auto* pt = reg.try_get<Transform>(cur);
            cur = pt ? pt->parent : entt::null;
        }
        if (!anc && seen.insert(e).second) out.push_back(e);
    }
    return out;
}

// e の親を np へ付け替える（ワールド位置を保つ）。np がフォルダ（単位）で e の今の親と同じ祖先を共有するなど、
// 逆算せずに済む場合（親が同じ / 親がフォルダの親）は値をそのまま使う＝浮動小数点の誤差を入れない。
inline void ReparentKeepWorldExact(entt::registry& reg, entt::entity e, entt::entity np)
{
    if (!xform::CanReparent(reg, e, np)) return;
    Transform& t = reg.get<Transform>(e);
    if (t.parent == np) return;
    // 今の親が（単位の）フォルダで、新しい親がそのフォルダの親、またはその逆なら、ワールドは値そのまま
    auto identityFolderOf = [&](entt::entity f, entt::entity expectParent) {
        if (f == entt::null || !reg.valid(f) || !eflags::Self<EditorFolder>(reg, f)) return false;
        const Transform* ft = reg.try_get<Transform>(f);
        return ft && ft->parent == expectParent && fops::IsIdentityTransform(*ft);
    };
    if (identityFolderOf(t.parent, np) || identityFolderOf(np, t.parent))
    {
        t.parent = np;
        return;
    }
    xform::Reparent(reg, e, np, /*keepWorld=*/true);
}

// フォルダを作る。selection の最上位を新しいフォルダの子にする。
// フォルダの親は、メンバーの元の親が全員同じならそこ（階層の位置を保つ）。違う物が混ざるときはルート。
//   ★ワールド位置は必ず保つ（フォルダの Transform は単位なので、同じ親の下なら子のローカル値はそのまま。親が違う物が混ざるときだけ逆算する）。
//   ★「まとめる」は 1 回の Undo（フォルダの生成 + 全員の付け替え）。
//   parentOverride が null でなければ、そこを親にして（メンバーの元の親は見ずに）フォルダを作る（右クリック「子を作成 > フォルダ」用）。
//   color / note はフォルダの見た目と注釈（color: -1 = なし / 0..7 = パレット / 0x1000000|RGB = 任意色）。
// 戻り値は作ったフォルダ。
inline entt::entity CreateFolder(entt::registry& reg, EditorContext& ctx, const std::vector<entt::entity>& selection,
                                 const char* name = "Folder", entt::entity parentOverride = entt::null,
                                 int color = -1, const std::string& note = std::string())
{
    const std::vector<entt::entity> members = TopLevelMembers(reg, selection);
    entt::entity folderParent = entt::null;
    if (parentOverride != entt::null && reg.valid(parentOverride) && reg.all_of<Transform>(parentOverride))
        folderParent = parentOverride;
    else if (!members.empty())
    {
        const entt::entity first = reg.get<Transform>(members.front()).parent;
        const bool same = std::all_of(members.begin(), members.end(), [&](entt::entity m) { return reg.get<Transform>(m).parent == first; });
        if (same && (first == entt::null || reg.valid(first))) folderParent = first;
    }
    // 親が違う物が混ざるときは、フォルダを（フォルダの親を持たない）ルートへ。メンバーはワールドを保って入る。
    // メンバーの親の中にフォルダ自身の子孫になるもの（循環）が無いよう、folderParent がメンバーの子孫なら外す
    for (entt::entity m : members)
        if (folderParent != entt::null && IsAncestor(reg, m, folderParent)) { folderParent = entt::null; break; }

    const entt::entity folder = reg.create();
    reg.emplace<NameTag>(folder, NameTag{name});
    Transform ft{};
    ft.parent = folderParent;
    if (!members.empty() && parentOverride == entt::null)
    {
        int order = reg.get<Transform>(members.front()).siblingOrder;
        for (entt::entity m : members) order = (std::min)(order, reg.get<Transform>(m).siblingOrder);
        ft.siblingOrder = order;   // 元の位置あたりに置く
    }
    reg.emplace<Transform>(folder, ft);
    reg.emplace<EditorFolder>(folder, EditorFolder{color, note});

    auto composite = std::make_unique<CompositeCommand>("Folder");
    composite->Add(std::make_unique<FolderLifeCommand>(&reg, folder, /*exists=*/true));
    for (entt::entity m : members)
    {
        const Transform before = reg.get<Transform>(m);
        ReparentKeepWorldExact(reg, m, folder);
        composite->Add(std::make_unique<TransformCommand>(&reg, m, before, reg.get<Transform>(m)));
    }
    ctx.undoSystem.PushCommand(std::move(composite));
    return folder;
}

// フォルダを解除する: 中身を 1 段上（フォルダの親。無ければルート）へ出し、フォルダを消す。ワールド位置は保つ。
// 中身はフォルダのあった位置に並べる。複数のフォルダを 1 回の Undo にまとめる（入れ子は内側から）。
// 戻り値: 解除した中身（選択しなおす用。無ければ空）。
inline std::vector<entt::entity> UngroupFolders(entt::registry& reg, EditorContext& ctx, std::vector<entt::entity> folders)
{
    folders.erase(std::remove_if(folders.begin(), folders.end(), [&](entt::entity f) {
        return !reg.valid(f) || !eflags::Self<EditorFolder>(reg, f) || !reg.all_of<Transform>(f);
    }), folders.end());
    if (folders.empty()) return {};
    // 深い方（内側）から
    auto depthOf = [&](entt::entity e) {
        int d = 0;
        for (entt::entity c = reg.get<Transform>(e).parent; c != entt::null && reg.valid(c) && d < 4096; ++d)
        {
            const Transform* pt = reg.try_get<Transform>(c);
            c = pt ? pt->parent : entt::null;
        }
        return d;
    };
    std::stable_sort(folders.begin(), folders.end(), [&](entt::entity a, entt::entity b) { return depthOf(a) > depthOf(b); });

    auto composite = std::make_unique<CompositeCommand>("Ungroup Folder");
    std::vector<entt::entity> moved;
    for (entt::entity folder : folders)
    {
        if (!reg.valid(folder)) continue;
        Index idx; idx.Build(reg);
        const auto [cp, cn] = idx.Children(folder);
        const std::vector<entt::entity> kids(cp, cp + cn);
        const entt::entity np = reg.get<Transform>(folder).parent;
        const DropPlan plan = kids.empty() ? DropPlan{} : PlanDrop(reg, kids, folder, DropZone::After, idx);

        auto life = std::make_unique<FolderLifeCommand>(&reg, folder, /*exists=*/false);   // 消す前の状態を控える

        std::vector<std::pair<entt::entity, Transform>> before;
        auto remember = [&](entt::entity e) {
            for (const auto& p : before) if (p.first == e) return;
            before.emplace_back(e, reg.get<Transform>(e));
        };
        for (entt::entity m : plan.moving) remember(m);
        for (const OrderChange& o : plan.orders) remember(o.e);
        for (entt::entity m : plan.moving) { ReparentKeepWorldExact(reg, m, np); moved.push_back(m); }
        for (const OrderChange& o : plan.orders) reg.get<Transform>(o.e).siblingOrder = o.order;
        for (const auto& [e, b] : before)
            composite->Add(std::make_unique<TransformCommand>(&reg, e, b, reg.get<Transform>(e)));
        composite->Add(std::move(life));
        reg.destroy(folder);
    }
    if (!composite->Empty()) ctx.undoSystem.PushCommand(std::move(composite));
    return moved;
}

// 空の子を 1 つ作る（右クリック「子を作成」）。
inline entt::entity CreateEmptyChild(entt::registry& reg, EditorContext& ctx, entt::entity parent, const char* name = "Empty")
{
    if (parent != entt::null && (!reg.valid(parent) || !reg.all_of<Transform>(parent))) return entt::null;
    const entt::entity e = reg.create();
    reg.emplace<NameTag>(e, NameTag{name});
    Transform t{};
    t.parent = parent;
    reg.emplace<Transform>(e, t);
    ctx.undoSystem.PushCommand(std::make_unique<CreateEmptyCommand>(&reg, name, e, parent));
    return e;
}

} // namespace dx12e::hier
