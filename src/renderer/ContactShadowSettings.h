#pragma once

namespace dx12e
{

// コンタクトシャドウ（スクリーン空間レイマーチによる近接遮蔽）の設定。
// SSAOSettings と同じくシーン単位のレンダ設定（ECS コンポーネントではない）。シリアライズ対象。
// 既定 OFF で編集ビューは白(=遮蔽なし)素通し。GPU 非依存のヘッダオンリー定義
// （Scene / SceneSerializer / ContactShadowPass から共用）。
//
// 既定値はリサーチ（UE / Unity HDRP / 実装記事）で見た実用値に合わせてある:
//   レイ長は「接触」スケールの短距離、ステップ 16、厚み判定あり。
struct ContactShadowSettings
{
    bool  enabled      = false;   // 既定 OFF
    float rayLength    = 0.25f;   // レイ長(m)。伸ばすほどサンプル間隔が粗くなりノイズが増える
    float thickness    = 0.20f;   // 遮蔽とみなす深度差の上限(m)。深度バッファは表面しか持たないので必須
    float bias         = 0.02f;   // 自己遮蔽バイアス(m)。レイ始点の押し出し量にも使う
    float intensity    = 1.0f;    // 遮蔽の強さ(0..1)
    int   steps        = 16;      // レイマーチのステップ数(4..32)
    float maxDistance  = 50.0f;   // この距離(m)を超えたらフェードアウト開始
    float fadeDistance = 10.0f;   // フェードにかける距離(m)
    // ▼ ローカル光（影付きのスポット / ポイント）のコンタクトシャドウ。UE のスポット / ポイントのコンタクトシャドウ相当。
    //   `enabled`（太陽）とは独立。どちらかが ON ならパスが走る。既定 OFF。
    //   対象は影スロットを持つ灯のうち先頭 3 灯（スポット → ポイントの順）。厚み / バイアス / ステップ数 / 強さ / 距離は太陽と共通。
    bool  localLights     = false;
    float localRayLength  = 0.30f;  // 光源方向へ辿る長さ(m)。伸ばすほどサンプル間隔が粗くなりノイズが増える

    // ▼ W2-C1: LS-03（波面方式のスクリーンスペース影）の欄。読むのは C4。mode=0 は現行のレイマーチ＝既定では絵が変わらない。
    int   mode              = 0;       // 0 = 現行のマーチ / 1 = 波面方式 LS-03
    int   ssSamples         = 60;      // 波面方式のサンプル数
    float surfaceThickness  = 0.005f;  // 表面の厚み（深度に対する比）
    float bilinearThreshold = 0.02f;   // 二線形の補間を使う深度差の閾値
    float shadowContrast    = 4.0f;    // 影の締まり
    bool  ignoreEdgePixels  = true;    // 画面端の画素の誤った影を無視する
};

} // namespace dx12e
