// Play 中の変更を残す（E1）の単体テスト。GPU 不要。
//   (1) 純ロジック（偽の IWorld）: 記録 → Collect → FillBefore → Apply → Undo / Redo、消えたエンティティ、Pin、設定の読み書き
//   (2) 実体: UndoSystem の観測口 + 実レジストリ（Transform / PointLight / MeshRenderer / LuaScript）で
//       Play 中の人の編集だけが記録され、Lua が動かした値は入らず、残すと 1 回の Undo で全部戻る
#include "ecs/MetaFields.h"
#include "ecs/components/ComponentCommon.h"
#include "ecs/components/EntityGuid.h"
#include "ecs/components/Lights.h"
#include "ecs/components/LuaScript.h"
#include "ecs/components/MeshRenderer.h"
#include "ecs/components/NameTag.h"
#include "ecs/components/RigidBody.h"
#include "ecs/components/Transform.h"
#include "editor/PlayKeepCore.h"
#include "editor/PlayKeepWorld.h"
#include "editor/UndoCore.h"
#include "editor/UndoSystem.h"
#include "editor/undo/ComponentEditTraits.h"
#include "editor/undo/GuidIndex.h"
#include "editor/undo/ScriptPropertyUndo.h"

#include <cstdio>
#include <map>
#include <memory>
#include <string>

using namespace dx12e;
using namespace dx12e::playkeep;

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

// 偽の世界: (guid, comp, field) → 値
struct FakeWorld final : IWorld
{
    std::map<uint64_t, std::string> names;
    std::map<std::string, json> values;   // "guid/comp/field"
    static std::string K(uint64_t g, const std::string& c, const std::string& f) { return std::to_string(g) + "/" + c + "/" + f; }
    void Set(uint64_t g, const std::string& c, const std::string& f, json v) { values[K(g, c, f)] = std::move(v); }
    bool EntityExists(uint64_t g) override { return names.count(g) != 0; }
    std::string EntityName(uint64_t g) override { return names[g]; }
    bool HasComp(uint64_t g, const std::string& c) override
    {
        const std::string p = std::to_string(g) + "/" + c + "/";
        for (auto& kv : values) if (kv.first.rfind(p, 0) == 0) return true;
        return false;
    }
    std::vector<std::string> Fields(uint64_t g, const std::string& c) override
    {
        std::vector<std::string> out;
        const std::string p = std::to_string(g) + "/" + c + "/";
        for (auto& kv : values) if (kv.first.rfind(p, 0) == 0) out.push_back(kv.first.substr(p.size()));
        return out;
    }
    bool Read(uint64_t g, const std::string& c, const std::string& f, json& out) override
    {
        auto it = values.find(K(g, c, f));
        if (it == values.end()) return false;
        out = it->second;
        return true;
    }
    bool Write(uint64_t g, const std::string& c, const std::string& f, const json& v) override
    {
        auto it = values.find(K(g, c, f));
        if (it == values.end()) return false;
        it->second = v;
        return true;
    }
};

void TestPolicy()
{
    CHECK(PolicyFromInt(0) == Policy::Ask);
    CHECK(PolicyFromInt(1) == Policy::Keep);
    CHECK(PolicyFromInt(2) == Policy::Discard);
    CHECK(PolicyFromInt(99) == Policy::Ask);
    Policy p = Policy::Ask;
    CHECK(ParsePolicy("keep", p) && p == Policy::Keep);
    CHECK(!ParsePolicy("zzz", p));
    CHECK(std::string(PolicyKey(Policy::Discard)) == "discard");
}

void TestRecorder()
{
    Recorder r;
    r.NoteEdit(1, "PointLight", "intensity", 1.0, 2.0);
    r.NoteEdit(1, "PointLight", "intensity", 2.0, 5.0);   // 再編集: before は最初のまま
    CHECK(r.Size() == 1);
    CHECK(r.Entries()[0].before == json(1.0) && r.Entries()[0].after == json(5.0));
    r.Pin(1, "PointLight", "intensity");
    CHECK(r.Size() == 1 && r.IsPinned(1, "PointLight", "intensity"));
    r.Pin(2, "Transform");
    CHECK(r.Size() == 2 && r.IsPinned(2, "Transform"));
}

void TestFlow()
{
    // 編集シーン（Play 前）
    FakeWorld edit;
    edit.names[1] = "Lamp"; edit.names[2] = "Door";
    edit.Set(1, "PointLight", "intensity", 1.0);
    edit.Set(1, "PointLight", "range", 10.0);
    edit.Set(2, "Transform", "position", json::array({ 0, 0, 0 }));
    // Play 中の世界（人が lamp.intensity を 5 に。door は Lua が動かした = 記録なし）
    FakeWorld live = edit;
    live.Set(1, "PointLight", "intensity", 5.0);
    live.Set(2, "Transform", "position", json::array({ 9, 0, 0 }));

    Recorder rec;
    rec.NoteEdit(1, "PointLight", "intensity", 1.0, 5.0);
    auto cands = Collect(rec, live);
    CHECK(cands.size() == 1 && cands[0].after == json(5.0) && cands[0].entity == "Lamp");
    FillBefore(cands, edit);
    CHECK(cands.size() == 1 && cands[0].before == json(1.0) && cands[0].Applicable());

    auto applied = Apply(cands, edit);
    CHECK(applied.size() == 1);
    json v; edit.Read(1, "PointLight", "intensity", v);
    CHECK(v == json(5.0));
    Undo(applied, edit);
    edit.Read(1, "PointLight", "intensity", v);
    CHECK(v == json(1.0));
    Redo(applied, edit);
    edit.Read(1, "PointLight", "intensity", v);
    CHECK(v == json(5.0));
    // Lua が動かした door は記録していないので残らない
    edit.Read(2, "Transform", "position", v);
    CHECK(v == json::array({ 0, 0, 0 }));
}

void TestVanishedAndPin()
{
    FakeWorld edit, live;
    edit.names[1] = "A"; edit.Set(1, "PointLight", "intensity", 1.0);
    live = edit;
    live.names[7] = "Spawned"; live.Set(7, "PointLight", "intensity", 3.0);   // Play 中に作られた
    live.names.erase(1);                                                      // Play 中に消えた
    Recorder rec;
    rec.NoteEdit(1, "PointLight", "intensity", 1.0, 2.0);
    rec.NoteEdit(7, "PointLight", "intensity", 1.0, 3.0);
    auto cands = Collect(rec, live);
    CHECK(cands.size() == 2);
    CHECK(!cands[0].Applicable() && cands[0].skip.find("消え") != std::string::npos);
    FillBefore(cands, edit);
    bool sawSpawned = false;
    for (auto& c : cands) if (c.guid == 7) { sawSpawned = true; CHECK(!c.Applicable()); }
    CHECK(sawSpawned);
    CHECK(Apply(cands, edit).empty());

    // 部品ごと Pin: 全項目が候補になり、変わった項目だけ残る
    FakeWorld e2; e2.names[3] = "B"; e2.Set(3, "PointLight", "intensity", 1.0); e2.Set(3, "PointLight", "range", 10.0);
    FakeWorld l2 = e2; l2.Set(3, "PointLight", "range", 20.0);
    Recorder r2; r2.Pin(3, "PointLight");
    auto c2 = Collect(r2, l2);
    CHECK(c2.size() == 2);
    FillBefore(c2, e2);
    CHECK(c2.size() == 1 && c2[0].field == "range" && c2[0].pinned && !c2[0].human);
}

// ---- 実体 ----
u64 AddEntity(entt::registry& reg, const char* name)
{
    const entt::entity e = reg.create();
    reg.emplace<NameTag>(e, NameTag{ name });
    reg.emplace<Transform>(e);
    return GuidIndex::Ensure(reg, e);
}

void TestRealRegistry()
{
    entt::registry reg;
    const u64 g = AddEntity(reg, "Lamp");
    const entt::entity e = GuidIndex::Find(reg, g);
    reg.emplace<PointLight>(e);
    reg.emplace<MeshRenderer>(e);

    // meta の読み書き
    json v;
    CHECK(metafield::Read(reg, e, "PointLight", "intensity", v) && v == json(1.0));
    CHECK(metafield::Write(reg, e, "PointLight", "intensity", 4.0));
    CHECK(reg.get<PointLight>(e).intensity == 4.0f);
    CHECK(metafield::Write(reg, e, "Transform", "position", json::array({ 1.0, 2.0, 3.0 })));
    CHECK(reg.get<Transform>(e).position.y == 2.0f);
    CHECK(metafield::Write(reg, e, "MeshRenderer", "roughness", 0.25));
    CHECK(reg.get<MeshRenderer>(e).overrideRoughness == 0.25f);
    CHECK(!metafield::Write(reg, e, "PointLight", "nope", 1.0));
    CHECK(std::string(metafield::NameOf<PointLight>()) == "PointLight");
    reg.get<PointLight>(e).intensity = 1.0f;
    reg.get<Transform>(e).position = { 0, 0, 0 };

    // 観測口 + 人の編集
    UndoSystem undo;
    Recorder rec;
    undo.SetPushObserver([](void* c, IUndoCommand& cmd) { ObserveCommand(cmd, *static_cast<Recorder*>(c)); }, &rec);
    {
        EditOriginScope human(EditOrigin::Human);
        PointLight a = reg.get<PointLight>(e), b = a; b.intensity = 7.0f;
        undo.PushCommand(std::make_unique<ComponentEditCommand<PointLight>>(&reg, e, a, b, "PointLight"));
        reg.get<PointLight>(e) = b;
    }
    {
        EditOriginScope mcp(EditOrigin::Mcp);   // AI の編集は拾わない
        PointLight a = reg.get<PointLight>(e), b = a; b.range = 99.0f;
        undo.PushCommand(std::make_unique<ComponentEditCommand<PointLight>>(&reg, e, a, b, "PointLight"));
    }
    CHECK(rec.Size() == 1);
    CHECK(rec.Entries()[0].key.field == "intensity" && rec.Entries()[0].after == json(7.0));

    // Stop → 復元（値を元に戻す）→ 候補
    RegistryWorld live(reg);
    auto cands = Collect(rec, live);
    CHECK(cands.size() == 1 && cands[0].after == json(7.0));
    reg.get<PointLight>(e).intensity = 1.0f;   // 復元
    FillBefore(cands, live);
    CHECK(cands.size() == 1 && cands[0].before == json(1.0));
    const size_t undoBefore = undo.UndoDepth();
    CHECK(ApplyAndPush(reg, cands, &undo) == 1);
    CHECK(undo.UndoDepth() == undoBefore + 1);   // 1 回の Undo
    CHECK(reg.get<PointLight>(e).intensity == 7.0f);
    undo.Undo();
    CHECK(reg.get<PointLight>(e).intensity == 1.0f);
    undo.Redo();
    CHECK(reg.get<PointLight>(e).intensity == 7.0f);
    undo.SetPushObserver(nullptr, nullptr);
}
} // namespace

int main()
{
    TestPolicy();
    TestRecorder();
    TestFlow();
    TestVanishedAndPin();
    TestRealRegistry();
    std::printf("PlayKeepTests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
