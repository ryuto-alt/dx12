# project のレーン A 用の追加ソース。
# 自分のレーンのファイルだけを編集する（他レーンのファイルは触らない）。
target_sources(ProjectLib PRIVATE
    GhParse.cpp    # 段階 3 GitHub 連携: gh の --json の解析と画面の外の純ロジック
    GhClient.cpp   # 段階 3 GitHub 連携: gh の操作本体（窓を持たない。MCP からも呼べる）
)

# ==== lane-A:av begin ====
# AV（W2 の副レーン）の追加ソースはここへ足す（入れ子にしない）。
# ==== lane-A:av end ====
