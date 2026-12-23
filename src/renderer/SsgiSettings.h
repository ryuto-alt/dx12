#pragma once

namespace dx12e
{

// スクリーン空間 GI（間接拡散）の設定。既定 OFF。
// 前フレームのシーンカラー（リニア HDR・トーンマップ前）を間接光のソースにする。
//
// ★前フレームカラーには前フレームの SSGI が焼き込まれている＝多重バウンスが時間方向に
//   自然に発生する。その代わりエネルギーが発散し得るので intensity は 1.0 未満、
//   積分値は clampValue でクランプする（firefly 対策も兼ねる）。
// ★AO は IBL 項にだけ掛け、SSGI 項には掛けない（二重計上の解消。Forward.hlsl 参照）。
struct SsgiSettings
{
    bool  enabled     = false;  // 既定 OFF
    float intensity   = 0.8f;   // 間接拡散の強さ。1.0 超は多重バウンスで発散しうる
    float radius      = 6.0f;   // レイの最大到達距離(m)
    float thickness   = 0.5f;   // 深度差をヒットとみなす上限(m)
    int   rayCount    = 2;      // 1 ピクセルあたりのレイ数(1..4)
    int   stepCount   = 12;     // 1 レイのステップ数(4..24)
    float clampValue  = 4.0f;   // 積分結果の輝度クランプ（firefly / 発散対策）
    float feedback    = 0.92f;  // 時間蓄積の履歴比率(0.8..0.98)。0.98 超は TAA と二重残像
    bool  iblFallback = true;   // レイがミスしたら irradiance キューブを積む（★カメラ回転で明るさが変動しないために必須）
    bool  temporalFix = false;  // W2-C1: C12 の時間蓄積の修正（読むのは C12。既定 false = 従来）

    // ---- W3-C5 / LS-07: SSILVB（可視性ビットマスク。renderer/ScreenSpaceLightingPass.h）----
    // 0 = 従来（GTAO と SSGI の 2 本）。1 = SSILVB が AO・近距離の照り返し・ベント法線を 1 本で出し、GTAO と SSGI を止める。
    //   効くのは V2 のシーン（shadingRevision=2）で ssao.enabled か ssgi.enabled のどちらかが立っているときだけ。それ以外は従来の経路へ戻る。
    //   radius / clampValue / feedback は SSILVB も読む。intensity（従来の SSGI 専用。SSILVB の強さは lvbIntensity）/ rayCount / stepCount / thickness / iblFallback は読まない。
    int   algorithm      = 0;
    int   sliceCount     = 2;      // 1 画素あたりのスライス（画面上の向き）の数 (1..4)
    int   sliceSteps     = 12;     // 1 スライスのサンプル数（左右の合計。4..32）
    float thicknessNear  = 0.3f;   // 遮蔽物の厚み(m) = clamp(thicknessNear + thicknessScale * 視深度, 0.1, 0.8)
    float thicknessScale = 0.01f;
    float lvbIntensity   = 1.0f;   // 照り返しの強さ (0..4)。1 で、遮った分の遠方の光と入れ替わる（等倍）
};

} // namespace dx12e
