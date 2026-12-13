# scripting のレーン A 用の追加ソース。
# 自分のレーンのファイルだけを編集する（他レーンのファイルは触らない）。
target_sources(Scripting PRIVATE
    ScriptConfig.cpp               # assets/scripting.json（hotReload / modulePaths）
    ScriptRequire.cpp              # require（assets/modules/・assets/lib/）
    ScriptPayload.cpp              # events:emit / entity:send の値の持ち運び（Entity・浅いテーブル）
    ScriptEngineModules.cpp        # 状態を保つホットリロード・require の依存追跡
    ScriptEngineEntityApi.cpp      # entityById / getScript / send / 親子 / instantiate
    bind/CallStyle.cpp             # mod.f(...) と mod:f(...) の両対応
)

# ==== lane-A:av begin ====
# AV（W2 の副レーン）の追加ソースはここへ足す（入れ子にしない）。
# ==== lane-A:av end ====
