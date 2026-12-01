# core のレーン B 用の追加ソース。
# 自分のレーンのファイルだけを編集する（他レーンのファイルは触らない）。
target_sources(Core PRIVATE
    ${CMAKE_SOURCE_DIR}/src/core/SplashGaugeRenderer.cpp   # 起動画面 Graphite Gauge の描画器（W1-BD3）
    ${CMAKE_SOURCE_DIR}/src/core/SplashFonts.cpp           # 起動画面の書体をメモリから読む（W1-BD10）
)

# ==== lane-B:bs begin ====
# BS（W2 の副レーン）の追加ソースはここへ足す（入れ子にしない）。
# 起動画面の表示器（W2 BD-B3）: DirectComposition / ULW / 窓なし。dcomp.dll は LoadLibrary で引く（GameRuntime の delay-load と、Win11 だけの
# DCompositionWaitForCompositorClock の有無の判定のため。dcomp.lib にはリンクしない）。
target_sources(Core PRIVATE
    ${CMAKE_SOURCE_DIR}/src/core/SplashPresenter.cpp
    ${CMAKE_SOURCE_DIR}/src/core/ApplicationLazyFeatures.cpp   # 使わない描画機能の遅延初期化（W2-GR2。AppAccess::LazyFeatureAtInit / LazyFeaturesTick の本体）
    ${CMAKE_SOURCE_DIR}/src/core/SplashMaterialLayer.cpp   # 起動画面の質感の上乗せ層「リッチ」（W2 BD-B8。D2D の組み込みエフェクトだけ）
)
# UI 効果音の本体（W2 BD-B6）。エディタ専用: コードは CoreApp 共有なので GameRuntime のバイナリにも入るが、Application が !gameMode のときだけ Init する
# （editor バスのボイスも素材の読み込みも起きない）。素材（assets/editor/sounds/ui）は BuildGame の配布物に入らない（プロジェクトの assets だけを詰める）。
target_sources(Core PRIVATE
    ${CMAKE_SOURCE_DIR}/src/editor/EditorSfx.cpp
)
# ==== lane-B:bs end ====
