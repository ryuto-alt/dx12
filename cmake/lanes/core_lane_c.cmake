# core のレーン C 用の追加ソース。
# 自分のレーンのファイルだけを編集する（他レーンのファイルは触らない）。
target_sources(Core PRIVATE
    ${CMAKE_SOURCE_DIR}/src/core/QualityPresetApply.cpp
)

# ==== lane-C:cf begin ====
# CF（W2 の副レーン）の追加ソースはここへ足す（入れ子にしない）。
target_sources(Core PRIVATE
    ${CMAKE_SOURCE_DIR}/src/core/ApplicationScreenShadow.cpp   # W2-C4: AppAccess::ScreenSpaceShadowRun の本体
)
# ==== lane-C:cf end ====

# ==== lane-C:sl begin ====
# SL（シーン切替の高速化 L1。docs/SCENE_LOAD_UNOPAK_DESIGN.md）の追加ソースはここへ足す（入れ子にしない）。
target_sources(Core PRIVATE
    ${CMAKE_SOURCE_DIR}/src/core/jobs/JobSystem.cpp   # §4.1 汎用ジョブ（優先度 / JobHandle / Then / WhenAll / Background の本数上限）。tests/jobs_test.cpp
    ${CMAKE_SOURCE_DIR}/src/core/loading/SceneLoadPipeline.cpp   # §3 S0〜S6 の状態機械の骨組み（既存の読み込み経路を包むだけ。挙動は変えない）
)
# ==== lane-C:sl end ====
