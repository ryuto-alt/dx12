// guid 参照の Undo（W2-A3 / MOD-ED-04 / BUG-05 / BUG-32）の単体テスト。GPU 不要。
//   (1) 作る → 動かす → 消す → Undo ×2 → 同じ guid で戻り、動かした値が残る
//   (2) 消したエンティティを参照するコマンド（親子付け / Lua プロパティ / グループ）が Undo の後に解決できる
//   (3) Play → Stop で entt の id がずれる条件（preserveEntityIds を使わない再読込 + 空き列を荒らす）でも全部戻る
//   (4) 1 万体で GuidIndex の作り直しが 2ms 以下
//   (5) 保存点: 保存 → 編集 → Undo で内容が保存時と同じ（guid も同じ）・トランザクションで深さの数え方が変わらない
//   ほか: EntityRef の既定の振る舞い（保存しないエンティティに guid を振らない）、削除の Undo が選択を戻す（BUG-32）、
//        Undo / Redo の 1,000 回のランダム列（固定のシード）が壊れない。
#include "scene/Scene.h"
#include "scene/SceneSerializer.h"
#include "ecs/components/ComponentCommon.h"
#include "ecs/components/EntityGuid.h"
#include "ecs/components/LuaScript.h"
#include "ecs/components/NameTag.h"
#include "ecs/components/Transform.h"
#include "ecs/components/Trigger.h"
#include <entt/entt.hpp>
#include "renderer/Mesh.h"
#include "editor/UndoCore.h"
#include "editor/UndoSystem.h"
#include "editor/HierarchyCommands.h"
#include "editor/undo/ComponentEditTraits.h"
#include "editor/undo/GuidIndex.h"
#include "editor/undo/ScriptPropertyUndo.h"
#include "editor/undo/UndoSelectionBridge.h"


#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <random>
#include <string>
#include <vector>

using namespace dx12e;

namespace
{
int g_checks = 0, g_failures = 0;
#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) {                                                       \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            ++g_failures;                                                    \
        }                                                                    \
    } while (0)

// NameTag と Transform を持つ（= 保存の対象）。guid は付けない（Undo に積まれた時点で確定する）。
entt::entity AddPlain(Scene& s, const char* name, float x = 0.0f)
{
    auto& reg = s.GetRegistry();
    const entt::entity e = reg.create();
    reg.emplace<NameTag>(e, NameTag{ name });
    Transform t; t.position = { x, 0.0f, 0.0f };
    reg.emplace<Transform>(e, t);
    return e;
}

// NameTag の数（プールの size() は in-place delete の墓石を数えうるので、実際に走査する）
size_t CountNames(entt::registry& reg)
{
    size_t n = 0;
    for (auto [e, t] : reg.view<NameTag>().each()) { (void)e; (void)t; ++n; }
    return n;
}

uint64_t GuidOf(entt::registry& reg, entt::entity e)
{
    const auto* g = reg.try_get<EntityGuid>(e);
    return g ? g->value : 0;
}

// ① Delete コマンドを積んで消す（呼び出し側の手順と同じ: スナップショット → コマンド作成 → 削除）
void DeleteSubtree(Scene& scene, UndoSystem& undo, const std::vector<entt::entity>& roots)
{
    auto& reg = scene.GetRegistry();
    std::vector<entt::entity> subtree = roots;   // 呼び出し側（ApplicationRender）と同じ: 親→子の幅優先で子孫を集める
    for (size_t i = 0; i < subtree.size(); ++i)
        for (auto [c, t] : reg.view<const Transform>().each())
            if (t.parent == subtree[i] && std::find(subtree.begin(), subtree.end(), c) == subtree.end()) subtree.push_back(c);
    std::vector<DeletedEntityRecord> recs;
    for (entt::entity e : subtree)
    {
        DeletedEntityRecord r;
        r.snapshot = SceneSerializer::SerializeEntity(scene, e, "");
        if (reg.all_of<Transform>(e))
        {
            const auto it = std::find(subtree.begin(), subtree.end(), reg.get<Transform>(e).parent);
            if (it != subtree.end()) r.parentLocalIndex = static_cast<int>(it - subtree.begin());
        }
        recs.push_back(std::move(r));
    }
    const entt::entity ext = reg.get<Transform>(subtree[0]).parent;
    undo.PushCommand(std::make_unique<DeleteEntityCommand>(&scene, "", std::move(recs), subtree, ext));
    for (auto it = subtree.rbegin(); it != subtree.rend(); ++it)
        if (reg.valid(*it)) scene.Remove(Entity(*it, &reg));
}

// Stop 相当だが id を保たない（create(hint) が失敗した状況の再現）。空き列を荒らしてから読み直すので、
// 同じ guid のエンティティの entt の id は必ず変わる。
void StopWithShiftedIds(Scene& scene, const std::string& snap)
{
    auto& reg = scene.GetRegistry();
    // Clear の前に余分なエンティティを足す: 解放の順が変わり、読み直しで同じ guid のエンティティが別の番号になる
    // （LoadFromString も Clear を呼ぶので、足した分はそこで消える。ここで握り続けない）。
    for (int i = 0; i < 7; ++i) (void)reg.create();
    scene.Clear();
    SceneSerializer::SceneLoadOptions opts;
    opts.preserveEntityIds = false;
    const bool ok = SceneSerializer::LoadFromString(scene, snap, "", &opts);
    CHECK(ok);
    GuidIndex::Rebuild(reg);   // AppAccess::OnSceneEntitiesRebuilt
}

// 選択の橋（EditorLayer が差すものの代わり）
struct FakeSelection
{
    std::vector<entt::entity> list;
    entt::entity primary = entt::null;
    static void Capture(void* u, entt::registry& reg, std::vector<u64>& out)
    {
        auto* s = static_cast<FakeSelection*>(u);
        auto push = [&](entt::entity e) { const u64 g = GuidIndex::Ensure(reg, e); if (g) out.push_back(g); };
        if (s->primary != entt::null) push(s->primary);
        for (entt::entity e : s->list) if (e != s->primary) push(e);
    }
    static void Restore(void* u, const std::vector<entt::entity>& primaryFirst)
    {
        auto* s = static_cast<FakeSelection*>(u);
        s->list.assign(primaryFirst.begin() + 1, primaryFirst.end());
        s->list.push_back(primaryFirst.front());
        s->primary = primaryFirst.front();
    }
};
} // namespace

int main()
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);

    std::puts("section EntityRef");
    {
        Scene scene;
        auto& reg = scene.GetRegistry();
        const entt::entity e = AddPlain(scene, "A");
        CHECK(GuidOf(reg, e) == 0);
        const EntityRef r = MakeRef(reg, e);
        CHECK(r.guid != 0 && GuidOf(reg, e) == r.guid);   // Undo に積まれる時点で確定する
        CHECK(r.Resolve(reg) == e);
        CHECK(GuidIndex::Find(reg, r.guid) == e);

        // 保存しない一時エンティティ（NameTag / Transform が無い）には guid を振らない
        const entt::entity tmp = reg.create();
        reg.emplace<Transform>(tmp);
        const EntityRef t = MakeRef(reg, tmp);
        CHECK(t.guid == 0 && GuidOf(reg, tmp) == 0);
        CHECK(t.Resolve(reg) == tmp);   // hint だけで引ける
        reg.destroy(tmp);
        CHECK(t.Resolve(reg) == entt::null);

        // 無効なエンティティ
        const EntityRef n = MakeRef(reg, static_cast<entt::entity>(entt::null));
        CHECK(n.guid == 0 && n.Resolve(reg) == entt::null && n.IsNull());

        // id が変わっても guid で引ける（hint が古い）
        const uint64_t g = r.guid;
        reg.destroy(e);
        CHECK(r.Resolve(reg) == entt::null);
        const entt::entity e2 = reg.create();
        reg.emplace<NameTag>(e2, NameTag{ "A" });
        reg.emplace<Transform>(e2);
        reg.emplace<EntityGuid>(e2, EntityGuid{ g });
        CHECK(r.Resolve(reg) == e2 && r.hint == e2);
        // 信号を通さずに値を書いた場合も、見つからなければ走査で拾う
        const entt::entity e3 = reg.create();
        reg.emplace<NameTag>(e3, NameTag{ "B" });
        reg.emplace<Transform>(e3);
        reg.emplace<EntityGuid>(e3);
        reg.get<EntityGuid>(e3).value = 0xBEEFull;
        CHECK(GuidIndex::Find(reg, 0xBEEFull) == e3);
    }

    std::puts("section 1: create -> move -> delete -> undo x2");
    {
        Scene scene;
        auto& reg = scene.GetRegistry();
        UndoSystem undo;
        const entt::entity e = AddPlain(scene, "Box", 1.0f);
        undo.PushCommand(std::make_unique<SpawnEntityCommand>(&scene, "", e));
        const uint64_t guid = GuidOf(reg, e);
        CHECK(guid != 0);

        const Transform before = reg.get<Transform>(e);
        reg.get<Transform>(e).position = { 5.0f, 6.0f, 7.0f };
        undo.PushCommand(std::make_unique<TransformCommand>(&reg, e, before, reg.get<Transform>(e)));
        DeleteSubtree(scene, undo, { e });
        CHECK(CountNames(reg) == 0);

        undo.Undo();   // 削除を戻す
        entt::entity r = GuidIndex::Find(reg, guid);
        CHECK(r != entt::null);                                    // 同じ guid で生き返る
        CHECK(reg.get<Transform>(r).position.x == 5.0f);           // 動かした値が残る
        undo.Undo();   // 移動を戻す（作り直された id に対して guid で当たる）
        r = GuidIndex::Find(reg, guid);
        CHECK(r != entt::null && reg.get<Transform>(r).position.x == 1.0f);
        undo.Undo();   // 作成を戻す
        CHECK(CountNames(reg) == 0);
        undo.Redo(); undo.Redo(); undo.Redo();
        r = GuidIndex::Find(reg, guid);
        CHECK(r == entt::null && CountNames(reg) == 0);   // 3 回目の Redo は削除
        undo.Undo();
        r = GuidIndex::Find(reg, guid);
        CHECK(r != entt::null && reg.get<Transform>(r).position.x == 5.0f);
    }

    std::puts("section 2: references to a deleted entity");
    {
        Scene scene;
        auto& reg = scene.GetRegistry();
        UndoSystem undo;
        const entt::entity P = AddPlain(scene, "P");
        const entt::entity C = AddPlain(scene, "C");
        // 親子付け（TransformCommand。Transform::parent も guid で持つ）
        const Transform tb = reg.get<Transform>(C);
        reg.get<Transform>(C).parent = P;
        undo.PushCommand(std::make_unique<TransformCommand>(&reg, C, tb, reg.get<Transform>(C)));
        // P と C のサブツリーを消す
        DeleteSubtree(scene, undo, { P, C });
        const uint64_t gp = GuidOf(reg, P) ? 0 : 0;   // P は破棄済み。guid はコマンドが持つ
        (void)gp;
        undo.Undo();   // サブツリーが新しい id で戻る
        CHECK(CountNames(reg) == 2);
        undo.Undo();   // 親子付けを戻す: C の親が null
        entt::entity c2 = entt::null, p2 = entt::null;
        for (auto [e, n] : reg.view<NameTag>().each()) { if (n.name == "C") c2 = e; else p2 = e; }
        CHECK(c2 != entt::null && reg.get<Transform>(c2).parent == entt::null);
        undo.Redo();   // 親子付けをやり直す: 親は「新しい id の P」へ guid で当たる
        CHECK(reg.get<Transform>(c2).parent == p2 && reg.valid(p2));

        // グループ: 作り直しても同じ guid
        undo.Redo();   // 削除をやり直す
        undo.Undo();
        for (auto [e, n] : reg.view<NameTag>().each()) if (n.name == "C") c2 = e;   // 戻した後の id
        const entt::entity g = reg.create();
        reg.emplace<NameTag>(g, NameTag{ "Group" });
        reg.emplace<Transform>(g);
        reg.get<Transform>(c2).parent = g;
        std::vector<std::pair<entt::entity, entt::entity>> kids{ { c2, entt::null } };
        undo.PushCommand(std::make_unique<GroupCommand>(&reg, "Group", g, entt::null, kids));
        const uint64_t groupGuid = GuidOf(reg, g);
        CHECK(groupGuid != 0);
        undo.Undo();
        CHECK(GuidIndex::Find(reg, groupGuid) == entt::null && reg.get<Transform>(c2).parent == entt::null);
        undo.Redo();
        const entt::entity g2 = GuidIndex::Find(reg, groupGuid);
        CHECK(g2 != entt::null && reg.get<Transform>(c2).parent == g2);   // 同じ guid で作り直される

        // Lua のプロパティ: 消して戻した（id が変わった）エンティティへ guid で当たる
        const entt::entity s = AddPlain(scene, "S");
        LuaScript ls; ls.scriptPath = "x.lua";
        ScriptProp sp; sp.name = "speed"; sp.type = ScriptPropType::Float; sp.num = 1.0;
        ls.props = { sp };
        reg.emplace<LuaScript>(s, std::move(ls));
        ScriptProp after = reg.get<LuaScript>(s).props[0]; after.num = 9.0;
        ScriptPropertyChange ch;
        CHECK(MakeScriptPropertyChange(reg, s, "speed", sp, after, ch));
        CHECK(ch.entityGuid != 0);
        reg.get<LuaScript>(s).props[0] = after;
        UndoSystem undo2;
        undo2.PushCommand(std::make_unique<ScriptPropertyUndo>(&reg, ch));
        const uint64_t sg = ch.entityGuid;
        const ScriptProp keep = reg.get<LuaScript>(s).props[0];
        reg.destroy(s);
        const entt::entity s2 = reg.create();   // 新しい id
        reg.emplace<NameTag>(s2, NameTag{ "S" });
        reg.emplace<Transform>(s2);
        reg.emplace<EntityGuid>(s2, EntityGuid{ sg });
        LuaScript ls2; ls2.scriptPath = "x.lua"; ls2.props = { keep };
        reg.emplace<LuaScript>(s2, std::move(ls2));
        undo2.Undo();
        CHECK(reg.get<LuaScript>(s2).props[0].num == 1.0);
    }

    std::puts("section 2b: Trigger target and prefab revert after the target was deleted");
    {
        Scene scene;
        auto& reg = scene.GetRegistry();
        UndoSystem undo;
        // Trigger の target（targetGuid）が指すエンティティを消して Undo しても、同じ guid で当たる
        const entt::entity T = AddPlain(scene, "Target");
        const entt::entity X = AddPlain(scene, "Trigger");
        const uint64_t tg = GuidIndex::Ensure(reg, T);
        CHECK(tg != 0);
        Trigger trig0;
        Trigger trig1;
        TriggerAction act; act.target = "Target"; act.targetGuid = tg;
        trig1.actions.push_back(act);
        reg.emplace<Trigger>(X, trig0);
        reg.get<Trigger>(X) = trig1;
        undo.PushCommand(std::make_unique<ComponentEditCommand<Trigger>>(&reg, X, trig0, trig1, "Trigger"));
        DeleteSubtree(scene, undo, { T });
        CHECK(GuidIndex::Find(reg, tg) == entt::null);
        undo.Undo();   // 削除を戻す（新しい id）
        const entt::entity T2 = GuidIndex::Find(reg, tg);
        CHECK(T2 != entt::null && reg.get<NameTag>(T2).name == "Target");
        CHECK(reg.get<Trigger>(X).actions.size() == 1 && reg.get<Trigger>(X).actions[0].targetGuid == GuidOf(reg, T2));
        undo.Undo();   // Trigger の編集を戻す
        CHECK(reg.get<Trigger>(X).actions.empty());

        // プレハブの Revert（サブツリーの入れ替え）の後で、そのサブツリーを消して戻しても Undo が解決できる
        Scene scene2;
        auto& reg2 = scene2.GetRegistry();
        UndoSystem undo2;
        const entt::entity R = AddPlain(scene2, "PrefabRoot", 0.0f);
        const entt::entity K = AddPlain(scene2, "PrefabKid", 1.0f);
        reg2.get<Transform>(K).parent = R;
        GuidIndex::Ensure(reg2, R); GuidIndex::Ensure(reg2, K);
        const uint64_t rg = GuidOf(reg2, R), kg = GuidOf(reg2, K);
        reg2.get<Transform>(K).position.x = 5.0f;   // 上書きされた値
        const std::string overridden = SceneSerializer::SerializeSubtree(scene2, R, "");
        reg2.get<Transform>(K).position.x = 1.0f;   // Revert 後の値
        undo2.PushCommand(std::make_unique<PrefabRevertCommand>(&scene2, "", overridden, std::vector<entt::entity>{ R, K }, entt::null));
        DeleteSubtree(scene2, undo2, { R });
        CHECK(CountNames(reg2) == 0);
        undo2.Undo();   // 消したサブツリーが戻る
        CHECK(CountNames(reg2) == 2);
        undo2.Undo();   // Revert を戻す: 新しい id でも guid で当たり、上書きされた値が戻る
        const entt::entity K2 = GuidIndex::Find(reg2, kg);
        CHECK(GuidIndex::Find(reg2, rg) != entt::null && K2 != entt::null);
        CHECK(K2 != entt::null && reg2.get<Transform>(K2).position.x == 5.0f);
        CHECK(K2 != entt::null && GuidIndex::Find(reg2, rg) == reg2.get<Transform>(K2).parent);
        undo2.Redo();
        CHECK(reg2.get<Transform>(GuidIndex::Find(reg2, kg)).position.x == 1.0f);
    }

    std::puts("section 2c: ClearIfIdBound (Stop without preserved ids)");
    {
        struct RawIdCmd : IUndoCommand
        {
            void Undo() override {}
            void Redo() override {}
            const char* GetName() const override { return "raw"; }
            RawIdCommandTag tag;   // 生 id の印（UndoCore.h の形は変えない）
        };
        Scene scene;
        UndoSystem undo;
        const entt::entity a = AddPlain(scene, "A");
        undo.PushCommand(std::make_unique<SpawnEntityCommand>(&scene, "", a));
        CHECK(!ClearUndoIfIdBound(undo) && undo.UndoDepth() == 1);   // guid で引くものだけなら残す
        auto comp = std::make_unique<CompositeCommand>("c");
        comp->Add(std::make_unique<RawIdCmd>());
        undo.PushCommand(std::move(comp));                        // 束ねた中に生 id があっても見つける
        CHECK(ClearUndoIfIdBound(undo) && undo.UndoDepth() == 0);
        struct NamedCmd : IUndoCommand
        {
            void Undo() override {}
            void Redo() override {}
            const char* GetName() const override { return "frozen-raw"; }
        };
        undo.PushCommand(std::make_unique<NamedCmd>());
        CHECK(!ClearUndoIfIdBound(undo, { "other" }) && undo.UndoDepth() == 1);
        CHECK(ClearUndoIfIdBound(undo, { "frozen-raw" }) && undo.UndoDepth() == 0);   // 名前で指す経路（凍結のファイルのコマンド用）
    }

    std::puts("section 3: Play -> Stop with shifted ids, Ctrl+Z x N");
    {
        Scene scene;
        auto& reg = scene.GetRegistry();
        UndoSystem undo;
        // 操作列（Play の前）
        const entt::entity a = AddPlain(scene, "A", 1.0f);
        undo.PushCommand(std::make_unique<SpawnEntityCommand>(&scene, "", a));
        const entt::entity b = AddPlain(scene, "B", 2.0f);
        undo.PushCommand(std::make_unique<SpawnEntityCommand>(&scene, "", b));
        {
            const Transform tb = reg.get<Transform>(a);
            reg.get<Transform>(a).position.x = 10.0f;
            undo.PushCommand(std::make_unique<TransformCommand>(&reg, a, tb, reg.get<Transform>(a)));
        }
        {
            const Transform tb = reg.get<Transform>(b);
            reg.get<Transform>(b).parent = a;
            undo.PushCommand(std::make_unique<TransformCommand>(&reg, b, tb, reg.get<Transform>(b)));
        }
        const entt::entity c = AddPlain(scene, "C", 3.0f);
        undo.PushCommand(std::make_unique<SpawnEntityCommand>(&scene, "", c));
        DeleteSubtree(scene, undo, { c });
        {
            // Group（フォルダ）
            const entt::entity f = reg.create();
            reg.emplace<NameTag>(f, NameTag{ "Folder" });
            reg.emplace<Transform>(f);
            reg.get<Transform>(a).parent = f;
            std::vector<std::pair<entt::entity, entt::entity>> kids{ { a, entt::null } };
            undo.PushCommand(std::make_unique<FolderCommand>(&reg, "Folder", f, entt::null, 0, kids));
        }
        const size_t depth = undo.UndoDepth();
        CHECK(depth == 7);

        // Play 開始（スナップショットと位置を控える）
        const uint64_t ps = undo.PushSeq(), hs = undo.LastHumanEditSeq();
        const std::string snap = SceneSerializer::SaveToString(scene, "", true);
        // Play 中の編集（Stop で捨てられる）
        {
            const entt::entity x = AddPlain(scene, "Runtime", 0.0f);
            undo.PushCommand(std::make_unique<SpawnEntityCommand>(&scene, "", x));
        }
        // Stop: id がずれる
        entt::entity oldA = a;
        StopWithShiftedIds(scene, snap);
        undo.TruncateTo(ps, hs);
        CHECK(undo.UndoDepth() == depth);
        {
            entt::entity na = entt::null;
            for (auto [e, n] : reg.view<NameTag>().each()) if (n.name == "A") na = e;
            CHECK(na != entt::null);
            CHECK(na != oldA);   // 注入が効いている（id が変わった）
        }

        // Ctrl+Z を全部
        for (size_t i = 0; i < depth; ++i)
        {
            CHECK(undo.CanUndo());
            undo.Undo();
        }
        CHECK(!undo.CanUndo());
        CHECK(CountNames(reg) == 0);   // 作った 3 つ（A, B, C）が全部消え、フォルダも消えた
        // Redo も全部
        for (size_t i = 0; i < depth; ++i) { CHECK(undo.CanRedo()); undo.Redo(); }
        CHECK(CountNames(reg) == 2 + 1);   // A, B, Folder（C は削除済み）
        entt::entity na = entt::null, nb = entt::null, nf = entt::null;
        for (auto [e, n] : reg.view<NameTag>().each())
        {
            if (n.name == "A") na = e; else if (n.name == "B") nb = e; else if (n.name == "Folder") nf = e;
        }
        CHECK(na != entt::null && nb != entt::null && nf != entt::null);
        CHECK(reg.get<Transform>(na).position.x == 10.0f);
        CHECK(reg.get<Transform>(nb).parent == na);
        CHECK(reg.get<Transform>(na).parent == nf);
    }

    std::puts("section 3b: Transform の汎用編集コマンドは禁止（生の parent を履歴へ流さない）");
    {
        // ComponentEditTraits.h が UndoComponentTraits<Transform> の Capture を delete している（作ろうとするとコンパイルエラー）
        static_assert(![]<typename T>(T*) { return requires(const Transform& t) { UndoComponentTraits<T>::Capture(t); }; }(static_cast<Transform*>(nullptr)));
        // Transform の親の付け替えは TransformCommand（guid で持つ）。Stop で id がずれても Undo / Redo が正しい親へ戻る
        Scene scene;
        auto& reg = scene.GetRegistry();
        UndoSystem undo;
        const entt::entity p = AddPlain(scene, "P", 1.0f);
        const entt::entity ch = AddPlain(scene, "Ch", 2.0f);
        undo.PushCommand(std::make_unique<SpawnEntityCommand>(&scene, "", p));
        undo.PushCommand(std::make_unique<SpawnEntityCommand>(&scene, "", ch));
        const uint64_t ps = undo.PushSeq(), hs = undo.LastHumanEditSeq();
        {
            const Transform before = reg.get<Transform>(ch);
            reg.get<Transform>(ch).parent = p;
            undo.PushCommand(std::make_unique<TransformCommand>(&reg, ch, before, reg.get<Transform>(ch)));
        }
        // 親付けを積んだ状態から Play 相当（ここでは積んだ分を残す = Play の前の操作）
        (void)ps; (void)hs;
        const uint64_t ps2 = undo.PushSeq(), hs2 = undo.LastHumanEditSeq();
        const std::string snap = SceneSerializer::SaveToString(scene, "", true);
        StopWithShiftedIds(scene, snap);
        undo.TruncateTo(ps2, hs2);
        undo.Undo();   // 親付けを戻す
        entt::entity nch = entt::null;
        for (auto [e, n] : reg.view<NameTag>().each()) if (n.name == "Ch") nch = e;
        CHECK(nch != entt::null && reg.get<Transform>(nch).parent == entt::null);
        undo.Redo();
        entt::entity np = entt::null;
        for (auto [e, n] : reg.view<NameTag>().each()) if (n.name == "P") np = e;
        for (auto [e, n] : reg.view<NameTag>().each()) if (n.name == "Ch") nch = e;
        CHECK(np != entt::null && reg.get<Transform>(nch).parent == np);
    }

    std::puts("section 4: GuidIndex rebuild with 10000 entities");
    {
        entt::registry reg;
        std::mt19937_64 rng(1234);
        for (int i = 0; i < 10000; ++i)
        {
            const entt::entity e = reg.create();
            reg.emplace<EntityGuid>(e, EntityGuid{ rng() | 1ull });
        }
        double best = 1e9;
        for (int k = 0; k < 7; ++k)
        {
            const auto t0 = std::chrono::steady_clock::now();
            GuidIndex::Rebuild(reg);
            const auto t1 = std::chrono::steady_clock::now();
            best = std::min(best, std::chrono::duration<double, std::milli>(t1 - t0).count());
        }
        std::printf("GuidIndex::Rebuild(10000) best = %.3f ms\n", best);
#if defined(__SANITIZE_ADDRESS__)
        CHECK(best <= 100.0);   // ASan は数倍遅い。時間の受け入れは通常の Release で見る
#elif defined(NDEBUG)
        CHECK(best <= 2.0);
#else
        CHECK(best <= 20.0);   // Debug は最適化が無いので緩める（受け入れは Release）
#endif
        CHECK(GuidIndex::Count(reg) == 10000);
    }

    std::puts("section 5: save point / transaction depth");
    {
        Scene scene;
        auto& reg = scene.GetRegistry();
        UndoSystem undo;
        const entt::entity e = AddPlain(scene, "Box", 1.0f);
        undo.PushCommand(std::make_unique<SpawnEntityCommand>(&scene, "", e));
        const std::string saved = SceneSerializer::SaveToString(scene, "", false);   // 保存
        const size_t savedDepth = undo.UndoDepth();

        // 編集（トランザクションで 3 つを 1 件に束ねる）
        undo.BeginTransaction("Move");
        for (int i = 0; i < 3; ++i)
        {
            const Transform tb = reg.get<Transform>(e);
            reg.get<Transform>(e).position.x += 1.0f;
            undo.PushCommand(std::make_unique<TransformCommand>(&reg, e, tb, reg.get<Transform>(e)));
        }
        CHECK(undo.UndoDepth() == savedDepth);   // 区間の間は積まれない
        undo.EndTransaction();
        CHECK(undo.UndoDepth() == savedDepth + 1);   // 1 件
        CHECK(SceneSerializer::SaveToString(scene, "", false) != saved);
        undo.Undo();
        CHECK(undo.UndoDepth() == savedDepth);
        CHECK(SceneSerializer::SaveToString(scene, "", false) == saved);   // 内容も guid も保存時と同じ（保存点が解ける）

        // 削除 → Undo でも、内容（guid を含む）が保存時と同じに戻る
        DeleteSubtree(scene, undo, { e });
        undo.Undo();
        CHECK(SceneSerializer::SaveToString(scene, "", false) == saved);
        CHECK(undo.UndoDepth() == savedDepth);
    }

    std::puts("section selection: Delete undo restores the selection (BUG-32)");
    {
        Scene scene;
        auto& reg = scene.GetRegistry();
        UndoSystem undo;
        FakeSelection sel;
        GetUndoSelectionBridge().Install(&FakeSelection::Capture, &FakeSelection::Restore, &sel);
        const entt::entity a = AddPlain(scene, "A");
        const entt::entity b = AddPlain(scene, "B");
        const entt::entity c = AddPlain(scene, "C");
        sel.list = { a, b, c };
        sel.primary = b;
        const uint64_t gb = GuidIndex::Ensure(reg, b);
        DeleteSubtree(scene, undo, { b });   // コマンド作成時に選択を控える
        sel.list.clear(); sel.primary = entt::null;   // 呼び出し側が選択を片付ける
        undo.Undo();
        const entt::entity b2 = GuidIndex::Find(reg, gb);
        CHECK(b2 != entt::null);
        CHECK(sel.primary == b2);                 // 主選択が戻る
        CHECK(sel.list.size() == 3);              // 3 つとも
        CHECK(sel.list.back() == b2);             // 主選択は最後（AddToSelection と同じ並び）
        // 解決できない guid は捨てる: 選択に入っていた C を消してから Redo → Undo
        undo.Redo();
        DeleteSubtree(scene, undo, { c });
        undo.Undo();   // c の削除を戻す
        undo.Undo();   // b の Redo 分を戻す
        CHECK(sel.primary != entt::null);
        GetUndoSelectionBridge().Uninstall(&sel);
    }

    std::puts("section random: 1000 random undo/redo steps");
    {
        Scene scene;
        auto& reg = scene.GetRegistry();
        UndoSystem undo;
        std::mt19937 rng(20260127);
        int counter = 0;
        for (int step = 0; step < 1000; ++step)
        {
            const unsigned op = rng() % 6;
            std::vector<entt::entity> alive;
            for (auto [e, n] : reg.view<NameTag>().each()) { (void)n; alive.push_back(e); }
            if (op == 0 || alive.empty())
            {
                const entt::entity e = AddPlain(scene, ("E" + std::to_string(counter++)).c_str(), static_cast<float>(counter));
                undo.PushCommand(std::make_unique<SpawnEntityCommand>(&scene, "", e));
            }
            else if (op == 1)
            {
                const entt::entity e = alive[rng() % alive.size()];
                const Transform tb = reg.get<Transform>(e);
                reg.get<Transform>(e).position.x += 1.0f;
                undo.PushCommand(std::make_unique<TransformCommand>(&reg, e, tb, reg.get<Transform>(e)));
            }
            else if (op == 2)
            {
                const entt::entity e = alive[rng() % alive.size()];
                DeleteSubtree(scene, undo, { e });
            }
            else if (op == 3 && undo.CanUndo()) undo.Undo();
            else if (op == 4 && undo.CanRedo()) undo.Redo();
            else if (op == 5 && alive.size() >= 2)
            {
                const entt::entity c = alive[rng() % alive.size()], p = alive[rng() % alive.size()];
                if (c != p && reg.get<Transform>(p).parent != c)
                {
                    const Transform tb = reg.get<Transform>(c);
                    reg.get<Transform>(c).parent = p;
                    undo.PushCommand(std::make_unique<TransformCommand>(&reg, c, tb, reg.get<Transform>(c)));
                }
            }
            // 親の参照が常に生きている（解放済みの参照が 0）
            for (auto [e, t] : reg.view<Transform>().each())
                if (t.parent != entt::null && !reg.valid(t.parent)) { CHECK(false); break; }
        }
        // 履歴の上限（100）を超えた古い作成は戻せないので、全部は消えない。全部戻した後も全部やり直した後も参照が壊れていないこと。
        auto danglingFree = [&]() {
            for (auto [e, t] : reg.view<Transform>().each())
                if (t.parent != entt::null && !reg.valid(t.parent)) return false;
            return true;
        };
        while (undo.CanUndo()) undo.Undo();
        CHECK(danglingFree());
        while (undo.CanRedo()) undo.Redo();
        CHECK(danglingFree());
    }

    // 性能（PP §3.4）: Push（MakeRef が guid を確定する）/ Undo / Redo の 1 回の時間。MCP の書き込みは Push 1 回が増分なので、
    // Push の p50 がそのまま「MCP の書き込みの p50 の増加」の上限になる（< 3ms）。値は標準出力へ出す（A/B の記録用）。
    std::puts("section perf: push / undo / redo latency");
    {
        Scene scene;
        auto& reg = scene.GetRegistry();
        UndoSystem undo;
        std::vector<entt::entity> es;
        for (int i = 0; i < 2000; ++i) es.push_back(AddPlain(scene, "P", static_cast<float>(i)));
        GuidIndex::Rebuild(reg);
        using Clock = std::chrono::steady_clock;
        auto us = [](Clock::time_point a, Clock::time_point b) { return std::chrono::duration<double, std::micro>(b - a).count(); };
        auto p50 = [](std::vector<double>& v) { std::sort(v.begin(), v.end()); return v[v.size() / 2]; };
        std::vector<double> push, undoT, redoT;
        for (int i = 0; i < 200; ++i)
        {
            const entt::entity e = es[static_cast<size_t>(i) * 7 % es.size()];
            const Transform tb = reg.get<Transform>(e);
            reg.get<Transform>(e).position.y += 1.0f;
            // コマンドの作成（コンストラクタの MakeRef が guid を確定する。最初の 1 回は EntityGuid の emplace も含む）から積むまでを測る
            const auto t0 = Clock::now();
            undo.PushCommand(std::make_unique<TransformCommand>(&reg, e, tb, reg.get<Transform>(e)));
            push.push_back(us(t0, Clock::now()));
        }
        for (int i = 0; i < 100; ++i)
        {
            const auto t0 = Clock::now();
            undo.Undo();
            undoT.push_back(us(t0, Clock::now()));
        }
        for (int i = 0; i < 100; ++i)
        {
            const auto t0 = Clock::now();
            undo.Redo();
            redoT.push_back(us(t0, Clock::now()));
        }
        const double pp = p50(push), pu = p50(undoT), pr = p50(redoT);
        std::printf("  p50 push=%.1fus undo=%.1fus redo=%.1fus (2000 entities)\n", pp, pu, pr);
        CHECK(pp < 3000.0);   // MCP 書き込みの増分 < 3ms
        CHECK(pu < 3000.0 && pr < 3000.0);
    }

    // A/B（W2-A3）: 基準 = 生の entt id で Transform を戻すコマンド（overhaul/wave0 の TransformCommand 相当）と、
    // guid 参照の TransformCommand の Undo/Redo の p50 を同じ条件で比べる。加えて、消えたエンティティの参照
    // （索引に無い guid = 線形走査に落ちる最悪の経路）の 1 回の時間を 1 万体で測る。
    std::puts("section perf-ab: raw-id baseline vs guid, and miss path");
    {
        struct RawTransformCmd : IUndoCommand
        {
            entt::registry* r; entt::entity e; Transform before, after;
            RawTransformCmd(entt::registry* reg, entt::entity ent, const Transform& b, const Transform& a)
                : r(reg), e(ent), before(b), after(a) {}
            void Undo() override { if (r->valid(e)) r->get<Transform>(e) = before; }
            void Redo() override { if (r->valid(e)) r->get<Transform>(e) = after; }
            const char* GetName() const override { return "raw-transform"; }
        };
        using Clock = std::chrono::steady_clock;
        auto us = [](Clock::time_point a, Clock::time_point b) { return std::chrono::duration<double, std::micro>(b - a).count(); };
        auto p50 = [](std::vector<double>& v) { std::sort(v.begin(), v.end()); return v[v.size() / 2]; };
        Scene scene;
        auto& reg = scene.GetRegistry();
        std::vector<entt::entity> es;
        for (int i = 0; i < 10000; ++i) es.push_back(AddPlain(scene, "P", static_cast<float>(i)));
        GuidIndex::Rebuild(reg);
        auto run = [&](bool guid, std::vector<double>& undoT, std::vector<double>& redoT)
        {
            UndoSystem undo;
            for (int i = 0; i < 50; ++i)
            {
                const entt::entity e = es[static_cast<size_t>(i) * 13 % es.size()];
                const Transform tb = reg.get<Transform>(e);
                reg.get<Transform>(e).position.y += 1.0f;
                if (guid) undo.PushCommand(std::make_unique<TransformCommand>(&reg, e, tb, reg.get<Transform>(e)));
                else      undo.PushCommand(std::make_unique<RawTransformCmd>(&reg, e, tb, reg.get<Transform>(e)));
            }
            for (int i = 0; i < 50; ++i) { const auto t0 = Clock::now(); undo.Undo(); undoT.push_back(us(t0, Clock::now())); }
            for (int i = 0; i < 50; ++i) { const auto t0 = Clock::now(); undo.Redo(); redoT.push_back(us(t0, Clock::now())); }
        };
        std::vector<double> ru, rr, gu, gr;
        run(false, ru, rr);
        run(true, gu, gr);
        std::printf("  raw  p50 undo=%.2fus redo=%.2fus\n  guid p50 undo=%.2fus redo=%.2fus (10000 entities)\n",
                    p50(ru), p50(rr), p50(gu), p50(gr));
        CHECK(p50(gu) < p50(ru) + 50.0 && p50(gr) < p50(rr) + 50.0);   // 退行なし: 差は 50us 未満

        // 消えたエンティティの guid（索引に無い）を引く: 線形走査 1 回
        for (entt::entity e : es) GuidIndex::Ensure(reg, e);   // 保存済みのシーンと同じく全員が guid を持つ（走査の対象を 1 万体にする）
        std::vector<u64> gone;
        for (int i = 0; i < 20; ++i)
        {
            const entt::entity e = es[static_cast<size_t>(i) * 31 % es.size()];
            gone.push_back(GuidIndex::Ensure(reg, e));
            reg.destroy(e);
        }
        std::vector<double> miss;
        for (u64 g : gone) { const auto t0 = Clock::now(); (void)GuidIndex::Find(reg, g); miss.push_back(us(t0, Clock::now())); }
        std::printf("  miss (deleted guid) p50=%.1fus (10000 entities)\n", p50(miss));
        CHECK(p50(miss) < 3000.0);
    }

    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
