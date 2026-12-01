#pragma once

#include <string>

#include "editor/EditorIcons.h"   // ICON_PLUS（kBtnAdd*）

#pragma warning(push)
#pragma warning(disable: 4100 4189 4201 4244 4267 4996)
#include <imgui.h>                // ImGuiID
#pragma warning(pop)

// UI テスト（ImGuiTestEngine）の共有部。
// テストの本体（T_*）は UiTestHarness.cpp の無名名前空間（5,600 行超）に置かれていて、
// そのままでは各レーンが表の外へ関数を足すことになる。そこで、レーンのテストは
// src/gui/uitests/lane_{a,b,c,d}.cpp に置き、ここの共有ヘルパと宣言を通して書く。
//
//   - 各レーンの本体の宣言は、下の自分のレーンのブロック（lane-X:decl）に足す。
//   - 登録は UiTestHarness.cpp の kTests の自分のレーンのブロックに 1 行足す。
//   - 共有ヘルパを足したいときは「依頼」としてメインへ（ここは L1 が所有）。

struct ImGuiTestContext;   // グローバル名前空間（imgui_test_engine 提供）

namespace dx12e
{

class Application;
class EditorContext;

namespace uitest
{

// ---- 共有ヘルパ（定義は UiTestHarness.cpp 末尾の uitest 区画。中身は無名名前空間の同名ヘルパへの転送）----
Application*   App();        // テスト中の Application（無ければ nullptr）
EditorContext* Editor();     // App()->GetEditorContext()（無ければ nullptr）
// テストの手順をクラッシュレポートとログへ残す（UiTestHarness.cpp の Step と同じ）
void LogStep(ImGuiTestContext* ctx, const char* fmt, ...);

// 窓を前面にして ID を返す（0 = 窓が出ていない）。windowRef は "//窓名" 形式（kWin*）
ImGuiID FocusWindow(ImGuiTestContext* ctx, const char* windowRef);
// "//窓名/##子ID" 形式から子ウィンドウ込みで窓 ID を引く
ImGuiID ChildWindowId(ImGuiTestContext* ctx, const char* pathRef);
// 窓の中の項目の有無（ID パスで引く。ラベル走査はしない）
bool ItemExistsIn(ImGuiTestContext* ctx, ImGuiID windowId, const char* path);
// 窓の中の項目をクリック（無ければテスト失敗）
bool ClickPath(ImGuiTestContext* ctx, ImGuiID windowId, const char* path);
// 開いているポップアップの項目のうち、ラベルに needle を含むものをクリック
bool ClickPopupItemContaining(ImGuiTestContext* ctx, const char* needle);
// ヒエラルキーの「エンティティ追加」から type を追加 / 最後の行を選択
void AddEntity(ImGuiTestContext* ctx, const char* type);
void SelectLastEntity(ImGuiTestContext* ctx);
// EditorContext のトグルで窓を開く（前面に出して ID を返す。開けなければテスト失敗）/ 閉じる
ImGuiID OpenToolWindow(ImGuiTestContext* ctx, bool EditorContext::* flag, const char* windowRef);
void CloseToolWindow(ImGuiTestContext* ctx, bool EditorContext::* flag);
// テスト中に出たエラーログの収集（Begin で開始し、End で収集分を返す）
void LogWatchBegin();
std::string LogWatchEnd();

// ---- 対象ウィンドウ・ボタン名（先頭の "//" は絶対参照。値の唯一の定義はここ。UiTestHarness.cpp も using で使う）----
inline constexpr const char* kWinHierarchyName = "ヒエラルキー";   // ImGui::Begin に渡している生の名前
inline constexpr const char* kWinHierarchy   = "//ヒエラルキー";
inline constexpr const char* kWinInspector   = "//インスペクター";
inline constexpr const char* kWinConsole     = "//コンソール";
inline constexpr const char* kWinAssets      = "//アセットブラウザ";
inline constexpr const char* kWinToolbar     = "//##Toolbar";
inline constexpr const char* kWinVfx         = "//パーティクルエディタ###VfxEditorPanelFloating";
inline constexpr const char* kWinUiEditor    = "//UIエディタ###UiEditorPanelFloating";
inline constexpr const char* kWinMaterial    = "//マテリアルエディタ###MaterialEditorFloating";
inline constexpr const char* kWinMatLibrary  = "//マテリアルライブラリ (Poly Haven)###MaterialLibraryFloating";
inline constexpr const char* kWinBuild       = "//ビルド設定";
inline constexpr const char* kWinLighting    = "//ライティング###LightingPanelFloating";
inline constexpr const char* kWinTerrain     = "//地形ツール###TerrainToolFloating";
inline constexpr const char* kWinSculpt      = "//スカルプト（異形）###SculptToolFloating";
inline constexpr const char* kWinNavMesh     = "//ナビメッシュ###NavMeshFloating";
inline constexpr const char* kWinAudioMixer  = "//オーディオミキサー###AudioMixerFloating";
inline constexpr const char* kWinVfxAssetList = "//パーティクルエディタ###VfxEditorPanelFloating/##VfxAssetList";
inline constexpr const char* kWinVfxMain      = "//パーティクルエディタ###VfxEditorPanelFloating/##VfxMain";
inline constexpr const char* kWinVfxEmission  = "//パーティクルエディタ###VfxEditorPanelFloating/##VfxMain/##VfxEmission";
inline constexpr const char* kBtnAddEntity    = ICON_PLUS " エンティティ追加";      // EditorIcons.h（Lucide グリフ + ラベル）
inline constexpr const char* kBtnAddComponent = "###AddComponent";
inline constexpr const char* kMenuScript      = "スクリプト";

// ---- 各レーンのテスト本体の宣言（void(ImGuiTestContext*)）----
// ==== lane-A:decl begin ====
void T_AutosaveHumanEditNotWritten(ImGuiTestContext* ctx);   // W05-02
void T_AutosaveProtectRollingSlot(ImGuiTestContext* ctx);    // DF-W05-R2-02
void T_AutosaveProtectKeepsForcedMerge(ImGuiTestContext* ctx);   // DF-W05-R3-01
void T_MatgraphZoomStress(ImGuiTestContext* ctx);   // MOD-ED-01 / MOD-ED-14
void T_WsAnimationPlaceholder(ImGuiTestContext* ctx);   // W1-A10
void T_VfxApplyConfirm(ImGuiTestContext* ctx);   // W1-A15
void T_ModalBlocksSceneActions(ImGuiTestContext* ctx);        // W1-A16 (a)
void T_SaveUntitledAsksName(ImGuiTestContext* ctx);           // W1-A16 (b)
void T_ConsoleErrorFocusOnce(ImGuiTestContext* ctx);          // W1-A16 (c)
void T_RenameTypedExtNotDoubled(ImGuiTestContext* ctx);       // W1-A16 (d)
void T_UndoToSavedStateClearsDirty(ImGuiTestContext* ctx);    // W1-A16 (e)
void T_UndoToBaselineWithoutSave(ImGuiTestContext* ctx);      // W1-A16 (e)
void T_VfxTickEachFrame(ImGuiTestContext* ctx);               // FU-E-1
void T_ShadingRevisionAppliedInRunLoop(ImGuiTestContext* ctx); // FU-E-2
void T_UnsavedConfirmSaveUntitledAsksName(ImGuiTestContext* ctx); // W1-A16 (b)/(f)
void T_NewSceneConfirmUnderVirtualInput(ImGuiTestContext* ctx);   // W1-A16 (f)
void T_UndoAfterSaveAsStaysDirty(ImGuiTestContext* ctx);     // W1-A16 (e)
void T_GameLuaUnderProjectRoot(ImGuiTestContext* ctx);        // W1-A16 (g)
void T_ViewportToolUnderlineHosted(ImGuiTestContext* ctx);    // FU-E-11
void T_ConsoleDefaults(ImGuiTestContext* ctx);                // W1-A13
void T_ViewportQualityPreset(ImGuiTestContext* ctx);          // W1-A8
void T_GraphiteChrome(ImGuiTestContext* ctx);                 // W1-A7
void T_PlayFrameGutterFill(ImGuiTestContext* ctx);            // v3.0.1 ui-1 / ui-4
void T_PlayWorkspaceKeepClean(ImGuiTestContext* ctx);         // v3.0.1 ui-2
void T_WorkspacesDockPanels(ImGuiTestContext* ctx);           // v3.0.1 ui-3
void T_PlayOwnCameraFrustumHidden(ImGuiTestContext* ctx);     // v3.0.1: 描画中のカメラ自身の枠は描かない
void T_MaterialEditorNoClip(ImGuiTestContext* ctx);           // v3.0.1: マテリアルのワークスペースで切れない
void T_GridOverlay(ImGuiTestContext* ctx);                    // W2-A5（uitests/lane_a_av.cpp）
void T_UndoHistoryJump(ImGuiTestContext* ctx);                // W2-A4（uitests/lane_a_av.cpp）
void T_UndoPlayStopFull(ImGuiTestContext* ctx);               // W2-A3 / BUG-05 / BUG-32
void T_UndoDeleteRestoresSelection(ImGuiTestContext* ctx);    // W2-A3 / BUG-32(a)
void T_InspectorRegistrySections(ImGuiTestContext* ctx);      // W2-A8b / G8 / RQ-C5
void T_ViewportIconPick(ImGuiTestContext* ctx);               // W2-A6（uitests/lane_a_av.cpp）
void T_SelectionMarksTiers(ImGuiTestContext* ctx);            // W2-A7（uitests/lane_a_av.cpp）
void T_WindowNamesLegacyIds(ImGuiTestContext* ctx);           // W2-A10
void T_ConfirmModalScrim(ImGuiTestContext* ctx);              // W2-A9 / GG §5.3
void T_ConfirmEscCloses(ImGuiTestContext* ctx);               // W2-A9 / Esc で確認ダイアログが閉じる
void T_LauncherGraphite(ImGuiTestContext* ctx);               // W2-A11（uitests/lane_a_av.cpp）
void T_WhatsNewGraphiteStagger(ImGuiTestContext* ctx);        // W2-A11（uitests/lane_a_av.cpp）
// ==== lane-A:decl end ====
// ==== lane-B:decl begin ====
void T_SaveAsOverwriteConfirm(ImGuiTestContext* ctx);   // W05-12
void T_NewSceneNameKept(ImGuiTestContext* ctx);         // W05-12
void T_NewSceneCancelKeepsNoPath(ImGuiTestContext* ctx); // W05-12
void T_PlayStopKeepsUndo(ImGuiTestContext* ctx);        // W05-11
void T_AssetRenameKeepsExt(ImGuiTestContext* ctx);      // W05-13
void T_LuaPropUndo(ImGuiTestContext* ctx);               // W05-14
void T_EditorSfxBackground(ImGuiTestContext* ctx);       // W2-BD-B6
void T_EditorSfxWired(ImGuiTestContext* ctx);            // W2-BD-B6b
// ==== lane-B:decl end ====
// ==== lane-C:decl begin ====
void T_CreateEntitySelects(ImGuiTestContext* ctx);   // W05-21
void T_SphereSubdivNewOnly(ImGuiTestContext* ctx);   // C13（BUG-45）
// ==== lane-C:decl end ====
// ==== lane-D:decl begin ====
// ==== lane-D:decl end ====

} // namespace uitest
} // namespace dx12e
