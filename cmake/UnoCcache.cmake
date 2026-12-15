# ccache を全 worktree で共有して、コンパイル結果(obj)を使い回す。ルート CMakeLists.txt の project() 直後から include する。
#
#   -DUNO_CCACHE=OFF  で使わない(オプトアウト)。ccache が PATH に無ければ自動で何もしない。
#   -DUNO_CCACHE_DIR=<dir> でキャッシュの置き場を変える(既定: 環境変数 UNO_CCACHE_DIR > %USERPROFILE%/.cache/uno-ccache)。
#
# 設計(2026-12 に計測。docs/BUILD_SPEED.md):
#   - 置き場は全 worktree 共通の 1 か所(CCACHE_DIR)。別パスの worktree でも同じソース + 同じフラグなら命中する。
#   - CCACHE_BASEDIR = ユーザープロファイル(worktree も本体も配下)。コマンドラインとプリプロセス結果の絶対パスを
#     ビルドディレクトリからの相対に直してからハッシュするので、worktree のパスが違っても鍵が同じになる。
#     (本体 dx12\build\release と dx12-wt\<名前>\build\release はビルドディレクトリの深さが違うので、鍵が合うのは
#      同じ深さの worktree 同士。dx12-wt の下のレーン間はすべて同じ深さ)
#   - CCACHE_NOHASHDIR=1: カレントディレクトリ(=ビルドディレクトリ)をハッシュに入れない。
#   - sloppiness pch_defines,time_macros: PCH(/Yc /Yu。target_precompile_headers が作る)を使う TU も、
#     __TIME__ / __DATE__ を使わない TU もキャッシュする。
#   - デバッグ情報は /Z7(obj 埋め込み。ルートの CMAKE_MSVC_DEBUG_INFORMATION_FORMAT=Embedded)。/Zi は ccache が扱えない。
#     命中した obj にはキャッシュを作った worktree の絶対パスがデバッグ情報(と __FILE__)に残る。実行結果には影響しない。
#   - ccache.conf を CCACHE_DIR に書く。cl /showIncludes の接頭辞(日本語 OS では「メモ: インクルード ファイル:」)が
#     ccache の既定(英語)と違うと、命中した obj の include 一覧を ninja が受け取れず #deps 0 になる。
#     CMake が検出した接頭辞(CMAKE_CL_SHOWINCLUDES_PREFIX)をそのまま書く。
#   - 設定は launcher の `cmake -E env` で渡すので、ninja を直接叩いても、ninja の自動 re-configure でも同じ設定になる。

option(UNO_CCACHE "ccache でコンパイル結果を全 worktree 共有する(ccache があれば)" ON)
set(UNO_CCACHE_ACTIVE OFF)

if(NOT MSVC OR NOT UNO_CCACHE OR CMAKE_CXX_COMPILER_LAUNCHER)
    return()
endif()

# PATH に加えて %USERPROFILE%/tools/ccache も探す。古いシェル・ssh・タスクスケジューラなど、ユーザー PATH の更新前に
# 起動した環境から configure しても見つかるようにする(find_program は値が NOTFOUND のときは毎回探し直す)。
find_program(UNO_CCACHE_EXE ccache HINTS "$ENV{USERPROFILE}/tools/ccache")
if(NOT UNO_CCACHE_EXE)
    message(STATUS "ccache: OFF (ccache が PATH と %USERPROFILE%/tools/ccache に無い。-DUNO_CCACHE=OFF で警告を消せる)")
    return()
endif()

set(UNO_CCACHE_DIR "" CACHE PATH "ccache のキャッシュ置き場(空なら環境変数 UNO_CCACHE_DIR > %USERPROFILE%/.cache/uno-ccache)")
set(_uno_cc_dir "${UNO_CCACHE_DIR}")
if(NOT _uno_cc_dir AND DEFINED ENV{UNO_CCACHE_DIR})
    set(_uno_cc_dir "$ENV{UNO_CCACHE_DIR}")
endif()
if(NOT _uno_cc_dir)
    set(_uno_cc_dir "$ENV{USERPROFILE}/.cache/uno-ccache")
endif()
file(TO_CMAKE_PATH "${_uno_cc_dir}" _uno_cc_dir)

# base dir: ユーザープロファイル(worktree と本体の共通の親)。外にあるソースなら、ソースの親
set(_uno_cc_base "$ENV{USERPROFILE}")
file(TO_CMAKE_PATH "${_uno_cc_base}" _uno_cc_base)
string(FIND "${CMAKE_SOURCE_DIR}" "${_uno_cc_base}" _uno_cc_pos)
if(NOT _uno_cc_base OR NOT _uno_cc_pos EQUAL 0)
    get_filename_component(_uno_cc_base "${CMAKE_SOURCE_DIR}" DIRECTORY)
endif()
file(TO_NATIVE_PATH "${_uno_cc_base}" _uno_cc_base_native)
file(TO_NATIVE_PATH "${_uno_cc_dir}" _uno_cc_dir_native)

file(MAKE_DIRECTORY "${_uno_cc_dir}")
# ccache.conf: 無ければ書く。msvc_dep_prefix だけは構成のたびに最新へ(同じ値なら書き換えない)
set(_uno_cc_conf "${_uno_cc_dir}/ccache.conf")
set(_uno_cc_prefix "${CMAKE_CL_SHOWINCLUDES_PREFIX}")
string(STRIP "${_uno_cc_prefix}" _uno_cc_prefix)
set(_uno_cc_conf_text "# Uno Engine の全 worktree 共通。cmake/UnoCcache.cmake が書く(手で編集しても、構成のたびに msvc_dep_prefix 以外は保たれる)\n")
set(_uno_cc_user_extra "")
if(EXISTS "${_uno_cc_conf}")
    file(STRINGS "${_uno_cc_conf}" _uno_cc_old ENCODING UTF-8)
    foreach(_l IN LISTS _uno_cc_old)
        if(NOT _l MATCHES "^(#|msvc_dep_prefix|msvc_utf8|max_size|sloppiness|hash_dir|compression|base_dir)")
            string(APPEND _uno_cc_user_extra "${_l}\n")
        endif()
    endforeach()
endif()
string(APPEND _uno_cc_conf_text
    "max_size = 25G\n"
    "compression = true\n"
    "hash_dir = false\n"
    # ccache は MSVC のプリプロセスに -utf-8 を足す。/source-charset:utf-8 を持つ TU(assimp)では cl が D8016 で落ち、
    # その TU が全部 preprocessor_error → キャッシュ不可になる(実測 247 TU)。ソースは /utf-8 で扱っているので、足させない。
    "msvc_utf8 = false\n"
    "sloppiness = pch_defines,time_macros\n")
if(_uno_cc_prefix)
    string(APPEND _uno_cc_conf_text "msvc_dep_prefix = ${_uno_cc_prefix}\n")
endif()
string(APPEND _uno_cc_conf_text "${_uno_cc_user_extra}")
set(_uno_cc_old_text "")
if(EXISTS "${_uno_cc_conf}")
    file(READ "${_uno_cc_conf}" _uno_cc_old_text)
endif()
if(NOT _uno_cc_old_text STREQUAL _uno_cc_conf_text)
    file(WRITE "${_uno_cc_conf}" "${_uno_cc_conf_text}")
endif()

set(_uno_cc_launcher
    "${CMAKE_COMMAND}" -E env
    "CCACHE_DIR=${_uno_cc_dir_native}"
    "CCACHE_BASEDIR=${_uno_cc_base_native}"
    "CCACHE_NOHASHDIR=1"
    "${UNO_CCACHE_EXE}")
set(CMAKE_CXX_COMPILER_LAUNCHER "${_uno_cc_launcher}")
set(CMAKE_C_COMPILER_LAUNCHER "${_uno_cc_launcher}")
set(UNO_CCACHE_ACTIVE ON)
message(STATUS "ccache: ON (${UNO_CCACHE_EXE}, dir=${_uno_cc_dir}, base=${_uno_cc_base})")
