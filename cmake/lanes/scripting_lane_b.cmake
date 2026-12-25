# scripting のレーン B 用の追加ソース。
# 自分のレーンのファイルだけを編集する（他レーンのファイルは触らない）。
target_sources(Scripting PRIVATE
    LuaBindingRegistry.cpp
    bind/Post.cpp
    bind/TaaV2.cpp
    bind/PhysicalCamera.cpp   # W3-B6: physicalCamera.*
    ScriptVfxApi.cpp          # UnoFX: fx:spawn（1 回再生と当たり）
)
