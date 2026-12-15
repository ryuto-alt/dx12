#pragma once

// 旧 ecs/Components.h の 672-721 行を逐語で移したもの(docs/REFACTOR_MAP.md)。
#include "ecs/components/ComponentCommon.h"

namespace dx12e
{

struct PointLight
{
    DirectX::XMFLOAT3 color = {1.0f, 1.0f, 1.0f};
    f32 intensity = 1.0f;
    f32 range     = 10.0f;
    bool castShadows = false;  // true でこのライトが影を落とす（同時上限あり、カメラ近い順で優先）
    // 光源の半径[m]（球光源）。★物理ライティング単位（シーン設定「ライティング単位: 物理」）のときだけ効く:
    //   近距離の 1/d² が発散しないよう 1/max(d², r²) で頭打ちにする。0 = 点光源（内部で 1 cm の下限）。従来モードでは無視。
    f32 sourceRadius = 0.0f;
};

struct DirectionalLight
{
    DirectX::XMFLOAT3 direction = {0.0f, -1.0f, 0.0f};
    DirectX::XMFLOAT3 color     = {1.0f, 1.0f, 1.0f};
    f32 intensity = 1.0f;
    f32 ambient   = 0.25f;   // このライトが供給するシーン全体の環境光（影部分の明るさ）

    // Transform 回転の変化分を direction に反映するための前フレーム回転（非シリアライズ）
    DirectX::XMFLOAT3 _prevRot{0.0f, 0.0f, 0.0f};
    bool              _prevRotInit = false;
};

// スポットライト。位置は Transform、円錐の軸方向は direction。
// inner..outer の角度間で明るさが落ちる（Unity の Spot に相当）。
struct SpotLight
{
    DirectX::XMFLOAT3 color        = {1.0f, 1.0f, 1.0f};
    f32               intensity    = 3.0f;
    f32               range        = 15.0f;
    DirectX::XMFLOAT3 direction    = {0.0f, -1.0f, 0.0f};
    f32               innerConeDeg = 18.0f;  // この角度内は最大輝度
    f32               outerConeDeg = 28.0f;  // この角度でゼロまで減衰
    bool              castShadows  = false;  // true でこのライトが影を落とす（同時上限あり、カメラ近い順で優先）
    f32               sourceRadius = 0.0f;   // 光源の半径[m]。物理ライティング単位のときだけ効く（PointLight と同じ）
    // ▼ UE の Light Function / IES プロファイル相当。どちらも空文字 = 無効（従来の絵とビット一致）。
    //   cookiePath    : assets 相対の 2D 画像（グレースケール / カラー）。スポットの投影 UV（軸から見た tan で -1..1）で乗算。
    //                   外側コーンの縁が UV の端になる（円錐の断面に画像を貼る）。画像は 256x256 に縮小して使う。
    //   iesPath       : assets 相対の .ies（LM-63）。縦角 → 光度を 1D に焼き、最大値で 1.0 に正規化して強度（cd）の倍率として掛ける。
    //   cookieStrength: 0 = クッキーを無視 / 1 = そのまま。中間は lerp(1, cookie, strength)。
    //   cookieRotationDeg: クッキーを軸まわりに回す（度）。
    std::string       cookiePath;
    std::string       iesPath;
    f32               cookieStrength    = 1.0f;
    f32               cookieRotationDeg = 0.0f;

    // Transform 回転の変化分を direction に反映するための前フレーム回転（非シリアライズ）
    DirectX::XMFLOAT3 _prevRot{0.0f, 0.0f, 0.0f};
    bool              _prevRotInit = false;
};

} // namespace dx12e
