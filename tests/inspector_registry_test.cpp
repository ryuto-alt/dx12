// インスペクターの節の表（W2-A8a。editor/InspectorSectionRegistry.h と panels/inspector/InspectorSectionList.inc）の検査。
//   ・節の id が一意、節の数が移す前と同じ（InspectorPanel.cpp の blocks 42 個 + LuaScript 1 個 = 43）
//   ・defaultOrder の並びが移す前の blocks の並びと一致（Transform = 10, MeshRenderer = 20 …）
//   ・prefs "insp.order" の保存値（id のカンマ区切り）を読んで、見出しの「上へ / 下へ」で保存した並びと同じ並びになる
//   ・draw が全節にある。並べ替えの対象外の節（LuaScript と各レーンの新しい節）は kInspectorOrderableBelow 以上
// 窓も GPU も無し（Editor をリンクするだけ。表の組み立てと純ロジックだけを呼ぶ）。
#include "editor/InspectorLogic.h"
#include "editor/InspectorSectionRegistry.h"

#include <cstdio>
#include <set>
#include <string>
#include <vector>

using namespace dx12e;

namespace
{
int g_checks = 0;
int g_failures = 0;

#define CHECK(cond, ...)                                                       \
    do {                                                                       \
        ++g_checks;                                                            \
        if (!(cond)) {                                                         \
            ++g_failures;                                                      \
            std::printf("FAIL %s:%d  %s  ", __FILE__, __LINE__, #cond);        \
            std::printf(__VA_ARGS__);                                          \
            std::printf("\n");                                                 \
        }                                                                      \
    } while (0)

// 移す前の InspectorPanel::Render の blocks.push_back の並び（W2-A8a の直前のコミットから数えた 42 個）。
const char* const kLegacyBlocks[] = {
    "Transform", "MeshRenderer", "Sprite2D", "UICanvas", "UIRect", "UIImage", "UIText", "UIButton", "UISlider",
    "UIScrollView", "UILayout", "UIToggle", "UIAnimator", "UIAnimPlayer", "SpriteAnimator", "SkeletalAnimation",
    "AnimatorController", "FootIK", "Brain", "AudioReverbZone", "VirtualGeometry", "FoliageLayer", "InstanceGroup",
    "NodeAnimationComp", "GridPlane", "Gimmick", "ParticleEmitter", "TrailRenderer", "DecalComponent", "ReflectionProbe",
    "NetworkIdentity", "NetworkTransform", "Trigger", "CameraComponent", "RigidBody", "BoxCollider", "SphereCollider",
    "CapsuleCollider", "CharacterController", "MeshCollider", "ConvexHullCollider", "Material",
};
constexpr size_t kLegacyCount = sizeof(kLegacyBlocks) / sizeof(kLegacyBlocks[0]);

void TestTable()
{
    const auto secs = InspectorSections();
    CHECK(kLegacyCount == 42, "移す前の blocks は 42 個");

    std::set<std::string> ids;
    for (const InspectorSectionDesc& s : secs)
    {
        CHECK(s.id && s.id[0], "id が空");
        CHECK(s.draw != nullptr, "%s: draw が無い", s.id ? s.id : "?");
        CHECK(ids.insert(s.id ? s.id : "").second, "id が重複: %s", s.id ? s.id : "?");
    }

    // 移す前の 42 + LuaScript。他レーンが足した節（defaultOrder 1000 以降）は数えない。
    size_t legacy = 0;
    for (const InspectorSectionDesc& s : secs)
        if (s.defaultOrder < 1000) ++legacy;
    CHECK(legacy == kLegacyCount + 1, "既存の節の数 %zu（期待 %zu）", legacy, kLegacyCount + 1);

    // defaultOrder の並び = 移す前の blocks の並び（10 刻み）。
    CHECK(secs.size() >= kLegacyCount, "節が足りない");
    for (size_t i = 0; i < kLegacyCount && i < secs.size(); ++i)
    {
        CHECK(std::string(secs[i].id) == kLegacyBlocks[i], "%zu 番目: %s（期待 %s）", i, secs[i].id, kLegacyBlocks[i]);
        CHECK(secs[i].defaultOrder == static_cast<i32>((i + 1) * 10), "%s の defaultOrder = %d", secs[i].id, secs[i].defaultOrder);
        CHECK(secs[i].defaultOrder < insp::kInspectorOrderableBelow, "%s は並べ替えの対象", secs[i].id);
    }
    // 昇順
    for (size_t i = 1; i < secs.size(); ++i)
        CHECK(secs[i - 1].defaultOrder <= secs[i].defaultOrder, "defaultOrder が昇順でない: %s", secs[i].id);
    // LuaScript は並べ替えの対象外で、並べ替えの節の直後
    CHECK(secs.size() > kLegacyCount && std::string(secs[kLegacyCount].id) == "LuaScript", "LuaScript が 43 番目");
    if (secs.size() > kLegacyCount)
    {
        CHECK(secs[kLegacyCount].defaultOrder >= insp::kInspectorOrderableBelow && secs[kLegacyCount].defaultOrder < 1000, "LuaScript の番号は 900 台");
        CHECK(secs[kLegacyCount].applies != nullptr, "LuaScript は単独選択のときだけ出す条件を持つ");
    }
    // 他レーンの新しい節は 1000 以降
    for (size_t i = kLegacyCount + 1; i < secs.size(); ++i)
        CHECK(secs[i].defaultOrder >= 1000, "%s: 新しい節の番号は 1000 以降", secs[i].id);
}

std::vector<std::string> Apply(const std::vector<std::string>& user)
{
    const auto secs = InspectorSections();
    std::vector<std::string> keys;
    for (const InspectorSectionDesc& s : secs)
        if (s.defaultOrder < insp::kInspectorOrderableBelow) keys.push_back(s.id);
    const std::vector<size_t> ord = insp::EffectiveOrder(keys.size(), [&](size_t i) { return keys[i].c_str(); }, user);
    std::vector<std::string> out;
    for (size_t i : ord) out.push_back(keys[i]);
    return out;
}

void TestSavedOrder()
{
    // 保存値なし = 移す前の既定の並び
    const std::vector<std::string> def = Apply({});
    CHECK(def.size() == kLegacyCount, "既定の並びの数");
    for (size_t i = 0; i < def.size() && i < kLegacyCount; ++i) CHECK(def[i] == kLegacyBlocks[i], "既定 %zu: %s", i, def[i].c_str());

    // 全節を逆順に保存した値を読むと、その並びになる
    std::vector<std::string> rev(kLegacyBlocks, kLegacyBlocks + kLegacyCount);
    std::vector<std::string> r2(rev.rbegin(), rev.rend());
    CHECK(Apply(insp::SplitList(insp::JoinList(r2))) == r2, "全節の逆順の保存値");

    // 一部だけ載っている保存値（古いバージョンが書いた / 新しい節が増えた後）: 載っている節が先、残りは既定の並びのまま
    const std::vector<std::string> part = insp::SplitList("Material,Transform,NoSuchSection");
    const std::vector<std::string> got = Apply(part);
    CHECK(got.size() == kLegacyCount, "一部の保存値でも節は欠けない");
    CHECK(got.size() > 2 && got[0] == "Material" && got[1] == "Transform", "載っている節が先");
    std::vector<std::string> rest;
    for (size_t i = 2; i < got.size(); ++i) rest.push_back(got[i]);
    std::vector<std::string> expect;
    for (const char* k : kLegacyBlocks)
        if (std::string(k) != "Material" && std::string(k) != "Transform") expect.push_back(k);
    CHECK(rest == expect, "載っていない節は既定の並びのまま");
}
} // namespace

int main()
{
    TestTable();
    TestSavedOrder();
    std::printf("inspector_registry_test: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
