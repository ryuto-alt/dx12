// 全部品のラウンドトリップ（安全網 R1）。
//
// なに:
//   ・A. 部品の宣言（src/ecs の struct）が、保存の実装（SceneSerializer など）のどこにも出てこないものを名指しする。
//        「保存されない部品」を足したときに、ここで気づく（意図したものは kNotPersisted へ理由つきで足す）。
//   ・B. entt::meta に登録された全部品について、既定値でない値を入れて保存 → 読み → 再保存して一致すること、
//        および「1 フィールドだけ変えると保存結果が変わる」こと（黙って保存されないフィールドが無いこと）。
//   ・C. 手書きの保存経路の部品（Tag / Gimmick / AudioSource / ParticleEmitter / Trigger / LuaScript / MeshRenderer ほか）と、
//        ComponentSerializerList.inc の部品（vfx / physicalCamera / sphereSubdiv / sunDisk / areaLight）の往復。
//   ・D. リポジトリのシーン（引数で渡すフォルダ）を「読んで保存 → もう一度読んで保存」し、バイト一致すること。
//
// 実行: ComponentCoverageTests <リポジトリのルート> [シーンのフォルダ ...]
//       GPU / D3D12 デバイスは要らない。失敗があれば終了コード 1。
#include "scene/Scene.h"
#include "scene/SceneSerializer.h"
#include "scene/Entity.h"
#include "scene/ComponentSerializerRegistry.h"
#include "ecs/Components.h"
#include "ecs/ComponentMeta.h"
// Components.h の傘に入っていない部品（ComponentSerializerList.inc 側）
#include "ecs/components/AreaLight.h"
#include "ecs/components/PhysicalCamera.h"
#include "ecs/components/SphereSubdiv.h"
#include "ecs/components/SunDisk.h"
#include "ecs/components/VfxComponent.h"
#include "renderer/Mesh.h"
#include "scene/MissingModel.h"

#include <entt/entt.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

using namespace dx12e;
namespace fs = std::filesystem;
using json = nlohmann::json;

namespace
{
int g_checks = 0;
int g_failures = 0;

void Fail(const std::string& what)
{
    ++g_failures;
    std::printf("FAIL %s\n", what.c_str());
}
void Check(bool ok, const std::string& what)
{
    ++g_checks;
    if (!ok) Fail(what);
}

std::string ReadAll(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

// ───────────── A. 宣言と保存の実装の突き合わせ ─────────────
// 保存の実装に名前が出てこない struct のうち、意図して保存しないもの。理由を書く。
const std::set<std::string> kNotPersisted = {
    "AnimGraphRuntimeState",  // ステートマシンの実行時状態
    "UITweenState",           // UI の補間の実行時状態
    "Material",               // 部品ではなくアセット（.dxmat）の型
    "PhysicalCameraProp",     // 物理カメラの欄の表（保存は PhysicalCameraSerializer.cpp が欄ごとに書く）
    "SkeletalAnimation",      // モデル読み込みで作る実行時の状態（スケルトン / アニメータ）。モデルのパスから作り直す
    "NodeAnimationComp",      // 同上（ノードアニメの実行時の状態）
    "UiTween",                // Lua scene:tweenUi() の実行状態（コメントに「非シリアライズ」と明記）
};

std::set<std::string> ScanStructNames(const fs::path& root)
{
    std::set<std::string> names;
    std::vector<fs::path> files;
    for (const auto& de : fs::directory_iterator(root / "src/ecs/components"))
        if (de.path().extension() == ".h") files.push_back(de.path());
    files.push_back(root / "src/ecs/Components.h");
    for (const fs::path& f : files)
    {
        std::istringstream in(ReadAll(f));
        std::string line;
        while (std::getline(in, line))
        {
            const size_t a = line.find_first_not_of(" \t");
            if (a == std::string::npos || line.compare(a, 7, "struct ") != 0) continue;
            size_t b = a + 7;
            size_t e = b;
            while (e < line.size() && (std::isalnum(static_cast<unsigned char>(line[e])) || line[e] == '_')) ++e;
            if (e == b) continue;
            // 前方宣言 "struct X;" は除く
            const size_t after = line.find_first_not_of(" \t", e);
            if (after != std::string::npos && line[after] == ';') continue;
            names.insert(line.substr(b, e - b));
        }
    }
    return names;
}

bool HasWord(const std::string& text, const std::string& w)
{
    size_t pos = 0;
    auto isId = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };
    while ((pos = text.find(w, pos)) != std::string::npos)
    {
        const bool l = pos == 0 || !isId(text[pos - 1]);
        const bool r = pos + w.size() >= text.size() || !isId(text[pos + w.size()]);
        if (l && r) return true;
        pos += w.size();
    }
    return false;
}

void CheckDeclaredStructsArePersisted(const fs::path& root)
{
    std::string impl;
    for (const char* rel : { "src/scene/SceneSerializer.cpp", "src/ecs/ComponentMeta.cpp", "src/scene/SceneFormatV2.cpp",
                             "src/scene/InstanceGroupIO.cpp" })
        impl += ReadAll(root / rel);
    for (const auto& de : fs::directory_iterator(root / "src/scene"))
    {
        const std::string n = de.path().filename().string();
        if (n.size() > 14 && n.compare(n.size() - 14, 14, "Serializer.cpp") == 0) impl += ReadAll(de.path());
    }
    Check(impl.size() > 10000, "A: 保存の実装のソースが読めない（リポジトリのルートを確認）");
    for (const std::string& name : ScanStructNames(root))
    {
        if (kNotPersisted.count(name)) continue;
        Check(HasWord(impl, name), "A: 部品 " + name + " が保存の実装のどこにも出てこない（保存されない部品？ 意図したものは kNotPersisted へ）");
    }
}

// ───────────── B. 反射された部品の全フィールド ─────────────
// field を非既定の値にする。cand 番目の候補（0 から）。入れられたら true。
bool SetCandidate(entt::meta_any& handle, const entt::meta_data& data, int cand)
{
    const auto t = data.type();
    const float f = 0.4375f + 0.125f * static_cast<float>(cand);
    if (t == entt::resolve<float>())                  return data.set(handle, f);
    if (t == entt::resolve<int>())                    return data.set(handle, 3 + cand);
    if (t == entt::resolve<unsigned int>())           return data.set(handle, static_cast<unsigned int>(3 + cand));
    if (t == entt::resolve<bool>())
    {
        entt::meta_any cur = data.get(handle);
        const bool* b = cur.try_cast<bool>();
        return cand == 0 && b ? data.set(handle, !*b) : false;
    }
    if (t == entt::resolve<std::string>())            return data.set(handle, std::string("v") + std::to_string(cand));
    if (t == entt::resolve<DirectX::XMFLOAT2>())      return data.set(handle, DirectX::XMFLOAT2{f, f + 1.0f});
    if (t == entt::resolve<DirectX::XMFLOAT3>())      return data.set(handle, DirectX::XMFLOAT3{f, f + 1.0f, f + 2.0f});
    if (t == entt::resolve<DirectX::XMFLOAT4>())      return data.set(handle, DirectX::XMFLOAT4{f, f + 1.0f, f + 2.0f, f + 3.0f});
    if (t.is_enum())
    {
        entt::meta_any v{cand};
        return v.allow_cast(t) && data.set(handle, v);
    }
    return false;
}

constexpr int kCandidates = 4;

std::string EntityJson(Scene& s, entt::entity e) { return SceneSerializer::SerializeEntity(s, e, ""); }

entt::entity NewEntity(Scene& s)
{
    auto& reg = s.GetRegistry();
    const entt::entity e = reg.create();
    reg.emplace<NameTag>(e, NameTag{"e"});
    reg.emplace<Transform>(e, Transform{});
    return e;
}

// 既知の「保存されない / 条件つきで保存されるフィールド」。"型.フィールド"。理由を書く。
// （初回の実行で出たものを精査して足す。新しく出たものはテストが落ちる）
const std::set<std::string> kKnownUnsavedFields = {
};

std::vector<std::string> g_reflectedNames;

template <typename T>
void CheckReflected(const char* name)
{
    g_reflectedNames.push_back(name);
    Scene s;
    auto& reg = s.GetRegistry();
    const entt::entity e = NewEntity(s);
    reg.emplace<T>(e);
    const json base = json::parse(EntityJson(s, e));

    // 各フィールドを 1 つだけ変える → 保存結果が変わること
    // （meta からはフィールド名の文字列が取れないので、ComponentMeta.cpp の登録順の番号（1 始まり）で名指しする）
    int fieldCount = 0;
    for (auto&& [id, data] : entt::resolve<T>().data())
    {
        (void)id;
        ++fieldCount;
        bool changed = false;
        for (int cand = 0; cand < kCandidates && !changed; ++cand)
        {
            T c{};
            entt::meta_any handle = entt::forward_as_meta(c);
            if (!SetCandidate(handle, data, cand)) continue;
            reg.emplace_or_replace<T>(e, c);
            if (json::parse(EntityJson(s, e)) != base) changed = true;
        }
        if (!changed)
        {
            const std::string k = std::string(name) + "#" + std::to_string(fieldCount);
            if (!kKnownUnsavedFields.count(k))
                Fail(std::string("B: ") + name + " の " + std::to_string(fieldCount) + " 番目のフィールドを変えても保存結果が変わらない（保存されない？ 条件つき？）");
        }
    }
    reg.emplace_or_replace<T>(e);

    // 全フィールドを非既定にして往復
    T full{};
    {
        entt::meta_any handle = entt::forward_as_meta(full);
        for (auto&& [id, data] : entt::resolve<T>().data())
        {
            (void)id;
            for (int cand = 0; cand < kCandidates; ++cand)
            {
                if (!SetCandidate(handle, data, cand)) continue;
                break;
            }
        }
    }
    reg.emplace_or_replace<T>(e, full);
    const std::string j1 = EntityJson(s, e);
    Scene d;
    const entt::entity e2 = SceneSerializer::InstantiateEntity(d, j1, "");
    Check(e2 != entt::null, std::string("B: ") + name + " を含むエンティティを読めない");
    if (e2 == entt::null) return;
    Check(d.GetRegistry().all_of<T>(e2), std::string("B: ") + name + " が往復で消えた");
    Check(json::parse(EntityJson(d, e2)) == json::parse(j1), std::string("B: ") + name + " の再保存が一致しない");
    Check(json::parse(j1) != base, std::string("B: ") + name + " の非既定値が保存に現れない");
}

void CheckAllReflected()
{
    RegisterCoreComponentMeta();
#define R(T) CheckReflected<T>(#T);
    R(PointLight) R(DirectionalLight) R(SpotLight) R(RigidBody) R(BoxCollider) R(SphereCollider) R(CapsuleCollider)
    R(MeshCollider) R(CharacterController) R(Sprite2D) R(TrailRenderer) R(DecalComponent) R(ReflectionProbe)
    R(NetworkIdentity) R(NetworkTransform) R(UICanvas) R(UIRect) R(UIImage) R(UIText) R(UIButton) R(UISlider)
    R(UIToggle) R(UIScrollView) R(UILayout) R(UIAnimator) R(UIAnimPlayer) R(SpriteAnimator) R(AnimatorController)
    R(FootIK) R(Brain) R(AudioReverbZone) R(VirtualGeometry) R(FoliageLayer) R(WaterBody) R(PrefabLink)
    R(CameraComponent) R(CameraRenderTarget)
#undef R
    // meta に登録されているのに、上の一覧に無い型（点検から漏れる部品）を名指しする
    // 名前は型情報（"struct dx12e::PointLight"）から取る。
    std::set<std::string> known(g_reflectedNames.begin(), g_reflectedNames.end());
    for (const char* n : {
             "NameTag", "Transform",              // 値の型（Vec3 = XMFLOAT3 も同じ）。保存は手書き経路の必須部品
             "Tag", "AudioSource",                 // 手書きの保存経路（CheckHandWritten で往復を見る）
             "Terrain", "SculptMesh" })            // 生成にデバイスが要る（このテストは GPU なし）。保存は .hf / .smsh を含む別経路
        known.insert(n);
    for (auto&& [id, type] : entt::resolve())
    {
        (void)id;
        // float / std::string などの組み込み型も resolve に現れるので、フィールドを持つ型だけを見る
        if (type.data().begin() == type.data().end()) continue;
        std::string n(type.info().name());
        const size_t p = n.rfind("::");
        if (p != std::string::npos) n = n.substr(p + 2);
        if (n == "XMFLOAT3") continue;   // Vec3
        Check(known.count(n) != 0, "B: meta に登録された型 " + n + " が CheckAllReflected の一覧に無い。足すこと");
    }
}

// ───────────── C. 手書き経路と .inc の部品 ─────────────
// build で部品を盛って往復。present で復元後の存在を確かめる。
// keepGuid: EntityGuid のように、複製では振り直される部品を「同じエンティティの復元」として読む。
// altPresent: 復元後に T の代わりに別の印（例: MeshRenderer は、モデルが読めないと MissingModel になる）で存在を確かめる。
template <typename T, typename Build>
void CheckHand(const char* name, Build build, bool keepGuid = false, bool (*altPresent)(entt::registry&, entt::entity) = nullptr)
{
    Scene s;
    auto& reg = s.GetRegistry();
    const entt::entity bare = NewEntity(s);
    const json base = json::parse(EntityJson(s, bare));
    const entt::entity e = NewEntity(s);
    build(reg, e);
    const std::string j1 = EntityJson(s, e);
    Check(json::parse(j1) != base, std::string("C: ") + name + " の値が保存に現れない");
    Scene d;
    const entt::entity e2 = SceneSerializer::InstantiateEntity(d, j1, "", keepGuid);
    Check(e2 != entt::null, std::string("C: ") + name + " を含むエンティティを読めない");
    if (e2 == entt::null) return;
    const bool present = altPresent ? altPresent(d.GetRegistry(), e2) : d.GetRegistry().all_of<T>(e2);
    Check(present, std::string("C: ") + name + " が往復で消えた");
    // 別の印で見る部品は、読み直しで形が変わる（MissingModel）ので再保存の一致は見ない
    if (!altPresent) Check(json::parse(EntityJson(d, e2)) == json::parse(j1), std::string("C: ") + name + " の再保存が一致しない");
}

void CheckHandWritten()
{
    CheckHand<Tag>("Tag", [](entt::registry& r, entt::entity e) { Tag t; t.tags = {"a", "b"}; r.emplace<Tag>(e, t); });
    CheckHand<EditorHidden>("EditorHidden", [](entt::registry& r, entt::entity e) { r.emplace<EditorHidden>(e); });
    CheckHand<EditorLocked>("EditorLocked", [](entt::registry& r, entt::entity e) { r.emplace<EditorLocked>(e); });
    CheckHand<EditorFolder>("EditorFolder", [](entt::registry& r, entt::entity e) { r.emplace<EditorFolder>(e); });
    CheckHand<EntityDisabled>("EntityDisabled", [](entt::registry& r, entt::entity e) { r.emplace<EntityDisabled>(e); });
    CheckHand<DataComponent>("DataComponent", [](entt::registry& r, entt::entity e) {
        DataComponent dc; DataValue n; n.type = DataValue::Type::Number; n.num = 12.5; dc.values["n"] = n;
        DataValue s; s.type = DataValue::Type::String; s.str = "hello"; dc.values["s"] = s;
        r.emplace<DataComponent>(e, dc); });
    CheckHand<Gimmick>("Gimmick", [](entt::registry& r, entt::entity e) {
        Gimmick g; g.kind = 2; g.period = 3.5f; g.phase = 0.25f; g.amplitude = 1.1f; g.threshold = 0.7f; g.solid = false; g.deadly = true;
        r.emplace<Gimmick>(e, g); });
    CheckHand<AudioSource>("AudioSource", [](entt::registry& r, entt::entity e) {
        AudioSource a; a.clipPath = "audio/x.wav"; a.volume = 0.8f; a.loop = true; a.spatial = false; a.playOnStart = false;
        a.minDistance = 2.0f; a.maxDistance = 44.0f; a.bus = "music"; a.priority = 7;
        r.emplace<AudioSource>(e, a); });
    {
        // ConvexHullCollider は印（convexHullCollider）だけ保存し、頂点は読み込み時にメッシュから作る（MeshRenderer が要る）。
        // メッシュ無しでは復元できないので、保存側だけ確かめる。
        Scene s;
        const entt::entity e = NewEntity(s);
        s.GetRegistry().emplace<ConvexHullCollider>(e);
        Check(json::parse(EntityJson(s, e)).contains("convexHullCollider"), "C: ConvexHullCollider が保存されない");
    }
    CheckHand<ParticleEmitter>("ParticleEmitter", [](entt::registry& r, entt::entity e) {
        ParticleEmitter pe; ParticleLayer a; a.name = "flame"; a.kind = 1; a.rate = 12.5f; a.speed = 9.75f; a.light = true; a.gpu = true;
        a.texturePath = "tex/p.png"; pe.layers = {a};
        r.emplace<ParticleEmitter>(e, pe); });
    CheckHand<Trigger>("Trigger", [](entt::registry& r, entt::entity e) {
        Trigger t; t.shape = 1; t.radius = 2.5f; t.filter = "target"; t.once = true;
        TriggerAction a; a.when = 1; a.type = 2; a.str = "go"; a.num = 4.5; t.actions = {a};
        r.emplace<Trigger>(e, t); });
    CheckHand<LuaScript>("LuaScript", [](entt::registry& r, entt::entity e) {
        LuaScript l; l.scriptPath = "scripts/a.lua"; l.enabled = false;
        ScriptProp p; p.name = "f"; p.type = ScriptPropType::Float; p.num = 1.5; l.props = {p};
        r.emplace<LuaScript>(e, l); });
    CheckHand<MeshRenderer>("MeshRenderer", [](entt::registry& r, entt::entity e) {
        MeshRenderer m; m.modelPath = "models/a.glb"; m.opacity = 0.8f; m.castShadows = false;
        m.hasColorTint = true; m.colorTint = {0.25f, 0.5f, 0.75f, 1.0f}; m.uvScaleU = 2.0f;
        m.materialAsset = {"m/a.dxmat"};
        r.emplace<MeshRenderer>(e, std::move(m)); }, false,
        // モデルが読めないと MissingModel（描画キーの保持）になる
        [](entt::registry& r, entt::entity e) { return r.all_of<MeshRenderer>(e) || r.all_of<MissingModel>(e); });
    CheckHand<EntityGuid>("EntityGuid", [](entt::registry& r, entt::entity e) { r.emplace<EntityGuid>(e, EntityGuid{0x1234abcd5678ef01ull}); }, true);

    // ComponentSerializerList.inc の部品
    CheckHand<VfxComponent>("VfxComponent", [](entt::registry& r, entt::entity e) {
        VfxComponent v; v.asset = "vfx/a.uvfx"; v.autoplay = false; v.timeScale = 2.0f; v.seed = 9; v.lights = true; v.screen = true; r.emplace<VfxComponent>(e, v); });
    CheckHand<PhysicalCameraComponent>("PhysicalCameraComponent", [](entt::registry& r, entt::entity e) {
        PhysicalCameraComponent p; p.enabled = true; p.focalMm = 85.0f; p.fStop = 2.0f; p.iso = 400.0f; r.emplace<PhysicalCameraComponent>(e, p); });
    CheckHand<SphereSubdiv>("SphereSubdiv", [](entt::registry& r, entt::entity e) {
        SphereSubdiv s; s.slices = 24; s.stacks = 12; r.emplace<SphereSubdiv>(e, s); });
    CheckHand<SunDisk>("SunDisk", [](entt::registry& r, entt::entity e) {
        SunDisk s; s.angularDiameterDeg = 1.5f; s.linkPenumbra = false; r.emplace<SunDisk>(e, s); });
    CheckHand<AreaLight>("AreaLight", [](entt::registry& r, entt::entity e) {
        AreaLight a; a.shape = AreaLightShape::Disk; a.intensity = 9.0f; a.width = 2.0f; a.twoSided = true; r.emplace<AreaLight>(e, a); });

    // .inc の登録が上の点検と食い違っていないか（足したのに点検へ足し忘れ）
    const std::set<std::string> covered = { "vfx", "physicalCamera", "sphereSubdiv", "sunDisk", "areaLight" };
    for (const ComponentSerializer& cs : ComponentSerializers())
        Check(covered.count(cs.typeName) != 0, std::string("C: ComponentSerializerList.inc の部品 ") + cs.typeName + " が CheckHandWritten に無い。足すこと");
}

// ───────────── D. シーンの読んで保存 ─────────────
void CheckSceneResave(const fs::path& dir)
{
    int n = 0, same = 0;
    for (const auto& de : fs::recursive_directory_iterator(dir))
    {
        if (!de.is_regular_file() || de.path().extension() != ".json") continue;
        const std::string text = ReadAll(de.path());
        json j = json::parse(text, nullptr, false);
        if (j.is_discarded() || !j.is_object() || !j.contains("entities") || !j["entities"].is_array()) continue;
        // デバイスが要る生成物（Spawn が要るもの）は外す
        for (auto& ej : j["entities"])
            if (ej.is_object())
                for (const char* k : { "primitive", "primitiveSize", "primitiveSubdiv", "gridPlane", "terrain", "sculpt" }) ej.erase(k);
        const fs::path assetsDir = de.path().parent_path().parent_path();
        const std::string assets = assetsDir.generic_string() + "/";
        const fs::path tmp = fs::temp_directory_path() / ("cov_" + std::to_string(n) + ".json");
        { std::ofstream o(tmp, std::ios::binary); o << j.dump(); }
        Scene a;
        const bool ok = SceneSerializer::Load(a, tmp.string(), assets);
        fs::remove(tmp);
        if (!ok) { std::printf("skip (load failed): %s\n", de.path().string().c_str()); continue; }
        ++n;
        const std::string s1 = SceneSerializer::SaveToString(a, assets);
        Scene b;
        if (!SceneSerializer::LoadFromString(b, s1, assets)) { Fail("D: 再読み込みできない " + de.path().string()); continue; }
        const std::string s2 = SceneSerializer::SaveToString(b, assets);
        Check(s1 == s2, "D: 読んで保存 → 読んで保存でバイトが変わる " + de.path().string());
        if (s1 == text) ++same;
    }
    std::printf("D: %s … %d 本（元ファイルと 1 回目の保存がバイト一致: %d 本）\n", dir.string().c_str(), n, same);
}
} // namespace

int main(int argc, char** argv)
{
    if (argc < 2) { std::printf("usage: ComponentCoverageTests <repoRoot> [sceneDir ...]\n"); return 2; }
    const fs::path root = argv[1];
    CheckDeclaredStructsArePersisted(root);
    CheckAllReflected();
    CheckHandWritten();
    for (int i = 2; i < argc; ++i) CheckSceneResave(argv[i]);
    std::printf("ComponentCoverageTests: checks=%d failures=%d\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
