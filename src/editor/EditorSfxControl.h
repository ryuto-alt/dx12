#pragma once
// UI 効果音の制御の口（W2-BD-B6）。ウィジェット側は EditorSfx.h の ui::sfx::Play(Cue) だけを呼ぶ。
// ここはエンジン側（Application の起動・終了、Play/Stop の通知、MCP、UI テスト）が使う。エディタ専用（GameRuntime からは呼ばない）。
#include "editor/EditorSfxLogic.h"

#include <vector>

namespace dx12e { class AudioSystem; }

namespace dx12e::ui::sfx
{
// 起動時に 1 回。PCM（assets/editor/sounds/ui/*.wav）を読んでキャッシュし、設定（EditorPrefs）を反映する。
// headless = true（--headless / --background）ならデバイスの枠も作らず、Submit は 0 回のまま判定だけを記録する。
// PCM のキャッシュはデバイスと独立（デバイスを作り直しても読み直さない。AudioSystem::Initialize が枠のボイスを作り直す）。
void Init(AudioSystem* audio, bool headless);
void Shutdown();
bool Initialized();

// エディタで Play 中か（editor バスを -12dB、B / C は鳴らさない。play.* は減衰の前の音量）。
void SetGamePlaying(bool playing);
bool GamePlaying();

Mode GetMode();
void SetMode(Mode m);            // EditorPrefs に保存する
int  GetAvSyncDelayMs();
void SetAvSyncDelayMs(int ms);   // 0〜60 に丸めて EditorPrefs に保存する

// Play と同じ判定を状態を変えずに返す（MCP の dryRun）/ 判定を返す Play。
logic::Decision Preview(Cue cue);
logic::Decision PlayDecided(Cue cue);
void LogSince(u64 seq, std::vector<logic::LogEntry>& out);
logic::Stats GetStats();
bool IsHeadless();
int  PcmLoadedCount();           // 読めた素材の数（27 + _rm の版）
}
