# 起動画面の絵の質（W2 BD-B8）の実窓コードの検査: --splash-selftest（窓を表示しない）の JSON の style を確かめる。
#  ・設定ファイル（%APPDATA%/DX12Engine/editor_state.json の splashStyle）が無い状態の既定は "rich"
#  ・--splash-style standard → "standard" / --splash-style rich → "rich"（コマンドラインが設定より優先）
# 間隔の判定（interval verdict）などの実機の性能の項目はこの検査の対象外（RESULT が NG でも style だけを見る）。
# 使い方: cmake -DENGINE=<DX12Engine.exe> -DOUT=<dir> -P splash_style_selftest_check.cmake
file(REMOVE_RECURSE "${OUT}")

function(read_style name)
    execute_process(COMMAND "${ENGINE}" --splash-selftest "${OUT}/${name}" ${ARGN}
                    RESULT_VARIABLE rc OUTPUT_VARIABLE so ERROR_VARIABLE se TIMEOUT 120)
    if(NOT EXISTS "${OUT}/${name}/selftest.json")
        message(FATAL_ERROR "selftest ${name}: selftest.json が無い rc=${rc}\n${so}\n${se}")
    endif()
    file(READ "${OUT}/${name}/selftest.json" j)
    string(JSON st GET "${j}" style)
    set(LAST_STYLE "${st}" PARENT_SCOPE)
endfunction()

set(saved "")
if(DEFINED ENV{APPDATA} AND EXISTS "$ENV{APPDATA}/DX12Engine/editor_state.json")
    file(READ "$ENV{APPDATA}/DX12Engine/editor_state.json" es)
    if(es MATCHES "\"splashStyle\"")
        set(saved "set")
    endif()
endif()
if(NOT DEFINED ENV{UNO_SPLASH_STYLE} AND saved STREQUAL "")
    read_style(style_default)
    if(NOT LAST_STYLE STREQUAL "rich")
        message(FATAL_ERROR "設定ファイルの無い状態の既定が rich ではない: style=${LAST_STYLE}")
    endif()
else()
    message(STATUS "SKIP(環境): 設定ファイルか環境変数に絵の質の指定があるので、既定の検査は行わない")
endif()
read_style(style_standard --splash-style standard)
if(NOT LAST_STYLE STREQUAL "standard")
    message(FATAL_ERROR "--splash-style standard のはずが style=${LAST_STYLE}")
endif()
read_style(style_rich --splash-style rich)
if(NOT LAST_STYLE STREQUAL "rich")
    message(FATAL_ERROR "--splash-style rich のはずが style=${LAST_STYLE}")
endif()
message(STATUS "splash style selftest OK")
