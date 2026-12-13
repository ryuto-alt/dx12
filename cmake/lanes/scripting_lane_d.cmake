# scripting のレーン D 用の追加ソース。
# 自分のレーンのファイルだけを編集する（他レーンのファイルは触らない）。
target_sources(Scripting PRIVATE
    ScriptProfile.cpp       # スクリプト別・コールバック別の処理時間の集計（E-08。tests/lua_profile_test.cpp）
)
