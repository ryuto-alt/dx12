# fsr_compare: FSR 3.1.6 との比較ハーネス（オフライン。出荷しない。W2-BD-B7）。
# ルートの CMakeLists.txt から add_subdirectory しない（出荷するターゲットへリンクしない約束）。単独で:
#   cmake -S third_party/fsr_compare -B build/fsr_compare -DUNO_FSR_SDK_DIR=<FidelityFX-SDK 2.4.0 のフォルダ>
# 状態: 本体は未実装（README.md の「状態」）。SDK の場所が無ければ何も建てない。
cmake_minimum_required(VERSION 3.20)
project(fsr_compare LANGUAGES CXX)

set(UNO_FSR_SDK_DIR "" CACHE PATH "FidelityFX SDK 2.4.0（自分で取得。リポジトリへ入れない）")
if(NOT UNO_FSR_SDK_DIR OR NOT EXISTS "${UNO_FSR_SDK_DIR}/upscalers/fsr3")
    message(STATUS "fsr_compare: UNO_FSR_SDK_DIR が無い / upscalers/fsr3 が見つからないので、何も建てません。")
    return()
endif()
message(STATUS "fsr_compare: SDK = ${UNO_FSR_SDK_DIR}（ハーネスの本体は未実装。README.md を参照）")
