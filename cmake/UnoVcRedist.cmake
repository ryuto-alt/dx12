# VC++ ランタイム（CRT）のアプリローカル配置。
#
# なぜ要るか: GameRuntime.exe / DX12Engine.exe / fmt.dll などは MSVCP140.dll・VCRUNTIME140.dll・VCRUNTIME140_1.dll に
# 動的リンクする。VC++ 再頒布パッケージが入っていない PC では、そのままだと起動すらできない。
# 静的 CRT（/MT）へ切り替えると vcpkg の triplet を全部作り直すことになるため、Microsoft が許可している
# 「アプリローカル配置」（Visual Studio の VC\Redist\MSVC\<版>\x64\Microsoft.VC14x.CRT\ にある DLL を exe の隣へ置く）を使う。
#
# 再頒布条件: Microsoft.VC14x.CRT フォルダの DLL は Visual Studio の「再頒布可能ファイル一覧（REDIST.TXT）」に載るもの。
# debug_nonredist（msvcp140d.dll など）は再頒布できないので、ここでは一切扱わない。
#
# 見つからないときは警告だけを出してビルドは止めない（その PC では配布物が VC++ 再頒布パッケージ頼みになる）。
#
# 使い方: include(cmake/UnoVcRedist.cmake) → uno_bundle_vc_crt(DX12Engine GameRuntime)
#         ターゲット UnoVcCrt が CRT の DLL を最初のターゲットの exe の隣へ置き、引数の各ターゲットはそれに依存する。

# CRT の DLL がある x64 の Microsoft.VC14x.CRT フォルダを返す（無ければ空）。
function(uno_find_vc_crt_dir out_var)
    set(_candidates "")
    # 1) vcvars64.bat が設定する VCToolsRedistDir（末尾に \ が付く）
    if(DEFINED ENV{VCToolsRedistDir} AND NOT "$ENV{VCToolsRedistDir}" STREQUAL "")
        file(TO_CMAKE_PATH "$ENV{VCToolsRedistDir}" _env_redist)
        list(APPEND _candidates "${_env_redist}")
    endif()
    # 2) コンパイラのパスから辿る: <VS>/VC/Tools/MSVC/<版>/bin/Host*/x64/cl.exe → <VS>/VC/Redist/MSVC/<版>/
    if(CMAKE_CXX_COMPILER)
        get_filename_component(_cl_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
        set(_vc_root "${_cl_dir}")
        foreach(_i RANGE 6)
            get_filename_component(_name "${_vc_root}" NAME)
            if(_name STREQUAL "Tools")
                get_filename_component(_vc_root "${_vc_root}" DIRECTORY)   # <VS>/VC
                file(GLOB _redist_versions LIST_DIRECTORIES true "${_vc_root}/Redist/MSVC/[0-9]*")
                list(SORT _redist_versions COMPARE NATURAL ORDER DESCENDING)
                list(APPEND _candidates ${_redist_versions})
                break()
            endif()
            get_filename_component(_vc_root "${_vc_root}" DIRECTORY)
        endforeach()
    endif()

    foreach(_redist IN LISTS _candidates)
        file(GLOB _crt_dirs LIST_DIRECTORIES true "${_redist}/x64/Microsoft.VC*.CRT")
        list(SORT _crt_dirs COMPARE NATURAL ORDER DESCENDING)
        foreach(_d IN LISTS _crt_dirs)
            if(IS_DIRECTORY "${_d}" AND EXISTS "${_d}/vcruntime140.dll")
                set(${out_var} "${_d}" PARENT_SCOPE)
                return()
            endif()
        endforeach()
    endforeach()
    set(${out_var} "" PARENT_SCOPE)
endfunction()

function(uno_bundle_vc_crt)
    if(NOT MSVC)
        return()   # MSVC 以外には関係しない。Debug 構成かどうかは、コピーの実行時に $<CONFIG> で判定する（UnoCopyVcRuntime.cmake）
    endif()
    uno_find_vc_crt_dir(_crt_dir)
    if(NOT _crt_dir)
        message(WARNING "VC++ ランタイム(Microsoft.VC14x.CRT)が見つからないため exe の隣へ同梱しません。"
                        "VC++ 再頒布パッケージの無い PC では配布物が起動しません。"
                        "vcvars64.bat を通すか、Visual Studio の VC\\Redist\\MSVC を確認してください。")
        return()
    endif()
    message(STATUS "VC++ CRT (app-local): ${_crt_dir}")
    set(UNO_VC_CRT_DIR "${_crt_dir}" CACHE INTERNAL "VC++ CRT redist dir")

    # OpenMP ランタイム（vcomp140.dll）: DirectXTex.dll が使う。同じ Redist の Microsoft.VC14x.OpenMP フォルダにある（再頒布可）。
    get_filename_component(_x64_dir "${_crt_dir}" DIRECTORY)
    file(GLOB _omp_dirs LIST_DIRECTORIES true "${_x64_dir}/Microsoft.VC*.OpenMP")
    set(_omp_dir "")
    foreach(_d IN LISTS _omp_dirs)
        if(EXISTS "${_d}/vcomp140.dll")
            set(_omp_dir "${_d}")
            break()
        endif()
    endforeach()
    if(_omp_dir)
        message(STATUS "VC++ OpenMP (app-local): ${_omp_dir}")
    else()
        message(WARNING "vcomp140.dll(Microsoft.VC14x.OpenMP)が見つからないため同梱しません。DirectXTex.dll が VC++ 再頒布パッケージ頼みになります。")
    endif()

    list(GET ARGN 0 _first)
    # ★Debug 構成の判定は $<CONFIG>（CFG）で行う。CMAKE_BUILD_TYPE は Visual Studio など複数構成のジェネレータでは空。
    set(_cmds COMMAND ${CMAKE_COMMAND} -DSRC=${_crt_dir} -DDST=$<TARGET_FILE_DIR:${_first}> -DCFG=$<CONFIG>
              -P ${CMAKE_SOURCE_DIR}/cmake/UnoCopyVcRuntime.cmake)
    if(_omp_dir)
        list(APPEND _cmds COMMAND ${CMAKE_COMMAND} -DSRC=${_omp_dir} -DDST=$<TARGET_FILE_DIR:${_first}> -DCFG=$<CONFIG>
                          -P ${CMAKE_SOURCE_DIR}/cmake/UnoCopyVcRuntime.cmake)
    endif()
    add_custom_target(UnoVcCrt ALL ${_cmds}
        COMMENT "Bundling VC++ CRT (app-local) next to ${_first}.exe")
    foreach(_t IN LISTS ARGN)
        add_dependencies(${_t} UnoVcCrt)
    endforeach()
endfunction()
