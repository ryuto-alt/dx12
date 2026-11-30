# L3: Core を Core(= CoreBase)と CoreApp に分けた後始末。ルート CMakeLists.txt の末尾から include する(tests/ を処理した後)。
# 分け方は src/core/CMakeLists.txt の末尾を参照。
#
# エンジン本体と同じ「全部のライブラリ」(Core Gui Editor ProjectLib)をリンクするテストは、Application を呼ぶ層
# (McpUndoTrack.cpp など)を引くので CoreApp も要る。tests/CMakeLists.txt を直さず、ここで機械的に足す
# (将来同じ形のテストが増えても自動で対象になる)。Core だけ / 一部のライブラリだけのテストは CoreApp をリンクしない
# = Application*.cpp を変えてもリンクし直しにならない。
if(NOT TARGET CoreApp OR NOT DX12_BUILD_TESTS)
    return()
endif()
function(uno_core_split_collect dir out)
    get_property(_t DIRECTORY "${dir}" PROPERTY BUILDSYSTEM_TARGETS)
    get_property(_subs DIRECTORY "${dir}" PROPERTY SUBDIRECTORIES)
    foreach(_s IN LISTS _subs)
        uno_core_split_collect("${_s}" _st)
        list(APPEND _t ${_st})
    endforeach()
    set(${out} "${_t}" PARENT_SCOPE)
endfunction()
uno_core_split_collect("${CMAKE_SOURCE_DIR}/tests" _uno_split_tests)
foreach(_t IN LISTS _uno_split_tests)
    get_target_property(_type ${_t} TYPE)
    if(NOT _type STREQUAL "EXECUTABLE")
        continue()
    endif()
    get_target_property(_libs ${_t} LINK_LIBRARIES)
    if(_libs AND "Core" IN_LIST _libs AND "Gui" IN_LIST _libs AND "Editor" IN_LIST _libs AND "ProjectLib" IN_LIST _libs)
        target_link_libraries(${_t} PRIVATE CoreApp)
    endif()
endforeach()
