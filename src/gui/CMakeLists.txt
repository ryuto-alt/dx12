find_package(imgui CONFIG REQUIRED)

add_library(Gui STATIC
    ImGuiManager.cpp
    VirtualInputImGui.cpp      # 仮想入力モード（ImGui への流し込み / 仮想カーソル / ウィンドウ探索）
    ImGuizmo.cpp
    UiTestHarness.cpp
    DeepDiagnostics.cpp
    # UI v2（A+ の自前レンダラー。R0 = 土台。既定 OFF）
    uiv2/UiShapes.cpp          # 形の層（ImDrawList のコールバックで SDF 図形のバッチを差し込む CPU 側）
    uiv2/UiV2Renderer.cpp      # 形の層の GPU 側（PSO・アップロード・GPU 計測）
    uiv2/UiV2Guard.cpp         # 描く前に 0 / 範囲外のアドレス・ハンドルを弾く（純ロジック）
    uiv2/UiV2Motion.cpp        # ImGuiID ごとの補間ストア
    uiv2/UiV2Icons.cpp         # アイコンのアトラス（73 個 × 16/20/24/32）
    uiv2/UiV2LargeIcons.cpp    # R2: 大アイコン（色つき PNG）の読み込みと表示
    uiv2/UiV2Gallery.cpp       # ギャラリー窓（開発用）
    uiv2/UiV2Theme.cpp         # R1: エディタのテーマ上書き（トークン・基準スタイル・密度）
)

# ImGuizmo はサードパーティコードなので警告抑制。
# PCH も外す: PCH は /W4 でコンパイルされるため、PCH 内 imgui ヘッダのテンプレートを
# ImGuizmo が実体化すると C4245 が /W0 でも漏れて /WX で止まる。
set_source_files_properties(ImGuizmo.cpp PROPERTIES
    COMPILE_FLAGS "/W0"
    SKIP_PRECOMPILE_HEADERS ON)

target_include_directories(Gui PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
# UiTestHarness(エンジン診断)は core/Application.h と editor/EditorContext.h を読む＝
# entt / DirectXMath / ecs のヘッダが要る。ECS はそれらを PUBLIC で持つ（Gui は参照しない＝循環しない）。
# DeepDiagnostics(超詳細診断)は TextureLoader/ModelLoader/ShaderRegistry を直接叩くので Resource も要る
# （Resource → Gui の依存は無いので循環しない）。
target_link_libraries(Gui PUBLIC Graphics imgui::imgui ECS PRIVATE Resource)

if(MSVC)
    target_compile_options(Gui PRIVATE ${DX12_COMPILE_OPTIONS})
    target_compile_definitions(Gui PRIVATE ${DX12_COMPILE_DEFS})
endif()

# レーン別の追加ソース（中身は各レーンが書く。OPTIONAL は付けない＝読み忘れを検出するため）
include(${CMAKE_SOURCE_DIR}/cmake/lanes/gui_lane_a.cmake)
include(${CMAKE_SOURCE_DIR}/cmake/lanes/gui_lane_b.cmake)
include(${CMAKE_SOURCE_DIR}/cmake/lanes/gui_lane_c.cmake)
include(${CMAKE_SOURCE_DIR}/cmake/lanes/gui_lane_d.cmake)
