// SceneDiff（シーンの意味の差分）の単体テスト。外部フレームワーク不要（終了コードで合否）。

#include "project/SceneDiff.h"

#include <cstdio>
#include <string>

using namespace dx12e::scenediff;

namespace
{
int g_failures = 0;
int g_checks   = 0;
}

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        ++g_checks;                                                                      \
        if (!(cond)) {                                                                   \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                  \
            ++g_failures;                                                                \
        }                                                                                \
    } while (0)

static json Scene(json entities, int version = 2)
{
    json s = json::object();
    s["version"] = version;
    s["entities"] = std::move(entities);
    return s;
}

static json Ent(const std::string& guid, const std::string& name, json extra = json::object())
{
    json e = extra;
    e["guid"] = guid;
    e["name"] = name;
    return e;
}

static const EntityChange* Find(const DiffResult& r, const std::string& name)
{
    for (const auto& e : r.entities) if (e.name == name) return &e;
    return nullptr;
}

static void Test_Identical()
{
    const json s = Scene(json::array({Ent("a1", "A", {{"transform", {{"position", {1, 2, 3}}}}}), Ent("b2", "B")}));
    const DiffResult r = Diff(s, s);
    CHECK(r.Empty());
    CHECK(r.added == 0 && r.removed == 0 && r.modified == 0);
}

static void Test_AddRemove()
{
    const json before = Scene(json::array({Ent("a1", "A"), Ent("b2", "B")}));
    const json after = Scene(json::array({Ent("a1", "A"), Ent("c3", "C", {{"meshRenderer", {{"modelPath", "m.glb"}}}})}));
    const DiffResult r = Diff(before, after);
    CHECK(r.added == 1 && r.removed == 1 && r.modified == 0);
    const EntityChange* c = Find(r, "C");
    CHECK(c && c->kind == EntityChangeKind::Added && c->guid == "c3" && c->newIndex == 1);
    CHECK(c && c->addedComponents.size() == 1 && c->addedComponents[0] == "meshRenderer");
    const EntityChange* b = Find(r, "B");
    CHECK(b && b->kind == EntityChangeKind::Removed && b->oldIndex == 1 && b->newIndex == -1);
    CHECK(!r.legacyMatching);
}

static void Test_RenameAndParent()
{
    const json before = Scene(json::array({Ent("a1", "A"), Ent("b2", "B"), Ent("c3", "C", {{"parentGuid", "a1"}})}));
    const json after = Scene(json::array({Ent("a1", "A2"), Ent("b2", "B"), Ent("c3", "C", {{"parentGuid", "b2"}})}));
    const DiffResult r = Diff(before, after);
    CHECK(r.modified == 2 && r.added == 0 && r.removed == 0);
    const EntityChange* a = Find(r, "A2");
    CHECK(a && a->renamed && a->oldName == "A" && !a->parentChanged);
    const EntityChange* c = Find(r, "C");
    CHECK(c && !c->renamed && c->parentChanged && c->oldParent == "a1" && c->newParent == "b2");
}

static void Test_Components()
{
    const json before = Scene(json::array({Ent("a1", "A", {{"light", {{"intensity", 1.0}}}, {"transform", {{"position", {0, 0, 0}}}}})}));
    const json after = Scene(json::array({Ent("a1", "A", {{"rigidBody", json::object()}, {"transform", {{"position", {0, 5, 0}}}}})}));
    const DiffResult r = Diff(before, after);
    CHECK(r.modified == 1);
    const EntityChange* e = Find(r, "A");
    CHECK(e != nullptr);
    if (!e) return;
    CHECK(e->addedComponents == std::vector<std::string>{"rigidBody"});
    CHECK(e->removedComponents == std::vector<std::string>{"light"});
    CHECK(e->fields.size() == 1);
    if (e->fields.size() == 1)
    {
        const FieldChange& f = e->fields[0];
        CHECK(f.component == "transform" && f.field == "position" && f.hasBefore && f.hasAfter);
        CHECK(f.before == json::array({0, 0, 0}) && f.after == json::array({0, 5, 0}));
    }
    CHECK(r.fieldChanges == 1);
}

// v2 の省略値: 既定値を明示的に書いても差分にならない。省略 → 既定外の値は「旧値 = 既定値」で出る
static void Test_V2Defaults()
{
    const json omitted = Scene(json::array({Ent("a1", "A", {{"transform", {{"position", {1, 0, 0}}}}})}));
    const json explicitDefault = Scene(json::array({Ent("a1", "A", {{"transform", {{"position", {1, 0, 0}}, {"scale", {1, 1, 1}}, {"rotation", {0, 0, 0}}}}})}));
    CHECK(Diff(omitted, explicitDefault).Empty());

    const json scaled = Scene(json::array({Ent("a1", "A", {{"transform", {{"position", {1, 0, 0}}, {"scale", {2, 2, 2}}}}})}));
    const DiffResult r = Diff(omitted, scaled);
    CHECK(r.modified == 1);
    const EntityChange* e = Find(r, "A");
    CHECK(e && e->fields.size() == 1 && e->fields[0].field == "scale");
    if (e && e->fields.size() == 1)
    {
        CHECK(e->fields[0].before == json::array({1.0, 1.0, 1.0}));
        CHECK(e->fields[0].after == json::array({2, 2, 2}));
    }

    // float のノイズ桁（float32 で等しい）は差分にならない
    const json noisy = Scene(json::array({Ent("a1", "A", {{"transform", {{"position", {0.019999999552965164, 0, 0}}}}})}));
    const json clean = Scene(json::array({Ent("a1", "A", {{"transform", {{"position", {0.02, 0, 0}}}}})}));
    CHECK(Diff(noisy, clean).Empty());
}

static void Test_Settings()
{
    json before = Scene(json::array());
    json after = Scene(json::array());
    before["postProcess"] = {{"bloom", 0.5}, {"exposure", 1.0}};
    after["postProcess"] = {{"bloom", 0.8}, {"exposure", 1.0}};
    after["skybox"] = {{"path", "sky.hdr"}};
    after["parts"] = json::array();   // 保存形式の都合のキーは差分にしない
    const DiffResult r = Diff(before, after);
    CHECK(r.settings.size() == 2);
    bool bloom = false, sky = false;
    for (const auto& s : r.settings)
    {
        if (s.key == "postProcess" && s.field == "bloom" && s.before == 0.5 && s.after == 0.8) bloom = true;
        if (s.key == "skybox" && s.field.empty() && !s.hasBefore && s.hasAfter) sky = true;
    }
    CHECK(bloom && sky);
    CHECK(r.entities.empty());
}

static void Test_LegacyMatching()
{
    // guid の無い旧形式: 名前 + 出現順で突き合わせる
    json before = Scene(json::array({json{{"name", "Wall"}}, json{{"name", "Wall"}, {"transform", {{"position", {1, 0, 0}}}}}, json{{"name", "Door"}}}), 1);
    json after = Scene(json::array({json{{"name", "Wall"}}, json{{"name", "Wall"}, {"transform", {{"position", {9, 0, 0}}}}}, json{{"name", "Door2"}}}), 1);
    const DiffResult r = Diff(before, after);
    CHECK(r.legacyMatching);
    // 2 つ目の Wall は位置が変わった。Door は Door2 に変わった = 削除 + 追加
    CHECK(r.modified == 1 && r.added == 1 && r.removed == 1);
    const EntityChange* w = nullptr;
    for (const auto& e : r.entities) if (e.kind == EntityChangeKind::Modified) w = &e;
    CHECK(w && w->name == "Wall" && w->oldIndex == 1 && w->fields.size() == 1);
    // 旧形式の親（配列番号）
    json b2 = Scene(json::array({json{{"name", "P"}}, json{{"name", "C"}, {"parent", 0}}}), 1);
    json a2 = Scene(json::array({json{{"name", "P"}}, json{{"name", "C"}, {"parent", -1}}}), 1);
    const DiffResult r2 = Diff(b2, a2);
    const EntityChange* c = Find(r2, "C");
    CHECK(c && c->parentChanged && c->oldParent == "~P#0" && c->newParent.empty());
}

static void Test_OrderOnly()
{
    const json before = Scene(json::array({Ent("a1", "A"), Ent("b2", "B"), Ent("c3", "C")}));
    const json after = Scene(json::array({Ent("b2", "B"), Ent("a1", "A"), Ent("c3", "C")}));
    const DiffResult r = Diff(before, after);
    CHECK(r.orderChanged);
    CHECK(r.entities.empty());
    CHECK(!r.Empty());
    // 追加だけでは orderChanged にならない
    const json added = Scene(json::array({Ent("a1", "A"), Ent("n9", "N"), Ent("b2", "B"), Ent("c3", "C")}));
    CHECK(!Diff(before, added).orderChanged);
}

static void Test_Json()
{
    const json before = Scene(json::array({Ent("a1", "A", {{"transform", {{"position", {0, 0, 0}}}}})}));
    const json after = Scene(json::array({Ent("a1", "A", {{"transform", {{"position", {1, 0, 0}}}}}), Ent("b2", "B")}));
    const json j = ToJson(Diff(before, after));
    CHECK(j["summary"]["added"] == 1 && j["summary"]["modified"] == 1);
    CHECK(j["entities"].size() == 2);
    CHECK(j["entities"][0]["kind"] == "modified");
    CHECK(j["entities"][0]["fields"][0]["field"] == "position");
    CHECK(DescribeValue(json("あいうえおかきくけこ"), 7).size() <= 7 + 3);
}

int main()
{
    Test_Identical();
    Test_AddRemove();
    Test_RenameAndParent();
    Test_Components();
    Test_V2Defaults();
    Test_Settings();
    Test_LegacyMatching();
    Test_OrderOnly();
    Test_Json();

    std::printf("SceneDiff: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
