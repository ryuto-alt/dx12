# project のレーン D 用の追加ソース。
# 自分のレーンのファイルだけを編集する（他レーンのファイルは触らない）。
target_sources(ProjectLib PRIVATE
    ${CMAKE_SOURCE_DIR}/src/project/GitOpsLogic.cpp   # Git 段階 2: 退避・破棄・マージドライバ・印の純関数
    ${CMAKE_SOURCE_DIR}/src/project/GitOps.cpp        # Git 段階 2: ステージ・破棄・退避・履歴・競合解決の本体（MCP からも使う）
    ${CMAKE_SOURCE_DIR}/src/project/LuaRecipes.cpp    # Lua のレシピ集（回転・追従・体力・ドア・トリガー + テスト。E-16）
)
