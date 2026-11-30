#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
cues.json から src/editor/EditorSfxCues.gen.h を作る（標準ライブラリだけ。numpy は要らない）。

  python -I tools/sfxsynth/gen_cues_header.py            ヘッダを書き出す
  python -I tools/sfxsynth/gen_cues_header.py --check    コミット済みのヘッダを cues.json と突き合わせる
                                                         （Cue の列挙、群、gainDb、上限、preDuck、Reduce の別版の有無、
                                                          再生成したヘッダとのバイト一致、WAV の実在）

ヘッダは 2 つの X マクロを持つ:
  UNO_EDITOR_SFX_CUE_LIST(X)   X(列挙子, "cues.json の id")        … EditorSfx.h の Cue 列挙（BD-B0 の IF。形は暫定版と同じ）
  UNO_EDITOR_SFX_CUE_TABLE(X)  X(列挙子, "id", '群', gainDb, lufsM, preDuck, maxPerSec, mergeMs, jitter, hasRm, rmGainDb, "file", "rmFile")
値（群・gainDb・上限）は C++ に直書きしない。このヘッダが唯一の出どころ。レーンでは生成物を手で直さない。
"""
from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
UI_DIR = ROOT / "assets" / "editor" / "sounds" / "ui"
CUES_JSON = UI_DIR / "cues.json"
HEADER = ROOT / "src" / "editor" / "EditorSfxCues.gen.h"


def _f(v: float) -> str:
    return f"{v:.1f}f"


def _b(v) -> str:
    return "1" if v else "0"


def render_header(doc: dict) -> str:
    cues = doc["cues"]
    rules = doc["rules"]
    L = []
    L.append("#pragma once")
    L.append("// ============================================================================================================")
    L.append("// 自動生成: tools/sfxsynth/gen_cues_header.py（W2-NB-B1）。元データ: assets/editor/sounds/ui/cues.json。")
    L.append("// 手で編集しないこと（直すときは tools/sfxsynth/cues.py を直して tools/gen_ui_sounds.py を再実行する）。")
    L.append("// 合成式の出典: Graphite Gauge の motion/synth.py（v4、sha256 1902f5ef7de2d9990bf0b9b7c9192befbbc2f79e70599507923056ebe4efbd74）。")
    L.append("// 差分は tools/sfxsynth/synth.py と cues.py の先頭のコメントに記す。")
    L.append("// ============================================================================================================")
    L.append("")
    L.append("// Cue の列挙。EditorSfx.h が UNO_EDITOR_SFX_CUE_LIST(X) から enum class Cue を作る（X(列挙子, \"id\")）。")
    L.append("#define UNO_EDITOR_SFX_CUE_LIST(X) \\")
    items = [f'    X({c["enum"]}, "{cid}")' for cid, c in cues.items()]
    L.append(" \\\n".join(items))
    L.append("")
    L.append("// 値の表。群は 'A'（状態）/ 'B'（確定）/ 'C'（詳細）。gainDb は素材（ピーク -1 dBFS）に掛ける dB。")
    L.append("// maxPerSec = 1 秒あたりの回数の上限（0 = 上限なし）、mergeMs = 同じ ID を 1 回にまとめる時間（0 = まとめない）、")
    L.append("// jitter = ノイズ系の揺らぎを掛ける、hasRm = Reduce Motion の別版（rmFile）がある。")
    L.append("// X(列挙子, id, 群, gainDb, lufsM, preDuck, maxPerSec, mergeMs, jitter, hasRm, rmGainDb, file, rmFile)")
    L.append("#define UNO_EDITOR_SFX_CUE_TABLE(X) \\")
    rows = []
    for cid, c in cues.items():
        rm = c.get("rm")
        rows.append(
            f'    X({c["enum"]}, "{cid}", \'{c["group"]}\', {_f(c["gainDb"])}, {_f(c["lufsM"])}, {_b(c["preDuck"])}, '
            f'{c["maxPerSec"]}, {c["mergeMs"]}, {_b(c["jitter"])}, {_b(rm)}, {_f(rm["gainDb"]) if rm else "0.0f"}, '
            f'"{c["file"]}", "{rm["file"] if rm else ""}")')
    L.append(" \\\n".join(rows))
    L.append("")
    L.append("namespace dx12e::ui::sfx::gen")
    L.append("{")
    L.append(f"inline constexpr int kSampleRate = {doc['sampleRate']};")
    L.append(f"inline constexpr int kCueCount = {len(cues)};")
    L.append(f"inline constexpr float kAssetPeakDbfs = {_f(doc['assetPeakDbfs'])};")
    L.append(f"inline constexpr float kQuietDb = {_f(rules['quietDb'])};          // モード「控えめ」で A 群に掛ける")
    L.append(f"inline constexpr float kPlayDuckDb = {_f(rules['playDuckDb'])};      // ゲーム再生中の editor バスの減衰（preDuck の音は掛けない）")
    L.append(f"inline constexpr float kFloorLufsM = {_f(rules['floorLufsM'])};      // 減衰後にこれを割る B / C は鳴らさない")
    L.append(f"inline constexpr int kDedupeMs = {rules['dedupeMs']};               // 同じ ID が来たら捨てる時間")
    L.append(f"inline constexpr int kMaxVoices = {rules['maxVoices']};              // 同時発音。あふれたら C → B → A の順に捨てる")
    L.append(f"inline constexpr float kJitterCents = {_f(rules['jitterCents'])};     // jitter のキューだけ")
    L.append(f"inline constexpr float kJitterDb = {_f(rules['jitterDb'])};")
    L.append("} // namespace dx12e::ui::sfx::gen")
    return "\n".join(L) + "\n"


# ---------------------------------------------------------------- 検査
def parse_header(text: str) -> dict:
    text = text.replace("\r\n", "\n").replace("\\\n", " ")
    enum = re.findall(r'#define UNO_EDITOR_SFX_CUE_LIST\(X\)(.*?)\n\n', text, re.S)
    ids = re.findall(r'X\((\w+), "([^"]+)"\)', enum[0]) if enum else []
    tab = re.findall(r'#define UNO_EDITOR_SFX_CUE_TABLE\(X\)(.*?)\n\n', text, re.S)
    row_re = re.compile(r'X\((\w+), "([^"]+)", \'(\w)\', (-?[\d.]+)f, (-?[\d.]+)f, (\d), (\d+), (\d+), (\d), (\d), (-?[\d.]+)f, "([^"]*)", "([^"]*)"\)')
    rows = []
    for m in row_re.finditer(tab[0] if tab else ""):
        g = m.groups()
        rows.append(dict(enum=g[0], id=g[1], group=g[2], gainDb=float(g[3]), lufsM=float(g[4]), preDuck=g[5] == "1",
                         maxPerSec=int(g[6]), mergeMs=int(g[7]), jitter=g[8] == "1", hasRm=g[9] == "1",
                         rmGainDb=float(g[10]), file=g[11], rmFile=g[12]))
    return dict(ids=ids, rows=rows)


def check(doc: dict, header_text: str, ui_dir: Path = UI_DIR) -> list:
    """問題の一覧（空なら緑）。"""
    bad = []
    cues = doc["cues"]
    p = parse_header(header_text)
    want_ids = [(c["enum"], cid) for cid, c in cues.items()]
    if p["ids"] != want_ids:
        bad.append("Cue の列挙（UNO_EDITOR_SFX_CUE_LIST）が cues.json と違う")
    if len(want_ids) != 27:
        bad.append(f"キューが 27 種ではない（{len(want_ids)}）")
    if [r["id"] for r in p["rows"]] != list(cues):
        bad.append("値の表（UNO_EDITOR_SFX_CUE_TABLE）の行が cues.json と違う（個数・順序）")
    else:
        for r, (cid, c) in zip(p["rows"], cues.items()):
            rm = c.get("rm")
            exp = dict(enum=c["enum"], group=c["group"], gainDb=round(c["gainDb"], 1), lufsM=round(c["lufsM"], 1),
                       preDuck=c["preDuck"], maxPerSec=c["maxPerSec"], mergeMs=c["mergeMs"], jitter=c["jitter"],
                       hasRm=rm is not None, rmGainDb=round(rm["gainDb"], 1) if rm else 0.0, file=c["file"],
                       rmFile=rm["file"] if rm else "")
            for k, v in exp.items():
                if r[k] != v:
                    bad.append(f"{cid}: {k} がヘッダ {r[k]!r} と cues.json {v!r} で違う")
    if header_text.replace("\r\n", "\n") != render_header(doc):
        bad.append("ヘッダが cues.json から再生成したものとバイト一致しない（手で直したか、再生成し忘れ）")
    for cid, c in cues.items():
        files = [c["file"]] + ([c["rm"]["file"]] if c.get("rm") else [])
        for f in files:
            if not (ui_dir.parent / f).is_file():
                bad.append(f"{cid}: WAV がない（{f}）")
    return bad


def main() -> int:
    try:
        sys.stdout.reconfigure(encoding="utf-8")
    except Exception:
        pass
    ap = argparse.ArgumentParser(description="cues.json から EditorSfxCues.gen.h を作る / 検査する")
    ap.add_argument("--check", action="store_true", help="コミット済みのヘッダを cues.json と突き合わせる")
    a = ap.parse_args()
    doc = json.loads(CUES_JSON.read_text(encoding="utf-8"))
    if a.check:
        bad = check(doc, HEADER.read_text(encoding="utf-8"))
        for b in bad:
            print("NG ", b)
        print("ALL", "PASS" if not bad else f"FAIL ({len(bad)})")
        return 0 if not bad else 1
    HEADER.write_bytes(render_header(doc).encode("utf-8"))
    print(f"wrote {HEADER.relative_to(ROOT).as_posix()}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
