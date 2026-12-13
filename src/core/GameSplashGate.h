#pragma once

// ===========================================================================
// 配布ゲームのキーアート起動スプラッシュの入口（lane-ml 版。「遅いときだけ出す」の統括）
// ---------------------------------------------------------------------------
// main.cpp が pak のマウント直後に StartGameSplash を呼ぶ。assets/splash.json の image が使えれば GameKeyArtSplash（キーアートの窓）を始める。
// 使えなければ何もしない（false を返す。従来の lane-ml どおり、窓を最初に出して読み込み表示 = core/LoadMark）。
//   ・プロセス開始から showAfterMs までに Finish が来たら、一度も出さずにゲームの窓を出す。
//   ・出したら minShowMs は見せてから、ゲームの窓へ引き継ぐ。
// SplashScreen の公開 API（SetStage / SetStageProgress / SetProgress / Finish / PumpMainThread / Close）は、
// 動作中は先にここへ転送される（Application の呼び出しは変えない）。
// 本線の GameSplashGate は「題名 + メーター」の縮退も持つが、lane-ml にはその画面が無いので、ここはキーアートだけ。
// ===========================================================================

#include <cstdint>
#include <functional>
#include <vector>

#include "core/SplashGame.h"
#include "core/SplashProgress.h"

namespace dx12e::splash
{

// キーアートを始める。imageBytes が空・使えない画像なら何もせず false。成功すれば true（すぐ戻る）。
// --background / DX12E_NO_SPLASH=1 で出さない判断は呼ぶ側（main.cpp）。DX12E_SPLASH_NOSHOW=1 はここで読む（検査モード）。
bool StartGameSplash(const GameSplashConfig& cfg, std::vector<std::uint8_t> imageBytes);

// ---- SplashScreen からの転送口（動作中でなければ false を返し、呼び出し側が従来どおり処理する）
bool GameGateActive();
bool GameGateSetStage(Stage stage);                // true = ここで処理した
bool GameGateSetStageProgress(float fraction);
bool GameGateSetProgress(float fraction);
bool GameGateFinish(std::function<void()>& showMainWindow);   // true = 引き受けた（出していなければ中で即 callback）
void GameGatePump();                               // メインスレッド。毎フレーム
void GameGateShutdown();                           // 即時に閉じる

// ---- 計測・検査（本線の SplashGame.h と同じ名前）
double GameSplashProcessAgeMs();        // プロセスの生成からの経過 ms（取れなければ 0）
double GameSplashFirstFrameProcessMs(); // キーアートの 1 枚目を載せた時刻（プロセスの生成からの ms）。出していなければ負
bool GameSplashTestNoShow();            // DX12E_SPLASH_NOSHOW=1: 起動画面もゲームの窓も人の画面に出さない検査モード（実ブート検査用）

} // namespace dx12e::splash
