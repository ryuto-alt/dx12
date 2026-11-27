#pragma once

#include "scene/Scene.h"
#include "core/Types.h"
#include "scene/PostV2Fields.h"
#include "scene/PodHash.h"

#include <cstddef>
#include <string>
#include <type_traits>

namespace dx12e
{

// シーン設定（ポスト/SSAO/SSR/SSGI/TAA/影/RT/DDGI/フォグ/空/デカール）の指紋。
//
// なぜ要るか: これらを書き換えるエディタの窓は 20 箇所以上あり、どれも Undo を積まない。
// 1 箇所ずつフックすると必ず取りこぼす（取りこぼし = 未保存の変更が黙って消える）ので、
// 設定そのものを比較して未保存判定に使う。
//
// 中身の意味は問わない。「前と違うか」だけ分かればよいので FNV-1a。
inline u64 SceneSettingsFingerprint(const Scene& scene)
{
    u64 v = 1469598103934665603ull;
    auto mix = [&v](const void* p, size_t n) {
        const auto* b = static_cast<const unsigned char*>(p);
        for (size_t i = 0; i < n; ++i) { v ^= b[i]; v *= 1099511628211ull; }
    };
    // trivially copyable なものは構造体ごとバイト列で混ぜる。ただしパディングは除く（KeepMask。中身が未規定で、
    // シーンを読み直すだけで変わるため）。メンバーの値は 1 バイトも落とさない（偽陰性は作らない）。
    auto pod = [&v](const auto& s) {
        static_assert(std::is_trivially_copyable_v<std::decay_t<decltype(s)>>,
                      "trivially copyable でない設定はここでは扱えない（下の post/skybox のように個別に混ぜる）");
        settingshash::MixPod(v, s);
    };

    // PostProcessSettings は std::string(lutPath) を持つので、既存の名前表(X マクロ)を
    // 回してフィールド単位で混ぜる。フィールドを足しても表を直せば自動で追随する。
    {
        const PostProcessSettings& pp = scene.GetPostSettings();
#define DX12E_PPH_B(n) mix(&pp.n, sizeof(pp.n));
#define DX12E_PPH_F(n) mix(&pp.n, sizeof(pp.n));
#define DX12E_PPH_I(n) mix(&pp.n, sizeof(pp.n));
#define DX12E_PPH_V(n) mix(&pp.n, sizeof(pp.n));
#define DX12E_PPH_S(n) mix(pp.n.data(), pp.n.size());
        DX12E_POST_FIELDS(DX12E_PPH_B, DX12E_PPH_F, DX12E_PPH_I, DX12E_PPH_V, DX12E_PPH_S)
#undef DX12E_PPH_B
#undef DX12E_PPH_F
#undef DX12E_PPH_I
#undef DX12E_PPH_V
#undef DX12E_PPH_S
        // V2 は既定と違うものだけ混ぜる（既定のままなら既存シーンの指紋が 1 ビットも変わらない）
        static const PostProcessSettings kPostDefault{};
        UNO_POST_V2_HASH(DX12E_POST_FIELDS_V2, pp, kPostDefault, mix)
    }

    pod(scene.GetSSAOSettings());
    pod(scene.GetContactShadowSettings());
    pod(scene.GetNormalFilterSettings());
    pod(scene.GetShadingSettings());
    pod(scene.GetShadowPcssSettings());
    pod(scene.GetSsrSettings());
    pod(scene.GetSsgiSettings());
    pod(scene.GetRtSettings());
    pod(scene.GetDdgiSettings());
    pod(scene.GetGiSettings());
    {
        // パディングを含めないようフィールドごとに混ぜる（VirtualGeometrySettings は bool と float の混在）。
        const auto& vgs = scene.GetVirtualGeometrySettings();
        mix(&vgs.enabled, sizeof(vgs.enabled));
        mix(&vgs.lodPixelError, sizeof(vgs.lodPixelError));
        mix(&vgs.hzbCulling, sizeof(vgs.hzbCulling));
        mix(&vgs.coneCulling, sizeof(vgs.coneCulling));
        mix(&vgs.instanceMinPx, sizeof(vgs.instanceMinPx));
        mix(&vgs.vramBudgetMB, sizeof(vgs.vramBudgetMB));
    }
    {
        // シーンの風（植生 F1）。既定値のままなら混ぜても値は決まった定数になる。
        const auto& w = scene.GetWind();
        mix(&w.enabled, sizeof(w.enabled));
        mix(&w.directionDeg, sizeof(w.directionDeg));
        mix(&w.speed, sizeof(w.speed));
        mix(&w.gustStrength, sizeof(w.gustStrength));
        mix(&w.gustFrequency, sizeof(w.gustFrequency));
        mix(&w.turbulence, sizeof(w.turbulence));
        mix(&w.phaseOffset, sizeof(w.phaseOffset));
    }
    pod(scene.GetAtmosphereSettings());   // 物理ベース大気 A1（float / bool / int だけ）
    pod(scene.GetTaaSettings());
    pod(scene.GetVolumetricFogSettings());

    // SkyboxSettings は std::string を持つので個別に。
    const auto& sky = scene.GetSkyboxSettings();
    mix(sky.envMapPath.data(), sky.envMapPath.size());
    mix(&sky.iblIntensity, sizeof(sky.iblIntensity));
    mix(&sky.skyboxIntensity, sizeof(sky.skyboxIntensity));
    mix(&sky.drawSkybox, sizeof(sky.drawSkybox));

    const std::string& decal = scene.GetDecalAtlasPath();
    mix(decal.data(), decal.size());

    // 分割保存のセルの大きさ（これを変えただけでも「未保存」にする。保存し直すとファイルの形が変わる）
    const float partitionCell = scene.GetPartitionCellSize();
    mix(&partitionCell, sizeof(partitionCell));

    // ナビメッシュ: 生成パラメータと「焼けているか/ポリゴン数」。
    // パラメータを触っただけ / 焼き直しただけでも「未保存」になる
    //（.nav はシーン保存と同時に書かれるので、ここを混ぜないと焼いた結果が黙って消える）。
    pod(scene.GetNavConfig());
    const i32 navPolys = scene.GetNavMesh().PolyCount();
    mix(&navPolys, sizeof(navPolys));

    // ★「このシーンで影を描く」も混ぜる。シリアライズはされているのにここに無かったので、
    //   トグルしても未保存扱いにならず、タイトルの * も保存確認ダイアログも出ず、
    //   自動保存も走らないまま**次にシーンを開くと元に戻っていた**
    //   （このチェックボックスは Undo も積まないので、指紋だけが検知経路）。
    const bool shadows = scene.GetShadowsEnabled();
    mix(&shadows, sizeof(shadows));
    return v;
}

} // namespace dx12e
