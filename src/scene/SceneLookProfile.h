#pragma once
// ===========================================================================
// シーンのルック（空・IBL・露出・フォグ）の 1 つの表。
//   W1-C10（BUG-16）: ライティング・プリセット（editor/LightingPresets.h）が太陽とポストしか変えず、
//   「夜」にしても空・IBL・フォグが昼のままだった。プリセットが変える欄をここに足し、
//   W1-C8（シーンのルックのプロファイル。Epic など）も同じ構造体を使う（表は 1 つ）。
//
//   ★editor/LightingPresets.h は前方宣言だけでこの型を知る（ApplicationInternal.h 経由で 48 TU が読むので、
//     そこから Scene.h を引き込まない）。このヘッダを include するのは適用する側の .cpp だけ。
//   ★既存シーンには何も当てない。値を書くのは ApplySceneLook を呼んだときだけ。
//   Application / GPU / ImGui に依存しない（tests/scene_look_profile_test.cpp が Scene だけで検証する）。
// ===========================================================================
#include <cmath>
#include <cstring>

#include "core/QualityPresetScene.h"
#include "ecs/components/Lights.h"
#include "renderer/PostProcessSettings.h"
#include "renderer/VolumetricFogSettings.h"
#include "renderer/atmosphere/AtmosphereSettings.h"
#include "scene/Scene.h"
#include "scene/SunDiskQuery.h"   // W2-C9: 新規シーンの太陽へ SunDisk を付ける

namespace dx12e
{

struct SceneLookProfile
{
    const char* id;              // ライティング・プリセットの id と同じ（"night" など）

    // 空: 物理大気が ON のときだけ効く（時刻）。< 0 = 時刻を触らない（向きを直接指定するプリセット）。
    f32  timeOfDay;
    // 空・IBL の強さ（SkyboxSettings）。環境光の主役は IBL なので、夜は桁で落とす。
    f32  skyboxIntensity;
    f32  iblIntensity;
    // 露出補正[EV]。露出モード 2（自動露出）のときだけ使う（太陽・空・IBL の暗さに自動露出が追従して持ち上げるので、
    //   負の補正でルックの暗さを保つ）。
    f32  evComp;
    // 手動 EV（露出モード 1）用の補正[EV]。太陽・IBL・空はプリセットで既に暗いので、ここは
    //   モード 0 の exposure 乗算の log2（night 0.90 → -0.15 など）と同じ小さな値にして、二重に暗くしない。
    //   モード 0（従来）では LightingPreset の exposure 乗算を使う。
    f32  evManual;
    // フォグ（froxel ボリュメトリック）。fogOn=false はスイッチを切るだけ（他の値は触らない）。
    bool fogOn;
    f32  fogDensity;
    f32  fogAnisotropy;
    f32  fogHeightFalloff;
    DirectX::XMFLOAT3 fogAlbedo;
    DirectX::XMFLOAT3 fogAmbient;   // 環境散乱の色
    // 月の照度[lux]（物理大気 ON かつ従来単位 lightingUnits != 1 のときだけ書く。< 0 = 触らない）。
    //   従来単位では 1 lux が 3e-5（kClassicUnitScale）なので、実際の満月 0.25 lux は 7.5e-6 で真っ黒になる
    //   （DG1 R1B-09: 夜のプリセットが物理大気 ON で近黒）。固定露出でも夜の質感が見える「絵作りの月」にする。
    //   物理単位（lightingUnits == 1）は自動露出が前提なので、実際の値のままにする。
    f32  moonLux = -1.0f;
};

// ライティング・プリセットごとのルック（LightingPreset と同じ並び・同じ id）。
inline const SceneLookProfile kLightingLooks[] = {
    // id       時刻   空     IBL    EV(自動) EV(手動) fog    濃さ    g     高減衰  albedo               ambient
    {"day",     12.0f, 1.00f, 1.00f,  0.0f, 0.0f, false, 0.020f, 0.30f, 0.10f, {1.00f, 1.00f, 1.00f}, {0.20f, 0.24f, 0.32f}},
    {"dusk",    17.5f, 1.00f, 0.90f, -0.5f, 0.0704f, true,  0.008f, 0.55f, 0.08f, {1.00f, 0.82f, 0.66f}, {0.22f, 0.16f, 0.14f}},
    {"night",    1.0f, 0.25f, 0.15f, -2.0f, -0.152f, true,  0.012f, 0.25f, 0.12f, {0.62f, 0.72f, 1.00f}, {0.03f, 0.04f, 0.07f}, 8000.0f},
    {"indoor",  -1.0f, 0.60f, 0.50f,  0.0f, 0.0f, false, 0.020f, 0.30f, 0.10f, {1.00f, 0.92f, 0.80f}, {0.20f, 0.17f, 0.14f}},
    {"horror",  -1.0f, 0.08f, 0.06f, -2.5f, -0.322f, true,  0.050f, 0.20f, 0.25f, {0.55f, 0.62f, 0.70f}, {0.010f, 0.015f, 0.025f}},
    {"studio",  -1.0f, 0.60f, 1.00f,  0.0f, 0.0f, false, 0.020f, 0.30f, 0.10f, {1.00f, 1.00f, 1.00f}, {0.20f, 0.24f, 0.32f}},
};

inline constexpr int kLightingLookCount =
    static_cast<int>(sizeof(kLightingLooks) / sizeof(kLightingLooks[0]));

inline const SceneLookProfile* FindSceneLook(const char* id)
{
    if (!id) return nullptr;
    for (const SceneLookProfile& p : kLightingLooks)
        if (std::strcmp(p.id, id) == 0) return &p;
    return nullptr;
}

// プリセットが触る設定の丸ごとのコピー（適用の入力 / 出力 / Undo の before・after）。
struct SceneLookPack
{
    SkyboxSettings        sky;
    VolumetricFogSettings fog;
    AtmosphereSettings    atmo;
    PostProcessSettings   post;
};

inline SceneLookPack CaptureSceneLookPack(const Scene& s)
{
    SceneLookPack k;
    k.sky  = s.GetSkyboxSettings();
    k.fog  = s.GetVolumetricFogSettings();
    k.atmo = s.GetAtmosphereSettings();
    k.post = s.GetPostSettings();
    return k;
}

inline void RestoreSceneLookPack(Scene& s, const SceneLookPack& k)
{
    s.GetSkyboxSettings()        = k.sky;
    s.GetVolumetricFogSettings() = k.fog;
    s.GetAtmosphereSettings()    = k.atmo;
    s.GetPostSettings()          = k.post;
}

// プリセットのルックを base に当てた結果を返す（base は書き換えない）。
//   post の露出以外（ブルーム等）は LightingPreset 側（ApplyLightingPresetToPost）が決めるので、ここでは
//   露出モード 1（手動 EV）は evManual、2（自動）は evComp だけを書く。
inline SceneLookPack ApplySceneLook(const SceneLookProfile& look, const SceneLookPack& base)
{
    SceneLookPack out = base;

    out.sky.skyboxIntensity = look.skyboxIntensity;
    out.sky.iblIntensity    = look.iblIntensity;

    if (out.atmo.enabled)
    {
        if (look.timeOfDay >= 0.0f)
        {
            out.atmo.timeOfDay = look.timeOfDay;
            out.atmo.sunMode   = 0;   // 直前に向き指定のプリセットが sunMode=1 にしていても戻す（適用順に依らない）
        }
        else
            out.atmo.sunMode = 1;   // 向きを直接指定するプリセット: 時刻で太陽が動かないようにする（set_sun の方位指定と同じ）
    }

    if (out.atmo.enabled && look.moonLux >= 0.0f && out.post.lightingUnits != 1)
        out.atmo.moonIlluminance = look.moonLux;

    if (out.post.exposureMode == 1)
        out.post.evComp = look.evManual;
    else if (out.post.exposureMode == 2)
        out.post.evComp = look.evComp;

    out.fog.enabled = look.fogOn;
    if (look.fogOn)
    {
        out.fog.density       = look.fogDensity;
        out.fog.anisotropy    = look.fogAnisotropy;
        out.fog.heightFalloff = look.fogHeightFalloff;
        out.fog.albedo        = look.fogAlbedo;
        out.fog.ambient       = look.fogAmbient;
    }
    return out;
}

// プリセット id からルックを引く（未知なら先頭=昼）。
inline const SceneLookProfile& LightingPresetLook(const char* presetId)
{
    const SceneLookProfile* p = FindSceneLook(presetId);
    return p ? *p : kLightingLooks[0];
}

// ===========================================================================
// 新規シーンのルックのプロファイル（W1-C8 RM-C2 / BUG-04）。
//   「ユーザーが目にするのは新規シーン・テンプレート・明示の移行だけ」: 既存シーンを開いたときには何も当てない。
//   Epic = 品質プリセット Epic の構成（BuildQualityPlan。shadingRevision 2・LS-02a の太陽影・マイクロシャドウ・SSILVB・SSR・
//          RT 影 / RT 反射・DDGI。DXR / DLSS が無ければ縮退）＋ 物理大気 ＋ UE Filmic ＋ ヒストグラムの自動露出。
//   Classic = 従来の新規シーン（何も足さない。ゴールデンの比較用・旧来の絵が欲しい人向け）。
//   ★数値の正は予算表（QualityPresetTable.inc）と PostProcessSettings の既定。ここに書くのはルックの選択だけ。
// ===========================================================================
enum class NewSceneProfile : u8 { Epic, Classic };

inline const char* NewSceneProfileName(NewSceneProfile p) { return p == NewSceneProfile::Classic ? "classic" : "epic"; }

inline bool ParseNewSceneProfile(const char* name, NewSceneProfile& out)
{
    if (!name) return false;
    if (std::strcmp(name, "epic") == 0)    { out = NewSceneProfile::Epic;    return true; }
    if (std::strcmp(name, "classic") == 0) { out = NewSceneProfile::Classic; return true; }
    return false;
}

// ---- Epic のルックの値（差し替えるときはここだけ）----
// 表示変換。3 = UE Filmic / 6 = AgX 完全版（agxLook 1 = Punchy）。
inline constexpr int kEpicLookTonemapper    = 3;
inline constexpr int kEpicLookAgxLook       = 1;      // tonemapper=6 のときだけ効く
// ライティング単位。0 = 従来 / 1 = 物理（lux / cd / nit）。
inline constexpr int kEpicLookLightingUnits = 0;
// 露出補正[EV]（ヒストグラム測光の 18% グレーへの補正）。
inline constexpr f32 kEpicLookEvComp        = 0.7f;
// ヒストグラム測光の範囲。UE 5 の既定と同じ 10% / 90%
//   （https://dev.epicgames.com/documentation/en-us/unreal-engine/auto-exposure-in-unreal-engine 。80 / 98.3 は UE4 の旧既定で、
//    +2.47EV の補正と組で使う値だった。補正なしで使うと画面の明るい 2 割が 18% グレーになり、全体が沈む）。
inline constexpr f32 kEpicLookAeLowPercent  = 0.10f;
inline constexpr f32 kEpicLookAeHighPercent = 0.90f;
// 雲を ON にしたときの雲量（既定の 0.5 は全天が厚い曇りになる。雲そのものは OFF のまま）。
inline constexpr f32 kEpicLookCloudCoverage = 0.35f;
// エアロゾル（ミー散乱・吸収）の倍率。大気の既定は光学的厚さが約 0.005 で、よく晴れた日の実際の空（0.05〜0.1 程度）より
//   ずっと澄んでいる。空の光が青に寄りすぎて影が濃紺になり、地平線も霞まないので、新規シーンだけ 8 倍（約 0.043）にする。
inline constexpr f32 kEpicLookAerosol       = 8.0f;
// 地表の薄い霞[1/km]。遠くの地面を地平線の空の色へ溶かす（体積フォグを使わないので毎フレームの負荷はほぼ無い）。
inline constexpr f32 kEpicLookGroundHaze    = 1.5f;

// RT 影と併用するときの、画面空間影の表面の厚み（深度に対する比）。
inline constexpr f32 kEpicLookContactThickness = 0.001f;

// Epic のルックを Scene へ書く（GPU 不要。計画 = BuildQualityPlan(Epic, caps)）。
//   giNewApplied: 新規シーン直後に gi::ApplyNew が通ったか（DDGI が実際に使える）。使えなければ DDGI は OFF のまま SSGI を使う。
//   BUG-04: DDGI が有効なら SSGI は OFF（縞とホタルを新規シーンで見せない。SSGI の時間方向の修正そのものは W2-C）。
//   太陽の向きは触らない（sunMode=1 = DirectionalLight の向きをそのまま使う。W05-22 の方位 220° / 高度 38° を保つ）。
inline void ApplyEpicSceneLook(Scene& s, const QualityPlan& plan, bool giNewApplied)
{
    ApplyQualityPlanToScene(plan, s);

    DdgiSettings& dd = s.GetDdgiSettings();
    dd.enabled = plan.ddgi && giNewApplied;
    s.GetSsgiSettings().enabled = !dd.enabled;

    AtmosphereSettings& a = s.GetAtmosphereSettings();
    a.enabled  = true;
    a.sunMode  = 1;      // 太陽ライトの向きを使う（時刻で動かさない）
    a.driveSun = true;   // 太陽の色と強さは大気の透過率から
    a.driveIBL = true;   // 空 = 環境光の元
    a.groundSkyLight  = true;   // 地平線の下の地面にも空の光（床の端と地平線をつなげる）
    a.groundHaze      = kEpicLookGroundHaze;
    {
        const AtmosphereSettings earth;   // 既定からの倍率（2 回当てても増えない）
        for (int i = 0; i < 3; ++i)
        {
            a.mieScattering[i] = earth.mieScattering[i] * kEpicLookAerosol;
            a.mieAbsorption[i] = earth.mieAbsorption[i] * kEpicLookAerosol;
        }
    }
    a.clouds.coverage = kEpicLookCloudCoverage;

    PostProcessSettings& p = s.GetPostSettings();
    p.tonemapper    = kEpicLookTonemapper;
    p.agxLook       = kEpicLookAgxLook;
    p.lightingUnits = kEpicLookLightingUnits;
    p.exposureMode  = 2;   // 自動（ヒストグラム測光）。物理大気は昼が明るく、手動 EV 1.0 のままでは白飛びする（R-05）
    p.evComp        = kEpicLookEvComp;
    p.aeLowPercent  = kEpicLookAeLowPercent;
    p.aeHighPercent = kEpicLookAeHighPercent;

    // W2-C1b（RQ-C19。EXEC §2.17「見える変化の表」の新規シーンの列）: W2 の V2 機能の既定の切り替え。
    //   どれも新規シーン（このプロファイル）だけ。既存シーンへは当てない（O7）。V2 の読み手（C4 / C7 / C10 / CF7 / BD）が入るまでは欄が立つだけで絵は変わらない。
    //   太陽の円盤: shadingRevision=2（計画が立てる）と ShadingSettings::sunDisk の既定（true）に加え、太陽へ SunDisk を付ける（下）。ssgi.temporalFix は C12 が入ってから足す。
    {   // W2-C9: 太陽（最初の有効な DirectionalLight）に SunDisk（角直径 0.5357 度・半影と連動）。付けた太陽だけ円盤の鏡面になる
        entt::registry& reg = s.GetRegistry();
        const entt::entity sun = FindSunEntity(reg);
        if (sun != entt::null && !reg.all_of<SunDisk>(sun)) reg.emplace<SunDisk>(sun);
    }
    s.GetContactShadowSettings().mode = 1;                // LS-03（波面方式の画面空間影）
    // 既定 0.005 は奥行きの 8% を遮蔽とみなすので、箱の輪郭の外まで影が出る（影の角の欠け）。RT 影があれば細部だけ見ればよい
    s.GetContactShadowSettings().surfaceThickness = plan.rtShadow ? kEpicLookContactThickness : ContactShadowSettings{}.surfaceThickness;
    VolumetricFogSettings& vf = s.GetVolumetricFogSettings();
    vf.version         = 2;                                // LS-05（体積光 v2）
    vf.ambientMode     = 2;                                // 空 + DDGI
    vf.particleFogMode = 1;                                // 旧系の粒子のフォグ
    s.GetRtSettings().shadowDenoiseV2 = true;              // CF7（RT 影のデノイザ V2）
    TaaSettings& tt = s.GetTaaSettings();
    if (tt.enabled && tt.upscaler == static_cast<int>(upscale::Kind::Taa))
        tt.v2.quality = 1;                                 // TAA v2（DLSS のときは対象外。TAA に縮退したら 1）
}

// プロファイルを適用する（Classic は何もしない）。
inline void ApplySceneProfile(Scene& s, NewSceneProfile profile, const QualityPlan& epicPlan, bool giNewApplied)
{
    if (profile == NewSceneProfile::Epic) ApplyEpicSceneLook(s, epicPlan, giNewApplied);
}

// Epic のルックが Scene に当たっているか（テスト・MCP の結果用）。
inline bool SceneHasEpicLook(const Scene& s)
{
    const PostProcessSettings& p = s.GetPostSettings();
    return s.GetAtmosphereSettings().enabled && p.tonemapper == kEpicLookTonemapper && p.exposureMode == 2
        && s.GetShadingSettings().shadingRevision == 2;
}

} // namespace dx12e
