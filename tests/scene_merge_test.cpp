// SceneMerge（シーンの 3-way マージ）の単体テスト。外部フレームワーク不要（終了コードで合否）。
// 設計書 2-H の必須項目: 片側だけの変更 / 両側の別フィールド / 同じフィールドの競合 / 削除と変更 /
// 追加の並び順 / ルート設定 / v2 の省略値（片側だけ既定値に戻した）。

#include "project/SceneMerge.h"

#include "scene/SceneFormatV2.h"

#include <cstdio>
#include <string>
#include <vector>

using namespace dx12e::scenemerge;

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

static json Pos(double x, double y, double z)
{
    return json{{"transform", {{"position", json::array({x, y, z})}}}};
}

static const json* Get(const MergeResult& r, const std::string& guid)
{
    for (const auto& e : r.merged["entities"])
        if (e.is_object() && e.value("guid", "") == guid) return &e;
    return nullptr;
}

static std::string Order(const MergeResult& r)
{
    std::string s;
    for (const auto& e : r.merged["entities"]) s += e.value("guid", "?") + " ";
    if (!s.empty()) s.pop_back();
    return s;
}

static void Test_OneSideOnly()
{
    const json base = Scene(json::array({Ent("a", "A", Pos(0, 0, 0)), Ent("b", "B", Pos(0, 0, 0))}));
    const json ours = Scene(json::array({Ent("a", "A", Pos(1, 0, 0)), Ent("b", "B", Pos(0, 0, 0))}));
    const json theirs = Scene(json::array({Ent("a", "A", Pos(0, 0, 0)), Ent("b", "B", Pos(0, 2, 0))}));
    const MergeResult r = Merge(base, ours, theirs);
    CHECK(r.Clean());
    const json* a = Get(r, "a");
    const json* b = Get(r, "b");
    CHECK(a && (*a)["transform"]["position"] == json::array({1, 0, 0}));
    CHECK(b && (*b)["transform"]["position"] == json::array({0, 2, 0}));
    CHECK(r.merged["entities"].size() == 2);
    CHECK(r.takenFromOurs == 1 && r.takenFromTheirs == 1);
}

static void Test_DifferentFieldsSameEntity()
{
    const json base = Scene(json::array({Ent("a", "A", json{{"transform", {{"position", {0, 0, 0}}}}, {"material", {{"metallic", 0.0}, {"roughness", 0.5}}}})}));
    json oursE = base["entities"][0];
    oursE["transform"]["position"] = json::array({5, 0, 0});
    oursE["material"]["metallic"] = 1.0;
    json theirsE = base["entities"][0];
    theirsE["material"]["roughness"] = 0.1;
    theirsE["meshRenderer"] = {{"modelPath", "m.glb"}};
    theirsE["name"] = "A2";
    const MergeResult r = Merge(base, Scene(json::array({oursE})), Scene(json::array({theirsE})));
    CHECK(r.Clean());
    const json* a = Get(r, "a");
    CHECK(a != nullptr);
    if (!a) return;
    CHECK((*a)["transform"]["position"] == json::array({5, 0, 0}));
    CHECK((*a)["material"]["metallic"] == 1.0);
    CHECK((*a)["material"]["roughness"] == 0.1);
    CHECK((*a)["meshRenderer"]["modelPath"] == "m.glb");
    CHECK((*a)["name"] == "A2");
    CHECK(r.mergedBothSides == 1);
}

static void Test_SameFieldConflict()
{
    const json base = Scene(json::array({Ent("a", "A", Pos(0, 0, 0))}));
    const json ours = Scene(json::array({Ent("a", "A", Pos(1, 0, 0))}));
    const json theirs = Scene(json::array({Ent("a", "A", Pos(0, 0, 2))}));
    const MergeResult r = Merge(base, ours, theirs);
    CHECK(r.conflicts.size() == 1);
    if (r.conflicts.size() != 1) return;
    const SceneConflict& c = r.conflicts[0];
    CHECK(c.type == "field" && c.guid == "a" && c.key == "a" && c.entityName == "A");
    CHECK(c.component == "transform" && c.field == "position");
    CHECK(c.hasBase && c.hasOurs && c.hasTheirs);
    CHECK(c.base == json::array({0, 0, 0}) && c.ours == json::array({1, 0, 0}) && c.theirs == json::array({0, 0, 2}));
    // 結果は ours の値
    CHECK((*Get(r, "a"))["transform"]["position"] == json::array({1, 0, 0}));

    // 両側で同じ値にしたなら競合ではない
    const MergeResult same = Merge(base, ours, ours);
    CHECK(same.Clean());

    // エンティティ直下の値（名前）の競合
    json o2 = base, t2 = base;
    o2["entities"][0]["name"] = "X";
    t2["entities"][0]["name"] = "Y";
    const MergeResult nr = Merge(base, o2, t2);
    CHECK(nr.conflicts.size() == 1 && nr.conflicts[0].component.empty() && nr.conflicts[0].field == "name");
    CHECK((*Get(nr, "a"))["name"] == "X");
}

static void Test_DeleteVsModify()
{
    const json base = Scene(json::array({Ent("a", "A", Pos(0, 0, 0)), Ent("b", "B", Pos(0, 0, 0)), Ent("c", "C", Pos(0, 0, 0))}));

    // theirs が a を削除・ours が a を変更 → 競合。結果は ours（残る）
    {
        const json ours = Scene(json::array({Ent("a", "A", Pos(1, 0, 0)), Ent("b", "B", Pos(0, 0, 0)), Ent("c", "C", Pos(0, 0, 0))}));
        const json theirs = Scene(json::array({Ent("b", "B", Pos(0, 0, 0)), Ent("c", "C", Pos(0, 0, 0))}));
        const MergeResult r = Merge(base, ours, theirs);
        CHECK(r.conflicts.size() == 1 && r.conflicts[0].type == "entity");
        CHECK(r.conflicts[0].hasOurs && !r.conflicts[0].hasTheirs && r.conflicts[0].hasBase);
        CHECK(Get(r, "a") && (*Get(r, "a"))["transform"]["position"] == json::array({1, 0, 0}));
        CHECK(Order(r) == "a b c");
    }
    // ours が b を削除・theirs が b を変更 → 競合。結果は ours（消えたまま）
    {
        const json ours = Scene(json::array({Ent("a", "A", Pos(0, 0, 0)), Ent("c", "C", Pos(0, 0, 0))}));
        const json theirs = Scene(json::array({Ent("a", "A", Pos(0, 0, 0)), Ent("b", "B", Pos(0, 3, 0)), Ent("c", "C", Pos(0, 0, 0))}));
        const MergeResult r = Merge(base, ours, theirs);
        CHECK(r.conflicts.size() == 1 && r.conflicts[0].type == "entity");
        CHECK(!r.conflicts[0].hasOurs && r.conflicts[0].hasTheirs);
        CHECK(Get(r, "b") == nullptr);
        CHECK(Order(r) == "a c");

        // 「相手の値」を選ぶとエンティティが戻る
        MergeResult copy = r;
        CHECK(ApplyConflictChoice(copy.merged, r.conflicts[0], true));
        CHECK(Get(copy, "b") && (*Get(copy, "b"))["transform"]["position"] == json::array({0, 3, 0}));
        // 「自分」はそのまま
        MergeResult keep = r;
        CHECK(ApplyConflictChoice(keep.merged, r.conflicts[0], false));
        CHECK(Get(keep, "b") == nullptr);
    }
    // 片側が削除・もう片側が無変更 → 競合なしで削除
    {
        const json ours = Scene(json::array({Ent("a", "A", Pos(0, 0, 0)), Ent("b", "B", Pos(0, 0, 0)), Ent("c", "C", Pos(0, 0, 0))}));
        const json theirs = Scene(json::array({Ent("a", "A", Pos(0, 0, 0)), Ent("c", "C", Pos(0, 0, 0))}));
        const MergeResult r = Merge(base, ours, theirs);
        CHECK(r.Clean() && Order(r) == "a c");
        const MergeResult r2 = Merge(base, theirs, ours);
        CHECK(r2.Clean() && Order(r2) == "a c");
    }
    // 両側で同じエンティティを削除
    {
        const json both = Scene(json::array({Ent("a", "A", Pos(0, 0, 0))}));
        const MergeResult r = Merge(base, both, both);
        CHECK(r.Clean() && Order(r) == "a");
    }
}

static void Test_ComponentDeleteVsModify()
{
    const json base = Scene(json::array({Ent("a", "A", json{{"light", {{"intensity", 1.0}}}})}));
    json ours = base, theirs = base;
    ours["entities"][0].erase("light");
    theirs["entities"][0]["light"]["intensity"] = 5.0;
    const MergeResult r = Merge(base, ours, theirs);
    CHECK(r.conflicts.size() == 1);
    if (r.conflicts.size() != 1) return;
    CHECK(r.conflicts[0].type == "component" && r.conflicts[0].component == "light");
    CHECK(!r.conflicts[0].hasOurs && r.conflicts[0].hasTheirs);
    CHECK(!(*Get(r, "a")).contains("light"));
    MergeResult t = r;
    CHECK(ApplyConflictChoice(t.merged, r.conflicts[0], true));
    CHECK((*Get(t, "a"))["light"]["intensity"] == 5.0);

    // 片側の削除・もう片側が無変更 → 競合なしで削除
    json theirsSame = base;
    const MergeResult r2 = Merge(base, ours, theirsSame);
    CHECK(r2.Clean() && !(*Get(r2, "a")).contains("light"));
}

static void Test_AddOrder()
{
    const json base = Scene(json::array({Ent("a", "A"), Ent("b", "B"), Ent("c", "C")}));
    // ours: A の後ろに X。theirs: B の後ろに Y
    {
        const json ours = Scene(json::array({Ent("a", "A"), Ent("x", "X"), Ent("b", "B"), Ent("c", "C")}));
        const json theirs = Scene(json::array({Ent("a", "A"), Ent("b", "B"), Ent("y", "Y"), Ent("c", "C")}));
        const MergeResult r = Merge(base, ours, theirs);
        CHECK(r.Clean());
        CHECK(Order(r) == "a x b y c");
    }
    // theirs が先頭へ追加 → 先頭
    {
        const json theirs = Scene(json::array({Ent("y", "Y"), Ent("a", "A"), Ent("b", "B"), Ent("c", "C")}));
        const MergeResult r = Merge(base, base, theirs);
        CHECK(Order(r) == "y a b c");
    }
    // theirs が連続して 2 つ追加（Y の後ろに Z）、ours も同じ場所へ X
    {
        const json ours = Scene(json::array({Ent("a", "A"), Ent("b", "B"), Ent("x", "X"), Ent("c", "C")}));
        const json theirs = Scene(json::array({Ent("a", "A"), Ent("b", "B"), Ent("y", "Y"), Ent("z", "Z"), Ent("c", "C")}));
        const MergeResult r = Merge(base, ours, theirs);
        CHECK(r.Clean());
        // ours を基準にするので、B の直後に theirs の Y Z が入り、X はその後ろ
        CHECK(Order(r) == "a b y z x c");
    }
    // 直前のエンティティが ours で削除済み → さらに前の生き残りの後ろ
    {
        const json ours = Scene(json::array({Ent("a", "A"), Ent("c", "C")}));
        const json theirs = Scene(json::array({Ent("a", "A"), Ent("b", "B"), Ent("y", "Y"), Ent("c", "C")}));
        const MergeResult r = Merge(base, ours, theirs);
        // b は ours が削除（theirs は無変更）なので消える。y の直前は b（消えた）→ a の後ろ
        CHECK(r.Clean());
        CHECK(Order(r) == "a y c");
    }
    // theirs の並べ替えは取り込まない（ours の並びを基準）
    {
        const json theirs = Scene(json::array({Ent("c", "C"), Ent("b", "B"), Ent("a", "A")}));
        const MergeResult r = Merge(base, base, theirs);
        CHECK(r.Clean() && Order(r) == "a b c");
    }
}

static void Test_RootSettings()
{
    json base = Scene(json::array());
    base["postProcess"] = {{"bloom", 0.5}, {"exposure", 1.0}};
    base["gravity"] = -9.8;
    json ours = base, theirs = base;
    ours["postProcess"]["bloom"] = 0.9;
    theirs["postProcess"]["exposure"] = 2.0;
    theirs["skybox"] = {{"path", "sky.hdr"}};
    ours["gravity"] = -5.0;
    const MergeResult r = Merge(base, ours, theirs);
    CHECK(r.Clean());
    CHECK(r.merged["postProcess"]["bloom"] == 0.9 && r.merged["postProcess"]["exposure"] == 2.0);
    CHECK(r.merged["skybox"]["path"] == "sky.hdr");
    CHECK(r.merged["gravity"] == -5.0);
    CHECK(r.merged["version"] == 2);

    // 同じキーを別の値に → 競合（setting）。結果は ours
    json t2 = base;
    t2["postProcess"]["bloom"] = 0.1;
    t2["gravity"] = -1.0;
    const MergeResult c = Merge(base, ours, t2);
    CHECK(c.conflicts.size() == 2);
    bool bloom = false, grav = false;
    for (const auto& k : c.conflicts)
    {
        if (k.type == "setting" && k.component == "postProcess" && k.field == "bloom" && k.ours == 0.9 && k.theirs == 0.1) bloom = true;
        if (k.type == "setting" && k.component == "gravity" && k.field.empty()) grav = true;
    }
    CHECK(bloom && grav);
    CHECK(c.merged["postProcess"]["bloom"] == 0.9 && c.merged["gravity"] == -5.0);
    MergeResult t = c;
    for (const auto& k : c.conflicts) CHECK(ApplyConflictChoice(t.merged, k, true));
    CHECK(t.merged["postProcess"]["bloom"] == 0.1 && t.merged["gravity"] == -1.0);

    // 分割保存の目次は file 名の和集合
    json pb = Scene(json::array());
    pb["parts"] = json::array({json{{"file", "cell_0_0.json"}, {"count", 1}}, json{{"file", "cell_1_0.json"}, {"count", 1}}});
    json po = pb, pt = pb;
    po["parts"].push_back(json{{"file", "cell_2_0.json"}, {"count", 4}});
    pt["parts"] = json::array({json{{"file", "cell_0_0.json"}, {"count", 1}}, json{{"file", "cell_0_1.json"}, {"count", 2}}});   // cell_1_0 を消して cell_0_1 を追加
    const MergeResult pr = Merge(pb, po, pt);
    CHECK(pr.Clean());
    std::string files;
    for (const auto& p : pr.merged["parts"]) files += p["file"].get<std::string>() + " ";
    CHECK(files == "cell_0_0.json cell_2_0.json cell_0_1.json ");
}

// v2 の省略値: 片側だけ既定値に戻した（省略した）ときも、本物の変更として扱う
static void Test_V2Omitted()
{
    // base: scale [2,2,2]。ours: 既定値へ戻した（v2 では scale を書かない）。theirs: 位置だけ変えた
    const json base = Scene(json::array({Ent("a", "A", json{{"transform", {{"position", {0, 0, 0}}, {"scale", {2, 2, 2}}}}})}));
    const json ours = Scene(json::array({Ent("a", "A", json{{"transform", {{"position", {0, 0, 0}}}}})}));
    const json theirs = Scene(json::array({Ent("a", "A", json{{"transform", {{"position", {7, 0, 0}}, {"scale", {2, 2, 2}}}}})}));
    const MergeResult r = Merge(base, ours, theirs);
    CHECK(r.Clean());
    const json& t = (*Get(r, "a"))["transform"];
    CHECK(t["position"] == json::array({7, 0, 0}));
    CHECK(t["scale"] == json::array({1.0, 1.0, 1.0}));   // ours の「既定値に戻した」が残る

    // base は省略（= 既定値）、theirs は既定値を明示的に書いた手書きの形、ours は別の値 → ours が勝ち、競合なし
    const json b2 = Scene(json::array({Ent("a", "A", json{{"transform", {{"position", {0, 0, 0}}}}})}));
    const json o2 = Scene(json::array({Ent("a", "A", json{{"transform", {{"position", {0, 0, 0}}, {"scale", {3, 3, 3}}}}})}));
    const json t2 = Scene(json::array({Ent("a", "A", json{{"transform", {{"position", {0, 0, 0}}, {"scale", {1, 1, 1}}}}})}));
    const MergeResult r2 = Merge(b2, o2, t2);
    CHECK(r2.Clean());
    CHECK((*Get(r2, "a"))["transform"]["scale"] == json::array({3, 3, 3}));

    // 保存の形: ConvertToV2 で省略値が消え、version 2 で 1 行 1 体
    const std::string text = SerializeMerged(r.merged, true);
    CHECK(text.find("\"version\": 2") != std::string::npos);
    CHECK(text.find("\"scale\"") == std::string::npos);
    const json back = json::parse(text);
    CHECK(back["entities"].size() == 1 && back["entities"][0]["transform"]["position"] == json::array({7, 0, 0}));
    CHECK(text.back() == '\n');

    // 両側が実質同じなら、保存の形は ConvertToV2 + DumpSceneV2 と同じ
    json copy = base;
    dx12e::scenefmt::ConvertToV2(copy);
    const MergeResult same = Merge(base, base, base);
    CHECK(SerializeMerged(same.merged, true) == dx12e::scenefmt::DumpSceneV2(copy));
}

static void Test_BothAddedSameGuid()
{
    const json base = Scene(json::array());
    const json ours = Scene(json::array({Ent("n", "N", Pos(1, 0, 0))}));
    const json theirs = Scene(json::array({Ent("n", "N", Pos(2, 0, 0))}));
    const MergeResult r = Merge(base, ours, theirs);
    CHECK(r.conflicts.size() == 1 && r.conflicts[0].field == "position" && !r.conflicts[0].hasBase);
    CHECK(Order(r) == "n");
}

static void Test_LegacyV1()
{
    // 旧形式（guid なし・parent は配列番号）: 名前 + 出現順で突き合わせ、親の番号を結果の並びへ直す
    const json base = Scene(json::array({json{{"name", "P"}}, json{{"name", "C"}, {"parent", 0}}}), 1);
    const json ours = Scene(json::array({json{{"name", "P"}}, json{{"name", "Q"}}, json{{"name", "C"}, {"parent", 0}}}), 1);
    const json theirs = Scene(json::array({json{{"name", "P"}}, json{{"name", "C"}, {"parent", 0}}, json{{"name", "E"}, {"parent", 1}}}), 1);
    const MergeResult r = Merge(base, ours, theirs);
    CHECK(r.legacyMatching);
    CHECK(r.Clean());
    const json& ents = r.merged["entities"];
    CHECK(ents.size() == 4);
    if (ents.size() != 4) return;
    // ours 基準: P Q C、theirs の E は C の後ろ
    CHECK(ents[0]["name"] == "P" && ents[1]["name"] == "Q" && ents[2]["name"] == "C" && ents[3]["name"] == "E");
    CHECK(ents[2]["parent"] == 0);
    CHECK(ents[3]["parent"] == 2);   // E の親は C（結果での番号は 2）
    CHECK(!ents[3].contains("__parentKey"));
    // v1 の保存は dump(2)
    const std::string text = SerializeMerged(r.merged, false);
    CHECK(json::parse(text) == r.merged);
}

static void Test_ConflictJson()
{
    const json base = Scene(json::array({Ent("a", "A", Pos(0, 0, 0)), Ent("b", "B")}));
    const json ours = Scene(json::array({Ent("a", "A", Pos(1, 0, 0))}));
    const json theirs = Scene(json::array({Ent("a", "A", Pos(0, 0, 2)), Ent("b", "B", Pos(5, 5, 5))}));
    const MergeResult r = Merge(base, ours, theirs);
    CHECK(r.conflicts.size() == 2);
    const json arr = ConflictsToJson(r.conflicts);
    std::vector<SceneConflict> back;
    CHECK(ConflictsFromJson(arr, back));
    CHECK(back.size() == r.conflicts.size());
    for (size_t i = 0; i < back.size() && i < r.conflicts.size(); ++i)
    {
        CHECK(back[i].type == r.conflicts[i].type && back[i].key == r.conflicts[i].key);
        CHECK(back[i].hasBase == r.conflicts[i].hasBase && back[i].hasOurs == r.conflicts[i].hasOurs && back[i].hasTheirs == r.conflicts[i].hasTheirs);
        CHECK(back[i].base == r.conflicts[i].base && back[i].ours == r.conflicts[i].ours && back[i].theirs == r.conflicts[i].theirs);
    }
    // 値の無い側はキーごと無い
    bool sawNoOurs = false;
    for (const auto& c : arr) if (c["type"] == "entity") sawNoOurs = !c.contains("ours") && c.contains("theirs");
    CHECK(sawNoOurs);
    CHECK(!ConflictsFromJson(json::object(), back));
}

int main()
{
    Test_OneSideOnly();
    Test_DifferentFieldsSameEntity();
    Test_SameFieldConflict();
    Test_DeleteVsModify();
    Test_ComponentDeleteVsModify();
    Test_AddOrder();
    Test_RootSettings();
    Test_V2Omitted();
    Test_BothAddedSameGuid();
    Test_LegacyV1();
    Test_ConflictJson();

    std::printf("SceneMerge: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
