# sequencer のレーン A 用の追加ソース。
# 自分のレーンのファイルだけを編集する（他レーンのファイルは触らない）。
target_sources(SequencerCore PRIVATE
)

# ==== lane-A:av begin ====
# AV（W2 の副レーン）の追加ソースはここへ足す（入れ子にしない）。
# ==== lane-A:av end ====
