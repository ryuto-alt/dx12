#include "resource/ShaderRegistry.h"

#include <algorithm>
#include <cctype>

namespace dx12e
{
namespace
{

// 大小無視・区切り文字("\\"→"/")無視で比較するための正規化。
std::string NormalizeRelPath(const std::string& p)
{
    std::string out = p;
    for (char& c : out)
    {
        if (c == '\\') c = '/';
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

const std::vector<ShaderSource>& BuildRegistry()
{
    static const std::vector<ShaderSource> registry = {
        {
            // ★シェーディング尾部は ForwardShade.hlsli（+ 契約構造体 UnoSurface.hlsli）へ外出しした
            //   （マテリアルグラフ G2a）。Forward / ForwardSkinned / Terrain の 3 本が共有するので、
            //   どれを直しても 3 本とも再コンパイルされるようにここへ入れる（ShaderIncludeDepsTests が見張る）。
            "forward/Forward.hlsl",
            {
                { L"Forward_VS.cso", L"VSMain", L"vs_6_0" },
                { L"Forward_PS.cso", L"PSMain", L"ps_6_0" },
                { L"ForwardLdr_PS.cso", L"PSMain", L"ps_6_0", L"LDR_OUTPUT=1" },
                // Q2: 物理ライティング単位バリアント（点/スポットが逆二乗。既定の .cso は無変更）
                { L"ForwardPhys_PS.cso", L"PSMain", L"ps_6_0", L"UNO_PHYSICAL_LIGHTS=1" },
                // W1-FU-E-26: UNO_SHADING_V2=1 版（shaders/manifest/lane_c.cmake の *V2_PS と同期。選ぶのは ApplicationPipeline.cpp）。
                //   BrdfV2.hlsli（Lighting.hlsli が include する。W2-C3）は下の staticDeps に載せてある。
                { L"ForwardV2_PS.cso", L"PSMain", L"ps_6_0", L"UNO_SHADING_V2=1" },
                { L"ForwardPhysV2_PS.cso", L"PSMain", L"ps_6_0", L"UNO_PHYSICAL_LIGHTS=1", L"UNO_SHADING_V2=1" },
                // W2-C3: マスク版（ALPHA_TEST）も載せる。V2 の .cso は lane_c.cmake の Forward / Terrain の 6 本すべてが再コンパイルの対象。
                { L"ForwardMaskV2_PS.cso", L"PSMain", L"ps_6_0", L"ALPHA_TEST=1", L"UNO_SHADING_V2=1" },
                { L"ForwardMaskPhysV2_PS.cso", L"PSMain", L"ps_6_0", L"ALPHA_TEST=1", L"UNO_PHYSICAL_LIGHTS=1", L"UNO_SHADING_V2=1" },
            },
            // ★DecalApply/DecalCommon を落としていた。Forward.hlsl も ForwardSkinned.hlsl も
            //   実際に #include しているのに、この手書き表に無いせいで DecalApply.hlsli を
            //   保存しても Terrain.hlsl しか再コンパイルされず、しかも
            //   「シェーダーホットリロード成功: forward/Terrain.hlsl」だけがログに出る。
            //   ズレは ShaderIncludeDepsTests が見張る。
            { "forward/PBR.hlsli", "forward/Lighting.hlsli", "forward/BrdfV2.hlsli", "forward/Ltc.hlsli", "forward/BrdfExt.hlsli", "forward/ShadowPcss.hlsli", "forward/ClusterCommon.hlsli",
              "forward/DecalCommon.hlsli", "forward/DecalApply.hlsli", "ddgi/DdgiCommon.hlsli",
              "forward/ForwardShade.hlsli", "forward/ReflectionProbe.hlsli", "forward/UnoSurface.hlsli" },
        },
        {
            "forward/ForwardSkinned.hlsl",
            {
                { L"ForwardSkinned_VS.cso", L"VSMain", L"vs_6_0" },
                { L"ForwardSkinned_PS.cso", L"PSMain", L"ps_6_0" },
            },
            // ★DecalApply/DecalCommon を落としていた。Forward.hlsl も ForwardSkinned.hlsl も
            //   実際に #include しているのに、この手書き表に無いせいで DecalApply.hlsli を
            //   保存しても Terrain.hlsl しか再コンパイルされず、しかも
            //   「シェーダーホットリロード成功: forward/Terrain.hlsl」だけがログに出る。
            //   ズレは ShaderIncludeDepsTests が見張る。
            { "forward/PBR.hlsli", "forward/Lighting.hlsli", "forward/BrdfV2.hlsli", "forward/Ltc.hlsli", "forward/BrdfExt.hlsli", "forward/ShadowPcss.hlsli", "forward/ClusterCommon.hlsli",
              "forward/DecalCommon.hlsli", "forward/DecalApply.hlsli", "ddgi/DdgiCommon.hlsli",
              "forward/ForwardShade.hlsli", "forward/ReflectionProbe.hlsli", "forward/UnoSurface.hlsli" },
        },
        {
            // クラスタードライティング（Forward+）のライトカリング compute。
            // ClusterCommon.hlsli は Lighting.hlsli（＝フォワード PS 側）とも共有している。
            "forward/ClusterBuild.hlsl",
            { { L"ClusterBuild_CS.cso", L"CSMain", L"cs_6_0" } },
            { "forward/ClusterCommon.hlsli" },
        },
        {
            "forward/ClusterCull.hlsl",
            { { L"ClusterCull_CS.cso", L"CSMain", L"cs_6_0" } },
            { "forward/ClusterCommon.hlsli" },
        },
        {
            // Hi-Z 深度ピラミッド。1 ファイルに 2 エントリ（深度→mip0 / mip N-1→N）。
            "hiz/HiZBuild.hlsl",
            {
                { L"HiZBuildCopy_CS.cso",   L"CSCopy",   L"cs_6_0" },
                { L"HiZBuildReduce_CS.cso", L"CSReduce", L"cs_6_0" },
            },
            {},
        },
        {
            // Hi-Z を引いてアイテムごとの可視性を出す。式は src/renderer/HiZMath.h と一対一。
            "hiz/HiZCull.hlsl",
            { { L"HiZCull_CS.cso", L"CSMain", L"cs_6_0" } },
            {},
        },
        {
            // ForwardGrid.hlsl は `#include "Lighting.hlsli"` している。
            // CMakeLists.txt の DEPENDS に Lighting.hlsli が抜けていた既存バグは修正済み
            // （PerFrameConstants を拡張したときに再コンパイルされずレイアウトがズレる）。
            "forward/ForwardGrid.hlsl",
            {
                { L"ForwardGrid_VS.cso", L"VSMain", L"vs_6_0" },
                { L"ForwardGrid_PS.cso", L"PSMain", L"ps_6_0" },
            },
            { "forward/PBR.hlsli", "forward/Lighting.hlsli", "forward/BrdfV2.hlsli", "forward/Ltc.hlsli", "forward/BrdfExt.hlsli", "forward/ShadowPcss.hlsli", "forward/ClusterCommon.hlsli", "ddgi/DdgiCommon.hlsli" },
        },
        {
            // ★自動インスタンシング用の VS。長らく登録漏れで**ホットリロードの対象外**だった。
            //   `Lighting.hlsli` を編集すると Forward / ForwardSkinned / ForwardGrid / Terrain は
            //   リロードされて正しくなるのに、これだけ**古い b1 レイアウトのまま**動き続ける
            //   （view 行列や viewDepth を別オフセットで読む → 自動インスタンシングされた
            //   メッシュだけカスケード選択と影がおかしくなる）。しかもログは他の成功だけを出す。
            //   ★ピクセルシェーダは Forward_PS を共有するので、ここでは VS だけ。
            //   （MaterialPreview は実行時コンパイル＝.cso を持たないので登録しない。
            //     ShadowPassInstanced / VelocityPrepassInstanced は .hlsli を include して
            //     いないので、共有ヘッダの編集で壊れる余地が無い）
            "forward/ForwardInstanced.hlsl",
            {
                { L"ForwardInstanced_VS.cso", L"VSMain", L"vs_6_0" },
            },
            { "forward/PBR.hlsli", "forward/Lighting.hlsli", "forward/BrdfV2.hlsli", "forward/Ltc.hlsli", "forward/BrdfExt.hlsli",
              "forward/ClusterCommon.hlsli", "ddgi/DdgiCommon.hlsli" },
        },
        {
            // 地形マテリアル（4 レイヤースプラット）。t0/t1 を Texture2DArray として読む。
            // DecalApply.hlsli も include しているので依存に入れる（.hlsli を直しても
            // ホットリロードで拾われるように）。
            "forward/Terrain.hlsl",
            {
                { L"Terrain_VS.cso", L"VSMain", L"vs_6_0" },
                { L"Terrain_PS.cso", L"PSMain", L"ps_6_0" },
                { L"TerrainV2_PS.cso", L"PSMain", L"ps_6_0", L"UNO_SHADING_V2=1" },   // W1-FU-E-26
                { L"TerrainPhysV2_PS.cso", L"PSMain", L"ps_6_0", L"UNO_PHYSICAL_LIGHTS=1", L"UNO_SHADING_V2=1" },   // W2-C3
            },
            { "forward/PBR.hlsli", "forward/Lighting.hlsli", "forward/BrdfV2.hlsli", "forward/Ltc.hlsli", "forward/BrdfExt.hlsli", "forward/ShadowPcss.hlsli", "forward/ClusterCommon.hlsli",
              "forward/DecalCommon.hlsli", "forward/DecalApply.hlsli", "ddgi/DdgiCommon.hlsli",
              "forward/ForwardShade.hlsli", "forward/ReflectionProbe.hlsli", "forward/UnoSurface.hlsli" },
        },
        {
            "shadow/ShadowPass.hlsl",
            { { L"ShadowPass_VS.cso", L"VSMain", L"vs_6_0" } },
            {},
        },
        {
            "shadow/ShadowPassSkinned.hlsl",
            { { L"ShadowPassSkinned_VS.cso", L"VSMain", L"vs_6_0" } },
            {},
        },
        {
            "shadow/DepthPrepassSkinned.hlsl",
            { { L"DepthPrepassSkinned_VS.cso", L"VSMain", L"vs_6_0" } },
            {},
        },
        {
            "debug/DebugLine.hlsl",
            {
                { L"DebugLine_VS.cso", L"VSMain", L"vs_6_0" },
                { L"DebugLine_PS.cso", L"PSMain", L"ps_6_0" },
            },
            {},
        },
        {
            "post/PostProcess.hlsl",
            {
                { L"PostProcess_VS.cso", L"FSTriVS", L"vs_6_0" },
                { L"PostProcess_PS.cso", L"PostPS", L"ps_6_0" },
            },
            { "post/FullscreenTri.hlsli", "post/Tonemap.hlsli", "post/ColorShaper.hlsli" },
        },
        {
            "post/Bloom.hlsl",
            {
                { L"Bloom_VS.cso", L"FSTriVS", L"vs_6_0" },
                { L"BloomDown_PS.cso", L"BloomDownPS", L"ps_6_0" },
                { L"BloomUp_PS.cso", L"BloomUpPS", L"ps_6_0" },
            },
            { "post/FullscreenTri.hlsli" },
        },
        {
            "post/AutoExposure.hlsl",
            {
                { L"ExposureHistogram_CS.cso", L"CSHistogram", L"cs_6_0" },
                { L"ExposureAdapt_CS.cso", L"CSAdapt", L"cs_6_0" },
            },
            {},
        },
        {
            // Q2: 線形 HDR スクリーンショットの読み出し（要求のあるフレームだけ走る compute）
            "post/LinearCapture.hlsl",
            { { L"LinearCapture_CS.cso", L"CSMain", L"cs_6_0" } },
            {},
        },
        {
            "post/GodRays.hlsl",
            {
                { L"GodRaysMask_PS.cso", L"GodRaysMaskPS", L"ps_6_0" },
                { L"GodRaysBlur_PS.cso", L"GodRaysBlurPS", L"ps_6_0" },
            },
            { "post/FullscreenTri.hlsli" },
        },
        {
            "post/LensFlare.hlsl",
            { { L"LensFlare_PS.cso", L"LensFlarePS", L"ps_6_0" } },
            { "post/FullscreenTri.hlsli" },
        },
        {
            "post/DoF.hlsl",
            {
                { L"DofCoc_PS.cso", L"DofCocPS", L"ps_6_0" },
                { L"DofGather_PS.cso", L"DofGatherPS", L"ps_6_0" },
                { L"DofComposite_PS.cso", L"DofCompositePS", L"ps_6_0" },
            },
            { "post/FullscreenTri.hlsli" },
        },
        {
            "post/MotionBlur.hlsl",
            { { L"MotionBlur_PS.cso", L"MotionBlurPS", L"ps_6_0" } },
            { "post/FullscreenTri.hlsli" },
        },
        {
            "post/LocalExposure.hlsl",
            {
                { L"LocalExposureGrid_CS.cso", L"CSGrid", L"cs_6_0" },
                { L"LocalExposureDown_CS.cso", L"CSDown", L"cs_6_0" },
                { L"LocalExposureGridBlur_CS.cso", L"CSGridBlur", L"cs_6_0" },
                { L"LocalExposureLumBlur_CS.cso", L"CSLumBlur", L"cs_6_0" },
                { L"LocalExposure_PS.cso", L"LocalExposurePS", L"ps_6_0" },
            },
            { "post/FullscreenTri.hlsli" },
        },
        {
            "sprite/Sprite.hlsl",
            {
                { L"Sprite_VS.cso", L"VSMain", L"vs_6_0" },
                { L"Sprite_PS.cso", L"PSMain", L"ps_6_0" },
            },
            {},
        },
        {
            "editor/IconBillboard.hlsl",
            {
                { L"IconBillboard_VS.cso", L"VSMain", L"vs_6_0" },
                { L"IconBillboard_PS.cso", L"PSMain", L"ps_6_0" },
            },
            {},
        },
        {
            "post/Transition.hlsl",
            {
                { L"Transition_VS.cso", L"FSTriVS", L"vs_6_0" },
                { L"Transition_PS.cso", L"TransPS", L"ps_6_0" },
            },
            // TransitionCurtain.hlsli = 暗幕の形の唯一の実装。実機とプレビューが共有するので、
            // 保存したら両方（Transition / TransitionPreview）が焼き直される必要がある。
            { "post/FullscreenTri.hlsli", "post/TransitionCurtain.hlsli" },
        },
        {
            // エディタの「トランジション」窓（架空のゲーム画面 + 実機と同じ暗幕）。
            "post/TransitionPreview.hlsl",
            {
                { L"TransitionPreview_VS.cso", L"FSTriVS",        L"vs_6_0" },
                { L"TransitionPreview_PS.cso", L"TransPreviewPS", L"ps_6_0" },
            },
            { "post/FullscreenTri.hlsli", "post/TransitionCurtain.hlsli" },
        },
        {
            "forward/Emissive.hlsl",
            {
                { L"Emissive_VS.cso", L"VSMain", L"vs_6_0" },
                { L"Emissive_PS.cso", L"PSMain", L"ps_6_0" },
            },
            {},
        },
        {
            "particle/Particle.hlsl",
            {
                { L"Particle_VS.cso", L"VSMain", L"vs_6_0" },
                { L"Particle_PS.cso", L"PSMain", L"ps_6_0" },
                { L"ParticleDistort_PS.cso", L"PSDistort", L"ps_6_0" },
            },
            { "particle/ParticleCommon.hlsli" },
        },
        {
            "particle/Trail.hlsl",
            {
                { L"Trail_VS.cso", L"VSMain", L"vs_6_0" },
                { L"Trail_PS.cso", L"PSMain", L"ps_6_0" },
            },
            { "particle/ParticleCommon.hlsli" },
        },
        {
            "particle/GpuParticleSim.hlsl",
            {
                { L"GpuParticleInit_CS.cso", L"CSInit", L"cs_6_0" },
                { L"GpuParticlePrepare_CS.cso", L"CSPrepare", L"cs_6_0" },
                { L"GpuParticleEmit_CS.cso", L"CSEmit", L"cs_6_0" },
                { L"GpuParticleKickoff_CS.cso", L"CSKickoff", L"cs_6_0" },
                { L"GpuParticleSimulate_CS.cso", L"CSSimulate", L"cs_6_0" },
            },
            {},
        },
        {
            "particle/GpuParticleDraw.hlsl",
            { { L"GpuParticleDraw_VS.cso", L"VSMain", L"vs_6_0" } },
            {},
        },
        {
            "particle/Beam.hlsl",
            {
                { L"Beam_VS.cso", L"VSMain", L"vs_6_0" },
                { L"Beam_PS.cso", L"PSMain", L"ps_6_0" },
            },
            { "particle/ParticleCommon.hlsli" },
        },
        {
            "ibl/IrradianceConvolution.hlsl",
            { { L"IrradianceConvolution_CS.cso", L"CSMain", L"cs_6_0" } },
            { "ibl/IBLCommon.hlsli" },
        },
        {
            "ibl/PrefilterEnv.hlsl",
            { { L"PrefilterEnv_CS.cso", L"CSMain", L"cs_6_0" } },
            { "ibl/IBLCommon.hlsli" },
        },
        {
            "ibl/IntegrateBRDF.hlsl",
            { { L"IntegrateBRDF_CS.cso", L"CSMain", L"cs_6_0" } },
            { "ibl/IBLCommon.hlsli", "forward/BrdfExt.hlsli", "ibl/IntegrateSheen.hlsli" },
        },
        {
            // W2-C9: BRDF LUT v2（64 x 66）。BrdfV2.hlsli の純関数（解析近似の A / B。UNO_SHADING_V2 / UNO_BRDFV2_MATH_ONLY はファイル内で定義）を使う。
            "ibl/IntegrateBRDFV2.hlsl",
            { { L"IntegrateBRDFV2_CS.cso", L"CSMainV2", L"cs_6_0" } },
            { "ibl/IBLCommon.hlsli", "forward/BrdfExt.hlsli", "ibl/IntegrateSheen.hlsli", "forward/BrdfV2.hlsli" },
        },
        {
            "ibl/ProbeCopyFace.hlsl",
            { { L"ProbeCopyFace_CS.cso", L"CSMain", L"cs_6_0" } },
            {},
        },
        {
            "ibl/ProbeDownsample.hlsl",
            { { L"ProbeDownsample_CS.cso", L"CSMain", L"cs_6_0" } },
            {},
        },
        {
            "ibl/Skybox.hlsl",
            {
                { L"Skybox_VS.cso", L"VSMain", L"vs_6_0" },
                { L"Skybox_PS.cso", L"PSMain", L"ps_6_0" },
            },
            {},
        },
        {
            "ssao/SSAO.hlsl",
            {
                { L"SSAO_VS.cso", L"FSTriVS", L"vs_6_0" },
                { L"SSAO_PS.cso", L"PSMain", L"ps_6_0" },
            },
            { "post/FullscreenTri.hlsli" },
        },
        {
            "ssao/SSAOBlur.hlsl",
            { { L"SSAOBlur_PS.cso", L"PSMain", L"ps_6_0" } },
            { "post/FullscreenTri.hlsli" },
        },
        {
            // コンタクトシャドウ（深度バッファのスクリーン空間レイマーチ。SSAO と同じ 1 パス構成）
            "shadow/ContactShadow.hlsl",
            {
                { L"ContactShadow_VS.cso", L"FSTriVS", L"vs_6_0" },
                { L"ContactShadow_PS.cso", L"PSMain", L"ps_6_0" },
            },
            { "post/FullscreenTri.hlsli" },
        },
        {
            // 速度バッファ（モーションベクター）生成。PS は 3 経路で共有する。
            "velocity/VelocityPrepass.hlsl",
            {
                { L"VelocityPrepass_VS.cso", L"VSMain",     L"vs_6_0" },
                { L"VelocityPrepass_PS.cso", L"VelocityPS", L"ps_6_0" },
            },
            { "velocity/VelocityCommon.hlsli", "screenspace/ScreenSpaceCommon.hlsli" },
        },
        {
            "velocity/VelocityPrepassInstanced.hlsl",
            { { L"VelocityPrepassInstanced_VS.cso", L"VSMain", L"vs_6_0" } },
            { "velocity/VelocityCommon.hlsli", "screenspace/ScreenSpaceCommon.hlsli" },
        },
        {
            "velocity/VelocityPrepassSkinned.hlsl",
            { { L"VelocityPrepassSkinned_VS.cso", L"VSMain", L"vs_6_0" } },
            { "velocity/VelocityCommon.hlsli", "screenspace/ScreenSpaceCommon.hlsli" },
        },
        {
            "post/TAA.hlsl",
            { { L"TaaResolve_PS.cso", L"TaaResolvePS", L"ps_6_0" } },
            { "post/FullscreenTri.hlsli" },
        },
        {
            "velocity/VelocityDebug.hlsl",
            { { L"VelocityDebug_PS.cso", L"VelocityDebugPS", L"ps_6_0" } },
            { "post/FullscreenTri.hlsli" },
        },
        {
            // 中間バッファ可視化（dx12_render_debug）。フォワード PS には足さない独立パス。
            "renderdebug/RenderDebug.hlsl",
            { { L"RenderDebug_PS.cso", L"RenderDebugPS", L"ps_6_0" } },
            { "post/FullscreenTri.hlsli", "screenspace/ScreenSpaceCommon.hlsli" },
        },
        {
            // DXR 1.1 inline raytracing の RT サン影（計画09 Step 2）。VS は全パス共有。
            // ★PS は ps_6_6。RayQuery は SM 6.5 必須で、さらに計画09 Step 5 の
            //   ResourceDescriptorHeap[]（バインドレス）が SM 6.6 必須なので 6.6 に揃えた。
            //   ★CMakeLists.txt の -T 指定と二重管理。片方だけ直すとホットリロード時だけ挙動が変わる。
            "raytracing/RtShadow.hlsl",
            {
                { L"Rt_VS.cso",       L"FSTriVS", L"vs_6_0" },
                { L"RtShadow_PS.cso", L"PSMain",  L"ps_6_6" },
                // 影デノイザ用の RG16F 出力版（x=可視率, y=遮蔽物までの距離）。
                { L"RtShadowTrace_PS.cso", L"PSMain", L"ps_6_6", L"RT_SHADOW_RG=1" },
            },
            { "raytracing/RtCommon.hlsli", "raytracing/RtBindless.hlsli", "post/FullscreenTri.hlsli" },
        },
        {
            // RT 影の時間蓄積（速度で再投影した履歴 + 2 次モーメント）。
            "raytracing/RtShadowTemporal.hlsl",
            { { L"RtShadowTemporal_PS.cso", L"PSMain", L"ps_6_6" } },
            { "raytracing/RtCommon.hlsli", "raytracing/RtBindless.hlsli", "post/FullscreenTri.hlsli" },
        },
        {
            // RT 影の空間フィルタ（半影の幅に比例した半径の SVGF 風 bilateral）。
            "raytracing/RtShadowSpatial.hlsl",
            { { L"RtShadowSpatial_PS.cso", L"PSMain", L"ps_6_6" } },
            { "raytracing/RtCommon.hlsli", "raytracing/RtBindless.hlsli", "post/FullscreenTri.hlsli" },
        },
        {
            // バインドレスのヒット点アルベド可視化（計画09 Step 5 の検証用）。
            "raytracing/RtAlbedo.hlsl",
            { { L"RtAlbedo_PS.cso", L"PSMain", L"ps_6_6" } },
            { "raytracing/RtCommon.hlsli", "raytracing/RtBindless.hlsli", "post/FullscreenTri.hlsli" },
        },
        {
            // RT-AO（計画09 Step 3）
            "raytracing/RtAo.hlsl",
            { { L"RtAo_PS.cso", L"PSMain", L"ps_6_6" } },
            { "raytracing/RtCommon.hlsli", "raytracing/RtBindless.hlsli", "post/FullscreenTri.hlsli" },
        },
        {
            // TLAS の目視確認用プライマリレイ（計画09 Step 1）。dx12_render_debug の rt / rtDiff。
            "raytracing/RtDebug.hlsl",
            { { L"RtDebug_PS.cso", L"PSMain", L"ps_6_6" } },
            { "raytracing/RtCommon.hlsli", "raytracing/RtBindless.hlsli", "post/FullscreenTri.hlsli" },
        },
        {
            // SSR（スクリーン空間反射）。VS は SSR.hlsl の FSTriVS を SSGI 側とも共有する。
            "screenspace/SSR.hlsl",
            {
                { L"ScreenSpace_VS.cso",  L"FSTriVS",    L"vs_6_0" },
                { L"SsrTrace_PS.cso",     L"TracePS",    L"ps_6_0" },
                { L"SsrUpsample_PS.cso",  L"UpsamplePS", L"ps_6_0" },
            },
            { "screenspace/ScreenSpaceCommon.hlsli", "screenspace/ScreenSpaceParams.hlsli",
              "post/FullscreenTri.hlsli", "ddgi/DdgiCommon.hlsli" },
        },
        {
            // SSGI（スクリーン空間GI）+ 前フレームカラーのハーフ縮小。
            "screenspace/SSGI.hlsl",
            {
                { L"SsgiTrace_PS.cso",      L"TracePS",       L"ps_6_0" },
                { L"SsgiTemporal_PS.cso",   L"TemporalPS",    L"ps_6_0" },
                { L"SsgiUpsample_PS.cso",   L"UpsamplePS",    L"ps_6_0" },
                { L"ColorDownsample_PS.cso",L"DownsamplePS",  L"ps_6_0" },
            },
            { "screenspace/ScreenSpaceCommon.hlsli", "screenspace/ScreenSpaceParams.hlsli",
              "post/FullscreenTri.hlsli", "ddgi/DdgiCommon.hlsli" },
        },
        {
            // デカールのクラスタカリング compute（計画06 D2）。
            "forward/ClusterCullDecals.hlsl",
            { { L"ClusterCullDecals_CS.cso", L"CSMain", L"cs_6_0" } },
            { "forward/ClusterCommon.hlsli", "forward/DecalCommon.hlsli" },
        },
        {
            // RT-AO の空間デノイザ（joint bilateral）+ 最終合成。
            "raytracing/RtAoDenoise.hlsl",
            { { L"RtAoDenoise_PS.cso", L"PSMain", L"ps_6_6" } },
            { "raytracing/RtCommon.hlsli", "raytracing/RtBindless.hlsli", "post/FullscreenTri.hlsli" },
        },
        {
            // DDGI のプローブ更新（計画09 Step 6）。compute で RayQuery を使うので cs_6_6。
            "ddgi/DdgiProbeUpdate.hlsl",
            {
                { L"DdgiTrace_CS.cso", L"TraceCS", L"cs_6_6" },
                { L"DdgiBlend_CS.cso", L"BlendCS", L"cs_6_6" },
                { L"DdgiBlendDist_CS.cso", L"BlendDistanceCS", L"cs_6_6" },
                { L"DdgiProbeData_CS.cso", L"ProbeDataCS", L"cs_6_6" },
                { L"DdgiLightGrid_CS.cso", L"LightGridCS", L"cs_6_6" },
                { L"DdgiGround_CS.cso", L"GroundCS", L"cs_6_6" },
            },
            { "ddgi/DdgiCommon.hlsli", "raytracing/RtBindless.hlsli", "raytracing/RtHitShade.hlsli", "forward/ClusterCommon.hlsli" },
        },
        {
            // RT 反射（R2）。ヒット点の shading は DDGI と共通の RtHitShade.hlsli。
            "raytracing/RtReflection.hlsl",
            {
                { L"RtReflTrace_PS.cso",     L"TracePS",     L"ps_6_6" },
                { L"RtReflTemporal_PS.cso",  L"TemporalPS",  L"ps_6_6" },
                { L"RtReflSpatial_PS.cso",   L"SpatialPS",   L"ps_6_6" },
                { L"RtReflComposite_PS.cso", L"CompositePS", L"ps_6_6" },
            },
            { "post/FullscreenTri.hlsli", "raytracing/RtHitShade.hlsli", "raytracing/RtBindless.hlsli",
              "ddgi/DdgiCommon.hlsli", "forward/ClusterCommon.hlsli" },
        },
        {
            // RT 反射のデノイザ V2（V1 のファイルを取り込んで使う）
            "raytracing/RtReflectionV2.hlsl",
            {
                { L"RtReflTraceV2_PS.cso",     L"TraceV2PS",     L"ps_6_6" },
                { L"RtReflPreBlurV2_PS.cso",   L"PreBlurV2PS",   L"ps_6_6" },
                { L"RtReflTemporalV2_PS.cso",  L"TemporalV2PS",  L"ps_6_6" },
                { L"RtReflCompositeV2_PS.cso", L"CompositeV2PS", L"ps_6_6" },
            },
            { "raytracing/RtReflection.hlsl", "post/FullscreenTri.hlsli", "raytracing/RtHitShade.hlsli", "raytracing/RtBindless.hlsli",
              "ddgi/DdgiCommon.hlsli", "forward/ClusterCommon.hlsli" },
        },
        {
            // compute スキニング（計画09 Step 4）。スキンドの変形後頂点 → BLAS 用。
            "skinning/SkinCompute.hlsl",
            { { L"SkinCompute_CS.cso", L"CSMain", L"cs_6_0" } },
            {},
        },
        {
            // ボリュメトリックフォグ（froxel）: 媒質注入 compute。
            "fog/FogInject.hlsl",
            { { L"FogInject_CS.cso", L"CSInject", L"cs_6_0" } },
            { "fog/FogCommon.hlsli" },
        },
        {
            // SSILVB（W3-C5。lane_c.cmake と同期）。
            "screenspace/SSILVB.hlsl",
            { { L"SsilvbCapture_CS.cso",  L"CSCapture",  L"cs_6_6" },
              { L"SsilvbPrep_CS.cso",     L"CSPrep",     L"cs_6_6" },
              { L"SsilvbTrace_CS.cso",    L"CSTrace",    L"cs_6_6" },
              { L"SsilvbTemporal_CS.cso", L"CSTemporal", L"cs_6_6" },
              { L"SsilvbSpatial_CS.cso",  L"CSSpatial",  L"cs_6_6" },
              { L"SsilvbUpsample_CS.cso", L"CSUpsample", L"cs_6_6" } },
            { "screenspace/ScreenSpaceCommon.hlsli" },
        },
        {
            // 散乱ライティング + 時間再投影 compute。ClusterCommon.hlsli はクラスタライトの散乱で使う。
            "fog/FogScatter.hlsl",
            { { L"FogScatter_CS.cso", L"CSScatter", L"cs_6_0" },
              { L"FogScatterV2_CS.cso", L"CSScatter", L"cs_6_6", L"UNO_FOG_V2=1" } },   // W2-C7（lane_c.cmake と同期）
            { "fog/FogCommon.hlsli", "forward/ClusterCommon.hlsli", "fog/FogV2.hlsli",
              "atmosphere/AtmosphereCommon.hlsli", "ddgi/DdgiCommon.hlsli" },
        },
        {
            // Z 方向の解析積分 compute。
            "fog/FogIntegrate.hlsl",
            { { L"FogIntegrate_CS.cso", L"CSIntegrate", L"cs_6_0" },
              { L"FogTemporalV2_CS.cso", L"CSTemporal", L"cs_6_6", L"UNO_FOG_V2=1" },    // W2-C7
              { L"FogIntegrateV2_CS.cso", L"CSIntegrate", L"cs_6_6", L"UNO_FOG_V2=1" } },
            { "fog/FogCommon.hlsli", "fog/FogV2.hlsli", "atmosphere/AtmosphereCommon.hlsli", "ddgi/DdgiCommon.hlsli" },
        },
        {
            // W2-C7: 空キューブの SH L1 の射影（V2 だけ）。
            "fog/FogSkySh.hlsl",
            { { L"FogSkyShV2_CS.cso", L"CSSkySh", L"cs_6_6", L"UNO_FOG_V2=1" } },
            { "fog/FogCommon.hlsli", "fog/FogV2.hlsli", "atmosphere/AtmosphereCommon.hlsli", "ddgi/DdgiCommon.hlsli" },
        },
        {
            // シーン RT への合成（フルスクリーン三角形）。
            "fog/FogComposite.hlsl",
            {
                { L"FogComposite_VS.cso", L"FSTriVS", L"vs_6_0" },
                { L"FogComposite_PS.cso", L"PSMain",  L"ps_6_0" },
            },
            { "fog/FogCommon.hlsli", "post/FullscreenTri.hlsli" },
        },
    };
    return registry;
}

} // namespace

const std::vector<ShaderSource>& AllShaderSources()
{
    return BuildRegistry();
}

const ShaderSource* FindShaderSourceByRelPath(const std::string& relPath)
{
    const std::string needle = NormalizeRelPath(relPath);
    for (const auto& src : BuildRegistry())
    {
        if (NormalizeRelPath(src.relPath) == needle)
            return &src;
    }
    return nullptr;
}

std::vector<const ShaderSource*> FindShaderSourcesByStaticDep(const std::string& depRelPath)
{
    const std::string needle = NormalizeRelPath(depRelPath);
    std::vector<const ShaderSource*> out;
    for (const auto& src : BuildRegistry())
    {
        for (const char* dep : src.staticDeps)
        {
            if (NormalizeRelPath(dep) == needle)
            {
                out.push_back(&src);
                break;
            }
        }
    }
    return out;
}

} // namespace dx12e
