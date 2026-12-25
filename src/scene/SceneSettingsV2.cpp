// シーン設定の V2 の欄の保存・読み込み（W2-C2）。表は SceneSettingsV2Fields.h。
#include "scene/SceneSettingsV2.h"

#include "scene/Scene.h"
#include "renderer/UpscalerMath.h"
#include "scene/SceneSettingsV2Fields.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <type_traits>

namespace dx12e
{
using json = nlohmann::json;

namespace
{
// ---- 保存: 既定と違う欄だけ（表の B / F / I / S は同じ書き方、V は XMFLOAT3）----
#define UNO_SV2_S_SCALAR(f) if (uno_o.f != uno_d.f) uno_j[#f] = uno_o.f;
#define UNO_SV2_S_VEC(f) if (uno_o.f.x != uno_d.f.x || uno_o.f.y != uno_d.f.y || uno_o.f.z != uno_d.f.z) \
                             uno_j[#f] = json::array({uno_o.f.x, uno_o.f.y, uno_o.f.z});
#define UNO_SV2_SAVE(FIELDS, OBJ, DEF, J)                                                             \
    {                                                                                                 \
        const auto& uno_o = (OBJ); const auto& uno_d = (DEF); json& uno_j = (J);                      \
        (void)uno_o; (void)uno_d; (void)uno_j;                                                        \
        FIELDS(UNO_SV2_S_SCALAR, UNO_SV2_S_SCALAR, UNO_SV2_S_SCALAR, UNO_SV2_S_VEC, UNO_SV2_S_SCALAR) \
    }

// ---- 読み込み: 欄ごとに「既定へ戻す → キーがあって型が合えば入れる」（非有限・型違いは既定のまま）----
template <class T>
void ReadField(const json& j, const char* key, T& dst)
{
    const auto it = j.find(key);
    if (it == j.end()) return;
    if constexpr (std::is_same_v<T, bool>)
    {
        if (it->is_boolean()) dst = it->get<bool>();
    }
    else if constexpr (std::is_integral_v<T>)
    {
        if (it->is_number_integer())
        {
            const long long v = it->get<long long>();
            constexpr long long lo = static_cast<long long>(std::numeric_limits<T>::min());
            constexpr long long hi = static_cast<long long>(std::numeric_limits<T>::max());
            dst = static_cast<T>(std::clamp(v, lo, hi));
        }
        else if (it->is_number_unsigned())
        {
            const unsigned long long v = it->get<unsigned long long>();
            constexpr unsigned long long hi = static_cast<unsigned long long>(std::numeric_limits<T>::max());
            dst = static_cast<T>(std::min(v, hi));
        }
    }
    else if constexpr (std::is_floating_point_v<T>)
    {
        if (it->is_number())
        {
            const double v = it->get<double>();
            if (std::isfinite(v) && std::fabs(v) <= static_cast<double>(std::numeric_limits<float>::max())) dst = static_cast<T>(v);
        }
    }
    else if constexpr (std::is_same_v<T, std::string>)
    {
        if (it->is_string()) dst = it->get<std::string>();
    }
    else   // XMFLOAT3
    {
        if (it->is_array() && it->size() == 3 && (*it)[0].is_number() && (*it)[1].is_number() && (*it)[2].is_number())
        {
            const float x = (*it)[0].get<float>(), y = (*it)[1].get<float>(), z = (*it)[2].get<float>();
            if (std::isfinite(x) && std::isfinite(y) && std::isfinite(z)) { dst.x = x; dst.y = y; dst.z = z; }
        }
    }
}
#define UNO_SV2_L_ANY(f) uno_o.f = uno_d.f; ReadField(uno_j, #f, uno_o.f);
#define UNO_SV2_LOAD(FIELDS, OBJ, DEF, J)                                                             \
    {                                                                                                 \
        auto& uno_o = (OBJ); const auto& uno_d = (DEF); const json& uno_j = (J);                      \
        (void)uno_o; (void)uno_d; (void)uno_j;                                                        \
        FIELDS(UNO_SV2_L_ANY, UNO_SV2_L_ANY, UNO_SV2_L_ANY, UNO_SV2_L_ANY, UNO_SV2_L_ANY)             \
    }

const json& GroupIn(const json& settings, const char* group)
{
    static const json kEmpty = json::object();
    const auto it = settings.find(group);
    return (it != settings.end() && it->is_object()) ? *it : kEmpty;
}

float ClampF(float v, float lo, float hi, float def) { return std::isfinite(v) ? std::clamp(v, lo, hi) : def; }

// ---- 範囲の丸め（読み込みの後。範囲は既定の値を含む）----
void SanitizeShading(ShadingSettings& sh)
{
    sh.areaLightsMode = std::min<u8>(sh.areaLightsMode, 1);
    sh.maxLtcLights   = std::min<u8>(sh.maxLtcLights, 64);   // 0 = 既定 16
}
void SanitizeShadowPcss(ShadowPcssSettings& pc)
{
    pc.staticCacheMode = std::min<u8>(pc.staticCacheMode, 2);
    pc.staticCacheRes  = static_cast<u16>(std::clamp<int>(pc.staticCacheRes, 256, 4096));
}
void SanitizeContactShadow(ContactShadowSettings& cs)
{
    const ContactShadowSettings d{};
    cs.mode              = std::clamp(cs.mode, 0, 1);
    cs.ssSamples         = std::clamp(cs.ssSamples, 8, 256);
    cs.surfaceThickness  = ClampF(cs.surfaceThickness,  0.0001f, 0.5f,  d.surfaceThickness);
    cs.bilinearThreshold = ClampF(cs.bilinearThreshold, 0.0f,    1.0f,  d.bilinearThreshold);
    cs.shadowContrast    = ClampF(cs.shadowContrast,    0.0f,    32.0f, d.shadowContrast);
}
void SanitizeFog(VolumetricFogSettings& vf)
{
    const VolumetricFogSettings d{};
    vf.version           = std::clamp(vf.version, 1, 2);
    vf.sliceCount        = std::clamp(vf.sliceCount, 8, 128);
    vf.ambientMode       = std::clamp(vf.ambientMode, 0, 2);
    vf.particleFogMode   = std::min<u8>(vf.particleFogMode, 3);
    vf.dropletDiameterUm = ClampF(vf.dropletDiameterUm, 1.0f, 100.0f, d.dropletDiameterUm);
    vf.localLightRadius  = ClampF(vf.localLightRadius, 0.05f, 20.0f, d.localLightRadius);
}
void SanitizeSsgi(SsgiSettings& s)
{
    const SsgiSettings d{};
    s.algorithm      = std::clamp(s.algorithm, 0, 1);
    s.sliceCount     = std::clamp(s.sliceCount, 1, 4);
    s.sliceSteps     = std::clamp(s.sliceSteps, 4, 32);
    s.thicknessNear  = ClampF(s.thicknessNear, 0.0f, 2.0f, d.thicknessNear);
    s.thicknessScale = ClampF(s.thicknessScale, 0.0f, 0.2f, d.thicknessScale);
    s.lvbIntensity   = ClampF(s.lvbIntensity, 0.0f, 4.0f, d.lvbIntensity);
}
} // namespace

void SaveSceneSettingsV2(const Scene& scene, json& root)
{
    json all = json::object();

#define UNO_SV2_SAVE_GROUP(NAME, FIELDS, TYPE, GETTER)                            \
    {                                                                             \
        static const TYPE kDef{};                                                 \
        json g = json::object();                                                  \
        UNO_SV2_SAVE(FIELDS, scene.GETTER(), kDef, g)                             \
        if (!g.empty()) all[NAME] = std::move(g);                                 \
    }
    UNO_SV2_SAVE_GROUP("shading",       UNO_SV2_SHADING,       ShadingSettings,       GetShadingSettings)
    UNO_SV2_SAVE_GROUP("shadowPcss",    UNO_SV2_SHADOWPCSS,    ShadowPcssSettings,    GetShadowPcssSettings)
    UNO_SV2_SAVE_GROUP("contactShadow", UNO_SV2_CONTACTSHADOW, ContactShadowSettings, GetContactShadowSettings)
    UNO_SV2_SAVE_GROUP("volumetricFog", UNO_SV2_VOLUMETRICFOG, VolumetricFogSettings, GetVolumetricFogSettings)
    UNO_SV2_SAVE_GROUP("ssgi",          UNO_SV2_SSGI,          SsgiSettings,          GetSsgiSettings)
    UNO_SV2_SAVE_GROUP("rt",            UNO_SV2_RT,            RtSettings,            GetRtSettings)
    UNO_SV2_SAVE_GROUP("taa",           UNO_SV2_TAA,           TaaSettings,           GetTaaSettings)
#undef UNO_SV2_SAVE_GROUP

    // ==== lane-B:taaSave begin ====
    // BD: "taa.upscalerV2"（"taau"）のような表に載らない文字列の保存はここ（既定と同じなら書かない）。
    // W2-BD-B7: TAAU は SceneSerializer の taa.upscaler には "taa" として落ちる（古いビルドは TAA のまま開く）。TAAU のときだけここへ "taau"。
    if (scene.GetTaaSettings().upscaler == static_cast<int>(upscale::Kind::Taau))
    {
        json& g = all["taa"];
        if (!g.is_object()) g = json::object();
        g["upscalerV2"] = "taau";
    }
    // ==== lane-B:taaSave end ====

    if (!all.empty()) root["settingsV2"] = std::move(all);
}

void LoadSceneSettingsV2(Scene& scene, const json& root)
{
    static const json kEmpty = json::object();
    const json& all = (root.is_object() && root.contains("settingsV2") && root["settingsV2"].is_object()) ? root["settingsV2"] : kEmpty;

#define UNO_SV2_LOAD_GROUP(NAME, FIELDS, TYPE, GETTER, SANITIZE)                  \
    {                                                                             \
        static const TYPE kDef{};                                                 \
        TYPE& obj = scene.GETTER();                                               \
        UNO_SV2_LOAD(FIELDS, obj, kDef, GroupIn(all, NAME))                       \
        SANITIZE;                                                                 \
    }
    UNO_SV2_LOAD_GROUP("shading",       UNO_SV2_SHADING,       ShadingSettings,       GetShadingSettings,       SanitizeShading(obj))
    UNO_SV2_LOAD_GROUP("shadowPcss",    UNO_SV2_SHADOWPCSS,    ShadowPcssSettings,    GetShadowPcssSettings,    SanitizeShadowPcss(obj))
    UNO_SV2_LOAD_GROUP("contactShadow", UNO_SV2_CONTACTSHADOW, ContactShadowSettings, GetContactShadowSettings, SanitizeContactShadow(obj))
    UNO_SV2_LOAD_GROUP("volumetricFog", UNO_SV2_VOLUMETRICFOG, VolumetricFogSettings, GetVolumetricFogSettings, SanitizeFog(obj))
    UNO_SV2_LOAD_GROUP("ssgi",          UNO_SV2_SSGI,          SsgiSettings,          GetSsgiSettings,          SanitizeSsgi(obj))
    UNO_SV2_LOAD_GROUP("rt",            UNO_SV2_RT,            RtSettings,            GetRtSettings,            (void)obj)
    UNO_SV2_LOAD_GROUP("taa",           UNO_SV2_TAA,           TaaSettings,           GetTaaSettings,           (void)obj)
#undef UNO_SV2_LOAD_GROUP

    // ==== lane-B:taaLoad begin ====
    // BD: "taa.upscalerV2" の読み込みと、v2 の範囲の丸めはここ。
    {
        TaaV2& v = scene.GetTaaSettings().v2;
        const TaaV2 d{};
        v.quality           = std::min<u8>(v.quality, 1);
        v.disocclusionMode  = std::min<u8>(v.disocclusionMode, 1);
        v.reactiveScale     = ClampF(v.reactiveScale,     0.0f,  16.0f,  d.reactiveScale);
        v.reactiveThreshold = ClampF(v.reactiveThreshold, 0.0f,  1.0f,   d.reactiveThreshold);
        v.reactiveMax       = ClampF(v.reactiveMax,       0.0f,  1.0f,   d.reactiveMax);
        v.disoccRelDepth    = ClampF(v.disoccRelDepth,    0.0f,  1.0f,   d.disoccRelDepth);
        v.velFeedbackPx     = ClampF(v.velFeedbackPx,     0.1f,  256.0f, d.velFeedbackPx);
        v.stableGammaMin    = ClampF(v.stableGammaMin,    0.1f,  4.0f,   d.stableGammaMin);
        v.stableFrames      = ClampF(v.stableFrames,      1.0f,  256.0f, d.stableFrames);
        v.mipBiasOffset     = ClampF(v.mipBiasOffset,    -2.0f,  1.0f,   d.mipBiasOffset);
        v.taauScale         = ClampF(v.taauScale,         0.33f, 1.0f,   d.taauScale);
        v.rcasSharpness     = ClampF(v.rcasSharpness,     0.0f,  2.0f,   d.rcasSharpness);
        // W2-BD-B7: "taa.upscalerV2" == "taau" なら TAAU。ほかの文字列 / 欠けは SceneSerializer が読んだ値（TAA / DLSS）のまま。
        const json& tg = GroupIn(all, "taa");
        if (tg.is_object() && tg.contains("upscalerV2") && tg["upscalerV2"].is_string() && tg["upscalerV2"].get<std::string>() == "taau")
            scene.GetTaaSettings().upscaler = static_cast<int>(upscale::Kind::Taau);
    }
    // ==== lane-B:taaLoad end ====
}
} // namespace dx12e
