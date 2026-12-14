// Archive（JsonArchive / BinaryArchive）の単体テスト。GPU 不要。
//   ・同じ書き込みコードを両方の Archive に流し、読み戻した値が一致する（型・文字列・配列・入れ子・Keys）
//   ・JsonArchive の出力は従来の json 代入（float が double になる等）と同じ木になる
//   ・BinaryArchive は版・マジック・途中切れ・壊れた長さを拒否する（例外は投げない）
//   ・PutTree / GetTree が可逆（float で表せる double は f32 で持つが、読んだ値は元の double と等しい）
//   ・シーン / エンティティ / サブツリーのスナップショットの往復（合成シーン。Play/Stop の id 保存・MissingModel・Undo 相当・コピペ相当）
#include "scene/BinaryArchive.h"
#include "scene/JsonArchive.h"
#include "scene/Scene.h"
#include "scene/SceneSerializer.h"
#include "scene/MissingModel.h"
#include "scene/Entity.h"
#include "ecs/components/ComponentCommon.h"
#include "ecs/components/AudioSource.h"
#include "ecs/components/Colliders.h"
#include "ecs/components/DataComponent.h"
#include "ecs/components/EntityGuid.h"
#include "ecs/components/Lights.h"
#include "ecs/components/LuaScript.h"
#include "ecs/components/NameTag.h"
#include "ecs/components/PrefabLink.h"
#include "ecs/components/RigidBody.h"
#include "ecs/components/Tag.h"
#include "ecs/components/Transform.h"
#include "ecs/components/Trigger.h"
#include <entt/entt.hpp>
#include "ecs/ComponentMeta.h"
#include "renderer/Mesh.h"   // Scene のデストラクタが Mesh の完全型を要る

#include <nlohmann/json.hpp>

#include <cstdio>
#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace dx12e;
using nlohmann::json;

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

// 両方の Archive に同じ内容を書く
void WriteDoc(Archive& ar)
{
    ar.PutBool("b", true);
    ar.PutI32("i", -123456);
    ar.PutU32("u", 4000000000u);
    ar.PutI64("i64", -9000000000000ll);
    ar.PutU64("u64", 18000000000000000000ull);
    ar.PutF32("f", 0.1f);
    ar.PutF64("d", 0.1);
    ar.PutStr("s", "こんにちは \"quote\" \n tab\t");
    const float v3[3] = { 1.5f, -2.25f, 1e-7f };
    ar.PutF32s("v3", v3, 3);
    {
        ObjectScope o(ar, "obj");
        ar.PutStr("name", "inner");
        {
            ObjectScope o2(ar, "deep");
            ar.PutI32("x", 7);
        }
    }
    {
        ArrayScope a(ar, "arr", 3);
        ar.PutStr(nullptr, "one");
        ar.PutStr(nullptr, "two");
        ar.PutStr(nullptr, "three");
    }
    {
        ArrayScope a(ar, "objs", 2);
        for (int i = 0; i < 2; ++i)
        {
            ObjectScope o(ar, nullptr);
            ar.PutI32("n", i * 10);
            ar.PutBool("on", i == 1);
        }
    }
    json tree = { {"k", 1}, {"list", {1, 2.5, "x", nullptr, true}}, {"nest", {{"a", 0.3}}} };
    ar.PutTree("tree", tree);
}

void CheckDoc(Archive& ar, const char* label)
{
    (void)label;
    bool b = false; CHECK(ar.GetBool("b", b) && b);
    int32_t i = 0; CHECK(ar.GetI32("i", i) && i == -123456);
    uint32_t u = 0; CHECK(ar.GetU32("u", u) && u == 4000000000u);
    int64_t i64 = 0; CHECK(ar.GetI64("i64", i64) && i64 == -9000000000000ll);
    uint64_t u64 = 0; CHECK(ar.GetU64("u64", u64) && u64 == 18000000000000000000ull);
    float f = 0; CHECK(ar.GetF32("f", f) && f == 0.1f);
    double d = 0; CHECK(ar.GetF64("d", d) && d == 0.1);
    std::string s; CHECK(ar.GetStr("s", s) && s == "こんにちは \"quote\" \n tab\t");
    float v3[3] = {}; CHECK(ar.GetF32s("v3", v3, 3) && v3[0] == 1.5f && v3[1] == -2.25f && v3[2] == 1e-7f);
    float v4[4] = {}; CHECK(!ar.GetF32s("v3", v4, 4));   // 足りない
    // 型違いは false で out 不変
    int32_t keep = 77; CHECK(!ar.GetI32("s", keep) && keep == 77);
    bool kb = true; CHECK(!ar.GetBool("i", kb) && kb);
    CHECK(!ar.GetStr("missing", s));
    CHECK(ar.Has("obj") && !ar.Has("nope"));
    {
        ObjectScope o(ar, "obj");
        CHECK(o);
        std::string nm; CHECK(ar.GetStr("name", nm) && nm == "inner");
        ObjectScope o2(ar, "deep");
        CHECK(o2);
        int32_t x = 0; CHECK(ar.GetI32("x", x) && x == 7);
    }
    {
        ObjectScope bad(ar, "arr");   // 配列はオブジェクトではない
        CHECK(!bad);
    }
    {
        size_t n = 0;
        CHECK(ar.BeginArray("arr", n) && n == 3);
        std::string e0, e2;
        CHECK(ar.GetStrAt(0, e0) && e0 == "one");
        CHECK(ar.GetStrAt(2, e2) && e2 == "three");
        CHECK(!ar.GetStrAt(3, e2));
        ar.EndArray();
    }
    {
        size_t n = 0;
        CHECK(ar.BeginArray("objs", n) && n == 2);
        for (size_t k = 0; k < n; ++k)
        {
            ObjectAtScope o(ar, k);
            CHECK(o);
            int32_t v = -1; CHECK(ar.GetI32("n", v) && v == static_cast<int32_t>(k) * 10);
            bool on = false; CHECK(ar.GetBool("on", on) && on == (k == 1));
        }
        ar.EndArray();
    }
    json t;
    CHECK(ar.GetTree("tree", t));
    CHECK(t == json({ {"k", 1}, {"list", {1, 2.5, "x", nullptr, true}}, {"nest", {{"a", 0.3}}} }));
    std::vector<std::string> keys;
    ar.Keys(keys);
    CHECK(keys.size() == 13);
}

void TestJsonAndBinaryRoundTrip()
{
    json j;
    {
        JsonArchive w(j);
        WriteDoc(w);
    }
    // JsonArchive の木は従来の json 代入と同じ型になる（float → double の number_float）
    CHECK(j["f"].is_number_float());
    CHECK(j["f"].get<double>() == static_cast<double>(0.1f));
    CHECK(j["v3"].is_array() && j["v3"].size() == 3);
    CHECK(j["u"].is_number_unsigned());
    CHECK(j["i"].is_number_integer() && !j["i"].is_number_unsigned());
    {
        const json& cj = j;
        JsonArchive r(cj);
        CHECK(r.IsReading());
        CheckDoc(r, "json");
    }
    BinaryArchive bw;
    CHECK(bw.IsWriting());
    WriteDoc(bw);
    const std::string blob = bw.Finish();
    CHECK(BinaryArchive::LooksBinary(blob));
    BinaryArchive br(blob.data(), blob.size());
    CHECK(br.Valid() && br.IsReading());
    CheckDoc(br, "binary");
    // バイナリは JSON の dump より小さい
    CHECK(blob.size() < j.dump().size());
    // 2 回書いて同じバイト列（決定論）
    BinaryArchive bw2;
    WriteDoc(bw2);
    CHECK(bw2.Finish() == blob);
}

void TestCorruptRejected()
{
    BinaryArchive bw;
    WriteDoc(bw);
    const std::string blob = bw.Finish();
    // 途中切れ: どこで切っても Valid()==false か、読めても落ちない
    for (size_t cut = 0; cut < blob.size(); cut += 7)
    {
        BinaryArchive r(blob.data(), cut);
        if (r.Valid()) { std::string s; r.GetStr("s", s); }
    }
    {
        BinaryArchive r(blob.data(), blob.size() - 1);
        CHECK(!r.Valid());
    }
    {
        std::string bad = blob; bad[0] = 'X';
        BinaryArchive r(bad.data(), bad.size());
        CHECK(!r.Valid());
    }
    {
        std::string bad = blob; bad[4] = 99;   // 未知の版
        BinaryArchive r(bad.data(), bad.size());
        CHECK(!r.Valid());
    }
    {
        BinaryArchive r("", 0);
        CHECK(!r.Valid());
    }
    // バイトを 1 つずつ壊しても落ちない（Valid が真なら読んでみる）
    for (size_t k = 8; k < blob.size(); k += 5)
    {
        std::string bad = blob; bad[k] = static_cast<char>(bad[k] ^ 0xFF);
        BinaryArchive r(bad.data(), bad.size());
        if (r.Valid())
        {
            std::string s; r.GetStr("s", s);
            json t; r.GetTree("tree", t);
        }
    }
    CHECK(true);
}

// 読み側は構築時に必要なものを全部自分で持つ（呼び出し側のバッファが先に消えても F32 配列・文字列を読める）
void TestSourceBufferMayDie()
{
    BinaryArchive bw;
    WriteDoc(bw);
    bw.PutStr("guid", "0123456789abcdef");   // 16 桁 16 進は表に入れずその場に書く文字列
    const std::string blob = bw.Finish();
    std::vector<char> buf(blob.begin(), blob.end());
    BinaryArchive r(buf.data(), buf.size());
    CHECK(r.Valid());
    std::fill(buf.begin(), buf.end(), static_cast<char>(0xCD));   // 元のバッファを潰す
    buf.clear(); buf.shrink_to_fit();
    float v3[3] = {};
    CHECK(r.GetF32s("v3", v3, 3) && v3[0] == 1.5f && v3[1] == -2.25f && v3[2] == 1e-7f);
    std::string g; CHECK(r.GetStr("guid", g) && g == "0123456789abcdef");
    json t; CHECK(r.GetTree("tree", t));
    // guid は文字列表へ入らない
    CHECK(blob.find("0123456789abcdef") != std::string::npos);
}

void TestTreeFidelity()
{
    // f32 で表せる double は f32 で持つが、読み戻した値は元の double と完全に等しい
    json t = { {"a", static_cast<double>(0.1f)}, {"b", 0.1}, {"c", 1.0}, {"d", -0.0}, {"e", 3.4e38}, {"f", 1e-300},
               {"big", 9007199254740993ll}, {"neg", -5}, {"u", 18446744073709551615ull}, {"s", ""}, {"arr", json::array()}, {"o", json::object()} };
    BinaryArchive w;
    w.PutTree("t", t);
    const std::string blob = w.Finish();
    BinaryArchive r(blob.data(), blob.size());
    json back;
    CHECK(r.Valid() && r.GetTree("t", back));
    CHECK(back == t);
    CHECK(back.dump() == t.dump());
}

// ---- スナップショット（合成シーン）----
entt::entity Add(Scene& s, const char* name, uint64_t guid, entt::entity parent = entt::null)
{
    auto& reg = s.GetRegistry();
    const entt::entity e = reg.create();
    reg.emplace<NameTag>(e, NameTag{ name });
    auto& tf = reg.emplace<Transform>(e);
    tf.position = { 1.0f, 2.5f, -3.25f };
    tf.rotation = { 10, 20, 30 };
    tf.parent = parent;
    reg.emplace<EntityGuid>(e, EntityGuid{ guid });
    return e;
}

void BuildScene(Scene& s)
{
    RegisterCoreComponentMeta();
    auto& reg = s.GetRegistry();
    // 歯抜けの id（Play/Stop で id を保つ検証用）
    const entt::entity tmp = Add(s, "tmp", 0x99);
    reg.destroy(tmp);
    const entt::entity root = Add(s, "root", 0xA1);
    const entt::entity child = Add(s, "child", 0xB2, root);
    const entt::entity gap = Add(s, "gap", 0x98);
    reg.destroy(gap);
    const entt::entity leaf = Add(s, "leaf", 0xC3, child);
    PointLight pl; pl.intensity = 7.5f; pl.range = 12.0f;
    reg.emplace<PointLight>(root, pl);
    RigidBody rb; rb.mass = 3.25f;
    reg.emplace<RigidBody>(child, rb);
    BoxCollider bc; bc.halfExtents = { 1, 2, 3 };
    reg.emplace<BoxCollider>(child, bc);
    Tag tg; tg.tags = { "enemy", "boss" };
    reg.emplace<Tag>(leaf, tg);
    DataComponent dc;
    DataValue dv; dv.type = DataValue::Type::Number; dv.num = 0.3;
    dc.values["hp"] = dv;
    reg.emplace<DataComponent>(leaf, dc);
    LuaScript ls; ls.scriptPath = "scripts/a.lua"; ls.enabled = true;
    ScriptProp p; p.name = "speed"; p.type = ScriptPropType::Float; p.num = 2.5;
    ls.props.push_back(p);
    reg.emplace<LuaScript>(leaf, std::move(ls));
    AudioSource as; as.clipPath = "audio/x.wav"; as.volume = 0.5f;
    reg.emplace<AudioSource>(root, as);
    Trigger tr; tr.halfExtents = { 1, 1, 1 }; tr.filter = "child";
    TriggerAction a; a.target = "leaf"; a.targetGuid = 0xC3; a.num = 1.25;
    tr.actions.push_back(a);
    reg.emplace<Trigger>(root, tr);
    // モデルが読めなかったエンティティ（描画キーを保持して書き戻す）
    const entt::entity mm = Add(s, "missing", 0xD4);
    json keep = { {"meshRenderer", {{"modelPath", "models/none.glb"}}}, {"material", {{"metallic", 0.8}, {"roughness", 0.3}}}, {"color", {0.5, 0.25, 0.125}} };
    reg.emplace<MissingModel>(mm, MissingModel{ "models/none.glb", keep.dump() });
    // シーン単位の設定も非既定にしておく
    s.GetPostSettings().bloom = 0.77f;
}

void TestSceneSnapshot()
{
    Scene s;
    BuildScene(s);
    const std::string json1 = SceneSerializer::SaveToString(s, "", true);
    const std::string bin = SceneSerializer::SnapshotScene(s, "", true);
    CHECK(SceneSerializer::IsBinarySnapshot(bin));
    CHECK(json::parse(SceneSerializer::SnapshotAsJson(bin)) == json::parse(json1));
    CHECK(bin.size() < json1.size());

    // Play/Stop: id を保って復元できる
    Scene a;
    SceneSerializer::SceneLoadOptions opt; opt.preserveEntityIds = true;
    CHECK(SceneSerializer::LoadFromString(a, bin, "", &opt));
    CHECK(opt.idsPreserved);
    auto& ra = a.GetRegistry();
    auto& rs = s.GetRegistry();
    size_t n = 0;
    for (auto [e, nt] : rs.view<NameTag>().each())
    {
        ++n;
        CHECK(ra.valid(e));
        CHECK(ra.all_of<NameTag>(e) && ra.get<NameTag>(e).name == nt.name);
    }
    CHECK(n == 4);
    // 全コンポーネントが同じ（再保存が JSON 経路と一致）
    CHECK(SceneSerializer::SaveToString(a, "", true) == json1);
    // MissingModel の書き戻しが残る
    for (auto [e, m] : ra.view<MissingModel>().each())
    {
        (void)e;
        CHECK(m.modelPath == "models/none.glb");
        const json k = json::parse(m.rendererJson);
        CHECK(k["material"]["metallic"].get<double>() == 0.8);
        CHECK(k["color"].size() == 3);
    }
    CHECK(a.GetPostSettings().bloom == 0.77f);

    // 壊れたスナップショットは拒否（シーンは空のまま呼び出し側が判断する）
    Scene bad;
    std::string trunc = bin.substr(0, bin.size() / 2);
    CHECK(!SceneSerializer::LoadFromString(bad, trunc, ""));
}

void TestEntityAndSubtree()
{
    Scene s;
    BuildScene(s);
    auto& reg = s.GetRegistry();
    entt::entity leaf = entt::null, root = entt::null;
    for (auto [e, nt] : reg.view<NameTag>().each())
    {
        if (nt.name == "leaf") leaf = e;
        if (nt.name == "root") root = e;
    }
    // Undo の「削除 → 復元」相当: 同じ guid で作り直す
    const std::string snap = SceneSerializer::SnapshotEntity(s, leaf, "");
    CHECK(SceneSerializer::IsBinarySnapshot(snap));
    CHECK(SceneSerializer::SerializeEntity(s, leaf, "") != snap);
    s.Remove(Entity(leaf, &reg));
    const entt::entity back = SceneSerializer::InstantiateEntity(s, snap, "", /*keepGuid=*/true);
    CHECK(back != entt::null);
    CHECK(reg.get<EntityGuid>(back).value == 0xC3);
    CHECK(reg.get<NameTag>(back).name == "leaf");
    CHECK(reg.all_of<LuaScript>(back) && reg.get<LuaScript>(back).props.size() == 1);
    CHECK(reg.all_of<Tag>(back) && reg.get<Tag>(back).tags.size() == 2);
    CHECK(reg.all_of<DataComponent>(back));
    // 親は InstantiateEntity では戻らない（呼び出し側が externalParent から付け直す）。ここで付け直してサブツリーを元に戻す
    for (auto [e, nt] : reg.view<NameTag>().each())
        if (nt.name == "child") reg.get<Transform>(back).parent = e;
    // コピペ相当: 別のエンティティとして貼る（名前は連番・guid は破棄）
    const std::string sub = SceneSerializer::SnapshotSubtree(s, root, "");
    CHECK(SceneSerializer::IsBinarySnapshot(sub));
    std::vector<entt::entity> all;
    const entt::entity pasted = SceneSerializer::InstantiateSubtree(s, sub, "", &all, /*keepGuids=*/false);
    CHECK(pasted != entt::null);
    CHECK(all.size() == 3);
    CHECK(reg.get<NameTag>(pasted).name == "root (1)");
    CHECK(reg.get<Transform>(all[1]).parent == all[0]);
    CHECK(reg.get<Transform>(all[2]).parent == all[1]);
    CHECK(!reg.all_of<EntityGuid>(all[0]) || reg.get<EntityGuid>(all[0]).value != 0xA1);
    // 内部参照（Trigger の名前）は連番後の名前へ付け替わる
    CHECK(reg.get<Trigger>(all[0]).filter == "child (1)");
    // 同じ内容を JSON 経路でも貼って、結果が同じ
    Scene s2;
    BuildScene(s2);
    entt::entity root2 = entt::null;
    for (auto [e, nt] : s2.GetRegistry().view<NameTag>().each()) if (nt.name == "root") root2 = e;
    std::vector<entt::entity> all2;
    SceneSerializer::InstantiateSubtree(s2, SceneSerializer::SerializeSubtree(s2, root2, ""), "", &all2, false);
    CHECK(all2.size() == all.size());
    CHECK(SceneSerializer::SerializeEntity(s2, all2[0], "") == SceneSerializer::SerializeEntity(s, all[0], ""));
    // 複製（DuplicateSubtree は内部でバイナリを使う）
    std::vector<entt::entity> dup;
    const entt::entity d = SceneSerializer::DuplicateSubtree(s, root, "", &dup);
    CHECK(d != entt::null && dup.size() == 3);
}
// プレハブの override 差分 / Apply（他インスタンスへ配る）/ Revert。.prefab のファイル形は従来の JSON のまま。
void TestPrefab()
{
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "uno_archive_test_prefab";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir / "prefabs", ec);
    const std::string assets = dir.generic_string() + "/";
    const std::string prefabPath = assets + "prefabs/p.prefab";

    Scene s;
    RegisterCoreComponentMeta();
    auto& reg = s.GetRegistry();
    const entt::entity r0 = Add(s, "R", 0x11);
    const entt::entity c0 = Add(s, "C", 0x22, r0);
    PointLight pl; pl.intensity = 2.0f;
    reg.emplace<PointLight>(r0, pl);
    BoxCollider bc; bc.halfExtents = { 1, 1, 1 };
    reg.emplace<BoxCollider>(c0, bc);
    CHECK(SceneSerializer::SavePrefab(s, r0, prefabPath, assets));
    // .prefab は JSON のまま（バイナリではない）
    {
        std::ifstream f(prefabPath, std::ios::binary);
        std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        CHECK(!BinaryArchive::LooksBinary(text));
        CHECK(json::parse(text, nullptr, false).is_object());
    }
    std::vector<entt::entity> all1, all2;
    const entt::entity i1 = SceneSerializer::InstantiatePrefab(s, prefabPath, assets, &all1);
    const entt::entity i2 = SceneSerializer::InstantiatePrefab(s, prefabPath, assets, &all2);
    CHECK(i1 != entt::null && i2 != entt::null && all1.size() == 2 && all2.size() == 2);
    std::vector<SceneSerializer::PrefabOverride> ov;
    CHECK(SceneSerializer::ComputePrefabOverrides(s, i1, assets, ov));
    CHECK(ov.empty());                       // 触っていなければ差分なし
    reg.get<PointLight>(i1).intensity = 9.0f;
    CHECK(SceneSerializer::ComputePrefabOverrides(s, i1, assets, ov));
    CHECK(!ov.empty());                      // 変えた欄が差分として出る
    int propagated = 0;
    CHECK(SceneSerializer::ApplyPrefabInstance(s, i1, assets, &propagated));
    CHECK(propagated == 1);
    // i2 側（作り直される）にも 9.0 が配られ、i1 は差分なしへ
    int nine = 0;
    for (auto [e, p, link] : reg.view<PointLight, PrefabLink>().each()) { (void)e; (void)link; if (p.intensity == 9.0f) ++nine; }
    CHECK(nine == 2);
    CHECK(SceneSerializer::ComputePrefabOverrides(s, i1, assets, ov) && ov.empty());
    // Revert: 手直しを捨てて .prefab の状態へ
    reg.get<PointLight>(i1).intensity = 3.0f;
    CHECK(SceneSerializer::ComputePrefabOverrides(s, i1, assets, ov) && !ov.empty());
    const entt::entity rv = SceneSerializer::RevertPrefabInstance(s, i1, assets);
    CHECK(rv != entt::null);
    CHECK(reg.get<PointLight>(rv).intensity == 9.0f);
    CHECK(SceneSerializer::ComputePrefabOverrides(s, rv, assets, ov) && ov.empty());
    fs::remove_all(dir, ec);
}
} // namespace

int main()
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("roundtrip\n"); TestJsonAndBinaryRoundTrip();
    std::printf("corrupt\n");   TestCorruptRejected();
    std::printf("srcdie\n");    TestSourceBufferMayDie();
    std::printf("tree\n");      TestTreeFidelity();
    std::printf("scene\n");     TestSceneSnapshot();
    std::printf("entity\n");    TestEntityAndSubtree();
    std::printf("prefab\n");    TestPrefab();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
