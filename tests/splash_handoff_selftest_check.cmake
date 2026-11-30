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
if(NOT hp EQUAL 3 AND NOT hp EQUAL -1)
    message(FATAL_ERROR "速い経路の finalPhase=${hp}（3 か縮退 -1 のはず）")
endif()
run_selftest(left --handoff-rect -1892,4,16,16)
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
