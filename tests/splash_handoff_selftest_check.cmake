# 起動画面の引き継ぎ（W2 BD-B5）の実窓コードの検査: --splash-selftest（窓を表示しない。飛行窓は作って描くが ShowWindow しない）に --handoff-rect を与え、
# phase の順序（1 → 2 → 3）・重なった時刻の誤差（0.5px 以内）・飛行窓の VRAM（増分 30MB 以下・終了後に戻る）・Reduce Motion（飛ばない）を RESULT: OK で確かめる。
# DComp が使えない環境（縮退）でも完走すること。使い方: cmake -DENGINE=<DX12Engine.exe> -DOUT=<dir> -P splash_handoff_selftest_check.cmake
file(REMOVE_RECURSE "${OUT}")

function(run_selftest name)
    execute_process(COMMAND "${ENGINE}" --splash-selftest "${OUT}/${name}" ${ARGN}
                    RESULT_VARIABLE rc OUTPUT_VARIABLE so ERROR_VARIABLE se TIMEOUT 120)
    if(NOT EXISTS "${OUT}/${name}/selftest.txt")
        message(FATAL_ERROR "selftest ${name}: selftest.txt が無い rc=${rc}\n${so}\n${se}")
    endif()
    file(READ "${OUT}/${name}/selftest.txt" txt)
    if(NOT rc EQUAL 0 OR NOT txt MATCHES "RESULT: OK")
        message(FATAL_ERROR "selftest ${name} が失敗 rc=${rc}\n${txt}")
    endif()
    set(LAST_JSON "${OUT}/${name}/selftest.json" PARENT_SCOPE)
endfunction()

# 速い経路（Finish の前に目標を渡す）と、遅着（Finish の 3,000ms 後 = ロックの後）。左のモニタ（x < 0）。DPI 1.5
run_selftest(fast --handoff-rect 8,4,16,16)
file(READ "${LAST_JSON}" j)
string(JSON hp GET "${j}" handoff finalPhase)
string(JSON hpath GET "${j}" handoff path)
string(JSON hskip GET "${j}" handoff envSkip)
if(hskip)
    message(STATUS "SKIP(環境): DComp が使えず、飛行の検査は行っていない（finalPhase=${hp} path=${hpath}）")
else()
    # DComp がある環境では、飛行窓が出て速い経路（path=1）で phase 3 まで完走すること。沈黙の縮退（-1）は失敗
    string(JSON hfw GET "${j}" handoff flightWindowCreated)
    if(NOT hp EQUAL 3 OR NOT hpath EQUAL 1 OR NOT hfw)
        message(FATAL_ERROR "速い経路が飛ばなかった: finalPhase=${hp}（3 のはず） path=${hpath}（1 のはず） flightWindowCreated=${hfw}")
    endif()
endif()
# 左のモニタ（x < 0）の検査は、実際に x < 0 のモニタがある PC だけで行う（単一モニタ / 主モニタが左端の PC では環境スキップ）
set(_min_x 0)
execute_process(COMMAND powershell -NoProfile -NonInteractive -Command
                "Add-Type -AssemblyName System.Windows.Forms; ([System.Windows.Forms.Screen]::AllScreens | ForEach-Object { $_.Bounds.X } | Measure-Object -Minimum).Minimum"
                RESULT_VARIABLE _mrc OUTPUT_VARIABLE _mout ERROR_QUIET TIMEOUT 30)
if(_mrc EQUAL 0)
    string(STRIP "${_mout}" _mout)
    if(_mout MATCHES "^-?[0-9]+$")
        set(_min_x "${_mout}")
    endif()
endif()
if(_min_x LESS 0)
    run_selftest(left --handoff-rect -1892,4,16,16)
else()
    message(STATUS "SKIP(環境): x < 0 のモニタが無いので left（負の座標）の検査は行わない（最小の左端 x=${_min_x}）")
endif()
run_selftest(dpi15 --dpi-scale 1.5 --handoff-rect 12,6,24,24,1.5)
run_selftest(reduce --handoff-rect 8,4,16,16 --reduce-motion)
file(READ "${LAST_JSON}" jr)
string(JSON rp GET "${jr}" handoff path)
if(NOT rp EQUAL 5)
    message(FATAL_ERROR "Reduce Motion のはずが path=${rp}")
endif()
# 目標が来ない: 縮退して完走（ピンも飛行窓も無し）
run_selftest(never --handoff-rect 8,4,16,16 --handoff-at-ms 100000)
file(READ "${LAST_JSON}" jn)
string(JSON np GET "${jn}" handoff path)
if(NOT np EQUAL 4)
    message(FATAL_ERROR "目標が来ないのに縮退していない path=${np}")
endif()
message(STATUS "splash handoff selftest OK")
