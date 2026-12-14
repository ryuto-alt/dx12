# scripting のレーン C 用の追加ソース。
# 自分のレーンのファイルだけを編集する（他レーンのファイルは触らない）。
target_sources(Scripting PRIVATE
    debugger/LuaDebugger.cpp         # Lua デバッガのコア（D4。docs/LUA_DEBUGGER.md。tests/lua_debugger_test.cpp）
    debugger/LuaDebuggerStore.cpp    # .uno/debugger.json の保存・読み込み
)
