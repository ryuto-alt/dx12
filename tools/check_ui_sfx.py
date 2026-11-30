#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
UI 効果音の検査の自動化（W2-NB-B5。BD-B6 の `editor_sfx_log` と NB-B1 の資産の対）。
窓は出さない・実音も鳴らさない・エンジンも起動しない。保存したファイルだけを読む。

  python -X utf8 tools/check_ui_sfx.py loudness [--cues assets/editor/sounds/ui/cues.json] [--wav FILE --cue ID] [--json out.json]
  python -X utf8 tools/check_ui_sfx.py sync --log sfx_log.json --motion motion.json [--cues ...] [--json out.json]

期待する値（目標 LUFS-M・ピーク・gainDb・どの音がどの動きに付くか）は `cues.json` から読む。このファイルには書かない。
許容値（LUFS ±0.5、ピーク ±0.1、同期 ±1 フレーム）だけを引数の既定値に持つ（G56）。

--- loudness ---------------------------------------------------------------------------------------------
  オフラインの WAV の LUFS-M（400ms 窓の BS.1770 の K 特性。`tools/sfxsynth/synth.py` の `momentary_max` = 出典のまま）を測る。
  素材に cues.json の gainDb を掛けた値が `targetLufsM` の ±0.5 以内、素材のピークが `assetPeakDbfs` の ±0.1 以内。
  Reduce Motion 版は表の rm.lufsM（スイープ層が無い分だけ静かで、目標には合わせない）の ±0.5 以内を見る。
  --wav と --cue を付けると 1 ファイルだけを測る（cues.json のその音の表に対して）。

--- sync -------------------------------------------------------------------------------------------------
  音の時刻（`editor_sfx_log` の各行の tMs + delayMs。play が真の行）と、UI テストが記録した動きの開始フレームを突き合わせる。
  差が ±1 フレーム以内で合格。さらに、全体が一方向にずれていないこと（差の中央値が半フレーム以内）も見る。
  ±1 フレームの許容だけだと 16ms（約 1 フレーム）の一様なずれが素通りするため、この中央値の検査で検出する。
  既定は 60fps（--frame-ms で変える）。

  --log     `editor_sfx_log` の結果（{"result":{"entries":[...]}} / {"entries":[...]} / 行の配列のどれでも可）。
            行は seq, tMs, cue（cues.json の id）, play, delayMs（省略は 0）を使う。
  --motion  {"frameMs":16.667,            # 省略可（--frame-ms の既定）
             "originMs":123.4,            # フレーム 0 が起きたログと同じ時計の時刻[ms]。events の tMs が全部あれば省略可
             "events":[{"cue":"play.start", "startFrame":120},       # 動きの開始フレーム（tMs があればそれを優先）
                       {"cue":"tab.select", "startFrame":150, "tMs":2623.3, "motion":"tabOverlineSlide"}]}
            motion を書いた行は cues.json のその音の motion と一致することも見る（動きの名前の取り違えを検出）。
  --align-first  originMs の代わりに、最初の 1 組を基準に時計を合わせる（以降の相対のずれだけを見る。一様なずれは見えない）。

  突き合わせ: 音ごとに「動きの出現順」と「ログの play=true の出現順」を 1 対 1 に結ぶ。数が合わなければ不合格
  （動きがあるのに音が出ない / 音だけ出る。重複抑制・回数上限で play=false になった行は数えず、理由を表示する）。

終了コード: 0 = 合格 / 1 = 不合格 / 2 = 入力の誤り。
"""
from __future__ import annotations

import argparse
import json
import math
import statistics
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
DEFAULT_CUES = ROOT / "assets" / "editor" / "sounds" / "ui" / "cues.json"

LUFS_TOL = 0.5          # G56: 各音の LUFS-M が表の ±0.5
PEAK_TOL = 0.1          # G56: ピークが −1dBFS ± 0.1
SYNC_TOL_FRAMES = 1.0   # G56: 時刻の突き合わせ ±1 フレーム
SKEW_TOL_FRAMES = 0.5   # 全体の一様なずれ（差の中央値）の許容
DEFAULT_FRAME_MS = 1000.0 / 60.0

_synth = None


def _load_synth():
    """tools/sfxsynth/synth.py（K 特性と 400ms 窓の実装。numpy が要る）。測るときだけ読む。"""
    global _synth
    if _synth is None:
        sys.path.insert(0, str(HERE / "sfxsynth"))
        try:
            import synth  # noqa: PLC0415
        except ImportError as e:  # numpy が無い
            raise SystemExit(f"error: LUFS-M の測定に numpy が要ります（tools/requirements-audio.txt）: {e}")
        _synth = synth
    return _synth


class InputError(Exception):
    pass


def load_json(path: Path, what: str):
    try:
        return json.loads(Path(path).read_text(encoding="utf-8"))
    except (OSError, ValueError) as e:
        raise InputError(f"{what} を読めません: {path}: {e}")


# ------------------------------------------------------------------------------------------ loudness
def measure_wav(path: Path) -> dict:
    """WAV の最大 LUFS-M とサンプルピーク[dBFS]。"""
    import numpy as np  # noqa: PLC0415
    s = _load_synth()
    try:
        fs, ch, bits, x = s.read_wav(Path(path).read_bytes())
    except (OSError, EOFError, Exception) as e:  # wave.Error など
        raise InputError(f"WAV を読めません: {path}: {e}")
    if bits != 16 or len(x) == 0:
        raise InputError(f"16bit PCM の WAV ではありません（または空）: {path}")
    peak = float(np.abs(x).max())
    pk_db = 20.0 * math.log10(peak) if peak > 0 else -math.inf
    return {"lufsM": float(s.momentary_max(x, fs)), "peakDbfs": pk_db, "sampleRate": fs, "channels": ch}


def _assets_of(doc: dict, cue_ids=None):
    """(cue id, 'main'|'rm', cues.json 相対の WAV パス, gainDb, cue) を並べる。"""
    out = []
    for cid, c in doc["cues"].items():
        if cue_ids is not None and cid not in cue_ids:
            continue
        out.append((cid, "main", c["file"], c["gainDb"], c))
        if c.get("rm"):
            out.append((cid, "rm", c["rm"]["file"], c["rm"]["gainDb"], c))
    return out


def check_loudness(doc: dict, base: Path, only_cue: str | None = None, wav: Path | None = None,
                   lufs_tol: float = LUFS_TOL, peak_tol: float = PEAK_TOL) -> dict:
    peak_target = float(doc["assetPeakDbfs"])
    rows, fails = [], []
    if wav is not None:
        if only_cue is None or only_cue not in doc["cues"]:
            raise InputError("--wav には cues.json にある --cue が要ります")
        assets = [(only_cue, "main", None, doc["cues"][only_cue]["gainDb"], doc["cues"][only_cue])]
    else:
        assets = _assets_of(doc, {only_cue} if only_cue else None)
        if only_cue and not assets:
            raise InputError(f"cues.json に無い音です: {only_cue}")
    main_play = {}
    for cid, kind, rel, gain, c in assets:
        path = wav if wav is not None else base / rel
        m = measure_wav(path)
        played = m["lufsM"] + gain   # 素材に gainDb を掛けた再生音量
        row = {"cue": cid, "kind": kind, "file": str(rel or wav), "gainDb": gain,
               "assetLufsM": round(m["lufsM"], 2), "playLufsM": round(played, 2), "peakDbfs": round(m["peakDbfs"], 3)}
        if kind == "main":
            row["targetLufsM"] = c["targetLufsM"]
            row["lufsErr"] = round(played - c["targetLufsM"], 2)
            if abs(played - c["targetLufsM"]) > lufs_tol:
                fails.append(f"{cid}: LUFS-M {played:.2f} が目標 {c['targetLufsM']} の ±{lufs_tol} の外")
        else:   # Reduce Motion 版（スイープ層が無い分だけ静か）は目標に合わせず、表の rm.lufsM と一致すること
            want = c["rm"]["lufsM"]
            row["targetLufsM"] = want
            row["lufsErr"] = round(played - want, 2)
            if abs(played - want) > lufs_tol:
                fails.append(f"{cid} rm: LUFS-M {played:.2f} が表（rm.lufsM）{want} の ±{lufs_tol} の外")
        if abs(m["peakDbfs"] - peak_target) > peak_tol:
            fails.append(f"{cid} {kind}: ピーク {m['peakDbfs']:.3f}dBFS が {peak_target} の ±{peak_tol} の外")
        if m["sampleRate"] != doc["sampleRate"]:
            fails.append(f"{cid} {kind}: サンプルレート {m['sampleRate']} が表の {doc['sampleRate']} と違う")
        rows.append(row)
    return {"check": "loudness", "ok": not fails, "count": len(rows), "failures": fails, "rows": rows}


# ------------------------------------------------------------------------------------------ sync
def _entries(doc) -> list:
    if isinstance(doc, dict) and "result" in doc and isinstance(doc["result"], dict):
        doc = doc["result"]
    if isinstance(doc, dict):
        doc = doc.get("entries")
    if not isinstance(doc, list):
        raise InputError("ログの形が違います（entries の配列が要ります）")
    return doc


def check_sync(cues_doc: dict, log_doc, motion_doc: dict, frame_ms: float = DEFAULT_FRAME_MS,
               tol_frames: float = SYNC_TOL_FRAMES, skew_frames: float = SKEW_TOL_FRAMES,
               align_first: bool = False) -> dict:
    cues = cues_doc["cues"]
    entries = _entries(log_doc)
    events = motion_doc.get("events") if isinstance(motion_doc, dict) else None
    if not isinstance(events, list) or not events:
        raise InputError("motion.json に events の配列が要ります")
    frame_ms = float(motion_doc.get("frameMs", frame_ms))
    if frame_ms <= 0:
        raise InputError("frameMs が正ではありません")
    fails, notes = [], []

    for i, ev in enumerate(events):
        cid = ev.get("cue")
        if cid not in cues:
            raise InputError(f"events[{i}]: cues.json に無い音です: {cid}")
        if "tMs" not in ev and "startFrame" not in ev:
            raise InputError(f"events[{i}]: startFrame か tMs が要ります")
        if cues[cid].get("motion") is None:
            fails.append(f"events[{i}] {cid}: 動きに付かない音（cues.json の motion が null）に動きの開始が付いている")
        elif ev.get("motion") not in (None, cues[cid]["motion"]):
            fails.append(f"events[{i}] {cid}: 動き名 {ev['motion']} が cues.json の {cues[cid]['motion']} と違う")

    # 時計: originMs（フレーム 0 のログ上の時刻）。全 event に tMs があれば不要。
    need_origin = any("tMs" not in ev for ev in events)
    origin = motion_doc.get("originMs")
    if need_origin and origin is None and not align_first:
        raise InputError("tMs の無い event があるので originMs（または --align-first）が要ります")

    # 音ごとに出現順で 1 対 1
    logs: dict[str, list] = {}
    skipped: dict[str, dict] = {}
    for e in sorted(entries, key=lambda r: r.get("seq", 0)):
        cid = e.get("cue")
        if e.get("play"):
            logs.setdefault(cid, []).append(e)
        else:
            skipped.setdefault(cid, {}).setdefault(e.get("reason", "?"), 0)
            skipped[cid][e.get("reason", "?")] += 1
    byc: dict[str, list] = {}
    for ev in events:
        byc.setdefault(ev["cue"], []).append(ev)
    for cid in byc:
        byc[cid].sort(key=lambda ev: ev["tMs"] if "tMs" in ev else ev["startFrame"] * frame_ms)

    pairs = []   # (cue, motionEvent, logEntry)
    for cid, evs in byc.items():
        ls = logs.get(cid, [])
        if len(ls) != len(evs):
            why = f"（play=false: {skipped[cid]}）" if cid in skipped else ""
            fails.append(f"{cid}: 動き {len(evs)} 回に対して音のログ {len(ls)} 回{why}")
        pairs.extend((cid, ev, l) for ev, l in zip(evs, ls))
    for cid, ls in logs.items():
        if cid not in byc:
            notes.append(f"{cid}: 動きの記録が無い音のログ {len(ls)} 件（突き合わせ対象外）")

    def motion_ms(ev):   # 動きの開始のログ時計上の時刻
        if "tMs" in ev:
            return float(ev["tMs"])
        return float(origin or 0.0) + float(ev["startFrame"]) * frame_ms

    diffs = []   # フレーム単位。正 = 音が遅い
    rows = []
    offset = 0.0
    if align_first and pairs:
        cid0, ev0, l0 = pairs[0]
        offset = (float(l0["tMs"]) + float(l0.get("delayMs", 0))) - motion_ms(ev0)
        notes.append(f"--align-first: 最初の組（{cid0}）で時計を合わせた（{offset:+.2f}ms）。一様なずれは見えない")
    for cid, ev, l in pairs:
        snd = float(l["tMs"]) + float(l.get("delayMs", 0)) - offset
        d_ms = snd - motion_ms(ev)
        d_fr = d_ms / frame_ms
        diffs.append(d_fr)
        ok = abs(d_fr) <= tol_frames + 1e-9
        rows.append({"cue": cid, "seq": l.get("seq"), "motionMs": round(motion_ms(ev), 3), "soundMs": round(snd, 3),
                     "diffMs": round(d_ms, 3), "diffFrames": round(d_fr, 3), "ok": ok})
        if not ok:
            fails.append(f"{cid} (seq {l.get('seq')}): 音が動きの開始から {d_fr:+.2f} フレーム（{d_ms:+.1f}ms）。許容 ±{tol_frames}")
    median = statistics.median(diffs) if diffs else 0.0
    if diffs and abs(median) > skew_frames + 1e-9:
        fails.append(f"全体が一様にずれている: 差の中央値 {median:+.2f} フレーム（{median * frame_ms:+.1f}ms）。許容 ±{skew_frames}")
    if not pairs:
        fails.append("突き合わせた組が 0（動きと音のどちらかが空）")
    return {"check": "sync", "ok": not fails, "pairs": len(pairs), "frameMs": round(frame_ms, 4),
            "medianDiffFrames": round(median, 3), "failures": fails, "notes": notes, "rows": rows}


# ------------------------------------------------------------------------------------------ CLI
def _report(res: dict, out: Path | None):
    for r in res["rows"]:
        if res["check"] == "loudness":
            print(f"  {r['cue']:<16} {r['kind']:<4} play {r['playLufsM']:>7.2f} LUFS-M  peak {r['peakDbfs']:>7.3f}"
                  + (f"  err {r['lufsErr']:+.2f}" if "lufsErr" in r else ""))
        else:
            print(f"  {r['cue']:<16} {r['diffMs']:+7.1f}ms {r['diffFrames']:+6.2f}f  {'ok' if r['ok'] else 'NG'}")
    for n in res.get("notes", []):
        print("note:", n)
    for f in res["failures"]:
        print("FAIL:", f)
    print(("OK" if res["ok"] else "NG") + f" ({res['check']})")
    if out:
        out.write_text(json.dumps(res, ensure_ascii=False, indent=1), encoding="utf-8")


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description="UI 効果音の LUFS-M と動きとの同期の検査（オフライン）")
    sub = ap.add_subparsers(dest="cmd", required=True)
    for name in ("loudness", "sync"):
        p = sub.add_parser(name)
        p.add_argument("--cues", type=Path, default=DEFAULT_CUES)
        p.add_argument("--json", type=Path, default=None, help="結果を JSON で書く")
    pl = sub.choices["loudness"]
    pl.add_argument("--cue", default=None)
    pl.add_argument("--wav", type=Path, default=None)
    pl.add_argument("--lufs-tol", type=float, default=LUFS_TOL)
    pl.add_argument("--peak-tol", type=float, default=PEAK_TOL)
    ps = sub.choices["sync"]
    ps.add_argument("--log", type=Path, required=True)
    ps.add_argument("--motion", type=Path, required=True)
    ps.add_argument("--frame-ms", type=float, default=DEFAULT_FRAME_MS)
    ps.add_argument("--tol-frames", type=float, default=SYNC_TOL_FRAMES)
    ps.add_argument("--skew-frames", type=float, default=SKEW_TOL_FRAMES)
    ps.add_argument("--align-first", action="store_true")
    a = ap.parse_args(argv)
    try:
        doc = load_json(a.cues, "cues.json")
        if a.cmd == "loudness":
            res = check_loudness(doc, a.cues.resolve().parent.parent, a.cue, a.wav, a.lufs_tol, a.peak_tol)
        else:
            res = check_sync(doc, load_json(a.log, "ログ"), load_json(a.motion, "motion.json"),
                             a.frame_ms, a.tol_frames, a.skew_frames, a.align_first)
    except InputError as e:
        print(f"error: {e}", file=sys.stderr)
        return 2
    _report(res, a.json)
    return 0 if res["ok"] else 1


if __name__ == "__main__":
    sys.exit(main())
