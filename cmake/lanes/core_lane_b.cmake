# core のレーン B 用の追加ソース。
# 自分のレーンのファイルだけを編集する（他レーンのファイルは触らない）。
target_sources(Core PRIVATE
    ${CMAKE_SOURCE_DIR}/src/core/SplashGaugeRenderer.cpp   # 起動画面 Graphite Gauge の描画器（W1-BD3）
    ${CMAKE_SOURCE_DIR}/src/core/SplashFonts.cpp           # 起動画面の書体をメモリから読む（W1-BD10）
)

# ==== lane-B:bs begin ====
# BS（W2 の副レーン）の追加ソースはここへ足す（入れ子にしない）。
# ==== lane-B:bs end ====
