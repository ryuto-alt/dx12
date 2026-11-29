#pragma once

#include "core/Types.h"

namespace dx12e
{

// TAA v2 / TAAU の設定（W2-BD-B0 の IF で形だけ決める。読む側は BD-B1 以降）。
//   quality = 0 のシーン（既定）は従来の TAA と 1 命令も変わらない。
//   SceneSettingsHash.h が pod() で構造体をバイト列のまま畳むので、bool / u8 を先頭の 4 バイトに寄せてパディングを作らない
//   （ShadowPcssSettings.h の注記と同じ規則。sizeof == 44）。
struct TaaV2
{
    bool  reactiveEnabled   = true;   // quality>=1 のときだけ意味を持つ
    bool  rcasEnabled       = true;   // TAAU の後の RCAS
    u8    quality           = 0;      // 0 = 従来（1 命令も変えない）/ 1 = v2
    u8    disocclusionMode  = 0;      // 0 = gather（再投影位置の前フレーム深度）/ 1 = 散布（予備。未実装なら 0 に落とす）
    float reactiveScale     = 1.0f;   // FSR の autoReactiveScale 相当
    float reactiveThreshold = 0.05f;  // これ未満は 0
    float reactiveMax       = 0.9f;   // FSR の推奨の上限
    float disoccRelDepth    = 0.03f;  // 相対深度差のしきい値
    float velFeedbackPx     = 8.0f;   // この速さ（内部 px/フレーム）で feedback が fMin に届く
    float stableGammaMin    = 0.75f;  // 安定した画素の分散クリップの γ
    float stableFrames      = 16.0f;  // 安定度が 1 に届くフレーム数
    float mipBiasOffset     = -0.5f;  // TAA native（v2）と TAAU に足すミップバイアス
    float taauScale         = 0.67f;  // TAAU の内部解像度の比（PP §3 の前提）
    float rcasSharpness     = 0.2f;   // 0 = 最も強い（FSR の RCAS の規約。stops）
};

// TAA（テンポラルアンチエイリアス）のシーン単位設定。
// SSAOSettings / ContactShadowSettings と同じ流儀（ECS コンポーネントではないレンダ設定）。
//
// なぜ PostProcessSettings に入れないか:
//   PostProcessSettings は uber パス 1 枚に渡す「マスク付きエフェクト」の集合だが、TAA は
//   チェーンの構造そのものを変える（深度+速度プリパスの強制・投影行列のジッタ・FXAA 排他）。
//   性質が違うので SSAO と同じく独立させる。
struct TaaSettings
{
    bool  enabled       = false;  // 既定 OFF
    int   sampleCount   = 8;      // ハルトン列の周期（4/8/16）。少ないほどシャープだが収束時のジッタが目立つ
    float feedbackMin   = 0.88f;  // 履歴の最小比率（現フレームと食い違うピクセル）
    float feedbackMax   = 0.97f;  // 履歴の最大比率（安定しているピクセル）
    float varianceGamma = 1.0f;   // 近傍クリップの許容幅 μ±γσ（小さいほどゴーストが減りチラつきが増える）
    float jitterScale   = 1.0f;   // ジッタ量の倍率（1.0 = ±0.5px）。ブラーが強すぎるなら下げる
    bool  debugVelocity = false;  // 速度バッファを画面に可視化する（目視検証用。シリアライズ対象外）

    // ---- 時間方向アップスケーラ（renderer/UpscalerMath.h）----
    // enabled=false … アップスケーラ off（従来）。enabled=true の上で upscaler が TAA か DLSS かを選ぶ。
    // 既定は TAA ＝ 既存シーンの絵は変わらない。DLSS が使えない環境では実行時に TAA へ縮退する（保存値は変えない）。
    int   upscaler      = 0;      // upscale::Kind（0 = エンジン TAA / 1 = DLSS。2 = TAAU は W2 で足した値で、保存は taa.upscalerV2 側）
    int   dlssQuality   = 1;      // upscale::DlssQuality（0 = DLAA / 1 = Quality / 2 = Balanced / 3 = Performance）

    // W2-BD-B0: TAA v2 / TAAU。末尾に足す（既定値のシーンはビット一致。保存は settingsV2 の taa.v2.* / taa.upscalerV2 で、既定値と同じなら書かない）。
    TaaV2 v2{};
};

} // namespace dx12e
