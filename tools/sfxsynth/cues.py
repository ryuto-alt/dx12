# -*- coding: utf-8 -*-
"""
UI 効果音 27 種のキュー表（レシピ・群・動きとの結びつき・回数の上限）と、音量の規則。

ここが入力の正本で、cues.json（群・gainDb・LUFS-M・上限）と EditorSfxCues.gen.h はここから作る（gen_ui_sounds.py）。
gainDb は表に書かず、合成した素材のラウドネスから計算する（素材はピーク −1 dBFS に正規化し、鳴らす音量は gainDb で持つ）。
出典の合成式は Graphite Gauge の motion/synth.py（v4、sha256 1902f5ef7de2d9990bf0b9b7c9192befbbc2f79e70599507923056ebe4efbd74）。
出典との差分: Reduce Motion の別版（_rm）を足した。3 つ（palette.open / play.start / play.stop）は動きに付くスイープ層を外した版。
"""
from __future__ import annotations

from dataclasses import dataclass, field
from typing import Callable, Optional

from synth import (NOTE, STANDARD, bell, filt, glide, mk, noise, env_exp, pin, place, sweep, square_lp, thump, tick)

# ---------------------------------------------------------------- 音量の規則（LUFS-M は 400ms 窓の最大。標準モード・減衰なし）
GROUP_TARGET_LUFS_M = {"A": -30.0, "B": -34.0, "C": -40.0}
ASSET_PEAK_DBFS = -1.0
RULES = {
    "quietDb": -6.0,            # モード「控えめ」（既定）で A 群に掛ける
    "playDuckDb": -12.0,        # ゲームの再生中の editor バスの減衰
    "floorLufsM": -44.0,        # 減衰後にこれを割る音は鳴らさない（B / C）
    "dedupeMs": 30,             # 同じ ID が 30ms 以内に来たら捨てる
    "maxVoices": 8,             # 同時発音。あふれたら C → B → A の順に捨てる（A は捨てない）
    "jitterCents": 40.0,        # 揺らぎ（jitter が true のキューだけ）
    "jitterDb": 0.5,
    "defaultMode": "subtle",
}
# 連打される音は、群の目標からこの分だけ下げる
LEVEL_OFFSET_DB = {"build.step": -6.0, "ratchet": -2.0, "frame.step": -2.0, "bg.done": -2.0}
# 1 秒あたりの回数の上限（0 = 上限なし）
MAX_PER_SEC = {"hover.tick": 20, "ratchet": 30, "build.step": 12}
# 同じ ID を 1 回にまとめる時間（ms。0 = まとめない）
MERGE_MS = {"notify.error": 5000}
# 揺らぎを掛けるノイズ系（tick / ratchet。音程のある音は揺らさない）
JITTER = {"hover.tick", "ratchet", "build.step"}
# 再生の切り替え音は、再生中の減衰の前の音量で鳴らす
PRE_DUCK = {"play.start", "play.stop", "play.pause", "play.resume"}
# 出来事の音の本体の上限（ms）。それ以外の出来事の音は EVENT_LIMIT_DEFAULT_MS
EVENT_LIMIT_MS = {"build.ok": 1000, "build.fail": 1000}
EVENT_LIMIT_DEFAULT_MS = 240
# 音程のある音が収まる集合: D add9 = D E F# A（どのオクターブでも）。調の外はエラーの G#3 だけ
KEY_PITCH_CLASSES = ("D", "E", "F#", "A")
OUT_OF_KEY_ALLOWED = {"G#3": ("notify.error", "build.fail")}


@dataclass
class Cue:
    id: str
    enum: str
    name: str
    group: str
    peak: float                  # 合成時の最初の正規化（出典のまま。最終は ASSET_PEAK_DBFS）
    sec: float
    build: Callable              # build(buf, rm=False)
    sync: str
    motion: Optional[str] = None     # 付く動きのトークン
    motion_ms: Optional[int] = None  # その動きの長さ（本体はこれ以下）
    notes: list = field(default_factory=list)   # 音程のある音: (音名, 開始の秒)。無ければ音程なし
    has_rm: bool = False

    @property
    def limit_ms(self) -> int:
        if self.motion_ms is not None:
            return self.motion_ms
        return EVENT_LIMIT_MS.get(self.id, EVENT_LIMIT_DEFAULT_MS)

    @property
    def target_lufs_m(self) -> float:
        return GROUP_TARGET_LUFS_M[self.group] + LEVEL_OFFSET_DB.get(self.id, 0.0)


# ---------------------------------------------------------------- レシピ（部品 7 つの組み合わせ）
def _b_hover(b, rm=False):
    place(b, tick(1.5, 4200, 5, 0.6, seed=11), 0)


def _b_tab(b, rm=False):
    place(b, tick(3, 2600, 4, 0.9, seed=12), 0)
    place(b, pin(NOTE["F#7"], 14, 4), 0.0005, -10)


def _b_tree_open(b, rm=False):
    place(b, pin(NOTE["E7"], 12, 3.5), 0)


def _b_tree_close(b, rm=False):
    place(b, pin(NOTE["A6"], 12, 3.5), 0)


def _b_click(b, rm=False):
    place(b, tick(4, 3500, 6, 1.2, seed=21), 0)
    place(b, pin(2200, 12, 4), 0.0003, -6)


def _b_detent_on(b, rm=False):
    place(b, tick(3, 3200, 7, 1.0, seed=22), 0)
    place(b, tick(3, 2800, 7, 1.0, seed=23), 0.014, -3)
    place(b, glide(1800, 2400, 40, 12), 0.002, -8)


def _b_detent_off(b, rm=False):
    place(b, tick(3, 3000, 7, 1.0, seed=24), 0)
    place(b, tick(3, 2200, 7, 1.0, seed=25), 0.014, -3)
    place(b, glide(2400, 1600, 40, 12), 0.002, -8)


def _b_ratchet(b, rm=False):
    place(b, tick(4, 3200, 8, 1.2, seed=26), 0)
    place(b, pin(2400, 6, 2), 0.0002, -6)


def _b_palette(b, rm=False):
    place(b, tick(3, 2000, 1, 0.8, seed=27, hp=True), 0, -4)
    if not rm:      # 動き（暗幕とパレットのフェード）に付くスイープ層。Reduce Motion では外す
        place(b, sweep(118, 1200, 3600, 4, seed=28), 0.002)


def _b_drag_lift(b, rm=False):
    place(b, filt("lp", noise(0.010, 29) * env_exp(0.010, 0.5, 2.5), 1500), 0, 0)
    place(b, pin(900, 24, 6, 1.5), 0.001, -2)


def _b_drop_settle(b, rm=False):
    place(b, tick(3, 2000, 1, 0.8, seed=30, hp=True), 0)
    place(b, tick(3, 2000, 1, 0.8, seed=31, hp=True), 0.012, -4)
    place(b, pin(1200, 40, 8), 0.013, -6)
    place(b, pin(2750, 30, 5), 0.013, -12)


def _b_drop_reject(b, rm=False):
    place(b, thump(200, 170, 80, 22, 30), 0)
    place(b, filt("lp", noise(0.03, 32) * env_exp(0.03, 1, 6), 600), 0, -6)


def _b_save(b, rm=False):
    place(b, tick(3, 2000, 1, 0.8, seed=33, hp=True), 0)
    place(b, tick(3, 2000, 1, 0.8, seed=34, hp=True), 0.012, -4)


def _b_play_start(b, rm=False):
    place(b, tick(3, 1100, 3, 1.5, seed=41), 0, -2)
    place(b, thump(200, 180, 30, 9, 10), 0, -4)
    place(b, bell(NOTE["A4"], 0.22, 0.050, ratio=2.0, i0=1.6, i1=0.2, tau_i=0.05), 0.004, -2)
    place(b, bell(NOTE["D5"], 0.24, 0.055, ratio=2.0, i0=1.6, i1=0.2, tau_i=0.05), 0.074, 0)
    if not rm:
        place(b, sweep(240, 900, 2600, 3, seed=42), 0, -16)


def _b_play_pause(b, rm=False):
    place(b, tick(3, 1600, 4, 1.2, seed=43), 0, -2)
    place(b, bell(NOTE["F#5"], 0.12, 0.04, ratio=2.0, i0=1.2, i1=0.2, tau_i=0.04), 0.003)


def _b_play_resume(b, rm=False):
    place(b, tick(3, 1600, 4, 1.2, seed=44), 0, -2)
    place(b, bell(NOTE["D5"], 0.12, 0.045, ratio=2.0, i0=1.4, i1=0.2, tau_i=0.045), 0.003)


def _b_play_stop(b, rm=False):
    if not rm:
        place(b, sweep(200, 2600, 900, 3, seed=45, shape=STANDARD), 0, -16)
    place(b, bell(NOTE["D5"], 0.20, 0.06, ratio=2.0, i0=1.4, i1=0.2, tau_i=0.06), 0.0, 0)
    place(b, bell(NOTE["A4"], 0.13, 0.045, ratio=2.0, i0=1.4, i1=0.2, tau_i=0.045), 0.070, -1)
    place(b, thump(240, 220, 60, 30, 10), 0.070, -6)


def _b_frame_step(b, rm=False):
    place(b, tick(4, 3200, 8, 1.2, seed=46), 0)
    place(b, pin(2400, 10, 3), 0.0004, -4)


def _b_build_start(b, rm=False):
    place(b, tick(3, 1100, 3, 1.5, seed=47), 0)
    place(b, thump(130, 110, 60, 14, 12), 0, -2)


def _b_build_step(b, rm=False):
    place(b, tick(4, 3200, 8, 1.2, seed=48), 0)
    place(b, pin(2400, 6, 2), 0.0002, -6)


def _b_build_ok(b, rm=False):
    for k, at in enumerate([0.0, 0.045, 0.090]):
        place(b, tick(4, 3200, 8, 1.2, seed=50 + k), at, -8)
    for k, (n, at) in enumerate([("D5", 0.140), ("F#5", 0.180), ("A5", 0.220)]):
        place(b, bell(NOTE[n], 0.70, 0.45 / 3, ratio=3.5, i0=2.0, i1=0.3, tau_i=0.12, detune_c=(k - 1) * 3),
              at, -1 if n != "A5" else -4)


def _err(b):
    place(b, square_lp(NOTE["A3"], 80, 1200), 0)
    place(b, square_lp(NOTE["G#3"], 80, 1200), 0.110, -1)


def _b_notify_error(b, rm=False):
    _err(b)


def _b_build_fail(b, rm=False):
    _err(b)
    place(b, bell(NOTE["A4"], 0.40, 0.14, ratio=2.0, i0=1.2, i1=0.2, tau_i=0.1), 0.26, -4)


def _b_notify_warn(b, rm=False):
    place(b, square_lp(NOTE["E4"], 70, 1600), 0)


def _b_notify_info(b, rm=False):
    place(b, bell(NOTE["E6"], 0.26, 0.055, ratio=3.5, i0=1.6, i1=0.2, tau_i=0.05), 0)
    place(b, bell(NOTE["A6"], 0.20, 0.055, ratio=3.5, i0=1.6, i1=0.2, tau_i=0.05), 0.060)


def _b_bg_done(b, rm=False):
    place(b, pin(NOTE["A6"], 60, 18, 1.0), 0)


def _b_handoff(b, rm=False):
    place(b, pin(NOTE["A6"], 80, 25, 1.0), 0)


# 表の並びと enum 名は EditorSfx.h（BD-B0 の IF）と同じ。並びを変えると Cue の値が変わるので足すときは末尾に足す
CUES = [
    # --- C 群（詳細のみ。既定では鳴らない）
    Cue("hover.tick", "HoverTick", "ホバー・ティック", "C", -46, 0.012, _b_hover, "ホバー面の色が変わり始めるフレーム",
        motion="hover", motion_ms=90),
    Cue("tab.select", "TabSelect", "タブ選択", "C", -40, 0.030, _b_tab, "上線のスライド開始（クリックの押下）",
        motion="tabOverlineSlide", motion_ms=160, notes=[("F#7", 0.0005)]),
    Cue("tree.open", "TreeOpen", "ツリー展開", "C", -42, 0.020, _b_tree_open, "▸ の回転開始",
        motion="chevronRotate", motion_ms=90, notes=[("E7", 0.0)]),
    Cue("tree.close", "TreeClose", "ツリー折りたたみ", "C", -42, 0.020, _b_tree_close, "▾ の回転開始",
        motion="chevronRotate", motion_ms=90, notes=[("A6", 0.0)]),
    # --- B 群（確定操作）
    Cue("click.confirm", "ClickConfirm", "確定クリック", "B", -32, 0.030, _b_click, "ボタンの確定（マウスを離したフレーム）",
        motion="release", motion_ms=120),
    Cue("detent.on", "DetentOn", "デテント ON", "B", -33, 0.060, _b_detent_on, "チェック / トグルの値が変わったフレーム",
        motion="release", motion_ms=120),
    Cue("detent.off", "DetentOff", "デテント OFF", "B", -33, 0.060, _b_detent_off, "チェック / トグルの値が変わったフレーム",
        motion="release", motion_ms=120),
    Cue("ratchet", "Ratchet", "ラチェット", "B", -36, 0.016, _b_ratchet, "目盛り（主目盛り / グリッド / スナップ）を跨いだフレーム"),
    Cue("palette.open", "PaletteOpen", "パレットを開く", "B", -38, 0.120, _b_palette,
        "暗幕とパレット本体のフェード開始（paletteIn と同じ長さのスイープ）",
        motion="paletteIn", motion_ms=120, has_rm=True),
    Cue("drag.lift", "DragLift", "ドラッグ開始", "B", -38, 0.040, _b_drag_lift, "しきい値を越えてゴーストが出たフレーム",
        motion="dragGhostIn", motion_ms=90),
    Cue("drop.settle", "DropSettle", "ドロップ確定", "B", -34, 0.080, _b_drop_settle, "ゴーストが自分の行に収まり終えたフレーム"),
    Cue("drop.reject", "DropReject", "ドロップ不可", "B", -34, 0.090, _b_drop_reject, "受け先でない場所で離したフレーム",
        motion="dragReturn", motion_ms=160),
    Cue("save.ok", "SaveOk", "保存", "B", -36, 0.060, _b_save, "保存が完了したフレーム"),
    # --- A 群（状態の変化。控えめでも鳴る）
    Cue("play.start", "PlayStart", "再生開始", "A", -28, 0.24, _b_play_start, "再生ボタンが黄に変わるフレーム",
        motion="playStart", motion_ms=240, notes=[("A4", 0.004), ("D5", 0.074)], has_rm=True),
    Cue("play.pause", "PlayPause", "一時停止", "A", -31, 0.12, _b_play_pause, "枠が破線へ切れ込み始めるフレーム",
        motion="pauseDash", motion_ms=120, notes=[("F#5", 0.003)]),
    Cue("play.resume", "PlayResume", "再開", "A", -31, 0.12, _b_play_resume, "破線が実線へ戻り始めるフレーム",
        motion="pauseDash", motion_ms=120, notes=[("D5", 0.003)]),
    Cue("play.stop", "PlayStop", "停止", "A", -28, 0.20, _b_play_stop, "枠がトンボへ縮み始めるフレーム",
        motion="playStop", motion_ms=200, notes=[("D5", 0.0), ("A4", 0.070)], has_rm=True),
    Cue("frame.step", "FrameStep", "コマ送り", "A", -34, 0.030, _b_frame_step, "1 フレーム進めた結果を描いたフレーム"),
    Cue("build.start", "BuildStart", "ビルド開始", "A", -34, 0.08, _b_build_start, "進捗の指針が 0 に現れたフレーム"),
    Cue("build.step", "BuildStep", "ビルド進捗の刻み", "A", -42, 0.016, _b_build_step, "進捗が刻みを 1 つ進んだフレーム"),
    Cue("build.ok", "BuildOk", "ビルド成功", "A", -28, 0.95, _b_build_ok, "進捗の指針が終端に着いたフレーム",
        notes=[("D5", 0.140), ("F#5", 0.180), ("A5", 0.220)]),
    Cue("notify.error", "NotifyError", "エラー", "A", -31, 0.20, _b_notify_error, "エラー表示が出たフレーム",
        motion="toastIn", motion_ms=200, notes=[("A3", 0.0), ("G#3", 0.110)]),
    Cue("build.fail", "BuildFail", "ビルド失敗", "A", -31, 0.72, _b_build_fail, "失敗の表示が出たフレーム",
        notes=[("A3", 0.0), ("G#3", 0.110), ("A4", 0.26)]),
    Cue("notify.warn", "NotifyWarn", "警告", "A", -33, 0.10, _b_notify_warn, "警告のトーストが出たフレーム",
        motion="toastIn", motion_ms=200, notes=[("E4", 0.0)]),
    Cue("notify.info", "NotifyInfo", "通知", "A", -32, 0.26, _b_notify_info, "トーストが入り始めるフレーム",
        motion="toastIn", motion_ms=200, notes=[("E6", 0.0), ("A6", 0.060)]),
    Cue("bg.done", "BgDone", "裏の処理の完了", "A", -38, 0.08, _b_bg_done, "完了の印がステータスバーに出たフレーム",
        notes=[("A6", 0.0)]),
    Cue("handoff.pin", "HandoffPin", "起動の受け渡し", "A", -30, 0.10, _b_handoff,
        "起動画面のロゴがタイトルバーのロゴに重なったフレーム（エディタ側で鳴らす）", notes=[("A6", 0.0)]),
]

BY_ID = {c.id: c for c in CUES}


def render(cue: Cue, rm: bool = False):
    """キューの素材（float、モノラル、正規化前の最初の段まで）を作る。"""
    from synth import normalize
    buf = mk(cue.sec)
    cue.build(buf, rm=rm)
    return normalize(buf, cue.peak)
