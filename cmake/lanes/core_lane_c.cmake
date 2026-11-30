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
