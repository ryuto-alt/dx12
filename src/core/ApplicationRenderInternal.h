// ===========================================================================
// ApplicationRender.cpp の分割（docs/REFACTOR_MAP.md の R5）の共有ヘッダ。
// ---------------------------------------------------------------------------
// ・include の一式（旧 ApplicationRender.cpp の先頭からそのまま移した）
// ・Application の入れ子型 FrameConstants / RenderFrameContext / PostChainInputs（複数の TU が使う）
// ・複数の TU が使う補助関数（RtHashMix* / ComputeMeshUvScaleOffset）
// 描画の TU（ApplicationRender*.cpp 以外の Application*.cpp）は include しない。
// ===========================================================================
#pragma once

#include "core/AssetRelPath.h"
#include "core/sub/PlayState.h"
#include "core/sub/LightingState.h"
#include "renderer/DdgiVolume.h"
#include "renderer/PhysicalCameraApply.h"   // W3-B6: 物理カメラの反映
#include "terrain/SculptMesh.h"
#include "ecs/components/CameraComponent.h"
#include "ecs/components/CameraRenderTarget.h"
#include "ecs/components/DecalComponent.h"
#include "ecs/components/EditorMarkers.h"
#include "ecs/components/EntityGuid.h"
#include "ecs/components/FoliageLayer.h"
#include "ecs/components/Gimmick.h"
#include "ecs/components/GridPlane.h"
#include "ecs/components/InstanceGroupComp.h"
#include "ecs/components/Lights.h"
#include "ecs/components/AreaLight.h"       // W3-C4
#include "renderer/AreaLightPacking.h"      // W3-C4（面光源 → LightGPU の唯一の口）
#include "ecs/components/LuaScript.h"
#include "ecs/components/MeshRenderer.h"
#include "ecs/components/NameTag.h"
#include "ecs/components/NodeAnimationComp.h"
#include "ecs/components/ParticleEmitter.h"
#include "ecs/components/PrefabLink.h"
#include "ecs/components/SculptMesh.h"
#include "ecs/components/SkeletalAnimation.h"
#include "ecs/components/Sprite2D.h"
#include "ecs/components/Terrain.h"
#include "ecs/components/Transform.h"
#include "ecs/components/Trigger.h"
#include "ecs/components/UIButton.h"
#include "ecs/components/UICanvas.h"
#include "ecs/components/UIImage.h"
#include "ecs/components/UIRect.h"
#include "ecs/components/UIScrollView.h"
#include "ecs/components/UISlider.h"
#include "ecs/components/UIText.h"
#include "ecs/components/UIToggle.h"
#include "ecs/components/WaterBody.h"
#include "editor/HierarchyActions.h"   // フォルダにまとめる（Ctrl+G）
#include "core/DebugOut.h"           // §4.5: OutputDebugStringA はデバッガが付いているときだけ
#include "core/SceneSwitchProfile.h"   // 段 0: シーン切替の計測（Present の間隔 / IBL）
#include "core/SplitScreen.h"
#include "renderer/ShadingV2Math.h"
#include "renderer/EpicCsm.h"
#include "renderer/CsmStaticCache.h"   // W2-C5
#include "renderer/EditorFillPost.h"
#include "graphics/RenderBackendExt.h"
#include "core/AppAccess.h"
#include "renderer/VelocityPolicy.h"
#include "core/GameUiFont.h"
#include "core/SafeRemove.h"   // 再帰削除の最後の砦（ルート・ホームなどは消さない）
#include "editor/UiWidgets.h"
#include "editor/SelectionOutline.h"   // エディタ専用: 選択 / ホバーの輪郭・ワイヤ表示モード（最終画の撮影より後）
#include "editor/ViewportLogic.h"       // ビューモード → RenderDebugMode
#include "ecs/components/SphereSubdiv.h"   // W1-C13
#include "ecs/EditorFlags.h"            // [H] エディタ専用の非表示（BuildDrawList）
#include "ecs/InstanceGroup.h"         // インスタンス群の展開（BuildDrawList）
#include "editor/InstanceGroupCommand.h"   // インスタンス群: 変換 / 展開の Undo（エディタの「まとめる」「展開」）
#include "editor/Toast.h"
#include "editor/LightMath.h"   // 新規シーンの太陽の既定（W05-22）
#include "editor/LauncherScreen.h"   // プロジェクトランチャー
#include "core/ApplicationInternal.h"
#include "core/sub/LoadingState.h"
#include "core/sub/ProjectState.h"
#include "core/sub/GpuInstState.h"
#include "core/sub/VgState.h"
#include "core/sub/McpJobState.h"
#include "core/sub/McpIoState.h"
#include "core/mcp/McpScenePath.h"
#include "core/mcp/McpDlssWarn.h"
#include "core/FrameStepLogic.h"   // AutoExposureDt（FU-L-2）
#include "renderer/FrameConstants.h"
#include "renderer/FallbackLightSelect.h"
#include "editor/panels/HardwarePanel.h"
#include "core/VirtualGuard.h"   // 仮想入力モード中は ShellExecute / ダイアログを実行しない
#include "core/AtmosphereHost.h"   // 大気の空キューブ（DDGI のミスが引く放射輝度）
#include "core/PathTracerHost.h"   // DXR パストレーサー(リファレンスレンダー)。PtHost が無ければ何もしない
#include "core/SequencerHost.h"   // シーケンサー S1b: ポスト / DoF の描画時上書き
#include "scene/GiMigration.h"   // S5: 新規シーンの既定を GI モード「新」にする
#include "scene/SunDiskQuery.h"  // W2-C9: 太陽の円盤（SunDisk）

#include <cstring>
#include <unordered_set>
#include "core/Profiler.h"
#include "editor/PostPresets.h"
#include "editor/PostPresetSwatch.h"
#include "renderer/TransitionPresets.h"
#include "renderer/ViewDesc.h"
#include "renderer/RenderStageHooks.h"   // W05-25: ステージフック（FeatureRegistry）
#include "core/QualityPresetApply.h"
#include "renderer/ViewPasses.h"
#include "renderer/instancegpu/InstanceGpuMath.h"   // kLodScaleDefault
#include "editor/AssetDrop.h"
#include "editor/panels/NodeGraphSandboxPanel.h"   // ノードグラフ サンドボックス窓（マテリアルグラフ G0）
#include "editor/panels/MaterialGraphPanel.h"       // マテリアルグラフ G2c: プレビュー / サムネイルの GPU 描画（RenderGpu）
#include "graphics/GpuTimer.h"
#include "graphics/GpuMarker.h"
#include "renderer/StageReadOnlyDsv.h"
#include "project/LauncherLogic.h"   // launcher::SwitchAbortReason（Project 窓の切り替えを実行の直前に見直す）

namespace dx12e
{
namespace appdetail
{

// TLAS 再利用の変化検知用ハッシュ（FNV-1a 64）。1 フレームに 13,500 体 × 十数回混ぜるので、
// 1 バイトずつではなく 8 バイト単位で回す（同じ内容で 8 倍速い）。
inline void RtHashMix(u64& h, u64 v) { h = (h ^ v) * 1099511628211ull; }
inline void RtHashMixBytes(u64& h, const void* p, size_t len)
{
    const auto* q = static_cast<const u8*>(p);
    size_t i = 0;
    for (; i + 8 <= len; i += 8) { u64 b; std::memcpy(&b, q + i, 8); RtHashMix(h, b); }
    for (; i < len; ++i) RtHashMix(h, q[i]);
}


// フォワードと深度パスで共通の UV 変換（連番アニメ > UVスクロール > 恒等）。
// ★アルファクリップの影は「フォワードとまったく同じ UV で同じテクセル」を読まないと
//   本体と影の抜けがズレる。ここを 1 箇所にまとめておくこと。
inline void ComputeMeshUvScaleOffset(const MeshRenderer& r, float& sx, float& sy, float& ox, float& oy)
{
    sx = 1.0f; sy = 1.0f; ox = 0.0f; oy = 0.0f;
    if (r.animFrames > 0)
    {
        const SpriteUvRect uvr = ComputeFlipbookUvEx(r.animFrames, r.animFps, r.animCols,
                                                     r.animRow, r.animRows, r.animMode, r._animT);
        sx = uvr.u1 - uvr.u0; sy = uvr.v1 - uvr.v0; ox = uvr.u0; oy = uvr.v0;
    }
    else if (r.uvScrollU != 0.0f || r.uvScrollV != 0.0f)
    {
        const float du = r.uvScrollU * r._animT;
        const float dv = r.uvScrollV * r._animT;
        ox = du - std::floor(du);
        oy = dv - std::floor(dv);
    }
}

} // namespace appdetail

// b1 の CPU 側。★レイアウトは shaders/forward/Lighting.hlsli の PerFrameConstants と完全一致させること
// （サイズは 4 箇所で 1600B を static_assert。00-COORDINATION §4）。
// 以前は Render() の関数内ローカル型だったが、カメラプレビューが「メインビューの値を流用して
// 視点だけ差し替える」ために段をまたいで持ち回すので、Application の入れ子型にした。
struct Application::FrameConstants : FrameConstantsData
{
};
// ★サイズの static_assert は RenderMainView の fc の直前にある（private な入れ子型なので
//   名前空間スコープからは sizeof を取れない）。

// 段の間で受け渡す 1 フレームぶんの値。旧 Render() のローカル変数のうち、段をまたいで
// 読まれていたものだけをここへ移した（名前も旧ローカル変数に揃えてある）。
struct Application::RenderFrameContext
{
    // ---- BeginRenderFrame が決める ----
    ID3D12GraphicsCommandList* cmd = nullptr;   // 今フレームの記録先（フレームで 1 本だけ）

    // ---- PrepareFrame が決める（ビューに依らない、フレーム共通の値）----
    u32 frameIndex = 0;
    f32 totalTime  = 0.0f;
    u32 vpLeft = 0, vpTop = 0, vpW = 0, vpH = 0;   // 表示矩形（バックバッファ上。uber 以降だけが使う）
    u32 mainOutX = 0, mainOutY = 0, mainOutW = 0, mainOutH = 0;   // メインビューの出力矩形（画面分割中は区画 1。分割なしなら vp* と同じ）
    u32 rW = 0, rH = 0;                              // レンダー解像度（シーン系 RT の大きさ）
    DirectX::XMFLOAT3 lightDirF3{};        // 太陽の向き（正規化済み）
    DirectX::XMFLOAT3 lightColorF3{};      // 太陽の色 × 強さ（太陽が無ければ黒）
    f32      lightAmbient = 0.25f;
    bool     taaActive = false;   // TAA が今フレーム有効か（BuildDrawList より前に確定）
    DirectX::XMFLOAT2 jitterNdc{};         // 今フレームの NDC ジッタ（TAA 無効なら 0）
    DirectX::XMFLOAT4X4 camVP{};           // メインカメラの viewProj（ジッタなし）
    DirectX::XMFLOAT4X4 camVPJ{};          // 同（ジッタあり。ラスタライズ用）
    // メインカメラの確定値（投影の差し替え・非有限値ガードの後）。MakeMainViewDesc が詰める。
    DirectX::XMFLOAT4X4 camView{};
    DirectX::XMFLOAT4X4 camProj{};
    DirectX::XMFLOAT3   camPos{};
    f32  camNear  = 0.1f;
    f32  camFar   = 1000.0f;
    bool camOrtho = false;
    bool rtAoActive = false;      // TLAS が建ち RT-AO が有効（RT 影は m_rtShadowActiveThisFrame）
    bool ddgiTlasOk = false;      // DDGI 用に TLAS を持ち越せるか
    D3D12_GPU_VIRTUAL_ADDRESS ddgiTlas = 0, ddgiGeoInfo = 0;

    // ---- メインビューが決めて後段（オーバーレイ / ImGui / 送信）へ渡す ----
    ID3D12Resource*             backBuffer = nullptr;
    D3D12_CPU_DESCRIPTOR_HANDLE rtv{};
    FrameConstants              mainConstants{};   // メインビューの b1（カメラプレビューが流用する）
    // W2-C1（RQ-C1）: EditorOverlay のステージへ渡す主ビューの値。主ビューを描いたフレームだけ mainViewValid=true。
    //   mainView はジッタなしの ViewDesc のコピー（Render() の一時オブジェクトの寿命を超えて持つため）。深度は出口で DEPTH_WRITE に戻っている。
    ViewDesc                    mainView{};
    bool                        mainViewValid = false;
    ID3D12Resource*             mainDepth = nullptr;
    u32                         mainDepthSrvIndex = 0xFFFFFFFFu;
};

// RenderView → RenderPostChain へ渡す値（ポスト一式が読む RenderView のローカル変数だけ）。
struct Application::PostChainInputs
{
    ID3D12GraphicsCommandList* cmd = nullptr;
    const ViewDesc* view = nullptr;   // W05-25: ステージフックの ctx 用（主ビューの ViewDesc）
    u32 frameIndex = 0;
    f32 totalTime  = 0.0f;
    u32 vpLeft = 0, vpTop = 0, vpW = 0, vpH = 0;   // 出力矩形（バックバッファ上）
    u32 rW = 0, rH = 0;                              // レンダー解像度
    DirectX::XMFLOAT4X4 camVP{}, camView{}, camProj{};   // ジッタなし・非転置
    DirectX::XMFLOAT3   viewPos{};
    bool viewOrtho  = false;
    bool isGameView = false;
    RenderTarget*   sceneRT       = nullptr;
    ID3D12Resource* depthRes      = nullptr;
    u32             depthSrvIndex = 0xFFFFFFFFu;
    TrackedState*   depthState    = nullptr;
    bool taaActive            = false;
    bool taaResolveActive     = false;
    bool suppressGodRays      = false;   // W2-C7（godRaysAuto）: V2 のフォグが動いたフレームは画面空間のゴッドレイを走らせない
    bool dlssResolveActive    = false;   // TAA の解決の代わりに DLSS（出力はポスト解像度 m_postW x m_postH）
    bool velocityPrepass      = false;
    bool particleDistortDrawn = false;
    u32  hiZSrvIndex          = 0xFFFFFFFFu;   // W05-25: Hi-Z が作られたフレームだけ有効（ステージ ctx 用）
};

} // namespace dx12e
