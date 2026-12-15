# scene のレーン C 用の追加ソース。
# 自分のレーンのファイルだけを編集する（他レーンのファイルは触らない）。
target_sources(Scene PRIVATE
    SphereSubdivSerializer.cpp   # W1-C13: 球の分割数（"sphereSubdiv"）の保存 / 読み込み / Undo
    SunDiskSerializer.cpp        # W2-C9: 太陽の円盤（"sunDisk"）の保存 / 読み込み / Undo
    AreaLightSerializer.cpp      # W3-C4: 面光源（"areaLight"）の保存 / 読み込み / Undo
    ${CMAKE_SOURCE_DIR}/src/scene/SceneShadingSerializerLaneC.cpp
    ${CMAKE_SOURCE_DIR}/src/scene/SceneSettingsV2.cpp         # W2-C2: settingsV2
)
