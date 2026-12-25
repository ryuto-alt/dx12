#pragma once
// シーン設定の「V2 の欄」の表（W2-C2）。root["settingsV2"][<構造体名>] へ「既定と違う欄だけ」を書く X マクロ。
//
//   ★新しい設定の欄は、構造体へ足したあと **この表へ 1 行足すだけ** で保存・読み込み（既定へ戻す）・範囲の丸め（SceneSettingsV2.cpp）
//     の対象になる。Undo は McpUndoTrack の McpSceneSlot<T> が構造体ごと写すので自動、設定の指紋（SceneSettingsHash.h の pod()）も
//     構造体のバイト列（パディングを除く）で畳むので自動で載る。
//   ★既定の構造体と同じ値は書かない＝既定のシーン（既存シーン）の保存結果は 1 バイトも変わらない。キーの無い欄は既定のまま（旧シーンは V1）。
//   ★V1 の保存が既に持っている欄（root["shading"] / ["shadowPcss"] の shadingRevision・microShadow・horizonOcclusion・gtso・microShadowK・
//     horizonK・epicDynamicCsm ほか LS-02a の 8 欄 = SceneShadingSerializerLaneC.cpp のサイドカー、contactShadow / ssgi / volumetricFog /
//     raytracing の V1 の欄）は、W1 で保存済みのシーンとバイト互換を保つため **ここへ重ねない**（二重に書かない）。この表は「それ以外」。
//
// 各表の引数は PostV2Fields.h と同じ 5 種（B = bool / F = float / I = 整数（u8 / u16 / int）/ V = XMFLOAT3 / S = std::string）。
// 入れ子のメンバーは "v2.quality" のように書ける（キーも同じ文字列になる）。
//
// ★レーンのブロック: 自分のレーンの レーン名付きブロック の中だけを編集する。入れ子にしない。

// ---- shading（BRDF v2 の機能ごとの切り替え。C3 / C9 が読む）----
#define UNO_SV2_SHADING_LANE_C(B, F, I, V, S) \
    B(brdfV2)                                  \
    B(eonDiffuse)                              \
    B(sphereRepPoint)                          \
    B(sunDisk)                                 \
    I(areaLightsMode)                          \
    I(maxLtcLights)
#define UNO_SV2_SHADING(B, F, I, V, S) UNO_SV2_SHADING_LANE_C(B, F, I, V, S)

// ---- shadowPcss（CSM の静的キャッシュ C5 / 受光面バイアス）----
#define UNO_SV2_SHADOWPCSS_LANE_C(B, F, I, V, S) \
    B(receiverPlaneBias)                          \
    B(staticCacheDebugFreeze)                     \
    I(staticCacheMode)                            \
    I(staticCacheRes)
#define UNO_SV2_SHADOWPCSS(B, F, I, V, S) UNO_SV2_SHADOWPCSS_LANE_C(B, F, I, V, S)

// ---- contactShadow（LS-03 波面方式 = C4）----
#define UNO_SV2_CONTACTSHADOW_LANE_C(B, F, I, V, S) \
    I(mode)                                          \
    I(ssSamples)                                     \
    F(surfaceThickness)                              \
    F(bilinearThreshold)                             \
    F(shadowContrast)                                \
    B(ignoreEdgePixels)
#define UNO_SV2_CONTACTSHADOW(B, F, I, V, S) UNO_SV2_CONTACTSHADOW_LANE_C(B, F, I, V, S)

// ---- volumetricFog（LS-05 フォグ V2 = C7 / C10）----
#define UNO_SV2_VOLUMETRICFOG_LANE_C(B, F, I, V, S) \
    I(version)                                       \
    I(sliceCount)                                    \
    I(ambientMode)                                   \
    B(cloudShadow)                                   \
    B(varianceClip)                                  \
    B(stbnJitter)                                    \
    B(godRaysAuto)                                   \
    B(composeOrderV2)                                \
    I(particleFogMode)                               \
    F(dropletDiameterUm)                             \
    F(localLightRadius)                              \
    B(spatialFilter)
#define UNO_SV2_VOLUMETRICFOG(B, F, I, V, S) UNO_SV2_VOLUMETRICFOG_LANE_C(B, F, I, V, S)

// ---- ssgi（C12 / SSILVB = W3-C5）----
#define UNO_SV2_SSGI_LANE_C(B, F, I, V, S) \
    B(temporalFix)                          \
    I(algorithm)                            \
    I(sliceCount)                           \
    I(sliceSteps)                           \
    F(thicknessNear)                        \
    F(thicknessScale)                       \
    F(lvbIntensity)
#define UNO_SV2_SSGI(B, F, I, V, S) UNO_SV2_SSGI_LANE_C(B, F, I, V, S)

// ---- rt（CF7）----
#define UNO_SV2_RT_LANE_C(B, F, I, V, S) \
    B(shadowDenoiseV2)                   \
    B(reflectionDenoiseV2)
#define UNO_SV2_RT(B, F, I, V, S) UNO_SV2_RT_LANE_C(B, F, I, V, S)

// ---- taa（BD。TAA v2 の各欄。"taa.upscalerV2" の文字列だけは表に載らないので SceneSettingsV2.cpp の lane-B ブロックへ）----
// ==== lane-B:taaFields begin ====
// BD が TaaV2 の各欄（"v2.quality" など）をここへ 1 行ずつ足す（既定と同じなら書かない）。C は触らない。
#define UNO_SV2_TAA_LANE_B(B, F, I, V, S) \
    B(v2.reactiveEnabled)                  \
    B(v2.rcasEnabled)                      \
    I(v2.quality)                          \
    I(v2.disocclusionMode)                 \
    F(v2.reactiveScale)                    \
    F(v2.reactiveThreshold)                \
    F(v2.reactiveMax)                      \
    F(v2.disoccRelDepth)                   \
    F(v2.velFeedbackPx)                    \
    F(v2.stableGammaMin)                   \
    F(v2.stableFrames)                     \
    F(v2.mipBiasOffset)                    \
    F(v2.taauScale)                        \
    F(v2.rcasSharpness)
// ==== lane-B:taaFields end ====
#define UNO_SV2_TAA(B, F, I, V, S) UNO_SV2_TAA_LANE_B(B, F, I, V, S)
