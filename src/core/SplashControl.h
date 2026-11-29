#pragma once
// 起動画面の軽い制御口（SplashScreen.h の重ヘッダへ足さないための別ヘッダ。EXEC §0.6）。
namespace dx12e::splash
{
// スキップ要求（Graphite Gauge）。完了要求の前なら、絵はその時点でロックのフレームへ飛ぶ（読み込みが終わるまで窓は残る）。
// 起動画面の窓へのクリックでも同じ。本体が最初の入力を受けたときに呼ぶ想定（ロック以降は何もしない）。未表示なら no-op。
void RequestSplashSkip();

// ---- W2-BD-B0: IF で決めた口（宣言だけ。本体は BD-B3 / BD-B4 / BD-B5。呼ぶ側は本体が入るまで使わない）----

// ロゴの矩形（スクリーン座標・物理 px）。メインスレッドから渡す。最後の値が勝つ。
struct HandoffTarget
{
    void* mainHwnd = nullptr;
    int   x = 0, y = 0, w = 0, h = 0;
    float dpi = 1.0f;
    bool  launcher = false;
};
void SetHandoffTarget(const HandoffTarget&);

// phase: 0 = 未開始 / 1 = 飛行中 / 2 = 重なった / 3 = 完了（スプラッシュが消えた） / -1 = 縮退（拡大フェード）
struct HandoffState
{
    int    phase = 0;
    double tOverlapQpcSec = 0.0;
};
// A の ChromeHandoff.h（GG-4b / A12）が毎フレーム読む。「SplashHandoffDone」= PollHandoff().phase >= 2（K7）。
HandoffState PollHandoff();

// 起動音。Full = 全部 / Always = 引き継ぎ後も鳴らす / Off = 無音。
enum class StartupSoundMode : int { Full = 0, Always = 1, Off = 2 };
StartupSoundMode GetStartupSoundMode();
void SetStartupSoundMode(StartupSoundMode);

// 起動画面の絵の質。既定は Rich（オーナーの決定 / EXEC r2）。
enum class SplashStyle : int { Rich = 0, Standard = 1 };
SplashStyle GetSplashStyle();
void SetSplashStyle(SplashStyle);

// --splash-selftest が読む統計（SplashScreen::TestStats は変えない）。
struct PresenterStats
{
    const char* presenter = "";
    double cpuAvgMs = 0.0, cpuMaxMs = 0.0, cpuCorePct = 0.0, intervalP50Ms = 0.0, intervalP99Ms = 0.0, refreshHz = 0.0;
    unsigned long long readbackBytes = 0;
    bool hdr = false;
};
PresenterStats GetPresenterStats();
}
