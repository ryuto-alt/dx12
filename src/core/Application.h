#pragma once
#include "renderer/vg/VgGpuTypes.h"   // 影: vg::VgInstanceInput（m_vgShadowInst）

#include "Types.h"
#include "Window.h"
#include "GameClock.h"
#include "resource/TextureLoader.h"   // SceneAssetRef の TextureUsage

#include <memory>
#include <vector>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <chrono>
#include <filesystem>
#include <wrl/client.h>
#include <directx/d3d12.h>
#include <DirectXMath.h>
#include <entt/entt.hpp>
#include <array>
#include <thread>
#include <future>
#include <atomic>
#include <mutex>
#include <functional>
#include "ecs/components/Brain.h"
#include "ecs/components/CameraComponent.h"
#include "ecs/components/CameraRenderTarget.h"
#include "ecs/components/FoliageLayer.h"
#include "ecs/components/GridPlane.h"
#include "ecs/components/InstanceGroupComp.h"
#include "ecs/components/Lights.h"
#include "ecs/components/MeshRenderer.h"
#include "ecs/components/ParticleEmitter.h"
#include "ecs/components/ReflectionProbe.h"
#include "ecs/components/RigidBody.h"
#include "ecs/components/Sprite2D.h"
#include "ecs/components/SpriteAnimator.h"
#include "ecs/components/Terrain.h"
#include "ecs/components/Transform.h"
#include "ecs/components/Trigger.h"
#include "ecs/components/UIButton.h"
#include "ecs/components/UICanvas.h"
#include "ecs/components/UIImage.h"
#include "ecs/components/UIRect.h"
#include "ecs/components/UIText.h"
#include "ecs/components/VirtualGeometry.h"
#include "ecs/components/WaterBody.h"
#include "renderer/ShadingExt.h"
#include "project/Project.h"
#include "project/GitStatusService.h"   // GitResult / GitSnapshot（git の状態取得は専用ワーカー）
#include "editor/EditorIcons.h"
#include "engine/core/EventBus.h"   // ヘッダオンリー、GPU 非依存。entt の後に置く
#include "core/mcp/McpDeferred.h"   // MCP 遅延応答の相関情報（値メンバで持つので完全型が要る）
#include "core/mcp/McpMeta.h"       // MCP マニフェストのメタ情報（McpMethodEntry が値で持つ。依存ゼロ）
#include "core/mcp/McpUndoTrack.h"  // MCP の編集の値スナップショット（値メンバで持つので完全型が要る）
#include "core/CpuScope.h"          // CpuScope / CpuScopeTimer（エディタとも共有するので独立ヘッダ）
#include "core/PlaySession.h"       // Play 1 回ぶんの記録（値メンバで持つので完全型が要る）
#include "core/DebugDrawQueue.h"    // D5: Lua debug.* の線・文字の受け皿（値メンバで持つので完全型が要る）
#include "engine/input/ActionMap.h"  // キーリバインド（値メンバで持つので完全型が要る）
#include "hardware/HwConfig.h"       // ReinitHardware の引数（nlohmann を出さない軽いヘッダ）
#include "renderer/DrawItem.h"      // 描画リストの要素（エディタのピッキングも読むので独立ヘッダ）
#include "renderer/IblSetCache.h"   // IBL セットの LRU（値で持つ。D3D 非依存の軽量ヘッダ）
#include "renderer/LightBudget.h"             // 効かないライトの判定 / 上限超過警告の 1 回だけ制御
#include "renderer/ClusteredLightCulling.h"  // LightGPU を値で持つので完全型が要る（軽量ヘッダ）
#include "renderer/DecalSystem.h"            // DecalGPU を値で持つので同上
#include "renderer/LightCookieSystem.h"     // スポットのクッキー / IES（unique_ptr のデストラクタに完全型が要る）
#include "core/ApplicationGpuInstance.h"     // GPU 駆動のインスタンス群の状態（GpuInstState を値で持つので完全型が要る）
#include "core/loading/SceneLoadPipeline.h"  // シーン読み込みの状態機械 S0〜S6（値メンバで持つので完全型が要る）
#include "core/loading/LoadingOverlay.h"     // ロード演出（専用スレッドの重ね窓。値メンバ）

// Forward declarations for graphics module
namespace dx12e
{
    class GraphicsDevice;
    class CommandQueue;
    class SwapChain;
    class FrameResources;
    class DescriptorHeap;
    class RootSignature;
    class PipelineState;
    class CommandList;
    class RenderTarget;
    struct SplitScreenState;   // core/SplitScreen.h（画面分割の要求 + 区画 2..N の GPU 資源）
    class GpuTimer;
    class ScreenShaderPass;
    class PostProcess;
    class BloomPass;
    class AutoExposurePass;
    class LinearCapturePass;   // Q2: 線形 HDR スクリーンショットの読み出し
    class GodRaysPass;
    class LensFlarePass;
    class DofPass;
    class MotionBlurPass;
    class LocalExposurePass;
    class SSAOPass;
    class ContactShadowPass;
    class HiZPass;
    class OcclusionCullPass;
    struct CachedModel;   // resource/ResourceManager.h（RebindModelEntities）
    namespace vg { class VirtualGeometrySystem; }   // renderer/vg/VirtualGeometrySystem.h（仮想ジオメトリ P2）
    namespace foliage { class FoliageSystem; }      // renderer/foliage/FoliageSystem.h（植生 F1）
    class ReflectionProbeSystem;   // renderer/ReflectionProbeSystem.h（反射プローブ）
    class CameraRenderTargetPool;  // renderer/CameraRenderTargets.h（カメラのレンダーターゲット rt:<name>）
    namespace water { class WaterRenderer; struct WaterStats; }   // renderer/water/WaterRenderer.h（水面 W1）
    class TaaPass;
    class UpscalerPass;
    class RenderDebugPass;
    enum class RenderDebugMode : u32;   // renderer/RenderDebugPass.h（前方宣言可能な scoped enum）
    class ScreenSpaceGiPass;
    class RaytracingScene;
    class RtScreenPass;
    class RtReflectionPass;
    class SkinningCompute;
    class DdgiVolume;
    struct PtHost;   // DXR パストレーサー(リファレンスレンダー)の糊(core/PathTracerHost.h)
    struct AtmoHost; // 物理ベース大気 A1 の Application 側の状態(core/AtmosphereHost.h)
    struct TrackedState;   // renderer/RenderPass.h
    struct RenderPassContext;   // renderer/RenderPass.h
    class VolumetricFogPass;
    class DecalSystem;
    class ParticleSystem;
    class GpuParticleSystem;
    class SpriteRenderer;
    class SceneTransition;
    class IBLBaker;
    class SkyboxRenderer;
    class Texture;
    class SceneFlow;
    class ConstantBuffer;
    class Camera;
    class ResourceManager;
    class InputSystem;
    class ImGuiManager;
    class UiTestHarness;
    class Scene;
    class SkinningBuffer;
    class ScriptEngine;
    class McpBridge;
    class UISystem;
    class UiAnimRuntime;
    class AudioSystem;
    class PhysicsSystem;
    class NetworkSystem;
    namespace ai { class AiSystem; }
    namespace hw { class HardwareSystem; class HwToolchain; }   // hardware/HardwareSystem.h（Arduino / ESP32 連携。docs/HARDWARE.md）
    class PhysicsDebugRenderer;
    class EditorIconRenderer;
    class EditorContext;
    class EditorLayer;
    class ModelThumbnailRenderer;
    class VfxEditorPanel;
    class TransitionPreviewPanel;
    class UiEditorPanel;
    class AnimationEditorPanel;
    class SpriteSheetEditorPanel;
    class NetworkPanel;
    class ShaderManager;
    class AssetPrewarmer;
    class MaterialAssetManager;
    class GraphMaterialSystem;
    class TerrainLayerSetManager;
    class MaterialEditorPanel;
    class MaterialLibraryPanel;
    struct Material;
    class PerceptionPass;      // renderer/PerceptionPass.h（知覚層の ID パス。dx12_perceive の要求時だけ作る）
    struct ViewDesc;           // renderer/ViewDesc.h（1 ビューの記述。Application::RenderView が受け取る）
    struct McpPerceiveJob;     // core/mcp/McpPerceive.h（dx12_perceive 1 回ぶんの状態）
    namespace seqhost { class SequencerHost; }   // core/SequencerHost.h（シーケンサー S1b: .dxseq の再生・エディタの非破壊スクラブ）
}

namespace dx12e
{

// W05-01b: 不透明なポインタ（定義と削除関数は別 TU。Application.cpp は完全型を必要としない）
class FeatureRegistry;   struct FeatureRegistryDeleter  { void operator()(FeatureRegistry*) const; };    // 定義は renderer/RenderStageHooks.cpp
struct RenderBackendExt; struct RenderBackendExtDeleter { void operator()(RenderBackendExt*) const; };   // 定義は graphics/RenderBackendExt.cpp

// R4: サブシステム（状態 struct の束）。定義は core/sub/SubsystemSet.h（SubsystemSet.cpp だけが include する）。
//   使う TU は core/sub/XxxState.h だけを include して `Sub<XxxState>()` を呼ぶ。登録表は core/sub/Subsystems.inc
struct SubsystemSet; struct SubsystemSetDeleter { void operator()(SubsystemSet*) const noexcept; };   // 定義は core/sub/SubsystemSet.cpp
std::unique_ptr<SubsystemSet, SubsystemSetDeleter> MakeSubsystemSet();                                   // 同上
#define SUBSYSTEM(Name, StateType, Header) struct StateType;
#include "core/sub/Subsystems.inc"
#undef SUBSYSTEM

// ★実装は 1 ファイルではない。18k 行のゴッドファイルだったのをテーマ別 TU へ分割してある
//   （クラス定義はこのヘッダのまま・メンバ定義を移しただけ。全体像は ApplicationInternal.h）:
//     Application.cpp          ctor / Initialize / Run / Update / Shutdown
//     ApplicationPipeline.cpp  PSO 再生成 / レンダー解像度 / PSO・SRV キャッシュ
//     ApplicationRender.cpp    Render() と描画の下請け
//     ApplicationScene.cpp     シーンロード / Play⇔Editor 遷移 / 永続化 / スカイボックス
//     ApplicationProject.cpp   プロジェクト / バージョン管理 / ゲームビルド
//     mcp/ApplicationMcp*.cpp  MCP ディスパッチ表（テーマ別 8 ファイル）
//   分割の目的は「別々の機能を別々の担当が同時に触れること」。実装は該当テーマの
//   ファイルへ足すこと。**このヘッダへメンバを足すと全 TU が再コンパイル対象になる**
//   （build/release の ninja 依存 DB はヘッダ変更を取りこぼすので、その際は --clean-first）。
// シーン先読みが温める 1 参照。テクスチャは (srgb, usage) までキーに入るので、
// パスだけでは実ロード経路のキャッシュキーと一致せず、先読みが空振りする。
struct SceneAssetRef
{
    std::string  path;                                  // assets 相対
    bool         isTexture = true;                      // false = モデル
    bool         srgb      = true;                      // 法線/ORM は false
    TextureUsage usage     = TextureUsage::BaseColor;   // 圧縮形式が変わる
};

// シーンの「準備」の結果（実体化より前に、読めること・解釈できることを確かめた証）。形式に依らない
// （JSON と クック済み .unoscene。先頭の magic で判別）。
struct PreparedScene
{
    bool                       valid  = false;
    std::string                format;           // "json" / "unoscene"
    size_t                     bytes  = 0;       // 元ファイルの大きさ
    std::vector<SceneAssetRef> refs;             // 同じ読みで集めた参照アセット
    // 解釈（UNOS は復号）済みのシーンの木。S4 へ渡すために保持する（同じファイルをもう一度読まない・復号しない）。
    // 分割保存のセルの統合・v2 の展開は S4 側（SceneSerializer）が行うので、ここは「読んで解釈できた」時点の木。
    std::shared_ptr<nlohmann::json> root;
};

class Application
{
    friend struct PtHost;  // パストレーサーのスナップショットが描画リスト / SRV / カメラを読む
    friend struct AppAccess;   // レーンごとの関数は core/AppAccess.h のレーンのブロックに static で宣言する
public:
    Application();
    ~Application();

    Application(const Application&) = delete;
    Application& operator=(const Application&) = delete;

    void Initialize(HINSTANCE hInstance, int nCmdShow, bool gameMode = false,
                    const ProjectInfo* projectInfo = nullptr, bool buildMode = false);
    void Run();
    void Shutdown();

    // マルチプレイ テストクライアント起動用(フェーズ⑨、--net-client CLI 引数)。
    // Initialize() より前に呼ぶこと。"ip:port" 形式。空なら何もしない(通常起動)。
    // Initialize 内でゲームモードの自動 Play に載せて net:join 相当を実行する。
    void SetNetTestClientJoin(const std::string& ipPort) { m_pendingNetClientJoin = ipPort; }
    // --project <dir>。ランチャーを飛ばしてこのプロジェクトを直接開く。--net-client 併用時は
    // 開いた後に自動Play=Join、単独指定なら開くだけ。Initialize() より前に呼ぶこと。
    void SetNetTestProject(const std::string& dir) { m_pendingNetClientProject = dir; }

    // ── ヘッドレス実行（--headless）。Initialize より前に呼ぶ ──
    //
    // なぜ要るか（2026-09-10 にユーザーと合意）:
    //   これまで「GUI エディタ 1 個・MCP クライアント 1 本」が全部の入口だった。そのせいで
    //   ①人が遊んでいる最中にエディタが前へ出て邪魔をする ②ビルドのたびにエディタを落とす
    //   ③CI でシーンを 1 つも検証できない ④エージェントを 2 人並べられない、が全部起きていた。
    //   窓を出さずに MCP だけ開ける口を作ると、配置検査もテストプレイも「機械が必ず回す」側へ移せる。
    //
    // ★窓は作るが Show しない（隠し窓）。D3D12 のスワップチェーンは可視性を要求しないので、
    //   描画・物理・Lua・スクショまで全部そのまま動く。窓ごと作らない設計にすると
    //   スワップチェーンと ImGui のバックエンドを二重化することになり割に合わない。
    void SetHeadless(bool on) { m_headless = on; }
    bool IsHeadless() const   { return m_headless; }
    // ★--headless は既定で**ディスクへ書かない**（MCP の自動保存を止める）。
    //   CI がシーンを検証しただけでプロジェクトが書き換わるのは事故でしかない。
    //   実際 navmesh_build は編集扱いなので、検証を回すだけで自動保存が走ってシーンが
    //   書き直されていた。書きたいとき（背景でエージェントに作らせる等）だけ明示的に許す。
    void SetHeadlessAllowSave(bool on) { m_headlessAllowSave = on; }
    // MCP の待受ポートを固定する（0 = 既定の 8787 から順に探す）。
    // ★明示指定したときは dx12_mcp.port を書かない。複数インスタンスが同じファイルを
    //   奪い合って「どのエンジンに繋がるか分からない」状態になるのを防ぐため。
    void SetMcpPort(int port) { m_mcpPortRequest = port; }
    // 起動直後に開くシーン（assets 相対）。--project と併用する。
    void SetStartupScene(const std::string& rel) { m_startupScene = rel; }

    // ===== 仮想入力モード / --background（AI が人の PC 操作を奪わずにエディタを触る）=====
    // Initialize より前に呼ぶ。詳細は input/VirtualInput.h / core/BackgroundMode.h / docs/MCP.md。
    //   SetVirtualInput(true)  … --virtual-input。実マウス/実キーボードを ImGui に渡さず、
    //                            OS のカーソル/フォーカスに触れない。MCP の dx12_imgui_* だけが UI を操作する。
    //   SetBackground(opt)     … --background[=offscreen|minimized|noactivate|hidden]。窓を前面に出さない静かな起動。
    //                            仮想入力モードを含意する。
    void SetVirtualInput(bool on) { m_virtualInputRequested = on; }
    // --show-whats-new[=<前回の版>]: 「更新内容」画面を自動化モード（--background 等）でも出す検証用。from 空 = 直前のリリースから。
    void SetWhatsNewForce(const std::string& from) { m_whatsNewForceReq = true; m_whatsNewForceFrom = from; }
    void SetBackground(const BackgroundOptions& opt)
    {
        m_bgOptions = opt;
        if (opt.Active()) m_virtualInputRequested = true;
    }
    bool IsBackground() const { return m_bgOptions.Active(); }

    // ImGuiTestEngine による UI 自動テスト(--ui-tests)。Initialize より前に呼ぶ。
    // runAll=true なら起動後に全テストを走らせ、完了したら終了する(終了コード=UiTestExitCode)。
    // deepOnly=true なら超詳細診断だけを走らせる(--ui-tests-deep。UI 操作をほぼ伴わない)。
    void EnableUiTests(bool runAll, int speedMode, bool deepOnly = false)
    { m_uiTestsRequested = true; m_uiTestsRunAll = runAll; m_uiTestsSpeed = speedMode;
      m_uiTestsDeepOnly = deepOnly; }
    int  UiTestExitCode() const { return m_uiTestExitCode; }

    // ===== 表示倍率（DPI。core/DpiScale.h / editor/EditorTheme.h の theme::Px）=====
    // エディタの UI 倍率（1.0 = 100%）。OS の表示倍率、--dpi-scale があればそれ。ゲームモードは 1.0。
    float GetUiScale() const;
    // 検証 / UI 自動テスト用: 実行中に倍率を上書きする（0 以下で OS の倍率へ戻す）。--background の窓は
    // 論理 1920x1080 × 倍率 の物理サイズへ作り直され、次のフレームで UI のスタイル/フォントが切り替わる。
    // ★どのスレッドから呼んでもよい（UI テストのコルーチンは別スレッド）。窓の操作はメインスレッドのフレーム先頭で行う。
    void  SetUiScaleOverride(float scale);
    // 窓のクライアント矩形（物理 px）。
    u32   GetClientWidthPx() const;
    u32   GetClientHeightPx() const;

    // ヘッドレスでゲームをビルド（--build CLI 用）。開始シーンは title.json があればそれ。
    // 成否を返す（CLI の終了コード / GUI の完了表示に使う）。
    // projectRoot: --build <dir> で指定されたプロジェクト(空可)。build_settings.json を読む
    bool BuildGameStandalone(const std::string& projectRoot = std::string());

    enum class EngineMode { Editor, Playing };

    // ===== エンジン診断(UI 自動テスト)用フック。通常のコードからは使わない =====
    // メニュー経由の操作は「シーンを開く」等が Win32 のモーダルダイアログを開き、
    // 自動テストがそこで永久に固まる。テストからはこれらで状態を直接動かす。
    EditorContext* GetEditorContext()  { return m_editorCtx.get(); }
    EditorIconRenderer* GetEditorIconRenderer() { return m_editorIconRenderer.get(); }   // 回帰テスト用（視錐台の数など）
    // ゲーム内 UI。UI 自動テストが合成ポインタを流し込み、WantsNav() を読むのに使う
    //（ゲーム UI の入力は Play 中しか走らないので、テストは Play へ入ってから触ること）。
    UISystem*      GetUiSystem()       { return m_uiSystem.get(); }
    EngineMode     GetEngineMode() const { return m_engineMode; }
    // 次のフレーム境界で Play/Stop する。m_pendingMode を直接書くと同フレームの
    // EditorLayer::Render に Editor へ上書きされるため、Update 冒頭で消費する要求として積む。
    void           RequestMode(EngineMode m) { m_diagModeRequest = (m == EngineMode::Playing) ? 2 : 1; }
    // 検査でシーンを汚さないための退避/復元。戻り値は退避先パス(空なら失敗)。
    std::string    SaveSceneSnapshot();
    void           RequestSceneRestore(const std::string& path);

    // ===== 超詳細診断用フック =====
    // シーンが参照しているアセットを走査するために registry が要る（DeepDiag::SceneAssets）。
    Scene*         GetScene() { return m_scene.get(); }
    // 物理系への読み取りアクセス（UI テスト / 診断用。所有権は Application）。
    PhysicsSystem* GetPhysicsSystem() const { return m_physicsSystem.get(); }
    ai::AiSystem*  GetAiSystem() const { return m_aiSystem.get(); }

    // 表示パイプラインのフォーマット構成。ガンマ二重適用の検出用（DeepDiag::Gamma）。
    // DXGI_FORMAT を u32 で渡すのは、この診断を将来ヘッドレス側から呼んでも
    // d3d12 ヘッダを引きずらないようにするため。
    struct DiagRenderInfo
    {
        u32   backBufferFormat = 0;
        u32   sceneColorFormat = 0;
        u32   depthFormat      = 0;
        int   tonemapper       = 0;
        bool  postEnabled      = true;
        bool  exposureOn       = false;
        float exposure         = 1.0f;
    };
    DiagRenderInfo GetDiagRenderInfo() const;

    // 「シーンビューが真っ暗／カメラが何も映さない」を機械的に切り分けるための状態一式。
    // DeepDiag::RenderHealth が読む。d3d12 の型を漏らさないよう全部 u32/bool/float。
    struct DiagRenderHealth
    {
        u32         renderDebugMode = 0;      // 0 以外 = デバッグ可視化が出しっぱなし
        std::string renderDebugName;
        u32         srvHeapCapacity = 0;      // 枯渇すると描画が例外で止まる（Application.cpp の Initialize 参照）
        u32         srvHeapFree     = 0;
        u32         renderW = 0, renderH = 0;    // レンダー解像度
        u32         viewportW = 0, viewportH = 0; // 画面上のシーン矩形（潰れると暗色だけ残る）
        bool        atLauncher = false;         // ランチャー表示中はシーン矩形が無くて当たり前
        bool        cameraOverridden = false;  // MCP がゲームカメラを握ったまま
        bool        cameraFinite     = true;
        float       cameraDistance   = 0.0f;   // 原点からの距離（極端だと全部カリングされる）
    };
    DiagRenderHealth GetDiagRenderHealth() const;

    // DXR（レイトレーシング）の状態一式。DeepDiagnostics の `dxr` 検査と
    // エディタの「レイトレーシング」窓が読む（計画09 §5.3）。
    struct DiagDxrInfo
    {
        bool supported      = false;   // 6 段ゲートを全部通り、パスが生きているか
        int  tier           = 0;       // D3D12_RAYTRACING_TIER の実値（0 = 非対応 / 10 / 11 / 12）
        int  shaderModel    = 0;       // D3D_SHADER_MODEL の実値（0x65 = SM 6.5）
        bool inlineRt       = false;   // Tier>=1.1 かつ SM>=6.5
        bool shadowEnabled  = false;
        bool aoEnabled      = false;
        bool shadowActive   = false;   // 直近フレームで RT サン影が実際に走ったか
        bool tlasReady      = false;
        u32  instances = 0, blasCount = 0;
        u32  skippedSkinned = 0, skippedTransparent = 0, droppedOverLimit = 0;
        u32  skippedAlphaTest = 0;   // アルファテスト(MASK)で除外した数。RT2 以降は TLAS に入れるので常に 0
        u32  alphaTestInstances = 0, alphaTestBlasCount = 0;   // RT2: TLAS に入った MASK のインスタンス数 / 非不透明 BLAS の個数
        // スキンド（計画09 Step 4 / compute スキニング）
        u32  skinnedInstances = 0, skinnedRebuilds = 0, skinnedStale = 0;
        u64  skinnedTriangles = 0;
        u64  blasBytes = 0, blasTriangles = 0, tlasBytes = 0, scratchBytes = 0, instanceDescBytes = 0;
    };
    DiagDxrInfo GetDiagDxrInfo() const;

    // Hi-Z オクルージョンカリングの状態。「ON にしたのに効いていない」「ON にしたせいで
    // 遅くなっている」を名指しするための材料。
    struct DiagOcclusionInfo
    {
        bool enabled  = false;   // settings.json / MCP のトグル
        bool ready    = false;   // ピラミッドと判定 PSO が揃っているか
        bool active   = false;   // 直近フレームで実際に走ったか（正射/2Dビューでは false）
        // ★これが false のとき ON にすると損をする。オクルージョンのためだけに深度プリパスが
        //   走り、その描画コールぶん CPU が増えるため（実測: city_blocks で 1068→1543）。
        bool prepassNeededAnyway = false;   // TAA/SSAO/コンタクトシャドウ/SSR/SSGI/DXR のどれかが有効か
        u32  pyramidW = 0, pyramidH = 0, pyramidMips = 0;
        u32  tested = 0, occluded = 0;      // GPU からの読み戻し（数フレーム遅れ）
        u32  predicatedDraws = 0;           // メインパスで述語を張って発行したドロー数
        u32  drawItems = 0, batches = 0;
    };
    DiagOcclusionInfo GetDiagOcclusionInfo() const;

    // 直近フレームの絵そのものを数値で受け取る。「配置したのに何も映らない」
    // 「ポスト処理が実は走っていない」をピクセルで確かめるため。
    struct DiagFrameStats
    {
        bool  valid    = false;
        u32   width    = 0;
        u32   height   = 0;
        float meanLuma = 0.0f;   // トーンマップ後 0..1 の平均輝度
        float nonBlack = 0.0f;   // 真っ黒でないピクセルの割合 0..1
        u64   hash     = 0;      // 絵が変わったかの比較用（値そのものに意味は無い）
    };
    // 次のフレーム境界で 1 枚読み戻す。ImGui のフレーム内から直接キャプチャすると
    // コマンドリストが二重に開くので、要求を積んで Run ループに拾わせる。
    void           RequestDiagnosticFrameStats() { m_diagFrameStatsRequest = true; }
    // 測れていれば valid=true を返し、状態をリセットする（未完了なら valid=false）。
    DiagFrameStats TakeDiagnosticFrameStats();

    // 今フレームの描画リスト（読み取り専用）。BuildDrawList() は Render() の先頭で走り、
    // エディタ UI（EditorLayer::Render）は同じ Render() の後半で走るので、エディタから
    // 見た時点で構築済み・有効。エディタの精密ピッキングがブロードフェーズ候補として借り、
    // ワールド行列と球（center/radius）を再計算せずに済ませる。
    // Grid / メッシュ無し / park済み(scale≈0) / Pfx* の除外もリスト構築時に済んでいる。
    const std::vector<DrawItem>& GetDrawItems() const { return m_drawItems; }
    const PlaySession&           GetPlaySession() const { return m_playSession; }

private:
    // R4: サブシステムの状態への入り口（特殊化の宣言はクラスの後ろ、定義は core/sub/SubsystemSet.cpp）。
    //   private + friend（AppAccess / PtHost）。使う TU は core/sub/XxxState.h を include する。
    template <class T> T& Sub() noexcept;

    void Update();
    void Render();

    // [1b/P] 設定窓（ポストプロセス / Skybox / SSAO / SSR・SSGI / ボリュメトリックフォグ）。実装は ApplicationPostWindows.cpp。
    void RenderPostProcessWindows();
    void RenderSceneSettingsWindows();

    // ---- Render() の分割（実装はすべて ApplicationRender.cpp）----------------------
    // Render() は 1 フレームを次の順に並べるだけ。段の間で受け渡す値（コマンドリスト /
    // frameIndex / 表示矩形 / レンダー解像度 / ジッタ / ライト / TLAS 等）は RenderFrameContext に
    // まとめる。中身を知るのは ApplicationRender.cpp だけなので、ここでは前方宣言に留める
    // （＝sizeof(Application) は変わらない）。
    //   BeginRenderFrame             フェンス待ち / コマンドリスト / GPU 計測の開始 / ホットリロード監視
    //   ProcessFrameBoundaryCommands MCP・エディタの遅延コマンドの消化（★必ず Render のトップレベルから無条件に）
    //   PrepareFrame                 ボーン / 解像度 / カメラ投影 / ライト / ジッタ / 描画リスト / TLAS
    //   RenderView                   1 ビュー（影 → … → ポスト → 出力先）。メインカメラは
    //                                MakeMainViewDesc の ViewDesc で呼ぶ（renderer/ViewDesc.h）
    //   RenderViewportOverlays       エディタアイコン / 2D スプライト / プレビュー類 / 最終画の撮影
    //   RenderImGuiFrame             ImGui（エディタ UI / ゲーム内 UI）とトランジション
    //   SubmitFrame                  送信 / Present / 遅延解放 / 性能記録
    struct RenderFrameContext;
    struct FrameConstants;      // b1（shaders/forward/Lighting.hlsli の PerFrameConstants と同じ並び）
    void BeginRenderFrame(RenderFrameContext& frame);
    void ProcessFrameBoundaryCommands(ID3D12GraphicsCommandList* nativeCmdList);
    void PrepareFrame(RenderFrameContext& frame);
    ViewDesc MakeMainViewDesc(const RenderFrameContext& frame) const;
    void RenderView(const ViewDesc& view, RenderFrameContext& frame);
    // ---- 画面分割（Lua: scene:setSplitScreen / setSplitView）。実装は ApplicationPipeline.cpp（資源/矩形）と ApplicationRender.cpp（RenderSplitViews） ----
    // 区画 1 = メインカメラ（フルポスト）、区画 2..N = 追加ビュー（トーンマップだけ・バックバッファの区画へ直接）。
    bool SplitScreenActive() const;                       // n>=2 かつゲームの絵 かつ オフスクリーン撮影中でない
    u32  SplitScreenCount() const;                        // 有効な区画数（無効なら 0）
    void GetMainViewRect(u32& x, u32& y, u32& w, u32& h) const;   // メインカメラの出力矩形（分割中は区画 1。それ以外は GetDisplayViewport）
    void EnsureSplitResources();                          // 区画 2..N の RT/深度を表示矩形に合わせる（★Run ループのフレーム外・WaitIdle 込み）
    void RenderSplitViews(RenderFrameContext& frame);     // 主ビューの後・オーバーレイの前に区画 2..N を描く
    // ---- カメラのレンダーターゲット（CameraRenderTarget。材質のテクスチャ "rt:<name>" で貼る）。実装は ApplicationCameraRt.cpp ----
    // 資源の作成 / 作り直し / 解放は SyncCameraRenderTargets だけ（★Run ループのフレーム外。必要なときだけ WaitIdle）。
    // 描くのは主ビュー / 画面分割の後（RenderCameraRenderTargets）。主ビューが読むのは前フレームまでの絵（1 フレーム遅れ）。
    void SyncCameraRenderTargets();
    void RenderCameraRenderTargets(RenderFrameContext& frame);
    std::unique_ptr<CameraRenderTargetPool> m_camRt;
    std::string m_camRtWriting;     // いま描いている RT の名前（その RT を参照する材質は黒に差し替える＝自己参照で落ちない）
    u64  m_camRtFrameNo = 0;        // 描画フレームの通し番号（RT の lastRenderedFrame 用）
    int  m_camRtSceneGen = -1;      // 直近の Sync で見たシーン世代（変わったら RT を全部解放する）
    // RenderView の下請け（主ビューだけが呼ぶ「フレームで 1 回」の仕事）
    void FillSceneFrameConstants(FrameConstants& fc, const RenderFrameContext& frame);
    void CollectLightsAndDecals(FrameConstants& fc);
    struct PostChainInputs;
    void RenderPostChain(const PostChainInputs& in, ID3D12Resource*& outBackBuffer,
                         D3D12_CPU_DESCRIPTOR_HANDLE& outRtv);
    void RenderViewportOverlays(RenderFrameContext& frame);
    // シーン読み込み中（S1〜S5）の覆いの 1 フレーム: シーンは描かずバックバッファを黒で塗り、ImGui（既存のローディング UI）だけ重ねる。
    void RenderCoverFrame(RenderFrameContext& frame);
    void RenderImGuiFrame(RenderFrameContext& frame);
    void SubmitFrame(RenderFrameContext& frame);

    // MCP ブリッジから来た 1 行(JSON リクエスト)を処理して応答 JSON 行を返す。
    // メインスレッドで呼ばれるので m_scene / m_scriptEngine を直接触ってよい。
    // 戻り値が空文字列なら「遅延応答」(フレーム境界で結果確定後に SendToClient で送る)。
    // client は遅延応答を送り返すための McpBridge クライアントトークン。
    std::string HandleMcpCommand(uint64_t client, const std::string& line);

    // ---- MCP ディスパッチ表（method 名 → ハンドラ）----------------------------
    // ★#30 / N37 / N43 の根治。以前は HandleMcpCommand の中に `else if (method == "...")` が
    //   118 本並んでいて、MSVC の C1061（ブロックの入れ子が深すぎます）上限に張り付いていた。
    //   表引きにしたので **method を何本足しても入れ子は 1 段も深くならない**。
    //   新しい method は src/core/mcp/ApplicationMcp*.cpp（テーマ別に分割済み）の
    //   Register***McpMethods() のどれかへ 1 本足すだけ。
    //
    // ハンドラの引数名は旧 else-if チェーンのローカル変数と同じにしてある
    //   （params / resp / method / deferred / isDeferred / busyPlaying）。
    //   おかげで 118 本の本文を 1 行も書き換えずに移設できた。DX12E_MCP_HANDLER が定型を包む。
    using McpHandler = std::function<void(const nlohmann::json& params,
                                          nlohmann::json&       resp,
                                          const std::string&    method,
                                          McpDeferred&          deferred,
                                          bool&                 isDeferred,
                                          bool                  busyPlaying)>;
    struct McpMethodEntry
    {
        // 受け付ける params のキー表 "key:type,key:type,..."（type は bool/int/number/string/vec3/object/any）。
        // dx12_describe_mcp_params がそのまま返す。**本文で読むキーと一致させること。**
        const char* paramSpec = "";
        McpHandler  fn;
        // マニフェスト用のメタ情報（core/mcp/McpMeta.h）。EnsureMcpMethodTable の最後に
        // ApplyMcpManifest() が全 method へ流し込む（データ表 or paramSpec からの自動導出）。
        // meta を McpDefine へ直接渡した method は登録時から入っていて、params は中央検査される。
        McpMeta     meta;
        bool        hasMeta = false;
        bool        derived = false;   // データ表に無く paramSpec から導出した（ctest は 0 件を要求する）
    };
    // 名前は "a" か "a|b"（get/set を 1 本のハンドラで捌く場合。本文が method を見て分ける）。
    void McpDefine(const char* names, const char* paramSpec, McpHandler fn);
    // meta を直接渡す版（新規 method はこちら）。params の必須/型/列挙/範囲がハンドラの前に検査される。
    // paramSpec（describe_mcp_params 用）は meta.params から作る。
    void McpDefine(const char* names, McpMeta meta, McpHandler fn);
    void EnsureMcpMethodTable();          // 初回の MCP コマンドで 1 度だけ表を組む
    void ApplyMcpManifest();              // 既存 method へ meta を流し込み、ハッシュを 1 度だけ計算する
    void RegisterMcpManifestMethods();    // describe_mcp_manifest（mcp/ApplicationMcpManifest.cpp）
    // method 名の打ち間違いに近い候補（編集距離 + 別名 + 前方/部分一致。最大 5 件）。
    std::vector<std::string> SuggestMcpMethodNames(const std::string& method) const;
    void RegisterMcpEntityMethods();      // エンティティ / コンポーネント / シーン入出力
    void RegisterMcpEditorMethods();      // エディタ操作（設定 / Play / 入力 / スクショ / 計測）
    void RegisterMcpRenderMethods();      // 描画設定（ポスト / SSAO / SSR / SSGI / TAA / フォグ / PCSS / DXR）
    void RegisterMcpToolingMethods();     // ビルド検証 / Lua / テクスチャ / アニメ / マルチプレイ
    void RegisterMcpAssetMethods();       // カメラ / 空間クエリ / アセット入出力 / ピッキング
    // dx12_reload_assets の実処理（フレーム境界で 1 度だけ呼ぶ。cmdList が要る）。
    void ProcessMcpAssetReloads(ID3D12GraphicsCommandList* cmdList);
    // 仮想ジオメトリの自動 cook（resource/VgAutoCook）: cook が終わったモデルのキャッシュを作り直し、MeshRenderer を張り替える
    void ProcessVgAutoSwaps(ID3D12GraphicsCommandList* cmdList);
    // ModelKey（ResourceManager::NormalizeModelKey）→ 新しい CachedModel で、今シーンの MeshRenderer を張り替える（張り替えた数）
    int RebindModelEntities(const std::unordered_map<std::string, const CachedModel*>& byKey);
    void RegisterMcpTerrainMethods();     // 地形 / スカルプト
    void RegisterMcpLightingMethods();    // ライティング / 診断
    void RegisterMcpNavMethods();         // ナビメッシュ（生成 / 設定 / 経路 / レイ / 可視化）
    void RegisterMcpGitMethods();         // Git / GitHub（状態 / ブランチ / マージ / コミット / プッシュ）
    void RegisterMcpValidateMethods();    // 配置検査（埋まり / ちらつき / 二重 / 当たり無し）
    void RegisterMcpPerceiveMethods();    // 知覚層（dx12_perceive: プレイヤーの目から見た事実を数値で）
    void RegisterMcpUndoMethods();        // Undo / Redo / トランザクション（mcp/ApplicationMcpUndo.cpp）
    void RegisterMcpImGuiMethods();       // 仮想入力モード（imgui_virtual_input / pointer / key / find / screenshot）
    // 仮想入力モードの切り替え（メインスレッド）。フラグ・ImGui・InputSystem を一括で整える。
    void ApplyVirtualInputMode(bool on);
    nlohmann::json McpVirtualInputState() const;   // モード / ポインタ / キュー / ウィンドウ状態（OS の値は読むだけ）
    void McpRequireVirtualInput() const;           // OFF なら「先に enable:true」を返して弾く
    // 毎フレーム（Render() の後）呼ぶ。仮想入力の遅延応答（キューが流れ切った後に返す）を処理する。
    void ServiceMcpVirtualInput();
    // dx12_imgui_pointer / key の完了待ち。reply は targetPump フレーム目が流れ切って settle フレーム後に返す。
    struct McpVInputWait
    {
        McpDeferred    reply;
        uint64_t       targetPump = 0;   // vinput::Global().Pumped() がこの値以上で入力は全部適用済み
        int            settle = 2;       // その後、ImGui が反応するまで待つフレーム数
        nlohmann::json info;             // 応答に載せる（積んだ内容）
    };
    std::vector<McpVInputWait> m_mcpVInputWaits;
    // undo / redo / transaction_commit / transaction_rollback の実処理。フレーム境界で 1 度だけ呼ぶ
    // （削除の取り消しはモデルの再読み込みを伴うので cmdList が要る。生成・削除の遅延処理より後に置く）。
    void ProcessMcpUndoRequests(ID3D12GraphicsCommandList* cmdList);
    // 開いているトランザクションを確定扱いで閉じる（Play / シーン切り替え / 人の Ctrl+Z の直前）。
    void McpUndoAutoClose(const char* reason);
    // ハンドラが「書き換える前に触るコンポーネントを申告する」口。McpUndo().Track<T>(e)。
    McpUndoTracker& McpUndo() { return m_mcpUndoTrack; }
    void RegisterMcpAudioMethods();       // 音の観測（audio_state: バス・メーター・ボイス・リバーブ）
    void RegisterMcpAiMethods();          // ゲーム AI の観測（brain_state: 黒板 / 知覚 / 得点の内訳 / 移動）
    void RegisterMcpPathTracerMethods();  // DXR パストレーサー（render_reference / _status / _cancel）
    void RegisterMcpSequenceMethods();    // シーケンサー（sequence_list / load / save / get / eval / scrub / play / stop / apply_op）
    void RegisterMcpMatGraphMethods();    // マテリアルグラフ G2b（material_graph_get / edit / validate / compile / graphize / set_param）
    void RegisterMcpLaneAMethods();       // mcp/ApplicationMcpLaneA.cpp（L1 / A）
    void RegisterMcpLaneBMethods();       // mcp/ApplicationMcpLaneB.cpp（L2 / BD）
    void RegisterMcpLaneCMethods();       // mcp/ApplicationMcpLaneC.cpp（L3 / C）
    void RegisterMcpLaneDMethods();       // mcp/ApplicationMcpLaneD.cpp（予備）
    void RegisterMcpPlaylogMethods();     // [dbg-recorder] mcp/ApplicationMcpPlaylog.cpp（playlog_current / bookmark / list / set_status）
    void RegisterMcpHardwareMethods();    // 物理ハードウェア（hw_list_ports / hw_status / hw_connect / hw_read / hw_write / hw_simulate / hw_calibrate / hw_flash ほか。mcp/ApplicationMcpHardware.cpp）
    void RegisterMcpEditorUiMethods();    // M7: エディタ操作の全面公開（editor_command_list / run / editor_state / editor_notify / editor_select。mcp/ApplicationMcpEditorUi.cpp）
    void ServiceMcpEditorUi();            // M7: editor_command_run の遅延応答（毎フレーム。ServiceMcpVirtualInput と同じ位置から呼ぶ）

    // ---- 配置検査（dx12_validate_layout / play・save の要約）----------------
    // AI が置いた物の「見れば分かるが AI は見ない」たぐいの破綻を数値で拾う。
    // 実装は mcp/ApplicationMcpValidate.cpp。設計の理由はそのファイル冒頭。
    struct LayoutIssue
    {
        std::string  kind;                     // BURIED / Z_FIGHT / DUPLICATE ...
        int          level  = 1;               // 2=error / 1=warning
        entt::entity entity = entt::null;
        entt::entity other  = entt::null;      // ペアで語る種類のときの相方
        std::string  text;                     // 日本語 1 行。次の一手まで書く
        bool         fixed  = false;           // この呼び出しで自動修正したか
    };
    struct LayoutReport
    {
        int checked = 0, errors = 0, warnings = 0, fixed = 0;
        std::vector<LayoutIssue> issues;
    };
    // fixMode: 0=検査のみ / 1=安全な修正だけ / 2=全部。tolerance は同一平面とみなす距離(m)。
    LayoutReport   RunLayoutValidation(int fixMode, float tolerance);
    // dx12_play の遅延応答へ持ち越す配置検査の要約（Play を撃った瞬間＝Editor で測る）。
    nlohmann::json m_mcpPlayLayout;
    // dx12_step_frames(deterministic:true) が固定 dt を掛けているか（完了時に必ず戻す）。
    bool m_mcpStepFixedDt = false;
    bool m_mcpStepHold = true;           // 決定論ステップの後に時間を止めるか（既定 true）
    bool m_detStepPrimed = false;       // 決定論ステップで粒子を初期化済み（実 dt で進むと false。分割ステップの連続性）
    int  m_mcpStepFramesRequested = 0;   // 応答に simulatedSec を載せるため
    // play / save_scene の返り値へ載せる要約（AI に必ず読ませるための仕掛け）。
    nlohmann::json McpLayoutSummary();
    // 直近フレームのシーン描画(m_sceneRT)を PNG に書き出す。成功=絶対パス / 失敗=空文字列+err。
    // MCP の screenshot 用。同期 readback(WaitIdle×2)＝低頻度のエディタ操作として割り切る。
    // outPath が空なら従来どおり CWD の mcp_screenshot.png（後方互換）。
    std::string CaptureSceneScreenshot(std::string& err, const std::string& outPath = std::string());

    // ---- screenshot_final（バックバッファ＝ポスト適用後の最終画を読む。§6 B5 の根治）------
    // ReadbackSceneBgra はポスト前の m_sceneRT を読むので、グレーディング / ブルーム /
    // ビネット / TAA 解決結果が一切写らない。ここはバックバッファのビューポート矩形を
    // 「ImGui を描く前に」コピーするので、エディタのパネルは写らず絵だけが撮れる。
    struct McpFinalShot
    {
        McpDeferred reply;              // client == 0 で非アクティブ
        std::string path;               // 出力先（空なら CWD/mcp_screenshot_final.png）
        bool        pending  = false;   // 次に描くフレームでコピーする
        bool        captured = false;   // コピー済み → Run ループが PNG 化して応答する
        bool        wantSceneRt = false;// true なら m_sceneRT を撮る（dx12_screenshot の決定論モード）
        bool        deterministic = false;   // 応答に載せる印
        // ★この 1 枚だけエディタのデバッグ描画（アイコン / 選択枠 / カメラ視錐台 /
        //   物理・ナビのワイヤ / 床グリッド）を止めて撮る（dx12_screenshot_final gizmos:false）。
        //   撮影が終われば m_mcpFinalShot ごと {} に戻るので後始末は要らない
        //   ＝「次の 1 枚では必ず元通り」が構造で保証される（render_debug の作法と同じ）。
        bool        hideGizmos = false;
        // true なら ImGui を描き終えた後（Present 直前）のバックバッファ全面を撮る
        // （dx12_imgui_screenshot。パネル / ギズモ / 仮想カーソルが写る。PrintWindow を使わない
        //  ので窓が背面・画面外・最小化でも撮れる）。false は従来どおり ImGui を描く前のビューポート矩形。
        bool        withImGui = false;
        u32         w = 0, h = 0;       // 撮った矩形（ビューポート）
        u32         rowPitch = 0;
        u64         bytes    = 0;       // readback バッファの実サイズ（Map の read range に使う。
                                        // pitch*h ではない＝最終行はパディングされないので超えると E_INVALIDARG）
        u32         format   = 0;       // DXGI_FORMAT（RGBA/BGRA の入れ替え判定用）
        Microsoft::WRL::ComPtr<ID3D12Resource> readback;
        // ---- Q2（校正）: 出力形式と任意解像度のオフスクリーン出力 ----
        // 既定（従来どおり）= PNG のみ・ビューポート矩形。撮影が終われば m_mcpFinalShot ごと {} に戻る
        // ＝オフスクリーン解像度も自動で元へ戻る（戻し忘れが構造的に起きない）。
        bool        wantPng = true;     // 表示色の 8bit PNG（従来の出力）
        bool        wantPfm = false;    // ポスト前の線形 float（PFM）
        bool        wantExr = false;    // 同（EXR。無圧縮 float32）
        u32         offW = 0, offH = 0; // 0 でなければ、この解像度のオフスクリーンへ描いて出す（ビューポートに依存しない）
        bool        offApplied = false; // シーン系 RT がその解像度へ切り替わった
        u32         offFramesLeft = 0;  // 非決定論モードで切替後に回すフレーム数
        int         offSettle = 8;      // 決定論モードの収束フレーム数
        std::string offFormats;         // 応答用
        bool        linearRecorded = false;   // 線形 float を記録できた（RenderPostChain が立てる）
        std::string linearErr;                // 記録できなかった理由
        bool OffscreenActive() const { return offW > 0 && reply.client != 0; }
        bool WantLinear() const { return wantPfm || wantExr; }
    };
    // 今このフレームは「ギズモ抜きの 1 枚」を撮っている最中か。
    // 非決定論モード = pending が立っている今フレームで撮る。決定論モード = 収束させる
    // 数フレームのあいだ m_deterministicCapture が立っている（どちらもこの 1 発ぶん）。
    bool McpHidingGizmos() const
    {
        return (m_mcpFinalShot.hideGizmos
                && (m_mcpFinalShot.pending || m_deterministicCapture))
            || m_mcpPerceive != nullptr;   // dx12_perceive の間も止める（ID パスに無い線が最終画に乗らないように）
    }

    // Render() の ImGui フレーム直前で呼ぶ。pending が立っていなければ何もしない。
    // afterImGui=true は ImGui を描いた後の呼び出し（withImGui の撮影だけを拾う）。
    void CaptureFinalBackBufferRegion(ID3D12GraphicsCommandList* cmd, ID3D12Resource* backBuffer,
                                      u32 vpX, u32 vpY, u32 vpW, u32 vpH, bool afterImGui = false);
    // Run ループの Render() 直後で呼ぶ。captured が立っていれば PNG 化して遅延応答を返す。
    void FinishFinalScreenshot();

    // ---- dx12_perceive（知覚層）。状態は m_mcpPerceive、GPU は m_perceptionPass ----
    // Render() の CaptureFinalBackBufferRegion の直後で呼ぶ。要求が Pending のフレームだけ
    // 最終画のコピー・ID パス・被覆マスクを記録する（それ以外は 1 命令も積まない）。実装は ApplicationRender.cpp。
    void RecordPerceptionIds(ID3D12GraphicsCommandList* cmd, ID3D12Resource* backBuffer,
                             D3D12_CPU_DESCRIPTOR_HANDLE rtv, u32 vpX, u32 vpY, u32 vpW, u32 vpH,
                             u32 frameIndex);
    // Run ループの Render() 直後。Captured なら読み戻して集計し、遅延応答を返して後始末する。
    void FinishPerception();
    // Update() の後に毎フレーム呼ぶ。要求中は指定のカメラ（視点 / ゲームカメラ）を上書きし続ける。
    void ApplyPerceptionCamera();
    // Render() の投影確定の直後に呼ぶ。視野角（fovDeg / ゲームカメラの FOV・near・far）を掛け直す。
    // ★エディタは Render() の中で毎フレーム投影を 45 度へ戻すので、Update 後に掛けただけでは消える。
    void ApplyPerceptionProjection(f32 aspect);
    // カメラと決定論モードを元へ戻して要求を捨てる（成功・失敗の両方から呼ぶ）。
    void EndPerception();
    // m_sceneRT を CPU へ読み戻し、現在のポスト設定と同じ表示変換を掛けて BGRA8 にする。
    // CaptureSceneScreenshot と超詳細診断のフレーム統計で共用する実体。
    // フレーム境界からのみ呼ぶこと(内部で BeginFrame/WaitIdle する)。
    bool ReadbackSceneBgra(std::vector<u8>& outBgra, u32& outW, u32& outH, std::string& err);
    // シーン内の全メッシュを指定 viewProj で描画（メインパスとカメラプレビューで共用）。
    // isGameView=true でエディタ用グリッドを除外。per-frame CB / シャドウSRV /
    // ルートシグネチャ / RT / ビューポートは呼び出し側で設定済みとする。
    // depthPrepassActive=true のときだけ深度プリパス併用用の LESS_EQUAL forward PSO を使う
    // （プリパスが書いた深度を再利用するため）。false の通常経路は LESS PSO（既存 z-fight 挙動を維持）。
    // contactShadowSrvIndex は t11 に張るスクリーン空間の近接遮蔽（無効時は白ダミー）。
    // ssrSrvIndex(t16) / ssgiSrvIndex(t17) は SSR/SSGI の結果（無効時は 1x1 黒ダミー）。
    // ★カメラプレビュー / サムネイルなど「メインカメラ以外の視点」では必ず既定値（＝黒ダミー）
    //   のままにすること。メインカメラの G-Buffer を別視点で読むと完全に間違った絵になる。
    // applyOcclusion: Hi-Z の可視性バッファをプレディケーションとして適用するか。
    // ★**メインカメラ視点の呼び出しでだけ true にすること**。Hi-Z はメインカメラの深度
    //   プリパスから作られているので、カメラプレビュー等の別視点で適用すると
    //   まったく無関係な遮蔽情報で物が消える。
    void RenderSceneMeshes(ID3D12GraphicsCommandList* nativeCmdList, u32 frameIndex,
                           DirectX::XMMATRIX viewProj, bool isGameView, u32 aoSrvIndex,
                           bool depthPrepassActive = false,
                           u32 contactShadowSrvIndex = 0xFFFFFFFFu,
                           u32 ssrSrvIndex = 0xFFFFFFFFu,
                           u32 ssgiSrvIndex = 0xFFFFFFFFu,
                           bool applyOcclusion = false);
    // Sprite2D(worldSpace=true) を指定 viewProj/RT/DSV へ描画（メインパスとカメラプレビューで共用）。
    // camRight/camUp はビルボード展開用。billboard でないものはエンティティのワールド行列で配置。
    void DrawWorldSprites(ID3D12GraphicsCommandList* cmd, DirectX::XMMATRIX viewProj,
                          DirectX::XMFLOAT3 camRight, DirectX::XMFLOAT3 camUp,
                          D3D12_CPU_DESCRIPTOR_HANDLE rtv, D3D12_CPU_DESCRIPTOR_HANDLE dsv,
                          u32 vpX, u32 vpY, u32 vpW, u32 vpH, float time);
    // CSM: カメラ視錐台を near→far で kNumCascades 分割し、各カスケードをライト視点へタイトフィット。
    // 結果は m_cascadeViewProj[] / m_cascadeSplitsView[] に格納する。
    void ComputeCascades(const DirectX::XMVECTOR& lightDir, f32 camNear, f32 camFar);
    // 深度専用シーン描画（CSM各カスケード/スポット影/ポイント影の各面/SSAOプリパスで共用）。
    // RT/DSV・ビューポート・クリア・バリアは呼び出し側の責任。frameIndex はボーンSRV参照用。
    // updateSkinning=true の時だけ skinningBuffer->Update を呼ぶ（1フレームに1回で十分なため）。
    // lodBias: 影パスは +1（1段粗いLOD）で呼ぶ。SSAO深度プリパスは 0 =
    // メインパスと同一LOD必須（LESS_EQUAL で同一深度を通すため）。
    // instPSO を渡すと、batchKey が同じ静的メッシュ群を DrawIndexedInstanced に畳む
    // （nullptr なら従来どおり per-object 描画）。
    //
    // ★深度プリパスのモード契約（00-COORDINATION §2。3つ目のモードを作らないこと）:
    //   DepthOnly            … 従来どおり深度のみ（CSM / スポット影 / ポイント影 / SSAO+コンタクトシャドウ）
    //   DepthVelocityGBuffer … 深度 + 速度(RG16F) [+ 将来の G-Buffer(法線/ラフネス/メタリック)]。
    //                          RTV は呼び出し側（TaaPass::BeginVelocity 等）がバインドしておくこと。
    //                          このモードでのみ b0 のレイアウトが 36 DWORD の速度用に変わり、
    //                          スキンドは t12 に前フレームのボーン行列がバインドされる。
    //   G-Buffer を足す者へ: PSO を 3 本（静的/インスタンシング/スキンド）差し替えて
    //   SetRenderTargetFormats に RTV を追加し、VelocityCommon.hlsli の PS 出力を
    //   構造体化して SV_TARGET1.. を足すだけでよい。ここの分岐は増やさないこと。
    enum class PrepassMode : u32
    {
        DepthOnly,
        DepthVelocityGBuffer,
    };
    struct PrepassParams
    {
        PrepassMode         mode = PrepassMode::DepthOnly;
        DirectX::XMFLOAT4X4 prevViewProj{};          // 前フレームの「ジッタなし」viewProj（非転置）
        DirectX::XMFLOAT2   jitterNdc{0.0f, 0.0f};   // 現フレームの NDC ジッタ（速度から除去する量）
        // 半透明(sortKey==3)をプリパスから除外する。カメラのプリパス専用。
        // 影パスでは false のまま＝半透明も従来どおり影を落とす。
        bool                skipTransparent = false;
    };
    // 深度パスで MASK マテリアルを描くための PSO 束（ShadowMask.hlsl のバリアント）。
    struct DepthMaskPsos
    {
        PipelineState* stat = nullptr;
        PipelineState* inst = nullptr;
        PipelineState* skin = nullptr;
    };
    // skipRtCovered: DXR の TLAS に入っているもの（IsRaytracedItem）を描かない。
    //   ★CSM（太陽の影）のパスだけに渡す。RT サン影が有効なとき、CSM は
    //     「RT が担当できないもの（スキンド / 半透明）」だけを描く排他ハイブリッドになる。
    //     フォワードの shadow = min(csm, contactShadowTex) が過不足なく合成する。
    //     これをやらずに CSM を全部描くと min() は暗い方を採るので、CSM のアクネと
    //     カスケード境界の段差が残ってしまう（RT 影の価値の半分がここ）。
    //   スポット影 / ポイント影は太陽ではないので必ず false のまま。
    void RenderDepthOnlyScene(DirectX::XMMATRIX viewProj, PipelineState& staticPSO,
                              PipelineState& skinnedPSO, bool updateSkinning, u32 frameIndex,
                              u32 lodBias = 0, PipelineState* instPSO = nullptr,
                              const PrepassParams* prepass = nullptr,
                              bool skipRtCovered = false,
                              // このパスのシャドウマップ 1 テクセルが何メートルか（= 2*半径/解像度）。
                              // >0 のとき「影マップ上で数十テクセルにしかならない物」を粗い LOD へ落とす。
                              // 0 = 無効（カメラの深度プリパスなど、テクセル比が意味を持たないパス）。
                              f32 cascadeTexelWorld = 0.0f,
                              // MASK マテリアルを描くための PSO 3 本（静的/インスタンス/スキンド）。
                              // nullptr なら MASK も従来どおり不透明として深度を書く（＝葉が板になる）。
                              // 速度+G-Buffer モードでは今のところ nullptr（既知の割り切り）。
                              const DepthMaskPsos* maskPsos = nullptr);
    // フレーム描画リスト: Transform+MeshRenderer の走査・ワールド行列合成を1フレーム1回だけ行い、
    // メイン/深度プリパス/CSM各カスケード/スポット影/ポイント影の全パスで共有する
    // （従来は最悪 ~20 パス × entt 全走査 + ComputeWorldMatrix 再計算）。
    // Grid/Pfx/park(scale≈0)/メッシュ無しは従来どおり除外。sortKey 順ソート済み＝PSO 切替を最小化。
    // 各パスは自分の視錐台でこのリストを球カリングして消費する（保守的＝偽陰性なし。
    // CSM はタイトフィット正射 + DepthClipEnable=TRUE で今もクリップされる範囲しか落ちない）。
    // ※ DrawItem 本体は renderer/DrawItem.h（エディタのピッキングからも読むため独立ヘッダ）。
    std::vector<DrawItem> m_drawItems;
    // インスタンス群の展開（InstanceGroup）。群のエンティティごとの「今フレームのワールド」（次フレームの PrevWorldMatrix 用）と、展開した DrawItem 数（統計）。
    std::vector<std::pair<entt::entity, DirectX::XMFLOAT4X4>> m_instGroupPrev;
    u32 m_statInstGroupItems = 0;
    // 自動インスタンシングで 1 ドローに畳まれる連続区間。BuildDrawList のソート直後に確定する。
    // ★区間の切れ目は batchKey だけで決まる＝視錐台カリングより前に分かるので、描画を
    //   記録し始める前に「バッチ全体が隠れているか」を GPU へ問い合わせられる。
    //   これが無いとインスタンス化された物にオクルージョンカリングが一切効かない
    //   （実測: city_blocks はメインパス 631 ドローが全部バッチで、述語が 1 本も張れなかった）。
    std::vector<DrawBatch> m_drawBatches;
    // オクルージョン判定へ出す AABB の一覧。★「個別に落とせるもの」だけを入れる:
    //   ・batchKey==0 のアイテム（1 ドロー = 1 体なので個別に述語を張れる）
    //   ・バッチの合成 AABB（1 ドロー = N 体。バッチ単位でしか落とせない）
    // バッチに属する個々のアイテムは入れない。入れても述語を張る先が無いので、
    // 判定コストと転送帯域を捨てるだけになる（実測: 10 万体シーンで判定対象が
    // 100005 → 5 に減る。判定は 0.30ms 掛かっていた）。
    std::vector<OcclusionBounds> m_occlusionBounds;
    // 描画アイテム index → m_occlusionBounds の添字（＝可視性バッファのスロット）。
    //   batchKey==0 のアイテム … 自分の枠
    //   バッチ区間の先頭      … そのバッチの枠
    //   それ以外               … 0xFFFFFFFFu（述語を張らない）
    // ★インスタンシング PSO が無い経路ではバッチのアイテムも 1 体ずつ描かれるが、
    //   そのとき先頭が引くのはバッチの合成 AABB＝実体より大きい＝保守的なので安全。
    std::vector<u32>       m_occlusionSlot;
    void BuildDrawList();
    u32 m_statDraws  = 0;   // フレーム内の DrawIndexedInstanced 発行数（ビューポートHUD用）
    u32 m_statCulled = 0;   // フレーム内にフラスタムカリングで省いたエンティティ描画の延べ数
    u32 m_statTris   = 0;   // フレーム内に発行した三角形数（全パス・インスタンス数込み）
    // Hi-Z の述語を張って発行したドロー数（メインパスの非インスタンス描画のみ）。
    // ★「実際に落ちた数」ではない。述語はドローが走ったかを CPU へ返さないので、
    //   落ちた数は perf_stats の occlusion.occluded（GPU からの読み戻し）を見ること。
    u32 m_statPredicated = 0;

    // パス別内訳（perf_stats 用）。描画サイトは m_passBucket に加算し、Render() が
    // パス境界でバケツを差し替える（main=メインビュー / shadow=CSM+スポット+ポイント影 / other=それ以外）。
    struct PassStats { u32 draws = 0, tris = 0; };
    PassStats  m_passMain, m_passShadow, m_passOther;
    PassStats* m_passBucket = &m_passOther;

    // CPU パス別内訳（perf_stats 用）。GPU が暇なのに fps が出ない時、
    // どのブロックが CPU 時間を食っているかを直接指す（workMs の内訳）。
    // ※ CpuScopeTimer（RAII）は core/CpuScope.h。エディタ側からも同じ配列へ加算する。
    f32 m_cpuMs[CpuScopeCount] = {};

    // ---- パフォーマンス診断（MCP perf_stats / benchmark 用）----
    // GPU パス別タイムスタンプ。Render() 内の各パスを挟んで計測（結果は約3フレーム遅れ）。
    std::unique_ptr<GpuTimer> m_gpuTimer;
    // >= GpuTimer::Scope::Count（cpp で static_assert）。
    // 12 → 14（計画09 が raytracing / rtScreen の 2 スコープを足して 12 使用。残り 2）。
    // 14 → 16（Hi-Z オクルージョンカリングが hiZ を足して 15 使用。残り 1）。
    // 20 → 24（時間方向アップスケーラが upscale を足して 21 使用。残り 3）。
    static constexpr u32 kPerfGpuScopes = 24;
                                               // 現在 8 使用（ClusterCull 追加）。SSR/SSGI/フォグ用に余裕を持たせてある。
    struct PerfFrame
    {
        f32 frameMs;       // フレーム間隔（リミッター/VSync 込み＝実 FPS の逆数）
        f32 workMs;        // フレーム処理時間（リミッター前。Update+Render+MCP）
        f32 fenceWaitMs;   // BeginFrame のフェンス待ち（GPU が追いつかないと増える）
        f32 presentMs;     // Present+EndFrame（VSync 待ち込み）
        u32 draws, culled, tris;
        PassStats passMain, passShadow;   // パス別内訳（other = 全体との差分で出せるので持たない）
        f32 gpuMs[kPerfGpuScopes];
        f32 cpuMs[CpuScopeCount];         // CPU ブロック別内訳（workMs の中身）
    };
    static constexpr u32 kPerfHistory = 240;   // 直近 240 フレーム（60fps で 4 秒）
    std::array<PerfFrame, kPerfHistory> m_perfHistory{};
    u64 m_perfTotalFrames = 0;   // 書き込んだ延べ数（リング位置 = % kPerfHistory）
    std::chrono::high_resolution_clock::time_point m_perfPrevFrame{};
    bool m_perfPrevFrameValid = false;
    f32 m_perfFenceWaitMs = 0.0f;   // Render() 内で計測 → RecordPerfFrame が読む
    f32 m_perfPresentMs   = 0.0f;
    void RecordPerfFrame();   // Render() 末尾（EndFrame 後）で1回呼ぶ

    // benchmark（遅延応答）: N フレームの perf を貯めて統計を返す
    McpDeferred      m_benchReply{};
    std::vector<f32> m_benchSamples;      // frameMs
    std::vector<PerfFrame> m_benchWorst;  // frameMs の大きい順に上位 kBenchWorstFrames 件（スパイクの内訳）
    static constexpr size_t kBenchWorstFrames = 5;
    u32              m_benchFramesLeft = 0;
    f64 m_benchDraws = 0, m_benchCulled = 0, m_benchTris = 0;
    f64 m_benchWork = 0, m_benchFence = 0, m_benchPresent = 0;
    f64 m_benchGpu[kPerfGpuScopes] = {};
    f64 m_benchCpu[CpuScopeCount] = {};
    // uncap: 計測中だけ FPS 上限/VSync を外す（既定 true）。終了時に元へ戻す。
    bool m_benchRestore = false;
    f32  m_benchSavedFpsLimit = 0.0f;
    bool m_benchSavedVsync = false;
    // グローバル game.lua を読み直す（シーンは触らない）。ホットリロード専用。
    void ReloadGameScript();

    // スクリーン空間系（SSAO / SSR / SSGI / コンタクトシャドウ）が実際に走る視点か。
    // ★正射影 / 2D ビューでは ApplicationRender が問答無用で切る（viewSupportsScreenSpace）。
    //   MCP の getter がこれを返していなかったので、トップダウンのシーンで SSAO を ON にすると
    //   `enabled:true` が返るのに何も描かれず、applyAndVerify も「一致」と報告していた。
    //   TAA / フォグ / PCSS / DXR の getter には既に active があるので、ここだけ抜けていた。
    bool ScreenSpaceViewSupported() const;
    // フット IK（接地補正）を 1 フレームぶん適用する。Play 中のみ。
    // 物理ステップ後・スキニングバッファのアップロード前に呼ぶこと
    // （IK 後のボーン行列が GPU へ行くように）。
    void ApplyFootIkPass();
    // ── アクションマップ（キーリバインド）──
    // Play/Stop で ScriptEngine ごと作り直されても消えないよう Application が持つ。
    // 保存先はプロジェクト直下の input_bindings.json（settings.json は double しか
    // 持てないのでキー割り当てを表現できない）。
    std::string ActionBindingsPath() const;
    void SaveActionBindings();
    void LoadActionBindings();

    // ── 物理ハードウェア（Arduino / ESP32。docs/HARDWARE.md。実装は mcp/ApplicationMcpHardware.cpp）──
    // assets/hardware.json を vfs 経由で読み（無ければ空設定）、HardwareSystem を Shutdown→Initialize する。
    // エディタのプロジェクトロード完了時と配布ゲームの起動時の両方から呼ぶ（pak の中でも動く）。
    void InitHardware();
    // hw_config_set / hw_connect（未設定のデバイス）用: 設定を渡して作り直す。作り直したら actions の割当も付け直す。
    void ReinitHardware(const hw::HwConfig& cfg);
    // hardware.json の actions（チャンネル → アクション名）を ActionMap の擬似キー（kHwKeyBase+番号）として付け直し、
    // ScriptEngine にも表を渡す。LoadActionBindings の後・ハードウェアの再初期化の後・ScriptEngine の作り直しの後に呼ぶ。
    void ApplyHardwareActionBindings();
    // hw_read の遅延応答を毎フレーム見る（BeginFrame の直後）
    void ServiceHardwareReads();
    // アプリ終了時: フラッシュ中の arduino-cli を止めてスレッドを回収し、HardwareSystem を Shutdown する
    void ShutdownHardware();

    // ── ハードウェア窓 / 書き込み道具 / 同梱サンプル（実装は mcp/ApplicationMcpHardware.cpp と ApplicationSamples.cpp）──
    // 書き込み要求（hw_flash の引数と同じ。MCP とエディタのハードウェア窓の共通入口）
    struct HwFlashRequest
    {
        std::string sketch, device, port, fqbn;
        std::vector<std::string> libraries;
    };
    // 開始できなければ false と理由（標準語）。成功なら outInfo に hw_flash の応答を入れる
    bool StartHwFlash(const HwFlashRequest& rq, std::string& err, nlohmann::json* outInfo);
    // hw_flash の本体。失敗は McpError（error_code を保つ）で投げる
    void StartHwFlashImpl(const HwFlashRequest& rq, nlohmann::json* outInfo);
    // arduino-cli + コアの自動導入（背景ワーカー 1 本。遅延作成）
    hw::HwToolchain& HwToolchainRef();
    // ハードウェア窓の要求処理・スナップショット更新・書き込み道具の自動導入・ボード検出の案内（毎フレーム。重い処理は 1Hz）
    void ServiceHardwareUi();
    // 同梱サンプルを ドキュメント/UnoProjects へ初回コピー。destOverride が空でなければそこへ（目印・最近のプロジェクトは触らない）
    nlohmann::json InstallBundledSamples(const std::string& destOverride, bool force, bool startup);
    nlohmann::json HwSamplesStatus();

    // 「いまの状態＝保存済み」に揃える（保存成功時・シーンを開いた直後・新規作成直後）。
    // 実体は EditorContext::MarkSceneSaved + 設定指紋の取り直し。
    // dropAutosave=true（既定）のとき、このシーンの退避（オートセーブ）も一緒に捨てる。
    // ★シーンを開いた直後だけ false にすること。開いた直後は「これから復旧を聞く」ので、
    //   ここで消すと復旧候補が無くなり、前回の未保存作業が黙って失われる。
    void MarkSceneClean(bool dropAutosave = true);
    // 指定シーンの退避を捨てる（別シーンの退避なら何もしない）。
    void DiscardAutosaveFor(const std::string& scenePath);

    // エディタの「保存」（Ctrl+S / メニュー / コマンドパレット）。保存先が未設定なら名前入力ダイアログを開く。
    // Play 中は保存しない（再生中の状態を書いてしまうため）。成否はトースト通知で返す。
    void EditorSaveScene();
    // 選択したエンティティへエディタカメラを寄せる（F / コマンドパレットのジャンプ）。
    void FocusEditorCameraOnSelection();

    // シーンを捨てる操作（開く / 新規 / プロジェクトを閉じる / ウィンドウを閉じる）の直前に呼ぶ。
    //   true  … 進んでよい（未保存でない、またはユーザーが「保存」「破棄」を選んだ）
    //   false … まだ進めない。モーダル表示中なので pending フラグを保持したまま次フレームへ。
    //           ただし outCancelled=true のときはユーザーが取り消したので pending を消すこと。
    //   includeTools=true … ツール窓（VFX / UI アニメ / スプライトシート）の未保存の編集も確認に含める
    //                       （終了・プロジェクトを閉じる・プロジェクトの切り替えのとき。シーンを開く / 新規では不要）。
    //                       AI（MCP）セッション中は、実入力の人が閉じる / 切り替えるときだけ含める（AI はモーダルを押せない）。
    bool ConfirmDiscardScene(bool& outCancelled, bool includeTools = false);

    // ── ツール窓の未保存の編集（終了・プロジェクトの切り替えで失わないための入口）──
    // 未保存のツール窓の「窓名（ファイル名）」の一覧。無ければ空。窓が閉じていても、一度でも開いて触ったものは対象。
    std::vector<std::string> CollectUnsavedToolDocs() const;
    // 未保存のツール窓を、開いているファイルへ上書き保存する。名前を付けて保存が要るもの・書けないものがあれば false（理由を why へ）。
    bool SaveUnsavedToolDocs(std::string* why);
    // プロジェクトが切り替わる / 閉じるときに、各ツール窓を初期状態（前のプロジェクトのパスを持たない状態）へ戻す。
    // discardContent=false は未保存の編集を残す（人が答えていない切り替え = MCP の open_project 用）。
    void ResetToolDocsForProjectChange(bool discardContent);
    // 人の確認（未保存モーダル・復旧モーダル・Project 窓からの切り替え・プロジェクトを閉じる）の最中か。
    // MCP の open_project はこの間は割り込まない。
    bool HumanDiscardRequestPending() const;

    // ── オートセーブ ──
    // 定期的に assets/scenes/.autosave/ へ現在シーンを書く。通常の保存とは別物なので
    // 未保存フラグは落とさない（落とすと「保存した」と誤認させる）。
    void UpdateAutosave(f32 dt);
    // オートセーブを間隔・未保存判定を通さずに今すぐ書く。書けたら true。
    bool WriteAutosave();

    // ── MCP（AI）セッション中の自動保存 ──
    // AI が編集した分を「未保存のまま置かない」ための機構。オートセーブ（退避）とは別で、
    // こちらは**本体のシーン JSON をそのまま上書きする本保存**。これがあるおかげで
    // 未保存の確認モーダルを一切出さずに済む。詳細な理由は EditorContext の aiSession* を見ること。
    void UpdateMcpAutoSave(f32 dt);
    // 現在シーンを保存する。保存先が未設定（未保存の新規シーン）なら自動命名して決める。
    // AI は「名前を付けて保存」ダイアログを押せないので、ここで決めてやらないと永久に保存できない。
    bool SaveSceneForMcp();
    // AI が最初に上書きする前の内容を <project>/.dx12/backups/ へ 1 本だけ残す。
    // 取れた/取る必要が無かったら true、書けなかったら false。
    bool WriteMcpBackup();
    static std::string McpBackupDir();
    // 世代つきバックアップ（core/SceneBackup.h）の方針をプロジェクトの settings.json から読む
    // （backup_enabled / backup_generations（既定 10）/ backup_max_mb（既定 1024）/ backup_interval_sec（既定 60））。
    void ApplyBackupPolicyFromSettings();
    // 世代 id の内容でシーンを戻す（今の版も先に 1 世代残す）。現在開いているシーンなら読み直す。
    bool RestoreSceneBackup(const std::string& id, const std::string& scenePath, std::string& err);
    // シーンを開けなかったとき（壊れている・空・途中で切れている）: 空のシーンで本体を上書きしないよう保存を止め、
    // 「以前の版に戻す」窓で復元を案内する。
    void OnSceneLoadFailed(const std::string& fullPath);
    // 最後の MCP 書き込みから何秒待ってディスクへ書くか（デバウンス）。
    static constexpr f32 kMcpAutoSaveDelay = 2.0f;
    // .dx12/backups に残す世代数。古いものから消す。
    static constexpr int kMcpBackupKeep = 20;
    // GPU デバイスが失われていたら退避して true（＝ループを畳む合図）。詳細は .cpp。
    bool HandleDeviceLoss();
    void NotifyGameFatalOnce(const char* headline);   // 配布ゲームの終了理由を 1 度だけ見せる（ログの場所つき）
    bool m_gameFatalShown = false;
    bool m_deviceLost = false;   // 一度立ったら描画へ戻らない

    // フレーム例外を記録し、復帰不能と判断したら true（＝ループを畳む合図）。詳細は .cpp。
    bool ReportFrameError(const std::string& what);
    // 何回連続で失敗したら諦めるか。2 秒ぶん（60fps 換算）。
    // 一時的な失敗はまず 1〜2 フレームで収まるので、これを超えるのは構造的な故障。
    static constexpr int kMaxConsecFrameErrors = 120;
    int         m_consecFrameErrors = 0;   // 1 枚描けたら 0 に戻る
    std::string m_lastFrameError;          // 同じ内容の連投を間引くため
    // シーンを開いた直後に呼ぶ。オートセーブの方が本体より新しければ復旧プロンプトを立てる。
    void CheckAutosaveRecovery(const std::string& sceneFullPath);
    // オートセーブの置き場（assets/scenes/.autosave/）。末尾 '/' 付き。
    std::string AutosaveDir();
    // render_debug が一時的に ON にした設定を元へ戻す（何も退避していなければ何もしない）。
    // 正常終了と「固着していたので強制解除」の両方から呼ぶので関数にしてある。
    void RestoreRenderDebugSettings();
    // ---- Q2（校正: 物理単位・露出・線形スクショ・任意解像度）。実装は ApplicationOffscreenShot.cpp ----
    void UpdateLightingUnits();          // シーン設定「ライティング単位」に合わせてフォワード系 PSO を差し替える（Run ループ先頭）
    void ServiceOffscreenShot();         // オフスクリーン撮影の進行（解像度の切替待ち → 収束フレーム → 撮影要求）
    bool SetupFinalShotOptions(const nlohmann::json& params, std::string& err);   // screenshot_final の format / width / height を解釈
    // オフスクリーン撮影のフレームか（解像度の切替と出力先 RT の用意が済んでいる）。描画側の差し込み点が共通で見る。
    bool OffscreenCaptureFrame() const
    {
        return m_mcpFinalShot.OffscreenActive() && m_mcpFinalShot.offApplied && m_offscreenOutRT != nullptr;
    }
    bool RecordLinearCapture(ID3D12GraphicsCommandList* cmd, D3D12_GPU_DESCRIPTOR_HANDLE srcSrv, u32 w, u32 h);   // RenderPostChain から（要求のあるフレームだけ）
    void AbortOffscreenShot(const std::string& why);   // メモリ不足などで撮影を中止（応答はエラー。解像度は次フレームに元へ戻る）
    // シェーダーホットリロード用 PSO 再生成。初回(Initialize)と再生成(hot-reload)の両方から呼ぶ。
    // 既存 unique_ptr が非 null ならその場で Initialize() し直す(オブジェクトの住所は変えない=
    // ModelThumbnailRenderer 等が生ポインタを保持しているケースでのダングリングを避けるため)。
    // ShaderManager::RegisterReloadHandler で csoName ごとに束ねて登録する。
    void RecreateForwardPsos();          // m_pipelineState / LEqual / Thumb (Forward_VS/PS, ForwardLdr_PS)
    void RecreateSkinnedPsos();          // m_skinnedPipelineState / LEqual (ForwardSkinned_VS, Forward_PS)
    void RecreateGridPso();              // m_gridPipelineState (ForwardGrid_VS/PS)
    void RecreateTerrainPsos();          // m_terrainPipelineState / LEqual (Terrain_VS/PS)
    void RecreateEmissivePso();          // m_emissivePipelineState (Emissive_VS/PS)
    void RecreateShadowPsos();           // m_shadowPipelineState / m_shadowSkinnedPipelineState
    void RecreateDepthPrepassPsos();     // m_depthPrepassPSO / m_depthPrepassSkinnedPSO
    // 深度パスの MASK 版 PSO 3 本（ShadowMask.hlsl）。forShadow=true で bias あり(影)、
    // false で bias なし(カメラの深度プリパス)。RecreateShadowPsos / RecreateDepthPrepassPsos が呼ぶ。
    void RecreateDepthMaskPsos(bool forShadow);
    void RecreateVelocityPsos();         // m_velocityPSO / Inst / Skinned（深度+速度プリパス）
    // 決定論撮影の開始: InvalidateTemporalHistory に加え、RT 影 / RT 反射のデノイザ履歴と DDGI の計画状態も初期値へ戻す（DF-W1-R1B-03）。
    void BeginDeterministicHistory();
    void InvalidateTemporalHistory(bool includeDdgi = true);    // TAA 履歴 + 前フレーム行列を捨てる（シーン切替/Play遷移/リサイズ）

    // ---- レンダー解像度と表示解像度の分離（#16）----
    // 表示側（バックバッファ上の矩形）。エディタは ImGui のシーンビュー矩形、
    // 単体ゲーム / ゲームモードはウィンドウ全面。
    void GetDisplayViewport(u32& x, u32& y, u32& w, u32& h) const;
    // シーン系 RT を丸ごと (w,h) へ作り直す（WaitIdle 込み・時間履歴は必ず捨てる）。
    // ★(w,h) = 内部解像度（シーン系 RT）、(pw,ph) = ポスト後段の解像度（アップスケーラの出力 = 表示側）。
    //   アップスケーラを使わないときは pw,ph = w,h（従来どおり全 RT が同じ寸法）。
    void ApplyRenderResolution(u32 w, u32 h, u32 pw, u32 ph);
    void ApplyRenderResolution(u32 w, u32 h) { ApplyRenderResolution(w, h, w, h); }
    // 毎フレーム Run ループの先頭で呼ぶ。表示矩形 × renderScale と現状がズレていたら追従する。
    void UpdateRenderResolution();
    void SetRenderScale(f32 s);          // settings.json へ保存し、次フレームで即反映
    // シーン(とゲームビュー)の内部描画解像度を WxH に固定する（性能測定用）。0,0 で解除。パネル矩形・render_scale には依存しない。
    // settings.json には保存しない（CLI --view-size / MCP set_view_size のセッション限り）。次フレーム先頭で反映。
    void SetViewSize(u32 w, u32 h);
    void GetViewSize(u32& w, u32& h) const { w = m_viewSizeW; h = m_viewSizeH; }
    f32  GetRenderScale() const { return m_renderScale; }

    // perf_stats / benchmark の "occlusion" ブロック。
    // occluded は数フレーム遅れの実測値（GPU から読み戻す表示専用の数）。
    nlohmann::json OcclusionReportJson() const;
    // MCP get_occlusion / set_occlusion が返す状態。
    nlohmann::json OcclusionStateJson() const;
    // get/set を別ツールに分けたぶん、返り値の形を 1 箇所に持つためのヘルパ
    // （MCP ハンドラのラムダは明示キャプチャなのでローカルラムダを掴めない）。
    nlohmann::json RenderScaleJson() const;
    nlohmann::json UpscalerJson();       // MCP get_upscaler / set_upscaler / perf_stats が返す状態
    nlohmann::json DepthPrepassJson() const;
    void EnsureInstancePrevBuffer();     // 速度パス用 per-instance 前ワールドバッファの遅延確保
    void RegisterShaderReloadHandlers(); // 上記全部+PostProcess等を ShaderManager に束ねて登録する(Initialize末尾で1回)

    // カスタムシェーダー(MeshRenderer::shaderPath)割当用の遅延生成PSOキャッシュ。
    // 静的メッシュのみ対応(スキンド/インスタンシングは m_pipelineState 等の既定へフォールバック)。
    struct CustomForwardPsos
    {
        std::unique_ptr<PipelineState> less;       // DepthFunc=LESS、不透明
        std::unique_ptr<PipelineState> lequal;     // 深度プリパス併用(SSAO)時、不透明
        std::unique_ptr<PipelineState> lessBlend;   // DepthFunc=LESS、アルファブレンド(shaderAlphaBlend=true)
        std::unique_ptr<PipelineState> lequalBlend; // 深度プリパス併用時、アルファブレンド
        bool valid = false;
    };
    std::unordered_map<std::string, CustomForwardPsos> m_customPsoCache;  // key: shaderPath(小文字正規化)
    // キャッシュに無ければ ShaderManager からバイトコードを取り PSO を生成する。
    // コンパイル未完了/PSO生成失敗時は nullptr を返す(呼び出し側は既定 Forward へフォールバックすること)。
    CustomForwardPsos* EnsureCustomPso(const std::string& shaderRel);

    // カスタムシェーダー(Sprite2D::shaderPath)割当用の遅延生成PSOキャッシュ。world space スプライトのみ対応。
    // メッシュ版と違い深度プリパスの区別が無いため2種類(不透明/アルファブレンド)のみで足りる。
    struct CustomSpritePsos
    {
        std::unique_ptr<PipelineState> opaque;  // BlendEnable=FALSE
        std::unique_ptr<PipelineState> blend;   // SrcAlpha/InvSrcAlpha(Sprite2D::shaderAlphaBlend=true)
        bool valid = false;
    };
    std::unordered_map<std::string, CustomSpritePsos> m_customSpritePsoCache;  // key: shaderPath(小文字正規化)
    CustomSpritePsos* EnsureCustomSpritePso(const std::string& shaderRel);

    // カスタムシェーダー(ParticleLayer::shaderPath)割当用の遅延生成PSOキャッシュ。
    // 粒子はブレンド域(加算/前乗算α)で PSO が分かれるので 2 種類作る。
    // PSO の中身（頂点レイアウト/深度/ブレンド）は ParticleSystem::CreateCustomPso が持つ。
    // ★所有はここ。ParticleSystem へは生ポインタで渡すので、キャッシュを消すときは
    //   その粒子が死にきってからにすること（ホットリロードはフレーム境界で行う）。
    struct CustomParticlePsos
    {
        Microsoft::WRL::ComPtr<ID3D12PipelineState> additive;  // blend=0
        Microsoft::WRL::ComPtr<ID3D12PipelineState> alpha;     // blend=1（前乗算α）
        bool valid = false;
    };
    std::unordered_map<std::string, CustomParticlePsos> m_customParticlePsoCache;
    CustomParticlePsos* EnsureCustomParticlePso(const std::string& shaderRel);

    // カスタムシェーダー(CameraComponent::screenShaderPath)= 画面全体に掛ける 1 パス。
    // PSO は ScreenShaderPass 側が抱える（ルートシグネチャが共有なので、ここは薄い橋渡しだけ）。
    // 取得できなければ nullptr（＝スクリーンシェーダーを飛ばして素通しで表示する）。
    ID3D12PipelineState* EnsureScreenShaderPso(const std::string& shaderRel);
    // EnsureCustomPso/EnsureCustomSpritePso共通のバイトコード取得(エディタ=ShaderManager実行時コンパイル、
    // ゲーム=ビルド焼き込みcso)。取得できなければ false(呼び出し側は既定シェーダーへフォールバック)。
    bool FetchCustomShaderBytecode(const std::string& shaderRel,
                                    std::vector<u8>& vsStorage, std::vector<u8>& psStorage,
                                    const std::vector<u8>*& vsBytesOut, const std::vector<u8>*& psBytesOut);

    // MeshRenderer::overrideAlbedoTexture 等(インスタンス単位のマテリアルテクスチャ上書き、
    // アセットブラウザからのテクスチャD&D用)の SRV ブロックキャッシュ。Mesh::GetMaterial() は
    // 同一モデルパスの全インスタンスで共有されるため、上書き分だけこの専用ブロックへ
    // albedo/normal/metalRoughness/emissive の4連続SRVを合成し、通常の mat->srvBlockIndex の
    // 代わりに使う(ブロック長は renderer/Material.h の kMaterialSrvBlockSize)。
    struct MaterialOverrideSrv
    {
        u32 blockStart = 0xFFFFFFFF;   // srvHeap 上の4連続ブロックの先頭(未確保なら0xFFFFFFFF)
        // 直近ビルド時の上書きパス(変化検知用)
        std::string albedoPath, normalPath, mrPath, emissivePath;
        // "rt:<name>"（カメラのレンダーターゲット）を 1 つでも参照しているときの、CameraRenderTargetPool::Version()。
        // 参照していなければ 0。RT が作られた / 作り直された / 消えたらここが食い違い、SRV を張り直す。
        u32 rtVersion = 0;
    };
    // key = (entityID << 16) | submeshIndex。bit 62 = 「描いている最中の RT を黒に差し替えた版」（rt: の自己参照用）。エンティティ削除時の明示破棄は行わない
    // (無効エンティティは次回描画されない=実害なし)。
    // ★ただしシーンが作り直されると話が別。entt::entity は index + version で、
    //   registry.clear() が version を進めるため**同じオブジェクトでもキーが変わり、
    //   毎回新しいブロックを取る**。放置すると Play/Stop とシーン開き直しのたびに
    //   3 個ずつヒープが減り続ける。隣の m_terrainSrvCache と同じく世代で捨てる。
    std::unordered_map<u64, MaterialOverrideSrv> m_materialOverrideSrvCache;
    u32 m_materialOverrideSrvGeneration = 0xFFFFFFFF;
    // 上書きが無ければ 0xFFFFFFFF を返す(呼び出し側は mat->srvBlockIndex 等の既定経路へフォールバック)。
    // シーン世代が変わったら entity id キーの SRV キャッシュを捨てる（毎フレーム無条件に呼ぶ）。
    void SweepSceneGenerationSrvCaches();

    u32 EnsureMaterialOverrideSrv(entt::entity e, u32 submeshIndex, const MeshRenderer& renderer,
                                  const Material* mat, ID3D12GraphicsCommandList* cmdList);

    // .dxmat マテリアルアセット(assets/materials/*.dxmat)のロード/SRV/ホットリロード管理。
    // MeshRenderer::materialAsset が割当てられているサブメッシュはこちらが overrideXxxTexture より優先される。
    std::unique_ptr<MaterialAssetManager> m_materialAssetManager;

    // マテリアルグラフ G2b: .dxmat の "graph" キーを持つ材質のランタイム（パラメータプール・非同期 DXC + PSO・ホットリロード）。
    // 描画は ApplicationRender.cpp の drawEntity が Resolve() で PSO とレコードを引く。使えない / 準備中は従来の代理材質で描く。
    std::unique_ptr<GraphMaterialSystem> m_graphMaterials;

    // 地形レイヤーセット(.terrainlayers)のロード/Texture2DArray ビルド/ホットリロード管理。
    std::unique_ptr<TerrainLayerSetManager> m_terrainLayerSets;

    // 地形 1 体ぶんの t0,t1,t2 連続 3 ディスクリプタ + スプラットの GPU テクスチャ。
    //   [0] レイヤーアルベド配列 / [1] レイヤーサーフェス配列 / [2] この地形のスプラット
    // レイヤー配列はレイヤーセット共有だが、スプラットは地形ごとに違うのでブロックは地形ごとに要る。
    struct TerrainSrvEntry
    {
        u32 blockStart = 0xFFFFFFFF;
        std::unique_ptr<Texture> splatTex;      // R8G8B8A8_UNORM + CPU 焼きミップ
        u32 splatVersion   = 0xFFFFFFFF;        // TerrainSplatMap::Version() の追跡
        u32 splatSize      = 0;
        u32 layerGeneration = 0xFFFFFFFF;       // レイヤーセットのホットリロード検知
        std::string layerSetPath;
    };
    // key = entityID。★シーン世代が変わったら丸ごと捨てる（Play→Stop / シーン切替で
    //   entt が entity id を再利用するため、放置すると「別の地形が前の地形のスプラットを
    //   使い回す」事故になる。ブロックも FreeBlock で返すのでヒープも漏れない）。
    std::unordered_map<u32, TerrainSrvEntry> m_terrainSrvCache;
    u32 m_terrainSrvGeneration = 0xFFFFFFFF;
    // 地形の SRV ブロックを用意して先頭インデックスを返す。使えなければ 0xFFFFFFFF。
    u32 EnsureTerrainSrv(entt::entity e, const Terrain& terrain,
                         ID3D12GraphicsCommandList* cmdList);

    // ランチャーで選んだ/作成したプロジェクトを実行時に読み込む（パス再ポイント + シーンロード）
    void LoadProject(const ProjectInfo& info);
    // エディタUIアイコン(PNG)をSRVへ読み込む（起動時に1度。エンジン側assets基準）
    void LoadEditorIcons(ID3D12GraphicsCommandList* cmdList);
    // シーンの SkyboxSettings に応じて環境キューブを読み込み IBL をベイクする（path 差分で再ベイク）。
    // cmd は記録用。呼び出し側で Execute+WaitIdle されている前提。
    void LoadSkyboxIfNeeded(ID3D12GraphicsCommandList* cmd);
    // 非同期プロジェクトロード: 作成/読込のCPU処理をワーカーで回しローディング表示
    void BeginProjectLoad(const ProjectInfo& info, bool isNew);
    void UpdateProjectLoad(f32 dt);   // 毎フレーム状態機械を進める（!m_loading なら何もしない）
    // ---- ランチャーのサムネイル（<project>/.dx12/thumbnail.png。project/LauncherLogic.h の ThumbnailPath）----
    // 保存したとき / プロジェクトを閉じるとき / 開いて数秒後にまだ無いときに、直近のシーン描画を 640x360 で書く。
    // 実行は次の Update（フレーム境界。ReadbackSceneBgra が要求するため）。force=true は間引かない。
    void RequestProjectThumbnail(bool force);
    void UpdateProjectThumbnail(f32 dt);
    bool        m_thumbRequested = false;
    bool        m_thumbForce = false;
    bool        m_thumbAutoDone = false;
    f32         m_thumbAutoTimer = 0.0f;
    u64         m_thumbLastTick = 0;
    std::string m_thumbAutoRoot;
    void RenderLoadingOverlay();      // ローディングオーバーレイ描画

    // ---- シーンの読み込み（設計書 §3 / §4.7。すべての切替の唯一の経路）----
    // 入口は 3 つだけで、どれも m_loadPipe（SceneLoadPipeline の状態機械 S0〜S6）に要求を出す:
    //   ・ランタイムの切替（Lua loadScene / nextScene / fadeToScene / sceneTransition、Trigger の LoadScene / FadeToScene、
    //     シーケンサーのイベント、ネットの Welcome、トランジションの中間点）= EditorContext::pendingGameLoadPath（要求の受け箱。最後の 1 件が残る）
    //   ・エディタで Play 中の切替（同じ経路。m_engineMode == Playing のとき）
    //   ・エディタでシーンを開く = EditorContext::pendingLoadPath（未保存の確認の後）
    // PumpSceneLoad が毎フレーム（フレーム境界。ProcessFrameBoundaryCommands）受け箱を空にして状態機械を進める:
    //   S0 受付 → S1 旧シーンの破棄 → S2 準備（重いシーンだけ数フレーム: ワーカーのデコード + モデルの先読み）→ S3 登録（テクスチャの Commit）
    //   → S4 構築（SceneSerializer::Load）→ S5 仕上げ（Lua・物理・IBL/PSO の要求）→ S6 最初のフレームを描く → Present 後に End。
    // 軽いシーン（参照アセットが kSceneLoadAsyncThreshold 未満）は S1〜S5 を 1 回の呼び出しで通る（従来の同期ロードと同じ）。
    // S1〜S5 の間（SceneBuilding）は Lua / 物理 / アニメ / AI / ネット / シーケンサーの更新とシーンの描画を止め、覆いの 1 フレームだけを描く。
    void StartSceneLoad(const loading::LoadRequest& req);          // S0（受理できたら S1 の入口まで）
    void PumpSceneLoad(ID3D12GraphicsCommandList* cmdList);        // 毎フレーム
    void SceneLoadDestroyOld(ID3D12GraphicsCommandList* cmdList);  // S1（旧シーンを壊す。従来の順序のまま）
    bool SceneLoadBuild(ID3D12GraphicsCommandList* cmdList);       // S4〜S5（false = 読み込みに失敗）
    bool RuntimeBuild(const std::string& fullPath, const std::string& rel, ID3D12GraphicsCommandList* cmdList);
    bool EditorBuild(const std::string& fullPath, const std::string& rel, ID3D12GraphicsCommandList* cmdList);
    void SceneLoadReveal();                                        // Present の直後（S6）: 最初のフレームを通知して終わる
    void CancelSceneLoad(const char* why);                         // 窓を閉じた / Play を止めた: ジョブを捨てる
    void RecoverSceneLoadAfterException();                         // フレームで例外が出たとき、進行中の読み込みを終わらせる（S6 なら表示、それ以外は取り消し）
    void EditorLoadFailed(const std::string& fullPath, const std::string& rel, const std::string& why);   // エディタで開けなかったときの後始末（保存を止める・MCP へ失敗を返す）
    bool SceneBuilding() const { return m_loadPipe.IsBuilding(); }
    // リサイズを保留しておくか（読み込み中は保留。ただし S4 のあとで保留中のリサイズを通すために覆いを 1 枚はさんでいる間は通す）
    bool SceneLoadBlocksResize() const { return m_loadPipe.BlocksResize() && !(m_sceneLoadJob && m_sceneLoadJob->resizeWindow); }
    void RenderSceneLoadingOverlay();  // ロード中のオーバーレイ（進捗バー付き。ImGui の既存のものが可視のフォールバック）
    // 参照アセット1件をキャッシュへ載せる（先読み / 段階ロードの両方から使う）
    void WarmSceneAssetRef(const SceneAssetRef& ref, ID3D12GraphicsCommandList* cmdList);
    bool IsSceneLoadJobActive() const { return m_sceneLoadJob != nullptr; }
public:
    // 表示側（LoadingOverlay 等）が ILoadListener を登録する口（BeginLoading / EndLoading / 段の変化 / 最初のフレームの Present）。
    loading::SceneLoadPipeline& SceneLoadPipelineRef() { return m_loadPipe; }
private:
    loading::SceneLoadPipeline m_loadPipe;

    // ---- ロード演出（LoadingOverlay。専用スレッドの重ね窓。docs/LOADING_OVERLAY.md）。ApplicationLoadingOverlay.cpp ----
    // m_loadPipe より後ろに宣言する（破棄はこちらが先。Shutdown でも明示的に Detach する）。
    loading::LoadingOverlay m_loadingOverlay;
    loading::LoadingConfig  m_loadingConfig;                  // assets/loading.json（無ければ既定 = gauge）
    loading::OverlayRect    m_loadingOverlayRect{};           // 直近に渡した矩形（変化したときだけ SetViewport）
    loading::LoadOptionStash m_loadOptStash;                  // Lua の表（loadScene(path, {…})）。次のロード 1 回だけ有効
    void InitLoadingOverlay();            // 起動時 1 回（窓・パイプラインができたあと）。loading.json を読み、リスナー登録
    void ReloadLoadingConfig();           // プロジェクトを開き直したときなど（loading.json の読み直し）
    void ShutdownLoadingOverlay();        // 終了時（スレッドを合流）
    loading::OverlayRect ComputeLoadingOverlayRect() const;   // ゲーム領域のスクリーン座標（--background は画面外）
    void SyncLoadingOverlayViewport(bool force);               // 窓の移動・リサイズ・ゲームビューの変化に追従
    void StashLoadOptions(const std::string& rel, const loading::OptionMap& om);   // Lua の表（次のロードだけ）
    void ApplyStashedLoadOptions(const std::string& rel);      // Request の直前。切替先が一致したときだけ overlay へ渡す
    // ---- 非同期シーン先読み（Lua: preloadSceneAsync / scenePreloadProgress）----
    // シーンは切り替えず、参照アセットのキャッシュだけを毎フレーム数 ms ずつ温める。
    // 進み具合を Lua から読めるので、ゲーム側のロード画面が実測で動かせる。
    void UpdateScenePreloadJob(ID3D12GraphicsCommandList* cmdList);
    void CancelScenePreloadJob();   // シーン切替が始まったら捨てる（読む意味が無くなるため）
    f32  GetScenePreloadProgress() const { return m_scenePreloadProgress; }
    std::string GetScenePreloadCurrent() const
    { return m_scenePreloadJob ? m_scenePreloadJob->current : std::string(); }
    // プロジェクト内の【全シーン】が参照するテクスチャを集め、BC 圧縮キャッシュ作りを
    // バックグラウンドで始める。シーンを開くたびに圧縮待ちを食らうのをやめるための仕込み。
    // エディタでプロジェクトを開き終わった直後に 1 回だけ呼ぶ。
    void BeginAssetPrewarm();
    void RenderWhatsNewPopup();       // 版が変わった初回起動だけ「更新内容」モーダルを出す
    // エディタの「Project」「Version Control」ウィンドウ描画（ランチャー閉後）
    void RenderProjectWindow();
    void RenderVersionControlWindow();
    void RenderGitTeamWindow();                // Git チーム窓（editor/panels/GitTeamPanel）への橋渡し
    void RenderGitHubWindow();               // GitHub 窓（editor/panels/GitHubPanel）への橋渡し
    void ServiceGhScreenshot();                // 「不具合を報告」: シーン画面をクリップボードへ（フレーム境界で実行）
    bool m_ghShotRequested = false;
    std::uint64_t m_ghTreeGen = 0;             // 作業ツリーを変える Git 操作が終わった回数（GitHub 窓が環境・一覧を取り直す合図）
    // タイトルバーの X（WM_CLOSE）横取りハンドラ。true=そのまま終了、false=横取りして呑み込んだ
    // （ランチャーに戻した/Playを止めた等）。Window::SetCloseHandler に渡す。
    bool HandleWindowCloseRequest();
    void RenderBuildSettingsWindow();   // 「ビルド設定」窓（構成/開始シーン/出力先 → ビルド実行）
    // git/gh 操作をワーカースレッドで実行（メインスレッドを固めない）。
    // task はワーカー上で走り GitResult を返す。label はバナー表示名。
    // isLogin=true のときは完了時に GitHub ユーザー名を取り込む（ログインポーリング用）。
    // treeChange=true: 作業ツリーのファイル（シーンを含む）が書き換わりうる操作（プル・ブランチ切替・マージ・競合解消）。
    //   開始前に未保存のシーンを保存し、完了後にシーンがディスク上で変わっていれば読み直す（1-E）。
    // 戻り値: ワーカーを起動できたか（実行中・GitHub 窓の書き込み中・保存に失敗したときは false）。
    bool RunGitAsync(const std::string& label, std::function<GitResult()> task, bool isLogin = false, bool treeChange = false);
    void UpdateGitOp();   // 毎フレーム: ワーカー完了を回収して結果を反映
    // ---- MCP の Git ジョブ（M-4。mcp/ApplicationMcpGit.cpp）----
    // 長い操作（push / pull / fetch / checkout / merge / commit / gh_*）を Git ワーカー（RunGitAsync）で走らせ、メインスレッドで git / gh を
    // 同期実行しない。method は遅延応答（完了時に ServiceMcpGitJob が送る）。background:true なら即座に {started, opId} を返し、
    // git_op_status で進捗と結果を読む。GUI の Git 操作・GitHub 書き込みとはワーカーを共有する＝同時には走らない（E_GIT_BUSY）。
    using McpGitTask = std::function<GitResult(nlohmann::json& data, const GitRunOptions& opt)>;
    using McpGitFinish = std::function<void(nlohmann::json& result, const GitResult& r)>;
    struct McpGitJobSpec
    {
        std::string  method;            // MCP method 名（応答・状態に載せる）
        std::string  label;             // バナー表示名（日本語）
        bool         treeChange = false;   // 作業ツリーを書き換える（保存点・シーン読み直し・changedFiles を付ける）
        bool         network    = false;   // ネットワークに出る（時間制限なし・キャンセル可）。false は 10 分の上限
        McpGitTask   task;              // ワーカー上で実行。data へ操作固有の結果を書く
        McpGitFinish finish;            // メインスレッドで result を整える（任意。McpError を投げると失敗応答になる）
    };
    struct McpGitJob
    {
        bool         active = false;
        bool         background = false;
        McpDeferred  reply;             // client==0: 遅延応答なし（background）
        std::string  opId, method, label;
        bool         treeChange = false;
        bool         network = false;
        std::chrono::steady_clock::time_point startedAt;
        std::int64_t startedUnix = 0;
        std::shared_ptr<nlohmann::json> data;   // ワーカーが書く（完了後にメインが読む）
        McpGitFinish finish;
        // 完了後、シーンの読み直しを待っている間
        bool         waitingReload = false;
        int          genBefore = 0;
        int          waitFrames = 0;
        nlohmann::json pending;         // 待っている間の結果
        GitResult    gitResult;
    };
    McpGitJob      m_mcpGitJob;
    nlohmann::json m_mcpGitLast;        // 直近に終わったジョブ {opId, method, ok, finishedAt, result|error}
    std::uint64_t  m_mcpGitSeq = 0;
    // ジョブを始める。method の遅延応答にする（background なら即応答）。排他・Play 中の拒否・保存はここで済ませる。
    void McpGitStart(const McpGitJobSpec& spec, const nlohmann::json& params, nlohmann::json& resp,
                     McpDeferred& deferred, bool& isDeferred);
    void ServiceMcpGitJob();            // 毎フレーム（UpdateGitOp の直後）: 完了したジョブの応答を送る
    void RegisterMcpGitOpsMethods();    // 追加の git_* / gh_*（mcp/ApplicationMcpGitOps.cpp）
    void AdoptGitSnapshot(const GitSnapshot& s);   // ワーカーが作ったスナップショットを UI 用メンバへ写す
    GitRunOptions GitNetOptions();                 // 進捗行とキャンセルを繋いだネットワーク操作の設定
    // ---- Git 段階 2 の画面側（ApplicationGitUi.cpp）----
    struct GitUiState;
    std::shared_ptr<GitUiState> m_gitUi;
    void GitUiAdopt(const GitSnapshot& s);         // スナップショットから変更一覧・ステータスバー・アセットの印を作る
    void UpdateGitUi();                            // 毎フレーム: 補助ワーカー（退避の一覧・シーンのマージ設定）
    void RebuildGitUiEntries();                    // 変更一覧をプロジェクトからの相対へ直し、印・変更ツリーを作り直す
    void ShutdownGitUi();
    void RenderGitChangeTree(const std::string& root, bool busy);
    void RenderGitStashSection(const std::string& root, bool busy);
    void RenderGitSceneMergeSection(const std::string& root, bool busy);
    void RenderGitUiWindows();                     // 差分・履歴・シーンの競合の窓
    void PumpGitUiImages(void* cmdList);           // 差分窓の画像を GPU へ上げる（フレーム先頭）
    int  GitStagedCount() const;
    void CommitStagedOnly(const std::string& root);
    // ---- シーンのディスク上の変化の検知（1-E）----
    struct SceneDiskFile { std::string path; std::uint64_t size = 0; std::int64_t mtime = 0; std::uint64_t hash = 0; bool exists = false; };
    // computeHash=false は stat（サイズ・更新時刻）だけ。毎秒の軽い確認用（ファイルを読まない）。
    std::vector<SceneDiskFile> SnapshotSceneDisk(const std::string& scenePath, const std::vector<SceneDiskFile>* reuse,
                                                 bool computeHash = true) const;
    void RecordSceneDiskBaseline();   // 今ディスクにある内容を「自分が知っている版」として覚える（保存・読み込みの直後）
    // 今のシーンのファイル（本体 + .parts）が、覚えている版からディスク上で変わっているか。
    // サイズと更新時刻を見て、違うときだけ中身のハッシュで確かめる（内容が同じなら基準の更新時刻だけ直して false）。
    // 開いているシーンが無い・基準が無いときは false。
    // outNow があれば、そのとき調べた今のディスクの版を返す（変わっていたときだけ有効）。
    bool SceneChangedOnDisk(std::vector<SceneDiskFile>* outNow = nullptr);
    void UpdateGitSceneSync(f32 dt);  // 毎フレーム: 操作完了・外部変更を見て、読み直す / 確認を出す
    // 作業ツリーを書き換える Git の操作（チェックアウト・マージ・プル・コミット等）の実行中か。
    // 実行中はシーンの保存（Ctrl+S・自動保存・MCP の保存）と Play 開始を止める。
    bool GitTreeOpBusy() const { return m_gitOpRunning && m_gitOpTreeChangeRunning; }
    // 人の保存の直前の確認: ディスク上のシーンが外部で変わっていれば「シーンがディスク上で変わりました」を出して true（保存しない）。
    bool ConfirmSceneNotChangedOnDisk();
    // MCP からの保存・Git 操作を今は受けられないか。受けられないとき true を返し、理由と error_name を埋める。
    //   Git 窓がツリーを書き換える操作を実行中 / シーン変更の確認モーダルが出ている / ディスク上のシーンが外部で変わっている。
    bool McpSceneSaveBlocked(std::string& message, std::string& errorName);
    // Git の操作の前に、開いているシーンだけを保存する（SaveCurrentProject は使わない＝起動シーンを書き換えない）。
    // Play 中は何も保存せず false を返して案内を出す。保存に失敗しても false。
    bool SaveSceneForGit();
    void McpGitRefuseWhileGuiBusy();   // Git 窓が git の操作を実行中なら E_GIT_BUSY（ModeConflict）を投げる
    void McpGitBeforeTreeChange();   // MCP の git 操作（checkout / merge / pull など）の前に、未保存シーンを保存する（Play 中は拒否）
    void RenderSceneDiskChangeModal();
    void ReloadSceneFromDisk(bool backupOwn);
    // 現在のプロジェクトを保存（.dx12proj + 現在シーン）
    void SaveCurrentProject();
    void EnterPlayMode();
    // 「テストクライアント起動」ボタン(フェーズ⑨): 同じ exe を --net-client 付きで別プロセス起動。
    void LaunchNetTestClient();
    void EnterEditorMode();
    // エディタで開いたシーンに GridPlane が無ければ床グリッドを足す。
    // 旧シーンや Grid 未配置のテンプレ(platformer 等)を開いてもグリッドが必ず出るようにする。
    // ゲームモードでは何もしない。Scene に有効な cmdList が設定済みの状態で呼ぶこと。
    void EnsureEditorGrid();
    bool BuildGame();  // 同期版（CLI --build / UI テスト用）。成否を返す（早期 return = 失敗）
    // ---- ゲームビルドの裏ジョブ（ApplicationBuild.cpp。エディタの UI / MCP build_game はこちら）----
    //   入力の取り込みはメインスレッド、書き出しはワーカー。ビルド中は保存済みのディスクの内容が対象。二重起動は拒否。
    bool StartBuildGame(bool fromUi, std::string& errOut);   // 即戻り。実行中なら false
    void PollBuildGame();                                    // 毎フレーム（エディタ）: 完了の通知と後始末
    bool IsBuildRunning() const;
    bool CancelBuildGame();                                  // 実行中なら中止を要求（true）
    nlohmann::json BuildStatusJson() const;                  // MCP get_build_status
    void JoinBuildJob();                                     // Shutdown / 終了前に回収
    bool PrepareBuildInput(struct BuildInput& in, std::string& err);   // メインスレッドだけ（DXC・設定の取り込み）
    std::shared_ptr<struct BuildJob>   m_buildJob;
    // グローバル game.lua をロード（ScriptEngine 再初期化のたびに呼ぶ）。
    // ゲームモードは pak から読むのでディスク存在チェックを迂回する。
    // グローバル game.lua を（再）読み込む。
    // callOnStart=true のときだけ OnStart() を呼ぶ＝「ゲームプレイが始まる」経路
    //（Play 開始 / ランタイムのシーン切替 / 配布ゲームの起動）だけで、
    // プロジェクトを開いただけのエディタでは呼ばない。
    void LoadGameScript(bool callOnStart = false);

    // Lua の loadScene/nextScene/quit/ui コールバックを ScriptEngine に注入（再生成のたび呼ぶ）
    void WireScriptCallbacks();
    // アクティブな CameraComponent をグローバル Camera に同期（Play 開始 / loadScene 後）
    void SyncActiveCameraToGlobal();
    // シーケンサー S1b（core/ApplicationSequencer.cpp）。カットのカメラを優先して「いまのアクティブカメラ」を返す
    // （カットが無ければ isActive の先頭。isActive は書き換えない）。無ければ entt::null。
    entt::entity FindActiveCameraEntity();
    void InitSequencer();                                   // ホストを作ってコールバックと保存フックを結ぶ（Initialize の最後）
    void UpdateSequencers(f32 dt, bool paused);   // フレーム更新から 1 回（Editor 分岐 / Play 分岐のどちらか一方から）
    // カメラエンティティの「親階層込みワールド変換」をグローバル Camera の
    // 位置・yaw・pitch に反映する（親オブジェクトにアタッチしたカメラを追従させる）。
    void ApplyCameraTransformToGlobal(entt::entity camEntity);
    void DoScenePreload(const std::string& assetsRelPath, ID3D12GraphicsCommandList* cmdList);

    std::unique_ptr<Window>         m_window;
    std::unique_ptr<GraphicsDevice> m_graphicsDevice;
    std::unique_ptr<CommandQueue>   m_commandQueue;
    std::unique_ptr<SwapChain>      m_swapChain;
    std::unique_ptr<FrameResources> m_frameResources;
    std::unique_ptr<DescriptorHeap>    m_descriptorHeap;
    std::unique_ptr<DescriptorHeap>    m_dsvHeap;
    std::unique_ptr<RootSignature>     m_rootSignature;
    std::unique_ptr<PipelineState>     m_pipelineState;        // 通常 forward(static, DepthFunc=LESS)
    std::unique_ptr<PipelineState>     m_pipelineStateLEqual;  // SSAO 深度プリパス併用時(static, LESS_EQUAL)
    std::unique_ptr<PipelineState>     m_pipelineStateThumb;   // サムネイル用(static, LESS, R8G8B8A8)
    // 自動インスタンシング用(slot1=MeshInstanceData)。同一メッシュ+同一マテリアルの
    // 連続ドローを 1 回の DrawIndexedInstanced に畳む。PS は Forward_PS を共用。
    std::unique_ptr<PipelineState>     m_pipelineStateInst;
    std::unique_ptr<PipelineState>     m_pipelineStateInstLEqual;
    // ---- 透明 -----------------------------------------------------------------
    // MASK（アルファクリップ）用。PS だけ ForwardMask_PS（clip 入り）に差し替えたバリアント。
    // ★clip を含む PS は early-Z が効かなくなる＝不透明の PSO と混ぜてはいけない。
    //   MASK のマテリアルを持つドローだけがこちらへ来るので、不透明の性能は変わらない。
    std::unique_ptr<PipelineState>     m_pipelineStateMask;
    std::unique_ptr<PipelineState>     m_pipelineStateMaskLEqual;
    std::unique_ptr<PipelineState>     m_pipelineStateInstMask;
    std::unique_ptr<PipelineState>     m_pipelineStateInstMaskLEqual;
    // BLEND（アルファブレンド）用。深度テスト LESS / 深度書き込み OFF / SrcAlpha-InvSrcAlpha。
    // ★深度プリパスの有無に関わらず LESS で正しい（半透明はプリパスから除外されるので
    //   自分の深度がそこに無い。不透明の深度に対しては LESS が正しい遮蔽判定になる）。
    std::unique_ptr<PipelineState>     m_pipelineStateBlend;
    std::unique_ptr<DescriptorHeap>    m_srvHeap;
    std::unique_ptr<ResourceManager>   m_resourceManager;
    // プロジェクト内テクスチャの BC 圧縮キャッシュをバックグラウンドで作る係（エディタのみ）。
    // これが一周し終わっていれば、どのシーンを開いてもブランチを切り替えても圧縮待ちが出ない。
    std::unique_ptr<AssetPrewarmer>    m_assetPrewarmer;
    // プロジェクト独自HLSL(上書き/自作)の実行時コンパイル+ホットリロード。エディタモードのみ生成。
    std::unique_ptr<ShaderManager>     m_shaderManager;
    f32                                m_shaderPollTimer = 0.0f;
    std::unique_ptr<ImGuiManager>      m_imguiManager;
    std::unique_ptr<UiTestHarness>     m_uiTests;              // --ui-tests のときだけ生成
    bool m_uiTestsRequested = false;
    bool m_uiTestsRunAll    = false;
    bool m_uiTestsDeepOnly  = false;   // --ui-tests-deep（超詳細診断だけ走らせる）
    int  m_uiTestsSpeed     = 0;
    int  m_uiTestExitCode   = 0;
    // DPI: SetUiScaleOverride の要求（UI テストのコルーチンは別スレッドで動くので、窓を触る処理は
    // メインスレッドのフレーム先頭で行う＝ここへ置くだけ。-1 = 要求なし、0 = OS の倍率へ戻す）
    std::atomic<float> m_uiScaleRequest{-1.0f};
    int  m_diagModeRequest  = 0;   // 診断からの Play/Stop 要求（0=なし 1=Editor 2=Playing）
    bool m_diagFrameStatsRequest = false;   // 超詳細診断からのフレーム読み戻し要求
    DiagFrameStats m_diagFrameStats;        // 直近の測定結果（Take で valid を落とす）
    std::unique_ptr<PipelineState>     m_skinnedPipelineState;        // 通常 forward(skinned, LESS)
    std::unique_ptr<PipelineState>     m_skinnedPipelineStateLEqual;  // SSAO 深度プリパス併用時(skinned, LESS_EQUAL)
    std::unique_ptr<PipelineState>     m_skinnedPipelineStateMask;        // MASK(skinned, LESS)
    std::unique_ptr<PipelineState>     m_skinnedPipelineStateMaskLEqual;  // MASK(skinned, LESS_EQUAL)
    std::unique_ptr<PipelineState>     m_skinnedPipelineStateBlend;       // BLEND(skinned)
    std::unique_ptr<PipelineState>     m_gridPipelineState;
    // 地形マテリアル（4 レイヤースプラット）。layerSetPath が空でない Terrain だけが使う。
    std::unique_ptr<PipelineState>     m_terrainPipelineState;        // 通常 forward(LESS)
    std::unique_ptr<PipelineState>     m_terrainPipelineStateLEqual;  // 深度プリパス併用時(LESS_EQUAL)
    std::unique_ptr<PipelineState>     m_emissivePipelineState;  // 加算発光（Pfx）GPU instancing 用
    // ---- 発光メッシュ instancing 用 per-instance バッファ（リング=FrameResources::kFrameCount=3）----
    // 自動インスタンシングは 1 フレームで「メイン+深度プリパス+影4カスケード」ぶんの
    // インスタンスを同じリングへ連番で書くので、可視物量 × 6 くらいの余裕が要る。
    static constexpr u32 kMaxInstances = 262144;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_instanceBuffer[3];
    uint8_t*                               m_instanceMapped[3] = {};
    D3D12_VERTEX_BUFFER_VIEW               m_instanceVbView[3] = {};
    u32                                    m_instanceCursor = 0;  // フレーム内 instance 連番（メイン＋プレビュー共有）
    // 速度パス用の per-instance「前フレームのワールド行列」バッファ（slot2, stride=48）。
    // TAA 有効時のみ EnsureInstancePrevBuffer() で遅延確保する（+37MB を使わない人に払わせない）。
    // インデックスは m_instanceBuffer と同じ base/count を共有する＝並びが必ず揃う。
    Microsoft::WRL::ComPtr<ID3D12Resource> m_instancePrevBuffer[3];
    uint8_t*                               m_instancePrevMapped[3] = {};
    D3D12_VERTEX_BUFFER_VIEW               m_instancePrevVbView[3] = {};
    std::unique_ptr<PipelineState>     m_shadowPipelineState;
    std::unique_ptr<PipelineState>     m_shadowPipelineStateInst;   // 影パスのインスタンシング版
    std::unique_ptr<PipelineState>     m_depthPrepassPSOInst;       // 深度プリパスのインスタンシング版
    std::unique_ptr<PipelineState>     m_shadowSkinnedPipelineState;
    // ---- 深度パスの MASK 版（ShadowMask.hlsl。UV を渡して baseColor.a < cutoff を discard）----
    // これが無いと「葉は抜けているのに影は板」になる。影(bias あり)と
    // カメラの深度プリパス(bias なし)で別 PSO が要るので 3 本 × 2 セット持つ。
    std::unique_ptr<PipelineState>     m_shadowMaskPSO;
    std::unique_ptr<PipelineState>     m_shadowMaskPSOInst;
    std::unique_ptr<PipelineState>     m_shadowMaskPSOSkinned;
    std::unique_ptr<PipelineState>     m_depthPrepassMaskPSO;
    std::unique_ptr<PipelineState>     m_depthPrepassMaskPSOInst;
    std::unique_ptr<PipelineState>     m_depthPrepassMaskPSOSkinned;
    // ---- CSM (Cascaded Shadow Maps, 4分割) ----
    static constexpr u32 kNumCascades = 4;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_shadowMap;        // Texture2DArray(ArraySize=kNumCascades)
    std::unique_ptr<DescriptorHeap>    m_shadowDsvHeap;        // 容量 kNumCascades
    D3D12_CPU_DESCRIPTOR_HANDLE        m_shadowDsvHandles[kNumCascades]{}; // スライス毎の DSV
    u32                                m_shadowSrvIndex = 0;    // 配列SRV(1個)
    u32                                m_shadowMapSize = 2048;  // 4096→2048: トップダウンで影は小さく、1/4の帯域で十分
    // ★index は m_shadowMapSize と必ず一致させること（0:1024, 1:2048, 2:4096, 3:8192）。
    //   2048 にしたときここが 2(=4096) のままだったので、**コンボは「4096 (High)」と
    //   表示しているのに実際は 2048** という嘘になっていた（すぐ下の「実サイズ」だけが真実で、
    //   同じ項目を選び直すと突然影が綺麗になる、という紛らわしい挙動）。
    i32                                m_shadowQualityIndex = 1;
    bool                               m_shadowMapDirty = false;
    // 直近で settings.json へ書いた値。変わったフレームだけ書くための控え
    // （VSync と同じ流儀。エンジン設定の窓は値を参照で直接書くだけでコールバックが無い）。
    i32                                m_persistedShadowQuality = -1;
    f32                                m_persistedSplitLambda   = -1.0f;
    f32                                m_persistedBlendBand     = -1.0f;
    f32                                m_persistedDepthBias     = -1.0f;
    // CSM パラメータ（ImGui 編集用）
    f32                                m_cascadeSplitLambda = 0.7f;  // 0=一様, 1=対数（0.5→0.7: 描画距離 400m でも近景の解像度を保つ）
    f32                                m_cascadeBlendBand   = 1.5f;  // 境界ブレンド幅(view深度)
    f32                                m_shadowDepthBias    = 0.0015f; // shadowParams.y: 受光面アクネ/ピーターパン調整
    bool                               m_showCascadeDebug   = false;
    // フレーム毎に計算した結果（描画パス間で共有）
    DirectX::XMFLOAT4X4                m_cascadeViewProj[kNumCascades]{};  // 行優先(world*VP用、非転置)
    f32                                m_cascadeSplitsView[kNumCascades]{}; // 各カスケード遠端 view深度(正値)
    // 各カスケードを包む球の半径[m]。1 テクセルが何メートルかを出すのに使う
    // （= 2*radius / m_shadowMapSize）。0 は「影を描かない」の番兵。
    f32                                m_cascadeRadius[kNumCascades]{};

    // ---- スポット/ポイントライトの影 ----
    // castShadows=true のライトのうちカメラに近い順で固定スロットへ毎フレーム割当（多数灯があっても
    // 上限を超えた分は影なしにフォールバック＝CSMと同じ「固定配列」方針）。
    static constexpr u32 kMaxShadowSpot      = 4;   // スポット影の同時上限
    // ★2→16（2026-11-06）。屋内の天井灯がどれも影を落とさず、壁を抜けて光が漏れていた（Miku Oblivion）。
    //   静的なキューブはキャッシュする（m_pointShadowCache）ので、16 灯でも毎フレーム描き直すのは
    //   「動く物・スキンドが範囲に入っている灯」だけ。VRAM は 512²×6×16×4B = 96MB。
    static constexpr u32 kMaxShadowPoint     = 16;  // ポイント影の同時上限（6面/灯）
    static constexpr u32 kSpotShadowMapSize  = 1024;
    static constexpr u32 kPointShadowMapSize = 512;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_spotShadowMap;   // Texture2DArray(ArraySize=kMaxShadowSpot)
    Microsoft::WRL::ComPtr<ID3D12Resource> m_pointShadowMap;  // Texture2DArray(ArraySize=kMaxShadowPoint*6)。SRVはTextureCubeArrayとして参照
    std::unique_ptr<DescriptorHeap>    m_punctualShadowDsvHeap;  // 容量 kMaxShadowSpot + kMaxShadowPoint*6
    D3D12_CPU_DESCRIPTOR_HANDLE        m_spotShadowDsvHandles[kMaxShadowSpot]{};
    D3D12_CPU_DESCRIPTOR_HANDLE        m_pointShadowDsvHandles[kMaxShadowPoint * 6]{};
    u32                                m_spotShadowSrvIndex  = 0;
    u32                                m_pointShadowSrvIndex = 0;  // 初期化時に spotIndex+1（連番）である前提でRootSig側テーブルを組む
    // フレーム毎のスロット割当結果（影パス描画とCB書き込みの両方で参照）
    DirectX::XMFLOAT4X4                m_spotShadowViewProj[kMaxShadowSpot]{};  // 行優先(world*VP用、非転置)
    entt::entity                       m_spotShadowEntity[kMaxShadowSpot]{};
    u32                                m_numSpotShadowSlots = 0;
    // ポイント影: シェーダ側は距離ベースで比較深度を再構成するので面ごとのVPはCBへ渡さない
    // （描画パス内のローカル変数で完結）。永続する必要があるのは「どの灯がどのキューブスロットか」のみ。
    // ★スロットは「詰めない」。選ばれ続けている灯は同じスロットに居座る＝キャッシュが生き残る。
    //   空きスロットは entt::null。m_numPointShadowSlots は「走査する上限」（= kMaxShadowPoint 固定）。
    entt::entity                       m_pointShadowEntity[kMaxShadowPoint]{};
    u32                                m_numPointShadowSlots = 0;
    // 静的キャッシュ: スロットの中身が前回描いたときと同じなら描き直さない。
    //   key = 灯の位置・range と、範囲に入る描画物の (guid, ワールド行列) のハッシュ。
    //   dynamic = 範囲にスキンド / ノードアニメ / 前フレームから動いた物がある（毎フレーム描く）。
    struct PointShadowCacheSlot { entt::entity e = entt::null; u64 key = 0; bool valid = false; };
    PointShadowCacheSlot               m_pointShadowCache[kMaxShadowPoint]{};
    u32                                m_pointShadowRenderedFaces = 0;   // 統計: 直近フレームで描いた面数（perf_stats 用）
    // エディタレイアウト
    static constexpr f32 kLeftPanelWidth  = 280.0f;
    static constexpr f32 kToolbarHeight   = 68.0f;  // タイトルバー兼メニューバー(~35px) + アイコン列の2段
    // プロジェクトロード時のマテリアルサムネイル事前生成の総数(進捗表示用。UpdateProjectLoadフェーズ4)
    size_t m_matThumbPreloadTotal = 0;
    bool m_isGameMode = false;
    std::unique_ptr<EditorContext> m_editorCtx;
    std::unique_ptr<EditorLayer>   m_editorLayer;
    std::unique_ptr<ModelThumbnailRenderer> m_thumbRenderer;
    bool m_showLauncher = true;  // プロジェクトランチャー表示フラグ

    // ---- 「更新内容」ポップアップ（版が変わった初回起動だけ表示）----
    bool m_showWhatsNew   = false;  // この起動で出すべきか（Initialize で版マーカーと比較して決定）
    bool m_whatsNewOpened = false;  // OpenPopup を1回だけ呼ぶためのラッチ
    std::string m_whatsNewFrom;     // 前回表示した版（shown_version.txt。空 = 初回 / 手動表示）。→ 今の版までをまとめて見せる
    bool m_whatsNewManual = false;  // コマンド「更新内容を表示」で開いた（全履歴・表示済みの記録は書かない）
    bool m_whatsNewForced = false;  // --show-whats-new で開いた（記録は書かない）
    bool m_whatsNewForceReq = false;
    std::string m_whatsNewForceFrom;

    // ---- プロジェクト管理 / バージョン管理(Git) ----
    ProjectInfo m_projectInfo;            // 現在開いているプロジェクト（rootDir 空 = 組み込みパス）
    bool        m_gitChecked   = false;   // git/gh の存在チェック済みか
    bool        m_gitAvailable = false;
    bool        m_ghAvailable  = false;
    std::array<char, 512>  m_gitRemoteBuf{};    // リモート URL 入力
    std::array<char, 256>  m_gitCommitMsgBuf{}; // コミットメッセージ入力
    std::string m_gitOutput;              // 直近コマンドの出力ログ
    bool        m_gitRepoCache = false;   // IsRepo の簡易キャッシュ
    std::string m_gitBranchCache;         // ブランチ名キャッシュ
    std::string m_gitRemoteCache;         // origin URL キャッシュ
    bool        m_gitForceRefresh = false; // 操作直後に git 状態を再取得するワンショットフラグ

    // GitHub ログイン状態（gh）
    std::string m_ghUser;                 // gh ログインユーザー（空=未ログイン）
    bool        m_ghUserChecked = false;  // ログイン状態を取得済みか（重いので一度だけ）

    // GitHub に新規作成するリポジトリ名（初回はプロジェクト名で事前入力、編集可）
    std::array<char, 100> m_gitNewRepoNameBuf{};

    // ブランチ操作
    std::vector<std::string> m_gitBranches;     // ローカル + リモート（origin）のブランチ名
    std::vector<gitparse::GitBranchRef> m_gitBranchRefs;   // 同じ一覧。ローカルにあるか・リモートにしか無いかの区別つき
    std::array<char, 128>    m_gitNewBranchBuf{}; // 新規ブランチ名入力
    // ブランチの名前変更 / 削除（コンボの各行を右クリックすると出るメニューの受け皿）。
    // ポップアップはコンボを閉じてから開く必要があるので、対象と要求を 1 フレーム持ち越す。
    std::string              m_gitBranchOpTarget;    // 操作対象のブランチ名
    std::array<char, 128>    m_gitRenameBranchBuf{}; // 新しい名前の入力
    int                      m_gitBranchOpRequest = 0; // 0=なし 1=名前変更 2=削除 3=マージ
    // マージのダイアログ用。取り込むコミット数は git を 1 回起動して取るので、
    // 毎フレームではなくダイアログを開く瞬間だけ計算してここに置く（-1=不明）。
    bool                     m_gitMergeNoFF = true;   // --no-ff（マージコミットを必ず残す）
    int                      m_gitMergeCount = -1;    // 取り込まれるコミット数

    // ---- 変更一覧の自動追従（ファイルを消したら即座にリストへ反映する）----
    // ★以前は「窓を開いた瞬間」と「git 操作の直後」と「更新ボタン」でしか取り直さなかったので、
    //   エディタの外でファイルを消しても一覧が古いままだった。
    //   git status はプロセス起動なのでメインスレッドで毎フレーム回すとヒッチする。
    //   専用のワーカーで一定間隔だけ回し、結果はフラグ越しにメインが取り込む。
    // 今は専用ワーカー GitStatusService が担当する（ReadDirectoryChangesW + 300ms まとめ待ち、窓が見えている間だけ動く）。
    // メインスレッドは出来上がったスナップショットを m_git* へ写すだけで、git のプロセスは起動しない。
    GitStatusService         m_gitSvc;
    // マージで取り込まれるコミット数の数え直し（git を起動するので別スレッド）。
    // std::future（std::async）は再代入で前の完了を待ってしまうので、結果の置き場を共有して待たずに差し替える。
    // 値は kMergeCountPending（計算中）/ -1（取得できなかった）/ 0 以上（件数）。数え直した後に届く古い結果は、別の置き場に書かれるので混ざらない。
    std::shared_ptr<std::atomic<int>> m_gitMergeCountSlot;
    std::string              m_gitSvcRoot;              // m_gitSvc に渡したルート（プロジェクトが変わったら状態を捨てる）
    bool                     m_gitHasSnap     = false;   // スナップショットを 1 回でも受け取ったか
    bool                     m_gitWinSeen     = false;   // 今フレーム、Git 窓が見えていたか（UpdateGitOp が次フレームで SetActive に渡す）
    bool                     m_gitDetached    = false;
    std::string              m_gitUpstream;
    GitRepoState             m_gitRepoState   = GitRepoState::None;
    bool                     m_gitLfsInstalled = false;  // git-lfs の有無
    LfsInfo                  m_gitLfs;
    bool                     m_gitAutoFetch   = true;    // 5 分ごとの自動フェッチ（設定 git_auto_fetch）
    bool                     m_gitAutoFetchLoaded = false;
    bool                     m_gitUseLfsNew   = true;    // 新規リポジトリで LFS を使う（git-lfs があるとき既定 ON）
    std::string              m_gitStatusError;
    // 進捗とキャンセル（ネットワーク操作）
    std::atomic<bool>        m_gitCancel{false};
    std::atomic<bool>        m_mcpGitCancel{false};      // MCP の Git ジョブ専用の取り消し（git_op_cancel。GUI の m_gitCancel とは分ける）
    std::atomic<bool>        m_gitCkptTimedOut{false};   // 操作の直前の保存点が時間切れ（ワーカーが立て、完了時にトーストを出す）
    std::mutex               m_gitProgMutex;
    std::string              m_gitProgress;              // 直近の進捗行（ワーカーが書く）
    // プッシュ失敗の分類（バナーの案内ボタンに使う）
    gitparse::PushErrorKind  m_gitLastPushError = gitparse::PushErrorKind::None;
    // 100MB 以上のファイルでコミットが止まったときの一覧
    std::vector<GitLargeFile> m_gitLargeBlocked;
    std::vector<GitLargeFile> m_gitLargeWarned;
    bool                     m_gitLfsRenormalize = false;
    // 1-E: ツリーを書き換える操作とシーンの同期
    bool                     m_gitOpTreeChange = false;
    bool                     m_gitOpTreeChangeRunning = false;
    std::vector<GitLargeFile> m_gitPendingLarge;     // ワーカーが書く（done 後にメインが読む）
    std::vector<GitLargeFile> m_gitPendingWarned;
    int                      m_gitPendingExit = 0;
    std::vector<SceneDiskFile> m_sceneDisk;          // 自分が知っているディスク上のシーンの版
    bool                     m_sceneDiskValid = false;
    std::string              m_sceneDiskPath;
    float                    m_sceneStatTimer    = 0.0f;   // 外部変更の確認（stat のみ）を回す間隔のタイマ
    float                    m_sceneGoneRecheck  = -1.0f;  // ファイルが見えなくなったときの再確認までの残り秒（負 = 待っていない）
    bool                     m_sceneGonePending  = false;  // 「ファイルが無い」を 1 回見た（再確認で確定する）
    bool                     m_sceneCheckPending = false;
    // index.lock の案内（時間切れ・キャンセルの後に .git/index.lock が残っているとき）
    std::string              m_gitIndexLock;               // 残っている index.lock のパス（空 = 無い）
    bool                     m_gitIndexLockAsk   = false;  // 削除の確認ダイアログを開く要求
    bool                     m_sceneChangeModal = false;   // 確認待ち（この間は MCP 自動保存を止める）

    // upstream に対する未送信/未取得コミット数（VS の ↑/↓ 表示用。-1=upstream無し/未取得）
    int         m_gitAhead  = -1;
    int         m_gitBehind = -1;
    std::array<char, 512> m_gitCloneBuf{};      // クローン元 URL 入力
    std::vector<GitFileChange> m_gitChanges;    // 変更ファイル一覧（VS の「変更」ツリー用）

    // マージコンフリクト（pull 等で発生）
    bool                     m_gitMergeInProgress = false; // .git/MERGE_HEAD の有無
    std::vector<std::string> m_gitConflicts;               // 未解消ファイルのパス一覧

    // ---- 非同期 git 操作（メインスレッドを固めないためのワーカー） ----
    enum class GitOpStatus { None, Running, Success, Failure };
    std::thread        m_gitThread;
    std::atomic<bool>  m_gitOpDone{false};       // ワーカー→メインの完了フラグ（happens-before バリア）
    std::atomic<bool>  m_gitAbort{false};        // シャットダウン要求（ログインポーリングを早期中断）
    bool               m_gitOpRunning = false;   // メインスレッドのみが触る UI ゲート
    bool               m_gitPendingOk = false;   // ワーカーが書く: 成否
    bool               m_gitOpIsLogin = false;   // ログインポーリング中か（完了で m_ghUser 更新）
    bool               m_gitOpCancellable = false; // 実行中の操作が［キャンセル］できるネットワーク操作か
    std::string        m_gitPendingOutput;       // ワーカーが書く: 出力（done 後にメインが読む）
    GitOpStatus        m_gitOpStatus = GitOpStatus::None; // 直近操作の状態（バナー）
    std::string        m_gitOpLabel;             // 直近操作名（"プッシュ" 等）
    float              m_gitSpin = 0.0f;         // 実行中スピナーのアニメ時間
    bool               m_gitInstallPending = false; // Git インストール中→完了後に m_gitChecked を再評価

    // ---- エディタUIアイコン（ImTextureID=ImU64。0=未読込。EditorContext::icons から参照される）----
    EditorUiIcons m_icons;

    // ---- 非同期プロジェクトロード ----
    std::thread        m_loadThread;
    std::atomic<bool>  m_loadThreadDone{false};
    bool               m_loadThreadRunning = false;
    bool               m_loading           = false;  // ローディングオーバーレイ表示中
    bool               m_loadProjectStarted = false; // LoadProject 発火済みか
    bool               m_loadIsNew         = false;
    int                m_loadSceneWaitFrames = 0;
    f32                m_loadSpinTime      = 0.0f;
    std::string        m_loadStatus;
    ProjectInfo        m_loadInfo;

    // Project 窓の「新規プロジェクト...」「プロジェクトを開く...」で選んだ切り替え先。
    // 未保存のシーンがあれば ConfirmDiscardScene を通してから BeginProjectLoad する（フレーム境界で消化）。
    struct PendingProjectSwitch
    {
        bool        active = false;
        bool        isNew  = false;
        ProjectInfo info;
    };
    PendingProjectSwitch m_pendingProjectSwitch;

    // ---- 段階的シーンロード ----
    struct SceneLoadJob
    {
        std::string              fullPath;    // シーンの絶対パス
        std::string              rel;         // assets 相対パス
        bool                     runtime = false;  // true=Play中の切替 / false=エディタで開く
        std::vector<SceneAssetRef> assets;    // 先読み対象（パス + 色空間/用途）
        size_t                   next  = 0;   // assets の消化位置
        f32                      spin  = 0.0f;
        int                      frames = 0;  // ジョブ開始から進めたフレーム数（0 = UI を出すだけ）
        // 「今なにをしているか」を画面に出すための現在処理中アセット（assets 相対）。
        // 総数と消化数だけだと、1 件に数秒かかる初回の BC 圧縮で固まったように見える。
        std::string              current;
        // 大きいシーンは「UI を出してから」参照アセットを走査する。
        // ★以前は kSceneLoadBigFileBytes を超えると走査そのものを諦めていた（assets が空）。
        //   その結果、いちばん重いシーンに限って進捗が %表示にならず、往復するだけのバーになり、
        //   実測 55 秒のロード中ずっと「フリーズしたのか判別できない」状態だった。
        //   走査は 1MB のシーンで数十 ms しかかからないので、UI を 1 枚出した後に回せば
        //   「固まって見える」ことなく件数が得られる。
        bool                     needsScan = false;
        // 経過時間と残り時間の推定（%だけだと 1 件が重いときに進んでいるか分からない）。
        std::chrono::steady_clock::time_point warmStart{};
        bool                     warmStarted = false;
        // テクスチャの Prepare ジョブを投げたか（設計書 §4.2。投げた後は Commit だけをメインで予算つきで進める）
        bool                     prepStarted = false;
        size_t                   texTotal = 0, modelsDone = 0, modelsTotal = 0;   // 進捗の分母 / 分子（モデルは同期ロード）
        size_t                   texPending = 0;   // まだ Commit されていないテクスチャ（ResourceManager の待ち件数）
        // ---- 状態機械（PumpSceneLoad）が使う ----
        bool                     staged = false;       // 重いシーン: S2/S3 を数フレームに分ける（false = 同じ呼び出しで S4 まで通る）
        bool                     destroyed = false;    // S1（旧シーンの破棄）を済ませたか
        bool                     buildScoped = false;  // 計測の「構築区間」（sceneswitch::BuildBegin）を開いているか
        bool                     buildOk = false;      // S4〜S5 が成功したか（成功したときだけ S6 の入口で m_currentSceneRel を確定する）
        bool                     resizeWindow = false; // S4 のあと、保留中のリサイズを処理するために覆いのフレームを 1 枚はさんでいる間（Run がリサイズを通す）
        std::string              prepareFormat;        // PrepareSceneData が読んだ形式（"json"）
    };
    // ★ロードの要求を受理してから End（最初のフレームの Present）までの間だけ非 null（旧: 重いシーンの段階ロード中だけ）。
    //   「シーンの読み込みが進行中」の判定（MCP の busy / Play の保留 / トランジションの SetHold）はこの有無を見る。
    std::unique_ptr<SceneLoadJob> m_sceneLoadJob;
    // S4 で新シーンを読めたら立つ（S6 で m_currentSceneRel へ確定するまでの間、SaveService の「いまのシーン」の問い合わせにだけ使う）。
    std::string m_loadingSceneRel;
    // 参照アセットがこれ以上あるシーンは分割ロード＋ローディング UI に切り替える。
    // これ未満なら1フレームで終わるので従来どおり同期ロード（画面の一瞬のチラつきを避ける）。
    static constexpr size_t kSceneLoadAsyncThreshold = 8;
    // シーン JSON がこのサイズ以上なら、参照アセットが少なくてもローディング UI を出す
    // （エンティティ数が多いシーンは実体化そのものが重く、無言で固まって見えるため）。
    static constexpr uintmax_t kSceneLoadBigFileBytes = 512 * 1024;
    // 1フレームで先読みに使ってよい時間(ms)。超えたら残りは次フレームへ回す＝UIが動き続ける。
    static constexpr f64    kSceneLoadBudgetMs       = 6.0;
    // 準備が済んだテクスチャの Commit（SRV 確保・UploadRing への転送）に 1 フレームで使ってよい時間(ms)と転送量。超えた分は次フレーム。
    static constexpr f64    kSceneCommitBudgetMs     = 4.0;
    static constexpr u64    kSceneCommitBytesPerFrame = 16ull * 1024 * 1024;
    // 参照のテクスチャへ Prepare ジョブを投げる（既にキャッシュ済み / 準備中は何もしない）。戻り値 = テクスチャ参照の数
    size_t KickTexturePrepare(const std::vector<SceneAssetRef>& refs);

    // ---- 非同期シーン先読み（Lua: preloadSceneAsync）----
    // ★同期版 preloadScene は参照アセットを【1 フレームで全部】読む。重いシーンでは
    //   十数秒メッセージポンプが止まり、ゲーム側のロード画面は 1 枚も更新されない
    //   ＝「前の絵のまま固まった」＝Windows に「応答していません」と言われる。
    //   こちらは SceneLoadJob と同じ「予算つきで少しずつ」の流儀で、シーンは切り替えずに
    //   キャッシュだけ温める。読んでいる間もゲームの OnUpdate と描画が回り続ける。
    struct ScenePreloadJob
    {
        std::string                rel;               // assets 相対のシーンパス
        std::vector<SceneAssetRef> assets;            // 先読み対象（パス + 色空間/用途）
        size_t                     next = 0;          // assets の消化位置
        // 走査(CollectSceneAssetRefs)は 1.4MB のシーンで数十 ms 掛かる。要求されたフレームで
        // 走らせるとゲーム側が「重い呼び出しの前に 1 枚描く」段取りを組めないので、
        // UI が 1 枚出た次のフレームへ回す（SceneLoadJob の needsScan と同じ流儀）。
        bool                       needsScan = true;
        std::string                current;           // いま読んでいるファイル（表示用）
        // ---- 段1: BC 圧縮だけ先にワーカーへ逃がす（キャッシュが冷たいとき用）----
        // BC7 圧縮は 1 枚で数秒かかる。メインスレッドで踏むと予算を付けても【その 1 件】で
        // 1 フレームが数秒になり、結局固まって見える。圧縮は AssetPrewarmer に任せ、
        // 終わってから GPU アップロードだけメインで回す。
        bool   prewarmStarted = false;
        bool   prewarmDone    = false;
        size_t prewarmTotal   = 0;   // ワーカーに渡した枚数（0 = 段1 なし）
        // ---- 段3: テクスチャは Prepare（ワーカー）+ Commit（メイン・予算つき）、モデルは同期（SceneLoadJob と同じ分担）----
        bool   prepStarted = false;
        size_t texTotal = 0, modelsDone = 0, modelsTotal = 0;
        std::chrono::steady_clock::time_point start{};
    };
    std::unique_ptr<ScenePreloadJob> m_scenePreloadJob;   // null = 先読みしていない
    std::string m_pendingScenePreloadAsync;   // Lua preloadSceneAsync の保留分（同時に1本）
    // 先読みが済んだシーン（Lua: isScenePreloaded）。★キャッシュ（テクスチャ・モデル）は追い出せない
    // （SRV 添字が永続である前提＝ResourceManager のコメント）ので LRU の上限は付けない。シーン切替で消えるのは「済み」の印だけ。
    std::unordered_set<std::string> m_preloadedScenes;
    // PSO の先作り（PsoPrewarmTick）の世代。エディタのシーンを開く（m_sceneGeneration と同時）/ ランタイムのシーン切替で増える。
    // ★m_sceneGeneration（MCP の STALE_SCENE 検出用）の意味は変えない。
    int m_psoPrewarmGeneration = 0;
    // 0..1。ジョブが無いときは 1（「読むものが無い」も「読み終わった」も 1）。
    // ★要求を受けた瞬間に 0 へ落とすこと。ジョブはフレーム境界で作るので、
    //   そうしないと要求直後の 1 回だけ 1 が返り、ゲーム側が「もう終わった」と誤解する。
    f32 m_scenePreloadProgress = 1.0f;
    // 1フレームで非同期先読みに使ってよい時間(ms)。SceneLoadJob より少し多めに取る。
    // ロード画面は絵が軽い（黒地に線が数本）ので、10ms 使っても 60fps を保てる。
    static constexpr f64 kScenePreloadBudgetMs = 10.0;

    std::unique_ptr<Camera>            m_camera;
    std::unique_ptr<ConstantBuffer>    m_perFrameCB;
    std::unique_ptr<CommandList>       m_commandList;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_depthBuffer;
    D3D12_CPU_DESCRIPTOR_HANDLE        m_dsvHandle{};
    u32                                m_depthSrvIndex = 0xFFFFFFFFu;  // soft particles 用シーン深度SRV
    // カメラプレビュー専用の深度（固定 480x270）。メインの深度はレンダー解像度に追従して
    // 縮むので、480x270 のプレビューを描くには足りなくなり得る（#16）。
    Microsoft::WRL::ComPtr<ID3D12Resource> m_previewDepthBuffer;
    D3D12_CPU_DESCRIPTOR_HANDLE        m_previewDsvHandle{};
    std::unique_ptr<InputSystem>       m_inputSystem;
    // 物理ハードウェア連携（Arduino / ESP32）。★宣言順注意: m_scriptEngine より前に置く
    // （Lua の hw ハンドルが生ポインタ経由で触るので、ScriptEngine が先に消えるように）。
    std::unique_ptr<hw::HardwareSystem> m_hardware;
    std::shared_ptr<void>              m_hwFlash;     // hw_flash の状態（実体は mcp/ApplicationMcpHardware.cpp）
    std::shared_ptr<hw::HwToolchain>   m_hwToolchain;  // arduino-cli + コアの自動導入（HwToolchainRef で遅延作成）
    std::shared_ptr<void>              m_hwUiRt;       // ハードウェア窓まわりの実行時状態（実体は mcp/ApplicationMcpHardware.cpp）
    std::string                        m_startupToast; // 起動時に積むトースト（サンプル追加の知らせ。エディタが出てから出す）
    struct HwReadPending
    {
        McpDeferred reply;
        std::string device;
        double      endSec = 0.0;      // steady_clock 基準の秒
    };
    std::vector<HwReadPending>         m_hwReads;     // hw_read の遅延応答（メインスレッドのみ）
    std::unique_ptr<Scene>             m_scene;
    // ゲームプレイ中のエンジン汎用イベントバス。Play 開始時 Clear、Update 末尾 Flush。
    // 宣言順注意: m_scriptEngine / m_physicsSystem より前に置く。
    // ~Application() が Shutdown() を経由せず自動デストラクタを走らせる場合、
    // C++ は逆宣言順にデストラクトするため m_eventBus が後に置かれていると
    // ~ScriptEngine()/~PhysicsSystem() が m_eventBus.Clear() を踏んで UAF になる。
    EventBus                           m_eventBus;
    // ゲーム AI（群衆 / Brain）。Play 中だけ Update する。
    // ★宣言順注意: m_scriptEngine より前に置く（~ScriptEngine() → Shutdown() が AiSystem::Clear を呼ぶので、
    //   自動デストラクタの逆宣言順で AiSystem が先に消えると UAF になる）。
    std::unique_ptr<ai::AiSystem>      m_aiSystem;
    std::unique_ptr<ScriptEngine>      m_scriptEngine;
    std::unique_ptr<McpBridge>         m_mcpBridge;   // エディタ専用 AI ブリッジ(TCP)。ゲームでは null。
    std::unique_ptr<VfxEditorPanel>    m_vfxEditorPanel;   // パーティクルエディタ（ツール窓）。ゲームでは null。
    // トランジション窓（シーン切り替え演出の選択 + 専用プレビュー）。ゲームでは null。
    std::unique_ptr<TransitionPreviewPanel> m_transitionPreviewPanel;
    std::unique_ptr<UiEditorPanel>     m_uiEditorPanel;    // UIエディタ（ゲーム内UIの2Dキャンバス編集）。ゲームでは null。
    std::unique_ptr<AnimationEditorPanel>   m_animEditorPanel;        // .uianim タイムライン。ゲームでは null。
    std::unique_ptr<SpriteSheetEditorPanel> m_spriteSheetEditorPanel; // .spranim シート編集。ゲームでは null。
    std::unique_ptr<MaterialEditorPanel>  m_materialEditorPanel;   // マテリアルエディタ（ツール窓）。ゲームでは null。
    std::unique_ptr<MaterialLibraryPanel> m_materialLibraryPanel;  // Poly Havenマテリアルライブラリ(ツール窓)。ゲームでは null。
    // ---- MCP 状態（HandleMcpCommand とフレーム境界の遅延応答で共有）----
    int         m_sceneGeneration = 0;   // open_scene/new_scene のたびに +1。古い entity id 検出用。
    McpDeferred m_mcpModeReply;          // play/stop の遅延応答（モード遷移後に送る）。client=0 で無効。
    McpDeferred m_mcpLoadReply;          // open_scene の遅延応答（ロード完了後に送る）。client=0 で無効。
    McpDeferred m_mcpStepReply;          // step_frames の遅延応答（N フレーム経過後に送る）。client=0 で無効。
    int         m_mcpStepFramesLeft = 0; // step_frames で残り何フレーム回すか。0 で非アクティブ。
    // step の遅延応答へ相乗りするツール（ui_click 等）が足したいフィールド。
    // 「N フレーム回してから返す」という仕組みは同じなので、応答の中身だけ差し替える。
    nlohmann::json m_mcpStepExtra;
    McpDeferred m_mcpGameViewReply;      // screenshot_game_view の遅延応答（1フレーム描画後に送る）。client=0 で無効。
    // ★撮影先の絶対パス（空ならエンジンの CWD へ書く）。ヘッドレス起動では CWD が
    //   書けない場所（C:\Windows\System32 等）になることがあり、その場合 WIC が開けず
    //   撮影ごと失敗する。呼び出し側が path を指定できるようにするための受け皿。
    std::string m_mcpGameViewPath;
    McpFinalShot m_mcpFinalShot;         // screenshot_final の状態（バックバッファ読み戻し）。
    // Q2: ライティング単位（0=従来 / 1=物理）のうち、今 PSO に反映済みの値。切替は UpdateLightingUnits が GPU 待ち 1 回で行う。
    int  m_lightingUnitsApplied = 0;
    bool m_offscreenWasActive   = false;          // 直前のフレームでオフスクリーン撮影中だった（終了時に即時で元の解像度へ戻す）
    std::unique_ptr<LinearCapturePass> m_linearCapture;   // 線形 HDR スクリーンショット（初回の要求で作る）
    std::unique_ptr<RenderTarget>      m_offscreenOutRT;  // オフスクリーン撮影の出力先（LDR。バックバッファと同じ形式）
    // dx12_perceive の状態（null = 受け付けていない）と GPU 側（最初の要求で作る）。
    std::unique_ptr<McpPerceiveJob> m_mcpPerceive;
    std::unique_ptr<PerceptionPass> m_perceptionPass;
    // dx12_set_editor_camera が Play 中にカメラを固定している間 true（アクティブ CameraComponent の
    // 毎フレーム同期を止める）。Play/Stop の遷移と {"release":true} で解除。
    bool m_mcpCameraOverride = false;
    // 直近の Play 中の同期で、ビューをそのカメラの視点へ合わせた CameraComponent のエンティティと、そのとき書いた姿勢。
    // 一時停止中のシーンビューが「まだそのカメラの視点のまま」か（＝自分の枠を描かない）の判定に使う。
    entt::entity m_viewLockCamEntity = entt::null;
    DirectX::XMFLOAT3 m_viewLockPos{0.0f, 0.0f, 0.0f};
    f32 m_viewLockYaw = 0.0f, m_viewLockPitch = 0.0f;

    // ---- Play 中の一時停止（F1 / ツールバー「一時停止」。実体は EditorContext::paused）----
    // ★エディタのカメラ分岐は「右ドラッグしていない＝キャプチャ解除」を毎フレームやるので、
    //   一時停止に入った瞬間のキャプチャ状態を覚えておかないと、再開してもゲームの
    //   マウスルックが死んだままになる（ESC を2回押すまで戻らない）。
    bool m_prevPaused        = false;
    bool m_pausedMouseCapture = false;
    // [D5 dbg-play] 時間倍率の変化検出（記録の timescale イベント用）
    f32  m_prevPlayTimeScale = 1.0f;
    // [D5 dbg-play] Lua debug.line/sphere/box/arrow/text/text2d の受け皿。無効の間は何も溜めない（配布・表示 OFF）
    DebugDrawQueue m_debugDraw;

    // ---- 決定論キャプチャ（#31）------------------------------------------------
    // 「設定を変えずに 2 回撮ると絵が違う」を潰すための一時モード。実測した犯人は 3 つ:
    //   ① ポストの deband ディザ / フィルムグレイン（time 依存。バックバッファの ±1LSB が画面の 66%）
    //   ② TAA のジッタ（毎フレーム位相が回るので m_sceneRT のラスタ結果そのものが動く）
    //   ③ SSGI / ボリュメトリックフォグの時間ジッタ + 履歴蓄積
    // このモード中は time を固定し、②③ の位相カウンタを毎フレーム 0 に戻す。
    // 位相が固定されれば履歴は不動点へ収束するので、N フレーム回してから撮れば再現する。
    // ★止めるのは「レンダラの時間依存」だけ。ゲームのシミュレーション（Play 中の移動 / 物理 /
    //   アニメーション）は止まらないので、厳密に比べたいときは dx12_stop してから撮ること。
    bool m_deterministicCapture   = false;
    int  m_deterministicFramesLeft = 0;
    static constexpr f32 kDeterministicTime = 8.0f;   // 固定する totalTime（0 は「未初期化」と紛れるので避ける）
    std::unordered_map<std::string, uint32_t> m_mcpIdempotency;  // idempotency_key -> 生成済み entityId
    // ---- MCP の Undo（McpUndoRouter は EditorContext::mcpUndo。ここはエンジン側の部品）----
    McpUndoTracker m_mcpUndoTrack;   // 呼び出し 1 回ぶんの値スナップショット
    // フレーム境界で処理する undo / redo / commit / rollback（受けた順に処理する）
    struct McpUndoRequest
    {
        enum class Kind { Undo, Redo, Commit, Rollback } kind = Kind::Undo;
        bool        onlyAi = true;
        McpDeferred reply;
    };
    std::vector<McpUndoRequest> m_mcpUndoRequests;
    // 放置で自動確定するまでの秒数（最後の MCP 活動から。読み取りも活動に数える）
    static constexpr double kMcpTxIdleTimeoutSec = 600.0;
    double McpNowSec() const;
    // method 名 → ハンドラ。EnsureMcpMethodTable() が初回に 1 度だけ組む（#30 / N37 の根治）。
    std::unordered_map<std::string, McpMethodEntry> m_mcpMethods;
    std::string m_mcpManifestHash;   // 表を組んだ時に 1 度だけ計算（ping / describe_mcp_manifest が読む）
    std::unique_ptr<AudioSystem>       m_audioSystem;
    std::unique_ptr<PhysicsSystem>     m_physicsSystem;
    std::unique_ptr<NetworkSystem>     m_networkSystem;   // マルチプレイ（GPU非依存、Play/Stopでも再構築しない）
    std::unique_ptr<NetworkPanel>      m_networkPanel;    // マルチプレイのエディタパネル（状態/設定窓）。ゲームでは null。
    std::string m_pendingNetClientJoin;     // SetNetTestClientJoin で受けた "ip:port"。Initialize 内で1回消費。
    bool        m_virtualInputRequested = false;   // --virtual-input（--background を含む）
    // 実行中に MCP（dx12_imgui_virtual_input）が ON にした仮想入力モードか。起動引数で ON にした物は含まない。
    // AI との接続が切れたまま放置されると人の実入力が効かないままになるので、これだけは自動で OFF に戻す。
    bool        m_virtualInputRuntime = false;
    f32         m_virtualInputOrphanSec = 0.0f;    // MCP が繋がっていない時間（m_virtualInputRuntime のときだけ数える）
    BackgroundOptions m_bgOptions;                 // --background（既定 None）
    bool        m_headless = false;         // --headless: 窓を出さずに MCP だけ開ける
    bool        m_headlessAllowSave = false;// --allow-autosave: ヘッドレスでも自動保存を許す
    int         m_mcpPortRequest = 0;       // --mcp-port: 0 なら既定(8787 から探す)
    std::string m_startupScene;             // --scene: プロジェクトロード後に開く assets 相対パス
    bool        m_startupScenePending = false;
    std::string m_pendingNetClientProject;  // SetNetTestProject で受けたプロジェクトルート。同上。
    bool m_netClientAutoPlayPending = false; // --net-client: プロジェクトロード完了後にPlay(Join)する予約。
    std::unique_ptr<PhysicsDebugRenderer> m_physicsDebugRenderer;
    std::unique_ptr<EditorIconRenderer>   m_editorIconRenderer;
    bool                               m_physicsDebugDraw = false;

    // オフスクリーン描画 + ポストプロセス（WP3）
    std::unique_ptr<DescriptorHeap> m_offscreenRtvHeap;
    std::unique_ptr<RenderTarget>   m_sceneRT;
    std::unique_ptr<PostProcess>    m_postProcess;
    // 画面全体のカスタムシェーダー（CameraComponent::screenShaderPath）。ポストの【後】に走る 1 パス。
    // m_screenShaderRT はその入力（＝ポストの出力先）。表示解像度サイズ（バックバッファと同じ）。
    std::unique_ptr<ScreenShaderPass> m_screenShaderPass;
    std::unique_ptr<RenderTarget>     m_screenShaderRT;
    std::unique_ptr<BloomPass>      m_bloomPass;     // 物理ベースブルーム（ダウン/アップチェーン）
    std::unique_ptr<AutoExposurePass> m_autoExposure; // 自動露出（compute ヒストグラム）
    std::unique_ptr<GodRaysPass>    m_godRaysPass;    // スクリーンスペース ゴッドレイ
    std::unique_ptr<LensFlarePass>  m_lensFlarePass;  // 疑似レンズフレア（ブルームチェーン入力）
    std::unique_ptr<DofPass>        m_dofPass;        // 被写界深度（gather ボケ）
    std::unique_ptr<MotionBlurPass> m_motionBlurPass; // カメラモーションブラー（深度再構成）
    std::unique_ptr<LocalExposurePass> m_localExposurePass; // ローカル露出（UE5 Local Exposure 相当。OFF/恒等ならゼロコスト）
    std::unique_ptr<RenderTarget>   m_distortRT;      // パーティクル歪みバッファ（RG16F、熱ゆらぎ/衝撃波）
    DirectX::XMFLOAT4X4             m_prevViewProj{};       // 前フレームの viewProj（モーションブラー用）
    bool                            m_prevViewProjValid = false;

    // 遅延初回表示: 隠れたまま数フレーム描画→絵が確定してから Show + スプラッシュ Close
    bool m_deferredFirstShow = false;
    int  m_warmupFrames      = 0;
    std::unique_ptr<ParticleSystem> m_particleSystem;  // 加算ビルボードパーティクル（Lua fx API）
    std::unique_ptr<GpuParticleSystem> m_gpuParticles; // GPUパーティクル（compute+indirect、大量粒子用）

    // ---- SSAO（深度プリパス + 深度再構築法線 半球カーネルAO + ブラー）----
    std::unique_ptr<SSAOPass>      m_ssaoPass;                       // AO 生成器
    std::unique_ptr<Texture>      m_ssaoWhiteTex;                   // 1x1 白 R8_UNORM（AO=1.0 ダミー）
    u32                           m_ssaoWhiteSrvIndex = 0xFFFFFFFFu; // 白AOダミー SRV index
    std::unique_ptr<PipelineState> m_depthPrepassPSO;               // 深度プリパス（static, bias なし）
    std::unique_ptr<PipelineState> m_depthPrepassSkinnedPSO;        // 深度プリパス（skinned）

    // ---- Hi-Z オクルージョンカリング（深度プリパスの深度から階層 Z を作る）----
    // ★深度プリパスと前方パスはビット厳密に一致する（同じ m_drawItems / 同じジッタ付き
    //   camVPJ / 同じ LOD）ので、プリパス完了後にピラミッドを建てれば「今フレーム・今の
    //   カメラ」の遮蔽情報になる。前フレーム深度の再投影も 2 フェーズ方式も要らない。
    std::unique_ptr<HiZPass>       m_hiZPass;
    std::unique_ptr<OcclusionCullPass> m_occlusionCull;

    // ---- DXR パストレーサー(地上真値レンダラ。パリティ基盤 Q1a)。既定 OFF・遅延確保（要求が来るまで 1 バイトも確保しない）----
    // 実装は ApplicationPathTracer.cpp / mcp/ApplicationMcpPathTracer.cpp。専用ルートシグネチャ・専用 TLAS。通常の描画経路には触れない。
    std::shared_ptr<PtHost> m_ptHost;
    PtHost& EnsurePathTracerHost();
    void PathTracerTick(ID3D12GraphicsCommandList* cmd);   // PrepareFrame の末尾（TLAS 構築の後）から。PtHost が無ければ即 return
    void PathTracerShutdown();

    // ---- 物理ベース大気 A1（Hillaire 2020）。既定 OFF（Scene の AtmosphereSettings::enabled）。実装は ApplicationAtmosphere.cpp ----
    // enabled になるまで AtmosphereRenderer も確保しない（遅延確保）。OFF の間は描画コマンドが 1 命令も変わらない（決定論スクショ差分 0）。
    std::shared_ptr<AtmoHost> m_atmo;
    bool  AtmosphereEnsure();                          // 初回だけ AtmosphereRenderer を作る。失敗したら false（従来の空のまま）
    bool  AtmosphereActive() const;                    // 今フレーム物理大気を使うか（enabled && 初期化済み）
    bool  AtmosphereWantsEnvironment() const;          // 環境（IBL / DDGI の空）を大気から作るか（enabled && driveIBL）
    void  UpdateAtmosphereTime(f32 dt);                // Application::Update から: 時刻を進め、太陽の向き・色・強度を決める（OFF なら遷移の検出だけ）
    void  AtmosphereRecordFrame(const ViewDesc& view, u32 frameIndex, ID3D12GraphicsCommandList* cmd);   // 主ビューの先頭: LUT 更新 + IBL 増分再ベイク
    bool  AtmosphereSkyUsable(const ViewDesc& view) const;   // このビューの空を大気パスで描くか
    void  AtmosphereDrawSky(const ViewDesc& view, const RenderPassContext& ctx);
    void  AtmosphereDrawAerialPerspective(const ViewDesc& view, const RenderPassContext& ctx, u32 depthSrvIndex);
    void  AtmosphereDrawClouds(const ViewDesc& view, const RenderPassContext& ctx, u32 depthSrvIndex);   // ボリュメトリッククラウド（AP の直後。ApplicationClouds.cpp）
    // 雲の影（影マスク t11 に掛ける）と環境光への焼き込み。どちらも clouds.enabled のときだけ（ApplicationClouds.cpp）
    bool  AtmosphereCloudShadowWanted(const ViewDesc& view) const;
    u32   AtmosphereCloudShadow(const ViewDesc& view, const RenderPassContext& ctx, u32 depthSrvIndex, u32 prevMaskSrvIndex);   // 戻り値 = 新しい影マスクの SRV 番号（失敗時は prevMaskSrvIndex）
    void  AtmosphereCloudsToSkyCube(ID3D12GraphicsCommandList* cmd, u32 frameIndex);   // RecordSkyCube の直後に呼ぶ
    bool  AtmosphereCloudsEnsure();
    void  AtmosphereCloudWind(float outKm[3]);
    bool  LoadAtmosphereEnvironment(ID3D12GraphicsCommandList* cmd);   // LoadSkyboxIfNeeded の先頭から: 大気が環境の元なら焼いて true
    void  AtmosphereShutdown();

    // ---- 仮想ジオメトリ（Nanite 風）P2: .vgeo の読込 + GPU カリング（統計のみ。**描かない**）----
    // 既定 OFF（Scene の VirtualGeometrySettings::enabled）。OFF の間は 1 バイトも確保せず、描画パスにも一切触れない。
    // ON にすると深度プリパスが走り（HZB の入力）、VirtualGeometry コンポーネントを持つエンティティを GPU でカリングして
    // 統計だけを出す（MCP vg_stats / perf_stats.gpuPassMs.vgCull）。プロキシ（MeshRenderer）は従来経路で描かれる。
    // 実装は ApplicationVg.cpp。専用ルートシグネチャ・専用ディスクリプタヒープ（メインの RS / SRV ヒープには触れない）。
    std::unique_ptr<vg::VirtualGeometrySystem> m_vg;
    std::unique_ptr<HiZPass>                   m_vgHiZ;             // 二相 HZB（前フレームの深度 → 二相目で今フレームの深度から作り直す）
    bool                                       m_vgUnavailable = false;   // 初期化に失敗した（GPU 非対応など）。以後は試さない
    bool                                       m_vgHiZHistory  = false;   // m_vgHiZ に前フレームの深度が入っている
    DirectX::XMFLOAT4X4                        m_vgPrevViewProj{};        // 前フレームの（ジッタ付き）VP
    std::unordered_map<u32, DirectX::XMFLOAT4X4> m_vgPrevWorld;         // entity → 前フレームの world（HZB 一相目の再投影用）
    bool VirtualGeometryCullWanted(bool primary) const;   // 設定が ON かつ初期化に失敗していない
    // P3: ラスタの入力（RenderView が深度まわりを渡す）。active でなければ P2 と同じ（カリングだけ）。
    struct VgRasterIn
    {
        bool active = false;
        ID3D12Resource*             depth = nullptr;
        D3D12_CPU_DESCRIPTOR_HANDLE dsv{};
        std::function<void(ID3D12GraphicsCommandList*)> toRaster, toSample;   // 深度の状態遷移（RenderView の追跡に任せる）
    };
    void RunVirtualGeometryCull(ID3D12GraphicsCommandList* cmd, const ViewDesc& view, u32 frameIndex,
                                D3D12_GPU_DESCRIPTOR_HANDLE depthSrvGpu, bool depthReady, const VgRasterIn* raster = nullptr);
    // P3: このフレーム、VG のラスタを回すか（設定 ON + raster + メッシュシェーダ対応 + 初期化済み）。BuildDrawList / RenderView が使う
    bool VirtualGeometryRasterWanted(bool primary) const;
    // P3: VG が描くエンティティ（アセット準備済み）の集合を作る。BuildDrawList が DrawItem::vg を立てるのに使う（ラスタ OFF なら空）
    void VirtualGeometryCollectProxyHide();
    bool VirtualGeometryHidesProxy(entt::entity e) const;
    std::unordered_set<u32> m_vgHiddenEntities;
    bool m_vgSkipProxies = false;    // 主ビューの深度プリパス〜フォワードの間だけ true（影 / TLAS / ピッキングは常にプロキシを見る）
    // 影（2026-11-10）: 太陽の CSM へ VG のクラスタを深度だけで描く。true の間（CSM パスの間だけ）は CSM がプロキシを描かない。
    bool m_vgShadowSkipProxies = false;
    bool VirtualGeometryShadowWanted() const;     // 設定 shadows + ラスタ有効 + VG が描くエンティティがある
    // CSM の全カスケードへ VG を描く（影マップは DEPTH_WRITE で渡す。プロキシ等はもう描いてある）。描いたら true
    bool RunVirtualGeometryShadowCsm(ID3D12GraphicsCommandList* cmd, u32 frameIndex);
    bool m_vgShadowActiveThisFrame = false;
    // 影: このフレームの CSM で VG を描くインスタンス（PrepareVirtualGeometryShadow が作る）と、エンティティ → 「VG を描かないカスケード」のビット
    bool PrepareVirtualGeometryShadow(const DirectX::XMFLOAT3& camPos);
    f32 m_vgShadowCasterCap[4] = {1e9f, 1e9f, 1e9f, 1e9f};   // カスケードごとに VG で描く物の数の上限（三角形の目安から毎フレーム見直す）
    u32 m_vgShadowCasters[4] = {};                          // 統計: このフレーム VG で描く物の数（カスケードごと）
    bool VgShadowDrawsProxy(entt::entity e, u32 slice) const;   // CSM の slice でこのエンティティのプロキシを描くか
    std::vector<vg::VgInstanceInput> m_vgShadowInst;
    std::unordered_map<u32, u32> m_vgShadowSkip;
    u32 m_vgShadowSlice = 0;
    u32 m_vgShadowVgViews = 0;   // 統計: VG が 1 体以上を描くカスケードのビット
    // 自動 cook（MeshRenderer::vgAutoPath）のエンティティがシーンにある。シーンの VG 設定が OFF でもそれらだけは VG で描く
    // （「置くだけで VG」。VirtualGeometryCollectProxyHide が毎フレーム数え直す）。
    bool m_vgAutoPresent = false;
    // 暫定シェーディング / デバッグ可視化（P4 の resolve まで）。描いたら true
    bool DrawVirtualGeometryDebug(ID3D12GraphicsCommandList* cmd, u32 frameIndex, u32 mode, D3D12_CPU_DESCRIPTOR_HANDLE rtv,
                                  u32 w, u32 h, f32 zFar);
    void ShutdownVirtualGeometry();
    nlohmann::json VirtualGeometryStatsJson() const;      // MCP vg_stats / perf_stats の virtualGeometry ブロック
    // ---- 仮想ジオメトリ P4（実装は ApplicationVg.cpp。★データメンバは足さない＝状態は m_vg の中）----
    // (H2) VG 画素の速度 + G-Buffer を書く（速度プリパスが走ったフレームだけ。RenderView が VG の Execute の直後に呼ぶ）
    bool RunVirtualGeometryGBuffer(u32 frameIndex);
    // (H3) 材質 resolve の入力。影 / IBL / クラスタのテーブルは ForwardScenePass と同じ物を中で張る。
    struct VgResolveIn
    {
        u32 frameIndex = 0;
        D3D12_CPU_DESCRIPTOR_HANDLE rtv{};
        u32 width = 0, height = 0;
        D3D12_GPU_VIRTUAL_ADDRESS perFrameCB = 0;
        DirectX::XMFLOAT4X4 viewProjJ{};                  // ラスタと同じジッタ付き VP
        u32 aoSrv = 0xFFFFFFFFu, csSrv = 0xFFFFFFFFu, ssrSrv = 0xFFFFFFFFu, ssgiSrv = 0xFFFFFFFFu;   // RenderSceneMeshes と同じ
    };
    // スカイの後・フォワードの前に呼ぶ。描いたら true（false なら呼び出し側が暫定シェーディングへ縮退する）
    bool DrawVirtualGeometryResolve(ID3D12GraphicsCommandList* cmd, const VgResolveIn& in);
    void VirtualGeometryBindMaterials(ID3D12GraphicsCommandList* cmd);   // 準備済みアセットの材質（テクスチャ）を材質表へ登録
    // エンティティ単位の材質区間（.dxmat / テクスチャ上書き / materialRemap / AO・拡張シェーディングの上書き）。上書きが無ければ VG_NONE
    u32 VgEntityMaterialBase(entt::entity e, const MeshRenderer& mr, u32 assetId, ID3D12GraphicsCommandList* cmd);
    // .dxmat がマテリアルグラフか（VgIneligibleReason に渡す。未読込なら false）
    std::function<bool(const std::string&)> VgGraphPredicate() const;

    // ---- 植生 F1（FoliageLayer + GPU カリング + ExecuteIndirect + 風）。実装は ApplicationFoliage.cpp / mcp/ApplicationMcpFoliage.cpp ----
    // ★FoliageLayer が 1 つも無いシーンでは m_foliage を作らず、描画パスの呼び出し点は FoliageActive() で弾く（未使用シーンは 1 命令も変わらない）。
    std::unique_ptr<foliage::FoliageSystem> m_foliage;
    bool m_foliageUnavailable = false;                 // 初期化に失敗した（.cso が無い等）。以後は試さない
    f32  m_foliageTimeCur = 0.0f, m_foliageTimePrev = 0.0f;   // 風の時間（総時間 / 前フレームの総時間）
    bool m_foliageTimeValid = false;
    u64  m_foliageTimeFrame = ~0ull;
    bool m_foliageHzbValid = false;                    // m_hiZPass に前フレームの深度ピラミッドが入っている
    DirectX::XMFLOAT4X4 m_foliageHzbVP{};              // そのピラミッドを作った時のジッタ付き VP
    bool FoliageActive() const;                        // FoliageLayer が 1 つ以上ある
    bool EnsureFoliageSystem();
    void FoliageBeginAndCull(ID3D12GraphicsCommandList* cmd, const ViewDesc& view, u32 frameIndex, f32 totalTime, bool shadowsOn);
    void FoliageDrawMain(ID3D12GraphicsCommandList* cmd, const DirectX::XMMATRIX& viewProj, bool depthLEqual);
    void FoliageDrawDepth(ID3D12GraphicsCommandList* cmd, const DirectX::XMMATRIX& viewProjJ, bool velocity,
                          const DirectX::XMFLOAT4X4& prevVP, const DirectX::XMFLOAT2& jitterNdc);
    void FoliageDrawShadow(ID3D12GraphicsCommandList* cmd, u32 cascade, const DirectX::XMFLOAT4X4& viewProj);
    void FoliageFillFrameConstants(DirectX::XMFLOAT4* reservedFirst2);   // PerFrame の _clusterReserved[0..1] へ風のフレーム値
    void ShutdownFoliage();
    nlohmann::json FoliageStatsJson() const;           // MCP foliage_stats / perf_stats の foliage ブロック
    void RegisterMcpFoliageMethods();                  // mcp/ApplicationMcpFoliage.cpp
    void RegisterMcpInstanceGroupMethods();            // mcp/ApplicationMcpInstanceGroup.cpp（instance_group）
    void RegisterMcpSceneBackupMethods();              // mcp/ApplicationMcpSceneBackup.cpp（scene_backups: 世代の一覧・復元・設定）

    // ---- GPU 駆動のインスタンス群（設計 docs/SCENE_FORMAT_DESIGN.md §4.2 = 4-3）。実装は ApplicationInstanceGpu.cpp ----
    // ★しきい値（settings.json "instance_gpu_threshold"。0 = 無効）以上の不透明な群だけが GPU 経路に乗る。BuildDrawList は乗った群を DrawItem へ展開せず
    //   m_gpuInst.frame へ積み、描画パスが群ごとに GPU カリング → ExecuteIndirect する。無効 / 乗れない群 / 知覚・パストレーサーの要求フレームは従来の展開。
    GpuInstState m_gpuInst;
    bool GpuInstUsable() const;
    bool GpuInstEnsureSystem();
    void GpuInstBeginFrame(const DirectX::XMFLOAT3& camPos);
    bool GpuInstTakeGroup(entt::entity e, const MeshRenderer& r, const DrawItem& probe, const std::shared_ptr<instgroup::InstanceSet>& set,
                          const DirectX::XMFLOAT4X4& groupWorld, bool moved, const DirectX::XMFLOAT4X4& prevGroupWorld, u64 guid);
    GpuInstGroupRt* GpuInstPrepare(ID3D12GraphicsCommandList* cmd, const GpuInstFrameGroup& fg);
    bool GpuInstCull(ID3D12GraphicsCommandList* cmd, GpuInstGroupRt& rt, const DirectX::XMMATRIX& viewProj, u32 lodBias, f32 texelWorld,
                     const float color[4], bool writePrev, u32 frameIndex, bool mainView);
    void GpuInstExecute(ID3D12GraphicsCommandList* cmd, const GpuInstFrameGroup& fg, GpuInstGroupRt& rt, u32 sub, bool prevStream);
    void GpuInstDrawDepth(const DirectX::XMMATRIX& viewProj, PipelineState* instPSO, u32 frameIndex, u32 lodBias, f32 texelWorld,
                          bool velocityMode, const DirectX::XMMATRIX& prevViewProj, const DirectX::XMFLOAT2& jitterNdc);
    void GpuInstDrawMain(ID3D12GraphicsCommandList* cmd, u32 frameIndex, const DirectX::XMMATRIX& viewProj, bool depthPrepassActive);
    void GpuInstVisitPick(const std::function<void(entt::entity, const DirectX::XMFLOAT4X4&, const DirectX::XMFLOAT3&, f32, u32)>& fn);   // ScenePick のフック
    const std::vector<DrawItem>* GpuInstOverlayItems();   // 輪郭用: 描画リスト + 選択 / ホバー中の GPU 経路の群の展開
    void ShutdownGpuInst();
    nlohmann::json GpuInstStatsJson() const;           // perf_stats の instanceGpu ブロック

    // ---- 水面 W1（WaterBody + 専用パス。不透明の後・半透明の前）。実装は ApplicationWater.cpp / mcp/ApplicationMcpWater.cpp ----
    // ★WaterBody が 1 つも無いシーンでは m_water を作らず、呼び出し点は WaterActive() で弾く（未使用シーンは描画コマンドが 1 命令も変わらない）。
    std::unique_ptr<water::WaterRenderer> m_water;
    bool m_waterUnavailable = false;                   // 初期化に失敗した（.cso が無い等）。以後は試さない
    bool m_waterPhysApplied = false;                   // 今の PSO が物理ライティング単位版か
    u64  m_waterFrameCounter = 0;                      // BeginFrame の呼び出し通し番号（レンダラのフレーム ID）
    u32  m_meshPhase = 0;                              // RenderSceneMeshes の範囲: 0=全部 / 1=不透明（+植生）/ 2=半透明 + グリッド + Pfx（水パスの前後で分ける）
    bool WaterActive() const;                          // WaterBody が 1 つ以上ある
    bool EnsureWaterRenderer();
    // 主ビューの Forward+ の前: 収集 + カリング + パラメータ詰め。戻り値 = 描く水域があるか
    bool WaterBeginFrame(ID3D12GraphicsCommandList* cmd, const ViewDesc& view, u32 frameIndex, f32 totalTime);
    void ShutdownWater();
    nlohmann::json WaterStatsJson() const;             // MCP water_stats / perf_stats の water ブロック
    void RegisterMcpWaterMethods();                    // mcp/ApplicationMcpWater.cpp

    // ---- 反射プローブ（ReflectionProbe。UE の Reflection Capture 相当）。実装は ApplicationReflectionProbe.cpp / mcp/ApplicationMcpReflectionProbe.cpp ----
    // ★ReflectionProbe が 1 つも無いシーンでは、b1 の反射プローブ予約が 0 のまま ＝ フォワードは t33/t34 を 1 テクセルも読まない。
    std::unique_ptr<ReflectionProbeSystem> m_reflProbes;
    void InitReflectionProbes();
    void ShutdownReflectionProbes();
    void SyncReflectionProbes();                                        // 台帳の更新（位置・設定の追従・新顔の焼き待ち・動いたら焼き直し）
    // FillSceneFrameConstants から: b1 の予約 16B（out）を書き、プローブ情報 + テーブルの SRV を張る
    void FillReflectionProbeFrame(DirectX::XMFLOAT4* out, u32 frameIndex);
    void RenderReflectionProbeCaptures(RenderFrameContext& frame);     // 主ビューの後: 焼き待ちのプローブを撮る
    void CaptureReflectionProbe(RenderFrameContext& frame, u32 slot);
    int  RequestReflectionProbeCapture(entt::entity e);                 // null = 全部。戻り値 = 焼き待ちにした数
    nlohmann::json ReflectionProbeStatsJson() const;
    void RegisterMcpReflectionProbeMethods();                           // mcp/ApplicationMcpReflectionProbe.cpp

    // ---- コンタクトシャドウ（同じ深度プリパスを使うスクリーン空間レイマーチ）----
    // 白ダミーは SSAO と共用（どちらも 1x1 R8_UNORM の 1.0）。
    std::unique_ptr<ContactShadowPass> m_contactShadowPass;

    // ---- TAA（速度バッファ + ジッタ + 履歴再投影）----
    // 深度プリパスを MRT 化して速度(RG16F)を書き、ポストチェーンの先頭（トーンマップ前の
    // HDR）で解決する。ジッタは Camera には一切入れない（ピッキング/MCP 投影を壊さないため）。
    std::unique_ptr<TaaPass>       m_taaPass;
    // ---- 時間方向アップスケーラ（off / taa / dlss。renderer/UpscalerPass.h）----
    // DLSS を選び、かつ使える（NVIDIA + ドライバ + SDK 入りビルド）ときだけ働く。使えなければ TAA へ縮退し、
    // 理由を 1 回だけログに出す。DLSS の間は品質モードが内部解像度を決め、空間レンダースケール(render_scale)は使わない。
    std::unique_ptr<UpscalerPass>  m_upscaler;
    bool m_dlssThisFrame     = false;   // PrepareFrame が決める「今フレーム DLSS で解決するか」（ジッタ位相・ミップバイアスもこれに従う）
    bool m_dlssFallbackLogged = false;  // 縮退の理由をログに出したか（モードを変えるとリセット）
    u32  m_postW = 0, m_postH = 0;      // ポスト後段（DLSS 出力以降）の解像度。DLSS でなければ m_renderW/H と同じ
    u32  m_vgLodHeight = 0;             // VG: τ を測った画面の高さ（出力解像度。vg_stats.lodPixelHeight）
    f32  m_texMipBias = 0.0f;           // 今フレームのテクスチャのミップバイアス（b1 の _clusterReserved[8].y）
    // 今フレーム DLSS を使うべきか（設定 + 可用性 + 透視ビュー）。reason は使えない理由（使うなら空）。
    bool DlssWanted(std::string* reason = nullptr) const;
    // 表示側の矩形 (dw,dh) から、アップスケーラ込みの内部解像度とポスト解像度を決める。
    void ComputeRenderSizes(u32 dw, u32 dh, u32& rw, u32& rh, u32& pw, u32& ph);
    // ---- G-Buffer（深度+速度プリパスに相乗り。SSR/SSGI が読む）----
    // R16G16B16A16_FLOAT: xy=oct(ワールド法線) z=roughness w=metallic。
    // 速度 RT と同じ MRT に書くので、速度プリパスが走るときは必ず一緒に書かれる
    // （PSO の RTV 本数を分岐させないため。00-COORDINATION §5.5 の契約）。
    std::unique_ptr<RenderTarget>  m_gbufferRT;

    // ---- 中間バッファ可視化（dx12_render_debug）----
    // ★フォワード PS には 1 行も足していない完全に独立したフルスクリーンパス（N24 対策）。
    //   ポスト前の m_sceneRT へ後掛けするので、dx12_screenshot / render_debug の
    //   readback（= m_sceneRT を読む）に必ず写る（B5 の罠を踏まない）。
    //   カスケード境界 / クラスタのライト複雑度 / フォグの各表示は既存実装があるので
    //   重複させず、render_debug が既存トグルへ振り分ける（入口だけ 1 本化する）。
    std::unique_ptr<RenderDebugPass> m_renderDebugPass;
    u32  m_renderDebugMode       = 0;      // RenderDebugMode（0 = 無効）
    f32  m_renderDebugGain       = 1.0f;
    f32  m_renderDebugDepthRange = 100.0f; // depth 表示のレンジ(m)
    f32  m_renderDebugExposure   = 1.0f;   // ssr/ssgi 表示の露出
    // readback（PNG 化）でトーンマップ/ガンマを掛けない。デバッグ色をそのまま出すため。
    bool m_renderDebugRawReadback = false;
    // render_debug の遅延応答（N フレーム描いてからスクショを撮って返す）
    McpDeferred m_mcpRenderDebugReply;
    int         m_mcpRenderDebugFramesLeft = 0;
    std::string m_mcpRenderDebugPath;    // render_debug の撮影先（同上。空で CWD）
    // 一時的に ON にした機能を元へ戻すためのスナップショット
    struct RenderDebugRestore
    {
        bool valid = false;
        bool taa = false, ssao = false, contactShadow = false, ssr = false, ssgi = false;
        u32  clusterDebug = 0;
        bool cascadeDebug = false;
        int  fogDebug = 0;
        bool rtForceTlas = false;
    } m_renderDebugRestore;
    std::string m_renderDebugModeName;
    std::string m_renderDebugWarnings;   // JSON 配列（応答へそのまま埋める）

    // ---- SSR / SSGI（スクリーン空間反射 + スクリーン空間GI。計画04）----
    // G-Buffer + 深度 + 速度 + 前フレームカラーをレイマーチして、フォワード PS の
    // IBL ブロックで合成する。無効時は 1x1 黒ダミー(RGBA16F)を t16/t17 に貼れば寄与ゼロ。
    std::unique_ptr<ScreenSpaceGiPass> m_screenSpaceGi;

    // ---- DXR レイトレーシング（計画09 Step 1〜3）----
    // ★ルートシグネチャ / b1 / RTV ヒープの増分はゼロ。
    //   RT サン影は既存のコンタクトシャドウ枠(t11)、RT-AO は既存の SSAO 枠(t8) へ書くだけ。
    //   DXR 非対応 GPU では m_dxrEnabled=false のままで、既存の白 1x1 ダミーが貼られる
    //   ＝フォワード PS は 1 行も変わらない。
    std::unique_ptr<RaytracingScene> m_rtScene;      // BLAS キャッシュ + TLAS
    std::unique_ptr<RtScreenPass>    m_rtScreenPass; // RT影 / RT-AO / RTデバッグ
    std::unique_ptr<RtReflectionPass> m_rtReflection; // RT 反射（R2）。SSR と合成して t16 へ
    // compute スキニング（計画09 Step 4）。スキンドの変形後頂点を書き出して BLAS の入力にする。
    // これが無いとスキンドは TLAS に入れられず、キャラだけ RT 影 / RT-AO の対象外になる。
    std::unique_ptr<SkinningCompute> m_skinningCompute;
    // DDGI（計画09 Step 6）。world-space の拡散間接光。既定 OFF。
    // ★inline RayQuery とバインドレス（SM6.6 Dynamic Resources）の両方が要る。
    //   どちらか欠ける GPU では作られず、絵は導入前と完全に一致する。
    std::unique_ptr<DdgiVolume> m_ddgi;
    bool m_dxrEnabled = false;                       // 6 段ゲートを全部通ったか
    int  m_rtSceneGenSeen = -1;                      // BLAS キャッシュ無効化用（N30 と同じ理由）
    // ---- TLAS 再利用（静止シーンで毎フレーム再構築を省く）----
    // BuildDrawList が走査のついでに作る「TLAS に入る内容」のハッシュ。ワールド行列・
    // メッシュ・ジオメトリ版・マテリアルの SRV を混ぜる。★カメラ位置は混ぜない
    // （距離ソートは上限超過時の間引きにしか効かず、間引き中は RaytracingScene 側が
    //   cacheable=false を返して毎フレーム組み直しになるため）。
    u64  m_rtContentHash      = 0;
    bool m_rtContentHashValid = false;   // false = 今フレームは計算していない（＝必ず組み直す）
    u32  m_rtSkinnedItems     = 0;       // TLAS 対象のスキンド DrawItem 数。>0 なら TLAS 丸ごとの再利用はしない
    // スキンドの「誰がいるか」（数・エンティティ・メッシュ。ワールド行列は含めない）。
    // 静的キャッシュの鍵 m_rtContentHash には混ぜない（スキンドは毎フレーム書き直すので静的の鍵を汚さない）。
    u64  m_rtSkinHash         = 0;
    u32  m_rtDynamicItems     = 0;       // 動的側（スキンド / ノードアニメ / 動いた物）の DrawItem 数。>0 なら TLAS 丸ごとの再利用はしない
    // 「動いたか」の判定用。TLAS 候補を走査した順に (識別ハッシュ, ワールド行列ハッシュ) を持つ。前フレームと突き合わせる。
    std::vector<std::pair<u64, u64>> m_rtPrevItemIds, m_rtCurItemIds;
    u64  m_rtBuiltHash        = 0;       // 現在の TLAS を建てたときのハッシュ。0 = 使い回し不可
    // このフレームで RT サン影が実際に走ったか。CSM 側の排他描画（skipRtCovered）と
    // フォワードの min() 合成が食い違わないよう、判定は必ずこの 1 変数を見ること。
    bool m_rtShadowActiveThisFrame = false;
    // このフレームでスキンドが TLAS に入ったか（compute スキニングが動いたか）。
    // ★IsRaytracedItem() へ渡す値。CSM 側と TLAS 側で必ず同じものを見ること。
    bool m_rtSkinnedActiveThisFrame = false;
    // このフレームで DDGI が実際にフォワードへ効いたか（t22 が黒ダミーでなく、
    // ddgiOrigin.w > 0 で送られたか）。「ON にしたのに絵が変わらない」の答えを
    // get_dxr の stats.ddgiActive で名指しするための 1 変数。
    bool m_ddgiActiveThisFrame = false;

    std::unique_ptr<Texture>       m_ssBlackTex;                    // 1x1 黒 RGBA16F ダミー
    u32                            m_ssBlackSrvIndex = 0xFFFFFFFFu;
    std::unique_ptr<PipelineState> m_velocityPSO;          // 深度+速度（static）
    std::unique_ptr<PipelineState> m_velocityPSOInst;      // 深度+速度（instanced）
    std::unique_ptr<PipelineState> m_velocityPSOSkinned;   // 深度+速度（skinned, t12=前ボーン）
    // 深度+速度プリパスの MASK 版（ShadowMask 相当を速度パスでもやる）。
    // ★無いと TAA 有効時だけ「葉の隙間の背後が真っ黒」になる（板の深度が書かれるため）。
    std::unique_ptr<PipelineState> m_velocityMaskPSO;
    std::unique_ptr<PipelineState> m_velocityMaskPSOInst;
    std::unique_ptr<PipelineState> m_velocityMaskPSOSkinned;
    DirectX::XMFLOAT4X4 m_prevViewProjNoJitter{};          // 前フレームの「ジッタなし」viewProj
    bool                m_prevViewProjNJValid = false;
    // 前フレームの frameIndex（SkinningBuffer の「前フレームのスロット」を指すため）。
    // GetCurrentBackBufferIndex() の巡回順は DXGI 仕様上保証されないので明示記録する。
    u32                 m_prevFrameIndex = 0;
    bool                m_prevFrameIndexValid = false;
    DirectX::XMFLOAT2   m_taaJitterNdc{};                  // 現フレームの NDC ジッタ

    // ---- レンダー解像度 / 表示解像度の分離（#16）--------------------------------
    // シーン系の RT（sceneRT / 深度 / SSAO / コンタクトシャドウ / TAA / G-Buffer /
    // SSR・SSGI / ブルーム / DoF / ゴッドレイ / 歪み）は **すべて m_renderW x m_renderH**。
    // シーンは常に「その RT の全面 (0,0,renderW,renderH)」へ描く（サブ矩形描画は廃止）。
    // 表示位置＝エディタのビューポート矩形は uber パス以降だけの関心事。
    //   → ポストの uvOfs/uvScl が定数 0,0,1,1 になり、7 パスから引数が消えた。
    //   → DoF / ゴッドレイの「半解像度サブ矩形を vpLeft/2 で作る」オフバイワンも消えた。
    f32  m_renderScale = 1.0f;      // settings.json "render_scale"（0.25〜1.0）。1.0 で従来と同一
    u32  m_viewSizeW = 0;           // --view-size / set_view_size。0 でない間、レンダー解像度をこの値に固定（0 = 従来どおり）
    u32  m_viewSizeH = 0;
    u32  m_renderW = 0;             // 現在確保されているレンダー解像度（0 = 未初期化）
    u32  m_renderH = 0;
    // ドッキング分割のドラッグ中に毎フレーム RT を作り直すと WaitIdle でカクつくので、
    // 「同じサイズが数フレーム続いたら」確定させる（renderScale 変更とウィンドウリサイズは即時）。
    u32  m_pendingRenderW = 0;
    u32  m_pendingRenderH = 0;
    u32  m_renderResizeSettle = 0;
    bool m_renderResFlush = false;
    static constexpr u32 kRenderResizeSettleFrames = 3;
    // BuildDrawList() が PrevWorldMatrix を更新するか（TAA 有効時のみ。10万体の
    // emplace_or_replace を TAA を使わない人に払わせないため）。
    bool                m_trackPrevWorld = false;

    // ---- クラスタードライティング（Forward+）----
    // 旧「点光源 8 灯 / スポット 8 灯」の cbuffer 固定配列を撤廃し、
    // StructuredBuffer + クラスタ別ライトリスト（16x9x24=3456 クラスタ）へ移行した。
    // 無効時（正射カメラ / カメラプレビュー / render_clustered=0）は
    // 「先頭 64 灯を総当たり」フォールバックで動く（旧 8 灯より緩い）。
    std::unique_ptr<ClusteredLightCulling> m_clusteredLighting;
    bool m_clusteredEnabled  = true;   // settings.json "render_clustered" で A/B 可
    // 深度プリパスを他機能と無関係に単独で ON にする A/B スイッチ（計画10 A2）。
    // settings.json "render_depth_prepass" / MCP dx12_set_depth_prepass。
    // 「そのシーンでオーバードローがどれだけあるか（＝オクルージョンの余地）」を
    // SSAO 生成コストを混ぜずに測るためだけに存在する。既定 OFF ＝従来と完全に同じ経路。
    bool m_forceDepthPrepass = false;
    // Hi-Z オクルージョンカリング。settings.json "render_occlusion_culling" /
    // MCP dx12_set_occlusion。既定 OFF ＝従来と完全に同じ経路。
    // ★深度プリパスが前提（プリパスの深度からピラミッドを作るため）。ON の間は
    //   useDepthPrepass に OR で入る。
    bool m_occlusionCulling  = false;
    // 直近フレームで「Hi-Z を除いても深度プリパスが要求されていたか」。
    // ★診断用。false のときにオクルージョンを ON にすると、オクルージョンのためだけに
    //   プリパスが走って描画コールが増える＝損をする。憶測でなく実測を出すために、
    //   Render() が毎フレーム実際の判定結果をここへ書く。
    bool m_diagPrepassWithoutHiZ = false;
    bool m_diagOcclusionActive   = false;   // 直近フレームで実際にカリングが走ったか
    u32  m_clusterDebugMode  = 0;      // 0=off / 1=ライト複雑度ヒートマップ / 2=クラスタ境界
    // 毎フレームのライト収集バッファ（再確保を避けるためメンバで使い回す）
    std::vector<ClusteredLightCulling::LightGPU> m_clusterLights;
    // 上限（kMaxSceneLights）を超えて捨てた灯の数（CollectLightsAndDecals が書き、主ビューが警告に使う）と、
    // 警告を 1 回だけにする状態。副ビュー側（先頭 64 灯に入れなかった灯）はビュー名ごとに 1 回だけ。
    u32 m_lightsDroppedPoint = 0, m_lightsDroppedSpot = 0;
    lightbudget::OnceWarn m_warnSceneLights;
    std::unordered_set<std::string> m_warnedFallbackViews;

    // ---- ボリュメトリックフォグ（froxel。計画06）----
    // シャドウ + クラスタカリングの直後に compute 3 パスで 160x90x64 の 3D テクスチャを作り、
    // パーティクル描画の直前にフルスクリーン 1 枚をブレンド合成する。
    // メインのルートシグネチャにも PerFrameConstants(b1) にも触らない ＝ RTV 消費 0。
    std::unique_ptr<VolumetricFogPass> m_volumetricFogPass;

    // ---- デカール（クラスタードフォワードデカール。計画06 D1〜D5）----
    // クラスタカリングの直後にデカールをビニングし、フォワード PS が
    // kSlotClusterSRV テーブルの t18..t21 から読む（ルートシグネチャの増分 0）。
    std::unique_ptr<DecalSystem> m_decalSystem;
    // シーン設定 decalAtlas の解決キャッシュ。パスが変わったときだけ SRV を貼り直す。
    std::string m_decalAtlasLoaded;
    u32         m_decalAtlasSrvIndex = 0xFFFFFFFFu;
    // t21 の SRV を「宛先へ作り直す」ために実体が要る（ディスクリプタのコピーは
    // シェーダ可視ヒープからは不正）。ResourceManager のキャッシュが所有者。
    Texture*    m_decalAtlasTex      = nullptr;
    bool        m_decalSrvDirty      = true;

    // ---- スポットのクッキー / IES（LightCookieSystem。slot11 テーブルの t31 / t32）----
    std::unique_ptr<LightCookieSystem> m_lightCookies;
    // ---- ローカル光のコンタクトシャドウ（ContactShadowPass の RGBA8 の G/B/A に割り当てた灯。影スロットを持つ灯が先）----
    entt::entity      m_contactLocalEntity[3]{entt::null, entt::null, entt::null};
    DirectX::XMFLOAT4 m_contactLocalPosRange[3]{};   // world 位置 + range
    u32               m_contactLocalCount = 0;
    u32               m_contactLocalSrv   = 0xFFFFFFFFu;   // 今フレーム ContactShadowPass が出した SRV（t11 がこれのときだけ PS が G/B/A を読む）
    void SyncLightCookies();          // 毎フレーム: 要求の集計 → 増えたときだけ WaitIdle して作り直す（BeginFrame の前）
    void BuildContactLocalLights(bool on);   // 影スロット確定後に G/B/A へ灯を割り当てる
    // 毎フレームのデカール収集バッファ（再確保を避けるためメンバで使い回す）。
    // sortOrder 昇順に並べてから GPU へ送る＝重ね順が「下から上へ」で決まる。
    struct DecalEntry { int sortOrder; DecalSystem::DecalGPU gpu; };
    std::vector<DecalEntry>            m_decalEntries;
    std::vector<DecalSystem::DecalGPU> m_decalGpu;

    // IBL 環境マップ（irradiance/prefiltered/BRDF LUT）+ 任意スカイボックス
    std::unique_ptr<IBLBaker>       m_iblBaker;
    std::unique_ptr<SkyboxRenderer> m_skyboxRenderer;
    std::unique_ptr<Texture>        m_envCubeTex;      // 環境キューブ本体（リソース保持）
    u32   m_giDebugStage      = 0;                     // set_gi_mode の debugStage（0 = 全部。保存しない）
    u32   m_envCubeSrvIndex   = 0xFFFFFFFFu;           // 環境キューブの TextureCube SRV index
    bool  m_iblReady          = false;                 // baking 完了し SRV 有効
    float m_iblIntensity      = 1.0f;
    float m_skyboxIntensity   = 1.0f;
    bool  m_drawSkybox        = true;
    std::string m_loadedSkyboxPath;                    // 二重ロード防止
    bool  m_skyboxDirty       = false;                 // エディタでパス変更時に再ベイク要求

    // ---- IBL セットの LRU（設計書 §4.4。最大 3 セット。シーン切替で同じ環境へ戻るとき焼き直さない）----
    //   アクティブなセットの環境キューブは m_envCubeTex / m_envCubeSrvIndex。アクティブでないセットの物はここへ退避する
    //   （セットを上書きするまで生かす）。ResolveSkybox / CommitIblBake / ActivateIblSet が管理する。
    IblSetCache              m_iblCache;
    std::unique_ptr<Texture> m_iblParkedEnvTex[IblSetCache::kMaxSets];
    u32                      m_iblParkedEnvSrv[IblSetCache::kMaxSets] = {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu};
    u64                      m_iblTick = 0;
    bool                     m_skyboxAllowCache = false;   // シーン切替の同期要求のときだけキャッシュを使ってよい（明示の再ベイクは必ず焼き直す）
    struct SkyPrepare;                                     // HDR/EXR のデコード + ハッシュを回している job（ApplicationScene.cpp で定義）
    std::shared_ptr<SkyPrepare> m_skyPrep;
    enum class SkyAction { None, NeedBake };
    void StartSkyPrepare(const std::string& path, const std::string& ext);   // HDR/EXR の準備 job を（まだ無ければ）始める
    SkyAction ResolveSkybox();                          // CPU だけ。キャッシュヒットなら切り替えて None、焼く必要があれば NeedBake
    void RequestSkyboxSync();                              // シーン切替: パスを消さずに「環境が合っているか確認して」と頼む（同じなら何もしない）
    void ForceSkyboxRebake();                              // 明示の再ベイク（エディタ操作・MCP）。キャッシュを使わず焼き直す
    int  AcquireIblBakeTarget();                           // 焼き込み先のセットを選び、baker へ伝える
    void CommitIblBake(int set, u64 key, bool cacheable, std::unique_ptr<Texture> envTex, u32 envSrv);
    void ActivateIblSet(int set);                          // 焼かずに切り替え（キャッシュヒット）
    void ReleaseIblEnvResources();                         // 終了時: 退避中の環境キューブをすべて返す

    // カメラプレビュー（選択カメラ視点を小窓表示）。専用 RT + 専用 per-frame CB。
    std::unique_ptr<RenderTarget>   m_cameraPreviewRT;
    std::unique_ptr<RenderTarget>   m_cameraPreviewLdrRT;  // プレビュー表示用(トーンマップ済みLDR)
    std::unique_ptr<ConstantBuffer> m_previewFrameCB;
    std::unique_ptr<SplitScreenState> m_split;   // 画面分割（ScriptEngine が req を共有。~ScriptEngine の後に壊す＝Shutdown で明示 reset）

    // 2D スプライト / ゲーム内 UI 描画（WP4 / WP7）
    std::unique_ptr<SpriteRenderer> m_spriteRenderer;

    // ゲーム内 UI（Lua 即時モード）コマンドバッファ（WP7）
    struct UICommand
    {
        enum class Type { Text, Button, Image, Rect } type = Type::Text;
        float x = 0, y = 0, w = 0, h = 0, size = 24.0f;  // Rect では size=角丸半径
        float r = 1, g = 1, b = 1, a = 1;
        std::string text;  // text 内容 / button ラベル / image パス
    };
    std::vector<UICommand>          m_uiCommands;     // 今フレームの UI 描画要求
    std::unordered_set<std::string> m_pressedButtons; // 前フレームに押されたボタンのラベル

    // ゲーム内 retained-mode UI（UICanvas/UIRect/UIImage/UIText/UIButton の
    // レイアウト解決・描画・入力）。ImGui DrawList 経路で GPU リソースは持たない。
    std::unique_ptr<UISystem> m_uiSystem;

    // タイムライン製 UI アニメ(.uianim)とスプライトシート(.spranim)の再生。
    // UISystem と別なのは、SpriteAnimator が UI ではない Sprite2D にも効くため
    // （##GameUI 描画時にしか回らない UISystem に置くと 2D スプライトへ届かない）。
    std::unique_ptr<UiAnimRuntime> m_uiAnimRuntime;

    // シーケンサー（.dxseq）。文書・エディタの非破壊スクラブ・Play 中の再生・描画側への出力。core/SequencerHost.h
    std::unique_ptr<seqhost::SequencerHost> m_sequencer;

    // シーントランジション（WP9）
    std::unique_ptr<SceneTransition> m_sceneTransition;
    std::string                      m_transitionTargetScene;  // 中間点でロードする assets 相対パス（空=ロード無し）
    std::vector<std::string>         m_pendingScenePreloads;   // Lua preloadScene の保留分（cmdList のあるフレーム境界で処理）

    // プロジェクトの既定トランジション（エディタの「トランジション」窓で選ぶプリセット）。
    // settings.json の "scene_transition_type" / "scene_transition_dur" に保存され、
    // BuildGame が settings.json を配布物へ同梱するので配布ゲームでもそのまま出る。
    // 型を指定しない経路（Lua の sceneTransition / Trigger の FadeToScene）が参照する。
    // ★既定秒は 1.0。0.6 秒では「切り替わった」と認識する前に終わり、演出の形も読み取れない。
    int m_defaultTransitionType = 0;      // TransitionType の値。既定 0 = 暗転
    f32 m_defaultTransitionDur  = 1.0f;   // 「閉じる→開く」の合計秒
    void LoadTransitionPrefs();           // settings.json から上の 2 つを読み直す

    // シーンフロー（WP6）
    std::unique_ptr<SceneFlow> m_sceneFlow;
    GameClock                          m_gameClock;
    // R4: サブシステムの束。★宣言位置は旧 m_actionMap の位置のまま（メンバ破棄の順序を保つ。Shutdown では reset しない。
    //   GPU リソースを持つ State を足すときは Shutdown の元の位置で Sub<X>().foo.reset() する。docs/REFACTOR_MAP.md の R4 節）
    std::unique_ptr<SubsystemSet, SubsystemSetDeleter> m_sub;
    ActionMap                          m_actionMap;   // キー割り当て（アプリ寿命）
    // Play 1 回ぶんの記録（人間の操作 + ログ + カメラ/FPS サンプル）。
    // Stop 後も次の Play まで残す＝遊び終えてから MCP で取りに来られる。
    PlaySession                        m_playSession;
    bool                               m_isRunning = false;
    u32                                m_framesSinceStart = 0;

    // エディタ/プレイモード
    EngineMode m_engineMode = EngineMode::Editor;
    EngineMode m_pendingMode = EngineMode::Editor;
    bool m_modeChangeRequested = false;
    bool m_editorWas2D = false;  // 2Dビューモードのトグル検出（OFF復帰で透視へ戻す）
    struct CameraSnapshot {
        DirectX::XMFLOAT3 position;
        f32 yaw;
        f32 pitch;
        // Lua の camera:setMoveSpeed / setMouseSensitivity はエディタのフライカメラと
        // 同じ値を書き換える。退避しておかないと Stop 後もゲームが設定した速度のまま残る。
        f32 moveSpeed;
        f32 mouseSensitivity;
    } m_cameraSnapshot{};

    // 2D⇆3D ビュー切替時の 3D カメラ退避。2D は正射＋正面固定で位置を強制するため、
    // 退避しておかないと 3D に戻した時に視点が壊れる（位置/向きが 2D のまま残る）。
    CameraSnapshot m_cam3DSnapshot{ { -14.7f, 9.6f, -9.0f }, 0.0f, 0.0f };
    bool m_has3DSnapshot = false;

    // OnPlayStart 直後に Lua が変更した値をエディタ配置値で打ち消すための即時上書き用スナップショット。
    // Stop 時の完全復元には使わない（そちらは m_playSceneJson 経由）
    struct EntitySnapshot {
        DirectX::XMFLOAT3 position;
        DirectX::XMFLOAT3 rotation;
        DirectX::XMFLOAT3 scale;
        DirectX::XMFLOAT4 quaternion;
        bool useQuaternion;

        bool      hasRigidBody = false;
        RigidBody rigidBodyData;

        bool             hasPointLight = false;
        PointLight       pointLightData;
        bool             hasDirectionalLight = false;
        DirectionalLight directionalLightData;
        bool             hasSpotLight = false;
        SpotLight        spotLightData;

        bool  hasMeshRenderer = false;
        float materialMetallicOverride  = -1.0f;
        // 透明のオーバーライド（Play 中に Lua/MCP で変えても Stop で編集時の値へ戻す）
        int   alphaModeOverride   = -1;
        float alphaCutoffOverride = -1.0f;
        float alphaOpacity        = 1.0f;
        // 自己発光のオーバーライド（透明と同じ理由。Play 中に光らせても Stop で編集時へ戻す）
        DirectX::XMFLOAT3 emissiveColorOverride{-1.0f, -1.0f, -1.0f};
        float emissiveIntensityOverride = -1.0f;
        ShadingExtOverride shadingOverride;   // 拡張シェーディングの上書き（Play 中に変えても Stop で編集時へ戻す）
        float aoStrengthOverride = -1.0f;   // マテリアル AO の強さの上書き（Play 中に変えても Stop で編集時へ戻す）
        float materialRoughnessOverride = -1.0f;
    };
    std::unordered_map<std::string, EntitySnapshot> m_editorSnapshots;

    // Play 開始時のシーン全体スナップショット（Stop 時の復元用）
    std::string m_playSceneJson;

    // Play 開始時のシーンパス退避。Play 中の loadScene/goToScene が currentScenePath を
    // 書き換えたまま Stop すると、以後のパス無し保存が別シーンを上書きしてしまうため、
    // Stop 時に必ずここへ戻す。
    std::string m_playScenePathSnapshot;
    std::string m_playSceneRelSnapshot;

    // 現在ロード中シーンの assets 相対パス（シーンフロー / loadScene 用）
    std::string m_currentSceneRel;

    // Luaホットリロード
    std::filesystem::file_time_type m_scriptLastWriteTime{};
    f32 m_scriptPollTimer = 0.0f;
    static constexpr f32 kScriptPollInterval = 0.5f;

    // オートセーブ。60 秒ごと・未保存のときだけ書く。
    // 失うのは最大でこの間隔ぶん。短くするほど安全だが、大きなシーンは Save 自体が重い。
    f32 m_autosaveTimer = 0.0f;
    static constexpr f32 kAutosaveInterval = 60.0f;
    // 復旧を選んだとき、ロード後に currentScenePath をこの本来のパスへ戻す
    // （戻さないと次の Ctrl+S がオートセーブファイルを上書きしてしまう）。
    std::string m_autosaveRestoreTarget;
    // 復旧を聞いている退避の場所（末尾 '/' 付き。AutosaveDir() 本体か、その下の世代フォルダ）。空 = 本体。
    std::string m_autosaveRecoverDir;

    // フレームレートリミッター（VSync OFF 時のみ有効。0=無制限。オプション画面から変更可能）
    // 自動インスタンシングの ON/OFF。settings.json の "render_instancing"(0/1) で切替。
    // 最適化の効果測定(A/B)用。既定 ON。
    bool m_instancingEnabled = true;
    f32  m_fpsLimit = 144.0f;
    // ★既定 ON。以前は false で、60Hz / 59Hz のノート液晶でも上限 144 まで描いていた。
    //   表示されないフレームを 2 倍以上描くだけで CPU/GPU を焼き、消費電力の枠が
    //   小さいノートではそのまま発熱 → クロック低下 → 「エンジンが重い」になる。
    //   実測(GTX 1650 ノート / 59Hz): 137fps 出ていて GPU 実働 1.53ms・CPU 実働 3.46ms、
    //   残りはリミッター待ち＝完全な無駄だった。settings.json に値があればそちらが勝つので、
    //   明示的に OFF にしている人の設定は変わらない。
    bool m_useVsync = true;
    // 直近 settings.json へ書いた VSync の値。エンジン設定のチェックボックスは
    // m_useVsync を参照で直接書くだけなので、変化を拾って保存するための基準。
    bool m_persistedVsync = true;
    std::chrono::high_resolution_clock::time_point m_frameStart{};

    // ---- ユーザー設定の永続化（settings.json）----
    // Lua の savePersist/loadPersist と、映像設定（video_* キー）の保存先。
    // エディタ: <プロジェクト>/settings.json、ゲーム: exe と同じディレクトリ。
    std::filesystem::path PersistPath() const;
    void   LoadPersistStore();
    void   SavePersistStore();
    double PersistGet(const std::string& key, double def);
    void   PersistSet(const std::string& key, double v);
    std::unordered_map<std::string, double> m_persistStore;
    bool m_persistLoaded = false;
    // 出荷時の既定値の層（pak の許可リスト。配布ゲームのみ）。m_persistStore はプレイヤーが変えた分だけ。
    std::unordered_map<std::string, double> m_persistDefaults;

    // W05-01b: 以後 W7 まで Application.h は凍結。追加メンバの入口はこの 2 つ（中身は各レーンの TU 側）
    std::unique_ptr<FeatureRegistry, FeatureRegistryDeleter>   m_features;     // α3 が作る
    std::unique_ptr<RenderBackendExt, RenderBackendExtDeleter> m_backendExt;   // F1〜F3（BarrierBatch、UploadRing、D3D12MA の予算、レンダーグラフ）の入口
};

// R4: Sub<StateType>() の明示的特殊化の宣言（定義は core/sub/SubsystemSet.cpp）。
#define SUBSYSTEM(Name, StateType, Header) template <> StateType& Application::Sub<StateType>() noexcept;
#include "core/sub/Subsystems.inc"
#undef SUBSYSTEM

// ══════════════════════════════════════════════════════════════════════════
// TU 間のレイアウト整合を起動時に検査する
// ══════════════════════════════════════════════════════════════════════════
// このヘッダを書き換えたのに一部の .obj が再コンパイルされないと、TU ごとに
// メンバのオフセットが食い違ったまま動く。同じ原因で 2 回起動不能になっている:
//   2026-07-25 … main.cpp が古い → Application のスタック枠が足りず /GS 検出で
//                0xC0000409 即死（__fastfail は SEH を迂回するのでログも dmp も残らない）
//   2026-07-30 … ApplicationPipeline.cpp が古い → RecreateForwardPsos が 32 バイト
//                手前のメンバを m_graphicsDevice として読み、D3D12 がアドレス 0x7 を読む。
//                「メモリ破壊」と誤診した。実際にはこのビルドの問題
// 真因はどちらも ninja の依存 DB が壊れて #deps 0 になること:
//   cmake --build <builddir> -- -t deps | grep '#deps 0'
// #deps 0 の .obj はヘッダを書き換えても永久に再コンパイルされず、
// 再コンパイルされないので依存記録を直す機会も来ない（自己増殖する）。
// 復旧は --clean-first か、該当 .cpp を touch して 1 度ビルドする。
//
// ★検査対象の列挙はしない。この probe は Application を見る全 TU に 1 個ずつ
//   実体化されるので、TU を新設しても何もしなくてよい。2026-07-25 の検査は
//   main.cpp と Application.cpp の 2 本を名指しで比べていて、そこに入っていない
//   ApplicationPipeline.cpp が古くなった 2026-07-30 を素通りさせた。
namespace appdetail
{
void        RegisterApplicationLayout(std::size_t size) noexcept;
// 食い違う sizeof(Application) を返す。全 TU が一致していれば 0。
std::size_t ApplicationLayoutMismatch() noexcept;
// 最初に登録された sizeof(Application)（＝多数派とは限らない。報告用）。
std::size_t ApplicationLayoutFirstSeen() noexcept;

namespace
{
struct ApplicationLayoutProbe
{
    ApplicationLayoutProbe() noexcept { RegisterApplicationLayout(sizeof(Application)); }
};
const ApplicationLayoutProbe g_applicationLayoutProbe;
}
} // namespace appdetail

} // namespace dx12e
