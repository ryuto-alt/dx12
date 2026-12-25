#pragma once
// ===========================================================================
// AppAccess（W05-01b）: Application の private に触れる関数の入口。
//   Application.h は W7 まで凍結なので、private への出入り口はここへ static で足す。
//   例: static void SetQualityPreset(Application&, QualityPreset);
//   include するのは使う TU だけ（Application.h からは include しない）。
//   各レーンは自分のブロックだけに追記し、定義は自分の .cpp に書く。
// ===========================================================================
#include "core/Application.h"
#include "editor/EditorContext.h"
#include "renderer/TaaSettings.h"
#include "renderer/UpscalerMath.h"

namespace dx12e
{
enum class QualityPresetId : u8;   // renderer/QualityPreset.h
struct GpuFacts;                  // renderer/QualityAuto.h
struct QualityScenePack;          // core/QualityPresetScene.h
class TaaPass;                    // renderer/TaaPass.h（W2-BD-B2）
struct McpDeferred;               // core/mcp/McpDeferred.h（W2-A1: QueueImageEncode の引数。使う TU が include する）
struct ImageEncodeOpts;           // A13 が定義する（画像の書き出しの指定）。宣言だけなのでここは前方宣言
namespace editorgrid { struct GridFrameInputs; }   // editor/viewport/GridFrame.h（A5）
namespace editoricons { struct IconsFrameInputs; struct IconsLastStats; }   // editor/viewport/IconsFrame.h（A6）
struct AppAccess
{
    // ==== lane-A begin ====
    // W05-02: 人の未保存の変更を自動保存が上書きしない（定義は mcp/ApplicationMcpLaneA.cpp）。
    //   ProtectHumanEdits       … 人の未保存の変更があれば、本体に書かずに SceneBackup へ退避する。退避できた / 不要なら true。
    //   ProtectHumanEditsOrSave … 人の変更が無ければ本体へ保存（MCP 由来の変更だけ）。有れば ProtectHumanEdits。
    // force=true: 間引き・同じ状態の省略をせず必ず今の状態を新しい世代へ残す（閉じる・開く・置き換えの全経路）。
    // includeMcp=true: 人の変更が無くても（MCP 由来だけでも）退避する（Play 中で本体へ書けないとき）。
    static bool ProtectHumanEdits(Application&, EditorContext::DiscardReason, bool force = false, bool includeMcp = false);
    static bool ProtectHumanEditsOrSave(Application&, EditorContext::DiscardReason);
    // MCP の dispatch の前後（書き込み系だけ。読み取り専用は呼ばない）。Pre は人の settings 変更を拾う。
    static void McpWriteBegin(Application&, const std::string& method);
    static void McpWriteEnd(Application&);
    // シーンを置き換える MCP（open_scene / new_scene / scene_backups restore）の前。人の変更を退避する。失敗なら false（置き換えない）。
    static bool ProtectBeforeSceneReplace(Application&, EditorContext::DiscardReason);
    // 定期の settings 指紋の更新（active=false は Play 中などで判定しない）。
    static void PollHumanSettings(Application&, bool active, u64 freshHash);
    // MarkSceneClean の後（保存済みに揃えた）。
    static void OnSceneMarkedClean(Application&);
    // 保存点の追跡（毎フレーム、PollHumanSettings から）。保存した内容の指紋を取り、Undo / Redo で内容が保存した状態へ
    // 戻ったら「未保存」を解く（W1-A16 / R1-09）。
    static void TrackSavePoint(Application&, u64 freshSettingsHash);
    // 保存系と editor_state の MCP 結果に autosave: { blockedByHumanEdits, lastBackupId } を足す（真なら warnings[] にも）。
    static void AnnotateAutosave(Application&, nlohmann::json& resp, const std::string& method);
    // 未保存の新規シーン（_mcp_untitled_*）の置き場: <project>/.dx12/untitled/
    static std::string UntitledDir();
    // UI テスト用: 自動保存の退避の最短間隔の起点を消す（実時間で 30 秒待たずに次の退避を撮れるように）。
    static void ResetAutoProtectThrottleForTest();
    // FU-E-16: 保存点の判定（SceneContentHash）の負荷。実行回数・Undo の深さが違って省いた回数・直近と最大の時間（ms）。UI テスト用。
    static void SavePointHashStats(u64& runs, u64& skipped, double& lastMs, double& maxMs);
    // W05-04: GraphicsDevice の caps（DeviceCaps.h を include した TU だけが型を使える）。デバイスが無ければ nullptr。
    static const struct DeviceCaps* GetDeviceCaps(Application&);
    // W1-A10: エディタのプレビュー再生中のシーケンス名（無ければ空。定義は core/ApplicationSequencer.cpp）。UI テスト用。
    static std::string SequenceEditorPlayingDoc(Application&);
    // UI テスト用: エディタのシーケンス編集セッションを終える（元の値へ戻す）。
    static void SequenceEditorStopForTest(Application&);
    // UI テスト用: 読み込んだ .dxseq の文書を閉じる / その assets 相対パス（テストが一覧に文書を残さないため）。
    static void SequenceCloseDocForTest(Application&, const std::string& nameOrRel);
    static std::string SequenceDocRelForTest(Application&, const std::string& nameOrRel);   // 開いていなければ空
    // v3.0.1: UI テスト用。シーンビューのカメラ（一時停止中に飛び回る視点）を dx だけ横へ動かす。
    static void NudgeViewCameraForTest(Application&, float dx);
    // ---- W2-A1: W2 の口（IF チャンク）。本体は後の項目が入れる（OnSceneEntitiesRebuilt だけはこの IF で空の定義）----
    //   EditorGridOverlayActive … ビューポートの床グリッドの重ねを描く状態か（A5。vpPrefs.grid.enabled とビューの種類・Play 中の判定を 1 か所に集める）。
    //   PrimaryViewForOverlay   … 重ねの描画が使う主ビューの記述。C の ctx の結線が間に合わないときの予備（無ければ nullptr）。
    //   OnSceneEntitiesRebuilt  … シーンのエンティティを作り直した後（A3 の GuidIndex の作り直し）。呼ぶのは BS の RQ-B4。この IF では空。
    static bool EditorGridOverlayActive(const Application&);
    static const ViewDesc* PrimaryViewForOverlay(const Application&);
    static void OnSceneEntitiesRebuilt(Application&);
    // W2-A3: Stop の復元の後に GuidIndex を作り直し、Play 中に積まれた Undo を捨てる（id を保てず生 id のコマンドがあれば全部捨てる）。
    static void OnStopRestoreUndo(Application&, bool idsPreserved);
    // W2-A3 / BUG-32（UI テスト用）: ヒエラルキーの開閉の状態。IsOpen は 0 = 閉 / 1 = 開 / -1 = パネルが無い。
    static void HierarchySetOpenForTest(Application&, entt::entity e, bool open);
    static int  HierarchyIsOpenForTest(Application&, uint64_t guid);
    // ==== lane-A end ====

    // ==== lane-A:av begin ====
    // AV（W2 の副レーン）の宣言はここへ足す（lane-A ブロックの外・兄弟。入れ子にしない）。
    //   QueueImageEncode … 画像の符号化（PNG / JPEG など）を保留キューへ積み、フレーム境界の外で書き出して McpDeferred へ返す（A13）。
    static void QueueImageEncode(Application&, const McpDeferred&, const ImageEncodeOpts&);
    //   PumpImageEncode  … ワーカーの符号化が終わったものを McpBridge へ返す（メインスレッド。FinishFinalScreenshot が毎フレーム呼ぶ）。
    static void PumpImageEncode(Application&);
    //   EditorGridBind  … 床グリッドの機能（EditorGridFeature）が読む Application を結ぶ（RegisterMcpLaneAMethods から 1 回。A5）。
    //   EditorGridFrame … このフレーム後段のグリッドを描くか・高さ・濃さ・間隔を詰める（結ばれていなければ false）。
    //   EditorGridSetLegacy … 旧の経路（フォワードのパス 2）を使う A/B の切替（既定 false = 後段のグリッド）。set_viewport_prefs {grid:{legacy}}。
    static void EditorGridBind(Application&);
    static bool EditorGridFrame(editorgrid::GridFrameInputs&);
    static void EditorGridSetLegacy(bool legacy);
    static bool EditorGridLegacy();
    //   EditorGridSetMaskOnly … デバッグ出力: ビューポートを黒で塗ってグリッドの被覆だけを白で描く。set_viewport_prefs {grid:{maskOnly}}。
    static void EditorGridSetMaskOnly(bool maskOnly);
    static bool EditorGridMaskOnly();
    //   EditorIconsFrame … このフレームのビューポートのアイコン / 補助線（EditorIconsFeature。A6）を描くか・元になるレジストリ / 選択 / ホバーの位置を詰める。
    //                      描かないフレームは直近の数（EditorIconsLastStats）を 0 に戻す。結ばれていなければ false。
    //   EditorIconsReport … Feature が集めた数を残す（UI テスト用）。EditorIconsLastStats … それを読む。
    static bool EditorIconsFrame(editoricons::IconsFrameInputs&);
    static void EditorIconsReport(const editoricons::IconsLastStats&);
    static editoricons::IconsLastStats EditorIconsLastStats();
    // ==== lane-A:av end ====

    // ==== lane-B begin ====
    // W05-13: モデルのサムネイルのキャッシュ済みハンドル（0 = まだ無い）。UI テスト用。
    static uint64_t ModelThumbHandle(Application& app, const std::string& path);
    // W1-BD4（UnoFX）: 定義は mcp/ApplicationMcpLaneB.cpp。
    //   VfxBindHost … renderer/vfx の Runtime へ「レジストリ・dt・品質・保留中の配置」の口を入れる。
    //                 MCP の登録口と VfxTick が呼ぶ。
    //   VfxPlace    … .uvfx（preset 名 or assets 相対パス）のエフェクトを 1 つ置く（Undo 1 件。呼び出し中の MCP の積み口に載る）。失敗は false と err。
    static void VfxBindHost(Application&);
    //   VfxTick     … ★毎フレーム 1 回、Editor / ゲームの更新（コマンド記録の外）から呼んでほしい（依頼: Application.cpp の持ち主へ）。
    //                 初回に VfxBindHost を呼び（MCP を使わない起動でも VFX が出る）、保留中の配置（pendingVfxPlace）を Editor モードだけで消化する。
    static void VfxTick(Application&);
    static void VfxPreloadScene(Application&);   // 場面が使うエフェクトの PSO を裏で先に作る（VfxTick が呼ぶ）
    // W2-BD-B2（定義は mcp/ApplicationMcpLaneB.cpp）:
    //   TaaPassOf         … TaaPass（無ければ nullptr）。
    //   ParticleDrawCount … 旧系の粒子の生きている数 + UnoFX の生きている粒子数（0 ならリアクティブのコストは 0）。
    //   DistortionSrv     … 歪みを描いたフレームの歪みバッファの SRV（描いていなければ false）。
    //   ReactiveBindHost  … ReactiveMaskFeature の問い合わせ口を結線する（VfxTick が初回に呼ぶ）。
    static TaaPass* TaaPassOf(Application&);
    static int  ParticleDrawCount(const Application&);
    static bool DistortionSrv(const Application&, D3D12_GPU_DESCRIPTOR_HANDLE& out);
    static void ReactiveBindHost(Application&);
    static bool VfxPlace(Application&, const std::string& presetOrAsset, const DirectX::XMFLOAT3& worldPos, entt::entity parent,
                         const std::string& name, entt::entity& outEntity, std::string& outAsset, std::string& err);
    // ==== lane-B end ====

    // ==== lane-B:bs begin ====
    // BS（W2 の副レーン。起動画面・UI 効果音）の宣言はここへ足す（lane-B ブロックの外・兄弟。入れ子にしない）。
    // W2-BD-B4: get/set_startup_sound_mode の登録（定義は mcp/ApplicationMcpLaneB.cpp の lane-B:bs。Application.h は凍結なのでここ経由）。
    static void BsRegisterMcp(Application&);
    // W2-BD-B6: UI テスト用の窓口（定義は mcp/ApplicationMcpLaneB.cpp の lane-B:bs）。Application.h は凍結なのでここ経由。
    static AudioSystem*  BsAudio(Application&);
    static ScriptEngine* BsScript(Application&);
    // W2-BD-B6b: UI テスト用。ビルドが成功で終わった状態の BuildJob を置く（実ビルドは走らせない）。通知は次の PollBuildGame が実経路どおり出す。
    static void BsMockBuildSucceeded(Application&);
    // W2-GR2（GR-3）: 使わない描画機能の遅延初期化（定義は core/ApplicationLazyFeatures.cpp）。Application.h は凍結なのでここ経由。
    //   LazyFeatureAtInit  … Initialize の元の位置から呼ぶ。即時に作る（エディタ・設定「常に」・シーンが要るとき）/ 作らずに始める（配布ゲームの既定）/ 作らない（設定「使わない」）を決める。
    //   LazyFeaturesTick   … 毎フレーム（Update の頭）。シーン / 設定 / MCP が要求した機能を、初めて要るときに作る（作るときだけ GPU 待ちが入る）。
    //   設定（settings.json。PersistGet）: feature_raytracing / feature_dlss / feature_ssgi = 0 使わない / 1 自動（既定）/ 2 常に起動時に作る。環境変数 DX12E_LAZY_INIT=0|1 で遅延を強制オフ / オン（検証用）。
    enum class LazyFeature : u8 { Upscaler, ScreenSpaceGi, Raytracing };
    struct LazyImpl;   // 本体の入れ子クラス（定義は ApplicationLazyFeatures.cpp。friend の入れ子なので Application の private に触れる）
    static void LazyFeatureAtInit(Application&, LazyFeature);
    static void LazyFeaturesTick(Application&);
    // 動的解像度（DRS。定義は core/ApplicationDynamicResolution.cpp）。既定 OFF で、OFF の間はどれも何もしない。
    //   DrsUpdateResolution … UpdateRenderResolution の先頭（フレーム外）。true なら内部解像度を決めた（従来の経路を通らない）。
    //   DrsFrameBegin       … GpuTimer::NewFrame の直後。計測を制御へ渡し、差し替えた RT を有効にする。
    //   DrsTaaSettings      … DLSS を使わない間は TAAU で解く設定の写しを返す。DrsDlssQuality … DLAA を Quality に読み替える。
    //   DrsSet / DrsJson    … MCP の set_render_scale / get_render_scale の drs の欄。
    struct DrsImpl;
    static void DrsLoad(Application&);
    static bool DrsUpdateResolution(Application&, u32 dispW, u32 dispH);
    static void DrsFrameBegin(Application&, ID3D12GraphicsCommandList* cmd, u32 slot);
    static bool DrsActive();
    static bool DrsResolvesByTaau();
    static TaaSettings DrsTaaSettings(const TaaSettings&);
    static upscale::DlssQuality DrsDlssQuality(upscale::DlssQuality);
    static nlohmann::json DrsJson(const Application&, int history);
    static void DrsSet(Application&, const nlohmann::json& params);
    static void DrsShutdown();
    // ==== lane-B:bs end ====

    // ==== lane-C begin ====
    // W1-C1: 品質プリセット（定義は core/QualityPresetApply.cpp。自由関数の窓口は core/QualityPresetApply.h）。
    //   QualityPresetId は renderer/QualityPreset.h（使う TU が include する。ここは前方宣言で重くしない）。
    static bool SetQualityPreset(Application&, QualityPresetId, bool recordUndo, bool autoOn = false);   // autoOn = 「自動」が選んだ（id は段の土台）
    static QualityPresetId GetQualityPreset(const Application&);
    // W1-C7: 品質プリセットの本体（定義は QualityPresetApply.cpp）。caps（DXR / DLSS）の問い合わせ、現在のシーンが選択中のプリセットと
    //   一致しているか、Undo / Redo の復元。
    //   ReloadQualityPresetFromSettings は互換のために残した空の関数（GetQualityPreset が毎回 settings.json を引くので呼ぶ必要は無い）。
    static void QueryQualityCaps(const Application&, bool& dxr, bool& dlss);
    static bool QualityMatchesScene(const Application&);
    static void ReloadQualityPresetFromSettings(Application&);
    static void RestoreQualityState(Application&, const QualityScenePack&, u8 id, f32 renderScale, bool autoOn);
    // 「自動」の品質: 選ばれているか / この PC の GPU の情報 / 毎フレームの調整の反映（Run ループ、フレーム外）。
    static bool IsQualityAuto(const Application&);
    static GpuFacts QueryGpuFacts(const Application&);
    static void QualityAutoTick(Application&);
    static void DlssQualityChosen(Application&);   // 人（UI / MCP）が DLSS の品質を選んだ。「自動」の DLAA の切り替えを止める（プリセットを選び直すと戻る）
    // W1-C3: shadingRevision（1 / 2）を PSO とグラフ材質へ反映する（定義は ApplicationPipeline.cpp。Run ループの先頭 = フレーム外で呼ぶ）。
    static void UpdateShadingRevision(Application&);
    // W1-C6: Epic の動的 CSM（2048 D16 x3 + pancaking）の切り替え。UpdateShadingRevision の先頭から呼ぶ（フレーム外。定義は ApplicationPipeline.cpp）。
    static void UpdateEpicCsm(Application&);
    // W2-C6: 今フレーム、適用済みの状態が全面 V2 か（UpdateEpicCsm が毎フレーム書く。静的層を主の影として読んでよいか。定義は ApplicationPipeline.cpp）。
    static bool EpicCsmSceneV2();
    // W1-C3: 今 PSO に反映済みの revision と、V2 の .cso から作れた PSO の数（フォワード / スキンド / 地形）。MCP の get_shading 用。
    //   FU-E-25: 水 / 植生 / 仮想ジオメトリの V2 PSO の本数も返す（実体が無い / V1 のときは 0）。
    static void QueryShadingPsos(const Application&, int& appliedRevision, int& v2Forward, int& v2Skinned, int& v2Terrain,
                                 int& v2Water, int& v2Foliage, int& v2Vg);
    // W2-C9: 今 PSO に反映済みの shadingRevision（1 / 2）。IBL のテーブルに LUT v2 入りのブロックを張るのは、V2 の PSO が実際に載っているときだけ
    //   （シーンを 2 へ切り替えた直後の 1 フレームは V1 の PSO のまま。そこへ LUT v2 を張ると V1 の式が別の並びの LUT を読んでしまう）。定義は ApplicationPipeline.cpp。
    static int AppliedShadingRevision();
    // W3-C4: 面光源（type 2 以上）をクラスタのライト列へ送ってよいか。V2 の PSO がフォワード系すべてに載っているときだけ true
    //   （V1 の PS が type 2 をスポットとして読むため。false の間は中心のスポットへ縮退して送る）。定義は ApplicationPipeline.cpp。
    static bool AreaLightsV2Ready(const Application& app);
    // W2-C9: LUT v2 入りの IBL ブロックを張ってよいか（フラグ ShadingV2b.z の bit0/bit2 を立てるかも同じ判定）。V1 の PSO が 1 本でも同じテーブルで描かれうるなら false
    //   （V1 の式は LUT v2 を別の並び・別の UV で読むので壊れる）: V2 が適用済み + brdfV2 + LUT v2 が焼けている + 縮退した V2 PSO が無い（フォワード / スキンド / 地形）
    //   + 水・植生が V2 PSO を持つ + 全グラフ材質（Forward）の描ける版が V2。VG は自分の resolve PSO が V2 のとき（V2PsoCount）だけ呼び側で足す。定義は ApplicationPipeline.cpp。
    static bool LutV2Usable(const Application&);
    // W3-C5 / LS-07: SSILVB（ssgi.algorithm=1）で描いてよいか。V2 のシーンで、V1 の PS へ縮退した PSO が 1 本も無く、AO か SSGI が ON のとき。
    static bool SsilvbWanted(const Application&);
    static bool AllScenePsosV2(const Application&);   // LutV2Usable と共通の「V2 が全面に適用済み」の判定
    // W1-C9: 撮影が IBL の焼き直しを待つために足すフレーム数（0 = 待たない。定義は core/ApplicationAtmosphere.cpp）。
    static int IblRebakeWaitFrames(Application&);
    // FU-E-24: freeze_time で描画の時間依存を固定している最中か（screenshot_final が「決定論キャプチャ中」と取り違えないため。定義は mcp/ApplicationMcpLaneC.cpp）。
    static bool TimeFrozen(const Application&);
    //   FreezePinsRender … freeze_time が描画の時間依存を固定する約束の最中か（撮影の後始末が決定論キャプチャを戻す先）。
    static bool FreezePinsRender(const Application&);
    //   FreezeApply … 凍結の約束（FreezeModel）に m_deterministicCapture / paused を合わせる。MCP クライアントの切断（5 秒）で凍結を解く。
    //   FreezeTick  … 毎フレーム 1 回（UpdateShadingRevision の先頭から呼ぶ）。撮影の中断・Play/Stop・シーン切替の後始末を約束へ戻す。
    static void FreezeApply(Application&, bool restartHistory, bool releasedNow);
    static void FreezeTick(Application&);
    // W1-C8: 新規シーンのルック（定義は QualityPresetApply.cpp。自由関数の窓口は core/QualityPresetApply.h）。
    //   プロファイルの Scene への書き込み + 時間履歴の破棄。settings.json（品質プリセット id・render_scale）は書かない。Undo は積まない。
    static void ApplyNewSceneLookState(Application&, const struct QualityPlan& plan, bool epic, bool giNewApplied);
    // ---- W2-C1: W2 の口（IF チャンク）。どれも C1 では空の定義（ApplicationMcpLaneC.cpp / ApplicationPipeline.cpp の lane-C:cf）。本体は後の項目が入れる ----
    //   CsmStaticCacheTick     … C5: 静的 CSM 層の毎フレームの更新（定義は C の .cpp）。
    //   PsoPrewarmTick         … CF1: PSO の事前生成の進行（定義は CF の .cpp）。
    //   WaitFrameLatency       … CF5: 入力を読む前のフレーム遅延の待ち（呼ぶのは BD-B0 の RQ-B1。Run ループ）。
    //   BackendFrameTick       … CF3: 毎フレームの VRAM 予算の問い合わせ（呼ぶのは RQ-B1）。
    //   ScreenSpaceShadowRun   … C4: 波面方式の画面空間影。RT の画面パスの直後に C1b の RQ-C17 が呼ぶ。引数は C1b / CF の C4 が確定する（今は cmd と frameIndex だけ）。
    //   AppendPerfStatsLaneC   … perf_stats に C / CF の欄を足す口（ApplicationMcpEditor.cpp の perf_stats の本体の末尾から呼ぶ。空の間は返り値が 1 バイトも変わらない）。
    static void CsmStaticCacheTick(Application&);   // フレーム外（UpdateShadingRevision の隣）: staticCacheMode / 解像度に合わせて層を作る・捨てる
    //   CsmStaticCacheRecord … フレーム内（CSM の影パスの直前。primary だけ）: 光 / カスケード / 描画物から描き直す片を決めて描く。
    //   CsmStaticCacheStats  … get_shadow_stats / get_shadow_csm の統計。
    static void CsmStaticCacheRecord(Application&, ID3D12GraphicsCommandList* cmd, u32 frameIndex, const DirectX::XMFLOAT3& lightDir,
                                     const DirectX::XMFLOAT4X4& view, const DirectX::XMFLOAT3& camPos, f32 camNear);
    static nlohmann::json CsmStaticCacheStats(const Application&);
    static void PsoPrewarmTick(Application&);
    static void WaitFrameLatency(Application&);
    static void BackendFrameTick(Application&);
    static void ScreenSpaceShadowRun(Application&, ID3D12GraphicsCommandList* cmd, u32 frameIndex);
    static void AppendPerfStatsLaneC(Application&, nlohmann::json& out);
    // ---- W2-C1b: BD の TAAU（BD-B7）が使う口。TaaPass の TAAU 解決がまだ無い間は常に false（＝従来の経路。TAAU を選んでも TAA のまま）----
    //   TaauResolveCapable … TaaPass が表示解像度への TAAU 解決を持っているか。BD-B7 がこの定義を差し替える（C のブロックなので RQ で C へ）。
    //   TaauOutputSize     … TAAU の解決の出力サイズ（RQ-C10。BD-B7 が TaaPass の OutW / OutH を返す本体に差し替える）。false なら pW / pH を触らない。
    //   TaauWanted         … 今フレーム TAAU で描くか（DlssWanted の TAAU 版。TAAU を選んでいない既定では常に false。定義は ApplicationMcpLaneC.cpp）。
    //   W2-BD-B7: 2 つの本体は mcp/ApplicationMcpLaneB.cpp（lane-B）へ移した（C1b の空の inline をこの 2 行だけ宣言に差し替え）。
    static bool TaauResolveCapable(const Application&);
    static bool TaauOutputSize(const Application&, u32& w, u32& h);
    // W2-BD-B7: get_taau_stats の本体（定義は mcp/ApplicationMcpLaneB.cpp）。
    static nlohmann::json TaauStats(const Application&);
    static bool TaauWanted(const Application&);
    // ---- W2-C1b（RQ-C15 / RQ-C16）: CF3 / CF4 の入口（C のブロックに置く。lane-C:cf は CF の所有なので触らない）。本体が入るまでは空の inline。CF は RQ 行で宣言ごと差し替える ----
    //   SetResidencyHigh          … 画面サイズの RT / 深度を作った直後に呼ぶ。CF3 の本体は `if (auto* vb = VramBudget::Active()) vb->SetResidencyHigh(res);`
    //   WaitUploadPendingOnDirect … フレームの先頭（Direct キューへこのフレームのコマンドを積む前）に呼ぶ。CF4 の本体は
    //                               `if (auto* ur = UploadRing::Active()) ur->WaitPendingOnDirect(*m_commandQueue);`（GPU 側の待ち。CPU は待たない）
    static void SetResidencyHigh(Application&, ID3D12Resource*) {}
    static void WaitUploadPendingOnDirect(Application&);   // W2-CF4: 本体は ApplicationPipeline.cpp の lane-C:cf（RQ-C16 の宣言ごとの差し替え）
    // ==== lane-C end ====

    // ==== lane-C:cf begin ====
    // CF（W2 の副レーン）の宣言はここへ足す（lane-C ブロックの外・兄弟。入れ子にしない）。
    // W2-CF3: get_vram_budget の登録（定義は mcp/ApplicationMcpLaneC.cpp の lane-C:cf）。
    static void RegisterCfMcp(Application&);
    // W2-CF1: RecreateForwardPsos の先頭から呼ぶ。PsoCache の Open / Active の設定（1 回）と、起動時の並列の事前生成（1 回）。
    static void PsoCachePreamble(Application&);
    static void AppendPerfStatsCf(Application&, nlohmann::json& out);   // perf_stats の CF の欄（psoCache）
    // ==== lane-C:cf end ====

    // ==== lane-D begin ====
    // D4 Lua デバッガのホスト側（定義は ApplicationLuaDebug.cpp。方式は docs/LUA_DEBUGGER.md）。
    //   LuaDebugInit          … Run の先頭。デバッガへホスト（停止中に 1 フレームずつ UI と MCP の読み取りだけを回す）を登録する（配布ゲームでは何もしない）。
    //   LuaDebugShutdown      … Shutdown の先頭。ホストを外す。
    //   LuaDebugFlushDeferred … Run の MCP ポーリングの頭。停止中に届いて保留した「Lua を止めて実行すべき要求」（play / stop / open_scene 等）を流す。
    //   LuaDebugMcp           … MCP lua_debug の本体（登録は RegisterMcpLaneDMethods から）。
    struct LuaDbgHost;   // luadbg::IHost の実装（入れ子にして Application の private へ触れる）
    static void LuaDebugInit(Application&);
    static void LuaDebugShutdown(Application&);
    static void LuaDebugFlushDeferred(Application&);
    static nlohmann::json LuaDebugMcp(Application&, const nlohmann::json& params);
    // ==== lane-D end ====

    // ==== scene-switch profile (段 0) begin ====
    // シーン切替の計測（定義は ApplicationSceneSwitchProfile.cpp。設計は docs/SCENE_LOAD_UNOPAK_DESIGN.md §11 / §12 段 0）。
    //   SceneSwitchFrameBegin … Run ループの先頭。要求の検出・フレーム間隔・MCP scene_switch_profile の自動切替の進行。
    //   SceneSwitchMcp        … MCP scene_switch_profile のハンドラ本体（登録は RegisterMcpLaneDMethods から）。
    static void SceneSwitchFrameBegin(Application&);
    static nlohmann::json SceneSwitchMcp(Application&, const nlohmann::json& params);
    // ==== scene-switch profile end ====

    // ==== dbg-recorder begin ====
    // プレイ記録の配線（定義は ApplicationPlaylog.cpp。設計は docs/DEBUG_TOOLS_DESIGN.md §2）。
    //   PlaylogBegin / End  … Play の開始 / 終了（EnterPlayMode / ExitPlayMode / Shutdown。reason = "stop" | "quit"）
    //   PlaylogUpdate       … Application::Update の末尾（シミュレーションが走るフレームだけ）
    //   PlaylogFrameEnd     … RecordPerfFrame の末尾（ヒッチ検出。内訳は履歴の直近 1 件から）
    //   PlaylogShotHook     … CaptureFinalBackBufferRegion の先頭（ImGui の前）。依頼があれば専用 readback へコピーを積む
    //   PlaylogShotPump     … Render() の後。フェンス完了で読み出して書き出しスレッドへ渡す
    //   PlaylogBaseDir      … playlogs フォルダ（記録中でなくても返す。プロジェクト無し・ゲームで記録していなければ空）
    static void PlaylogBegin(Application&);
    static void PlaylogEnd(Application&, const char* reason);
    static void PlaylogUpdate(Application&);
    static void PlaylogFrameEnd(Application&, double frameMs);
    static void PlaylogShotHook(Application&, ID3D12GraphicsCommandList*, ID3D12Resource* backBuffer, u32 vpX, u32 vpY, u32 vpW, u32 vpH);
    static void PlaylogShotPump(Application&);
    static std::filesystem::path PlaylogBaseDir(Application&);
    //   PlaylogApplyStartOverride … EnterPlayMode の物理登録の前。パネルの「この位置からテストプレイ」で、プレイヤー / カメラを置く（1 回で消える）
    static void PlaylogApplyStartOverride(Application&);
    // ==== dbg-recorder end ====

    // ==== play-keep begin ====
    // Play 中の変更を残す（E1。定義は ApplicationPlayKeep.cpp。純ロジックは editor/PlayKeepCore.h）。
    //   PlayKeepOnPlayStart     … EnterPlayMode のスナップショットの後。記録を空にして Undo の観測口を張る
    //   PlayKeepBeforeRestore   … EnterEditorMode の復元の前（Play 中のとき）。生きているシーンから候補と Stop 直前の値を集める
    //   PlayKeepAfterRestore    … EnterEditorMode の最後。復元後の値を before に入れ、設定（毎回聞く / 残す / 捨てる）に従う
    //   PlayKeepApplyPending    … 残してある候補（keep のもの）を編集シーンへ 1 回の Undo で適用。書けた件数
    //   PlayKeepDiscardPending  … 残してある候補を捨てる
    //   PlayKeepStopSummary     … MCP stop の返り値に足す {changes, pending, applied}
    static void PlayKeepObserve(Application&, IUndoCommand&);   // UndoSystem の観測口から（Play 中の人の編集だけ記録）
    static void PlayKeepOnPlayStart(Application&);
    static void PlayKeepBeforeRestore(Application&);
    static void PlayKeepAfterRestore(Application&);
    static size_t PlayKeepApplyPending(Application&);
    static void PlayKeepDiscardPending(Application&);
    static nlohmann::json PlayKeepStopSummary(Application&);
    // ==== play-keep end ====
};
} // namespace dx12e
