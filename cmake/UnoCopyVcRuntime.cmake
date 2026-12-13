# VC++ ランタイムの DLL をコピーする（UnoVcRedist.cmake の UnoVcCrt ターゲットから -P で呼ぶ）。
#   cmake -DSRC=<dir> -DDST=<dir> -DCFG=<構成名> -P cmake/UnoCopyVcRuntime.cmake
# Debug 構成では何もしない（Debug は開発機専用。デバッグ CRT は再頒布できないので、リリース用の DLL も混ぜない）。
# 構成の判定は生成時式 $<CONFIG> を CFG で受けるので、Visual Studio のような複数構成のジェネレータでも正しい。
if(CFG STREQUAL "Debug")
    return()
endif()
include("${CMAKE_CURRENT_LIST_DIR}/../tools/copy_runtime_dlls.cmake")
