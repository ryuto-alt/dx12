# レーン A のシェーダ登録（ルート CMakeLists.txt の DXC 区画から include される。W05-16 で配線）。
# 自分のブロックの中にだけ足す（ブロックの外は書き換えない）。
# ==== lane-A:shaders begin ====
# UI v2（R0）: 形の層。ImDrawList のコールバックから SDF 図形のバッチを描く（src/gui/uiv2/UiV2Renderer.cpp）。
uno_shader(NAME UiShapes_VS FILE editor/UiShapes.hlsl ENTRY VSMain PROFILE vs_6_0 NEW)
uno_shader(NAME UiShapes_PS FILE editor/UiShapes.hlsl ENTRY PSMain PROFILE ps_6_0 NEW)
# ==== lane-A:shaders end ====

# ==== lane-A:av begin ====
# AV（W2 の副レーン）のシェーダ登録はここへ足す（lane-A:shaders の外・兄弟。入れ子にしない）。
# W2-A5: 床グリッド（ポスト後のオーバーレイ）。NEW = -HV 2021 -WX。旧の IconBillboard / ForwardGrid の登録は変えない。
uno_shader(NAME EditorGrid_VS FILE editor/EditorGrid.hlsl ENTRY VSMain PROFILE vs_6_0 NEW)
uno_shader(NAME EditorGrid_PS FILE editor/EditorGrid.hlsl ENTRY PSMain PROFILE ps_6_0 NEW)
# W2-A6: ビューポートのアイコン（SDF）と補助線（幅つき AA）。IconBillboard.hlsl と、その登録（ShaderManifest.cmake）は変えない。
uno_shader(NAME IconSdf_VS FILE editor/IconSdf.hlsl ENTRY VSMain PROFILE vs_6_0 NEW)
uno_shader(NAME IconSdf_PS FILE editor/IconSdf.hlsl ENTRY PSMain PROFILE ps_6_0 NEW)
uno_shader(NAME EditorLines_VS FILE editor/EditorLines.hlsl ENTRY VSMain PROFILE vs_6_0 NEW)
uno_shader(NAME EditorLines_PS FILE editor/EditorLines.hlsl ENTRY PSMain PROFILE ps_6_0 NEW)
# ==== lane-A:av end ====
