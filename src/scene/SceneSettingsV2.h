#pragma once
// シーン設定の V2 の欄の保存・読み込み（W2-C2）。表は SceneSettingsV2Fields.h。
//   SceneSerializer.cpp からは保存 1 か所・読み込み 1 か所の呼び出しだけ（K10）。
//   root["settingsV2"][group] へ既定と違う欄だけを書く。何も違わなければ "settingsV2" 自体を書かない
//   ＝既存シーンを保存し直してもバイト列は変わらない。読み込みは、キーの無い欄を既定へ戻す（旧シーンは V1 の挙動）。
#include <nlohmann/json_fwd.hpp>

namespace dx12e
{
class Scene;

// BuildSceneJson の中から呼ぶ（root["volumetricFog"] を書いた後）。
void SaveSceneSettingsV2(const Scene& scene, nlohmann::json& root);

// V1 の各設定（contactShadow / shading / shadowPcss / ssgi / taa / volumetricFog / raytracing）を読み終えた後に呼ぶ。
// それらの読み込みは構造体を既定から作り直すので、必ずその後ろ。型違い・範囲外・非有限の値は欄ごとに無視 / 丸める。
void LoadSceneSettingsV2(Scene& scene, const nlohmann::json& root);
} // namespace dx12e
