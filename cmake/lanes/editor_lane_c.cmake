# editor のレーン C 用の追加ソース。
# 自分のレーンのファイルだけを編集する（他レーンのファイルは触らない）。
target_sources(Editor PRIVATE
    panels/inspector/SunDiskSection.cpp   # W2-C9 / RQ-C5: インスペクターの節（太陽の円盤）
    panels/LuaProfileView.cpp             # Lua のスクリプト別処理時間の表（コンソールの「Lua 時間」。E-08）
    ScriptEditorOpen.cpp                  # エラーの file:line から外部エディタを開く（E-10。tests/script_editor_launch_test.cpp）
)
