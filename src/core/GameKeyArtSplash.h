#pragma once

// ===========================================================================
// 配布ゲームのキーアート起動スプラッシュ（自己完結のモジュール）
// ---------------------------------------------------------------------------
// ゲームの絵（PNG / JPEG）を枠なしの窓で見せる。「遅いときだけ出す」: showAfterMs までにゲームの準備ができれば一度も出さない。
//   ・依存は Win32 / WIC / 標準ライブラリだけ（SplashScreen の内部には依存しない）。ログは KeyArtConfig::log で受け取る。
//   ・専用スレッドで WIC デコード・窓の生成・描画を行う（メインスレッドの重い初期化を待たせない）。
//   ・窓は WS_POPUP + WS_EX_LAYERED（UpdateLayeredWindow・premultiplied BGRA。PNG の透過がそのまま抜ける）。タスクバーには出す。
//   ・状態遷移は KeyArtSplashLogic.h の ShowGate（純ロジック。tests/key_art_splash_test.cpp）。
// 使い方（メインスレッド）:
//   keyart::Start(cfg, bytes);                  // 重い初期化の前に。すぐ戻る
//   keyart::SetProgress(0.4f);                  // 進み具合（0..1）。cfg.progressProvider があればそちらが優先
//   keyart::Finish([]{ ShowGameWindow(); });    // 準備完了。非ブロッキング。出していなければこの中で即 callback を呼ぶ
//   毎フレーム keyart::PumpMainThread();        // 出している間は、ここ（メインスレッド）から callback が 1 回だけ呼ばれる
//   keyart::Shutdown();                         // 即時に閉じる（callback は呼ばない）
// ===========================================================================

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace dx12e::keyart
{

struct KeyArtConfig
{
    std::wstring title;               // 窓の題名（ゲームの題名）
    bool hasAccent = false;           // 進み具合のバーの色
    std::uint32_t accentRgb = 0xFFFFFF;   // 0xRRGGBB
    int showAfterMs = 500;            // プロセスの生成からこの時間までに Finish が来たら一度も出さない（0..5000）
    int minShowMs = 1000;             // 出したら最低この時間は見せる（0..5000）
    bool progressBar = true;
    bool noShow = false;              // 検査用: 窓を作らず、状態遷移・デコード・ログだけ走らせる
    std::function<void(const std::string&)> log;              // 任意。どのスレッドからでも呼ばれる（UTF-8）
    std::function<float()> progressProvider;                  // 任意。専用スレッドが毎フレーム呼ぶ（スレッド安全であること）。0..1
};

// 画像を渡して起動する。窓はまだ作らない（時間が来たら専用スレッドが作る）。起動できなければ false（そのとき Finish は callback を即呼ぶ）。
bool Start(const KeyArtConfig& cfg, std::vector<std::uint8_t> imageBytes);

// 進み具合 0..1（単調増加に丸める）。どのスレッドからでも呼べる。
void SetProgress(float fraction);

// 準備完了。非ブロッキング。一度も出していなければこの呼び出しの中で callback を呼ぶ。出していれば最低表示時間のあとに
// PumpMainThread から呼ぶ。callback のあと、ゲームの窓の上で 250ms かけて消える。
void Finish(std::function<void()> showMainWindow);

// メインスレッドが毎フレーム呼ぶ。callback を呼ぶ時なら呼ぶ。
void PumpMainThread();

// 即時に閉じてスレッドを合流する（callback は呼ばない）。
void Shutdown();

// 動作中か（Start 済みで、まだ消えていない）
bool IsActive();

// 窓の 1 枚目を載せた時刻（プロセスの生成からの ms）。出していなければ負（noShow では「出した」時刻）。
double FirstShownProcessMs();

// 画像が出ているか（検査用。noShow では ShowGate が Show を返してからの状態）
bool WasShown();

// ---- 検査・プレビュー用 ----
// 窓なしで 1 枚を描いて PNG に書く（実窓と同じ描画関数）。dpiScale と作業領域から窓の大きさを決める。progress は 0..1。
bool RenderToPng(const KeyArtConfig& cfg, const std::vector<std::uint8_t>& imageBytes, float progress, double dpiScale, int workW, int workH,
                 const std::wstring& outPngPath, std::string* err = nullptr);

// BGRA（straight alpha でなく premultiplied でもよい。検査用）の画像を PNG のバイト列にする（テスト用の画像を作る）
bool EncodePngBgra(const std::vector<std::uint8_t>& bgra, int w, int h, std::vector<std::uint8_t>& outPng);

} // namespace dx12e::keyart
