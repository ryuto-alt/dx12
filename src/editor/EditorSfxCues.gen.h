#pragma once
// ============================================================================================================
// 自動生成: tools/sfxsynth/gen_cues_header.py（W2-NB-B1）。元データ: assets/editor/sounds/ui/cues.json。
// 手で編集しないこと（直すときは tools/sfxsynth/cues.py を直して tools/gen_ui_sounds.py を再実行する）。
// 合成式の出典: Graphite Gauge の motion/synth.py（v4、sha256 1902f5ef7de2d9990bf0b9b7c9192befbbc2f79e70599507923056ebe4efbd74）。
// 差分は tools/sfxsynth/synth.py と cues.py の先頭のコメントに記す。
// ============================================================================================================

// Cue の列挙。EditorSfx.h が UNO_EDITOR_SFX_CUE_LIST(X) から enum class Cue を作る（X(列挙子, "id")）。
#define UNO_EDITOR_SFX_CUE_LIST(X) \
    X(HoverTick, "hover.tick") \
    X(TabSelect, "tab.select") \
    X(TreeOpen, "tree.open") \
    X(TreeClose, "tree.close") \
    X(ClickConfirm, "click.confirm") \
    X(DetentOn, "detent.on") \
    X(DetentOff, "detent.off") \
    X(Ratchet, "ratchet") \
    X(PaletteOpen, "palette.open") \
    X(DragLift, "drag.lift") \
    X(DropSettle, "drop.settle") \
    X(DropReject, "drop.reject") \
    X(SaveOk, "save.ok") \
    X(PlayStart, "play.start") \
    X(PlayPause, "play.pause") \
    X(PlayResume, "play.resume") \
    X(PlayStop, "play.stop") \
    X(FrameStep, "frame.step") \
    X(BuildStart, "build.start") \
    X(BuildStep, "build.step") \
    X(BuildOk, "build.ok") \
    X(NotifyError, "notify.error") \
    X(BuildFail, "build.fail") \
    X(NotifyWarn, "notify.warn") \
    X(NotifyInfo, "notify.info") \
    X(BgDone, "bg.done") \
    X(HandoffPin, "handoff.pin")

// 値の表。群は 'A'（状態）/ 'B'（確定）/ 'C'（詳細）。gainDb は素材（ピーク -1 dBFS）に掛ける dB。
// maxPerSec = 1 秒あたりの回数の上限（0 = 上限なし）、mergeMs = 同じ ID を 1 回にまとめる時間（0 = まとめない）、
// jitter = ノイズ系の揺らぎを掛ける、hasRm = Reduce Motion の別版（rmFile）がある。
// X(列挙子, id, 群, gainDb, lufsM, preDuck, maxPerSec, mergeMs, jitter, hasRm, rmGainDb, file, rmFile)
#define UNO_EDITOR_SFX_CUE_TABLE(X) \
    X(HoverTick, "hover.tick", 'C', -11.0f, -40.0f, 0, 20, 0, 1, 0, 0.0f, "ui/hover.tick.wav", "") \
    X(TabSelect, "tab.select", 'C', -13.3f, -40.0f, 0, 0, 0, 0, 0, 0.0f, "ui/tab.select.wav", "") \
    X(TreeOpen, "tree.open", 'C', -16.1f, -40.0f, 0, 0, 0, 0, 0, 0.0f, "ui/tree.open.wav", "") \
    X(TreeClose, "tree.close", 'C', -15.2f, -40.0f, 0, 0, 0, 0, 0, 0.0f, "ui/tree.close.wav", "") \
    X(ClickConfirm, "click.confirm", 'B', -7.8f, -34.0f, 0, 0, 0, 0, 0, 0.0f, "ui/click.confirm.wav", "") \
    X(DetentOn, "detent.on", 'B', -9.9f, -34.0f, 0, 0, 0, 0, 0, 0.0f, "ui/detent.on.wav", "") \
    X(DetentOff, "detent.off", 'B', -10.7f, -34.0f, 0, 0, 0, 0, 0, 0.0f, "ui/detent.off.wav", "") \
    X(Ratchet, "ratchet", 'B', -7.9f, -36.0f, 0, 30, 0, 1, 0, 0.0f, "ui/ratchet.wav", "") \
    X(PaletteOpen, "palette.open", 'B', -18.1f, -34.0f, 0, 0, 0, 0, 1, -18.1f, "ui/palette.open.wav", "ui/palette.open_rm.wav") \
    X(DragLift, "drag.lift", 'B', -10.2f, -34.0f, 0, 0, 0, 0, 0, 0.0f, "ui/drag.lift.wav", "") \
    X(DropSettle, "drop.settle", 'B', -7.8f, -34.0f, 0, 0, 0, 0, 0, 0.0f, "ui/drop.settle.wav", "") \
    X(DropReject, "drop.reject", 'B', -14.8f, -34.0f, 0, 0, 0, 0, 0, 0.0f, "ui/drop.reject.wav", "") \
    X(SaveOk, "save.ok", 'B', -4.9f, -34.0f, 0, 0, 0, 0, 0, 0.0f, "ui/save.ok.wav", "") \
    X(PlayStart, "play.start", 'A', -15.9f, -30.0f, 1, 0, 0, 0, 1, -15.9f, "ui/play.start.wav", "ui/play.start_rm.wav") \
    X(PlayPause, "play.pause", 'A', -14.9f, -30.0f, 1, 0, 0, 0, 0, 0.0f, "ui/play.pause.wav", "") \
    X(PlayResume, "play.resume", 'A', -15.3f, -30.0f, 1, 0, 0, 0, 0, 0.0f, "ui/play.resume.wav", "") \
    X(PlayStop, "play.stop", 'A', -14.5f, -30.0f, 1, 0, 0, 0, 1, -14.5f, "ui/play.stop.wav", "ui/play.stop_rm.wav") \
    X(FrameStep, "frame.step", 'A', -5.9f, -32.0f, 0, 0, 0, 0, 0, 0.0f, "ui/frame.step.wav", "") \
    X(BuildStart, "build.start", 'A', -6.2f, -30.0f, 0, 0, 0, 0, 0, 0.0f, "ui/build.start.wav", "") \
    X(BuildStep, "build.step", 'A', -8.1f, -36.0f, 0, 12, 0, 1, 0, 0.0f, "ui/build.step.wav", "") \
    X(BuildOk, "build.ok", 'A', -18.5f, -30.0f, 0, 0, 0, 0, 0, 0.0f, "ui/build.ok.wav", "") \
    X(NotifyError, "notify.error", 'A', -21.3f, -30.0f, 0, 0, 5000, 0, 0, 0.0f, "ui/notify.error.wav", "") \
    X(BuildFail, "build.fail", 'A', -22.4f, -30.0f, 0, 0, 0, 0, 0, 0.0f, "ui/build.fail.wav", "") \
    X(NotifyWarn, "notify.warn", 'A', -18.1f, -30.0f, 0, 0, 0, 0, 0, 0.0f, "ui/notify.warn.wav", "") \
    X(NotifyInfo, "notify.info", 'A', -17.8f, -30.0f, 0, 0, 0, 0, 0, 0.0f, "ui/notify.info.wav", "") \
    X(BgDone, "bg.done", 'A', -13.6f, -32.0f, 0, 0, 0, 0, 0, 0.0f, "ui/bg.done.wav", "") \
    X(HandoffPin, "handoff.pin", 'A', -13.0f, -30.0f, 0, 0, 0, 0, 0, 0.0f, "ui/handoff.pin.wav", "")

namespace dx12e::ui::sfx::gen
{
inline constexpr int kSampleRate = 48000;
inline constexpr int kCueCount = 27;
inline constexpr float kAssetPeakDbfs = -1.0f;
inline constexpr float kQuietDb = -6.0f;          // モード「控えめ」で A 群に掛ける
inline constexpr float kPlayDuckDb = -12.0f;      // ゲーム再生中の editor バスの減衰（preDuck の音は掛けない）
inline constexpr float kFloorLufsM = -44.0f;      // 減衰後にこれを割る B / C は鳴らさない
inline constexpr int kDedupeMs = 30;               // 同じ ID が来たら捨てる時間
inline constexpr int kMaxVoices = 8;              // 同時発音。あふれたら C → B → A の順に捨てる
inline constexpr float kJitterCents = 40.0f;     // jitter のキューだけ
inline constexpr float kJitterDb = 0.5f;
} // namespace dx12e::ui::sfx::gen
