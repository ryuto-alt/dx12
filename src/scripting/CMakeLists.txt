add_library(Scripting STATIC
    ScriptEngine.cpp
    # ScriptEngine.cpp(120 秒。sol2 の束縛)を並列にコンパイルするため、RegisterBindings 等の本体をテーマ別の TU へ分けた(共有物は ScriptEngineBindCommon.h)
    ScriptEngineBindCore.cpp
    ScriptEngineBindScene.cpp
    ScriptEngineBindGame.cpp
    ScriptEngineBindFx.cpp
    ScriptEngineBindDebugDraw.cpp   # D5: Lua の debug.line / sphere / box / arrow / text / text2d（tests/debug_draw_test.cpp）
    ScriptEngineBindPhysics.cpp
    ScriptEngineBindEventsNet.cpp
    ScriptEngineAi.cpp     # nav / 群衆 / Brain の Lua API
    ScriptAudioBindings.cpp   # Lua の audio（音の担当。ScriptEngine.cpp から分けて衝突を避ける）
    ScriptSaveBindings.cpp    # Lua の save（セーブの担当。同上）
    ScriptGameState.cpp       # レーン G: game.state / saveState / OnFixedUpdate・OnLateUpdate・OnContact*（tests/game_state_test.cpp）
    ScriptUdp.cpp             # Lua の net.udpOpen（127.0.0.1 専用 UDP。tests/script_udp_test.cpp）
    ScriptBudget.cpp          # Lua の実行時間の上限（lua_sethook。tests/lua_sandbox_test.cpp）
    ScriptSandbox.cpp         # io 等を使えなくする + 代わりの fs.*（同上）
    LuaJson.cpp              # Lua の値 ⇔ JSON（セーブ本体。tests/lua_json_test.cpp）
)

target_include_directories(Scripting PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)

find_package(Lua REQUIRED)
find_package(sol2 CONFIG REQUIRED)
find_package(directxmath CONFIG REQUIRED)

target_link_libraries(Scripting PUBLIC
    Core
    Scene
    ECS
    Input
    Hardware    # Lua の hw.*（物理ハードウェア連携。docs/HARDWARE.md）
    Renderer
    Animation
    Audio
    Physics
    Network
    Nav
    AI
    ${LUA_LIBRARIES}
    sol2::sol2
    Microsoft::DirectXMath
    ws2_32.lib
)

target_include_directories(Scripting PRIVATE ${LUA_INCLUDE_DIR})

target_compile_options(Scripting PRIVATE ${DX12_COMPILE_OPTIONS} /bigobj)
target_compile_definitions(Scripting PRIVATE ${DX12_COMPILE_DEFS})

# レーン別の追加ソース（中身は各レーンが書く。OPTIONAL は付けない＝読み忘れを検出するため）
include(${CMAKE_SOURCE_DIR}/cmake/lanes/scripting_lane_a.cmake)
include(${CMAKE_SOURCE_DIR}/cmake/lanes/scripting_lane_b.cmake)
include(${CMAKE_SOURCE_DIR}/cmake/lanes/scripting_lane_c.cmake)
include(${CMAKE_SOURCE_DIR}/cmake/lanes/scripting_lane_d.cmake)
