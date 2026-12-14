// シーンの再保存ダンプ（Archive 化の前後で保存結果がバイト一致するかの検証用ツール。GPU 不要）。
//
// 使い方: SceneResaveTool <出力フォルダ> [<シーン.json または .prefab> ...]
//   ・各ファイルを Load（モデルが読めないエンティティは MissingModel で描画キーを保持＝書き戻される）→
//     SaveToString（v1 完全形）と SaveToStringV2 を <出力>/<番号>_<名前>.v1.json / .v2.json に書く。
//   ・.prefab は InstantiatePrefab → SavePrefab。
//   ・最後に「全コンポーネントを非既定値で埋めた合成シーン」を同じ形で書く（synthetic.*）と、
//     エンティティ単位（SerializeEntity / SerializeSubtree）のダンプも書く。
//   デバイスが無いので Spawn が要るエンティティ（primitive / gridPlane / terrain / sculpt）は、
//   読み込み前にそのキーだけを外す（前後で同じ入力を通すための前処理）。
// 変更前と変更後の 2 つのビルドで同じ引数で走らせ、出力フォルダを diff する。
#include "scene/Scene.h"
#include "scene/SceneSerializer.h"
#include "scene/Entity.h"
#include "ecs/Components.h"
#include "ecs/ComponentMeta.h"
#include "renderer/Mesh.h"

#include <entt/entt.hpp>
#include <nlohmann/json.hpp>

#include "scene/MissingModel.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

using namespace dx12e;
namespace fs = std::filesystem;

static void WriteAll(const fs::path& p, const std::string& s)
{
    std::ofstream o(p, std::ios::binary);
    o.write(s.data(), static_cast<std::streamsize>(s.size()));
}

static std::string ReadAll(const fs::path& p)
{
    std::ifstream i(p, std::ios::binary);
    std::stringstream ss; ss << i.rdbuf();
    return ss.str();
}

// meta の全フィールドを非既定値にする（型ごとに決定論的な値）
template <typename T>
static void Populate(T& c, int seed)
{
    entt::meta_any handle = entt::forward_as_meta(c);
    int k = 0;
    for (auto&& [id, data] : entt::resolve<T>().data())
    {
        (void)id;
        ++k;
        const auto t = data.type();
        const float f = 0.37f * static_cast<float>(seed) + 0.11f * static_cast<float>(k) + 0.0625f;
        if (t == entt::resolve<float>())                 data.set(handle, f);
        else if (t == entt::resolve<int>())              data.set(handle, seed * 7 + k);
        else if (t == entt::resolve<unsigned int>())     data.set(handle, static_cast<unsigned int>(seed * 5 + k));
        else if (t == entt::resolve<bool>())             data.set(handle, ((seed + k) & 1) == 0);
        else if (t == entt::resolve<std::string>())      data.set(handle, std::string("s") + std::to_string(seed) + "_" + std::to_string(k));
        else if (t == entt::resolve<DirectX::XMFLOAT2>()) data.set(handle, DirectX::XMFLOAT2{f, f + 1.0f});
        else if (t == entt::resolve<DirectX::XMFLOAT3>()) data.set(handle, DirectX::XMFLOAT3{f, f + 1.0f, f + 2.0f});
        else if (t == entt::resolve<DirectX::XMFLOAT4>()) data.set(handle, DirectX::XMFLOAT4{f, f + 1.0f, f + 2.0f, f + 3.0f});
        else if (t.is_enum()) { entt::meta_any v{(seed + k) % 2}; if (v.allow_cast(t)) data.set(handle, v); }
    }
}

template <typename T>
static void Add(entt::registry& reg, entt::entity e, int seed)
{
    T c{};
    Populate(c, seed);
    reg.emplace_or_replace<T>(e, std::move(c));
}

static void BuildSynthetic(Scene& scene)
{
    auto& reg = scene.GetRegistry();
    int seed = 1;
    auto mk = [&](const char* name) {
        const entt::entity e = reg.create();
        reg.emplace<NameTag>(e, NameTag{name});
        Transform t;
        t.position = {1.0f * seed, 2.5f, -3.25f}; t.rotation = {10.0f, 20.0f, 30.0f}; t.scale = {1.0f, 2.0f, 0.5f};
        reg.emplace<Transform>(e, t);
        ++seed;
        return e;
    };
    // 反射 33 型。1 体に 1 型ずつ
#define ADD(T) { const entt::entity e = mk(#T); Add<T>(reg, e, seed); }
    ADD(PointLight) ADD(DirectionalLight) ADD(SpotLight) ADD(RigidBody) ADD(BoxCollider) ADD(SphereCollider)
    ADD(CapsuleCollider) ADD(MeshCollider) ADD(CharacterController) ADD(Sprite2D) ADD(TrailRenderer) ADD(DecalComponent)
    ADD(ReflectionProbe) ADD(NetworkIdentity) ADD(NetworkTransform) ADD(UICanvas) ADD(UIRect) ADD(UIImage) ADD(UIText)
    ADD(UIButton) ADD(UISlider) ADD(UIToggle) ADD(UIScrollView) ADD(UILayout) ADD(UIAnimator) ADD(UIAnimPlayer)
    ADD(SpriteAnimator) ADD(AnimatorController) ADD(FootIK) ADD(Brain) ADD(AudioReverbZone) ADD(VirtualGeometry)
    ADD(FoliageLayer) ADD(WaterBody) ADD(PrefabLink) ADD(CameraComponent) ADD(CameraRenderTarget)
#undef ADD
    // 手書き組
    {
        const entt::entity e = mk("hand");
        Tag tg; tg.tags = {"a", "b", "c"}; reg.emplace<Tag>(e, tg);
        reg.emplace<EditorHidden>(e); reg.emplace<EditorLocked>(e); reg.emplace<EditorFolder>(e);
        reg.get<Transform>(e).siblingOrder = 3;
        reg.emplace<EntityDisabled>(e);
        DataComponent dc;
        DataValue n; n.type = DataValue::Type::Number; n.num = 12.5; dc.values["n"] = n;
        DataValue b; b.type = DataValue::Type::Bool; b.b = true; dc.values["b"] = b;
        DataValue s; s.type = DataValue::Type::String; s.str = "hello"; dc.values["s"] = s;
        DataValue v; v.type = DataValue::Type::Vec3; v.vec = {1.0f, 2.0f, 3.5f}; dc.values["v"] = v;
        reg.emplace<DataComponent>(e, dc);
        Gimmick gm; gm.kind = 2; gm.period = 3.5f; gm.phase = 0.25f; gm.amplitude = 1.1f; gm.threshold = 0.7f; gm.solid = false; gm.deadly = true;
        reg.emplace<Gimmick>(e, gm);
        AudioSource as; as.clipPath = "audio/x.wav"; as.volume = 0.8f; as.loop = true; as.spatial = false; as.playOnStart = false;
        as.minDistance = 2.0f; as.maxDistance = 44.0f; as.bus = "music"; as.priority = 7;
        reg.emplace<AudioSource>(e, as);
        reg.emplace<ConvexHullCollider>(e);
    }
    {
        const entt::entity e = mk("emitter2");
        ParticleEmitter pe;
        ParticleLayer a; a.name = "flame"; a.kind = 1; a.rate = 12.5f; a.dir = {0.1f, 0.9f, 0.2f}; a.hasColorMid = true; a.colorMid = {0.5f, 0.4f, 0.3f};
        a.texturePath = "tex/p.png"; a.shaderPath = "sh/p.hlsl"; a.vfxPath = "vfx/f.json"; a.offset = {0.0f, 1.0f, 0.0f}; a.light = true; a.gpu = true;
        ParticleLayer b; b.name = ""; b.speed = 9.75f;
        pe.layers = {a, b};
        reg.emplace<ParticleEmitter>(e, pe);
    }
    {
        const entt::entity e = mk("emitter1");
        ParticleEmitter pe; ParticleLayer a; a.size = 0.123f; pe.layers = {a};
        reg.emplace<ParticleEmitter>(e, pe);
    }
    {
        const entt::entity target = mk("target");
        reg.emplace<EntityGuid>(target, EntityGuid{0x1234abcd5678ef01ull});
        const entt::entity e = mk("trig");
        Trigger tr; tr.shape = 1; tr.halfExtents = {2, 3, 4}; tr.radius = 2.5f; tr.offset = {0, 1, 0}; tr.filter = "target"; tr.filterGuid = 0x1234abcd5678ef01ull; tr.once = true;
        TriggerAction a1; a1.when = 1; a1.type = 2; a1.target = "target"; a1.targetGuid = 0x1234abcd5678ef01ull; a1.str = "go"; a1.num = 4.5; a1.vec = {1, 2, 3};
        TriggerAction a2; a2.str = "x";
        tr.actions = {a1, a2};
        reg.emplace<Trigger>(e, tr);
        const entt::entity l = mk("lua");
        LuaScript ls; ls.scriptPath = "scripts/a.lua"; ls.enabled = false;
        auto prop = [&](const char* n, ScriptPropType t) { ScriptProp p; p.name = n; p.type = t; return p; };
        ScriptProp p1 = prop("f", ScriptPropType::Float); p1.num = 1.5;
        ScriptProp p2 = prop("i", ScriptPropType::Int); p2.num = 7;
        ScriptProp p3 = prop("b", ScriptPropType::Bool); p3.b = true;
        ScriptProp p4 = prop("s", ScriptPropType::String); p4.str = "str";
        ScriptProp p5 = prop("e", ScriptPropType::Entity); p5.str = "old"; p5.guid = 0x1234abcd5678ef01ull;
        ScriptProp p6 = prop("v", ScriptPropType::Vec3); p6.vec = {1, 2, 3};
        ScriptProp p7 = prop("c", ScriptPropType::Color); p7.vec = {0.1f, 0.2f, 0.3f};
        ls.props = {p1, p2, p3, p4, p5, p6, p7};
        reg.emplace<LuaScript>(l, ls);
    }
    {
        // MeshRenderer（メッシュ無し）。保存側の欄を全部通す
        const entt::entity e = mk("mesh");
        MeshRenderer mr;
        mr.modelPath = "models/a.glb";
        mr.shaderPath = "shaders/x.hlsl"; mr.shaderAlphaBlend = true; mr.effectValue = 0.5f;
        mr.shaderParams = {0.1f, 0.0f, 0.3f, 0.4f}; mr.shaderParamsB = {0.5f, 0.6f, 0.0f};
        mr.overrideAlbedoTexture = {"t/a.png", "", "t/c.png"}; mr.overrideNormalTexture = {"", "t/n.png"};
        mr.overrideMetalRoughnessTexture = {"t/mr.png"}; mr.overrideEmissiveTexture = {"", "", "", "t/e.png"};
        mr.materialAsset = {"m/a.dxmat", "", "m/c.dxmat"};
        mr.materialRemap["old"] = "m/new.dxmat";
        mr.hasColorTint = true; mr.colorTint = {0.25f, 0.5f, 0.75f, 1.0f};
        mr.overrideMetallic = 0.6f; mr.overrideRoughness = 0.3f;
        mr.overrideEmissiveColor = {1.0f, 0.5f, 0.25f}; mr.overrideEmissiveIntensity = 2.5f; mr.overrideAoStrength = 0.4f;
        mr.alphaModeOverride = 1; mr.alphaCutoffOverride = 0.33f; mr.opacity = 0.8f;
        mr.uvScaleU = 2.0f; mr.uvScaleV = 3.0f; mr.uvScrollU = 0.1f; mr.uvScrollV = 0.2f;
        mr.castShadows = false;
        mr.animFrames = 8; mr.animFps = 12.0f; mr.animCols = 4; mr.animRow = 1; mr.animRows = 2; mr.animMode = 2;
        reg.emplace<MeshRenderer>(e, std::move(mr));
        reg.emplace<Tag>(e, Tag{});
    }
    {
        // 親子
        const entt::entity p = mk("parent");
        const entt::entity c = mk("child");
        reg.get<Transform>(c).parent = p;
        const entt::entity g = mk("grandchild");
        reg.get<Transform>(g).parent = c;
    }
}

// guid は保存時に乱数で振られるので、出力を決定論にするため先に全エンティティへ連番由来の guid を振る
static void AssignDeterministicGuids(Scene& s)
{
    auto& reg = s.GetRegistry();
    uint64_t n = 0;
    for (auto [e, nt] : reg.view<NameTag>().each())
    {
        (void)nt;
        ++n;
        auto* g = reg.try_get<EntityGuid>(e);
        if (!g) reg.emplace<EntityGuid>(e, EntityGuid{ 0x9e3779b97f4a7c15ull * n | 1ull });
        else if (g->value == 0) g->value = 0x9e3779b97f4a7c15ull * n | 1ull;
    }
}

static void DumpScene(Scene& s, const fs::path& out, const std::string& stem, const std::string& assets)
{
    AssignDeterministicGuids(s);
    WriteAll(out / (stem + ".v1.json"), SceneSerializer::SaveToString(s, assets));
    WriteAll(out / (stem + ".v2.json"), SceneSerializer::SaveToStringV2(s, assets));
    // 2 回目（GUID 確定後）も同じになるはず
    WriteAll(out / (stem + ".v1b.json"), SceneSerializer::SaveToString(s, assets));
}

// ---- 検証（Archive 化・内部バイナリ化後も JSON 経路と同じ結果になるか）----
static int g_checks = 0, g_failures = 0;
#define VCHECK(cond, what)                                                          \
    do {                                                                            \
        ++g_checks;                                                                 \
        if (!(cond)) { std::printf("FAIL [%s] %s (%s:%d)\n", what, #cond, __FILE__, __LINE__); ++g_failures; } \
    } while (0)

using Clock = std::chrono::steady_clock;
static double MsSince(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }

static void Verify(Scene& s, const std::string& name, const std::string& assets)
{
    AssignDeterministicGuids(s);
    const std::string jsonSnap = SceneSerializer::SaveToString(s, assets, true);
    const std::string bin = SceneSerializer::SnapshotScene(s, assets, true);
    VCHECK(SceneSerializer::IsBinarySnapshot(bin), name.c_str());
    // (a) バイナリ → JSON に戻すと、JSON 経路の保存と同じ
    VCHECK(nlohmann::json::parse(SceneSerializer::SnapshotAsJson(bin)) == nlohmann::json::parse(jsonSnap), name.c_str());
    // (b) 両方から復元（id を保つ）して、再保存が一致・往復で不変・id が一致
    Scene a, b;
    SceneSerializer::SceneLoadOptions oa; oa.preserveEntityIds = true;
    SceneSerializer::SceneLoadOptions ob; ob.preserveEntityIds = true;
    VCHECK(SceneSerializer::LoadFromString(a, jsonSnap, assets, &oa), name.c_str());
    VCHECK(SceneSerializer::LoadFromString(b, bin, assets, &ob), name.c_str());
    VCHECK(oa.idsPreserved && ob.idsPreserved, name.c_str());
    const std::string ra = SceneSerializer::SaveToString(a, assets, true);
    const std::string rb = SceneSerializer::SaveToString(b, assets, true);
    VCHECK(ra == rb, name.c_str());
    // 往復で不変（合成シーンは「モデル無しの MeshRenderer」を含み、読み直すと MissingModel へ変わるので対象外）
    if (name != "synthetic") VCHECK(rb == jsonSnap, name.c_str());
    {
        auto& rg = s.GetRegistry();
        auto& rb2 = b.GetRegistry();
        bool idsOk = true;
        for (auto [e, nt] : rg.view<NameTag>().each()) { (void)nt; if (!rb2.valid(e) || !rb2.all_of<NameTag>(e)) idsOk = false; }
        VCHECK(idsOk, name.c_str());
        // MissingModel（読めなかったモデルの描画キー）も残る
        size_t mmA = 0, mmB = 0;
        for (auto [e, m] : a.GetRegistry().view<MissingModel>().each()) { (void)e; (void)m; ++mmA; }
        for (auto [e, m] : rb2.view<MissingModel>().each()) { (void)e; (void)m; ++mmB; }
        VCHECK(mmA == mmB, name.c_str());
    }
    // (c) エンティティ単位（Undo の削除/復元）
    {
        auto& rg = s.GetRegistry();
        int n = 0;
        for (auto [e, nt] : rg.view<NameTag>().each())
        {
            (void)nt;
            if (++n > 200) break;
            Scene x, y;
            const entt::entity ex = SceneSerializer::InstantiateEntity(x, SceneSerializer::SerializeEntity(s, e, assets), assets, true);
            const entt::entity ey = SceneSerializer::InstantiateEntity(y, SceneSerializer::SnapshotEntity(s, e, assets), assets, true);
            VCHECK((ex == entt::null) == (ey == entt::null), name.c_str());
            if (ex != entt::null && ey != entt::null)
                VCHECK(SceneSerializer::SerializeEntity(x, ex, assets) == SceneSerializer::SerializeEntity(y, ey, assets), name.c_str());
        }
    }
    // (d) サブツリー（コピペ・複製・プレハブ）
    {
        auto& rg = s.GetRegistry();
        int n = 0;
        for (auto [e, tf] : rg.view<Transform>().each())
        {
            if (tf.parent != entt::null) continue;
            if (++n > 20) break;
            Scene x, y;
            SceneSerializer::InstantiateSubtree(x, SceneSerializer::SerializeSubtree(s, e, assets), assets, nullptr, true);
            SceneSerializer::InstantiateSubtree(y, SceneSerializer::SnapshotSubtree(s, e, assets), assets, nullptr, true);
            VCHECK(SceneSerializer::SaveToString(x, assets, true) == SceneSerializer::SaveToString(y, assets, true), name.c_str());
        }
    }
}

// 時間の計測（JSON 経路 = 従来の文字列スナップショット、バイナリ経路 = 内部スナップショット）
static void Timing(Scene& s, const std::string& name, const std::string& assets)
{
    const int N = 5;
    double jSave = 1e9, bSave = 1e9, jLoad = 1e9, bLoad = 1e9;
    std::string js, bs;
    for (int i = 0; i < N; ++i)
    {
        auto t = Clock::now(); js = SceneSerializer::SaveToString(s, assets, true); jSave = (std::min)(jSave, MsSince(t));
        t = Clock::now(); bs = SceneSerializer::SnapshotScene(s, assets, true); bSave = (std::min)(bSave, MsSince(t));
    }
    for (int i = 0; i < N; ++i)
    {
        Scene a, b;
        SceneSerializer::SceneLoadOptions oa; oa.preserveEntityIds = true;
        SceneSerializer::SceneLoadOptions ob; ob.preserveEntityIds = true;
        auto t = Clock::now(); SceneSerializer::LoadFromString(a, js, assets, &oa); jLoad = (std::min)(jLoad, MsSince(t));
        t = Clock::now(); SceneSerializer::LoadFromString(b, bs, assets, &ob); bLoad = (std::min)(bLoad, MsSince(t));
    }
    // Undo の 1 手相当（1 エンティティの削除スナップショット + 復元）。先頭 100 体の平均
    auto& rg = s.GetRegistry();
    std::vector<entt::entity> es;
    for (auto [e, nt] : rg.view<NameTag>().each()) { (void)nt; if (es.size() < 100) es.push_back(e); }
    double jU = 1e9, bU = 1e9, jUs = 1e9, bUs = 1e9;
    for (int i = 0; i < N; ++i)
    {
        std::vector<std::string> sj, sb;
        auto t = Clock::now(); for (auto e : es) sj.push_back(SceneSerializer::SerializeEntity(s, e, assets)); jUs = (std::min)(jUs, MsSince(t));
        t = Clock::now(); for (auto e : es) sb.push_back(SceneSerializer::SnapshotEntity(s, e, assets)); bUs = (std::min)(bUs, MsSince(t));
        Scene x, y;
        t = Clock::now(); for (auto& m : sj) SceneSerializer::InstantiateEntity(x, m, assets, true); jU = (std::min)(jU, MsSince(t));
        t = Clock::now(); for (auto& m : sb) SceneSerializer::InstantiateEntity(y, m, assets, true); bU = (std::min)(bU, MsSince(t));
    }
    const double per = es.empty() ? 1.0 : static_cast<double>(es.size());
    std::printf("TIMING %s entities=%zu | scene save json %.2f ms (%zu B) / binary %.2f ms (%zu B) | scene restore json %.2f ms / binary %.2f ms"
                " | undo(1 entity) snapshot json %.3f / binary %.3f ms, restore json %.3f / binary %.3f ms\n",
                name.c_str(), rg.view<NameTag>().size(), jSave, js.size(), bSave, bs.size(), jLoad, bLoad,
                jUs / per, bUs / per, jU / per, bU / per);
}

int main(int argc, char** argv)
{
    if (argc < 2) { std::printf("usage: SceneResaveTool <outDir> [files...]\n"); return 2; }
    const fs::path out = argv[1];
    fs::create_directories(out);
    int idx = 0;
    for (int i = 2; i < argc; ++i)
    {
        const fs::path in = argv[i];
        std::string text = ReadAll(in);
        const std::string stem = std::to_string(++idx) + "_" + in.filename().string();
        const std::string assets = (in.parent_path().parent_path().string()) + "/";
        nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
        if (j.is_discarded()) { std::printf("skip (parse error): %s\n", in.string().c_str()); continue; }
        if (in.extension() == ".prefab")
        {
            // .prefab はそのままでは Spawn 系で落ちるので、子の primitive だけ外してから InstantiatePrefab
            std::printf("prefab: %s (skipped in headless tool)\n", in.string().c_str());
            continue;
        }
        if (j.contains("entities") && j["entities"].is_array())
            for (auto& ej : j["entities"])
                if (ej.is_object())
                    for (const char* k : { "primitive", "primitiveSize", "primitiveSubdiv", "gridPlane", "terrain", "sculpt" })
                        ej.erase(k);
        Scene scene;
        const fs::path tmp = out / (stem + ".in.json");
        WriteAll(tmp, j.dump());
        const bool ok = SceneSerializer::Load(scene, tmp.string(), assets);
        std::printf("%s: load=%d\n", in.string().c_str(), ok ? 1 : 0);
        fs::remove(tmp);
        if (!ok) continue;
        DumpScene(scene, out, stem, assets);
        Verify(scene, in.filename().string(), assets);
        if (in.filename().string().find("v7_proto") != std::string::npos) Timing(scene, in.filename().string(), assets);
    }
    // 合成シーン
    {
        RegisterCoreComponentMeta();
        Scene scene;
        BuildSynthetic(scene);
        DumpScene(scene, out, "synthetic", "");
        Verify(scene, "synthetic", "");
        auto& reg = scene.GetRegistry();
        int n = 0;
        for (auto [e, nt] : reg.view<NameTag>().each())
        {
            (void)nt;
            WriteAll(out / ("synthetic_e" + std::to_string(++n) + ".json"), SceneSerializer::SerializeEntity(scene, e, ""));
        }
        // サブツリー（親）
        for (auto [e, nt] : reg.view<NameTag>().each())
            if (nt.name == "parent") WriteAll(out / "synthetic_subtree.json", SceneSerializer::SerializeSubtree(scene, e, ""));
        // 合成シーンを読み戻して再保存
        Scene back;
        const std::string snap = SceneSerializer::SaveToString(scene, "");
        SceneSerializer::LoadFromString(back, snap, "");
        WriteAll(out / "synthetic_roundtrip.v1.json", SceneSerializer::SaveToString(back, ""));
    }
    std::printf("VERIFY checks=%d failures=%d\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
