#pragma once
// ===========================================================================
// LoadingState（R4 段 6）: シーンの読み込み（状態機械 S0〜S6 / ロード演出 / 段階ロードのジョブ / 非同期の先読み）。
//   旧 Application のメンバ m_loadPipe m_loadingOverlay m_loadingConfig m_loadingOverlayRect m_loadOptStash
//   m_sceneLoadJob（と Application::SceneLoadJob）m_loadingSceneRel m_scenePreloadJob（と Application::ScenePreloadJob）
//   m_pendingScenePreloadAsync m_preloadedScenes m_scenePreloadProgress m_pendingScenePreloads（対応表は docs/REFACTOR_MAP.md の R4 段 6）。
//   使う側はこのヘッダだけを include して `Sub<LoadingState>()` を呼ぶ。名前は旧メンバから `m_` だけを外した。
//   ★宣言順は旧 Application と同じ（loadPipe → loadingOverlay …）。破棄は宣言の逆なので loadingOverlay が先に壊れる（旧と同じ）。
//     ロード演出のスレッドは Application::Shutdown の ShutdownLoadingOverlay（Detach）で合流済み。
//   ★m_sceneGeneration（MCP の STALE_SCENE 検出）と m_psoPrewarmGeneration はシーン読み込み以外からも読まれるので Application に残した。
// ===========================================================================
#include "core/Types.h"
#include "core/SceneAssetRef.h"
#include "core/loading/LoadingConfig.h"
#include "core/loading/LoadingOverlay.h"
#include "core/loading/SceneLoadPipeline.h"

#include <chrono>
#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

namespace dx12e
{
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

struct LoadingState
{
    // ---- シーンの読み込みの状態機械 S0〜S6 ----
    loading::SceneLoadPipeline loadPipe;

    // ---- ロード演出（LoadingOverlay。専用スレッドの重ね窓。docs/LOADING_OVERLAY.md）----
    // loadPipe より後ろに宣言する（破棄はこちらが先。Shutdown でも明示的に Detach する）。
    loading::LoadingOverlay  loadingOverlay;
    loading::LoadingConfig   loadingConfig;                  // assets/loading.json（無ければ既定 = gauge）
    loading::OverlayRect     loadingOverlayRect{};           // 直近に渡した矩形（変化したときだけ SetViewport）
    loading::LoadOptionStash loadOptStash;                   // Lua の表（loadScene(path, {…})）。次のロード 1 回だけ有効

    // ★ロードの要求を受理してから End（最初のフレームの Present）までの間だけ非 null（旧: 重いシーンの段階ロード中だけ）。
    //   「シーンの読み込みが進行中」の判定（MCP の busy / Play の保留 / トランジションの SetHold）はこの有無を見る。
    std::unique_ptr<SceneLoadJob> sceneLoadJob;
    // S4 で新シーンを読めたら立つ（S6 で m_currentSceneRel へ確定するまでの間、SaveService の「いまのシーン」の問い合わせにだけ使う）。
    std::string loadingSceneRel;

    // ---- 非同期シーン先読み ----
    std::unique_ptr<ScenePreloadJob> scenePreloadJob;   // null = 先読みしていない
    std::string pendingScenePreloadAsync;               // Lua preloadSceneAsync の保留分（同時に1本）
    // 先読みが済んだシーン（Lua: isScenePreloaded）。★キャッシュ（テクスチャ・モデル）は追い出せない
    // （SRV 添字が永続である前提＝ResourceManager のコメント）ので LRU の上限は付けない。シーン切替で消えるのは「済み」の印だけ。
    std::unordered_set<std::string> preloadedScenes;
    // 0..1。ジョブが無いときは 1（「読むものが無い」も「読み終わった」も 1）。
    // ★要求を受けた瞬間に 0 へ落とすこと。ジョブはフレーム境界で作るので、
    //   そうしないと要求直後の 1 回だけ 1 が返り、ゲーム側が「もう終わった」と誤解する。
    f32 scenePreloadProgress = 1.0f;
    std::vector<std::string> pendingScenePreloads;      // Lua preloadScene の保留分（cmdList のあるフレーム境界で処理）
};
}
