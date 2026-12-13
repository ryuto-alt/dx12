#pragma once

// ===========================================================================
// 配布ゲームの起動スプラッシュの入口（「遅いときだけ出す」の統括）
// ---------------------------------------------------------------------------
// main.cpp が StartGameSplash を呼ぶ。assets/splash.json の image が使えれば GameKeyArtSplash（キーアートの窓）、
// 使えなければ従来の題名 + メーター（SplashScreen の ShowGameStartup）。どちらも showAfterMs / minShowMs の規則は同じ:
//   ・プロセス開始から showAfterMs までに Finish が来たら、一度も出さずにゲームの窓を出す。
//   ・出したら minShowMs は見せてから、ゲームの窓へ引き継ぐ。
// SplashScreen の公開 API（SetStage / SetStageProgress / SetProgress / Finish / PumpMainThread / Close）は、
// 動作中は先にここへ転送される（Application の呼び出しは変えない）。
// ===========================================================================

#include <functional>
#include <vector>

#include "core/SplashGame.h"
#include "core/SplashProgress.h"

namespace dx12e::splash
{

// 起動する。imageBytes が空・使えない画像なら題名 + メーターの画面にする。すぐ戻る。--background などで出さない判断は呼ぶ側。
void StartGameSplash(const GameSplashConfig& cfg, std::vector<std::uint8_t> imageBytes);

// ---- SplashScreen からの転送口（Active でなければ false を返し、呼び出し側が従来どおり処理する）
bool GameGateActive();
bool GameGateSetStage(Stage stage);                // true = ここで処理した（呼び出し側は何もしない）
bool GameGateSetStageProgress(float fraction);
bool GameGateSetProgress(float fraction);
bool GameGateFinish(std::function<void()>& showMainWindow);   // true = 引き受けた
void GameGatePump();                               // メインスレッド。毎フレーム
void GameGateShutdown();                           // 即時に閉じる

// キーアートの窓を出した時刻（プロセスの生成からの ms）。キーアートが出ていなければ負。
double GameGateKeyArtShownMs();

} // namespace dx12e::splash
