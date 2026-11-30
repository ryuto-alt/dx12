# gui のレーン A 用の追加ソース。
# 自分のレーンのファイルだけを編集する（他レーンのファイルは触らない）。
target_sources(Gui PRIVATE
    uitests/lane_a.cpp
    ${CMAKE_SOURCE_DIR}/src/editor/ThemeGraphite.cpp   # Graphite Gauge の Spec（W1 A2）。ImGuiManager と同じ Gui に置き、テスト exe も引く
    ${CMAKE_SOURCE_DIR}/src/editor/UiMotion.cpp   # ui::anim（W1 A4）。Gui に置き、テスト exe とエディタの両方が引く
    ${CMAKE_SOURCE_DIR}/src/editor/UiTokens.cpp   # 直書き色の置き場（W2 A9。パネルの色は ui::tok::K で引く）
)

# ==== lane-A:av begin ====
# AV（W2 の副レーン）の追加ソースはここへ足す（入れ子にしない）。
target_sources(Gui PRIVATE
    uitests/lane_a_av.cpp   # W2-A5 grid_overlay
)
# ==== lane-A:av end ====
