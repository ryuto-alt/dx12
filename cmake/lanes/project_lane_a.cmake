# project のレーン A 用の追加ソース。
# 自分のレーンのファイルだけを編集する（他レーンのファイルは触らない）。
target_sources(ProjectLib PRIVATE
    GhParse.cpp    # 段階 3 GitHub 連携: gh の --json の解析と画面の外の純ロジック
    GhClient.cpp   # 段階 3 GitHub 連携: gh の操作本体（窓を持たない。MCP からも呼べる）
    GitLfsLocks.cpp      # 段階 4-A LFS のファイルロック（一覧の解析・ロック/解除・裏のキャッシュ）
    GitCheckpoint.cpp    # 段階 4-B 保存点（一時インデックスで作業ツリーを refs/uno/checkpoints に記録）
    CommitSuggest.cpp    # 段階 4-C コミットメッセージの提案（規則）
    ConflictForecast.cpp # 段階 4-D 競合の予報
)

# ==== lane-A:av begin ====
# AV（W2 の副レーン）の追加ソースはここへ足す（入れ子にしない）。
# ==== lane-A:av end ====
