# editor のレーン D 用の追加ソース。
# 自分のレーンのファイルだけを編集する（他レーンのファイルは触らない）。
target_sources(Editor PRIVATE
    ${CMAKE_SOURCE_DIR}/src/editor/panels/GitDiffPanel.cpp
    ${CMAKE_SOURCE_DIR}/src/editor/panels/GitHistoryPanel.cpp
    ${CMAKE_SOURCE_DIR}/src/editor/panels/GitSceneConflictPanel.cpp
    ${CMAKE_SOURCE_DIR}/src/editor/panels/LuaDebuggerPanel.cpp   # D4 Lua デバッガ窓
)
