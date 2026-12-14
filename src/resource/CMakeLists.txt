find_package(directxtex CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)

include(FetchContent)
FetchContent_Declare(
    assimp
    GIT_REPOSITORY https://github.com/assimp/assimp.git
    GIT_TAG        v5.4.3
    GIT_SHALLOW    TRUE
)
set(ASSIMP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(ASSIMP_INSTALL OFF CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_ASSIMP_TOOLS OFF CACHE BOOL "" FORCE)
set(ASSIMP_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_ZLIB ON CACHE BOOL "" FORCE)
# assimp は ccache があると「全ターゲット」の RULE_LAUNCH_COMPILE を ccache にする(グローバル。設定なしの素の ccache)。
# 自前の ccache(cmake/UnoCcache.cmake。CCACHE_DIR / BASEDIR / msvc_dep_prefix つきの launcher)の外側に二重に付いて、
# 外側が `cmake -E env ...` をコンパイラと見なして全部 uncacheable になる(2026-12 に実測: 2847 件が全部 uncacheable)。
set(ASSIMP_BUILD_USE_CCACHE OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(assimp)

# assimp は ADD_COMPILE_OPTIONS(/MP) を足す。ccache は /MP つきのコンパイルを「キャッシュ不可」にする(2026-12 実測: assimp の 247 TU が全部 uncacheable)。
# ninja が並列化するので /MP は要らない。ccache を使うときだけ、assimp 配下のターゲットから外す。
if(UNO_CCACHE_ACTIVE)
    function(uno_strip_mp_in_dir dir)
        get_property(_ts DIRECTORY "${dir}" PROPERTY BUILDSYSTEM_TARGETS)
        foreach(_t IN LISTS _ts)
            get_target_property(_type ${_t} TYPE)
            if(_type STREQUAL "INTERFACE_LIBRARY")
                continue()
            endif()
            get_target_property(_o ${_t} COMPILE_OPTIONS)
            if(_o)
                list(REMOVE_ITEM _o "/MP")
                set_property(TARGET ${_t} PROPERTY COMPILE_OPTIONS "${_o}")
            endif()
        endforeach()
        get_property(_subs DIRECTORY "${dir}" PROPERTY SUBDIRECTORIES)
        foreach(_s IN LISTS _subs)
            uno_strip_mp_in_dir("${_s}")
        endforeach()
    endfunction()
    uno_strip_mp_in_dir("${assimp_SOURCE_DIR}")
endif()

add_library(Resource STATIC
    ShaderCompiler.cpp
    ShaderRuntimeCompiler.cpp
    ShaderDiagnostics.cpp
    ShaderParams.cpp
    ShaderRegistry.cpp
    ShaderManager.cpp
    TextureLoader.cpp
    EnvironmentConvert.cpp  # .hdr / .exr(equirect) → キューブ変換(スカイボックス/IBL)
    AssetPrewarmer.cpp
    ShaderTemplates.cpp
    ModelLoader.cpp
    AssetPrefetch.cpp       # 起動の先読み（ゲームの開始シーンの pak 読み出し・Assimp 解析・テクスチャ解析を裏のスレッドで先回り）
    ModelSceneCache.cpp     # 解析済み aiScene（assbin）と LOD のディスクキャッシュ（assets/.modelcache/）
    VgeoProxyLoader.cpp     # .vgeo（仮想ジオメトリ）のプロキシ読込（ModelLoader::LoadFromFile から分岐）
    VgAutoCook.cpp          # 仮想ジオメトリの自動 cook（ハイポリの glb / fbx / obj を読み込み時に裏で .vgeo へ。assets/.modelcache/vg/）
    ResourceManager.cpp
    VfsIOSystem.cpp
    MaterialAssetIO.cpp
    GltfShadingExt.cpp      # glTF 拡張シェーディング（clearcoat/anisotropy/sheen/specular/ior）の取り込み（純関数）
    MaterialAssetManager.cpp
    MaterialGraphize.cpp    # マテリアルグラフ G2b: 従来 PBR 材質 → 等価グラフのインスタンスへ（グラフ化。手動だけ）
    TerrainLayerSet.cpp
)
target_include_directories(Resource PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(Resource PUBLIC
    Core
    Graphics
    Animation
    assimp
    Microsoft::DirectXTex
    Microsoft::DirectXShaderCompiler
    nlohmann_json::nlohmann_json
    MatGraph    # マテリアルグラフ G2b: MaterialGraphize（グラフ化）が使う（純ロジック。src/renderer/CMakeLists.txt で定義）
    VgeoCookLib # 仮想ジオメトリの cooker（tools/vgeo_cook。VgAutoCook が読み込み時に使う。src/renderer/CMakeLists.txt から add_subdirectory）
)

target_compile_options(Resource PRIVATE ${DX12_COMPILE_OPTIONS})
target_compile_definitions(Resource PRIVATE ${DX12_COMPILE_DEFS})

# レーン別の追加ソース（中身は各レーンが書く。OPTIONAL は付けない＝読み忘れを検出するため）
include(${CMAKE_SOURCE_DIR}/cmake/lanes/resource_lane_a.cmake)
include(${CMAKE_SOURCE_DIR}/cmake/lanes/resource_lane_b.cmake)
include(${CMAKE_SOURCE_DIR}/cmake/lanes/resource_lane_c.cmake)
include(${CMAKE_SOURCE_DIR}/cmake/lanes/resource_lane_d.cmake)
