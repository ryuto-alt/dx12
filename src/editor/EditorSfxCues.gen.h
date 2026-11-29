#pragma once
// ============================================================================================================
// 暫定版（W2-BD-B0 の IF）。UI 効果音 27 種の名前だけ。値（群・gainDb・上限）は持たない。
// 3 日目に NB-B1（tools/sfxsynth/gen_cues_header.py）が cues.json から作る本物で置き換える。
// 置き換えても EditorSfx.h の側は変えない: 本物も UNO_EDITOR_SFX_CUE_LIST(X) を定義すること（X(列挙子, "cues.json の id")）。
// レーンでは生成物を手で直さない。
// ============================================================================================================
#define UNO_EDITOR_SFX_CUE_LIST(X) \
    X(HoverTick,    "hover.tick")    \
    X(TabSelect,    "tab.select")    \
    X(TreeOpen,     "tree.open")     \
    X(TreeClose,    "tree.close")    \
    X(ClickConfirm, "click.confirm") \
    X(DetentOn,     "detent.on")     \
    X(DetentOff,    "detent.off")    \
    X(Ratchet,      "ratchet")       \
    X(PaletteOpen,  "palette.open")  \
    X(DragLift,     "drag.lift")     \
    X(DropSettle,   "drop.settle")   \
    X(DropReject,   "drop.reject")   \
    X(SaveOk,       "save.ok")       \
    X(PlayStart,    "play.start")    \
    X(PlayPause,    "play.pause")    \
    X(PlayResume,   "play.resume")   \
    X(PlayStop,     "play.stop")     \
    X(FrameStep,    "frame.step")    \
    X(BuildStart,   "build.start")   \
    X(BuildStep,    "build.step")    \
    X(BuildOk,      "build.ok")      \
    X(NotifyError,  "notify.error")  \
    X(BuildFail,    "build.fail")    \
    X(NotifyWarn,   "notify.warn")   \
    X(NotifyInfo,   "notify.info")   \
    X(BgDone,       "bg.done")       \
    X(HandoffPin,   "handoff.pin")
