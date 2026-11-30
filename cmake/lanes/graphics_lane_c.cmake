# graphics のレーン C 用の追加ソース。
# 自分のレーンのファイルだけを編集する（他レーンのファイルは触らない）。
target_sources(Graphics PRIVATE
)

# ==== lane-C:cf begin ====
# CF（W2 の副レーン）の追加ソースはここへ足す（入れ子にしない）。
target_sources(Graphics PRIVATE
    ${CMAKE_SOURCE_DIR}/src/graphics/VramBudget.cpp   # W2-CF3
    ${CMAKE_SOURCE_DIR}/src/graphics/PsoCache.cpp     # W2-CF1
    ${CMAKE_SOURCE_DIR}/src/graphics/BarrierBatch.cpp   # W2-CF2
    ${CMAKE_SOURCE_DIR}/src/graphics/UploadRing.cpp   # W2-CF4
)
# ==== lane-C:cf end ====
