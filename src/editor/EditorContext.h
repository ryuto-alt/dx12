#pragma once

#include <string>
#include <vector>
#include <algorithm>
#include <memory>
#include <unordered_map>
#include <functional>
#include <entt/entt.hpp>
#include <DirectXMath.h>
#include "core/Types.h"
#include "core/PerfView.h"
#include "ecs/components/Brain.h"
#include "ecs/components/EntityGuid.h"
#include "ecs/components/FoliageLayer.h"
#include "ecs/components/InstanceGroupComp.h"
#include "ecs/components/MeshRenderer.h"
#include "ecs/components/SculptMesh.h"
#include "ecs/components/Terrain.h"
#include "ecs/components/Transform.h"
#include "ecs/components/UICanvas.h"
#include "ecs/components/UIRect.h"
#include "core/mcp/McpDeferred.h"
#include "editor/UndoSystem.h"
#include "editor/PlayKeepCore.h"   // Play 中の変更を残す（E1）の状態
#include "editor/ViewportLogic.h"   // vp::g_startupAspect（W1-A14）
#include "editor/McpUndoRouter.h"   // MCP の編集を Undo に積む窓口 + トランザクション
#include "editor/EditorIcons.h"
#include "editor/Toast.h"          // ctx.Notify(): 右下トースト通知
#include "renderer/DrawItem.h"   // ピッキングのブロードフェーズ候補（Application が毎フレーム構築）
#include "renderer/pt/PtUiState.h" // リファレンスレンダー（パストレーサー）の UI ⇔ Application の受け渡し（POD）
#include "editor/HwUiState.h"      // ハードウェア窓（Arduino / ESP32）の UI ⇔ Application の受け渡し（std のみ）

namespace dx12e
{

class Camera;
class ActionMap;   // 入力アクション（engine/input/ActionMap.h）
namespace ai { class AiSystem; }

enum class GizmoMode { Translate, Rotate, Scale };

// ビューポート上のマウス入力の最小スナップショット。
// SceneViewPanel が「UI 編集・3D ピッキングより前」に EditorContext::viewportToolHandlers を
// 順に呼び、true を返したハンドラがそのクリックを消費する（以降のピック/UI編集は行わない）。
// 地形ブラシ・ライトのハンドル操作など、後から生えるビューポートツールの受け口。
struct ViewportInput
{
    f32 mouseX = 0.0f, mouseY = 0.0f;                    // スクリーン座標（ImGui 座標）
    f32 vpX = 0.0f, vpY = 0.0f, vpW = 0.0f, vpH = 0.0f;  // ビューポート矩形
    Camera* camera = nullptr;
    DirectX::XMFLOAT3 rayOrigin{0.0f, 0.0f, 0.0f};
    DirectX::XMFLOAT3 rayDir{0.0f, 0.0f, 1.0f};          // 正規化済み
    bool inViewport = false;
    bool pressed    = false;   // 今フレーム左ボタンを押した
    bool dragging   = false;   // 左ボタンを押したまま動かしている
    bool released   = false;   // 今フレーム左ボタンを離した
};

// ツールバーのPlayドロップダウンで選ぶマルチプレイのテストロール(フェーズ⑨)。
// EnterPlayModeがこれを見てnet:host()/net:join()相当を自動実行する(Lua無しでの手早い動作確認用)。
enum class NetTestRole { Offline, Host, Client };

struct PendingSpawnRequest
{
    std::string modelPath;
    DirectX::XMFLOAT3 position{};
    std::string name;   // 空ならデフォルト名。MCP の create_entity から任意名を付けるのに使う。
    McpDeferred mcp;    // MCP 由来なら相関情報。生成後に本物の entityId を送り返す。client=0 で無効。
    // UI 要素(__ui_*__)の親の明示指定(MCP 用)。null なら従来どおり
    // 「選択中の UI ツリー → 最初の Canvas → 自動生成」の順で解決する。
    entt::entity parent = entt::null;

    // UI エディタのキャンバスへ .prefab をドロップした時だけ立つ。
    // 生成後に root の UIRect を uiCanvasPos（キャンバス基準解像度の px 座標）へ移す。
    // position(3D ワールド座標)とは別枠にしてあるのは、UI は Transform を使わないため。
    bool placeInUiCanvas = false;
    DirectX::XMFLOAT2 uiCanvasPos{0.0f, 0.0f};

    // 平面プリミティブの一辺あたり分割数（__primitive_plane__ のときだけ意味を持つ）。
    // ★水/海など「頂点を動かすシェーダー」を貼る平面は、ここを上げないと
    //   4 頂点の板のままで波が一切出ない。既定 1 = 従来どおり。
    u32 planeSubdivisions = 1;
    // 平面の一辺（m）。0 なら SpawnPlane の既定。
    f32 planeSize = 0.0f;
};

// MCP 由来のエンティティ削除要求。フレーム境界でサブツリー削除後に deletedCount を送り返す。
// エディタ UI からの削除は従来どおり pendingDeletions(下) を使い、応答は送らない。
struct McpPendingDelete
{
    entt::entity entity = entt::null;
    McpDeferred  mcp;
};

// MCP 由来の「手続き的メッシュ」生成要求（地形 / スカルプト素体 / モデルの編集可能化）。
// Scene::SpawnTerrain / SpawnSculpt は GPU へメッシュを載せるので記録中の cmdList が要る＝
// MCP の受信時点（フレーム先頭）では実行できない。pendingSpawns と同じくフレーム境界で処理し、
// 本物の entityId を遅延応答で返す。
struct McpPendingProcCreate
{
    enum class Kind { Terrain = 0, Sculpt = 1, SculptFromEntity = 2 };

    Kind              kind = Kind::Terrain;
    std::string       name;
    DirectX::XMFLOAT3 position{0.0f, 0.0f, 0.0f};

    // Terrain
    u32 resolution = 128;
    f32 worldSize  = 200.0f;
    f32 maxHeight  = 200.0f;

    // Sculpt（素体）
    int primitive    = 1;    // SculptPrimitive（0=Box,1=Sphere,2=Plane,3=Cylinder）
    u32 subdivisions = 16;
    f32 size         = 2.0f;

    // SculptFromEntity（既存モデルを編集可能にする）
    entt::entity source = entt::null;

    McpDeferred mcp;
};

// MCP 由来の「アセット再読込」要求（dx12_reload_assets）。
// テクスチャ/モデルの読み込みは GPU アップロードを伴うので記録中の cmdList が要る＝
// MCP 受信時点（フレーム先頭）では実行できない。mcpProcCreates と同じくフレーム境界で処理する。
struct McpPendingAssetReload
{
    std::string prefix;        // assets 配下の実パス前方一致（空 = assets 全体）
    std::string relLabel;      // 応答に載せる assets 相対の指定（空 = "assets"）
    bool        force = false; // true = 更新時刻を見ずに全部読み直す
    McpDeferred mcp;
};

struct PendingScriptAttach
{
    entt::entity entity = entt::null;
    std::string  scriptPath;   // assets 相対パス
};

// アセットブラウザからテクスチャをドラッグ&ドロップしてマテリアルに割り当てる要求
// (SceneView 上のメッシュへドロップ、または Inspector のマテリアルスロットへドロップ)。
// テクスチャロード(GetOrLoadTexture)が cmdList を要するためフレーム境界で処理する。
enum class MaterialTextureSlot { Albedo, Normal, MetalRoughness, Emissive };
struct PendingMaterialTextureDrop
{
    entt::entity entity = entt::null;
    u32 submeshIndex = 0;              // MeshRenderer::meshes[] のインデックス
    MaterialTextureSlot slot = MaterialTextureSlot::Albedo;
    std::string texturePath;           // 絶対パス(処理側で assets 相対に正規化)
};

// Inspector の「モデル差し替え」要求。モデルロード(GetOrLoadModel)が cmdList を
// 要するためフレーム境界で処理する(SceneSerializer::SwapEntityModel)。
struct PendingModelSwap
{
    entt::entity entity = entt::null;
    std::string  newModelPath;         // 絶対 or assets 相対(処理側で正規化)
};

// ---- W2-A1: W2 で要るフィールドを一度に足す（値の意味と使い方は各項目。重ヘッダなのでこの 1 回だけ）----
// ビューポートの床グリッド（A5）。ViewportPrefs::grid。
struct GridOverlayPrefs
{
    bool enabled    = true;
    bool snapLinked = true;
    f32  opacity    = 1.0f;
};
// 起動画面からエディタの枠への引き継ぎ（A12）。0=未着地 1=着地中 2=完了。
struct ChromeHandoffState
{
    u8  phase = 0;
    f64 t0    = 0.0;
};

class EditorContext
{
public:
    // ゲーム AI（Application が所有。Brain のデバッグ表示と Inspector の実行状態が読む）。null 許容
    ai::AiSystem* aiSystem = nullptr;

    // ---- マルチ選択 ----
    entt::entity selectedEntity = entt::null;   // プライマリ（後方互換）
    std::vector<entt::entity> selectedEntities; // 全選択リスト

    bool IsSelected(entt::entity e) const
    {
        return std::find(selectedEntities.begin(), selectedEntities.end(), e)
               != selectedEntities.end();
    }

    void Select(entt::entity e)
    {
        selectedEntities.clear();
        selectedEntity = e;
        if (e != entt::null)
            selectedEntities.push_back(e);
    }

    void AddToSelection(entt::entity e)
    {
        if (e == entt::null) return;
        if (!IsSelected(e))
            selectedEntities.push_back(e);
        selectedEntity = e;
    }

    void ToggleSelection(entt::entity e)
    {
        if (e == entt::null) return;
        auto it = std::find(selectedEntities.begin(), selectedEntities.end(), e);
        if (it != selectedEntities.end())
        {
            selectedEntities.erase(it);
            selectedEntity = selectedEntities.empty() ? entt::null : selectedEntities.back();
        }
        else
        {
            selectedEntities.push_back(e);
            selectedEntity = e;
        }
    }

    void ClearSelection()
    {
        selectedEntity = entt::null;
        selectedEntities.clear();
    }

    bool HasSelection() const { return !selectedEntities.empty(); }

    // ---- Git の状態表示（Git 段階 2 / 2-F。Application が GitStatusService のスナップショットから書く。毎フレーム git は起動しない）----
    // ステータスバーの「ブランチ ●変更数 ↑ ↓」とアセットブラウザの印が読む。gitMarkRoot が空ならリポジトリではない。
    struct GitBar
    {
        std::string text;            // "main  ●3  ↑1 ↓2"
        std::string tip;             // ホバーの説明
        int         level = 0;       // 0 通常 / 1 変更あり / 2 競合
        std::string extra;           // 段階 3 / 4 の追加表示（"CI 失敗" "競合しそう 2" など）。空なら無し
        int         extraLevel = 0;  // 0 通常 / 1 注意 / 2 悪い（extra の色）
    };
    GitBar      gitBar;
    std::string gitMarkRoot;         // リポジトリのルート（'/' 区切り・末尾の '/' なし）
    std::shared_ptr<const std::unordered_map<std::string, char>> gitFileMarks;   // リポジトリ相対パス → M / A / ? / D / R / U
    std::shared_ptr<const std::unordered_map<std::string, char>> gitDirMarks;    // フォルダ → 子の最大の印
    // 絶対パス（'\' でも '/' でもよい）の印。無ければ 0。
    char GitMarkOf(const std::string& absPath, bool isDir) const
    {
        if (gitMarkRoot.empty() || !gitFileMarks) return 0;
        std::string p = absPath;
        for (char& c : p) if (c == '\\') c = '/';
        if (p.size() <= gitMarkRoot.size() + 1 || p.compare(0, gitMarkRoot.size(), gitMarkRoot) != 0 || p[gitMarkRoot.size()] != '/') return 0;
        const std::string rel = p.substr(gitMarkRoot.size() + 1);
        const auto& m = isDir ? gitDirMarks : gitFileMarks;
        if (!m) return 0;
        const auto it = m->find(rel);
        return it == m->end() ? char(0) : it->second;
    }

    // ---- コンソール → Inspector のジャンプ（カスタムシェーダーのエラー用）----
    // コンソールでシェーダーのエラー行をクリックすると、そのシェーダーの正規化キーがここへ入る。
    // 次のフレームで InspectorPanel が拾い、使っているエンティティを選び直して
    // 該当セクション（Shader / 画面シェーダー）を強制的に開き、全文をその場に出す。
    // 消費した側がクリアする（1 フレームだけ生きる指示）。
    std::string revealShaderIssue;

    // ギズモ
    GizmoMode gizmoMode      = GizmoMode::Translate;
    bool      gizmoLocalSpace = false;

    // ギズモのスナップ量（従来はハードコードだった。エンジン設定ウィンドウで編集する）。
    // 既定値は元のハードコード値と同じ＝挙動は変わらない。
    f32  snapTranslate  = 1.0f;    // m
    f32  snapRotateDeg  = 15.0f;   // degree
    f32  snapScale      = 0.1f;    // 倍率
    bool snapAlways     = false;   // true なら Ctrl 押下なしでも常にスナップ

    // ビューポートツールのフック。SceneViewPanel が UI 編集/3D ピッキングより前に
    // 先頭から順に呼び、true を返した時点で打ち切って以降の編集操作を行わない。
    // （地形ブラシ、ライトのハンドル操作などがここに登録する。ViewportInput 参照）
    std::vector<std::function<bool(const ViewportInput&)>> viewportToolHandlers;

    // アセットを改名・移動した直後に Application が呼ぶ「参照の付け替え」フック（assets 相対パス）。
    // 開いているシーン（メモリ上・未保存の分を含む）と、ディスク上の他ファイルの参照を新しいパスへ直す。
    // 戻り値は付け替えた参照の数（メモリ + ファイル）。未設定なら何もしない。
    std::function<int(const std::string& oldRel, const std::string& newRel)> rewriteAssetRefs;
    // 入力アクション（Application が持つ ActionMap の借り物）と、変更したときの保存（input_bindings.json）。エンジン設定窓の「入力アクション」が使う
    ActionMap* actionMap = nullptr;
    std::function<void()> saveActionBindings;

    // ---- Application から借りている読み取り専用データ（Application::Initialize が設定）----
    // 今フレームの描画リスト。精密ピッキングのブロードフェーズ候補に使う（null なら
    // SceneViewPanel が従来どおり entt 走査へフォールバックする）。
    const std::vector<DrawItem>* drawItems = nullptr;
    // Application::m_cpuMs の先頭。CpuPicking / CpuGizmo をここへ加算すると
    // MCP の dx12_perf_stats の cpuScopeMs に出る。null なら計測しない。
    f32* cpuScopeMs = nullptr;
    // プロファイラ窓用: 直近のフレームの計測値を古い順に最大 maxN 件 out へ写し、件数を返す（firstFrameNo = 先頭の通し番号。null 可）。
    // Application が設定する。無ければ（ゲーム / ヘッドレス）窓は「計測なし」を出す。
    std::function<u32(PerfViewFrame* out, u32 maxN, u64* firstFrameNo)> perfHistory;
    bool showProfiler = false;   // プロファイラ窓（ToolWindows の flag が指す）

    // ---- リファレンスレンダー（DXR パストレーサー。ツール窓 PathTracerPanel ⇔ Application::PathTracerTick）----
    pt::UiState ptUi;

    // ---- ハードウェア窓（Arduino / ESP32。HardwarePanel ⇔ Application::ServiceHardwareUi）----
    hwui::UiState hwUi;

    // 2D ビューモード（Unity の 2D ボタン相当）。ON 中はエディタカメラを正射＋XY平面正対に固定し、
    // 回転/ドリーを禁止（中ドラッグでパン、ホイールでズーム）。ギズモも正射モードで表示する。
    bool  view2D     = false;
    float view2DZoom = 6.0f;   // 正射の縦半分（世界単位）。小さいほどズームイン。

    // ---- ビューポート専用ツールバー（フェーズ 1a）の状態 ----
    // ★ゲーム画面の中には何も重ねない。ツールバーとビューキューブはビューポート上端の「別帯」に置く
    //   （EditorLayer が帯の高さぶん 3D の矩形を縮める）。輪郭・ホバーは後処理でバックバッファへ
    //   ImGui の直前に足す（screenshot_final の撮影より後＝決定論の絵には写らない）。
    struct ViewportPrefs
    {
        bool  barVisible      = true;    // 上端の帯（表示 > ビューポートの帯）。false なら従来と同じ矩形
        int   aspectIndex     = vp::g_startupAspect;   // vp::kAspects の番号（既定 = フィット。--viewport-aspect で変えられる。Play 中も同じ選択に従う）
        float fovDeg          = 45.0f;   // エディタカメラの視野角（縦・度）。既定は従来の固定値と同じ
        // 表示フラグ（既定は全部従来どおり）
        bool  showGizmo       = true;    // 変形ギズモ
        bool  showIcons       = true;    // ライト / カメラ等のアイコンと選択時の補助線
        bool  showLightHandles = true;   // ライトのハンドル（コーン角 / range）
        bool  showBounds      = false;   // 選択メッシュの AABB 橙ワイヤ（旧既定 ON。輪郭に置き換えたので既定 OFF）
        bool  showViewCube    = true;    // 帯の右端のビューキューブ
        // 選択のフィードバック（エディタ専用の後処理）
        bool  outline         = true;    // 選択アウトライン
        bool  hoverHighlight  = true;    // ホバーの弱いアウトライン
        // ビューモード（0=ライティングあり 1=デプス 2=法線 3=ラフネス 4=メタリック 5=AO 6=ワイヤ）
        int   viewMode        = 0;
        // W2-A1: 床グリッド（A5）と選択のトンボ（A7）。
        GridOverlayPrefs grid;
        bool  selectionMarks  = true;    // A7
    };
    ViewportPrefs vpPrefs;
    ChromeHandoffState chromeHandoff;   // A12
    int pendingBookmarkJump = 0;   // 1..9（コマンド表 / 帯のボタンが立て、ViewportToolbar が消化する）
    int pendingBookmarkSet  = 0;

    // ---- W1 の受け渡し口（A2a: 形だけ。値の書き込みと消化は各項目が行う。重ヘッダなのでこの 1 回だけ）----
    // A10: アセットブラウザの .dxseq のダブルクリックが立てる（assets 相対パス）。ApplicationSequencer.cpp が消費し、
    //      MCP の sequence_play と同じ関数で再生する。空 = 要求なし。
    std::string pendingSequencePlay;
    // A10 が立て、BD4 が消費する: アセットブラウザの .uvfx のダブルクリック（assets 相対パス）。ビューポートの注視点に置く。
    // A と BD の間はこのフィールドだけでつながる（互いのファイルを触らない）。空 = 要求なし。
    std::string pendingVfxPlace;
    // A11: 裏に回ったときのフレーム間引き（MOD-ED-11）の状態。Application のメインループが毎フレーム更新する。
    //   tier: 0 = 制限なし / 1 = 入力なし 30fps / 2 = 非アクティブ 10fps。
    //   lastActivitySec: 最後に入力・再生・MCP の要求・仮想入力・ジョブがあった時刻（単調時計の秒）。
    //   alwaysRealtime: 「常にリアルタイム」の設定（true で間引きを無効にする。EditorPrefs と同期）。
    struct FrameThrottleState
    {
        int    tier            = 0;
        double lastActivitySec = 0.0;
        bool   windowActive    = true;
        bool   alwaysRealtime  = false;
    };
    FrameThrottleState frameThrottle;

    // ビューポート上の一時状態（毎フレーム SceneViewPanel / ViewportToolbar が更新）
    entt::entity hoveredEntity = entt::null;       // マウスの下のエンティティ（精密ピッキングの結果。ホバー強調用）
    bool  marqueeActive = false;                   // 矩形選択のドラッグ中
    float marqueeX0 = 0, marqueeY0 = 0, marqueeX1 = 0, marqueeY1 = 0;   // 矩形（スクリーン座標）
    std::string vpHudText;                         // スナップ量・カメラ速度の一時表示（帯に出る。空なら出さない）
    float       vpHudTimer = 0.0f;                 // vpHudText の残り秒数

    // 選択アウトラインの GPU リソース（Application が最初の描画フレームに作る。型は不完全でよい）。
    std::shared_ptr<class SelectionOutlinePass> outlinePass;

    // クラスタードライティング（Forward+）のデバッグ表示。
    // 0=off / 1=ライト複雑度ヒートマップ（青→緑→赤。上限 128 灯に張り付いた所は白）/
    // 2=クラスタ境界。Application::Render が毎フレーム読んで b1 の clusterExtra.z へ流す。
    // 「1 クラスタ 128 灯を超えて無言で切り捨てられている場所」を見つける唯一の手段なので、
    // 診断（DeepDiagnostics の lighting）と dx12_list_lights の警告からここへ誘導している。
    u32 clusterDebugMode = 0;

    // ---- DXR（レイトレーシング）の実行時状態。Application::Render が毎フレーム書き、
    //      ライティング窓の「レイトレーシング (DXR)」節が読むだけ（編集はしない）。
    //      ★非対応 GPU でチェックボックスを黙って無効にするのが最悪なので、
    //        BeginDisabled + 理由表示に必要な値をここへ流す（計画09 §5.3）。
    bool dxrSupported      = false;   // 6 段ゲートを全部通ったか
    int  dxrTier           = 0;       // D3D12_RAYTRACING_TIER の実値（0=非対応 / 10 / 11 / 12）
    int  dxrShaderModel    = 0;       // D3D_SHADER_MODEL の実値（0x65 = SM 6.5）
    u32  dxrInstances      = 0;       // 直近フレームで TLAS に入ったインスタンス数
    u32  dxrSkippedSkinned = 0;       // TLAS から外したスキンド数（CSM が担当する）
    u64  dxrAsBytes        = 0;       // 加速構造の VRAM 合計

    // UI 編集モード（ツールバーの「UI」トグル）。ON 中は非 Play でも SceneView に
    // ゲーム内 UI（UICanvas ツリー）をプレビュー描画し、UI 要素のクリック選択・
    // ドラッグ編集を 3D ピッキングより優先する。Play 中/ゲームモードは従来どおり
    // ##GameUI 経路のみが描く（二重描画しない）。
    bool uiEditMode = false;

    // メニュー「表示 > レイアウトをリセット」で立てるフラグ。
    // EditorLayer が検知してデフォルトドックレイアウトを再構築する。
    bool resetLayout = false;

    // ---- ワークスペース / レイアウト（フェーズ 1b W。実処理は editor/WorkspaceManager。ここは要求フラグと表示用の読み取り値）----
    // メニュー / ツールバー / コマンドパレットがフラグを立て、EditorLayer（WorkspaceManager）がフレーム境界で消化する。
    std::string pendingWorkspace;             // "level" "material" "lighting" "animation" "vfx" "ui"（editor/WorkspaceLogic.h のプリセット id）
    std::string currentWorkspace = "level";   // （読み取り）今のワークスペース id
    bool        layoutSaveWindowRequest = false;   // 「レイアウトに名前を付けて保存」窓を開く
    bool        layoutSlotsWindowRequest = false;  // 「ツール窓の配置先」窓を開く
    std::string pendingLayoutRestore;         // 名前つきレイアウトを復元する（名前）
    std::string pendingLayoutDelete;          // 名前つきレイアウトを削除する（名前）
    std::string pendingLayoutSaveName;        // 名前つきレイアウトを保存する（保存窓の「保存」/ テスト用）
    bool        bottomDockMaximizeToggle = false;  // 下部ドックの最大化 / 元に戻す（タブ帯のダブルクリック / コマンド）
    bool        bottomDockMaximized = false;       // （読み取り）下部ドックが最大化中か
    std::vector<std::string> savedLayoutNames;     // （読み取り）名前つきレイアウトの一覧（メニュー用。WorkspaceManager が更新）
    // ツール窓の配置先の変更要求（id, ws::Slot の値 0=右タブ 1=右分割 2=下部 3=フローティング）。窓の配置先ウィンドウ / テストが積む。
    std::vector<std::pair<std::string, int>> pendingToolSlots;
    // （読み取り・UI テスト用）今のドックの分割比（Layout の論理値）と、下部 / 右分割のドックノード ID（0 = 無い）
    float    dockRatioLeft = 0.0f, dockRatioRight = 0.0f, dockRatioBottom = 0.0f, dockRatioRightSplit = 0.0f;
    unsigned dockNodeBottom = 0, dockNodeRightSplit = 0;
    float    dockMeasLeft = 0.0f, dockMeasRight = 0.0f, dockMeasBottom = 0.0f;   // 実ノードから測った分割比（ImGui の丸め込み。Layout の論理値とは 1% 程度ずれる）

    // 編集用の照らし込み（Shift+F2 でトグル。F2 は名前変更に譲った）。環境光の下限を上げ、エディタ表示だけ
    // 周辺減光/グレイン等を外して露出を上げる。シーンには保存されず Play 中は無効＝ゲームの絵は暗いまま。暗い屋内シーンを
    // 触るときに「見えないから置けない」を潰すためだけのもの。
    // 0 で無効。0.35 くらいで真っ暗な部屋の形が読めるようになる。
    float viewportFill = 0.0f;

    // Play 中の一時停止（F1、またはツールバーの「一時停止」）。
    // true の間は Lua / 物理 / アニメ / パーティクル / ネットワークを止め、
    // カメラをエディタ操作へ返す＝Play したままシーンビューを飛び回って調べられる。
    // ★モード遷移（EnterPlayMode / ExitPlayMode）で必ず false へ戻すこと。
    bool paused = false;
    // D5: Play 中の時間倍率（0.1〜4。core/TimeControlLogic.h）とコマ送りの要求。
    //   Application::Update が毎フレーム GameClock へ写す。Play の開始・終了で 1 / false へ戻す。
    std::string gitBranch;           // UI v2: ツールバー右のブランチ表示（Application が Git の状態更新で書く。空 = 非表示）
    float playTimeScale   = 1.0f;
    bool  playStepRequest = false;   // 一時停止中に 1 フレーム進める（F6 / ツールバー「▶|」）。Application が消費して false へ戻す
    // D5: Lua debug.line / text … の表示（OFF なら何も溜めず何も描かない＝ゴールデン不変）。debugDraw は Application が毎フレーム張る（文字の描画用）。
    bool  showWatch       = false;   // D5-3: ウォッチ窓（ToolWindows の flag）
    u64    playSimFrames  = 0;       // D5-3: Play 中にシミュレーションが進んだフレーム数（Application が加算。ウォッチの採取の合図）
    double playSimSec     = 0.0;     // 同・進んだ秒（時間倍率・コマ送り込みのシミュレーション時間。グラフの時間軸）
    bool  showDebugDraw   = true;
    class DebugDrawQueue* debugDraw = nullptr;

    // ---- ツール窓の表示トグル（既定OFF=スッキリ中核4窓。ツールバー「窓」/メニュー「ウィンドウ」から開閉）----
    // ON の窓だけ Inspector の下（右カラム下部）にタブで現れる。全OFFなら Inspector が右カラム全高。
    bool showPostProcess    = false;
    bool showPostParams     = false;
    bool showSkybox         = false;   // Skybox / IBL
    bool showSSAO           = false;
    bool showScreenSpaceGi  = false;   // SSR / SSGI 設定窓
    bool showVolumetricFog  = false;   // ボリュメトリックフォグ設定窓
    bool showEngineSettings = false;
    bool showSceneFlow      = false;
    bool showProject        = false;
    bool showVersionControl = false;
    bool showGitHub         = false;   // GitHub 窓（プルリクエスト / Issue / Actions / リリース / アカウント）
    bool showGitTeam        = false;   // Git チーム窓（LFS ロック / 保存点 / 競合の予報）
    bool showMcpBridge      = false;   // MCP / AI Bridge モニタ窓
    bool showBuildSettings  = false;   // ビルド設定（Unity の Build Settings 相当）
    bool showNetworkStatus  = false;   // マルチプレイ状態モニタ窓（接続一覧/tick/帯域、フェーズ⑧）
    bool showNetworkSettings = false;  // マルチプレイ設定窓（snapshotRate/port等、assets/network.json、フェーズ⑨）
    bool showUndoHistory     = false;  // W2-A1: 履歴の窓（A4。ToolWindows の flag が指す。窓の中の状態＝検索・展開はパネルのクラスが持つ）
    bool showPlayLog         = false;  // D3: プレイ記録の窓（panels/PlayLogPanel。ToolWindows の flag が指す）
    // E2: 未使用アセットの窓（ツール > 未使用アセット。panels/AssetUsagePanel）と、アセットブラウザ右クリック「参照元を表示」の窓。
    bool showUnusedAssets    = false;
    struct AssetUsageUi
    {
        bool        refsOpen = false;      // 参照元の窓
        bool        refsDirty = false;     // 開き直し / 対象変更 → 次のフレームで索引を作り直す
        std::string refsTarget;            // 調べるアセット（assets からの相対）
        // 参照元の行を押した結果。シーンを開いてからエンティティを選ぶ（未保存の確認は pendingLoadPath の既存の流れ）。
        std::string pendingSceneAbs;       // 開きたいシーン（絶対パス）。空 = 無し
        std::string pendingGuid;           // 選びたいエンティティの guid（16 進）
        std::string pendingName;           // guid が無いときの名前
        bool        loadRequested = false; // pendingLoadPath へ渡し済み
        int         pendingFrames = 0;     // 待ちの上限（確認で「キャンセル」されたときに捨てる）
    } assetUsage;
    // D3: Play 中の F8 / コマンド play.bookmark が立てる。PlayLogPanel のメモ入力ポップアップが消化する（確定でしおり。ゲームは入力中だけ止める）。
    bool playlogNoteRequest  = false;
    // D3: メモ入力のためにパネルが一時停止にしている間 true（プレイ記録の pause の理由を "note" にする。F1 の一時停止と区別する）
    bool playlogNotePause    = false;
    // D3: 「この位置からテストプレイ」。Play 開始（EnterPlayMode）でプレイヤー / カメラをこの位置へ置いて 1 回で消える。
    struct PlayStartOverride
    {
        bool  pending = false;
        bool  hasPlayer = false, hasCamera = false;
        float player[3] = {}, camPos[3] = {}, camYaw = 0, camPitch = 0;
    } playStartOverride;
    bool showGitDiff         = false;  // Git 段階 2: 差分窓（panels/GitDiffPanel）
    bool showLuaDebugger     = false;  // D4: Lua デバッガ窓（panels/LuaDebuggerPanel。止まると自動で開く）
    bool showGitHistory      = false;  // Git 段階 2: 履歴窓（panels/GitHistoryPanel）
    bool showGitConflicts    = false;  // Git 段階 2: シーンの競合を解決する窓（panels/GitSceneConflictPanel）

    // ---- マルチプレイのローカルテストループ（ツールバーPlayドロップダウン、フェーズ⑨）----
    NetTestRole netTestRole = NetTestRole::Offline;   // 次にPlayした時に自動でHost/Joinするか
    std::string netTestJoinAddress = "127.0.0.1";     // Client選択時の接続先IP
    u16 netTestJoinPort = 0;                          // 0=NetworkConfig.defaultPortを使う。--net-client CLI 起動時のみ明示指定
    bool netTestLaunchClientRequested = false;        // 「テストクライアント起動」ボタン押下(フレーム境界でCreateProcess)
    // パーティクルエディタ（VFXアセットの作成・編集）。プレビュー枠+アセット一覧+パラメータで
    // 幅を食うため、右下タブ群（右カラム24%のさらに下42%）には収まらない。他の設定系ツール窓と
    // 違い右下タブにはドックせず独立したフローティング窓として開く＝ AnyToolWindowOpen には含めない
    // （含めると右下タブ領域だけ確保されて中身が無い＝Inspectorが無駄に縮む）。
    bool showVfxEditor      = false;
    // マテリアルエディタ/マテリアルライブラリ(Poly Havenダウンローダー)も VfxEditor 同様、
    // 独立フローティング窓として開く(AnyToolWindowOpen には含めない)。
    bool showMaterialEditor  = false;
    bool showMaterialLibrary = false;
    // ノードグラフ サンドボックス窓（マテリアルグラフ G0 の開発用。汎用ノードグラフ UI を仮想入力で確認する）。
    bool showNodeGraphSandbox = false;
    // サンドボックス窓がキーボードを使っている間 true（EditorCommands の Typing 系ショートカットを止める。窓が毎フレーム書く）。
    bool nodeGraphKeyFocus = false;
    // 独自の Undo/Redo を持つツール窓（UI アニメ）がフォーカスされていて Ctrl+Z / Ctrl+Y / Ctrl+Shift+Z を使っているとき、
    // 窓が「そのフレームの番号（ImGui::GetFrameCount()）」を書く。いまのフレームか直前のフレームの番号なら有効
    // （cmd::ToolUndoFocusActive）＝窓が描かれないフレームでは立て直されず、自動で外れる（bool の立てっぱなしを避ける）。
    // 有効な間はグローバルの「元に戻す / やり直す」（シーンの Undo）を止める（窓の Undo と同時にシーン側も戻るのを防ぐ）。
    // nodeGraphKeyFocus と違い W/E/R など他の Typing 系キーは止めない。
    int toolUndoKeyFocusFrame = -1000;
    // マテリアルグラフ窓（G3。G1 のグラフを G0 のノードエディタで編集する）。ノードグラフ サンドボックスとは別の窓。
    bool showMaterialGraph = false;
    // マテリアルグラフ窓がフォーカスされている間 true（窓が毎フレーム書く）。Ctrl+S / Ctrl+O / Ctrl+N / Ctrl+Shift+S をグラフの保存 / 開く / 新規 /
    // 名前を付けて保存へ振り向ける（シーンの保存と取り違えない）。Typing 系（Ctrl+Z / W E R T / F / Esc …）は nodeGraphKeyFocus と同じく窓へ渡す。
    bool materialGraphKeyFocus = false;
    // アセットブラウザで .dxmg をダブルクリック / マテリアルエディタの「グラフ」ボタンから開くときに立つ。MaterialGraphPanel が消費して開く。
    // 空文字で「新規」を頼むときは matGraphOpenNew を立てる。
    std::string pendingOpenMatGraphPath;
    bool pendingNewMatGraph = false;
    // UIエディタ(ゲーム内UIの2Dキャンバス編集。UMGデザイナー相当)。広い面積が要るので
    // VfxEditor 同様の独立フローティング窓(AnyToolWindowOpen には含めない)。
    bool showUiEditor        = false;
    // トランジション窓(シーン切り替え演出の選択 + 専用プレビュー)。
    // ★編集中のシーンの上で再生すると形が読めないので、架空のゲーム画面 2 枚を描く
    //   専用オフスクリーンを持つ。プレビュー枠 + 全プリセットのタイルで幅を食うため、
    //   VfxEditor 同様の独立フローティング窓(AnyToolWindowOpen には含めない)。
    bool showTransitionPreview = false;
    // UIアニメーションのタイムラインエディタ(.uianim のキーフレーム編集)。横に長い窓が要るので
    // これも独立フローティング(AnyToolWindowOpen には含めない)。
    bool showAnimEditor      = false;
    // スプライトシートエディタ(.spranim の分割/フレーム選択/シーケンス編集)。同上。
    bool showSpriteSheetEditor = false;
    // AssetBrowser で .dxmat をダブルクリックした時に立つ。MaterialEditorPanel が消費して開く。
    std::string pendingOpenMaterialPath;
    // 同じく .uianim / .spranim のダブルクリック。各パネルが消費して開く。
    std::string pendingOpenUiAnimPath;
    std::string pendingOpenSpriteSheetPath;

    // プレハブのリンク操作。どちらもエンティティの生成/破棄を伴うので、
    // 他の pending* と同じくフレーム境界（Application）で実行する。
    // Play 中かどうか。EditorLayer::Render が毎フレーム入れる。
    // ★プレハブ系のボタンのように「Editor でしか消化されない pending キュー」を持つ UI は、
    //   これを見て自分を無効化すること。押せてしまうと押し込んだ要求が誰にも読まれず、
    //   ログにもエラーにも出ないまま黙って消える（MCP 側は ModeConflict を投げている）。
    bool isPlaying = false;

    std::vector<entt::entity> pendingPrefabApply;    // インスタンス → 元 .prefab へ書き戻す
    std::vector<entt::entity> pendingPrefabRevert;   // インスタンス ← 元 .prefab で作り直す
    // Apply 後に「他のインスタンスも更新する」を押した時だけ立てる（伝播元を除いて Revert）
    std::vector<entt::entity> pendingPrefabPropagate;

    // ※ ツール窓の一覧・開閉・すべて閉じる は editor/ToolWindows.h のレジストリが唯一の正。
    //   （かつてここにあった AnyToolWindowOpen は、開閉のたびにドックを割り直す仕組みの残りで廃止した）

    // タッチパッド向けキーボードフライモード（` キーでトグル）。
    // ON 中は WASD 移動 / Q・E 上下 / 矢印キーで視点回転（マウス・ボタン長押し不要）。
    // ON 中はギズモの W/E/R 切替ショートカットを抑制する。
    bool flyMode = false;

    // 3D ビューポート（ドックスペース中央ノード）の矩形（ImGui 座標）。
    // EditorLayer が毎フレーム更新。Application のフライカメラ発動判定
    // （カーソルが 3D ビュー上にあるか）に使う。ImGui の PassthruCentralNode の
    // WantCaptureMouse 挙動に依存せず確実にビュー上判定するための値。
    f32 viewportX = 0.0f;
    f32 viewportY = 0.0f;
    f32 viewportW = 0.0f;
    f32 viewportH = 0.0f;
    // シーンビューのパネル全体（帯を含む。ツールバーの帯の下〜ガターの内側）。viewport* は、この中の 16:9 の絵。
    // オーバーレイ（ツールバー・座標・カメラ速度）の基準はこちら。0 のときは viewport* を使う。
    f32 panelX = 0.0f;
    f32 panelY = 0.0f;
    f32 panelW = 0.0f;
    f32 panelH = 0.0f;

    // 描画統計（前フレーム。Application::BuildDrawList が書く。ビューポートHUD表示用）。
    // statDraws = 全シーンパス(影/プリパス/メイン/プレビュー)の DrawIndexedInstanced 発行数、
    // statCulled = 同パス群でフラスタムカリングにより省いたエンティティ描画の延べ数。
    u32 statDraws  = 0;
    u32 statCulled = 0;

    // シーンの段階ロードの進捗 0..1（Application が毎フレーム書く。-1 = ロード中でない）。
    // ステータスバーが読む＝重いシーンでも「止まった」ではなく「読んでいる」と分かる。
    f32 sceneLoadProgress = -1.0f;

    // フローティングツール窓(マテリアルエディタ/マテリアルライブラリ/パーティクルエディタ等、
    // ImGuiWindowFlags_NoDockingで浮かぶ独立窓)がホバーされているか。
    // これらの窓は 3D ビューポート矩形の上に重なって浮かぶことがあるため、IsCursorInViewport が
    // 矩形だけで判定すると「窓の上でドラッグ/ホイール操作した」のがそのままシーンカメラにも
    // 効いてしまう(窓に隠れているだけの3Dビューを触っている扱いになる)。ここで弾く。
    //
    // 2値ラッチにしている理由: 各パネルが ThisFrame を立てるのは ImGui パスの「後半」
    // (Application::Render の EditorLayer::Render より後)なので、同一フレーム内のリセット+読み取り
    // だと HandleCameraNavigation は常に false を読んでしまう。フレーム冒頭で前フレームの
    // ThisFrame を hovered へ確定コピーし、読む側は常に「前フレームの確定値」を見る(1フレーム遅延)。
    bool floatingToolWindowHovered = false;           // 読み取り用(前フレームの確定値)
    bool floatingToolWindowHoveredThisFrame = false;  // 書き込み用(各パネルが今フレーム立てる)

    bool IsCursorInViewport(f32 mx, f32 my) const
    {
        return !floatingToolWindowHovered
            && viewportW > 0.0f && viewportH > 0.0f
            && mx >= viewportX && mx < viewportX + viewportW
            && my >= viewportY && my < viewportY + viewportH;
    }

    // カメラプレビュー用テクスチャの GPU ハンドル（ImTextureID）。
    // Application が選択カメラ視点を描画してセット。0 ならプレビュー非表示。
    // EditorLayer がシーンビュー隅に ImGui::Image でオーバーレイ表示する。
    u64 cameraPreviewTexHandle = 0;

    // シーンパス
    std::string currentScenePath;

    // 通知。結果を知らせるものは右下のトースト（ctx.Notify / ui::Toast）に統一した。
    // 以前の hotReloadFlash（緑文字 1.5 秒）・saveErrorFlash（赤文字）は廃止。
    // 下のフラグはビルド系のバナー（ビルド設定窓）と UI 自動テストの参照用に残している。
    f32 buildCompleteFlash = 0.0f;
    f32 buildErrorFlash    = 0.0f;  // ビルド失敗表示（>0 の間 ビルド設定窓の赤いバナー）
    std::string buildErrorMsg;      // ビルド失敗の具体理由（空なら汎用メッセージ）

    // エラー通知（Play 不可等）。errorFlash > 0 を ToolbarPanel が見てトースト（Error, 8 秒）にする。
    // ※かつては中央モーダルだった。判断が要らないので OK を押させない。
    std::string errorMessage;
    f32 errorFlash = 0.0f;

    // 遅延処理キュー
    std::vector<PendingSpawnRequest> pendingSpawns;
    std::vector<entt::entity>        pendingDuplications;  // Ctrl+D / 右クリック複製
    std::vector<std::string>         pendingPastes;        // Ctrl+V (エンティティJSON)
    std::vector<entt::entity>        pendingDeletions;
    std::vector<McpPendingDelete>    mcpDeletions;         // MCP 由来削除（応答に deletedCount を返す）
    std::vector<McpPendingDelete>    mcpDuplications;      // MCP 由来複製（.entity=複製元。応答に複製先 id を返す）
    // MCP 由来の地形/スカルプト生成（GPU メッシュ構築に cmdList が要るのでフレーム境界で処理）
    std::vector<McpPendingProcCreate> mcpProcCreates;
    // MCP 由来のアセット再読込（同上。dx12_reload_assets）
    std::vector<McpPendingAssetReload> mcpAssetReloads;
    // Undo/Redo はエンティティ復元（モデル再ロード）を伴う場合があるため
    // cmdList が有効なフレーム境界まで遅延する
    bool pendingUndo = false;
    bool pendingRedo = false;
    std::vector<PendingScriptAttach> pendingScriptAttachments;
    std::vector<PendingMaterialTextureDrop> pendingMaterialTextureDrops;
    // 選択エンティティ（+子孫）を .prefab として書き出す要求。Application がフレーム境界で処理。
    entt::entity pendingCreatePrefab = entt::null;
    // ヒエラルキーの「グループ化」(Ctrl+G)。選択をまとめる空の親を作る要求。
    // 空の親は原点・無回転・スケール1で作るので、子のワールド位置は一切動かない。
    bool pendingGroupSelection = false;
    // インスタンス群（InstanceGroup）: 選択中の静的メッシュ（2 つ以上）を 1 つの群へまとめる / 選択中の群を個別エンティティへ展開する要求。
    // 実処理は Application のフレーム境界（ApplicationRender.cpp）。MCP の instance_group と同じ関数（scene/InstanceGroupOps）を使う。
    bool pendingMakeInstanceGroup    = false;
    bool pendingExplodeInstanceGroup = false;
    // 生成直後のエンティティ名をその場で入力させたいときに Application が入れる。
    // HierarchyPanel が拾ってインライン編集を開始し、null に戻す。
    entt::entity requestRenameEntity = entt::null;
    std::string pendingLoadPath;
    std::string pendingGameLoadPath;  // Play 中の loadScene()（assets 相対）。フレーム境界で安全にロード
    bool pendingBuildGame = false;     // ビルド設定パネルの「ビルド」で立つ＝実行要求
    bool buildRunning = false;         // ビルドの裏ジョブが走っている（Application::StartBuildGame が立て、PollBuildGame が降ろす）
    f32  buildFraction = 0.0f;         // ビルドの進み 0..1（PollBuildGame が毎フレーム更新。ステータスバー / ビルド設定窓が読む）
    std::string buildStatusText;       // 「3/5 アセットのパック（123 / 456 ファイル）」など
    // ファイルメニュー「プロジェクトを閉じる」で立つ。Application がフレーム境界で
    // ランチャーへ戻す（削除等のファイル操作は一切不要＝現在の状態はそのままメモリに残す）。
    bool pendingCloseProject = false;
    // ★true なら未保存の確認モーダルを出さずに素通しする。立てるのは2種類:
    //   (a) MCP 由来 … AI はモーダルを押せないので、出すとツール呼び出しが固まる。
    //       MCP 側は dx12_ping の sceneDirty を見て自分で判断する契約（index.ts に明記）。
    //   (b) プロジェクト読み込み由来 … ロード中/ランチャー中は EditorLayer が呼ばれない＝
    //       モーダルを描く場所が無い。ここで止めると pendingLoadPath が消化されないまま残り、
    //       以後の open_scene が「already in progress」で永久に失敗する（実際に踏んだ）。
    //       プロジェクト切替の確認は BeginProjectLoad を呼ぶ「前」に UI 側で行うのが正しい。
    bool pendingLoadSkipConfirm  = false;
    bool pendingNewSceneSkipConfirm = false;
    // 直近ビルドの成果物フォルダ（完了後に Explorer で開くために保持）。
    std::string lastBuildDir;

    // ===== ビルド設定（Unity の Build Settings / Unreal の Packaging に相当）=====
    // ビルド設定ウィンドウ（showBuildSettings）で編集し、BuildGame() が参照する。
    struct BuildConfig
    {
        char title[128] = "Game";           // 製品名（game.unopak マニフェストの title・ゲーム窓のタイトル）
        int  width  = 1280;                 // ゲームウィンドウ幅
        int  height = 720;                  // ゲームウィンドウ高
        std::string startScene;             // 開始シーン（assets 相対。空=現在開いているシーン）
        std::string outputDir;              // 配置先の親フォルダ（空=ビルド時に選択）
        bool openFolderAfterBuild = true;   // 完了後に成果物フォルダを開く
    } buildConfig;

    bool pendingNewScene  = false;
    // 空でなければ pendingNewScene 実行時にこのパスへスターターシーンを保存する
    // （プロジェクト新規作成の初期シーン用。通常の「新規シーン」は空のまま）
    std::string pendingNewScenePath;
    bool showNewSceneDialog = false;
    bool newSceneDialogIsCreate = true;  // true=新規作成, false=名前を付けて保存
    char newSceneNameBuf[128] = {};

    // スクリプト作成ダイアログ
    bool showNewScriptDialog = false;
    char newScriptNameBuf[128] = {};

    // カスタムシェーダー作成ダイアログ
    bool showNewShaderDialog = false;
    char newShaderNameBuf[128] = {};

    // Undo/Redo
    UndoSystem undoSystem;
    // MCP（AI）の編集は必ずここを通して積む（「AI: <method>」のラベル・トランザクション・
    // onlyAi の undo）。★undoSystem より後に宣言すること（参照で持つので初期化順が要る）。
    McpUndoRouter mcpUndo{undoSystem};

    // ── 未保存フラグ ──
    // 変更の検知経路は2つある。どちらか一方でも食い違えば未保存。
    //  (1) undoSystem.EditSeq() … 変更のたびに ++ される単調増加カウンタ。
    //      Undo を積む操作と、MCP の書き込み系メソッドがここを進める。
    //  (2) settingsHash … シーン設定（ポスト/SSAO/空/フォグ等）の指紋。
    //      これらを触る窓は 20 箇所以上あって Undo を積まないので、
    //      Application が定期的に SceneSettingsFingerprint() で更新する。
    // Play 開始/終了ではリセットしない（Play 前に未保存だったなら Stop 後も未保存）。
    u64  sceneSavedSeq      = 0;
    u64  settingsHash       = 0;   // Application が毎回上書きする「現在値」
    u64  savedSettingsHash  = 0;   // 保存時点の値

    bool IsSceneDirty() const
    {
        return undoSystem.EditSeq() != sceneSavedSeq || settingsHash != savedSettingsHash;
    }

    // ── 人の未保存の変更（W05-02。自動保存が上書きしてよいかの判定）──
    // MCP 由来の変更だけなら偽。Undo を積む人の編集は LastHumanEditSeq、積まない人の編集は humanSettingsDirty。
    bool humanSettingsDirty          = false;  // settingsHash の変化による人の編集のみ（MarkEdited は LastHumanEditSeq に入る）
    bool autosaveBlockedByHumanEdits = false;  // 自動保存を止めている（MCP の結果に出す）
    bool IsSceneHumanDirty() const { return undoSystem.LastHumanEditSeq() > sceneSavedSeq || humanSettingsDirty; }

    // 未保存のシーンを捨てる要求の理由と起点（ConfirmDiscardScene が見る）。
    enum class DiscardReason : u8 { None, Quit, OpenScene, NewScene, FleetIdle, Launcher };
    struct PendingDiscard
    {
        // reason==None は「起点不明」。確認モーダルは出さない（MCP 経路で origin の書き忘れがあっても AI を固めない）。
        DiscardReason reason       = DiscardReason::None;
        EditOrigin    origin       = EditOrigin::Human;
        bool          virtualInput = false;
    };
    PendingDiscard pendingDiscard;

    // ── Play 中の変更を残す（E1。純ロジックは editor/PlayKeepCore.h）──
    playkeep::Session playKeep;

    // ── Play → Stop で Undo 履歴と選択を保つ（W05-11）──
    u64                   playUndoSeq = 0;      // Play 開始時の UndoSystem::PushSeq()
    u64                   playHumanSeq = 0;     // Play 開始時の UndoSystem::LastHumanEditSeq()（TruncateTo の第 2 引数）
    std::vector<uint64_t> playSelectionGuids;   // Play 開始時の選択（EntityGuid::value）

    // ── 名前を付けて保存の上書き確認（W05-12）。Ctrl+N の名前は既存の pendingNewScenePath を使う ──
    // forNewScene: 新規シーン（Ctrl+N）の作成先が既にあるときの確認。「上書き」で作成へ進む（保存ではなく空のシーンへ置き換える）。
    struct SaveAsOverwriteModal { bool open = false; std::string path; bool forNewScene = false; } saveAsOverwrite;

    // ── 新しいエンティティまでヒエラルキーを展開（W05-21）──
    bool revealInHierarchy = false;

    // ── AI（MCP）セッション ──
    // MCP でゲームを作っている間、未保存の確認モーダルは**絶対に出してはいけない**。
    // AI はモーダルを押せないので、出た瞬間にツール呼び出しが 8 秒でタイムアウトし、
    // 人間から見ると「エディタがハングした」としか見えない（実際に何度も踏んだ）。
    // 出さない代わりに Application が黙って本保存する（UpdateMcpAutoSave）。
    //
    // aiSessionActive … いま MCP クライアントが繋がっているか（毎フレーム更新）。
    //                   自動保存を回すかの判断はこちら。
    // aiSessionEver   … このエディタ起動中に一度でも繋がったか（切断しても落とさない）。
    //                   モーダルを出さない判断は**必ずこちら**を使う。接続の瞬断や
    //                   「Claude のセッションが終わった直後に人が窓を閉じる」で
    //                   「必ず出ない」が崩れるのを防ぐため。
    bool aiSessionActive = false;
    bool aiSessionEver   = false;
    // MCP の書き込み系が走ってからの残り秒。0 以下でディスクへ本保存する。負 = 保留なし。
    // 1 コールごとに保存すると数百体の配置で I/O が詰まるので、最後の書き込みから
    // 少し待ってまとめて書く（デバウンス）。
    f32 mcpSaveCountdown = -1.0f;
    // このセッションで退避（バックアップ）を取り終えたシーンのパス。
    // ★AI が壊した状態をそのまま上書き保存する機構になるのを防ぐ最後の砦なので、
    //   自動保存で最初に上書きする前に必ず 1 本残す。
    std::string mcpBackupTakenFor;
    // ── 未保存の確認モーダル ──
    // showUnsavedConfirm が true の間 ToolbarPanel がモーダルを描く。
    // ユーザーが選ぶと unsavedChoice に入り、Application::ConfirmDiscardScene が消化する。
    // ★MCP 経由（open_scene / new_scene / open_project）はここを通さない。
    //   AI はモーダルを押せないので出すと固まる。あちらは dx12_ping の sceneDirty で判断させる。
    enum class UnsavedChoice { None, Save, Discard, Cancel };

    // ── オートセーブからの復旧プロンプト ──
    // シーンを開いた直後、オートセーブの方が本体より新しければ「前回の続きが残っています」と聞く。
    // ★クラッシュ復旧をクラッシュハンドラでやらない理由: ハンドラ内から entt を走査して
    //   JSON を組むのはヒープも例外もスレッド安全性も壊れている状況で危険（しかも
    //   ヒープ破壊で落ちた場合は二重クラッシュしてクラッシュログすら残らない）。
    //   オートセーブのファイルを復旧元にすれば、ハンドラに一切触れずに済むうえ、
    //   電源断や強制終了もカバーできる。代償は「最後の数十秒」だけ。
    enum class AutosaveChoice { None, Restore, Discard };
    bool           showAutosaveRecovery = false;
    AutosaveChoice autosaveChoice       = AutosaveChoice::None;
    std::string    autosaveInfo;            // モーダルに出す説明（保存時刻など）

    // ── シーンの世代つきバックアップ（.dx12/backups/）と、読み込み失敗の案内 ──
    // 「以前の版に戻す」窓（ファイル メニュー、または壊れたシーンを開けなかったとき自動で）。
    bool        showSceneBackups = false;
    std::string sceneBackupTarget;       // 窓の対象シーンのフルパス
    std::string sceneBackupNotice;       // 窓の上に出す説明（読み込み失敗の理由など。空なら通常）
    std::string sceneBackupRestoreId;    // 窓で「この版に戻す」を押された世代 id（Application が消化する）
    // 開けなかった（壊れている・空・途中で切れている）シーン。空でない間は、空のシーンで本体を上書きしないよう
    // 自動保存・MCP の自動保存を止める。シーンを開き直せた / 新規作成したら空へ戻る。
    std::string sceneLoadFailedPath;
    bool          showUnsavedConfirm = false;
    UnsavedChoice unsavedChoice      = UnsavedChoice::None;
    // 未保存の確認モーダルに添える、未保存のツール窓（「パーティクルエディタ（xxx.json）」など）。
    // ConfirmDiscardScene(includeTools) が毎回書く。空ならシーンだけの確認。
    std::vector<std::string> unsavedToolLabels;

    // 保存に成功したときに呼ぶ。freshSettingsHash は「いま保存した内容」の指紋。
    // ★ポーリングで拾った古い値ではなく、保存の直前に取り直した値を渡すこと。
    //   古い値を渡すと、保存直前の設定変更が保存後に「新しい変更」として再検出される。
    void MarkSceneSaved(u64 freshSettingsHash)
    {
        sceneSavedSeq     = undoSystem.EditSeq();
        settingsHash      = freshSettingsHash;
        savedSettingsHash = freshSettingsHash;
    }

    // クリップボード（Ctrl+C/V 用。エンティティの JSON スナップショット）
    std::vector<std::string> clipboard;

    // ---- [I] インスペクタ（フェーズ 1b）----
    // 固定（ロック）中のエンティティ。null = 選択に追従。InspectorPanel が毎フレーム書く鏡（UI 自動テスト / 他パネルが読む）。
    entt::entity inspectorPinned = entt::null;

    // エディタ UI アイコン（Application が所有・populate。null/0 ならテキスト表示にフォールバック）
    const EditorUiIcons* icons = nullptr;

    // ===== [A] アセットブラウザ（フェーズ 1b）=====
    // アセットブラウザ本体（EditorLayer::Initialize が設定。UI 自動テスト / 計測が窓を介さず状態を読むための口）。
    class AssetBrowserPanel* assetBrowser = nullptr;
    // OS（エクスプローラー）からメイン窓へドロップされたファイル（Window の WM_DROPFILES が積み、アセットブラウザが消費する）。
    // x / y はクライアント座標（物理 px）。ビューポート矩形の中ならシーンへ配置、それ以外は現在のフォルダへ取り込む。
    struct OsFileDrop
    {
        std::vector<std::wstring> paths;   // ドロップされたファイル / フォルダの絶対パス（UTF-16。パスの欠落を避けるため wstring のまま持つ）
        float x = 0.0f, y = 0.0f;
    };
    std::vector<OsFileDrop> pendingOsDrops;

    // Inspector のモデル差し替え（フレーム境界で SwapEntityModel が処理）。
    // 【2026-07-20 追記・解決済み】かつてここに「メンバを中間に挿入するとヒープ域外書き込みが
    // pendingLoadPath を直撃してクラッシュするので必ず末尾へ足すこと」という注意書きがあったが、
    // 真因は域外書き込みではなく ninja のヘッダー依存の再コンパイル取りこぼしだった。
    // 古い .obj が旧レイアウトのオフセットへ書き、新しい .obj が新オフセットから読むことで
    // 「floatパターンでメンバが壊れる」ように見えていた(v1.4.4 の EditorLayer.cpp.obj でも再発)。
    // → メンバはどこへ足してもよい。ただしヘッダーを変更した日は build/release を消して
    //    クリーンビルドすること(installer/build.ps1 が stale obj を検出して配布を止める)。
    std::vector<PendingModelSwap> pendingModelSwaps;

    // エンジン診断パネル（UI 自動テストの実行・結果表示。ツール > エンジン診断）
    bool showEngineDiagnostics = false;

    // 地形ツール窓（ハイトフィールド地形の作成 / スカルプトブラシ / 浸食 / 山の一発生成）。
    // VfxEditor 等と同じ独立フローティング窓なので AnyToolWindowOpen には含めない。
    // ヒエラルキー「＋エンティティ追加 → 地形」で開き、Terrain 付きエンティティを選ぶと自動で開く。
    bool showTerrainEditor = false;

    // 植生ツール窓（F1: FoliageLayer への散布 / 円ブラシ / シーンの風）。TerrainEditor と同じ独立フローティング窓。
    // 「ツール → 植生ツール」または FoliageLayer の Inspector の「植生ツールを開く」で開く。
    bool showFoliageTool = false;

    // ===== ライティング編集（editor/LightHandles.* / editor/panels/LightingPanel.*）=====
    // ライティング・パネル（シーンの光を1画面で詰める）。VfxEditor 等と同じ独立フローティング窓
    // として開くので AnyToolWindowOpen には含めない＝右下タブ領域を占有しない。
    bool showLighting = false;
    // ライティング / マテリアルエディタ（既定はフローティング）を、ワークスペースが右カラムなどへドックする指定の間だけ true（WorkspaceManager が毎フレーム更新）。
    // false の間は NoDocking のまま浮かせ、パレットやドラッグでビューポート中央のドックへ吸い込まれないようにする。
    bool lightingDocked = false;
    bool materialEditorDocked = false;
    // ドックから浮かせた窓へ戻した直後（次に開いた Begin で、ドック中の細い大きさではなく既定の大きさ・位置へ戻す。一度だけ使う）
    bool lightingUndocked = false;
    bool materialEditorUndocked = false;
    // シーンビューで全ライトの影響範囲（点=半径リング / スポット=コーン）を薄いワイヤで常時表示。
    // 選択中でなくても見えるので「どこまで光が届くか」を一望できる。
    bool lightWireAll = false;
    // ライティング・パネルの「環境マップを適用 / 再ベイク」で立つ。Application がフレーム境界で
    // 消費し、m_loadedSkyboxPath をクリアして IBL を焼き直す（Skybox / IBL 窓のボタンと同じ動作）。
    bool pendingSkyboxRebake = false;

    // スカルプト窓（任意メッシュの頂点スカルプト。洞窟・アーチ・岩などの異形）。
    // 地形ツール窓と同じ独立フローティング窓なので AnyToolWindowOpen には含めない。
    // ヒエラルキー「＋エンティティ追加 → スカルプト」で開き、SculptMesh 付きを選ぶと自動で開く。
    bool showSculptEditor = false;

    // ナビメッシュ窓（追いかける AI 用の経路探索メッシュを焼く）。
    // 地形/彫刻と同じ独立フローティング窓なので AnyToolWindowOpen には含めない。
    // メニュー「ツール > ナビメッシュ」で開く。
    bool showNavMesh = false;

    // リファレンスレンダー窓（DXR パストレーサー。独立フローティング窓。メニュー「ツール > リファレンスレンダー」）。
    bool showPathTracer = false;

    // ハードウェア窓（Arduino / ESP32 の接続状態と一発書き込み。メニュー「ツール > ハードウェア」）。
    bool showHardware = false;

    // ===== ショートカット / コマンドの要求フラグ（editor/EditorCommands.cpp が立て、下記の担当が消費）=====
    // Application / ToolbarPanel / EditorLayer は消費側。フレーム境界で処理する pendingUndo 等と同じ流儀。
    bool pendingSaveScene        = false;   // 保存（Ctrl+S）。Application が Editor モードで処理し、通知も出す
    bool pendingOpenSceneDialog  = false;   // シーンを開く（Ctrl+O）。ToolbarPanel がファイルダイアログを出す
    int  pendingPlayRequest      = 0;       // 0=なし / 1=Play / 2=Stop。EditorLayer が Play/Stop 要求へ変換する
    // 反射プローブの再キャプチャ要求（Inspector のボタン → Application が次フレームで焼く）。
    //   reflProbeCaptureEntity = 特定の 1 個 / reflProbeCaptureAll = シーン内の全部。
    entt::entity reflProbeCaptureEntity = entt::null;
    bool         reflProbeCaptureAll    = false;
    // Application が毎フレーム書く Inspector 表示用の状態（焼き済みか / 何秒前か）。
    entt::entity reflProbeStatusEntity  = entt::null;   // 以下は選択中エンティティ分だけ
    int          reflProbeStatusState   = 0;            // 0=プローブ無し/未登録 1=焼き待ち 2=焼き済み
    float        reflProbeAgeSec        = 0.0f;
    bool pendingFocusSelection   = false;   // 選択へカメラを寄せる（F / パレットのジャンプ）。Application が処理
    int  paletteRequest          = 0;       // 0=なし / 1=コマンドパレット(Ctrl+K) / 2=クイックオープン(Ctrl+P)
    bool paletteOpen             = false;   // パレット表示中（ショートカットを止める）
    bool whatsNewRequest         = false;   // 「更新内容を表示」（help.whatsNew）。Application::RenderWhatsNewPopup が消化する
    bool pendingToggleFullscreen = false;   // ボーダレスフルスクリーン切り替え（F11 は Window が直接処理。パレット用）

    // Application が毎フレーム書く（ショートカット判定に使う）。
    bool appForeground = true;    // エディタ窓が前面か（仮想入力中は常に true）
    bool mouseCaptured = false;   // 右ドラッグのフライ等でマウスを掴んでいるか

    // フォーカスのあるパネル（Del / F2 が「押した先のパネルだけ」で効くようにする）。
    // EditorLayer がフレーム冒頭に ImGui の NavWindow（最後にフォーカスされた窓）の名前から決める。
    // ビューポート / ツールバー / ステータスバー / トーストは None、フローティングのツール窓は Other。
    enum class Panel : unsigned char { None, Hierarchy, Inspector, AssetBrowser, Console, Other };
    Panel focusedPanel     = Panel::None;   // None = ビューポート（どのパネルにもフォーカスが無い）

    // ---- [H] ヒエラルキー（フェーズ 1b）----
    // HierarchyPanel::Render の CPU 時間（ms。直近フレーム。UI テスト hier_perf_100k と診断用）
    float hierRenderMs = 0.0f;
    // ヒエラルキーの型フィルタ（HierarchyLogic.h の TypeMask ビット。0 = 絞らない）。W の prefs へ永続化する
    unsigned int hierTypeFilter = 0;

    // エディタカメラ（EditorLayer が毎フレーム写す）。「カメラの前に作る」の位置決めに使う。
    DirectX::XMFLOAT3 camPos{0.0f, 1.7f, -5.0f};
    DirectX::XMFLOAT3 camFwd{0.0f, 0.0f, 1.0f};
    bool camValid = false;

    // 右下のトースト通知（ui::Toast と同じ。パネルから ctx.Notify(...) で呼べる）。
    void Notify(ui::ToastKind kind, std::string message, float seconds = -1.0f) const
    {
        ui::Toast(kind, std::move(message), seconds);
    }
    // オーディオミキサー窓（バスのメーター/フェーダー・スナップショット・鳴っている音）。
    // 他の独立フローティング窓と同じく AnyToolWindowOpen には含めない。
    // メニュー「ツール > オーディオミキサー」で開く。
    bool showAudioMixer = false;
};

} // namespace dx12e
