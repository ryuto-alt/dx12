# scripting のレーン D 用の追加ソース。
# 自分のレーンのファイルだけを編集する（他レーンのファイルは触らない）。
target_sources(Scripting PRIVATE
    ScriptProfile.cpp       # スクリプト別・コールバック別の処理時間の集計（E-08。tests/lua_profile_test.cpp）
    ScriptErrorInfo.cpp     # エラー文から file / line / stack を取り出す（E-10。tests/script_error_info_test.cpp）
    LuaTestRunner.cpp       # --lua-test: Lua のユニットテストの実行器（E-15。tests/lua_test_runner_test.cpp）
)
