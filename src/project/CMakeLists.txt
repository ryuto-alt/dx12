# Git 機能強化 段階 2 の UI を持たない純ロジック（テキスト差分・シーン差分・シーンの 3-way マージ・履歴グラフ・
# マージドライバの入口）。GPU・窓を使わないので、テストはこの小さなライブラリだけにリンクする。
add_library(GitLogicLib STATIC
    TextDiff.cpp
    SceneDiff.cpp
    SceneMerge.cpp
    SceneMergeDriver.cpp
    GitHistoryGraph.cpp
)
target_include_directories(GitLogicLib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(GitLogicLib PUBLIC Core Scene)
if(MSVC)
    target_compile_options(GitLogicLib PRIVATE ${DX12_COMPILE_OPTIONS})
    target_compile_definitions(GitLogicLib PRIVATE ${DX12_COMPILE_DEFS})
endif()

add_library(ProjectLib STATIC
    Project.cpp
    ProjectTemplates.cpp
    ProjectManager.cpp
    GitIntegration.cpp
    GitParse.cpp
    GitStatusService.cpp
)

target_include_directories(ProjectLib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(ProjectLib PUBLIC Core Gui GitLogicLib PRIVATE Ole32 Shell32)

if(MSVC)
    target_compile_options(ProjectLib PRIVATE ${DX12_COMPILE_OPTIONS})
    target_compile_definitions(ProjectLib PRIVATE ${DX12_COMPILE_DEFS})
endif()

# レーン別の追加ソース（中身は各レーンが書く。OPTIONAL は付けない＝読み忘れを検出するため）
include(${CMAKE_SOURCE_DIR}/cmake/lanes/project_lane_a.cmake)
include(${CMAKE_SOURCE_DIR}/cmake/lanes/project_lane_b.cmake)
include(${CMAKE_SOURCE_DIR}/cmake/lanes/project_lane_c.cmake)
include(${CMAKE_SOURCE_DIR}/cmake/lanes/project_lane_d.cmake)
