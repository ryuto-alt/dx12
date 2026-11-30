// 描画機能の登録表（FeatureRegistry）。各レーンは自分のブロックの中にだけ足す（ブロックの外は書き換えない）。
//   例（α3 / BD で形が決まる）: X(MyFeature, ...)
//   このファイルを include する側（FeatureList.cpp、W05-25）が X マクロを定義する。
// ==== lane-A begin ====
// ==== lane-A end ====

// ==== lane-A:av begin ====
X(EditorGridFeature, "EditorGrid")   // W2-A5: 床グリッドをポスト後のバックバッファへ重ねる（EditorOverlay の帯 300）
X(EditorIconsFeature, "EditorIcons") // W2-A6: アイコン（SDF）と補助線（幅つき AA）を重ねる（帯 310。名前 "EditorIcons" を ApplicationRender.cpp の RQ-C4 が探す）
// ==== lane-A:av end ====
// ==== lane-B begin ====
X(VfxFeature, "UnoFX")   // W1-BD4: AfterDepthPrepass で粒子を進め、AfterTranslucent で描く
X(RcasFeature, "Rcas")   // W2-BD-B7: TAAU の後の RCAS（AfterUpscale の帯 200）。
X(ReactiveMaskFeature, "ReactiveMask")   // W2-BD-B2: TAA v2 / TAAU / DLSS のリアクティブマスク（BeforeParticles / AfterTranslucent）
// ==== lane-B end ====

// ==== lane-B:bs begin ====
// ==== lane-B:bs end ====
// ==== lane-C begin ====
// ==== lane-C end ====

// ==== lane-C:cf begin ====
X(ScreenSpaceShadowFeature, "ScreenShadow")   // W2-C4: LS-03 の結果を AfterDepthPrepass で t11 の差し込み口へ渡す
// ==== lane-C:cf end ====
// ==== lane-D begin ====
// ==== lane-D end ====
