// ===========================================================================
// Application: PSO 再生成・レンダー解像度・PSO/SRV キャッシュ
// ---------------------------------------------------------------------------
// Application.cpp から機械分割した実装 TU。分割の全体像は ApplicationInternal.h。
// ===========================================================================
#include "core/ApplicationInternal.h"
#include "renderer/QualityLimits.h"
#include "core/sub/LightingState.h"
#include "core/sub/VgState.h"
#include "core/sub/McpIoState.h"
#include "core/sub/PlayState.h"
#include "ecs/components/CameraComponent.h"
#include "ecs/components/FoliageLayer.h"
#include "ecs/components/MeshRenderer.h"
#include "ecs/components/ParticleEmitter.h"
#include "ecs/components/Sprite2D.h"
#include "ecs/components/Terrain.h"
#include "ecs/components/WaterBody.h"
#include "resource/ShaderDiagnostics.h"
#include "core/LoadProfile.h"   // 段 0: シーン切替の計測（PSO の事前生成 / 作り直し）
#include "core/SplitScreen.h"
#include "core/AppAccess.h"
#include "editor/ViewportLogic.h"   // vp::FitTarget（画面比 16:9 の出どころ）
#include <cmath>
#include "renderer/ShadingSettings.h"
#include "renderer/GraphMaterialSystem.h"
#include "renderer/EpicCsm.h"
#include "renderer/ShadingV2Math.h"   // W2-C9: UsesLutV2
#include "renderer/TaauMath.h"
#include "graphics/RenderBackendExt.h"
#include "graphics/PsoCache.h"   // W2-CF1
#include <chrono>
#include <filesystem>
#include "renderer/foliage/FoliageSystem.h"

#include <iterator>

namespace dx12e
{
using namespace appdetail;

namespace
{

// ===== カスタムシェーダーの「契約」=====
// レジスタの使える範囲はルートシグネチャの直列化バイト列から自動で読むので、ここに書くのは
// 人間向けの意味づけだけ。書き忘れてもウソにはならない（範囲だけが出る）。
// これを PSO 生成失敗時の説明と、エディタの「書式ヘルプ」の両方で使い回す。

constexpr shaderdiag::SlotNote kMeshSlotNotes[] = {
    {'b', 0, "cbuffer PerObjectConstants … mvp, model, effectValue, _reserved, shaderParams（40 DWORD）"},
    {'b', 1, "cbuffer PerFrameConstants … view, proj, lightDir/time, lightColor/ambientStrength …（先頭から順に部分宣言してよい）"},
    {'b', 2, "PBR マテリアル定数（metallic, roughness, flags, uvScaleOffset。8 DWORD）"},
    {'t', 0, "アルベド（ベースカラー）テクスチャ"},
    {'t', 1, "法線マップ"},
    {'t', 2, "metallic-roughness マップ"},
    {'t', 3, "ボーン行列 StructuredBuffer（スキンドメッシュのみ）"},
    {'t', 4, "シャドウマップ（CSM）"},
    {'s', 0, "異方性 wrap サンプラー（アルベド等はこれ）"},
    {'s', 1, "シャドウ比較サンプラー"},
    {'s', 2, "IBL 用 linear clamp サンプラー"},
};

shaderdiag::Contract MakeMeshContract(ID3DBlob* rsBlob)
{
    shaderdiag::Contract c;
    c.title      = "メッシュ用カスタムシェーダー（MeshRenderer の Shader）";
    c.entryNote  = "VSMain / PSMain（vs_6_0 / ps_6_0）";
    c.rsBlob     = rsBlob ? rsBlob->GetBufferPointer() : nullptr;
    c.rsBlobSize = rsBlob ? rsBlob->GetBufferSize() : 0;
    c.notes      = kMeshSlotNotes;
    c.noteCount  = std::size(kMeshSlotNotes);
    c.extra =
        "  そのほかの約束事\n"
        "    ・VSInput は position/normal/color/texCoord/tangent/boneIndices/boneWeights の\n"
        "      順で宣言すること（Mesh::GetInputLayout と一致していないと PSO が作れません）。\n"
        "    ・PSMain は float4 ... : SV_TARGET を返します。出力は【リニア HDR】のまま。\n"
        "      トーンマップはポストプロセスの最終段が行うので、自分でガンマを掛けないこと。\n"
        "    ・cbuffer は先頭から順に部分宣言してよいが、フィールドの順序は変えないこと\n"
        "      （オフセットがずれて値が全部おかしくなります）。\n"
        "  雛形: ツールバーの「新規シェーダー」→ 種類「メッシュ用」で生成できます。";
    return c;
}

constexpr shaderdiag::SlotNote kSpriteSlotNotes[] = {
    {'b', 0, "変換行列 16 DWORD ＋ time 1 DWORD（float 1 個を末尾に足すと経過秒が読めます）"},
    {'t', 0, "スプライトのテクスチャ"},
    {'s', 0, "linear clamp サンプラー"},
};

shaderdiag::Contract MakeSpriteContract(ID3DBlob* rsBlob)
{
    shaderdiag::Contract c;
    c.title      = "スプライト用カスタムシェーダー（Sprite2D の Shader）";
    c.entryNote  = "VSMain / PSMain（vs_6_0 / ps_6_0）";
    c.rsBlob     = rsBlob ? rsBlob->GetBufferPointer() : nullptr;
    c.rsBlobSize = rsBlob ? rsBlob->GetBufferSize() : 0;
    c.notes      = kSpriteSlotNotes;
    c.noteCount  = std::size(kSpriteSlotNotes);
    c.extra =
        "  そのほかの約束事\n"
        "    ・VSInput は SpriteRenderer::GetInputLayout と一致させること。\n"
        "    ・b0 は VERTEX 可視です（PS からは読めません）。\n"
        "    ・PSMain は float4 ... : SV_TARGET を返します。深度は書きません。";
    return c;
}

} // namespace


// ---------------------------------------------------------------------------
// シェーダーホットリロード用 PSO 再生成群
// 初回(Initialize)・以降の再生成(ShaderManager 経由のホットリロード)の両方から呼ばれる。
// 既存 unique_ptr が非 null ならオブジェクトを作り直さず Initialize() し直す(ComPtr 再代入のみ)。
// ModelThumbnailRenderer 等が PipelineState* の生ポインタを保持しているため、住所を変えないことが必須。
// ---------------------------------------------------------------------------
// Q2: ライティング単位が「物理」のときはフォワード系の PS を *Phys_PS.cso（-D UNO_PHYSICAL_LIGHTS=1）へ差し替える。
// .cso が無ければ従来のものへ縮退する（警告つき）。従来モードでは名前をそのまま返す＝既定の経路は 1 バイトも変わらない。
static std::wstring FwdPsName(bool physical, const wchar_t* normal, const wchar_t* phys)
{
    if (!physical) return normal;
    auto probe = ShaderCompiler::LoadFromFile(PathResolver::ShaderDirW() + phys);
    if (probe.GetSize() == 0)
    {
        Logger::Warn("{} が無い: 物理ライティング単位を使えないので従来の {} で描画します（ビルドし直してください）", 
                     PathResolver::WideToUtf8(phys), PathResolver::WideToUtf8(normal));
        return normal;
    }
    return phys;
}

// W1-C3 MH-0a: UNO_SHADING_V2 の軸。今の PSO に反映済みの shadingRevision（1 = V1 / 2 = V2）と、V2 の .cso から作れた PSO の数。
// Application.h は W1 では凍結なので、メンバにせずこの TU の中に持つ（Application は 1 個しか無い）。
// 切り替えは AppAccess::UpdateShadingRevision（Run ループの先頭 = フレーム外）だけが行う。既存シーンは V1 のまま＝既定の経路は 1 バイトも変わらない。
static u8  s_shadingRevApplied = 1;
static bool s_v2Degraded[3]    = {false, false, false};   // [0]=フォワード（MASK 含む）[1]=スキンド [2]=地形: V2 要求なのに V1 へ縮退した（W1-C6 のバイアス判定）
static int s_v2PsoCount[3]     = {0, 0, 0};   // [0] = フォワード（静的）、[1] = スキンド、[2] = 地形

// V2 のときは V2 の .cso（*V2_PS.cso）を選ぶ。無ければ（ビルドし忘れ）警告して V1 へ縮退する。*usedV2 は V2 を選べたかどうか。
// V1（v2=false）のときは FwdPsName と同じ＝名前をそのまま返す。
static std::wstring FwdPsNameRev(bool physical, bool v2, const wchar_t* normal, const wchar_t* phys,
                                 const wchar_t* normalV2, const wchar_t* physV2, bool* usedV2)
{
    if (usedV2) *usedV2 = false;
    if (!v2) return FwdPsName(physical, normal, phys);
    const wchar_t* want = physical ? physV2 : normalV2;
    auto probe = ShaderCompiler::LoadFromFile(PathResolver::ShaderDirW() + want);
    if (probe.GetSize() == 0)
    {
        Logger::Warn("{} が無い: shadingRevision=2 を使えないので V1 のシェーダで描画します（ビルドし直してください）", PathResolver::WideToUtf8(want));
        return FwdPsName(physical, normal, phys);
    }
    if (usedV2) *usedV2 = true;
    return want;
}

void Application::RecreateForwardPsos()
{
    // W2-CF1（CF の 1 行。本体は末尾の lane-C:cf）: PsoCache を最初の PSO より前に開く / 起動時の PSO を並列に先作りする（再入は即戻る）
    AppAccess::PsoCachePreamble(*this);
    const bool physUnits = (m_lightingUnitsApplied == 1);
    const bool v2 = (s_shadingRevApplied == 2);
    bool v2Ps = false, v2PsMask = false;
    auto vs = ShaderCompiler::LoadFromFile(PathResolver::ShaderDirW() + L"Forward_VS.cso");
    auto ps = ShaderCompiler::LoadFromFile(PathResolver::ShaderDirW()
        + FwdPsNameRev(physUnits, v2, L"Forward_PS.cso", L"ForwardPhys_PS.cso", L"ForwardV2_PS.cso", L"ForwardPhysV2_PS.cso", &v2Ps));

    // 通常 forward は DepthFunc=LESS（既定）。毎フレーム深度を 1.0 へクリアして描くため、
    // 同深度フラグメントは先勝ち（従来の z-fight 解決を維持）。
    PipelineStateBuilder builder;
    builder.SetRootSignature(m_rootSignature->Get())
           .SetVertexShader(vs.GetData(), vs.GetSize())
           .SetPixelShader(ps.GetData(), ps.GetSize())
           .SetInputLayout(Mesh::GetInputLayout(), Mesh::GetInputLayoutCount())
           .SetRenderTargetFormat(kSceneColorFormat)  // 描き込み先はシーンRT(HDR)。swapchain形式だとRTV不一致
           .SetDepthStencilFormat(DXGI_FORMAT_D32_FLOAT)
           .SetDepthEnabled(true)
           .SetCullMode(D3D12_CULL_MODE_NONE);  // 両面描画（片面メッシュ対応）

    if (!m_pipelineState) m_pipelineState = std::make_unique<PipelineState>();
    // 起動時間: 独立した PSO は PipelineStateBatch でまとめて並列に作る（キャッシュが無い初回は 1 本 0.8 秒前後かかるため）。
    PipelineStateBatch psoBatch;
    psoBatch.Add(*m_pipelineState, builder);

    // 深度プリパス併用(SSAO)時専用の LESS_EQUAL バリアント。プリパスが書いた深度を
    // forward で再利用するため、同一深度を通す必要がある（通常経路の z-fight 解決は変えない）。
    builder.SetDepthFunc(D3D12_COMPARISON_FUNC_LESS_EQUAL);
    if (!m_pipelineStateLEqual) m_pipelineStateLEqual = std::make_unique<PipelineState>();
    psoBatch.Add(*m_pipelineStateLEqual, builder);

    // 自動インスタンシング版（VS だけ差し替え、slot1 に per-instance world を足す）。
    // LESS / LESS_EQUAL の 2 種を通常版と対にして作る。
    {
        auto vsInst = ShaderCompiler::LoadFromFile(PathResolver::ShaderDirW() + L"ForwardInstanced_VS.cso");
        if (vsInst.GetSize() > 0)
        {
            PipelineStateBuilder ib;
            ib.SetRootSignature(m_rootSignature->Get())
              .SetVertexShader(vsInst.GetData(), vsInst.GetSize())
              .SetPixelShader(ps.GetData(), ps.GetSize())
              .SetInputLayout(Mesh::GetInstancedInputLayout(), Mesh::GetInstancedInputLayoutCount())
              .SetRenderTargetFormat(kSceneColorFormat)
              .SetDepthStencilFormat(DXGI_FORMAT_D32_FLOAT)
              .SetDepthEnabled(true)
              .SetCullMode(D3D12_CULL_MODE_NONE);
            if (!m_pipelineStateInst) m_pipelineStateInst = std::make_unique<PipelineState>();
            psoBatch.Add(*m_pipelineStateInst, ib);

            ib.SetDepthFunc(D3D12_COMPARISON_FUNC_LESS_EQUAL);
            if (!m_pipelineStateInstLEqual) m_pipelineStateInstLEqual = std::make_unique<PipelineState>();
            psoBatch.Add(*m_pipelineStateInstLEqual, ib);
        }
    }

    // ---- MASK（アルファクリップ）バリアント ----------------------------------
    // PS だけ ForwardMask_PS（-D ALPHA_TEST）に差し替える。頂点処理も PSO の他の状態も同じ。
    // ★clip を含む PS は early-Z が効かないので不透明とは別 PSO にしてある（性能の分離）。
    {
        auto psMask = ShaderCompiler::LoadFromFile(PathResolver::ShaderDirW() + FwdPsNameRev(physUnits, v2, L"ForwardMask_PS.cso", L"ForwardMaskPhys_PS.cso", L"ForwardMaskV2_PS.cso", L"ForwardMaskPhysV2_PS.cso", &v2PsMask));
        if (psMask.GetSize() > 0)
        {
            PipelineStateBuilder mb;
            mb.SetRootSignature(m_rootSignature->Get())
              .SetVertexShader(vs.GetData(), vs.GetSize())
              .SetPixelShader(psMask.GetData(), psMask.GetSize())
              .SetInputLayout(Mesh::GetInputLayout(), Mesh::GetInputLayoutCount())
              .SetRenderTargetFormat(kSceneColorFormat)
              .SetDepthStencilFormat(DXGI_FORMAT_D32_FLOAT)
              .SetDepthEnabled(true)
              .SetCullMode(D3D12_CULL_MODE_NONE);
            if (!m_pipelineStateMask) m_pipelineStateMask = std::make_unique<PipelineState>();
            psoBatch.Add(*m_pipelineStateMask, mb);

            mb.SetDepthFunc(D3D12_COMPARISON_FUNC_LESS_EQUAL);
            if (!m_pipelineStateMaskLEqual) m_pipelineStateMaskLEqual = std::make_unique<PipelineState>();
            psoBatch.Add(*m_pipelineStateMaskLEqual, mb);

            auto vsInstM = ShaderCompiler::LoadFromFile(PathResolver::ShaderDirW() + L"ForwardInstanced_VS.cso");
            if (vsInstM.GetSize() > 0)
            {
                PipelineStateBuilder ib;
                ib.SetRootSignature(m_rootSignature->Get())
                  .SetVertexShader(vsInstM.GetData(), vsInstM.GetSize())
                  .SetPixelShader(psMask.GetData(), psMask.GetSize())
                  .SetInputLayout(Mesh::GetInstancedInputLayout(), Mesh::GetInstancedInputLayoutCount())
                  .SetRenderTargetFormat(kSceneColorFormat)
                  .SetDepthStencilFormat(DXGI_FORMAT_D32_FLOAT)
                  .SetDepthEnabled(true)
                  .SetCullMode(D3D12_CULL_MODE_NONE);
                if (!m_pipelineStateInstMask) m_pipelineStateInstMask = std::make_unique<PipelineState>();
                psoBatch.Add(*m_pipelineStateInstMask, ib);

                ib.SetDepthFunc(D3D12_COMPARISON_FUNC_LESS_EQUAL);
                if (!m_pipelineStateInstMaskLEqual) m_pipelineStateInstMaskLEqual = std::make_unique<PipelineState>();
                psoBatch.Add(*m_pipelineStateInstMaskLEqual, ib);
            }
        }
        else
        {
            Logger::Warn("ForwardMask_PS.cso が無い: アルファクリップ(MASK)は不透明として描画されます");
        }
    }

    // ---- BLEND（アルファブレンド）バリアント ---------------------------------
    // 深度書き込み OFF ＋ 深度テスト LESS。半透明は BuildDrawList が後→前に並べて最後に描く。
    {
        PipelineStateBuilder bb;
        bb.SetRootSignature(m_rootSignature->Get())
          .SetVertexShader(vs.GetData(), vs.GetSize())
          .SetPixelShader(ps.GetData(), ps.GetSize())
          .SetInputLayout(Mesh::GetInputLayout(), Mesh::GetInputLayoutCount())
          .SetRenderTargetFormat(kSceneColorFormat)
          .SetDepthStencilFormat(DXGI_FORMAT_D32_FLOAT)
          .SetDepthEnabled(true)
          .SetDepthWrite(false)
          .SetAlphaBlendEnabled(true)
          .SetCullMode(D3D12_CULL_MODE_NONE);
        if (!m_pipelineStateBlend) m_pipelineStateBlend = std::make_unique<PipelineState>();
        psoBatch.Add(*m_pipelineStateBlend, bb);
    }

    // サムネイル描画用バリアント。ModelThumbnailRenderer の RT は R8G8B8A8 で
    // ポストプロセス(トーンマップ)を通らないため、シェーダー内で ACES+ガンマまで
    // 済ませる LDR 直出力の PS を使う。
    auto psLdr = ShaderCompiler::LoadFromFile(PathResolver::ShaderDirW() + L"ForwardLdr_PS.cso");
    builder.SetDepthFunc(D3D12_COMPARISON_FUNC_LESS);
    builder.SetRenderTargetFormat(DXGI_FORMAT_R8G8B8A8_UNORM);
    builder.SetPixelShader(psLdr.GetData(), psLdr.GetSize());
    if (!m_pipelineStateThumb) m_pipelineStateThumb = std::make_unique<PipelineState>();
    psoBatch.Add(*m_pipelineStateThumb, builder);
    psoBatch.Run(*m_graphicsDevice);

    // V2 の .cso から作れた PSO の数（通常 5 本 = 通常 / LEqual / インスタンス 2 / BLEND、MASK 4 本）。MCP の get_shading が読む。
    auto cnt = [](const std::unique_ptr<PipelineState>& p) { return (p && p->Get()) ? 1 : 0; };
    s_v2PsoCount[0] = (v2Ps ? cnt(m_pipelineState) + cnt(m_pipelineStateLEqual) + cnt(m_pipelineStateInst) + cnt(m_pipelineStateInstLEqual) + cnt(m_pipelineStateBlend) : 0)
                    + (v2PsMask ? cnt(m_pipelineStateMask) + cnt(m_pipelineStateMaskLEqual) + cnt(m_pipelineStateInstMask) + cnt(m_pipelineStateInstMaskLEqual) : 0);
    s_v2Degraded[0] = v2 && !(v2Ps && v2PsMask);
    if (v2) Logger::Info("shadingRevision=2: フォワードの V2 PSO {} 本（PS: {} / MASK PS: {}）", s_v2PsoCount[0], v2Ps ? "V2" : "V1 に縮退", v2PsMask ? "V2" : "V1 に縮退");
}

void Application::RecreateSkinnedPsos()
{
    const bool physUnits = (m_lightingUnitsApplied == 1);
    const bool v2 = (s_shadingRevApplied == 2);
    bool v2Ps = false, v2PsMask = false;
    auto vs = ShaderCompiler::LoadFromFile(PathResolver::ShaderDirW() + L"ForwardSkinned_VS.cso");
    auto ps = ShaderCompiler::LoadFromFile(PathResolver::ShaderDirW()
        + FwdPsNameRev(physUnits, v2, L"Forward_PS.cso", L"ForwardPhys_PS.cso", L"ForwardV2_PS.cso", L"ForwardPhysV2_PS.cso", &v2Ps));

    // 通常 forward(skinned) は DepthFunc=LESS（既定）。SSAO 無効時の z-fight 解決を維持。
    PipelineStateBuilder builder;
    builder.SetRootSignature(m_rootSignature->Get())
           .SetVertexShader(vs.GetData(), vs.GetSize())
           .SetPixelShader(ps.GetData(), ps.GetSize())
           .SetInputLayout(Mesh::GetInputLayout(), Mesh::GetInputLayoutCount())
           .SetRenderTargetFormat(kSceneColorFormat)
           .SetDepthStencilFormat(DXGI_FORMAT_D32_FLOAT)
           .SetDepthEnabled(true)
           .SetCullMode(D3D12_CULL_MODE_NONE);

    if (!m_skinnedPipelineState) m_skinnedPipelineState = std::make_unique<PipelineState>();
    PipelineStateBatch psoBatch;   // 独立した PSO は並列に作る（起動時間。RecreateForwardPsos と同じ）
    psoBatch.Add(*m_skinnedPipelineState, builder);

    // 深度プリパス併用(SSAO)時専用の LESS_EQUAL バリアント。
    builder.SetDepthFunc(D3D12_COMPARISON_FUNC_LESS_EQUAL);
    if (!m_skinnedPipelineStateLEqual) m_skinnedPipelineStateLEqual = std::make_unique<PipelineState>();
    psoBatch.Add(*m_skinnedPipelineStateLEqual, builder);

    // MASK（髪・まつ毛・葉を持つキャラ）。PS だけ差し替える。
    {
        auto psMask = ShaderCompiler::LoadFromFile(PathResolver::ShaderDirW() + FwdPsNameRev(physUnits, v2, L"ForwardMask_PS.cso", L"ForwardMaskPhys_PS.cso", L"ForwardMaskV2_PS.cso", L"ForwardMaskPhysV2_PS.cso", &v2PsMask));
        if (psMask.GetSize() > 0)
        {
            PipelineStateBuilder mb;
            mb.SetRootSignature(m_rootSignature->Get())
              .SetVertexShader(vs.GetData(), vs.GetSize())
              .SetPixelShader(psMask.GetData(), psMask.GetSize())
              .SetInputLayout(Mesh::GetInputLayout(), Mesh::GetInputLayoutCount())
              .SetRenderTargetFormat(kSceneColorFormat)
              .SetDepthStencilFormat(DXGI_FORMAT_D32_FLOAT)
              .SetDepthEnabled(true)
              .SetCullMode(D3D12_CULL_MODE_NONE);
            if (!m_skinnedPipelineStateMask) m_skinnedPipelineStateMask = std::make_unique<PipelineState>();
            psoBatch.Add(*m_skinnedPipelineStateMask, mb);
            mb.SetDepthFunc(D3D12_COMPARISON_FUNC_LESS_EQUAL);
            if (!m_skinnedPipelineStateMaskLEqual) m_skinnedPipelineStateMaskLEqual = std::make_unique<PipelineState>();
            psoBatch.Add(*m_skinnedPipelineStateMaskLEqual, mb);
        }
    }
    // BLEND
    {
        PipelineStateBuilder bb;
        bb.SetRootSignature(m_rootSignature->Get())
          .SetVertexShader(vs.GetData(), vs.GetSize())
          .SetPixelShader(ps.GetData(), ps.GetSize())
          .SetInputLayout(Mesh::GetInputLayout(), Mesh::GetInputLayoutCount())
          .SetRenderTargetFormat(kSceneColorFormat)
          .SetDepthStencilFormat(DXGI_FORMAT_D32_FLOAT)
          .SetDepthEnabled(true)
          .SetDepthWrite(false)
          .SetAlphaBlendEnabled(true)
          .SetCullMode(D3D12_CULL_MODE_NONE);
        if (!m_skinnedPipelineStateBlend) m_skinnedPipelineStateBlend = std::make_unique<PipelineState>();
        psoBatch.Add(*m_skinnedPipelineStateBlend, bb);
    }
    psoBatch.Run(*m_graphicsDevice);

    auto cnt = [](const std::unique_ptr<PipelineState>& p) { return (p && p->Get()) ? 1 : 0; };
    s_v2PsoCount[1] = (v2Ps ? cnt(m_skinnedPipelineState) + cnt(m_skinnedPipelineStateLEqual) + cnt(m_skinnedPipelineStateBlend) : 0)
                    + (v2PsMask ? cnt(m_skinnedPipelineStateMask) + cnt(m_skinnedPipelineStateMaskLEqual) : 0);
    s_v2Degraded[1] = v2 && !(v2Ps && v2PsMask);
    if (v2) Logger::Info("shadingRevision=2: スキンドの V2 PSO {} 本", s_v2PsoCount[1]);
}

void Application::RecreateGridPso()
{
    auto vs = ShaderCompiler::LoadFromFile(PathResolver::ShaderDirW() + L"ForwardGrid_VS.cso");
    auto ps = ShaderCompiler::LoadFromFile(PathResolver::ShaderDirW() + L"ForwardGrid_PS.cso");

    PipelineStateBuilder builder;
    builder.SetRootSignature(m_rootSignature->Get())
           .SetVertexShader(vs.GetData(), vs.GetSize())
           .SetPixelShader(ps.GetData(), ps.GetSize())
           .SetInputLayout(Mesh::GetInputLayout(), Mesh::GetInputLayoutCount())
           .SetRenderTargetFormat(kSceneColorFormat)
           .SetDepthStencilFormat(DXGI_FORMAT_D32_FLOAT)
           .SetDepthEnabled(true)
           .SetDepthWrite(false)        // 深度を書かない＝床など同一平面の不透明物を隠さない
           .SetAlphaBlendEnabled(true)
           .SetCullMode(D3D12_CULL_MODE_NONE);
    // 深度バイアスは掛けない。PS が交差点から正確な深度(SV_Depth)を出し、床に勝つ分の寄せも PS 側で行う
    // （旧 SetDepthBias(-100,-1) は浅い角度で巨大になり、浮いた物の上に線が乗ってチラついていた）。

    if (!m_gridPipelineState) m_gridPipelineState = std::make_unique<PipelineState>();
    m_gridPipelineState->Initialize(*m_graphicsDevice, builder);
}

void Application::RecreateTerrainPsos()
{
    // 地形マテリアル（4 レイヤースプラット）。ルートシグネチャ・入力レイアウト・RT 形式は
    // 通常 forward とまったく同じで、VS/PS だけ差し替える。
    // ★t0/t1 に Texture2DArray を張るのはここではなく EnsureTerrainSrv（PSO には関係しない）。
    const bool v2 = (s_shadingRevApplied == 2);
    bool v2Ps = false;
    auto vs = ShaderCompiler::LoadFromFile(PathResolver::ShaderDirW() + L"Terrain_VS.cso");
    auto ps = ShaderCompiler::LoadFromFile(PathResolver::ShaderDirW()
        + FwdPsNameRev(m_lightingUnitsApplied == 1, v2, L"Terrain_PS.cso", L"TerrainPhys_PS.cso", L"TerrainV2_PS.cso", L"TerrainPhysV2_PS.cso", &v2Ps));
    if (vs.GetSize() == 0 || ps.GetSize() == 0)
    {
        // .cso が無い＝ビルドし忘れ。地形は layerSetPath 空なら従来経路で描けるので致命ではない。
        Logger::Warn("Terrain_VS/PS.cso が読めません（地形スプラットは無効。従来経路で描画します）");
        s_v2Degraded[2] = false;   // .cso が無い＝地形は描かない（縮退ではない）
        s_v2PsoCount[2] = 0;   // 古い値を残さない（get_shading の v2Pso が嘘になる）
        return;
    }

    PipelineStateBuilder builder;
    builder.SetRootSignature(m_rootSignature->Get())
           .SetVertexShader(vs.GetData(), vs.GetSize())
           .SetPixelShader(ps.GetData(), ps.GetSize())
           .SetInputLayout(Mesh::GetInputLayout(), Mesh::GetInputLayoutCount())
           .SetRenderTargetFormat(kSceneColorFormat)
           .SetDepthStencilFormat(DXGI_FORMAT_D32_FLOAT)
           .SetDepthEnabled(true)
           .SetCullMode(D3D12_CULL_MODE_NONE);

    if (!m_terrainPipelineState) m_terrainPipelineState = std::make_unique<PipelineState>();
    PipelineStateBatch psoBatch;
    psoBatch.Add(*m_terrainPipelineState, builder);

    // 深度プリパス併用時の LESS_EQUAL バリアント（地形は不透明なのでプリパスに乗る）。
    builder.SetDepthFunc(D3D12_COMPARISON_FUNC_LESS_EQUAL);
    if (!m_terrainPipelineStateLEqual) m_terrainPipelineStateLEqual = std::make_unique<PipelineState>();
    psoBatch.Add(*m_terrainPipelineStateLEqual, builder);
    psoBatch.Run(*m_graphicsDevice);

    s_v2PsoCount[2] = v2Ps ? ((m_terrainPipelineState->Get() ? 1 : 0) + (m_terrainPipelineStateLEqual->Get() ? 1 : 0)) : 0;
    s_v2Degraded[2] = v2 && !v2Ps;
    if (v2) Logger::Info("shadingRevision=2: 地形の V2 PSO {} 本", s_v2PsoCount[2]);
}

void Application::RecreateEmissivePso()
{
    auto vs = ShaderCompiler::LoadFromFile(PathResolver::ShaderDirW() + L"Emissive_VS.cso");
    auto ps = ShaderCompiler::LoadFromFile(PathResolver::ShaderDirW() + L"Emissive_PS.cso");

    // インスタンシング版（slot1=MeshInstanceData）。Emissive.hlsl は instanced VS。
    PipelineStateBuilder builder;
    builder.SetRootSignature(m_rootSignature->Get())
           .SetVertexShader(vs.GetData(), vs.GetSize())
           .SetPixelShader(ps.GetData(), ps.GetSize())
           .SetInputLayout(Mesh::GetInstancedInputLayout(), Mesh::GetInstancedInputLayoutCount())
           .SetRenderTargetFormat(kSceneColorFormat)
           .SetDepthStencilFormat(DXGI_FORMAT_D32_FLOAT)
           .SetDepthEnabled(true)
           .SetDepthWrite(false)
           .SetAdditiveBlendEnabled(true)
           .SetCullMode(D3D12_CULL_MODE_NONE);

    if (!m_emissivePipelineState) m_emissivePipelineState = std::make_unique<PipelineState>();
    m_emissivePipelineState->Initialize(*m_graphicsDevice, builder);
}

void Application::RecreateShadowPsos()
{
    // Shadow PSO (depth-only, no pixel shader, with depth bias)
    {
        auto vs = ShaderCompiler::LoadFromFile(PathResolver::ShaderDirW() + L"ShadowPass_VS.cso");
        PipelineStateBuilder builder;
        builder.SetRootSignature(m_rootSignature->Get())
               .SetVertexShader(vs.GetData(), vs.GetSize())
               .SetInputLayout(Mesh::GetInputLayout(), Mesh::GetInputLayoutCount())
               .SetRenderTargetFormat(DXGI_FORMAT_UNKNOWN)
               .SetDepthStencilFormat(DXGI_FORMAT_D32_FLOAT)
               .SetDepthEnabled(true)
               .SetDepthBias(8000, 2.0f);

        if (!m_shadowPipelineState) m_shadowPipelineState = std::make_unique<PipelineState>();
        m_shadowPipelineState->Initialize(*m_graphicsDevice, builder);
    }

    // Shadow インスタンシング版（slot1=per-instance world）。b0 には transpose(lightVP) を入れる。
    {
        auto vs = ShaderCompiler::LoadFromFile(PathResolver::ShaderDirW() + L"ShadowPassInstanced_VS.cso");
        if (vs.GetSize() > 0)
        {
            PipelineStateBuilder builder;
            builder.SetRootSignature(m_rootSignature->Get())
                   .SetVertexShader(vs.GetData(), vs.GetSize())
                   .SetInputLayout(Mesh::GetInstancedInputLayout(), Mesh::GetInstancedInputLayoutCount())
                   .SetRenderTargetFormat(DXGI_FORMAT_UNKNOWN)
                   .SetDepthStencilFormat(DXGI_FORMAT_D32_FLOAT)
                   .SetDepthEnabled(true)
                   .SetDepthBias(8000, 2.0f);
            if (!m_shadowPipelineStateInst) m_shadowPipelineStateInst = std::make_unique<PipelineState>();
            m_shadowPipelineStateInst->Initialize(*m_graphicsDevice, builder);
        }
    }

    // Shadow Skinned PSO
    {
        auto vs = ShaderCompiler::LoadFromFile(PathResolver::ShaderDirW() + L"ShadowPassSkinned_VS.cso");
        PipelineStateBuilder builder;
        builder.SetRootSignature(m_rootSignature->Get())
               .SetVertexShader(vs.GetData(), vs.GetSize())
               .SetInputLayout(Mesh::GetInputLayout(), Mesh::GetInputLayoutCount())
               .SetRenderTargetFormat(DXGI_FORMAT_UNKNOWN)
               .SetDepthStencilFormat(DXGI_FORMAT_D32_FLOAT)
               .SetDepthEnabled(true)
               .SetDepthBias(8000, 2.0f);

        if (!m_shadowSkinnedPipelineState) m_shadowSkinnedPipelineState = std::make_unique<PipelineState>();
        m_shadowSkinnedPipelineState->Initialize(*m_graphicsDevice, builder);
    }

    // MASK マテリアル用（葉の影を葉の形に抜く）
    RecreateDepthMaskPsos(/*forShadow*/ true);
    if (m_backendExt) m_backendExt->epicCsm.dirty = true;   // W1-C6: 再読込み後、Epic の影 PSO も作り直す（UpdateEpicCsm）
}

// ShadowMask.hlsl バリアントの深度 PSO を 3 本作る（静的 / インスタンシング / スキンド）。
// depthBias>0 なら影パス用（bias あり）、0 ならカメラの深度プリパス用（bias なし）。
// PS(clip 入り)を持つので RTV は無しのまま＝深度だけを正しく抜く。
void Application::RecreateDepthMaskPsos(bool forShadow)
{
    const i32 bias      = forShadow ? 8000 : 0;
    const f32 slopeBias = forShadow ? 2.0f : 0.0f;
    auto ps = ShaderCompiler::LoadFromFile(PathResolver::ShaderDirW() + L"ShadowMask_PS.cso");
    if (ps.GetSize() == 0)
    {
        Logger::Warn("ShadowMask_PS.cso が無い: アルファクリップの影が板のままになります");
        return;
    }
    struct Item { const wchar_t* vsName; bool instanced; std::unique_ptr<PipelineState>* out; };
    const Item items[3] = {
        { L"ShadowMask_VS.cso",          false, forShadow ? &m_shadowMaskPSO        : &m_depthPrepassMaskPSO },
        { L"ShadowMaskInstanced_VS.cso", true,  forShadow ? &m_shadowMaskPSOInst    : &m_depthPrepassMaskPSOInst },
        { L"ShadowMaskSkinned_VS.cso",   false, forShadow ? &m_shadowMaskPSOSkinned : &m_depthPrepassMaskPSOSkinned },
    };
    for (const auto& it : items)
    {
        auto vs = ShaderCompiler::LoadFromFile(PathResolver::ShaderDirW() + it.vsName);
        if (vs.GetSize() == 0) continue;
        PipelineStateBuilder b;
        b.SetRootSignature(m_rootSignature->Get())
         .SetVertexShader(vs.GetData(), vs.GetSize())
         .SetPixelShader(ps.GetData(), ps.GetSize())
         .SetRenderTargetFormat(DXGI_FORMAT_UNKNOWN)
         .SetDepthStencilFormat(DXGI_FORMAT_D32_FLOAT)
         .SetDepthEnabled(true)
         .SetCullMode(D3D12_CULL_MODE_NONE);
        if (it.instanced)
            b.SetInputLayout(Mesh::GetInstancedInputLayout(), Mesh::GetInstancedInputLayoutCount());
        else
            b.SetInputLayout(Mesh::GetInputLayout(), Mesh::GetInputLayoutCount());
        if (forShadow) b.SetDepthBias(bias, slopeBias);
        if (!*it.out) *it.out = std::make_unique<PipelineState>();
        (*it.out)->Initialize(*m_graphicsDevice, b);
    }
}

void Application::RecreateDepthPrepassPsos()
{
    // 深度プリパス PSO（SSAO 用カメラ深度。bias なし・カメラ視点・D32・RTVなし）。
    // ShadowPass_VS は b0 の mvp で頂点変換するだけなので、b0 に world*cameraVP を渡せば流用できる。
    {
        auto vs = ShaderCompiler::LoadFromFile(PathResolver::ShaderDirW() + L"ShadowPass_VS.cso");
        PipelineStateBuilder builder;
        builder.SetRootSignature(m_rootSignature->Get())
               .SetVertexShader(vs.GetData(), vs.GetSize())
               .SetInputLayout(Mesh::GetInputLayout(), Mesh::GetInputLayoutCount())
               .SetRenderTargetFormat(DXGI_FORMAT_UNKNOWN)
               .SetDepthStencilFormat(DXGI_FORMAT_D32_FLOAT)
               .SetDepthEnabled(true)
               .SetCullMode(D3D12_CULL_MODE_NONE);  // bias なし（カメラ深度をそのまま使う）
        if (!m_depthPrepassPSO) m_depthPrepassPSO = std::make_unique<PipelineState>();
        m_depthPrepassPSO->Initialize(*m_graphicsDevice, builder);
    }
    {
        // 深度プリパスのインスタンシング版（bias なし・その他は影版と同条件）
        auto vs = ShaderCompiler::LoadFromFile(PathResolver::ShaderDirW() + L"ShadowPassInstanced_VS.cso");
        if (vs.GetSize() > 0)
        {
            PipelineStateBuilder builder;
            builder.SetRootSignature(m_rootSignature->Get())
                   .SetVertexShader(vs.GetData(), vs.GetSize())
                   .SetInputLayout(Mesh::GetInstancedInputLayout(), Mesh::GetInstancedInputLayoutCount())
                   .SetRenderTargetFormat(DXGI_FORMAT_UNKNOWN)
                   .SetDepthStencilFormat(DXGI_FORMAT_D32_FLOAT)
                   .SetDepthEnabled(true)
                   .SetCullMode(D3D12_CULL_MODE_NONE);
            if (!m_depthPrepassPSOInst) m_depthPrepassPSOInst = std::make_unique<PipelineState>();
            m_depthPrepassPSOInst->Initialize(*m_graphicsDevice, builder);
        }
    }
    {
        // forward(ForwardSkinned) とクリップ Z をビット一致させる専用スキンド深度プリパス。
        // ShadowPassSkinned はスキニング演算順(sum(w*mul(pos,B))) と totalWeight==0 フォールバックが
        // forward(mul(pos,sum(w*B)) / フォールバック無し) と違い、SSAO の深度再利用で z-fight/欠落を招く。
        auto vs = ShaderCompiler::LoadFromFile(PathResolver::ShaderDirW() + L"DepthPrepassSkinned_VS.cso");
        PipelineStateBuilder builder;
        builder.SetRootSignature(m_rootSignature->Get())
               .SetVertexShader(vs.GetData(), vs.GetSize())
               .SetInputLayout(Mesh::GetInputLayout(), Mesh::GetInputLayoutCount())
               .SetRenderTargetFormat(DXGI_FORMAT_UNKNOWN)
               .SetDepthStencilFormat(DXGI_FORMAT_D32_FLOAT)
               .SetDepthEnabled(true)
               .SetCullMode(D3D12_CULL_MODE_NONE);
        if (!m_depthPrepassSkinnedPSO) m_depthPrepassSkinnedPSO = std::make_unique<PipelineState>();
        m_depthPrepassSkinnedPSO->Initialize(*m_graphicsDevice, builder);
    }

    // MASK マテリアル用（プリパスが葉の隙間まで深度を書くと、その裏の物が
    // forward の LESS_EQUAL で弾かれて「葉の隙間が真っ黒」になる）
    RecreateDepthMaskPsos(/*forShadow*/ false);
}

// 深度+速度プリパス（PrepassMode::DepthVelocityGBuffer）の PSO 3 本。
// 深度プリパス PSO との唯一の違いは「RTV に速度バッファ(RG16F)を持つ」ことと VS/PS。
// 深度をフォワードとビット一致させるため、VS の演算順は ShadowPass / DepthPrepassSkinned と
// 完全に揃えてある（shaders/velocity/*.hlsl のヘッダコメント参照）。
// TAA の履歴と、速度の再投影に使う前フレーム情報をまとめて捨てる。
// シーンロード / Play↔Editor 遷移 / リサイズで呼ぶこと。忘れると「切替直後に
// 前のシーンの絵が半透明で残る」という気味の悪いバグになる。
bool Application::ScreenSpaceViewSupported() const
{
    return !(m_editorCtx && m_editorCtx->view2D) && m_camera && !m_camera->IsOrthographic();
}

void Application::BeginDeterministicHistory()
{
    InvalidateTemporalHistory();
    // 「撮る前に何フレーム回っていたか」を絵に残さない: ここに入れないと RT 影のデノイザが前の撮影の履歴（実乱数のシードで
    // 溜めたもの）を混ぜ、DDGI は GPU 時間の実測で間引いた状態から始まって、撮るたびに絵がずれる。
    if (m_rtScreenPass) m_rtScreenPass->InvalidateShadowHistory();
    if (m_rtReflection) m_rtReflection->InvalidateHistory();
    if (m_ddgi)         m_ddgi->ResetForDeterministicCapture();
}

void Application::InvalidateTemporalHistory(bool includeDdgi)
{
    if (m_taaPass) m_taaPass->InvalidateHistory();
    if (m_upscaler) m_upscaler->ResetHistory();   // DLSS も次の評価を reset=1 で（前のシーン / 解像度の履歴を使わない）
    // SSR/SSGI も「前フレームカラー」と時間蓄積の履歴を持っている。捨てないと
    // シーン切替直後の 1 フレームだけ前のシーンの色が反射/間接光として写り込む。
    if (m_screenSpaceGi) m_screenSpaceGi->InvalidateHistory();
    // ボリュメトリックフォグの froxel ボリュームも時間再投影の履歴を持っている。
    if (m_volumetricFogPass) m_volumetricFogPass->InvalidateHistory();
    // ★DDGI のプローブも hysteresis 0.97 の時間蓄積を持つ。ここに無かったので、
    //   シーン切替 / Play / Stop で**前のシーンの間接光がプローブに残った**
    //   （プローブ格子はワールド固定なので、暗い洞窟に明るい部屋の照り返しが 1〜2 秒残る）。
    //   DdgiVolume::InvalidateHistory はまさにこの用途だと書いてあるのに、
    //   呼んでいたのは MCP の set_dxr だけだった。
    // ★DDGI はワールド空間（画面解像度に依らない）。リサイズでは捨てない。以前はここで捨てていたため、
    //   オフスクリーン撮影（解像度の切替）のたびに DDGI が 1 フレーム目から埋め直され、多重バウンスが効かない絵になっていた
    //   （screenshot_final の非決定論撮影で実測。GI S2/S3 仕上げで原因確定）。
    if (m_ddgi && includeDdgi) m_ddgi->InvalidateHistory();
    m_prevViewProjNJValid = false;
    m_prevFrameIndexValid = false;
    m_prevViewProjValid   = false;   // モーションブラーの速度スパイクも同時に防ぐ
}

// ============================================================================
//  レンダー解像度と表示解像度の分離（#16）
// ============================================================================
// 表示側 = バックバッファ上の矩形。エディタは ImGui のシーンビュー矩形、
// 単体ゲーム / ゲームモードはウィンドウ全面。**ここだけが「画面上の位置」を知っている。**
void Application::GetDisplayViewport(u32& x, u32& y, u32& w, u32& h) const
{
    // 全画面は「単体ゲーム（エディタ UI なし）」のみ。エディタは編集中も Play 中も
    // 中央の 16:9 ビューポート矩形に描く（パネル下に潜り込ませない）。
    if (m_isGameMode || !m_editorLayer)
    {
        // v3.8.2: 窓・モニターが 16:9 でなくても、ゲーム画面は目標比（16:9）を保つ。余りは上下か左右の黒い帯。
        //   エディタの Game ビューと同じ計算（vp::FitTarget）なので、見え方・UI のレイアウト・マウスの当たり判定が一致する。
        const float ww = m_window ? static_cast<float>(m_window->GetWidth())  : 1.0f;
        const float wh = m_window ? static_cast<float>(m_window->GetHeight()) : 1.0f;
        const vp::Rect fit = vp::FitTarget(0.0f, 0.0f, ww, wh);
        x = static_cast<u32>(std::floor(fit.x + 0.5f));
        y = static_cast<u32>(std::floor(fit.y + 0.5f));
        w = static_cast<u32>(std::floor(fit.w + 0.5f));
        h = static_cast<u32>(std::floor(fit.h + 0.5f));
    }
    else
    {
        const auto vp = m_editorLayer->GetViewportPos();
        const auto vs = m_editorLayer->GetViewportSize();
        // 負座標(パネルのドラッグ中/画面外)を u32 へキャストすると巨大値にラップし、
        // ビューポートが RT 外へ飛んで描画が全滅する(クリアだけ残り真っ青)ため 0 で下限。
        x = static_cast<u32>((std::max)(0.0f, vp.x));
        y = static_cast<u32>((std::max)(0.0f, vp.y));
        w = static_cast<u32>((std::max)(0.0f, vs.x));
        h = static_cast<u32>((std::max)(0.0f, vs.y));
    }
    if (w < 1) w = 1;
    if (h < 1) h = 1;
}

// ============================================================================
//  画面分割（Lua: scene:setSplitScreen / setSplitView）。描画側は ApplicationRender.cpp の RenderSplitViews。
// ============================================================================
u32 Application::SplitScreenCount() const
{
    if (!m_split || m_split->req.n < 2) return 0;
    if (!(m_isGameMode || m_engineMode == EngineMode::Playing)) return 0;   // ゲームの絵だけ（エディタのシーンビューは分けない）
    if (OffscreenCaptureFrame()) return 0;                                  // screenshot_final の任意解像度撮影は分割しない
    return (std::min)(m_split->req.n, kSplitMaxAreas);
}

bool Application::SplitScreenActive() const { return SplitScreenCount() >= 2; }

// メインカメラの出力矩形。分割中は区画 1（下のレイアウト関数）、それ以外は表示矩形そのまま。
// ★ゲーム内 UI / オーバーレイは GetDisplayViewport（全体）を使い続ける。
void Application::GetMainViewRect(u32& x, u32& y, u32& w, u32& h) const
{
    GetDisplayViewport(x, y, w, h);
    const u32 n = SplitScreenCount();
    if (n >= 2)
    {
        const SplitRect r = ComputeSplitRect(SplitRect{x, y, w, h}, n, 0, m_split->req.layout);
        x = r.x; y = r.y; w = r.w; h = r.h;
    }
}

// 区画 2..N の RT / 深度を、その区画の矩形 × renderScale に合わせる。
// ★Run ループのフレーム外で呼ぶ（作り直しは WaitIdle 込み）。DSV / RTV / SRV のスロットは初回だけ確保し、以後は張り直す。
void Application::EnsureSplitResources()
{
    const u32 n = SplitScreenCount();
    if (n < 2 || !m_graphicsDevice || !m_commandQueue || !m_dsvHeap || !m_srvHeap || !m_offscreenRtvHeap) return;

    u32 fx = 0, fy = 0, fw = 0, fh = 0;
    GetDisplayViewport(fx, fy, fw, fh);
    const f32 sc = std::clamp(m_renderScale, 0.25f, 1.0f);
    auto* dev = m_graphicsDevice->GetDevice();

    auto makeDepth = [&](SplitAreaGpu& a, u32 w, u32 h)
    {
        a.depth.Reset();
        D3D12_RESOURCE_DESC d{};
        d.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        d.Width            = w;
        d.Height           = h;
        d.DepthOrArraySize = 1;
        d.MipLevels        = 1;
        d.Format           = DXGI_FORMAT_D32_FLOAT;
        d.SampleDesc       = {1, 0};
        d.Flags            = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
        D3D12_CLEAR_VALUE cv{};
        cv.Format       = DXGI_FORMAT_D32_FLOAT;
        cv.DepthStencil = {1.0f, 0};
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        ThrowIfFailed(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d,
            D3D12_RESOURCE_STATE_DEPTH_WRITE, &cv, IID_PPV_ARGS(&a.depth)));
        if (a.dsv.ptr == 0) a.dsv = m_dsvHeap->Allocate();
        D3D12_DEPTH_STENCIL_VIEW_DESC dv{};
        dv.Format        = DXGI_FORMAT_D32_FLOAT;
        dv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
        dev->CreateDepthStencilView(a.depth.Get(), &dv, a.dsv);
    };

    for (u32 i = 1; i < n; ++i)
    {
        SplitAreaGpu& a = m_split->areas[i - 1];
        const SplitRect r = ComputeSplitRect(SplitRect{fx, fy, fw, fh}, n, i, m_split->req.layout);
        const u32 wantW = (std::max)(16u, static_cast<u32>(std::lround(static_cast<double>(r.w) * sc)));
        const u32 wantH = (std::max)(16u, static_cast<u32>(std::lround(static_cast<double>(r.h) * sc)));

        if (!a.rt)
        {
            const float clear[4] = {0.0f, 0.0f, 0.0f, 1.0f};
            a.rt = std::make_unique<RenderTarget>();
            a.rt->Initialize(*m_graphicsDevice, m_offscreenRtvHeap.get(), m_srvHeap.get(),
                             wantW, wantH, kSceneColorFormat, clear);
            makeDepth(a, wantW, wantH);
            a.frameCB = std::make_unique<ConstantBuffer>();
            a.frameCB->Initialize(*m_graphicsDevice, 1600u /*sizeof(FrameConstants)。Application.cpp の static_assert と同値*/, FrameResources::kFrameCount);
            a.w = a.pendW = wantW;  a.h = a.pendH = wantH;  a.settle = 0;
            Logger::Info("画面分割: 区画{} のRTを作成 {}x{}", i + 1, wantW, wantH);
            continue;
        }
        if (wantW == a.w && wantH == a.h) { a.pendW = wantW; a.pendH = wantH; a.settle = 0; continue; }
        if (wantW == a.pendW && wantH == a.pendH)
        {
            if (++a.settle < kRenderResizeSettleFrames) continue;
            m_commandQueue->WaitIdle();
            a.rt->Resize(*m_graphicsDevice, wantW, wantH);
            makeDepth(a, wantW, wantH);
            a.w = wantW;  a.h = wantH;  a.settle = 0;
            Logger::Info("画面分割: 区画{} のRTを {}x{} へ", i + 1, wantW, wantH);
        }
        else { a.pendW = wantW; a.pendH = wantH; a.settle = 0; }
    }
}

// シーン系 RT を丸ごと (w,h) へ作り直す。**呼び出し側はフレーム外（Run ループ）であること。**
// スワップチェイン（表示解像度）はここでは触らない。
void Application::ApplyRenderResolution(u32 w, u32 h, u32 pw, u32 ph)
{
    if (w == 0 || h == 0) return;
    if (pw == 0 || ph == 0) { pw = w; ph = h; }
    if (w == m_renderW && h == m_renderH && pw == m_postW && ph == m_postH) return;
    if (!m_graphicsDevice || !m_commandQueue) return;

    m_commandQueue->WaitIdle();

    // 深度バッファ（DSV + SRV は既存ハンドルへ張り直す＝ヒープは消費しない）
    if (m_dsvHandle.ptr != 0)
    {
        m_depthBuffer.Reset();
        D3D12_RESOURCE_DESC depthDesc{};
        depthDesc.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        depthDesc.Width            = w;
        depthDesc.Height           = h;
        depthDesc.DepthOrArraySize = 1;
        depthDesc.MipLevels        = 1;
        depthDesc.Format           = DXGI_FORMAT_R32_TYPELESS;
        depthDesc.SampleDesc       = {1, 0};
        depthDesc.Flags            = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;

        D3D12_CLEAR_VALUE clearValue{};
        clearValue.Format       = DXGI_FORMAT_D32_FLOAT;
        clearValue.DepthStencil = {1.0f, 0};

        D3D12_HEAP_PROPERTIES heapProps{};
        heapProps.Type = D3D12_HEAP_TYPE_DEFAULT;

        ThrowIfFailed(m_graphicsDevice->GetDevice()->CreateCommittedResource(
            &heapProps, D3D12_HEAP_FLAG_NONE,
            &depthDesc, D3D12_RESOURCE_STATE_DEPTH_WRITE,
            &clearValue, IID_PPV_ARGS(&m_depthBuffer)));
        AppAccess::SetResidencyHigh(*this, m_depthBuffer.Get());   // W2-RQ-C15（CF3）: 画面サイズの深度を VRAM 常駐の優先度 HIGH へ

        D3D12_DEPTH_STENCIL_VIEW_DESC dsvDesc{};
        dsvDesc.Format        = DXGI_FORMAT_D32_FLOAT;
        dsvDesc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
        m_graphicsDevice->GetDevice()->CreateDepthStencilView(
            m_depthBuffer.Get(), &dsvDesc, m_dsvHandle);

        if (m_depthSrvIndex != 0xFFFFFFFFu)
        {
            D3D12_SHADER_RESOURCE_VIEW_DESC depthSrvDesc{};
            depthSrvDesc.Format                  = DXGI_FORMAT_R32_FLOAT;
            depthSrvDesc.ViewDimension           = D3D12_SRV_DIMENSION_TEXTURE2D;
            depthSrvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            depthSrvDesc.Texture2D.MipLevels     = 1;
            m_graphicsDevice->GetDevice()->CreateShaderResourceView(
                m_depthBuffer.Get(), &depthSrvDesc, m_srvHeap->GetCpuHandle(m_depthSrvIndex));
        }
    }

    // シーン系 RT（★ここに載っていないものは表示解像度のまま = スワップチェインだけ）
    if (m_sceneRT)        { m_sceneRT->Resize(*m_graphicsDevice, w, h); AppAccess::SetResidencyHigh(*this, m_sceneRT->GetResource()); }   // W2-RQ-C15（CF3）
    if (m_ssaoPass)         m_ssaoPass->Resize(*m_graphicsDevice, w, h);
    // ★Hi-Z を作り直し忘れると、古い寸法のピラミッドを引いて画面全体が壊れる。
    if (m_hiZPass)          m_hiZPass->Resize(*m_graphicsDevice, w, h);
    m_foliageHzbValid = false;   // 植生: 作り直した Hi-Z はまだ一度も構築されていない（UAV 状態の空のテクスチャ）＝読まない
    // 仮想ジオメトリ P2 の二相 HZB（履歴も捨てる）。ここは WaitIdle 済みなので古いピラミッドを解放してよい。
    if (Sub<VgState>().hiZ)            { Sub<VgState>().hiZ->Resize(*m_graphicsDevice, w, h); Sub<VgState>().hiZHistory = false; }
    if (m_contactShadowPass)m_contactShadowPass->Resize(*m_graphicsDevice, w, h);
    // ★ポスト後段（アップスケーラの出力より後ろ）は (pw,ph)。DLSS を使わなければ (w,h) と同じ。
    //   どれも深度 / 速度を UV でサンプルするので、内部解像度の深度とは寸法が違ってよい。
    if (m_bloomPass)        m_bloomPass->Resize(*m_graphicsDevice, pw, ph);
    if (m_godRaysPass)      m_godRaysPass->Resize(*m_graphicsDevice, pw, ph);
    if (m_lensFlarePass)    m_lensFlarePass->Resize(*m_graphicsDevice, pw, ph);
    if (m_dofPass)          m_dofPass->Resize(*m_graphicsDevice, pw, ph);
    if (m_motionBlurPass)   m_motionBlurPass->Resize(*m_graphicsDevice, pw, ph);
    if (m_localExposurePass) m_localExposurePass->Resize(*m_graphicsDevice, pw, ph);
    if (m_upscaler)         m_upscaler->Resize(w, h, pw, ph);
    if (m_distortRT)        m_distortRT->Resize(*m_graphicsDevice, w, h);   // 歪みはパーティクル（内部解像度）が書き、uber が UV で読む
    if (m_taaPass)          m_taaPass->Resize(*m_graphicsDevice, w, h);
    if (m_gbufferRT)        m_gbufferRT->Resize(*m_graphicsDevice, w, h);
    if (m_screenSpaceGi)    m_screenSpaceGi->Resize(*m_graphicsDevice, w, h);
    if (m_rtScreenPass)     m_rtScreenPass->Resize(*m_graphicsDevice, w, h);
    if (m_rtReflection)     m_rtReflection->Resize(*m_graphicsDevice, w, h);

    // ★時間履歴は必ず捨てる。座標系が変わった履歴を持ち越すと TAA / SSR / SSGI /
    //   ボリュメトリックフォグが揃ってゴーストする（引き伸ばされた前フレームが尾を引く）。
    InvalidateTemporalHistory(/*includeDdgi*/ false);   // 画面解像度の変更。DDGI はワールド空間なので残す

    m_renderW = w;
    m_renderH = h;
    m_postW   = pw;
    m_postH   = ph;
    m_pendingRenderW = w;
    m_pendingRenderH = h;
    m_renderResizeSettle = 0;
    if (pw != w || ph != h)
        Logger::Info("レンダー解像度: {}x{} → アップスケール出力 {}x{}", w, h, pw, ph);
    else
        Logger::Info("レンダー解像度: {}x{}（scale {:.2f}）", w, h, m_renderScale);
}

// 時間方向アップスケーラ: 今フレーム DLSS を使うべきか。使いたいのに使えないときは reason に理由を入れて false。
bool Application::DlssWanted(std::string* reason) const
{
    if (!m_scene) return false;
    const TaaSettings& t = m_scene->GetTaaSettings();
    if (!t.enabled || t.upscaler != static_cast<int>(upscale::Kind::Dlss)) return false;   // 頼まれていない（理由は空）
    auto no = [&](const std::string& r) { if (reason) *reason = r; return false; };
    // FU-L-2: 決定論キャプチャ（ゴールデン・freeze_time の描画固定）では DLSS を使わず TAA で描く。
    //   DLSS の絵はドライバ/モデル次第でビットが揺れ、ゲートの照合は DLSS OFF が前提のため。DLSS SDK 有無のビルド差も消える。
    if (Sub<PlayState>().deterministicCapture)                        return no("決定論キャプチャ中は DLSS を使わない（照合は DLSS OFF が前提）");
    if (!m_upscaler)                                   return no("アップスケーラが初期化されていない");
    if (!m_upscaler->DlssAvailable())                  return no(m_upscaler->DlssReason());
    if (!m_taaPass || !m_taaPass->IsReady() || !m_velocityPSO || !m_velocityPSOSkinned)
                                                       return no("速度バッファ / 速度プリパスの PSO が無い");
    if ((m_editorCtx && m_editorCtx->view2D) || !m_camera || m_camera->IsOrthographic())
                                                       return no("正射 / 2D ビュー（DLSS は透視カメラだけ）");
    return true;
}

// 表示側 (dw,dh) → 内部解像度 (rw,rh) とポスト解像度 (pw,ph)。本体は upscale::PlanRenderSizes（renderer/TaauMath.h。tests/upscaler_math_test.cpp で固定）。
//   DLSS: 出力 = 表示側、内部 = 品質モード（NGX の推奨値）。空間レンダースケールは使わない。
//   TAAU（W2-RQ-C8）: ポスト = 表示、内部 = 表示 × taauScale。TAAU を選んでいなければ使われない。
//   それ以外: 従来どおり 内部 = 表示 × render_scale、ポスト = 内部（uber パスが表示矩形へ拡大する）。
void Application::ComputeRenderSizes(u32 dw, u32 dh, u32& rw, u32& rh, u32& pw, u32& ph)
{
    upscale::RenderPlanIn in;
    in.dispW = dw;
    in.dispH = dh;
    in.renderScale = m_renderScale;
    if (DlssWanted())
    {
        in.kind = upscale::Kind::Dlss;
        m_upscaler->DlssRenderSize((std::max)(16u, (std::max)(dw, 1u)), (std::max)(16u, (std::max)(dh, 1u)),
                                   upscale::ClampQuality(qualitytuning::DlssQuality(m_scene->GetTaaSettings().dlssQuality, dw, dh)), in.dlssRenderW, in.dlssRenderH);
    }
    else if (AppAccess::TaauWanted(*this))
    {
        in.kind = upscale::Kind::Taau;
        in.taauScale = m_scene->GetTaaSettings().v2.taauScale;
    }
    const upscale::RenderPlanOut o = upscale::PlanRenderSizes(in);
    rw = o.renderW; rh = o.renderH; pw = o.postW; ph = o.postH;
}

// 毎フレーム Run ループの先頭で呼ぶ。表示矩形 × renderScale（DLSS なら品質モード）へ追従する。
void Application::UpdateRenderResolution()
{
    u32 dx = 0, dy = 0, dw = 0, dh = 0;
    GetMainViewRect(dx, dy, dw, dh);   // 画面分割中はメインカメラの区画（それ以外は表示矩形そのまま）
    if (AppAccess::DrsUpdateResolution(*this, dw, dh)) return;   // 動的解像度（既定 OFF = false）
    // ★アスペクトは表示側の値を使い続ける（Render() の renderAspect）。ここは丸めるだけ。
    u32 want = 0, wantH = 0, postW = 0, postH = 0;
    ComputeRenderSizes(dw, dh, want, wantH, postW, postH);
    // --view-size / set_view_size: パネルの大きさにも render_scale にも依らず固定する（表示は uber パスが矩形へ縮小/拡大）。
    // DLSS のときは「アップスケールの出力」をこの値に固定する（内部解像度は品質モードで決まる）。
    if (m_viewSizeW > 0 && m_viewSizeH > 0)
    {
        if (DlssWanted() || AppAccess::TaauWanted(*this)) ComputeRenderSizes(m_viewSizeW, m_viewSizeH, want, wantH, postW, postH);
        else
        {
            // 固定の描画解像度にも render_scale を掛ける（既定 1.0 では従来どおり）。表示は uber パスが矩形へ拡大する。
            const f32 s = std::clamp(m_renderScale, 0.25f, 1.0f);
            want  = (std::max)(16u, static_cast<u32>(std::lround(static_cast<double>(m_viewSizeW) * s)));
            wantH = (std::max)(16u, static_cast<u32>(std::lround(static_cast<double>(m_viewSizeH) * s)));
            if (s >= 1.0f) { want = m_viewSizeW; wantH = m_viewSizeH; }
            postW = want; postH = wantH;
        }
    }

    // ★Q2: screenshot_final {width,height} / --size のオフスクリーン撮影中は、表示矩形と無関係にその解像度へ即時に切り替える。
    //   終わったら（Sub<McpIoState>().finalShot.reply の消去で OffscreenActive() が false）次のフレームで表示矩形 × renderScale へ即時に戻す。
    //   DLSS のときは撮影解像度 = アップスケールの出力（内部解像度は品質モード）。
    if (Sub<McpIoState>().finalShot.OffscreenActive())
    {
        m_offscreenWasActive = true;
        u32 ow = Sub<McpIoState>().finalShot.offW, oh = Sub<McpIoState>().finalShot.offH, opw = ow, oph = oh;
        if (DlssWanted() || AppAccess::TaauWanted(*this)) ComputeRenderSizes(Sub<McpIoState>().finalShot.offW, Sub<McpIoState>().finalShot.offH, ow, oh, opw, oph);
        else if (m_renderScale < 1.0f && Sub<McpIoState>().finalShot.AccumWanted() == false)
        {
            // 撮影も実プレイと同じ内部解像度（撮影解像度 × render_scale）で描く。uber パスが撮影解像度の出力へ拡大する。
            ComputeRenderSizes(Sub<McpIoState>().finalShot.offW, Sub<McpIoState>().finalShot.offH, ow, oh, opw, oph);
        }
        if (m_renderW != ow || m_renderH != oh || m_postW != opw || m_postH != oph)
        {
            try { ApplyRenderResolution(ow, oh, opw, oph); }
            catch (const std::exception& e)
            {
                AbortOffscreenShot(std::string("render target allocation failed at ")
                                   + std::to_string(Sub<McpIoState>().finalShot.offW) + "x" + std::to_string(Sub<McpIoState>().finalShot.offH)
                                   + ": " + e.what());
            }
        }
        return;
    }
    if (m_offscreenWasActive) { m_offscreenWasActive = false; m_renderResFlush = true; }

    if (want == m_renderW && wantH == m_renderH && postW == m_postW && postH == m_postH)
    {
        m_pendingRenderW = want; m_pendingRenderH = wantH;
        m_renderResizeSettle = 0;
        m_renderResFlush = false;
        return;
    }

    if (m_renderResFlush || m_renderW == 0)
    {
        m_renderResFlush = false;
        ApplyRenderResolution(want, wantH, postW, postH);
        return;
    }

    // ドッキング分割のドラッグ中は毎フレーム矩形が変わる。そのたびに RT を作り直すと
    // WaitIdle でカクつくので、同じサイズが数フレーム続いてから確定させる。
    // 待っている間は「1 つ前のレンダー解像度の絵を表示矩形へ拡大」して出るだけ＝破綻しない。
    if (want == m_pendingRenderW && wantH == m_pendingRenderH)
    {
        if (++m_renderResizeSettle >= kRenderResizeSettleFrames)
            ApplyRenderResolution(want, wantH, postW, postH);
    }
    else
    {
        m_pendingRenderW = want;
        m_pendingRenderH = wantH;
        m_renderResizeSettle = 0;
    }
}

void Application::SetRenderScale(f32 s)
{
    const f32 v = std::clamp(s, 0.25f, 1.0f);
    if (v == m_renderScale) return;
    m_renderScale    = v;
    m_renderResFlush = true;          // 次の Run ループ先頭で即反映（デバウンスしない）
    PersistSet("render_scale", static_cast<double>(v));
}

void Application::SetViewSize(u32 w, u32 h)
{
    if (w == 0 || h == 0) { w = 0; h = 0; }
    if (w == m_viewSizeW && h == m_viewSizeH) return;
    m_viewSizeW = w;
    m_viewSizeH = h;
    m_renderResFlush = true;          // 次の Run ループ先頭で即反映（デバウンスしない）
}

void Application::RecreateVelocityPsos()
{
    // MRT=2: RTV0=速度(RG16F) / RTV1=G-Buffer(RGBA16F: xy=oct(worldN) z=rough w=metal)。
    // ★ 本数を条件で変えないこと。G-Buffer が要らないフレームでも同じ PSO で走らせて
    //   RTV を張らない、をやると PSO 不一致になる（00-COORDINATION §5.5）。
    const DXGI_FORMAT rtFormats[] = { TaaPass::kVelocityFormat, kGBufferFormat };

    auto build = [&](const wchar_t* vsName, const D3D12_INPUT_ELEMENT_DESC* layout, u32 layoutCount,
                     std::unique_ptr<PipelineState>& out, const wchar_t* psName = L"VelocityPrepass_PS.cso")
    {
        auto vs = ShaderCompiler::LoadFromFile(PathResolver::ShaderDirW() + vsName);
        auto ps = ShaderCompiler::LoadFromFile(PathResolver::ShaderDirW() + psName);
        if (vs.GetSize() == 0 || ps.GetSize() == 0) return;
        PipelineStateBuilder builder;
        builder.SetRootSignature(m_rootSignature->Get())
               .SetVertexShader(vs.GetData(), vs.GetSize())
               .SetPixelShader(ps.GetData(), ps.GetSize())
               .SetInputLayout(layout, layoutCount)
               .SetRenderTargetFormats(static_cast<u32>(std::size(rtFormats)), rtFormats)
               .SetDepthStencilFormat(DXGI_FORMAT_D32_FLOAT)
               .SetDepthEnabled(true)
               .SetCullMode(D3D12_CULL_MODE_NONE);  // 深度バイアスなし（深度プリパスと同条件）
        if (!out) out = std::make_unique<PipelineState>();
        out->Initialize(*m_graphicsDevice, builder);
    };

    build(L"VelocityPrepass_VS.cso", Mesh::GetInputLayout(), Mesh::GetInputLayoutCount(),
          m_velocityPSO);
    build(L"VelocityPrepassInstanced_VS.cso",
          Mesh::GetVelocityInstancedInputLayout(), Mesh::GetVelocityInstancedInputLayoutCount(),
          m_velocityPSOInst);
    build(L"VelocityPrepassSkinned_VS.cso", Mesh::GetInputLayout(), Mesh::GetInputLayoutCount(),
          m_velocityPSOSkinned);

    // ---- MASK（アルファクリップ）バリアント ----
    // ★これが無いと TAA を入れた瞬間に「葉の隙間に板の深度が書かれ、その裏が真っ黒」になる。
    //   PS が clip を持つので t0-t2 と b2 を貼る必要があるが、貼るのは MASK のドローだけ。
    build(L"VelocityPrepassMask_VS.cso", Mesh::GetInputLayout(), Mesh::GetInputLayoutCount(),
          m_velocityMaskPSO, L"VelocityPrepassMask_PS.cso");
    build(L"VelocityPrepassInstancedMask_VS.cso",
          Mesh::GetVelocityInstancedInputLayout(), Mesh::GetVelocityInstancedInputLayoutCount(),
          m_velocityMaskPSOInst, L"VelocityPrepassMask_PS.cso");
    build(L"VelocityPrepassSkinnedMask_VS.cso", Mesh::GetInputLayout(), Mesh::GetInputLayoutCount(),
          m_velocityMaskPSOSkinned, L"VelocityPrepassMask_PS.cso");
}

// 速度パス用の per-instance「前フレームのワールド行列」バッファ（slot2）を必要になった時だけ確保する。
// 既存の m_instanceBuffer と同じリング構成・同じ base/count で使う（stride だけ 48B）。
void Application::EnsureInstancePrevBuffer()
{
    if (m_instancePrevBuffer[0]) return;   // 確保済み

    for (u32 fi = 0; fi < FrameResources::kFrameCount; ++fi)
    {
        const UINT bytes = kMaxInstances * sizeof(MeshInstancePrevData);
        D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_UPLOAD;
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = bytes; rd.Height = 1; rd.DepthOrArraySize = 1; rd.MipLevels = 1;
        rd.SampleDesc = {1, 0}; rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ThrowIfFailed(m_graphicsDevice->GetDevice()->CreateCommittedResource(
            &hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_GENERIC_READ,
            nullptr, IID_PPV_ARGS(&m_instancePrevBuffer[fi])));
        void* mapped = nullptr; D3D12_RANGE rr{0, 0};
        ThrowIfFailed(m_instancePrevBuffer[fi]->Map(0, &rr, &mapped));
        m_instancePrevMapped[fi] = static_cast<uint8_t*>(mapped);
        m_instancePrevVbView[fi].BufferLocation = m_instancePrevBuffer[fi]->GetGPUVirtualAddress();
        m_instancePrevVbView[fi].StrideInBytes  = sizeof(MeshInstancePrevData);
        m_instancePrevVbView[fi].SizeInBytes    = bytes;
    }
    Logger::Info("速度パス用の per-instance 前ワールドバッファを確保しました ({} MB)",
                 kMaxInstances * sizeof(MeshInstancePrevData) * FrameResources::kFrameCount / (1024 * 1024));
}

// ---------------------------------------------------------------------------
// W1-C6 LS-02a: Epic の動的 CSM（2048 D16 × 3 カスケード、pancaking）の切り替え。Run ループの先頭（フレーム外）で呼ぶ。
//   ・ShadowPcssSettings::epicDynamicCsm が立つと、D16 / DepthClip=FALSE の影 PSO 束（静的 / インスタンシング / スキンド / MASK 3 種）を作り、
//     影マップを D16 × 3 へ作り直す（m_shadowMapDirty。実体の作り直しは Render の頭）。植生の影 PSO も同じ形へ追従させる。
//   ・影を描く側のバイアスは、Epic かつシーン全体が shadingRevision=2 のときだけ casterBiasScaleV2 倍にする（V1 の受光面にアクネを出さない）。
//   ・立っていない（既定）ときは何も作らず何も触らない＝旧経路（2048 D32 × 4 の PCF）は 1 ビットも変わらない。
//   PSO を 1 本でも作れなければ旧経路のまま（active にしない）。
// ---------------------------------------------------------------------------
static bool BuildEpicCsmPsos(ID3D12RootSignature* rootSig, GraphicsDevice& gdev, EpicCsmState& st, const epiccsm::CasterBias& cb, bool pancake)
{
    const std::wstring dir = PathResolver::ShaderDirW();
    auto build = [&](const wchar_t* vsName, bool instanced, bool mask, std::unique_ptr<PipelineState>& out) -> bool
    {
        auto vs = ShaderCompiler::LoadFromFile(dir + vsName);
        if (vs.GetSize() == 0) return false;
        PipelineStateBuilder b;
        b.SetRootSignature(rootSig)
         .SetVertexShader(vs.GetData(), vs.GetSize())
         .SetRenderTargetFormat(DXGI_FORMAT_UNKNOWN)
         .SetDepthStencilFormat(DXGI_FORMAT_D16_UNORM)
         .SetDepthEnabled(true)
         .SetDepthClip(!pancake)   // pancaking: near / far の外を捨てずに [0,1] へ押し付ける
         .SetDepthBias(cb.depthBias, cb.slopeBias);
        if (instanced) b.SetInputLayout(Mesh::GetInstancedInputLayout(), Mesh::GetInstancedInputLayoutCount());
        else           b.SetInputLayout(Mesh::GetInputLayout(), Mesh::GetInputLayoutCount());
        if (mask)
        {
            auto ps = ShaderCompiler::LoadFromFile(dir + L"ShadowMask_PS.cso");
            if (ps.GetSize() == 0) return false;
            b.SetPixelShader(ps.GetData(), ps.GetSize()).SetCullMode(D3D12_CULL_MODE_NONE);
            if (!out) out = std::make_unique<PipelineState>();
            out->Initialize(gdev, b);
            return true;
        }
        if (!out) out = std::make_unique<PipelineState>();
        out->Initialize(gdev, b);
        return true;
    };
    st.stat.reset(); st.inst.reset(); st.skin.reset(); st.maskStat.reset(); st.maskInst.reset(); st.maskSkin.reset();
    // 必須の 3 本（静的 / スキンド。インスタンシングは旧経路でも「無ければ null」）
    if (!build(L"ShadowPass_VS.cso", false, false, st.stat)) return false;
    if (!build(L"ShadowPassSkinned_VS.cso", false, false, st.skin)) return false;
    build(L"ShadowPassInstanced_VS.cso", true, false, st.inst);
    // MASK（葉の影を葉の形に抜く）。無ければ警告だけ（板の影になる。旧経路の ShadowMask_PS 不在と同じ扱い）。
    if (!build(L"ShadowMask_VS.cso", false, true, st.maskStat))
        Logger::Warn("Epic の動的 CSM: ShadowMask_PS.cso / ShadowMask_VS.cso が無い: アルファクリップの影が板のままになります");
    build(L"ShadowMaskInstanced_VS.cso", true, true, st.maskInst);
    build(L"ShadowMaskSkinned_VS.cso", false, true, st.maskSkin);
    st.depthBias = cb.depthBias;
    st.slopeBias = cb.slopeBias;
    st.pancake = pancake;
    st.psosValid = true;
    st.dirty = false;
    st.buildFailed = false;
    return true;
}

static bool s_epicCsmSceneV2 = false;   // W2-C6: UpdateEpicCsm が毎フレーム書く（RenderBackendExt.h の形は変えない）
bool AppAccess::EpicCsmSceneV2() { return s_epicCsmSceneV2; }

void AppAccess::UpdateEpicCsm(Application& app)
{
    s_epicCsmSceneV2 = false;
    if (!app.m_scene || !app.m_commandQueue || !app.m_graphicsDevice || !app.m_rootSignature) return;
    const ShadowPcssSettings& pc = app.m_scene->GetShadowPcssSettings();
    // W2-C6: High の構成（staticCacheMode=2）は shadingRevision=2 のシーンだけ。V1 のシーンは旧経路（D32 x4 の PCF）のまま。
    const bool want = epiccsm::DynamicCsmWanted(pc.epicDynamicCsm, pc.staticCacheMode, app.m_scene->GetShadingSettings().shadingRevision);
    if (!want && !(app.m_backendExt && app.m_backendExt->epicCsm.active)) return;   // 既定: 何もしない
    if (!app.m_backendExt) app.m_backendExt.reset(new RenderBackendExt());
    EpicCsmState& st = app.m_backendExt->epicCsm;
    // バイアスを下げてよいのは「実際に適用された状態が全面 V2」のときだけ。V2 の .cso が無くて V1 へ縮退した PSO
    // （フォワード / スキンド / 水 / 植生 / VG）が 1 つでも混ざるなら、受光側の法線オフセットが無いのでアクネが出る。
    const bool sceneV2 = (app.m_scene->GetShadingSettings().shadingRevision == 2) && (s_shadingRevApplied == 2)
        && s_v2PsoCount[0] > 0 && s_v2PsoCount[1] > 0 && !s_v2Degraded[0] && !s_v2Degraded[1] && !s_v2Degraded[2]
        && (!app.m_water || !app.m_water->IsReady() || app.m_water->V2PsoCount() > 0)
        && (!app.m_foliage || !app.m_foliage->ShadingV2Requested() || app.m_foliage->V2PsoCount() > 0 || app.m_foliage->LayerCount() == 0);
    s_epicCsmSceneV2 = sceneV2;   // W2-C6: 静的層を主の影として読んでよいか（V2 の PSO が 1 つでも V1 へ縮退していたら読めない）
    const int rev = sceneV2 ? 2 : 1;
    const f32 scale = epiccsm::CasterBiasScale(want, rev, pc.casterBiasScaleV2);
    const epiccsm::CasterBias cb = epiccsm::CasterBiasFor(DXGI_FORMAT_D16_UNORM, scale);
    const bool psoStale = want && (!st.psosValid || st.dirty || st.pancake != pc.pancaking || st.depthBias != cb.depthBias || st.slopeBias != cb.slopeBias);
    const bool foliageStale = app.m_foliage && !app.m_foliage->ShadowEpicMatches(want && st.active, cb.depthBias, cb.slopeBias, pc.pancaking);
    if (want && !st.active && st.buildFailed && !st.dirty) return;   // 作れなかった（シェーダ無し）: 再読込みまで再試行しない
    if (want == st.active && !psoStale && !foliageStale) return;

    app.m_commandQueue->WaitIdle();   // PSO と影マップを差し替える（前のフレームが読んでいない状態で）
    bool nowActive = false;
    if (want)
    {
        if (psoStale || !st.psosValid)
        {
            st.psosValid = false;
            if (!BuildEpicCsmPsos(app.m_rootSignature->Get(), *app.m_graphicsDevice, st, cb, pc.pancaking))
                {
                    Logger::Warn("Epic の動的 CSM: 影 PSO を作れない（ShadowPass_VS.cso 等が無い）。旧経路（2048 D32 × 4）のままにします");
                st.buildFailed = true; st.dirty = false;
            }
        }
        nowActive = st.psosValid;
    }
    else
    {
        st.stat.reset(); st.inst.reset(); st.skin.reset(); st.maskStat.reset(); st.maskInst.reset(); st.maskSkin.reset();
        st.psosValid = false;
    }
    if (nowActive != st.active)
    {
        st.active = nowActive;
        app.m_shadowMapDirty = true;           // D16 × 3 ⇄ D32 × 4 の作り直し（Render の頭）
        app.InvalidateTemporalHistory(false);  // 影の絵が変わる
        if (nowActive) Logger::Info("動的 CSM: Epic（D16 x3、pancaking。casterBias {} + {:.2f}）", cb.depthBias, cb.slopeBias);
        else Logger::Info("動的 CSM: 従来（D32 x4）");
    }
    if (app.m_foliage && !app.m_foliage->SetShadowEpic(st.active, cb.depthBias, cb.slopeBias, pc.pancaking))
        Logger::Warn("植生: Epic の動的 CSM の影 PSO を作れない");
}

// ---------------------------------------------------------------------------
// W1-C3: shadingRevision（1 / 2）の反映。Run ループの先頭（フレーム外）で呼ぶ。
//   ・シーンの ShadingSettings::shadingRevision が変わっていたら、GPU を待ってフォワード系 PSO を V2 / V1 の .cso で作り直す
//     （V2 のシーンを開くまで V2 の PSO は作らない＝起動時間を延ばさない。UpdateLightingUnits と同じ流儀）。
//   ・グラフ材質（ForwardGraph の実行時コンパイル）には毎回今の値を渡す（変化があれば GraphMaterialSystem 側で作り直す）。
//   ・水 / 植生 / 仮想ジオメトリ（FU-E-25）: 各システムが自分で *V2_PS.cso を選ぶ（shadingpick::PickPs。無ければ V1 へ縮退）。
//     要求がシーンの値とずれていたら、同じ WaitIdle の後に SetShadingV2 で追いつく（後から作られたものは次のフレームの先頭で追いつく）。
// 呼び出し元: Application::Run ループの UpdateLightingUnits の隣（フレーム外。FU-E-2 で EnsureSplitResources への相乗りを外した）。
// ---------------------------------------------------------------------------
void AppAccess::UpdateShadingRevision(Application& app)
{
    AppAccess::FreezeTick(app);   // FU-E-24: freeze_time の約束へ毎フレーム合わせる（相乗り。Application.cpp は A の所有）
    {
        loadprof::ScopedTrackedTimer t(loadprof::Slot::PsoPrewarm);
        AppAccess::PsoPrewarmTick(app);   // W2-CF1（CF の 1 行。本体は末尾の lane-C:cf）: シーンを開いたら、そのシーンの V2 / Epic CSM の PSO を並列に先に作る（以下の同期の生成より前）
    }
    {
        loadprof::ScopedTrackedTimer t(loadprof::Slot::EpicCsm);
        AppAccess::UpdateEpicCsm(app);   // W1-C6: Epic の動的 CSM（D16 x3）の切り替え（既定 OFF のときは何もしない）
    }
    AppAccess::CsmStaticCacheTick(app);   // W2-C5: CSM の静的層の作成 / 破棄（staticCacheMode 0 かつ未作成のときは何もしない）
    if (!app.m_scene || !app.m_commandQueue || !app.m_graphicsDevice || !app.m_rootSignature) return;
    const u8 want = (app.m_scene->GetShadingSettings().shadingRevision == 2) ? 2 : 1;
    if (app.m_graphMaterials) app.m_graphMaterials->SetShadingRevision(want);
    // FU-E-25: 水 / 植生 / 仮想ジオメトリは、自分の要求（V1 / V2）が今のシーンの値とずれていたら追いつく。
    //   後から作られたもの（シーンを開いた後に WaterBody / FoliageLayer が足された等）も、ここで次のフレームの先頭に追いつく。
    const bool v2 = (want == 2);
    const bool waterOff = app.m_water && app.m_water->IsReady() && app.m_water->ShadingV2Requested() != v2;
    const bool foliageOff = app.m_foliage && app.m_foliage->ShadingV2Requested() != v2;
    const bool vgOff = app.Sub<VgState>().vg && app.Sub<VgState>().vg->ShadingV2Requested() != v2;
    const bool fwdOff = (want != s_shadingRevApplied);
    if (!fwdOff && !waterOff && !foliageOff && !vgOff) return;
    loadprof::ScopedTrackedTimer psoRebuildTimer(loadprof::Slot::PsoRebuild);   // 段 0 の計測: shadingRevision の追従（WaitIdle + PSO 作り直し）
    app.m_commandQueue->WaitIdle();
    // 戻り値が偽 = シェーダを読めず前の PSO / PS のまま（要求は更新済みなので毎フレームは再試行しない。警告は各システムが出す）
    if (waterOff && !app.m_water->SetShadingV2(v2)) Logger::Warn("水: shadingRevision={} への切替に失敗（前の PSO のまま）", v2 ? 2 : 1);
    if (foliageOff && !app.m_foliage->SetShadingV2(v2)) Logger::Warn("植生: shadingRevision={} への切替に失敗（前の PSO のまま）", v2 ? 2 : 1);
    if (vgOff && !app.Sub<VgState>().vg->SetShadingV2(v2)) Logger::Warn("VG: shadingRevision={} への切替に失敗（前の PS のまま）", v2 ? 2 : 1);
    if (!fwdOff)
    {
        Logger::Info("shadingRevision={}: 水 {} / 植生 {} / VG {} の V2 PSO を追従させました", static_cast<int>(want),
                     app.m_water ? app.m_water->V2PsoCount() : 0, app.m_foliage ? app.m_foliage->V2PsoCount() : 0,
                     app.Sub<VgState>().vg ? app.Sub<VgState>().vg->V2PsoCount() : 0);
        return;
    }
    s_shadingRevApplied = want;
    app.RecreateForwardPsos();
    app.RecreateSkinnedPsos();
    app.RecreateTerrainPsos();
    app.InvalidateTemporalHistory(true);   // V1<->V2 で絵が変わる（C5 以降）ので TAA / DDGI / フォグの履歴を捨てる
    Logger::Info("shadingRevision: {}（フォワード系 PSO を差し替えました。V2 PSO {} 本。水 {} / 植生 {} / VG {}）", static_cast<int>(want),
                 s_v2PsoCount[0] + s_v2PsoCount[1] + s_v2PsoCount[2], app.m_water ? app.m_water->V2PsoCount() : 0,
                 app.m_foliage ? app.m_foliage->V2PsoCount() : 0, app.Sub<VgState>().vg ? app.Sub<VgState>().vg->V2PsoCount() : 0);
}

int AppAccess::AppliedShadingRevision() { return s_shadingRevApplied; }

bool AppAccess::AreaLightsV2Ready(const Application& app)
{
    if (!app.m_scene || app.m_scene->GetShadingSettings().shadingRevision != 2) return false;
    if (s_shadingRevApplied != 2) return false;
    return !(s_v2Degraded[0] || s_v2Degraded[1] || s_v2Degraded[2]);
}

bool AppAccess::LutV2Usable(const Application& app)
{
    if (!app.m_scene || !app.m_iblReady || !app.m_iblBaker) return false;
    if (!shadingv2::UsesLutV2(app.m_scene->GetShadingSettings(), app.m_iblBaker->IsBrdfLutV2Ready())) return false;
    return AllScenePsosV2(app);
}

bool AppAccess::SsilvbWanted(const Application& app)
{
    if (!app.m_scene || app.m_scene->GetSsgiSettings().algorithm != 1) return false;
    if (app.m_scene->GetShadingSettings().shadingRevision != 2) return false;
    if (!app.m_scene->GetSSAOSettings().enabled && !app.m_scene->GetSsgiSettings().enabled) return false;
    return AllScenePsosV2(app);
}

bool AppAccess::AllScenePsosV2(const Application& app)
{
    if (s_shadingRevApplied != 2) return false;
    // V2 を要求したのに V1 の PS へ縮退した PSO が 1 本でもあれば、全体を V1 の LUT に戻す（V2 の PS もフラグが落ちて V1 の読み方をする）
    if (s_v2Degraded[0] || s_v2Degraded[1] || s_v2Degraded[2]) return false;
    if (app.m_water && app.m_water->IsReady() && app.m_water->V2PsoCount() <= 0) return false;
    if (app.m_foliage && app.m_foliage->ShadingV2Requested() && app.m_foliage->LayerCount() > 0 && app.m_foliage->V2PsoCount() <= 0) return false;
    // グラフ材質: V2 の変種がコンパイル中 / 失敗のあいだは V1 の PSO が描き続ける
    if (app.m_graphMaterials && !app.m_graphMaterials->ForwardActiveMatchesRevision()) return false;
    return true;
}

void AppAccess::QueryShadingPsos(const Application& app, int& appliedRevision, int& v2Forward, int& v2Skinned, int& v2Terrain,
                                 int& v2Water, int& v2Foliage, int& v2Vg)
{
    appliedRevision = s_shadingRevApplied;
    v2Forward = s_v2PsoCount[0];
    v2Skinned = s_v2PsoCount[1];
    v2Terrain = s_v2PsoCount[2];
    v2Water = app.m_water ? app.m_water->V2PsoCount() : 0;       // FU-E-25: 実体が無ければ 0（V1 のシーンも 0）
    v2Foliage = app.m_foliage ? app.m_foliage->V2PsoCount() : 0;
    v2Vg = app.Sub<VgState>().vg ? app.Sub<VgState>().vg->V2PsoCount() : 0;
}

// W2-C3: ForwardV2 / ForwardPhysV2 / ForwardMaskV2 / ForwardMaskPhysV2 / TerrainV2 / TerrainPhysV2 は ShaderRegistry に載った
//   （Lighting.hlsli が include する BrdfV2.hlsli も staticDeps に入った）。
//   水・植生・VG の V2 の .cso（Water*V2 / ForwardFoliage*V2 / VgResolveV2）は V1 もホットリロードの表に無い。
//   登録するには各システムのリロード口（ApplicationFoliage.cpp は K20 で凍結、VirtualGeometrySystem.cpp は CF 所有）が要るので、
//   主の裁定か RQ が出るまで、それらが V2 の PSO を持つときだけ狭めた警告を出す。
static void WarnReloadAtV2(int w, int f, int v)
{
    if (s_shadingRevApplied != 2) return;
    if (w + f + v > 0)
        Logger::Warn("shadingRevision=2: 水 {} / 植生 {} / VG {} の V2 の .cso（Water*V2 / ForwardFoliage*V2 / VgResolveV2）は再コンパイルしません（ShaderRegistry に未登録）。BrdfV2.hlsli を編集したら tools/build.ps1 で再ビルドしてください", w, f, v);
}

void Application::RegisterShaderReloadHandlers()
{
    if (!m_shaderManager)
        return;

    m_shaderManager->RegisterReloadHandler(
        { L"Forward_VS.cso", L"Forward_PS.cso", L"ForwardLdr_PS.cso", L"ForwardInstanced_VS.cso",
          L"ForwardMask_PS.cso", L"ForwardPhys_PS.cso", L"ForwardMaskPhys_PS.cso",
          L"ForwardV2_PS.cso", L"ForwardMaskV2_PS.cso", L"ForwardPhysV2_PS.cso", L"ForwardMaskPhysV2_PS.cso" },
        [this]() { WarnReloadAtV2(m_water ? m_water->V2PsoCount() : 0, m_foliage ? m_foliage->V2PsoCount() : 0, Sub<VgState>().vg ? Sub<VgState>().vg->V2PsoCount() : 0); RecreateForwardPsos(); });
    m_shaderManager->RegisterReloadHandler(
        { L"ForwardSkinned_VS.cso", L"Forward_PS.cso", L"ForwardMask_PS.cso", L"ForwardPhys_PS.cso", L"ForwardMaskPhys_PS.cso",
          L"ForwardV2_PS.cso", L"ForwardMaskV2_PS.cso", L"ForwardPhysV2_PS.cso", L"ForwardMaskPhysV2_PS.cso" },
        [this]() { WarnReloadAtV2(m_water ? m_water->V2PsoCount() : 0, m_foliage ? m_foliage->V2PsoCount() : 0, Sub<VgState>().vg ? Sub<VgState>().vg->V2PsoCount() : 0); RecreateSkinnedPsos(); });
    m_shaderManager->RegisterReloadHandler(
        { L"ForwardGrid_VS.cso", L"ForwardGrid_PS.cso" },
        [this]() { RecreateGridPso(); });
    m_shaderManager->RegisterReloadHandler(
        { L"Terrain_VS.cso", L"Terrain_PS.cso", L"TerrainPhys_PS.cso", L"TerrainV2_PS.cso", L"TerrainPhysV2_PS.cso" },
        [this]() { WarnReloadAtV2(m_water ? m_water->V2PsoCount() : 0, m_foliage ? m_foliage->V2PsoCount() : 0, Sub<VgState>().vg ? Sub<VgState>().vg->V2PsoCount() : 0); RecreateTerrainPsos(); });
    m_shaderManager->RegisterReloadHandler(
        { L"Emissive_VS.cso", L"Emissive_PS.cso" },
        [this]() { RecreateEmissivePso(); });
    m_shaderManager->RegisterReloadHandler(
        { L"ShadowPass_VS.cso", L"ShadowPassSkinned_VS.cso", L"ShadowPassInstanced_VS.cso",
          L"ShadowMask_VS.cso", L"ShadowMaskInstanced_VS.cso", L"ShadowMaskSkinned_VS.cso",
          L"ShadowMask_PS.cso" },
        [this]() { RecreateShadowPsos(); RecreateDepthPrepassPsos(); });  // ShadowPass_VS は深度プリパスにも流用
    m_shaderManager->RegisterReloadHandler(
        { L"DepthPrepassSkinned_VS.cso" },
        [this]() { RecreateDepthPrepassPsos(); });
    m_shaderManager->RegisterReloadHandler(
        { L"VelocityPrepass_VS.cso", L"VelocityPrepass_PS.cso",
          L"VelocityPrepassInstanced_VS.cso", L"VelocityPrepassSkinned_VS.cso",
          L"VelocityPrepassMask_VS.cso", L"VelocityPrepassMask_PS.cso",
          L"VelocityPrepassInstancedMask_VS.cso", L"VelocityPrepassSkinnedMask_VS.cso" },
        [this]() { RecreateVelocityPsos(); });
    if (m_taaPass)
    {
        m_shaderManager->RegisterReloadHandler(
            { L"TaaResolve_PS.cso", L"VelocityDebug_PS.cso" },
            [this]() { m_taaPass->RecreatePipelines(*m_graphicsDevice); });
    }
    if (m_upscaler)
    {
        m_shaderManager->RegisterReloadHandler(
            { L"UpscalePrep_CS.cso" },
            [this]() { m_upscaler->RecreatePipelines(*m_graphicsDevice); });
    }
    if (m_renderDebugPass)
    {
        m_shaderManager->RegisterReloadHandler(
            { L"RenderDebug_PS.cso" },
            [this]() { m_renderDebugPass->RecreatePipelines(*m_graphicsDevice); });
    }
    if (m_postProcess)
    {
        m_shaderManager->RegisterReloadHandler(
            { L"PostProcess_VS.cso", L"PostProcess_PS.cso", L"CombineLut_CS.cso" },
            [this]() { m_postProcess->RecreatePipelines(*m_graphicsDevice); });
    }
    if (m_ssaoPass)
    {
        m_shaderManager->RegisterReloadHandler(
            { L"SSAO_VS.cso", L"SSAO_PS.cso", L"SSAOBlur_PS.cso" },
            [this]() { m_ssaoPass->RecreatePipelines(*m_graphicsDevice); });
    }
    if (m_hiZPass)
    {
        m_shaderManager->RegisterReloadHandler(
            { L"HiZBuildCopy_CS.cso", L"HiZBuildReduce_CS.cso" },
            [this]() { m_hiZPass->RecreatePipelines(*m_graphicsDevice); });
    }
    if (m_occlusionCull)
    {
        m_shaderManager->RegisterReloadHandler(
            { L"HiZCull_CS.cso" },
            [this]() { m_occlusionCull->RecreatePipelines(*m_graphicsDevice); });
    }
    if (m_contactShadowPass)
    {
        m_shaderManager->RegisterReloadHandler(
            { L"ContactShadow_VS.cso", L"ContactShadow_PS.cso" },
            [this]() { m_contactShadowPass->RecreatePipelines(*m_graphicsDevice); });
    }
    if (m_screenSpaceGi)
    {
        m_shaderManager->RegisterReloadHandler(
            { L"ScreenSpace_VS.cso", L"SsrTrace_PS.cso", L"SsrUpsample_PS.cso",
              L"SsgiTrace_PS.cso", L"SsgiTemporal_PS.cso", L"SsgiUpsample_PS.cso",
              L"ColorDownsample_PS.cso",
              L"SsilvbCapture_CS.cso", L"SsilvbPrep_CS.cso", L"SsilvbTrace_CS.cso",
              L"SsilvbTemporal_CS.cso", L"SsilvbSpatial_CS.cso", L"SsilvbUpsample_CS.cso" },
            [this]() { m_screenSpaceGi->RecreatePipelines(*m_graphicsDevice); });
    }
    if (m_rtScreenPass)
    {
        m_shaderManager->RegisterReloadHandler(
            { L"Rt_VS.cso", L"RtShadow_PS.cso", L"RtAo_PS.cso", L"RtDebug_PS.cso",
              L"RtAoDenoise_PS.cso", L"RtShadowTrace_PS.cso", L"RtShadowTemporal_PS.cso",
              L"RtShadowSpatial_PS.cso" },
            [this]() { m_rtScreenPass->RecreatePipelines(*m_graphicsDevice); });
    }
    if (m_rtReflection)
    {
        // RtHitShade.hlsli / DDGI 側を直したときは DdgiTrace_CS も一緒に再生成される（依存は CMake で張ってある）
        m_shaderManager->RegisterReloadHandler(
            { L"Rt_VS.cso", L"RtReflTrace_PS.cso", L"RtReflTemporal_PS.cso", L"RtReflSpatial_PS.cso",
              L"RtReflComposite_PS.cso", L"RtReflTraceV2_PS.cso", L"RtReflPreBlurV2_PS.cso", L"RtReflTemporalV2_PS.cso",
              L"RtReflCompositeV2_PS.cso" },
            [this]() { m_rtReflection->RecreatePipelines(*m_graphicsDevice); });
    }
    if (m_skinningCompute)
    {
        m_shaderManager->RegisterReloadHandler(
            { L"SkinCompute_CS.cso" },
            [this]() { m_skinningCompute->RecreatePipelines(*m_graphicsDevice); });
    }
    if (m_ddgi)
    {
        m_shaderManager->RegisterReloadHandler(
            { L"DdgiTrace_CS.cso", L"DdgiBlend_CS.cso", L"DdgiBlendDist_CS.cso", L"DdgiProbeData_CS.cso", L"DdgiLightGrid_CS.cso",
              L"DdgiGround_CS.cso" },
            [this]() { m_ddgi->RecreatePipelines(*m_graphicsDevice); });
    }
    if (m_bloomPass)
    {
        m_shaderManager->RegisterReloadHandler(
            { L"Bloom_VS.cso", L"BloomDown_PS.cso", L"BloomUp_PS.cso" },
            [this]() { m_bloomPass->RecreatePipelines(*m_graphicsDevice); });
    }
    if (m_dofPass)
    {
        m_shaderManager->RegisterReloadHandler(
            { L"DofCoc_PS.cso", L"DofGather_PS.cso", L"DofComposite_PS.cso" },
            [this]() { m_dofPass->RecreatePipelines(*m_graphicsDevice); });
    }
    if (m_motionBlurPass)
    {
        m_shaderManager->RegisterReloadHandler(
            { L"MotionBlur_PS.cso" },
            [this]() { m_motionBlurPass->RecreatePipelines(*m_graphicsDevice); });
    }
    if (m_lensFlarePass)
    {
        m_shaderManager->RegisterReloadHandler(
            { L"LensFlare_PS.cso" },
            [this]() { m_lensFlarePass->RecreatePipelines(*m_graphicsDevice); });
    }
    if (m_godRaysPass)
    {
        m_shaderManager->RegisterReloadHandler(
            { L"GodRaysMask_PS.cso", L"GodRaysBlur_PS.cso" },
            [this]() { m_godRaysPass->RecreatePipelines(*m_graphicsDevice); });
    }
    if (m_localExposurePass)
    {
        m_shaderManager->RegisterReloadHandler(
            { L"LocalExposureGrid_CS.cso", L"LocalExposureDown_CS.cso", L"LocalExposureGridBlur_CS.cso",
              L"LocalExposureLumBlur_CS.cso", L"LocalExposure_PS.cso" },
            [this]() { m_localExposurePass->RecreatePipelines(*m_graphicsDevice); });
    }
    if (m_autoExposure)
    {
        m_shaderManager->RegisterReloadHandler(
            { L"ExposureHistogram_CS.cso", L"ExposureAdapt_CS.cso" },
            [this]() { m_autoExposure->RecreatePipelines(*m_graphicsDevice); });
    }
    if (Sub<LightingState>().clusteredLighting)
    {
        m_shaderManager->RegisterReloadHandler(
            { L"ClusterBuild_CS.cso", L"ClusterCull_CS.cso" },
            [this]() { Sub<LightingState>().clusteredLighting->RecreatePipelines(*m_graphicsDevice); });
    }
    if (Sub<LightingState>().decalSystem)
    {
        m_shaderManager->RegisterReloadHandler(
            { L"ClusterCullDecals_CS.cso" },
            [this]() { Sub<LightingState>().decalSystem->RecreatePipelines(*m_graphicsDevice); });
    }
    if (m_volumetricFogPass)
    {
        m_shaderManager->RegisterReloadHandler(
            { L"FogInject_CS.cso", L"FogScatter_CS.cso", L"FogIntegrate_CS.cso",
              L"FogComposite_VS.cso", L"FogComposite_PS.cso" },
            [this]() { m_volumetricFogPass->RecreatePipelines(*m_graphicsDevice); });
    }
    if (m_skyboxRenderer)
    {
        m_shaderManager->RegisterReloadHandler(
            { L"Skybox_VS.cso", L"Skybox_PS.cso" },
            [this]() { m_skyboxRenderer->RecreatePipelines(*m_graphicsDevice); });
    }
    if (m_sceneTransition)
    {
        m_shaderManager->RegisterReloadHandler(
            { L"Transition_VS.cso", L"Transition_PS.cso" },
            [this]() { m_sceneTransition->RecreatePipelines(*m_graphicsDevice); });
    }
    // トランジション窓のプレビュー。実物と同じ TransitionCurtain.hlsli を include するので、
    // 暗幕の式をいじると両方の .cso が焼き直される＝どちらもホットリロードで即反映される。
    if (m_transitionPreviewPanel)
    {
        m_shaderManager->RegisterReloadHandler(
            { L"TransitionPreview_VS.cso", L"TransitionPreview_PS.cso" },
            [this]() { m_transitionPreviewPanel->RecreatePipelines(*m_graphicsDevice); });
    }
    if (m_iblBaker)
    {
        m_shaderManager->RegisterReloadHandler(
            { L"IrradianceConvolution_CS.cso", L"PrefilterEnv_CS.cso", L"IntegrateBRDF_CS.cso" },
            [this]() { m_iblBaker->RecreatePipelines(*m_graphicsDevice); });
    }
    if (m_reflProbes)
    {
        m_shaderManager->RegisterReloadHandler(
            { L"ProbeCopyFace_CS.cso", L"ProbeDownsample_CS.cso", L"PrefilterEnv_CS.cso" },
            [this]() { if (m_reflProbes) m_reflProbes->RecreatePipelines(*m_graphicsDevice); });
    }
    if (m_physicsDebugRenderer)
    {
        m_shaderManager->RegisterReloadHandler(
            { L"DebugLine_VS.cso", L"DebugLine_PS.cso" },
            [this]() { m_physicsDebugRenderer->RecreatePipelines(*m_graphicsDevice); });
    }
    if (m_editorIconRenderer)
    {
        m_shaderManager->RegisterReloadHandler(
            { L"IconBillboard_VS.cso", L"IconBillboard_PS.cso" },
            [this]() { m_editorIconRenderer->RecreatePipelines(*m_graphicsDevice); });
    }
    // Particle.hlsl は ParticleSystem(m_particleSystem/VFXプレビュー) + GpuParticleSystem の
    // 描画PSOがPS(Particle_PS.cso)を共有するクロス依存。3者まとめて再生成する。
    {
        std::vector<std::function<void()>> particleTargets;
        if (m_particleSystem)
            particleTargets.push_back([this]() { m_particleSystem->RecreatePipelines(*m_graphicsDevice); });
        if (m_gpuParticles)
            particleTargets.push_back([this]() { m_gpuParticles->RecreatePipelines(*m_graphicsDevice); });
        if (m_vfxEditorPanel)
            particleTargets.push_back([this]() { m_vfxEditorPanel->RecreatePipelines(*m_graphicsDevice); });
        if (!particleTargets.empty())
        {
            m_shaderManager->RegisterReloadHandler(
                { L"Particle_VS.cso", L"Particle_PS.cso", L"ParticleDistort_PS.cso",
                  L"Trail_VS.cso", L"Trail_PS.cso", L"Beam_VS.cso", L"Beam_PS.cso",
                  L"GpuParticleInit_CS.cso", L"GpuParticlePrepare_CS.cso", L"GpuParticleEmit_CS.cso",
                  L"GpuParticleKickoff_CS.cso", L"GpuParticleSimulate_CS.cso", L"GpuParticleDraw_VS.cso" },
                [particleTargets]() { for (auto& fn : particleTargets) fn(); });
        }
    }

    // カスタムシェーダー(MeshRenderer::shaderPath)は Registry 外なので csoName 経路ではなく
    // 専用のカスタムハンドラで扱う。キャッシュを捨てるだけで、次回描画時に EnsureCustomPso が
    // 最新バイトコードから作り直す。
    // 既知の制約: カスタムシェーダーが forward/Lighting.hlsli 等の共有 .hlsli を include していても、
    // その .hlsli の変更だけでは再コンパイルされない(依存追跡は Registry ソースのみ対象)。
    // カスタムシェーダー自身を保存し直せば最新の include 内容で再コンパイルされる。
    // カスタムシェーダーの「書式」をエディタ UI から引けるように登録しておく。
    // ルートシグネチャ実体から生成するので、スロットを増減しても説明がズレない。
    if (m_rootSignature)
        shaderdiag::RegisterHelp(shaderdiag::kIdMesh,
            shaderdiag::DescribeContract(MakeMeshContract(m_rootSignature->GetSerializedBlob())));
    if (m_spriteRenderer)
        shaderdiag::RegisterHelp(shaderdiag::kIdSprite,
            shaderdiag::DescribeContract(MakeSpriteContract(m_spriteRenderer->GetRootSignatureBlob())));

    m_shaderManager->RegisterCustomReloadHandler(
        [this](const std::string& relKey)
        {
            m_customPsoCache.erase(relKey);
            m_customSpritePsoCache.erase(relKey);  // Sprite2D::shaderPath 用キャッシュも同じキーで破棄
            m_customParticlePsoCache.erase(relKey); // ParticleLayer::shaderPath 用も同様
            // CameraComponent::screenShaderPath（画面全体のシェーダー）も同じキーで破棄する。
            // ここを足し忘れると「保存したのに画面が変わらない」＝ホットリロードが効かない。
            if (m_screenShaderPass) m_screenShaderPass->InvalidatePso(relKey);
        });
}

// EnsureCustomPso/EnsureCustomSpritePso 共通: shaderRel の正規化キーを返す(小文字・'/'区切り)。
// シーン JSON には assets 相対の "shaders/foo.hlsl" 表記が紛れ込みがち(正しくは
// assets/shaders 相対の "foo.hlsl")。従来は黙って既定 Forward にフォールバックして
// いたので、先頭の "shaders/" は剥がして同一キーに正規化する。
static std::string NormalizeCustomShaderKey(const std::string& shaderRel)
{
    std::string key = shaderRel;
    for (char& c : key)
    {
        if (c == '\\') c = '/';
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    if (key.rfind("shaders/", 0) == 0)
        key.erase(0, 8);
    return key;
}

// バイトコードの取得元: エディタは ShaderManager(実行時コンパイル済みのメモリ内キャッシュ)。
// ゲームモード(ShaderManager 非生成)は BuildGame が game.unopak に焼いた
// "shaders/custom/<relPath>_VS.cso" 等を ShaderCompiler::LoadFromFile 経由(VFS)で読む
// (キー生成規約は Application::BuildGame と一致させること)。
// 戻り値: 取得できたら true(vsBytesOut/psBytesOutが有効)。vsStorage/psStorageはゲームモード時の実体保持用。
bool Application::FetchCustomShaderBytecode(const std::string& shaderRel,
                                             std::vector<u8>& vsStorage, std::vector<u8>& psStorage,
                                             const std::vector<u8>*& vsBytesOut, const std::vector<u8>*& psBytesOut)
{
    vsBytesOut = nullptr;
    psBytesOut = nullptr;
    const std::string key = NormalizeCustomShaderKey(shaderRel);

    if (m_shaderManager)
    {
        // key を渡す("shaders/" 接頭辞剥がし済み。ShaderManager 側は assets/shaders 相対で管理)
        if (!m_shaderManager->HasValidCustomShader(key))
            m_shaderManager->CompileCustomShader(key);  // 未スキャン分の遅延コンパイル救済
        vsBytesOut = m_shaderManager->GetCustomVsBytecode(key);
        psBytesOut = m_shaderManager->GetCustomPsBytecode(key);
    }
    else
    {
        try
        {
            const std::wstring base = PathResolver::ShaderDirW() + L"custom/" + PathResolver::Utf8ToWide(key);
            vsStorage = ShaderCompiler::LoadFromFile(base + L"_VS.cso").data;
            psStorage = ShaderCompiler::LoadFromFile(base + L"_PS.cso").data;
            vsBytesOut = &vsStorage;
            psBytesOut = &psStorage;
        }
        catch (const std::exception&)
        {
            // ビルドに含まれていない(未使用 or ビルド後に割当変更)。既定シェーダーへフォールバック。
        }
    }
    return vsBytesOut && psBytesOut && !vsBytesOut->empty() && !psBytesOut->empty();
}


// バイトコードが取れなかったときの説明文。原因はほぼ「HLSL がコンパイルできていない」なので、
// DXC の行番号付きエラーがあればそれを最優先で見せる（従来はログにしか出ていなかった）。
static std::string DescribeMissingBytecode(ShaderManager* sm, const std::string& shaderRel,
                                            const char* what, const char* helpId)
{
    std::string msg = std::string(what) + "が使えません: " + shaderRel + "\n\n";
    const std::string compileErr = sm ? sm->GetCustomShaderError(shaderRel) : std::string();
    if (!compileErr.empty())
    {
        msg += "■ 原因: HLSL のコンパイルに失敗しています\n";
        msg += compileErr;
        if (msg.back() != '\n') msg += '\n';
        msg += "\n";
    }
    else
    {
        msg += "■ 原因の候補\n"
               "    ・パスが違う（assets/shaders/ からの相対で指定します）\n"
               "    ・ファイルを消した / 名前を変えた\n"
               "    ・VSMain か PSMain が無い（両方必須です）\n"
               "    ・配布ビルドに含まれていない（割り当て後にゲームをビルドし直してください）\n\n";
    }
    const std::string help = shaderdiag::GetHelp(helpId);
    if (!help.empty()) msg += help;
    return msg;
}

Application::CustomForwardPsos* Application::EnsureCustomPso(const std::string& shaderRel)
{
    const std::string key = NormalizeCustomShaderKey(shaderRel);

    auto it = m_customPsoCache.find(key);
    if (it != m_customPsoCache.end())
        return it->second.valid ? &it->second : nullptr;

    std::vector<u8> vsStorage, psStorage;
    const std::vector<u8>* vsBytes = nullptr;
    const std::vector<u8>* psBytes = nullptr;
    FetchCustomShaderBytecode(shaderRel, vsStorage, psStorage, vsBytes, psBytes);

    CustomForwardPsos entry;
    if (vsBytes && psBytes && !vsBytes->empty() && !psBytes->empty())
    {
        try
        {
            PipelineStateBuilder builder;
            builder.SetRootSignature(m_rootSignature->Get())
                   .SetVertexShader(vsBytes->data(), vsBytes->size())
                   .SetPixelShader(psBytes->data(), psBytes->size())
                   .SetInputLayout(Mesh::GetInputLayout(), Mesh::GetInputLayoutCount())
                   .SetRenderTargetFormat(kSceneColorFormat)
                   .SetDepthStencilFormat(DXGI_FORMAT_D32_FLOAT)
                   .SetDepthEnabled(true)
                   .SetCullMode(D3D12_CULL_MODE_NONE);
            entry.less = std::make_unique<PipelineState>();
            entry.less->Initialize(*m_graphicsDevice, builder);
            builder.SetDepthFunc(D3D12_COMPARISON_FUNC_LESS_EQUAL);
            entry.lequal = std::make_unique<PipelineState>();
            entry.lequal->Initialize(*m_graphicsDevice, builder);

            // アルファブレンド版(MeshRenderer::shaderAlphaBlend=true 時に使う)。半透明の定石で
            // DepthWrite は OFF(ForwardGrid と同じ考え方、背後が透けて見えるようにする)。
            builder.SetDepthFunc(D3D12_COMPARISON_FUNC_LESS)
                   .SetDepthWrite(false)
                   .SetAlphaBlendEnabled(true);
            entry.lessBlend = std::make_unique<PipelineState>();
            entry.lessBlend->Initialize(*m_graphicsDevice, builder);
            builder.SetDepthFunc(D3D12_COMPARISON_FUNC_LESS_EQUAL);
            entry.lequalBlend = std::make_unique<PipelineState>();
            entry.lequalBlend->Initialize(*m_graphicsDevice, builder);

            entry.valid = true;
            shaderdiag::ClearIssue(key);
        }
        catch (const std::exception& ex)
        {
            // ★D3D12 は PSO 生成失敗の理由をデバッグレイヤーにしか出さない。
            //   シェーダーのリフレクションとルートシグネチャを自前で突き合わせ、
            //   どの register が余計なのかを名指しして、使える一覧＝書式ごと提示する。
            std::string msg = shaderdiag::ExplainPsoFailure(
                MakeMeshContract(m_rootSignature ? m_rootSignature->GetSerializedBlob() : nullptr),
                S_OK, vsBytes->data(), vsBytes->size(), psBytes->data(), psBytes->size(),
                "対象: " + shaderRel + "  /  " + ex.what());
            Logger::Error("{}", msg);
            shaderdiag::SetIssue(key, std::move(msg));
            entry.valid = false;
        }
    }
    else
    {
        // ★バイトコードが取れない（.cso 未ビルド / リネーム / 削除 / pak に入っていない）ケース。
        //   ここに else が無く、呼び出し側も nullptr を素通りして既定 PSO で描いていたので、
        //   「シェーダーを割り当てたのに効果が出ない」がログにも診断にも一切出なかった。
        //   スプライト側は同じ指摘で直したのに、メッシュ側が対称になっていなかった。
        //   キャッシュに積むので、この警告は shaderPath ごとに 1 回だけ出る。
        std::string msg = DescribeMissingBytecode(m_shaderManager.get(), shaderRel,
                                                   "メッシュ用カスタムシェーダー", shaderdiag::kIdMesh);
        Logger::Warn("{}\n（既定シェーダーで描画します）", msg);
        shaderdiag::SetIssue(key, std::move(msg));
    }

    auto& stored = m_customPsoCache[key];
    stored = std::move(entry);
    return stored.valid ? &stored : nullptr;
}

Application::CustomSpritePsos* Application::EnsureCustomSpritePso(const std::string& shaderRel)
{
    const std::string key = NormalizeCustomShaderKey(shaderRel);

    auto it = m_customSpritePsoCache.find(key);
    if (it != m_customSpritePsoCache.end())
        return it->second.valid ? &it->second : nullptr;

    std::vector<u8> vsStorage, psStorage;
    const std::vector<u8>* vsBytes = nullptr;
    const std::vector<u8>* psBytes = nullptr;
    FetchCustomShaderBytecode(shaderRel, vsStorage, psStorage, vsBytes, psBytes);

    CustomSpritePsos entry;
    if (vsBytes && psBytes && !vsBytes->empty() && !psBytes->empty())
    {
        try
        {
            u32 layoutCount = 0;
            const D3D12_INPUT_ELEMENT_DESC* layout = SpriteRenderer::GetInputLayout(&layoutCount);

            // Sprite2D の world PSO と同じ深度設定(LESS_EQUAL・書き込みOFF)で固定。
            // メッシュ版と違い深度プリパスの概念が無いので不透明/ブレンドの2種類のみ。
            PipelineStateBuilder builder;
            builder.SetRootSignature(m_spriteRenderer->GetRootSignature())
                   .SetVertexShader(vsBytes->data(), vsBytes->size())
                   .SetPixelShader(psBytes->data(), psBytes->size())
                   .SetInputLayout(layout, layoutCount)
                   .SetRenderTargetFormat(kSceneColorFormat)
                   .SetDepthStencilFormat(DXGI_FORMAT_D32_FLOAT)
                   .SetDepthEnabled(true)
                   .SetDepthFunc(D3D12_COMPARISON_FUNC_LESS_EQUAL)
                   .SetDepthWrite(false)
                   .SetCullMode(D3D12_CULL_MODE_NONE);
            entry.opaque = std::make_unique<PipelineState>();
            entry.opaque->Initialize(*m_graphicsDevice, builder);

            builder.SetAlphaBlendEnabled(true);
            entry.blend = std::make_unique<PipelineState>();
            entry.blend->Initialize(*m_graphicsDevice, builder);

            entry.valid = true;
            shaderdiag::ClearIssue(key);
        }
        catch (const std::exception& ex)
        {
            std::string msg = shaderdiag::ExplainPsoFailure(
                MakeSpriteContract(m_spriteRenderer ? m_spriteRenderer->GetRootSignatureBlob() : nullptr),
                S_OK, vsBytes->data(), vsBytes->size(), psBytes->data(), psBytes->size(),
                "対象: " + shaderRel + "  /  " + ex.what());
            Logger::Error("{}", msg);
            shaderdiag::SetIssue(key, std::move(msg));
            entry.valid = false;
        }
    }
    else
    {
        // ★バイトコードが取れない（.cso 未ビルド / シェーダーをリネーム or 削除）ケース。
        //   ここに else が無く、呼び出し側も nullptr を素通りして既定 PSO で描いていたので、
        //   「シェーダーを割り当てたのに効果が出ない」がログにも診断にも一切出なかった。
        //   キャッシュに積むので、この警告は shaderPath ごとに 1 回だけ出る。
        std::string msg = DescribeMissingBytecode(m_shaderManager.get(), shaderRel,
                                                   "スプライト用カスタムシェーダー", shaderdiag::kIdSprite);
        Logger::Warn("{}\n（既定の描画に戻します）", msg);
        shaderdiag::SetIssue(key, std::move(msg));
    }

    auto& stored = m_customSpritePsoCache[key];
    stored = std::move(entry);
    return stored.valid ? &stored : nullptr;
}

// カスタムシェーダー(ParticleLayer::shaderPath)= 粒子 1 枚の見た目を差し替える PSO。
// メッシュ/スプライトと同じ流儀（正規化キー → バイトコード → PSO をキャッシュ）。
// 頂点レイアウトとブレンド設定は ParticleSystem 側に一本化してある（作者に真似させない）。
Application::CustomParticlePsos* Application::EnsureCustomParticlePso(const std::string& shaderRel)
{
    if (!m_particleSystem || shaderRel.empty()) return nullptr;
    const std::string key = NormalizeCustomShaderKey(shaderRel);

    auto it = m_customParticlePsoCache.find(key);
    if (it != m_customParticlePsoCache.end())
        return it->second.valid ? &it->second : nullptr;

    std::vector<u8> vsStorage, psStorage;
    const std::vector<u8>* vsBytes = nullptr;
    const std::vector<u8>* psBytes = nullptr;
    FetchCustomShaderBytecode(shaderRel, vsStorage, psStorage, vsBytes, psBytes);

    CustomParticlePsos entry;
    if (vsBytes && psBytes && !vsBytes->empty() && !psBytes->empty())
    {
        entry.additive = m_particleSystem->CreateCustomPso(
            *m_graphicsDevice, vsBytes->data(), vsBytes->size(),
            psBytes->data(), psBytes->size(), /*alphaBlend=*/false);
        entry.alpha = m_particleSystem->CreateCustomPso(
            *m_graphicsDevice, vsBytes->data(), vsBytes->size(),
            psBytes->data(), psBytes->size(), /*alphaBlend=*/true);
        entry.valid = (entry.additive != nullptr && entry.alpha != nullptr);
        if (entry.valid)
            shaderdiag::ClearIssue(key);
        else
        {
            std::string msg = "パーティクル用カスタムシェーダーの PSO 生成に失敗しました: " + shaderRel
                            + "\nルートシグネチャに無い register を宣言していないか確認してください"
                              "（粒子は b0 / t0=シーン深度 / t2=テクスチャ / s0 のみ）";
            Logger::Error("{}", msg);
            shaderdiag::SetIssue(key, std::move(msg));
        }
    }
    else
    {
        // バイトコードが取れない（未コンパイル / リネーム / 削除）。
        // 黙って既定へ落ちると「割り当てたのに何も変わらない」になるので必ず記録する。
        std::string msg = DescribeMissingBytecode(m_shaderManager.get(), shaderRel,
                                                   "パーティクル用カスタムシェーダー", shaderdiag::kIdMesh);
        Logger::Warn("{}\n（既定の粒子シェーダーに戻します）", msg);
        shaderdiag::SetIssue(key, std::move(msg));
    }

    auto& stored = m_customParticlePsoCache[key];
    stored = std::move(entry);
    return stored.valid ? &stored : nullptr;
}

// カスタムシェーダー(CameraComponent::screenShaderPath)= 画面全体に掛ける 1 パスの PSO。
// メッシュ/スプライトと同じ流儀（正規化キー → バイトコード → PSO をキャッシュ）。
// PSO の実体とルートシグネチャは ScreenShaderPass が持つので、ここは橋渡しだけ。
ID3D12PipelineState* Application::EnsureScreenShaderPso(const std::string& shaderRel)
{
    if (!m_screenShaderPass || !m_screenShaderPass->IsReady() || shaderRel.empty())
        return nullptr;

    const std::string key = NormalizeCustomShaderKey(shaderRel);

    // 生成済み（失敗の記録込み）なら即返す＝毎フレームのコンパイル要求を出さない。
    // ★ここは FindPso ではなく HasTriedPso で打ち切ること。失敗を記録した entry は
    //   pso=null なので、FindPso の結果だけで判定すると毎フレーム素通りし、
    //   下の FetchCustomShaderBytecode → CompileCustomShader（失敗時は Logger::Error）まで
    //   走ってコンソールが数百行で埋まる＝他のエラーが見えなくなり作業が止まる。
    //   メッシュ/スプライト側は m_customPsoCache に失敗を積んで打ち切っており、ここだけ
    //   対称になっていなかった。
    if (m_screenShaderPass->HasTriedPso(key))
        return m_screenShaderPass->FindPso(key);

    std::vector<u8> vsStorage, psStorage;
    const std::vector<u8>* vsBytes = nullptr;
    const std::vector<u8>* psBytes = nullptr;
    if (!FetchCustomShaderBytecode(shaderRel, vsStorage, psStorage, vsBytes, psBytes))
    {
        // ★キャッシュへ「失敗」を積むために空で呼ぶ。積まないと毎フレーム
        //   CompileCustomShader が走り、コンパイルエラーのログで画面が流れ続ける。
        static const std::vector<u8> kEmpty;
        m_screenShaderPass->GetOrCreatePso(*m_graphicsDevice, key, kEmpty, kEmpty);
        std::string msg = DescribeMissingBytecode(m_shaderManager.get(), shaderRel,
                                                   "スクリーンシェーダー", shaderdiag::kIdScreen);
        Logger::Warn("{}\n（画面はそのまま表示します）", msg);
        shaderdiag::SetIssue(key, std::move(msg));
        return nullptr;
    }
    return m_screenShaderPass->GetOrCreatePso(*m_graphicsDevice, key, *vsBytes, *psBytes);
}

// シーンが作り直された（Play→Stop / シーン切替）ときに、entity id をキーにした
// SRV ブロックのキャッシュを丸ごと捨てる。entt の entity は index + version で、
// registry.clear() が version を進めるので、同じオブジェクトでもキーが変わる。
//
// ★**毎フレーム無条件に**呼ぶこと。以前はこの掃除が EnsureMaterialOverrideSrv /
//   EnsureTerrainSrv の中（しかも早期 return より後ろ）にあったので、
//   「次に開いたシーンに上書きマテリアルもレイヤーセット地形も 1 つも無い」場合に
//   一度も走らず、ディスクリプタ 4 個/件がセッション終了まで残り続けた。
//   SRV ヒープが静かに埋まって、最後は無関係な描画が落ちる（原因は地形とは見えない）。
void Application::SweepSceneGenerationSrvCaches()
{
    const u32 sceneGen = static_cast<u32>(m_sceneGeneration);

    if (m_materialOverrideSrvGeneration != sceneGen)
    {
        for (auto& kv : m_materialOverrideSrvCache)
            if (kv.second.blockStart != 0xFFFFFFFF)
                m_srvHeap->FreeBlock(kv.second.blockStart, kMaterialSrvBlockSize);
        m_materialOverrideSrvCache.clear();
        m_materialOverrideSrvGeneration = sceneGen;
    }

    if (m_terrainSrvGeneration != sceneGen)
    {
        for (auto& kv : m_terrainSrvCache)
            if (kv.second.blockStart != 0xFFFFFFFF)
                m_srvHeap->FreeBlock(kv.second.blockStart, kMaterialSrvBlockSize);
        m_terrainSrvCache.clear();
        m_terrainSrvGeneration = sceneGen;
    }
}

u32 Application::EnsureMaterialOverrideSrv(entt::entity e, u32 submeshIndex, const MeshRenderer& renderer,
                                            const Material* mat, ID3D12GraphicsCommandList* cmdList)
{
    if (!renderer.HasAnyTextureOverride(submeshIndex))
        return 0xFFFFFFFF;

    const std::string& albedoPath = MeshRenderer::SafeGetOverride(renderer.overrideAlbedoTexture, submeshIndex);
    const std::string& normalPath = MeshRenderer::SafeGetOverride(renderer.overrideNormalTexture, submeshIndex);
    const std::string& mrPath     = MeshRenderer::SafeGetOverride(renderer.overrideMetalRoughnessTexture, submeshIndex);
    const std::string& emisPath   = MeshRenderer::SafeGetOverride(renderer.overrideEmissiveTexture, submeshIndex);

    // "rt:<name>"（カメラのレンダーターゲット）を 1 つでも参照しているか。参照していれば
    // CameraRenderTargetPool の構成（作成 / 大きさ変更 / 解放）が変わったときに SRV を張り直す。
    const bool anyRt = camrt::ParseRef(albedoPath) || camrt::ParseRef(normalPath)
                    || camrt::ParseRef(mrPath)     || camrt::ParseRef(emisPath);
    const u32 rtVersion = (anyRt && m_camRt) ? m_camRt->Version() : 0u;
    // いま描いている最中の RT を参照する材質（自分自身を映すカメラ）は別キー（bit 62）の「黒に差し替えた版」を使う。
    bool selfRef = false;
    if (anyRt && !m_camRtWriting.empty())
    {
        std::string n;
        for (const std::string* p : {&albedoPath, &normalPath, &mrPath, &emisPath})
            if (camrt::ParseRef(*p, &n) && n == m_camRtWriting) { selfRef = true; break; }
    }

    u64 key = (static_cast<u64>(e) << 16) | submeshIndex;
    if (selfRef) key |= (1ull << 62);
    auto it = m_materialOverrideSrvCache.find(key);
    if (it != m_materialOverrideSrvCache.end() && it->second.blockStart != 0xFFFFFFFF
        && it->second.albedoPath == albedoPath && it->second.normalPath == normalPath
        && it->second.mrPath == mrPath && it->second.emissivePath == emisPath
        && it->second.rtVersion == rtVersion)
    {
        return it->second.blockStart;
    }

    // "rt:<name>" のスロットに入るレンダーターゲット（LDR 出力）。解決できなければ黒（電源が入っていないテレビ）。
    struct RtBinding { ID3D12Resource* res = nullptr; };
    auto resolveRt = [&](const std::string& p, RtBinding& out) -> bool {
        std::string n;
        if (!camrt::ParseRef(p, &n)) return false;
        out.res = nullptr;
        if (selfRef && n == m_camRtWriting) return true;   // 自己参照: 黒
        if (m_camRt)
            if (auto* s = m_camRt->Find(n); s && s->Ready()) out.res = s->ldr->GetResource();
        return true;
    };
    RtBinding rtB[4];
    const bool isRt[4] = { resolveRt(albedoPath, rtB[0]), resolveRt(normalPath, rtB[1]),
                           resolveRt(mrPath, rtB[2]),     resolveRt(emisPath, rtB[3]) };

    // 上書き指定があればロードして使い、無ければ Material 既定→ResourceManager デフォルトの順に
    // フォールバック（ModelLoader が SRV ブロックを組む時と同じ解決順）。
    auto resolve = [&](const std::string& overridePath, Texture* fallback, bool srgb,
                       TextureUsage usage) -> Texture* {
        if (overridePath.empty())
            return fallback;
        if (camrt::ParseRef(overridePath))   // rt:<name> は下で SRV を直接張る。ここでは黒の座席だけ置く
            return m_resourceManager->GetDefaultBlackTexture();
        if (!dx12e::vfs::Exists(overridePath))  // pak/ディスク両対応(std::filesystem::exists は pak モードで常に false)
        {
            Logger::Warn("マテリアル上書きテクスチャが見つかりません: {}", overridePath);
            return fallback;
        }
        std::string fullPath = PathResolver::AssetsDir() + overridePath;
        return m_resourceManager->GetOrLoadTexture(PathResolver::Utf8ToWide(fullPath), cmdList, srgb, usage);
    };

    Texture* albedoFallback = (mat && mat->albedoTexture) ? mat->albedoTexture : m_resourceManager->GetDefaultWhiteTexture();
    Texture* normalFallback = (mat && mat->normalMapTexture) ? mat->normalMapTexture : m_resourceManager->GetDefaultNormalTexture();
    Texture* mrFallback     = (mat && mat->metalRoughnessTexture) ? mat->metalRoughnessTexture : m_resourceManager->GetDefaultMetalRoughnessTexture();
    // 自己発光は「未指定＝黒」。ここを白にすると上書きを 1 枚貼っただけで全面が光る。
    Texture* emisFallback   = (mat && mat->emissiveTexture) ? mat->emissiveTexture : m_resourceManager->GetDefaultBlackTexture();

    Texture* albedo = resolve(albedoPath, albedoFallback, /*srgb=*/true,  TextureUsage::BaseColor);
    Texture* normal = resolve(normalPath, normalFallback, /*srgb=*/false, TextureUsage::Normal);
    Texture* mr     = resolve(mrPath,     mrFallback,     /*srgb=*/false, TextureUsage::NonColor);
    Texture* emis   = resolve(emisPath,   emisFallback,   /*srgb=*/true,  TextureUsage::BaseColor);
    if (!albedo || !normal || !mr || !emis)
        return 0xFFFFFFFF;

    MaterialOverrideSrv& entry = m_materialOverrideSrvCache[key];
    if (entry.blockStart == 0xFFFFFFFF)
        entry.blockStart = m_srvHeap->AllocateBlock(kMaterialSrvBlockSize);

    Texture* const texs[4] = { albedo, normal, mr, emis };
    // albedo / emissive は sRGB として読む（LDR 出力はガンマ済み。通常のテクスチャと同じくシェーダーで線形になる）。法線 / MR は UNORM。
    const DXGI_FORMAT rtSrvFmt[4] = { DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, DXGI_FORMAT_R8G8B8A8_UNORM,
                                      DXGI_FORMAT_R8G8B8A8_UNORM,      DXGI_FORMAT_R8G8B8A8_UNORM_SRGB };
    for (u32 si = 0; si < 4; ++si)
    {
        const D3D12_CPU_DESCRIPTOR_HANDLE dst = m_srvHeap->GetCpuHandle(entry.blockStart + si);
        if (isRt[si] && rtB[si].res)
        {
            D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
            sd.Format                  = rtSrvFmt[si];
            sd.ViewDimension           = D3D12_SRV_DIMENSION_TEXTURE2D;
            sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            sd.Texture2D.MipLevels     = 1;
            m_graphicsDevice->GetDevice()->CreateShaderResourceView(rtB[si].res, &sd, dst);
        }
        else
            texs[si]->CreateSRV(*m_graphicsDevice, dst);   // rt: で RT が無い / 自己参照のときは黒テクスチャ
    }
    m_resourceManager->GetDefaultBlackTexture()->CreateSRV(*m_graphicsDevice,
        m_srvHeap->GetCpuHandle(entry.blockStart + kMaterialHeightSrvOffset));   // 5 枚目(height)は黒で蓋

    entry.albedoPath = albedoPath;
    entry.normalPath = normalPath;
    entry.mrPath = mrPath;
    entry.emissivePath = emisPath;
    entry.rtVersion = rtVersion;
    return entry.blockStart;
}

u32 Application::EnsureTerrainSrv(entt::entity e, const Terrain& terrain,
                                  ID3D12GraphicsCommandList* cmdList)
{
    // レイヤーセット未設定 = 従来経路（この関数は呼ばれない想定だが二重に守る）
    if (terrain.layerSetPath.empty() || !m_terrainLayerSets || !terrain._splat
        || !terrain._splat->IsValid())
        return 0xFFFFFFFF;

    const auto* layers = m_terrainLayerSets->GetOrLoad(terrain.layerSetPath, cmdList);
    if (!layers || !layers->valid || !layers->albedoArray || !layers->surfaceArray)
        return 0xFFFFFFFF;

    TerrainSrvEntry& entry = m_terrainSrvCache[static_cast<u32>(e)];

    // ---- スプラットの GPU テクスチャ（CPU 側でミップまで焼いてから 1 回でアップロード）----
    // 解像度 512 で全ミップ込み 1.3MB。ペイント中に毎フレーム作り直しても実測で無視できる。
    const u32 splatVersion = terrain._splat->Version();
    const u32 splatSize    = terrain._splat->Size();
    const bool splatStale  = (!entry.splatTex) || entry.splatVersion != splatVersion
                          || entry.splatSize != splatSize;
    if (splatStale)
    {
        const std::vector<std::vector<u8>> mips = terrain._splat->BuildMipChain();
        if (mips.empty()) return 0xFFFFFFFF;

        D3D12_RESOURCE_DESC desc{};
        desc.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width            = splatSize;
        desc.Height           = splatSize;
        desc.DepthOrArraySize = 1;
        desc.MipLevels        = static_cast<UINT16>(mips.size());
        desc.Format           = DXGI_FORMAT_R8G8B8A8_UNORM;   // 重みは linear（sRGB にしない）
        desc.SampleDesc.Count = 1;
        desc.Layout           = D3D12_TEXTURE_LAYOUT_UNKNOWN;

        std::vector<D3D12_SUBRESOURCE_DATA> subs(mips.size());
        u32 w = splatSize;
        for (size_t m = 0; m < mips.size(); ++m)
        {
            subs[m].pData      = mips[m].data();
            subs[m].RowPitch   = static_cast<LONG_PTR>(w) * 4;
            subs[m].SlicePitch = subs[m].RowPitch * static_cast<LONG_PTR>(w);
            w = (w > 1) ? (w >> 1) : 1;
        }

        auto tex = std::make_unique<Texture>();
        tex->Initialize(*m_graphicsDevice, cmdList, desc, subs.data(), static_cast<u32>(subs.size()));
        entry.splatTex     = std::move(tex);
        entry.splatVersion = splatVersion;
        entry.splatSize    = splatSize;
    }

    // ---- t0,t1,t2 (+ 材質テーブル 4 枚目) の連続ディスクリプタ ----
    // 地形は t24(emissive) を読まないが、ルートシグネチャの材質テーブルが 4 枚を宣言して
    // いるので ブロックも 4 枚で取る。3 枚のままだと 4 枚目に隣の割当が写る。
    if (entry.blockStart == 0xFFFFFFFF)
        entry.blockStart = m_srvHeap->AllocateBlock(kMaterialSrvBlockSize);

    // レイヤーセットが差し替わった / ホットリロードされた / スプラットを作り直した時だけ張り直す。
    if (splatStale || entry.layerGeneration != layers->generation
        || entry.layerSetPath != terrain.layerSetPath)
    {
        // ★同じテーブルへ Texture2DArray（t0/t1）と Texture2D（t2）を混ぜて張る。
        //   次元はルートシグネチャに書かれていないので合法。Terrain.hlsl の宣言と一致している。
        layers->albedoArray ->CreateArraySRV(*m_graphicsDevice, m_srvHeap->GetCpuHandle(entry.blockStart));
        layers->surfaceArray->CreateArraySRV(*m_graphicsDevice, m_srvHeap->GetCpuHandle(entry.blockStart + 1));
        entry.splatTex      ->CreateSRV     (*m_graphicsDevice, m_srvHeap->GetCpuHandle(entry.blockStart + 2));
        // 4 枚目(t24)は黒で埋める。Terrain.hlsl は宣言していないので読まれないが、
        // 未初期化ディスクリプタをテーブルへ入れないための蓋。
        if (auto* black = m_resourceManager->GetDefaultBlackTexture())
        {
            black->CreateSRV(*m_graphicsDevice, m_srvHeap->GetCpuHandle(entry.blockStart + 3));
            black->CreateSRV(*m_graphicsDevice, m_srvHeap->GetCpuHandle(entry.blockStart + kMaterialHeightSrvOffset));
        }
        entry.layerGeneration = layers->generation;
        entry.layerSetPath    = terrain.layerSetPath;
    }

    return entry.blockStart;
}



// ==== lane-C:cf begin ====
// CF（W2 の副レーン）の Application 側の入口はここへ足す（lane-C の外・兄弟。入れ子にしない。K6）。
// W2-C1: 空の定義（呼ぶのは BD-B0 の RQ-B1 が Run ループへ入れる 1 行ずつ）。空の間はコマンドも状態も増えない。
// CF1: シーンを開いたとき（m_sceneGeneration の変化）に、そのシーンが使う V2 のフォワード系 PSO を低優先度のワーカーで先に作る。
//   完成前に要った PSO は PsoCache が横取りして同期で作る（今と同じ）。UpdateShadingRevision の先頭から呼ぶ。
// CF1: UpdateEpicCsm（lane C）の sceneV2 と同じ式。その時点の s_shadingRevApplied / s_v2* で判定する（UpdateEpicCsm を変えないための複製。式を変えたら両方）。
void AppAccess::PsoPrewarmTick(Application& app)
{
    // （private メンバーに触るので、AppAccess のメンバー内のラムダにする）
    auto CfEpicCsmSceneIsV2 = [&app]() -> bool
    {
        return (app.m_scene->GetShadingSettings().shadingRevision == 2) && (s_shadingRevApplied == 2)
            && s_v2PsoCount[0] > 0 && s_v2PsoCount[1] > 0 && !s_v2Degraded[0] && !s_v2Degraded[1] && !s_v2Degraded[2]
            && (!app.m_water || !app.m_water->IsReady() || app.m_water->V2PsoCount() > 0)
            && (!app.m_foliage || !app.m_foliage->ShadingV2Requested() || app.m_foliage->V2PsoCount() > 0 || app.m_foliage->LayerCount() == 0);
    };
    PsoCache* cache = PsoCache::Active();
    static int s_lastGen = -1;
    static int s_probeFrames = 0;   // シーンを開いたあと 4 フレーム、このティック（UpdateEpicCsm の直前）での hits/misses/作成時間を出す（Epic の PSO が先作りに当たっているか・ON/OFF の PSO 時間の比較。OFF でも作成時間は数える）
    // ★世代 = m_sceneGeneration（エディタのシーン変更）+ m_psoPrewarmGeneration（ランタイムのシーン切替でも増える）。どちらも単調増加なので和が変われば「新しいシーン」。
    const int prewarmGen = app.m_sceneGeneration + app.m_psoPrewarmGeneration;
    if (cache && app.m_scene && prewarmGen != s_lastGen && !cache->PrewarmAllowed()) s_lastGen = prewarmGen, s_probeFrames = 4;
    if (cache && s_probeFrames > 0)
    {
        --s_probeFrames;
        const PsoCacheStats ps = cache->Stats();
        Logger::Info("PsoCache 計測: ティック hits={} misses={} createMs={:.0f} hitMs={:.0f}（Epic 動的 CSM 有効={}）", ps.hits, ps.misses, ps.createMsTotal, ps.hitMsTotal,
                     (app.m_backendExt && app.m_backendExt->epicCsm.active) ? 1 : 0);
    }
    if (!cache || !cache->PrewarmAllowed() || !app.m_scene || !app.m_rootSignature || !app.m_graphicsDevice) return;
    if (prewarmGen == s_lastGen) return;
    s_lastGen = prewarmGen;
    s_probeFrames = 4;
    const u8 want = (app.m_scene->GetShadingSettings().shadingRevision == 2) ? 2 : 1;
    const bool needFwd = (want != s_shadingRevApplied);   // 今の PSO のまま使うなら フォワード系の先作りは要らない
    const bool needEpic = app.m_scene->GetShadowPcssSettings().epicDynamicCsm && !(app.m_backendExt && app.m_backendExt->epicCsm.psosValid);
    if (!needFwd && !needEpic) return;
    const u8 savedRev = s_shadingRevApplied;
    const bool savedDeg[3] = { s_v2Degraded[0], s_v2Degraded[1], s_v2Degraded[2] };
    const int savedCnt[3] = { s_v2PsoCount[0], s_v2PsoCount[1], s_v2PsoCount[2] };
    // フレーム N の UpdateEpicCsm は同期の切り替えの前に走るので、今（上書きする前）の状態で caster bias の rev が決まる
    const int epicRevNow = needEpic ? (CfEpicCsmSceneIsV2() ? 2 : 1) : 1;
    if (needFwd) s_shadingRevApplied = want;
    PsoCache::BeginCapture();
    if (needFwd)
    {
        try { app.RecreateForwardPsos(); app.RecreateSkinnedPsos(); app.RecreateTerrainPsos(); }
        catch (...) { Logger::Warn("PsoCache: 事前生成の収集に失敗（無視）"); }
    }
    // Epic の動的 CSM を使うシーンは、その影 PSO の束（D16・DepthClip の別バリアント）も集める（UpdateEpicCsm が同じ鍵で受け取る）
    if (needEpic)
    {
        try
        {
            const ShadowPcssSettings& pc = app.m_scene->GetShadowPcssSettings();
            // 同期の切り替えのあと（フレーム N+1）の rev。収集で s_* は want 側になっている。違えば psoStale で作り直されるので、その分も先に作る
            const int epicRevPost = CfEpicCsmSceneIsV2() ? 2 : 1;
            const epiccsm::CasterBias cb = epiccsm::CasterBiasFor(DXGI_FORMAT_D16_UNORM, epiccsm::CasterBiasScale(true, epicRevNow, pc.casterBiasScaleV2));
            EpicCsmState tmp;
            BuildEpicCsmPsos(app.m_rootSignature->Get(), *app.m_graphicsDevice, tmp, cb, pc.pancaking);
            if (epicRevPost != epicRevNow)
            {
                const epiccsm::CasterBias cb2 = epiccsm::CasterBiasFor(DXGI_FORMAT_D16_UNORM, epiccsm::CasterBiasScale(true, epicRevPost, pc.casterBiasScaleV2));
                EpicCsmState tmp2;
                BuildEpicCsmPsos(app.m_rootSignature->Get(), *app.m_graphicsDevice, tmp2, cb2, pc.pancaking);
            }
        }
        catch (...) { Logger::Warn("PsoCache: Epic CSM の収集に失敗（無視）"); }
    }
    std::vector<PrewarmJob> jobs = PsoCache::EndCapture();
    s_shadingRevApplied = savedRev;
    for (int i = 0; i < 3; ++i) { s_v2Degraded[i] = savedDeg[i]; s_v2PsoCount[i] = savedCnt[i]; }
    Logger::Info("PsoCache: シーンの shadingRevision={} 用に {} 本を並列で先作り", static_cast<int>(want), jobs.size());
    // 呼び出し元（UpdateShadingRevision）はこの直後に WaitIdle + 同期の Recreate*Psos を走らせるので、低優先度のワーカーへ回すと
    // 優先度逆転になる。ここで並列に作り切ってから返す（同期の Recreate は m_ready から即受け取る）。
    cache->PrewarmAndWait(std::move(jobs));
}

void AppAccess::AppendPerfStatsCf(Application&, nlohmann::json& out) { out["psoCache"] = PsoCacheReport(); }

// CF1: PsoCache の Open（1 回）と、起動時の PSO の並列の先作り（1 回）。
//   先作りは「dry run」: Recreate*Psos を PipelineStateBuilder::Build が desc だけ記録するモードで 1 度走らせ、集めた desc を
//   ワーカー群で並列に作ってメモリとライブラリへ入れる。その後の本番の Recreate*Psos は全部ここで作った PSO を即座に受け取る。
void AppAccess::PsoCachePreamble(Application& app)
{
    if (PsoCache::Capturing()) return;   // dry run 中の再入
    if (!app.m_graphicsDevice || !app.m_rootSignature) return;
    if (!app.m_backendExt) app.m_backendExt.reset(new RenderBackendExt());
    RenderBackendExt& ext = *app.m_backendExt;
    if (!ext.pso)
    {
        ext.pso.reset(new PsoCache());
        ID3D12Device5* dev = app.m_graphicsDevice->GetDevice();
        Microsoft::WRL::ComPtr<ID3D12Device1> d1;
        dev->QueryInterface(IID_PPV_ARGS(&d1));
        std::filesystem::path dir;
        char* base = nullptr; size_t len = 0;
        if (_dupenv_s(&base, &len, "LOCALAPPDATA") == 0 && base)
        {
            dir = std::filesystem::path(base) / "DX12Engine" / "psocache" / (app.m_isGameMode ? "game" : "editor");
            free(base);
        }
        else dir = std::filesystem::temp_directory_path() / "DX12Engine_psocache";
        ext.pso->Open(d1.Get(), dir, PsoCache::QueryAdapterKey(dev));
        PsoCache::SetActive(ext.pso.get());
    }
    static const PsoCache* s_prewarmedFor = nullptr;
    if (s_prewarmedFor == ext.pso.get() || !ext.pso->PrewarmAllowed()) return;
    s_prewarmedFor = ext.pso.get();

    const auto t0 = std::chrono::steady_clock::now();
    const bool savedDeg[3] = { s_v2Degraded[0], s_v2Degraded[1], s_v2Degraded[2] };
    const int savedCnt[3] = { s_v2PsoCount[0], s_v2PsoCount[1], s_v2PsoCount[2] };
    PsoCache::BeginCapture();
    try
    {
        app.RecreateForwardPsos();   // 再入（Capturing なので Preamble は即戻る）
        app.RecreateSkinnedPsos();
        app.RecreateGridPso();
        app.RecreateTerrainPsos();
        app.RecreateEmissivePso();
        app.RecreateShadowPsos();
        app.RecreateDepthPrepassPsos();
        app.RecreateVelocityPsos();
    }
    catch (...) { Logger::Warn("PsoCache: 起動時の事前生成の収集に失敗（同期の生成へ戻ります）"); }
    std::vector<PrewarmJob> jobs = PsoCache::EndCapture();
    for (int i = 0; i < 3; ++i) { s_v2Degraded[i] = savedDeg[i]; s_v2PsoCount[i] = savedCnt[i]; }
    const size_t n = jobs.size();
    ext.pso->PrewarmAndWait(std::move(jobs));
    const PsoCacheStats st = ext.pso->Stats();
    Logger::Info("PsoCache: 起動時の先作り {} 本 / {} スレッド / {:.0f} ms（収集込み {:.0f} ms）", n, st.prewarmThreads, st.prewarmWallMs,
                 std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
}
// CF5: 入力を読む前のフレーム遅延の待ち（waitable swapchain。上限 100ms で必ず戻る。スワップチェーンが無ければ素通し）。
void AppAccess::WaitFrameLatency(Application& app)
{
    if (app.m_swapChain) app.m_swapChain->WaitForFrame();
}
// CF3: 毎フレームの VRAM 予算の問い合わせ（QueryVideoMemoryInfo ×2 + D3D12MA GetBudget。割り当てなし。計測は get_vram_budget の tickUs）。
void VramBudgetFrameTick();   // graphics/VramBudget.cpp（C の所有ファイルへ include を足さないため宣言だけ）
void AppAccess::BackendFrameTick(Application&)
{
    VramBudgetFrameTick();
}
// CF4（RQ-C16）: Copy キューの転送を Direct キューが GPU 側で待つ（フレームの先頭。CPU は待たない）。
//   同じ待ちは CommandQueue::ExecuteCommandList でも積まれる（フレーム中に読み込んだ分）。積み済みなら何もしない。
void UploadRingWaitPendingOnDirect(CommandQueue& direct);   // graphics/UploadRing.cpp（C の所有ファイルへ include を足さないため宣言だけ）
void AppAccess::WaitUploadPendingOnDirect(Application& app)
{
    if (app.m_commandQueue) UploadRingWaitPendingOnDirect(*app.m_commandQueue);
}
// ==== lane-C:cf end ====

} // namespace dx12e
