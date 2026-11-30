# core のレーン A 用の追加ソース。
# 自分のレーンのファイルだけを編集する（他レーンのファイルは触らない）。
target_sources(Core PRIVATE
)

# ==== lane-A:av begin ====
# AV（W2 の副レーン）の追加ソースはここへ足す（入れ子にしない）。
target_sources(Core PRIVATE mcp/McpImageEncode.cpp)   # W2-A13: 画像の返却の縮小（WIC + ワーカー）
# ==== lane-A:av end ====
