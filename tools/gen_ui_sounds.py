#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
UI 効果音 27 種 + Reduce Motion 3 種の生成（W2-NB-B1）。numpy だけ・外部の素材なし・シード固定。

  python -I tools/gen_ui_sounds.py            assets/editor/sounds/ui/*.wav、cues.json、src/editor/EditorSfxCues.gen.h を書き出す
  python -I tools/gen_ui_sounds.py --check    再合成して、コミット済みの資産と突き合わせる（残差 -90 dBFS 以下。決定論も確かめる）

numpy の版は tools/requirements-audio.txt（起動音の生成器と共有）。`python -I` は user site を見ないので venv で実行する。
合成式は tools/sfxsynth/synth.py、キュー表と音量の規則は tools/sfxsynth/cues.py、ヘッダは tools/sfxsynth/gen_cues_header.py。
"""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(Path(__file__).resolve().parent / "sfxsynth"))

import numpy as np  # noqa: E402

import cues as C  # noqa: E402
import gen_cues_header as H  # noqa: E402
import synth as S  # noqa: E402

UI_REL = "assets/editor/sounds/ui"
HEADER_REL = "src/editor/EditorSfxCues.gen.h"

SOURCE_NOTE = ("合成式: Graphite Gauge motion/synth.py v4 (sha256 1902f5ef7de2d9990bf0b9b7c9192befbbc2f79e70599507923056ebe4efbd74) の移植。"
               "値（gainDb・上限）はこのファイルが正で、tools/sfxsynth/cues.py の規則と合成した素材のラウドネスから計算する。")


def _measure(asset: np.ndarray):
    """素材（int16 に量子化したあとの値）から ラウドネスと本体の長さを測る。"""
    q = np.round(asset * 32767).astype(np.int16).astype(np.float64) / 32768.0
    return S.momentary_max(q, S.SR), S.body_ms(q, S.SR)


def _entry(cue: C.Cue, asset: np.ndarray, rel_file: str):
    lm, bms = _measure(asset)
    tgt = cue.target_lufs_m
    gain = round(min(0.0, tgt - lm), 1)
    return dict(file=rel_file, gainDb=gain, lufsM=round(lm + gain, 1), bodyMs=bms), lm


def build_all():
    """全出力を {リポジトリからの相対パス: bytes} と cues.json の dict で返す。"""
    files = {}
    cues_doc = {}
    for cue in C.CUES:
        a = S.normalize(C.render(cue), C.ASSET_PEAK_DBFS)
        files[f"{UI_REL}/{cue.id}.wav"] = S.wav_bytes(a)
        main, _ = _entry(cue, a, f"ui/{cue.id}.wav")
        rm = None
        if cue.has_rm:
            ar = S.normalize(C.render(cue, rm=True), C.ASSET_PEAK_DBFS)
            files[f"{UI_REL}/{cue.id}_rm.wav"] = S.wav_bytes(ar)
            rm, _ = _entry(cue, ar, f"ui/{cue.id}_rm.wav")
        cues_doc[cue.id] = dict(
            enum=cue.enum, name=cue.name, file=main["file"], group=cue.group,
            gainDb=main["gainDb"], lufsM=main["lufsM"], targetLufsM=cue.target_lufs_m,
            bus="editor", preDuck=cue.id in C.PRE_DUCK,
            motion=cue.motion, motionMs=cue.motion_ms, limitMs=cue.limit_ms, bodyMs=main["bodyMs"],
            maxPerSec=C.MAX_PER_SEC.get(cue.id, 0), mergeMs=C.MERGE_MS.get(cue.id, 0), jitter=cue.id in C.JITTER,
            pitched=[n for n, _ in cue.notes], sync=cue.sync, rm=rm)
    doc = dict(format=1, sampleRate=S.SR, assetPeakDbfs=C.ASSET_PEAK_DBFS, source=SOURCE_NOTE,
               rules=dict(C.RULES, groupTargetLufsM=C.GROUP_TARGET_LUFS_M), cues=cues_doc)
    files[f"{UI_REL}/cues.json"] = (json.dumps(doc, indent=1, ensure_ascii=False) + "\n").encode("utf-8")
    files[HEADER_REL] = H.render_header(doc).encode("utf-8")
    return files, doc


def _resid_dbfs(a: bytes, b: bytes) -> float:
    fa, _, _, xa = S.read_wav(a)
    fb, _, _, xb = S.read_wav(b)
    if len(xa) != len(xb):
        return 0.0
    return 20 * np.log10(np.max(np.abs(xa - xb)) + 1e-12)


def check() -> int:
    files, _ = build_all()
    files2, _ = build_all()
    bad = 0
    if files != files2:
        print("NG  2 回合成して全出力がバイト一致しない（決定論が崩れている）")
        bad += 1
    else:
        print("ok  2 回合成して全出力がバイト一致（決定論）")
    worst = -999.0
    same = 0
    for rel, data in sorted(files.items()):
        p = ROOT / rel
        if not p.is_file():
            print(f"NG  {rel} がコミットされていない")
            bad += 1
            continue
        cur = p.read_bytes().replace(b"\r\n", b"\n") if not rel.endswith(".wav") else p.read_bytes()
        if cur == data:
            same += 1
        elif rel.endswith(".wav"):
            worst = max(worst, _resid_dbfs(cur, data))
        else:
            print(f"NG  {rel} が再生成と違う")
            bad += 1
    ok = worst <= -90.0
    print(f"{'ok' if ok else 'NG'}  WAV の残差 最大 {worst:.1f} dBFS（-90 以下。バイト一致 {same}/{len(files)}）")
    bad += 0 if ok else 1
    print("ALL", "PASS" if bad == 0 else f"FAIL ({bad})")
    return 0 if bad == 0 else 1


def main() -> int:
    try:
        sys.stdout.reconfigure(encoding="utf-8")
    except Exception:
        pass
    ap = argparse.ArgumentParser(description="UI 効果音の生成（W2-NB-B1）")
    ap.add_argument("--check", action="store_true", help="再合成してコミット済みの資産と突き合わせる")
    a = ap.parse_args()
    if a.check:
        return check()
    files, _ = build_all()
    for rel, data in sorted(files.items()):
        p = ROOT / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(data)
        print(f"wrote {rel}  ({len(data)} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
