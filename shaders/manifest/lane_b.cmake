# レーン B のシェーダ登録（ルート CMakeLists.txt の DXC 区画から include される。W05-16 で配線）。
# 自分のブロックの中にだけ足す（ブロックの外は書き換えない）。
# ==== lane-B:shaders begin ====
# UnoFX（W1-BD4）。SM 6.6（ResourceDescriptorHeap[]）。NEW = -HV 2021 -WX
uno_shader(NAME VfxEmit_CS      FILE vfx/VfxSim.hlsl  ENTRY CSEmit      PROFILE cs_6_6 NEW)
uno_shader(NAME VfxSim_CS       FILE vfx/VfxSim.hlsl  ENTRY CSSim       PROFILE cs_6_6 NEW)
uno_shader(NAME VfxClear_CS     FILE vfx/VfxSim.hlsl  ENTRY CSClear     PROFILE cs_6_6 NEW)
uno_shader(NAME VfxStatClear_CS FILE vfx/VfxSim.hlsl  ENTRY CSStatClear PROFILE cs_6_6 NEW)
uno_shader(NAME VfxDraw_VS      FILE vfx/VfxDraw.hlsl ENTRY VSMain      PROFILE vs_6_6 NEW)
uno_shader(NAME VfxDraw_PS      FILE vfx/VfxDraw.hlsl ENTRY PSMain      PROFILE ps_6_6 NEW)
uno_shader(NAME VfxCurlProbe_CS FILE vfx/VfxCurlProbe.hlsl ENTRY CSProbe PROFILE cs_6_6 NEW)   # 試験用（tests/vfx_gpu_test.cpp）
# UnoFX フリップブック（W1-BD7）。炎族 / 6-way / 色。VfxFlipbookProbe は試験用（tests/vfx_gpu_test.cpp）
uno_shader(NAME VfxSpriteDraw_VS FILE vfx/VfxSpriteDraw.hlsl ENTRY VSMain PROFILE vs_6_6 NEW)
uno_shader(NAME VfxSpriteDraw_PS FILE vfx/VfxSpriteDraw.hlsl ENTRY PSMain PROFILE ps_6_6 NEW)
uno_shader(NAME VfxFlipbookProbe_CS FILE vfx/VfxFlipbookProbe.hlsl ENTRY CSProbe PROFILE cs_6_6 NEW)
# TAA v2 とリアクティブマスク（W2-BD-B2）。TAA.hlsl（V1）は変えない。
uno_shader(NAME FrameAccum_CS     FILE post/FrameAccum.hlsl    ENTRY CSMain    PROFILE cs_6_6 NEW)   # 時間をかけて描く撮影（screenshot_final の accumulate）
uno_shader(NAME TaaV2_CS          FILE post/TaaV2.hlsl         ENTRY CSResolve PROFILE cs_6_6 NEW)
uno_shader(NAME ReactiveCopy_CS   FILE post/ReactiveCopy.hlsl  ENTRY CSCopy    PROFILE cs_6_6 NEW)
uno_shader(NAME ReactiveMask_PS   FILE post/ReactiveMask.hlsl  ENTRY PSMain    PROFILE ps_6_6 NEW)
# TAAU（表示解像度の履歴）と RCAS（W2-BD-B7）。TaaV2.hlsl を -D TAAU で別の .cso にする。
uno_shader(NAME TaaV2Taau_CS      FILE post/TaaV2.hlsl         ENTRY CSResolve PROFILE cs_6_6 DEFINES TAAU=1 NEW)
uno_shader(NAME Rcas_CS           FILE post/Rcas.hlsl          ENTRY CSRcas    PROFILE cs_6_6 NEW)
# UnoFX グローバルソート + ソート済みの描画（W2-D2 / VFX-04b）。VfxSortedDraw は VFX-05 の窓口（VfxLighting.hlsli）を include する唯一のシェーダ
uno_shader(NAME VfxSortKeys_CS   FILE vfx/VfxSort.hlsl ENTRY CSSortKeys          PROFILE cs_6_6 NEW)
uno_shader(NAME VfxSortLocal_CS  FILE vfx/VfxSort.hlsl ENTRY CSBitonicLocal      PROFILE cs_6_6 NEW)
uno_shader(NAME VfxSortGlobal_CS FILE vfx/VfxSort.hlsl ENTRY CSBitonicGlobal     PROFILE cs_6_6 NEW)
uno_shader(NAME VfxSortMerge_CS  FILE vfx/VfxSort.hlsl ENTRY CSBitonicMergeLocal PROFILE cs_6_6 NEW)
uno_shader(NAME VfxSortArgs_CS   FILE vfx/VfxSort.hlsl ENTRY CSSortArgs          PROFILE cs_6_6 NEW)
uno_shader(NAME VfxSortedDraw_VS FILE vfx/VfxSortedDraw.hlsl ENTRY VSMain PROFILE vs_6_6 NEW)
uno_shader(NAME VfxSortedDraw_PS FILE vfx/VfxSortedDraw.hlsl ENTRY PSMain PROFILE ps_6_6 NEW)
# UnoFX 半解像度の合成・粒子の速度・反応マスクの被覆（W2-D3 / VFX-07）。VfxVelocity は VfxSortedDraw の VFX_VELOCITY 版（同じ VS / PS 本体）
uno_shader(NAME VfxLowResDepth_CS      FILE vfx/VfxLowRes.hlsl ENTRY CSDepthMinMax PROFILE cs_6_6 NEW)
uno_shader(NAME VfxLowResFs_VS         FILE vfx/VfxLowRes.hlsl ENTRY FSTriVS       PROFILE vs_6_6 NEW)
uno_shader(NAME VfxLowResDepthWrite_PS FILE vfx/VfxLowRes.hlsl ENTRY PSDepthWrite  PROFILE ps_6_6 NEW)
uno_shader(NAME VfxLowResComposite_PS  FILE vfx/VfxLowRes.hlsl ENTRY PSComposite   PROFILE ps_6_6 NEW)
uno_shader(NAME VfxLowResMask_PS       FILE vfx/VfxLowRes.hlsl ENTRY PSEdgeMask    PROFILE ps_6_6 NEW)   # 縁だけ原寸で描き直す画素（.uvfx の refine）
uno_shader(NAME VfxLowResCoverage_PS   FILE vfx/VfxLowRes.hlsl ENTRY PSCoverageUpsample PROFILE ps_6_6 NEW)
uno_shader(NAME VfxVelocity_VS FILE vfx/VfxVelocity.hlsl ENTRY VSMain PROFILE vs_6_6 NEW)
uno_shader(NAME VfxVelocity_PS FILE vfx/VfxVelocity.hlsl ENTRY PSMain PROFILE ps_6_6 NEW)
uno_shader(NAME VfxCoverage_PS FILE vfx/VfxSortedDraw.hlsl ENTRY PSMain PROFILE ps_6_6 DEFINES VFX_COVERAGE=1 NEW)
# Combine-LUT（W3-B4 / B5）。32^3 の 3D LUT へ 白の補正 → グレーディング → トーンマップ → 符号化 を焼く
uno_shader(NAME CombineLut_CS FILE post/CombineLut.hlsl ENTRY CSMain PROFILE cs_6_0 NEW)
# 動的解像度（DRS）: 段階が変わった直後に RT 影の履歴を今の大きさへ写す / 固定の大きさで解いた雲を UV で合成する（どちらも DRS が ON の間だけ）
uno_shader(NAME RtShadowHistResample_PS FILE raytracing/RtShadowHistResample.hlsl ENTRY PSMain PROFILE ps_6_6 NEW)
uno_shader(NAME CloudCompositeScaled_PS FILE atmosphere/CloudMarch.hlsl ENTRY PSCompositeScaled PROFILE ps_6_0 NEW)
# ==== lane-B:shaders end ====

# ==== lane-B:bs begin ====
# BS（W2 の副レーン）のシェーダ登録はここへ足す（lane-B:shaders の外・兄弟。入れ子にしない）。
# ==== lane-B:bs end ====
