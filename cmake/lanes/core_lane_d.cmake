# core のレーン D 用の追加ソース。
# 自分のレーンのファイルだけを編集する（他レーンのファイルは触らない）。
target_sources(Core PRIVATE
    ${CMAKE_SOURCE_DIR}/src/core/ApplicationGitUi.cpp
    ${CMAKE_SOURCE_DIR}/src/core/ApplicationLuaDebug.cpp   # D4 Lua デバッガのホスト（停止中の 1 フレーム）と MCP lua_debug
)
