// シーン設定の V2 の欄（settingsV2。scene/SceneSettingsV2.*、表は SceneSettingsV2Fields.h）の保存・読み込み（W2-C2）。GPU 不要。
//   ・表の全欄が 1 つずつ: 保存される・読み戻せる・再保存でバイト一致・設定の指紋が変わる
//   ・既定のシーンは "settingsV2" を書かない（既存シーンの保存結果が 1 バイトも変わらない）
//   ・キーの無い旧シーンは、読み込み前の値に関わらず既定（V1）へ戻る
//   ・型違い・範囲外・非有限は欄ごとに丸める / 無視する。W1 のサイドカー（shading / shadowPcss）と共存する
//   ・shadingRevision=2 -> 保存 -> 開き直しで 2、Epic の計画の欄（epicDynamicCsm ほか）も残る
#include "renderer/Mesh.h"   // Scene のデストラクタが Mesh の完全型を要る
#include "scene/Scene.h"
#include "scene/SceneSerializer.h"
#include "scene/SceneSettingsHash.h"
#include "scene/SceneSettingsV2Fields.h"

#include <nlohmann/json.hpp>

#include <cstdio>
#include <string>
#include <type_traits>

using namespace dx12e;
using json = nlohmann::json;

namespace { int g_failures = 0, g_checks = 0; }
#define CHECK(c) do { ++g_checks; if (!(c)) { ++g_failures; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)

namespace
{
std::string Save(const Scene& s) { return SceneSerializer::SaveToStringV2(s, ""); }

// 既定と違う（かつ読み込みの丸めの範囲に入る）値へ動かす。
template <class T> void Perturb(T& v)
{
    if constexpr (std::is_same_v<T, bool>) v = !v;
    else if constexpr (std::is_integral_v<T>) v = static_cast<T>(v == 0 ? 1 : v + 1);
    else if constexpr (std::is_floating_point_v<T>) v = (v == 0.0f) ? 0.25f : v * 0.5f;
}

int g_fieldCount = 0;
const char* g_group = "";

// 1 欄ずつ（GETTER_ と g_group は下の SV2_CASES が決める）。
#define SV2_CASE_FIELD(f)                                                                       \
    {                                                                                           \
        ++g_fieldCount;                                                                         \
        Scene a;                                                                                \
        const u64 fp0 = SceneSettingsFingerprint(a);                                            \
        auto& o = a.GETTER_();                                                                  \
        Perturb(o.f);                                                                           \
        const std::string text = Save(a);                                                       \
        const json j = json::parse(text);                                                       \
        CHECK(j.contains("settingsV2") && j["settingsV2"].contains(g_group)                     \
              && j["settingsV2"][g_group].contains(#f) && j["settingsV2"][g_group].size() == 1); \
        CHECK(SceneSettingsFingerprint(a) != fp0);                                              \
        Scene b;                                                                                \
        CHECK(SceneSerializer::LoadFromString(b, text, ""));                                    \
        CHECK(b.GETTER_().f == o.f);                                                            \
        CHECK(Save(b) == text);                                                                 \
    }

#define SV2_CASES(GROUP, FIELDS)                                                                \
    {                                                                                           \
        g_group = GROUP;                                                                        \
        FIELDS(SV2_CASE_FIELD, SV2_CASE_FIELD, SV2_CASE_FIELD, SV2_CASE_FIELD, SV2_CASE_FIELD)  \
    }
}

int main()
{
    // ---- 表の全欄（1 欄ずつ） ----
#define GETTER_ GetShadingSettings
    SV2_CASES("shading", UNO_SV2_SHADING)
#undef GETTER_
#define GETTER_ GetShadowPcssSettings
    SV2_CASES("shadowPcss", UNO_SV2_SHADOWPCSS)
#undef GETTER_
#define GETTER_ GetContactShadowSettings
    SV2_CASES("contactShadow", UNO_SV2_CONTACTSHADOW)
#undef GETTER_
#define GETTER_ GetVolumetricFogSettings
    SV2_CASES("volumetricFog", UNO_SV2_VOLUMETRICFOG)
#undef GETTER_
#define GETTER_ GetSsgiSettings
    SV2_CASES("ssgi", UNO_SV2_SSGI)
#undef GETTER_
#define GETTER_ GetRtSettings
    SV2_CASES("rt", UNO_SV2_RT)
#undef GETTER_
#define GETTER_ GetTaaSettings
    SV2_CASES("taa", UNO_SV2_TAA)
#undef GETTER_
    CHECK(g_fieldCount >= 26);

    // ---- 既定のシーンは settingsV2 を書かない ----
    {
        Scene s;
        CHECK(!json::parse(Save(s)).contains("settingsV2"));
    }

    // ---- 旧シーン（キー無し）は、読み込み前の値に関わらず既定へ戻る ----
    {
        Scene plain;
        const std::string plainText = Save(plain);
        Scene s;
        s.GetShadingSettings().brdfV2 = false;
        s.GetVolumetricFogSettings().version = 2;
        s.GetContactShadowSettings().mode = 1;
        s.GetRtSettings().shadowDenoiseV2 = true;
        s.GetRtSettings().reflectionDenoiseV2 = true;
        s.GetSsgiSettings().temporalFix = true;
        s.GetShadowPcssSettings().staticCacheMode = 2;
        CHECK(SceneSerializer::LoadFromString(s, plainText, ""));
        CHECK(s.GetShadingSettings().brdfV2 && s.GetVolumetricFogSettings().version == 1 && s.GetContactShadowSettings().mode == 0);
        CHECK(!s.GetRtSettings().shadowDenoiseV2 && !s.GetRtSettings().reflectionDenoiseV2 && !s.GetSsgiSettings().temporalFix && s.GetShadowPcssSettings().staticCacheMode == 0);
        CHECK(Save(s) == plainText);
    }

    // ---- 全部同時 + W1 のサイドカーと共存（shadingRevision=2 / Epic の計画の欄） ----
    {
        Scene a;
        a.GetShadingSettings().shadingRevision = 2;
        a.GetShadingSettings().microShadowK = 0.5f;
        a.GetShadingSettings().sunDisk = false;
        auto& pc = a.GetShadowPcssSettings();
        pc.epicDynamicCsm = true; pc.gatherFilterTaps = 16; pc.staticCacheMode = 1; pc.staticCacheRes = 2048; pc.receiverPlaneBias = false;
        auto& vf = a.GetVolumetricFogSettings();
        vf.version = 2; vf.sliceCount = 96; vf.ambientMode = 2; vf.cloudShadow = true; vf.dropletDiameterUm = 12.5f; vf.localLightRadius = 3.0f; vf.spatialFilter = true; vf.particleFogMode = 2;
        auto& cs = a.GetContactShadowSettings();
        cs.mode = 1; cs.ssSamples = 90; cs.shadowContrast = 6.0f; cs.ignoreEdgePixels = false;
        a.GetRtSettings().shadowDenoiseV2 = true;
        a.GetRtSettings().reflectionDenoiseV2 = true;
        a.GetSsgiSettings().temporalFix = true;
        const std::string text = Save(a);
        Scene b;
        CHECK(SceneSerializer::LoadFromString(b, text, ""));
        CHECK(b.GetShadingSettings().shadingRevision == 2 && b.GetShadingSettings().microShadowK == 0.5f && !b.GetShadingSettings().sunDisk);
        CHECK(b.GetShadowPcssSettings().epicDynamicCsm && b.GetShadowPcssSettings().gatherFilterTaps == 16u);
        CHECK(b.GetShadowPcssSettings().staticCacheMode == 1 && b.GetShadowPcssSettings().staticCacheRes == 2048 && !b.GetShadowPcssSettings().receiverPlaneBias);
        CHECK(b.GetVolumetricFogSettings().version == 2 && b.GetVolumetricFogSettings().sliceCount == 96 && b.GetVolumetricFogSettings().dropletDiameterUm == 12.5f && b.GetVolumetricFogSettings().localLightRadius == 3.0f && b.GetVolumetricFogSettings().spatialFilter);
        CHECK(b.GetContactShadowSettings().ssSamples == 90 && b.GetContactShadowSettings().shadowContrast == 6.0f);
        CHECK(SceneSettingsFingerprint(a) == SceneSettingsFingerprint(b));
        CHECK(Save(b) == text);
        // settingsV2 を読まない古いビルドを想定: キーを消しても V1 のキーだけで開ける
        json j = json::parse(text);
        j.erase("settingsV2");
        Scene c;
        CHECK(SceneSerializer::LoadFromString(c, j.dump(), ""));
        CHECK(c.GetShadingSettings().shadingRevision == 2 && c.GetVolumetricFogSettings().version == 1);
    }

    // ---- 型違い・範囲外・非有限 ----
    {
        Scene a;
        a.GetVolumetricFogSettings().version = 2;
        json j = json::parse(Save(a));
        j["settingsV2"]["volumetricFog"]["sliceCount"]        = 100000;
        j["settingsV2"]["volumetricFog"]["ambientMode"]       = "x";      // 型違い -> 既定
        j["settingsV2"]["volumetricFog"]["dropletDiameterUm"] = 1.0e30;   // 範囲外 -> 丸め（上限 100）
        j["settingsV2"]["volumetricFog"]["cloudShadow"]       = 3;        // bool でない -> 既定
        j["settingsV2"]["volumetricFog"]["unknownKey"]        = 1;        // 未知のキーは無視
        j["settingsV2"]["contactShadow"] = json::array();                 // グループが object でない -> 既定
        j["settingsV2"]["shadowPcss"]["staticCacheRes"]       = 70000;    // u16 を超える -> 丸め
        j["settingsV2"]["shadowPcss"]["staticCacheMode"]      = -5;
        Scene b;
        CHECK(SceneSerializer::LoadFromString(b, j.dump(), ""));
        const auto& vf = b.GetVolumetricFogSettings();
        CHECK(vf.version == 2 && vf.sliceCount == 128 && vf.ambientMode == 0 && !vf.cloudShadow && vf.dropletDiameterUm == 100.0f);
        CHECK(b.GetContactShadowSettings().mode == 0);
        CHECK(b.GetShadowPcssSettings().staticCacheRes == 4096 && b.GetShadowPcssSettings().staticCacheMode == 0);
        // settingsV2 自体が object でない
        json k = json::parse(Save(a));
        k["settingsV2"] = 7;
        Scene c;
        CHECK(SceneSerializer::LoadFromString(c, k.dump(), ""));
        CHECK(c.GetVolumetricFogSettings().version == 1);
    }

    std::printf("%d checks, %d failures (%d fields)\n", g_checks, g_failures, g_fieldCount);
    return g_failures ? 1 : 0;
}
