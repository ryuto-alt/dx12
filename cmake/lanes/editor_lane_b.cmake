# editor のレーン B 用の追加ソース。
# 自分のレーンのファイルだけを編集する（他レーンのファイルは触らない）。
target_sources(Editor PRIVATE
    ${CMAKE_SOURCE_DIR}/src/editor/undo/ScriptPropertyUndo.cpp   # W05-14 Lua プロパティの Undo
    ${CMAKE_SOURCE_DIR}/src/editor/post/ColorGradingV2Ui.cpp     # W3-B0 / B4: ポストの窓のグレーディング V2 の節
    ${CMAKE_SOURCE_DIR}/src/editor/panels/inspector/PhysicalCameraSection.cpp   # W3-B6: インスペクターの節（物理カメラ）
    ${CMAKE_SOURCE_DIR}/src/editor/panels/inspector/VfxSection.cpp   # UnoFX: インスペクターの節（VfxComponent）
)
