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

# --- L13: テスト exe のプリコンパイル済みヘッダー(PCH) ---
# テスト exe(約 270 本・454 TU)は PCH 無しで、TU ごとに windows.h / entt / spdlog / nlohmann-json / imgui を
# パースしていた(直列 2100 秒)。ライブラリ側と同じ src/pch.h を OBJECT ライブラリ UnoTestPch で 1 回だけ作り、
# 条件に合う exe は target_precompile_headers(<t> REUSE_FROM UnoTestPch) で共有する。
#   条件(どれか欠けたら従来どおり PCH 無し): ソースが全部 .cpp / DX12_COMPILE_OPTIONS(/bigobj 含む)と DX12_COMPILE_DEFS が
#   全部付いている(=エンジンと同じフラグ。UnoTestPch も同じフラグ) / /fsanitize・/Zi を使わない / プロパティ UNO_NO_TEST_PCH が無い。
#   テスト側の追加の -D(パスの文字列など)は PCH の中身に影響しないので許す。
#   -DUNO_TEST_PCH=OFF で全部やめる。スタンドアロン構成(cmake -S tests)はこのファイルを通らないので影響なし。
option(UNO_TEST_PCH "テスト exe が共通の PCH(UnoTestPch)を使う" ON)
if(DX12_BUILD_TESTS AND UNO_TEST_PCH AND TARGET Core AND TARGET Scene)
    add_library(UnoTestPch OBJECT "${CMAKE_SOURCE_DIR}/tests/test_pch_stub.cpp")
    target_link_libraries(UnoTestPch PRIVATE Core)   # spdlog / entt / nlohmann / imgui のインクルードパス(PUBLIC で来る)
    target_compile_options(UnoTestPch PRIVATE ${DX12_COMPILE_OPTIONS})
    target_compile_definitions(UnoTestPch PRIVATE ${DX12_COMPILE_DEFS})
    target_precompile_headers(UnoTestPch PRIVATE "${CMAKE_SOURCE_DIR}/src/pch.h")
    if(NOT DX12_TEST_DEBUGINFO)
        # テスト exe(L4)と同じ: Release はデバッグ情報なし。PCH とそれを使う TU でデバッグ情報の種類を揃える
        set_property(TARGET UnoTestPch PROPERTY MSVC_DEBUG_INFORMATION_FORMAT "$<$<CONFIG:Debug>:Embedded>")
    endif()

    uno_collect_targets("${CMAKE_SOURCE_DIR}/tests" _uno_pch_cands)
    set(_uno_pch_used 0)
    set(_uno_pch_skipped "")
    foreach(_t IN LISTS _uno_pch_cands)
        get_target_property(_type ${_t} TYPE)
        if(NOT _type STREQUAL "EXECUTABLE")
            continue()
        endif()
        get_target_property(_opts ${_t} COMPILE_OPTIONS)
        get_target_property(_defs ${_t} COMPILE_DEFINITIONS)
        get_target_property(_srcs ${_t} SOURCES)
        get_target_property(_optout ${_t} UNO_NO_TEST_PCH)
        set(_ok TRUE)
        if(_optout)
            set(_ok FALSE)
        endif()
        foreach(_o IN LISTS DX12_COMPILE_OPTIONS)
            if(NOT _opts OR NOT "${_o}" IN_LIST _opts)
                set(_ok FALSE)
            endif()
        endforeach()
        foreach(_d IN LISTS DX12_COMPILE_DEFS)
            if(NOT _defs OR NOT "${_d}" IN_LIST _defs)
                set(_ok FALSE)
            endif()
        endforeach()
        foreach(_o IN LISTS _opts)
            if("${_o}" MATCHES "fsanitize|^/Zi$|^/Z7$")
                set(_ok FALSE)
            endif()
        endforeach()
        foreach(_s IN LISTS _srcs)
            if(NOT "${_s}" MATCHES "\\.cpp$")
                set(_ok FALSE)
            endif()
        endforeach()
        if(_ok)
            target_precompile_headers(${_t} REUSE_FROM UnoTestPch)
            math(EXPR _uno_pch_used "${_uno_pch_used} + 1")
        else()
            list(APPEND _uno_pch_skipped ${_t})
        endif()
    endforeach()
    list(LENGTH _uno_pch_skipped _uno_pch_skipped_n)
    message(STATUS "テスト PCH: ${_uno_pch_used} 本が UnoTestPch を共有、${_uno_pch_skipped_n} 本は対象外")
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
