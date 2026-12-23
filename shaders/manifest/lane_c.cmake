# レーン C のシェーダ登録（ルート CMakeLists.txt の DXC 区画から include される。W05-16 で配線）。
# 自分のブロックの中にだけ足す（ブロックの外は書き換えない）。
# ==== lane-C:shaders begin ====
# --- MH-0a / W1-C3: UNO_SHADING_V2 の軸 ---------------------------------------------------------------------
# V1 の .cso（上の ShaderManifest.cmake）は 1 文字も変えず、V2 は「別の .cso」として並べる（NEW = -HV 2021 -WX）。
# プロファイルは V1 と同じ（SM 6.9 への引き上げは F 段で別の .cso として行う）。
# 名前の規則: <V1 の名前から _PS を除いたもの>V2_PS。選ぶのは ApplicationPipeline.cpp（shadingRevision==2 のとき）。
# 中身はまだ V1 と同じ命令列（BrdfV2.hlsli は空の枠。マイクロシャドウ・GTSO・地平線は C5 以降で入る）。
# Forward（不透明 / MASK / 物理ライティング単位。スキンドも Forward_PS を共用）
uno_shader(NAME ForwardV2_PS          FILE forward/Forward.hlsl ENTRY PSMain PROFILE ps_6_0 DEFINES UNO_SHADING_V2=1 NEW)
uno_shader(NAME ForwardPhysV2_PS      FILE forward/Forward.hlsl ENTRY PSMain PROFILE ps_6_0 DEFINES UNO_PHYSICAL_LIGHTS=1 UNO_SHADING_V2=1 NEW)
uno_shader(NAME ForwardMaskV2_PS      FILE forward/Forward.hlsl ENTRY PSMain PROFILE ps_6_0 DEFINES ALPHA_TEST=1 UNO_SHADING_V2=1 NEW)
uno_shader(NAME ForwardMaskPhysV2_PS  FILE forward/Forward.hlsl ENTRY PSMain PROFILE ps_6_0 DEFINES ALPHA_TEST=1 UNO_PHYSICAL_LIGHTS=1 UNO_SHADING_V2=1 NEW)
# 地形
uno_shader(NAME TerrainV2_PS          FILE forward/Terrain.hlsl ENTRY PSMain PROFILE ps_6_0 DEFINES UNO_SHADING_V2=1 NEW)
uno_shader(NAME TerrainPhysV2_PS      FILE forward/Terrain.hlsl ENTRY PSMain PROFILE ps_6_0 DEFINES UNO_PHYSICAL_LIGHTS=1 UNO_SHADING_V2=1 NEW)
# 仮想ジオメトリの解決
uno_shader(NAME VgResolveV2_PS        FILE vg/VgResolve.hlsl ENTRY PSMain PROFILE ps_6_6 DEFINES UNO_SHADING_V2=1 NEW)
# 植生
uno_shader(NAME ForwardFoliageV2_PS         FILE foliage/ForwardFoliage_PS.hlsl ENTRY FoliagePS PROFILE ps_6_0 DEFINES UNO_SHADING_V2=1 NEW)
uno_shader(NAME ForwardFoliagePhysV2_PS     FILE foliage/ForwardFoliage_PS.hlsl ENTRY FoliagePS PROFILE ps_6_0 DEFINES UNO_PHYSICAL_LIGHTS=1 UNO_SHADING_V2=1 NEW)
uno_shader(NAME ForwardFoliageMaskV2_PS     FILE foliage/ForwardFoliage_PS.hlsl ENTRY FoliagePS PROFILE ps_6_0 DEFINES FOLIAGE_MASK=1 UNO_SHADING_V2=1 NEW)
uno_shader(NAME ForwardFoliageMaskPhysV2_PS FILE foliage/ForwardFoliage_PS.hlsl ENTRY FoliagePS PROFILE ps_6_0 DEFINES FOLIAGE_MASK=1 UNO_PHYSICAL_LIGHTS=1 UNO_SHADING_V2=1 NEW)
# 水（水面と水中）
uno_shader(NAME WaterSurfaceV2_PS     FILE water/WaterSurface.hlsl ENTRY PSMain PROFILE ps_6_0 DEFINES UNO_SHADING_V2=1 NEW)
uno_shader(NAME WaterSurfacePhysV2_PS FILE water/WaterSurface.hlsl ENTRY PSMain PROFILE ps_6_0 DEFINES UNO_PHYSICAL_LIGHTS=1 UNO_SHADING_V2=1 NEW)
uno_shader(NAME WaterUnderV2_PS       FILE water/WaterUnder.hlsl ENTRY PSUnder PROFILE ps_6_0 DEFINES UNO_SHADING_V2=1 NEW)
uno_shader(NAME WaterUnderPhysV2_PS   FILE water/WaterUnder.hlsl ENTRY PSUnder PROFILE ps_6_0 DEFINES UNO_PHYSICAL_LIGHTS=1 UNO_SHADING_V2=1 NEW)
# --- W2-C9 / MH-2: BRDF LUT v2（64 x 66。IBLBaker が V2 のシーンがあるときだけ焼いて、V2 のビューの t7 に張る）---------------
#   （UNO_SHADING_V2 / UNO_BRDFV2_MATH_ONLY は .hlsl / PtCommon.hlsli の中で定義する。-D には出さない。ps の *V2_PS の規則 = NEW 付きとは別物）
uno_shader(NAME IntegrateBRDFV2_CS    FILE ibl/IntegrateBRDFV2.hlsl ENTRY CSMainV2 PROFILE cs_6_0)
# パストレーサーの BRDF v2（PT_BRDF_V2。相関型 Smith / EON / 対称の層の合成 / 球冠 VNDF）。V2 のシーンの PT の参照はこちらで撮る。V1 の PathTrace*_CS は変えない。
uno_shader(NAME PathTraceV2_CS        FILE pt/PathTrace.hlsl ENTRY PathTraceCS PROFILE cs_6_6 DEFINES PT_BRDF_V2=1)
uno_shader(NAME PathTraceAtmosV2_CS   FILE pt/PathTrace.hlsl ENTRY PathTraceCS PROFILE cs_6_6 DEFINES PT_ATMOSPHERE=1 PT_BRDF_V2=1)
# フォグ V2（W2-C7 LS-05a。volumetricFog.version=2 のときだけ使う。cs_6_6 = バインドレス）
uno_shader(NAME FogScatterV2_CS    FILE fog/FogScatter.hlsl  ENTRY CSScatter   PROFILE cs_6_6 DEFINES UNO_FOG_V2=1 NEW)
uno_shader(NAME FogTemporalV2_CS   FILE fog/FogIntegrate.hlsl ENTRY CSTemporal  PROFILE cs_6_6 DEFINES UNO_FOG_V2=1 NEW)
uno_shader(NAME FogIntegrateV2_CS  FILE fog/FogIntegrate.hlsl ENTRY CSIntegrate PROFILE cs_6_6 DEFINES UNO_FOG_V2=1 NEW)
uno_shader(NAME FogSkyShV2_CS      FILE fog/FogSkySh.hlsl    ENTRY CSSkySh     PROFILE cs_6_6 DEFINES UNO_FOG_V2=1 NEW)
# SSILVB（W3-C5 LS-07。ssgi.algorithm=1 のときだけ使う。専用 RS・cs_6_6 = バインドレス。ShaderRegistry.cpp と同期）
uno_shader(NAME SsilvbCapture_CS   FILE screenspace/SSILVB.hlsl ENTRY CSCapture  PROFILE cs_6_6 NEW)
uno_shader(NAME SsilvbPrep_CS      FILE screenspace/SSILVB.hlsl ENTRY CSPrep     PROFILE cs_6_6 NEW)
uno_shader(NAME SsilvbTrace_CS     FILE screenspace/SSILVB.hlsl ENTRY CSTrace    PROFILE cs_6_6 NEW)
uno_shader(NAME SsilvbTemporal_CS  FILE screenspace/SSILVB.hlsl ENTRY CSTemporal PROFILE cs_6_6 NEW)
uno_shader(NAME SsilvbSpatial_CS   FILE screenspace/SSILVB.hlsl ENTRY CSSpatial  PROFILE cs_6_6 NEW)
uno_shader(NAME SsilvbUpsample_CS  FILE screenspace/SSILVB.hlsl ENTRY CSUpsample PROFILE cs_6_6 NEW)
# ==== lane-C:shaders end ====

# ==== lane-C:cf begin ====
# CF（W2 の副レーン）のシェーダ登録はここへ足す（lane-C:shaders の外・兄弟。入れ子にしない）。
# --- W2-CF7: RT 影デノイザ V2（hitT を渡す + STBN）。V1 の .cso は 1 文字も変えない。
#   選ぶのは RtScreenPass.cpp（RtSettings::shadowDenoiseV2 かつ STBN を読めたとき）。ShaderRegistry.cpp と同期。
uno_shader(NAME RtShadowTraceV2_PS   FILE raytracing/RtShadow.hlsl        ENTRY PSMain PROFILE ps_6_6 DEFINES RT_SHADOW_RG=1 RT_SHADOW_V2=1)
uno_shader(NAME RtShadowTemporalV2_PS FILE raytracing/RtShadowTemporal.hlsl ENTRY PSMain PROFILE ps_6_6 DEFINES RT_SHADOW_V2=1)
uno_shader(NAME RtShadowSpatialV2_PS FILE raytracing/RtShadowSpatial.hlsl ENTRY PSMain PROFILE ps_6_6 DEFINES RT_SHADOW_V2=1)
# RT 反射のデノイザ V2（RtSettings::reflectionDenoiseV2。ジッタ付きの復元 + STBN）。V1 の .cso は変えない。
uno_shader(NAME RtReflTraceV2_PS     FILE raytracing/RtReflectionV2.hlsl ENTRY TraceV2PS     PROFILE ps_6_6 NEW)
uno_shader(NAME RtReflPreBlurV2_PS   FILE raytracing/RtReflectionV2.hlsl ENTRY PreBlurV2PS   PROFILE ps_6_6 NEW)
uno_shader(NAME RtReflTemporalV2_PS  FILE raytracing/RtReflectionV2.hlsl ENTRY TemporalV2PS  PROFILE ps_6_6 NEW)
uno_shader(NAME RtReflCompositeV2_PS FILE raytracing/RtReflectionV2.hlsl ENTRY CompositeV2PS PROFILE ps_6_6 NEW)
# W2-C4: LS-03 波面方式の画面空間影（掃引と詰め。専用 RS、SM 6.6）
uno_shader(NAME ScreenSpaceShadowSweep_CS FILE shadow/ScreenSpaceShadow.hlsl ENTRY CSSweep PROFILE cs_6_6 NEW)
uno_shader(NAME ScreenSpaceShadowPack_CS  FILE shadow/ScreenSpaceShadow.hlsl ENTRY CSPack  PROFILE cs_6_6 NEW)
# ==== lane-C:cf end ====
