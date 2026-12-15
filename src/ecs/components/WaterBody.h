#pragma once

// 旧 ecs/Components.h の 1377-1437 行を逐語で移したもの(docs/REFACTOR_MAP.md)。
#include "ecs/components/ComponentCommon.h"

namespace dx12e
{

// 水面（W1）。Transform の y が水面の高さ（+ heightOffset）、回転は Y 軸まわり（yaw）だけを使う。
// 専用パス（不透明の後・半透明の前）で描く: ゲルストナー波 + 2 スケールのディテール法線 + 屈折 + Beer-Lambert 吸収 + 反射（画面空間 → 環境）+ 泡 + 岸のフェード。
//   ・形は shape: 0=無限平面 / 1=矩形（size = ローカル全幅 x,z）/ 2=楕円（size = 直径）/ 3=多角形（polygon = "x z x z ..." ローカル座標・最大 16 点）。
//   ・波は「主波の波長 / 振幅 / 風向 / 広がり / 急峻さ / 本数 / 種」から決定論的に合成する（renderer/water/WaterMath.h）。振幅 0 = 平水面。
//   ・時間はフレームの総時間（決定論キャプチャでは固定値）。撮り分けるときは timeOffset を変える。
// ★このコンポーネントを 1 つも持たないシーンは、描画も確保も 1 バイトも変わらない（既定 OFF と同じ契約）。
struct WaterBody
{
    // ---- 形 ----
    i32  shape = 1;                              // 0=無限平面 / 1=矩形 / 2=楕円 / 3=多角形
    DirectX::XMFLOAT2 size{200.0f, 200.0f};      // shape 1/2 のローカル全幅（x, z）。Transform のスケールも掛かる
    std::string polygon;                         // shape 3: "x z x z ..."（ローカル座標）
    f32  heightOffset = 0.0f;                    // Transform の y からの水面高さのオフセット（m）
    // ---- 波（ゲルストナー）----
    i32  waveCount = 8;                          // 合成する波の本数 1..12
    f32  waveAmplitude = 0.35f;                  // 主波の振幅（m）。0 = 平水面
    f32  wavelength = 14.0f;                     // 主波の波長（m）
    f32  windDirection = 30.0f;                  // 主波の進行方向（度。0=+X, 90=+Z）
    f32  directionSpread = 30.0f;                // 波の向きの広がり（度）
    f32  choppiness = 0.5f;                      // 急峻さ 0..1（波頭の尖り）
    f32  waveSpeed = 1.0f;                       // 波の位相速度の倍率（1 = 深水波の分散関係どおり）
    i32  waveSeed = 1;                           // 波の合成の種（同じ値なら同じ波）
    f32  timeScale = 1.0f;                       // 時間の倍率（0 で凍結）
    f32  timeOffset = 0.0f;                      // 時間のオフセット（秒。決定論キャプチャで位相を撮り分ける）
    // ---- ディテール法線（手続き生成・2 スケール）----
    f32  detailStrength = 0.5f;                  // 0..2。0 で無効
    f32  detailTile = 3.0f;                      // 大スケールのタイル長（m）。小スケールはこの約 1/5
    f32  detailSpeed = 0.06f;                    // ディテールの流れる速さ（m/s。flow が無いときの既定の揺らぎ）
    // ---- 光学 ----
    DirectX::XMFLOAT3 absorption{0.45f, 0.075f, 0.03f};       // 吸収係数 σa（1/m）RGB。Beer-Lambert: T = exp(-σ·厚み)
    DirectX::XMFLOAT3 scatterColor{0.03f, 0.11f, 0.14f};      // 水柱の内部散乱色（単位放射照度あたりの水の色。深い所の色を決める）
    f32  turbidity = 0.0f;                       // 濁り 0..1（消散と散乱を増やす）
    f32  ior = 1.333f;                           // 屈折率
    f32  roughness = 0.02f;                      // 反射の基本ラフネス（波の細かい傾きの分散が更に足される）
    f32  refractionStrength = 1.0f;              // 屈折の歪みの倍率（1 = 物理どおり）
    bool ssr = true;                             // 反射に画面空間トレースを使う（false = 環境マップのみ）
    // ---- 泡・岸 ----
    f32  foamCrest = 0.5f;                       // 波頭の泡の量 0..1
    f32  foamShore = 0.6f;                       // 岸（深度差が小さい所）の泡の量 0..1
    f32  foamWidth = 0.8f;                       // 岸の泡の幅（m）
    f32  shoreFade = 0.35f;                      // 岸のフェード幅（m。水深がこれ未満で透明になっていく）
    f32  causticIntensity = 0.4f;                // 水面下へのコースティクス（0 で無効）
    // ---- 流れ ----
    DirectX::XMFLOAT2 flow{0.0f, 0.0f};          // 流れ（m/s、ワールド XZ）。波の位相とディテールが流れる
    bool enabled = true;

    bool operator==(const WaterBody& o) const
    {
        return shape == o.shape && size.x == o.size.x && size.y == o.size.y && polygon == o.polygon && heightOffset == o.heightOffset
            && waveCount == o.waveCount && waveAmplitude == o.waveAmplitude && wavelength == o.wavelength
            && windDirection == o.windDirection && directionSpread == o.directionSpread && choppiness == o.choppiness
            && waveSpeed == o.waveSpeed && waveSeed == o.waveSeed && timeScale == o.timeScale && timeOffset == o.timeOffset
            && detailStrength == o.detailStrength && detailTile == o.detailTile && detailSpeed == o.detailSpeed
            && absorption.x == o.absorption.x && absorption.y == o.absorption.y && absorption.z == o.absorption.z
            && scatterColor.x == o.scatterColor.x && scatterColor.y == o.scatterColor.y && scatterColor.z == o.scatterColor.z
            && turbidity == o.turbidity && ior == o.ior && roughness == o.roughness && refractionStrength == o.refractionStrength
            && ssr == o.ssr && foamCrest == o.foamCrest && foamShore == o.foamShore && foamWidth == o.foamWidth
            && shoreFade == o.shoreFade && causticIntensity == o.causticIntensity && flow.x == o.flow.x && flow.y == o.flow.y
            && enabled == o.enabled;
    }
};

} // namespace dx12e
