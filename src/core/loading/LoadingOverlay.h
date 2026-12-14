#pragma once
// ===========================================================================
// LoadingOverlay — メインスレッドが止まっても止まらないロード演出（設計書 §5。段 C）
//
//   ・ゲーム窓（エディタではゲームビューの矩形）の上に、所有窓（LoadMark と同じ作り: 枠なし・タスクバー無し・フォーカスを取らない・
//     マウスを通す）を重ね、【専用スレッド】が描く。メインのスワップチェーン・キュー・ImGui・DeferredRelease には触らない。
//   ・描画は D3D11 + Direct2D + DirectWrite + WIC、表示は DirectComposition（窓は WS_EX_NOREDIRECTIONBITMAP の合成スワップチェーン）。
//     ゲージは SplashGaugeRenderer（Graphite Gauge）をそのまま使う。DComp が使えなければ窓を出さない（暗幕のまま続ける）。
//   ・スレッド内の例外・デバイス消失は【重ね窓を閉じてメインへ通知する】だけ。読み込みは続き、プロセスは落ちない（設計書 §4.7）。
//   ・出すかどうかは ShowGate（150ms 未満で終わるロードでは出さない）。出したあとは minShowMs まで消さない。
//   ・クロスフェード: S1（覆い切った）で最後の絵（SetCoverImage）を下地にして出し、S6 は「新シーンの最初のフレームを Present した」
//     通知（NotifyFirstFramePresented。設定しなければ OnEndLoading）を待ってから不透明度を下げる。
//
//   ■ 組み込み（Application 側。実装は L1 が配線する）— 詳しくは docs/LOADING_OVERLAY.md
//     overlay.Attach(pipeline, gameHwnd, viewportRect, config);   // 起動時 1 回。pipeline へリスナーを登録する
//     overlay.SetViewport(rect);                                  // 窓の移動・リサイズ・ビューの矩形が変わったとき
//     overlay.SetNextLoadOptions(opt);                            // scene.load(path, {…}) の上書き（次のロード 1 回だけ有効）
//     overlay.NotifyFirstFramePresented();                        // 新シーンの最初のフレームを Present した直後（任意）
//     overlay.Detach();                                           // 終了時（窓を閉じたとき）。スレッドを合流する
//
//   ■ ヘッドレス / MCP: RenderPreviewFrames()（窓を作らない。OffscreenPresenter 相当に D3D11 のテクスチャへ描いて読み戻す）。
// ===========================================================================
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "core/loading/LoadingConfig.h"
#include "core/loading/SceneLoadPipeline.h"

#ifndef _WINDEF_
struct HWND__;
typedef HWND__* HWND;
#endif

namespace dx12e::loading
{

struct OverlayRect
{
    int x = 0, y = 0, w = 0, h = 0;   // スクリーン座標（物理 px）
};

// 画像の読み込み口（assets 相対パス → 画像ファイルのバイト列。PNG / JPEG / BMP / WebP は WIC が読めるもの）。
// 既定は vfs::ReadAsset。テストが差し替える。
using ImageLoader = std::function<std::vector<uint8_t>(const std::string& assetRel)>;

struct OverlayStats
{
    FrameIntervalStats presentIntervals;   // 描画スレッドの Present の間隔（ms）
    uint64_t framesPresented = 0;
    bool shownEver = false;
    bool deviceLost = false;               // スレッド内の失敗で閉じた
    std::string lastError;
    std::string presenterName;             // "dcomp" / "offscreen"
};

class LoadingOverlay final : public ILoadListener
{
public:
    LoadingOverlay();
    ~LoadingOverlay() override;
    LoadingOverlay(const LoadingOverlay&) = delete;
    LoadingOverlay& operator=(const LoadingOverlay&) = delete;

    // pipeline にリスナーとして登録し、gameWnd の所有窓を（必要になったとき）viewport へ重ねる。
    // 窓もスレッドも【ここでは作らない】（最初の OnBeginLoading でスレッドを起こし、暗幕の間に D3D / D2D を用意する）。
    // gameWnd が null（ヘッドレス）のときは窓を作らず、描画だけを内部で回す（統計用）。
    void Attach(SceneLoadPipeline& pipeline, HWND gameWnd, OverlayRect viewport, const LoadingConfig& config);
    void Detach();

    void SetConfig(const LoadingConfig& config);
    void SetViewport(OverlayRect viewport);
    // 次のロード 1 回だけ設定を上書きする（scene.load(path, {loading=, image=, transition=, tips=}) / Trigger FadeToScene）
    void SetNextLoadOptions(const LoadOptions& opt);
    // 覆い切ったときの最後の絵（BGRA8 premultiplied、行間 w*4）。無ければ設定の地色。S1 までに 1 回渡す（任意）。
    void SetCoverImage(const uint8_t* bgra, int w, int h);
    void SetImageLoader(ImageLoader loader);
    void SetLog(std::function<void(const std::string&)> log);   // どのスレッドからでも呼ばれる（UTF-8）
    // S6 を「新シーンの最初のフレームが Present されてから」にする。true にしたら Present の直後に NotifyFirstFramePresented を呼ぶこと
    // （呼ばれなくても 1.5 秒で自動的に消す）。既定は false（OnEndLoading で消す）。
    void SetWaitForFirstPresent(bool on);
    void NotifyFirstFramePresented();
    // 閉じる遷移・開く遷移の上書き（-1 = プロジェクトの既定）。呼ぶ側（Application）が読み出して SceneTransition へ渡す。
    int  CloseTransition(int projectDefault) const;
    int  OpenTransition(int projectDefault) const;
    int  CloseMs(int projectDefaultMs) const;
    int  OpenMs(int projectDefaultMs) const;

    // 状態（どのスレッドからでも）
    bool IsShown() const { return m_shown.load(); }          // 重ね窓が出ている
    bool IsFinished() const { return m_finished.load(); }    // 直近のロードの演出が終わった（窓は隠れた）
    bool HasFailed() const { return m_failed.load(); }       // スレッド内で失敗して閉じた（このプロセスの間は出さない）
    OverlayStats Stats() const;
    void ResetStats();

    // ILoadListener（メインスレッドから）
    void OnBeginLoading(const LoadRequest& req) override;
    void OnStageChanged(LoadState from, LoadState to) override;
    void OnEndLoading(const LoadRequest& req, bool ok) override;
    void OnFirstFramePresented(const LoadRequest& req) override;   // SetWaitForFirstPresent 用。NotifyFirstFramePresented と同じ

    // エディタで「シーンを開く」（LoadRequest::runtime == false）でも出すか。既定 false（出さない）。
    void SetShowForEditorOpen(bool on) { m_showForEditorOpen = on; }

    struct Impl;

private:
    std::unique_ptr<Impl> p_;
    std::atomic<bool> m_showForEditorOpen{false};
    std::atomic<bool> m_skipThisLoad{false};
    std::atomic<bool> m_shown{false};
    std::atomic<bool> m_finished{true};
    std::atomic<bool> m_failed{false};
    friend struct Impl;
};

// ---------------------------------------------------------------- ヘッドレスのプレビュー（MCP loading_screen_preview / 検査）

struct PreviewImage
{
    double tMs = 0.0;
    float progress = 0.0f;
    int width = 0, height = 0;
    std::vector<uint8_t> bgra;   // premultiplied BGRA8、行間 width*4
};

struct PreviewResult
{
    bool ok = false;
    std::string error;
    std::string adapter;                       // 描いた GPU（WARP のときは "WARP"）
    std::vector<PreviewImage> images;          // 先頭・中間・終わりを含む（keepEvery 枚ごと）
    FrameIntervalStats renderIntervals;        // 描画 1 枚ぶんの所要（ms）の統計（疑似ロードの間の連続描画）
    FrameIntervalStats compositionIntervals;   // 合成クロックの間隔（取れたとき）。ヘッドレスでは 0 件
    std::string compositionNote;               // "no-window: ..." など、取れなかった理由
    std::string presenter = "offscreen";
};

struct PreviewOptions
{
    int width = 1280, height = 720;
    int durationMs = 3000;                     // 疑似ロードの長さ。進捗は SceneLoadPipeline の段の重みどおりに 0→1
    int intervalMs = 16;                       // 描画の間隔（60fps 相当）。0 = 待たずに描けるだけ
    int keepEvery = 30;                        // 何枚に 1 枚を images へ残すか（先頭と最後は必ず残す）
    int maxImages = 12;
    bool cpuHeavyMainThread = false;           // 呼び出しスレッドを CPU で塞ぐ（描画スレッドが影響されないことの検査用）
    bool useWarp = false;                      // 検証用（WARP で描く）
};

// 窓を作らずに、設定どおりの演出を疑似ロードで走らせて画像列を返す。描画は【専用スレッド】で行い、呼び出しスレッドは待つだけ
// （cpuHeavyMainThread のときは呼び出しスレッドを塞ぐ）。
PreviewResult RenderPreviewFrames(const LoadingConfig& config, const PreviewOptions& opt, const ImageLoader& loader = {});

// PNG に書く（WIC）。テスト・MCP 用
bool WritePng(const std::wstring& path, const PreviewImage& img);

} // namespace dx12e::loading
