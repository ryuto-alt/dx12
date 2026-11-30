# ビルド / リンクを速くするための設定(描画結果・出荷物・DXIL は変えない)。ルート CMakeLists.txt の末尾から include する。
#
#  L4  テスト exe はデバッグ情報なしでリンクする(/DEBUG:NONE。テスト自身の TU も /Z7 をやめる)。
#      テストが落ちたときに関数名が必要なら、構成し直すときに -DDX12_TEST_DEBUGINFO=ON を渡す。
#      (Core などのライブラリの obj は従来どおり /Z7。リンカが /DEBUG:NONE のときに読み飛ばす)
#  L12 UnoAllNoGameRuntime: 「全部 - GameRuntime」。tools/build.ps1 -Tests -NoGameRuntime がこれを建てる(反復用)。
#      統合・build_game の UI テスト・ゲートは従来どおり build.ps1 -Tests(GameRuntime を含む)。
#  L9  UNO_DEV_LINK はルート CMakeLists.txt の冒頭(add_link_options の所)で見ている。

if(NOT MSVC)
    return()
endif()

option(DX12_TEST_DEBUGINFO "テスト exe もデバッグ情報(/Z7 + /DEBUG)付きでリンクする(既定 OFF = なし)" OFF)

# 指定ディレクトリ以下のターゲットを集める(EXCLUDE_FROM_ALL のディレクトリは辿らない)
function(uno_collect_targets dir out)
    get_property(_ex DIRECTORY "${dir}" PROPERTY EXCLUDE_FROM_ALL)
    if(_ex)
        set(${out} "" PARENT_SCOPE)
        return()
    endif()
    get_property(_t DIRECTORY "${dir}" PROPERTY BUILDSYSTEM_TARGETS)
    get_property(_subs DIRECTORY "${dir}" PROPERTY SUBDIRECTORIES)
    foreach(_s IN LISTS _subs)
        uno_collect_targets("${_s}" _st)
        list(APPEND _t ${_st})
    endforeach()
    set(${out} "${_t}" PARENT_SCOPE)
endfunction()

# --- L4 ---
if(DX12_BUILD_TESTS AND NOT DX12_TEST_DEBUGINFO)
    uno_collect_targets("${CMAKE_SOURCE_DIR}/tests" _uno_test_targets)
    foreach(_t IN LISTS _uno_test_targets)
        get_target_property(_type ${_t} TYPE)
        if(_type STREQUAL "EXECUTABLE")
            # Release だけ。Debug 構成は従来どおり(CMP0141 の Embedded = /Z7)
            set_property(TARGET ${_t} PROPERTY MSVC_DEBUG_INFORMATION_FORMAT "$<$<CONFIG:Debug>:Embedded>")
            target_link_options(${_t} PRIVATE "$<$<CONFIG:Release>:/DEBUG:NONE>" "$<$<CONFIG:Release>:/INCREMENTAL:NO>")
        endif()
    endforeach()
endif()

# --- L12 ---
uno_collect_targets("${CMAKE_SOURCE_DIR}" _uno_all_targets)
set(_uno_iter_deps "")
foreach(_t IN LISTS _uno_all_targets)
    if(_t STREQUAL "GameRuntime" OR _t STREQUAL "UnoAllNoGameRuntime")
        continue()
    endif()
    get_target_property(_type ${_t} TYPE)
    get_target_property(_exclude ${_t} EXCLUDE_FROM_ALL)
    if(_type STREQUAL "INTERFACE_LIBRARY" OR _exclude)
        continue()
    endif()
    list(APPEND _uno_iter_deps ${_t})
endforeach()
add_custom_target(UnoAllNoGameRuntime DEPENDS ${_uno_iter_deps})
