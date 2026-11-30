# -*- coding: utf-8 -*-
"""
tools/check_ui_sfx.py の検査（W2-NB-B5）。 python -X utf8 -I -m pytest tests/test_check_ui_sfx.py

見るもの: 出荷の資産が loudness で合格 / 改変した WAV（音量・ピーク）を落とす / 同期 ±1 フレームの合否 /
16ms の一様なずれを検出する / 数が合わない・動き名の取り違えを落とす / 入力の誤りは終了コード 2。
期待値は cues.json から読む（motion・gainDb などをここに手書きしない）。時刻は検査の入力として組み立てる。
"""
import json
import sys
from pathlib import Path

import numpy as np
import pytest

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "tools" / "sfxsynth"))

import check_ui_sfx as K  # noqa: E402
import synth as S  # noqa: E402

CUES = ROOT / "assets" / "editor" / "sounds" / "ui" / "cues.json"
FRAME = 1000.0 / 60.0


@pytest.fixture(scope="module")
def doc():
    return json.loads(CUES.read_text(encoding="utf-8"))


def moving_cues(doc):
    """動きに付く音（cues.json の motion が null でないもの）。"""
    return [cid for cid, c in doc["cues"].items() if c["motion"] is not None]


# ------------------------------------------------------------------ loudness
def test_shipped_assets_pass(doc):
    res = K.check_loudness(doc, CUES.parent.parent)
    assert res["ok"], res["failures"]
    assert res["count"] >= 27


def test_cli_loudness_exit_codes(capsys):
    assert K.main(["loudness", "--cue", "play.start"]) == 0
    assert K.main(["loudness", "--cue", "no.such.cue"]) == 2
    assert K.main(["loudness", "--wav", str(CUES)]) == 2   # --cue 無し


def _write_scaled(tmp_path, doc, cid, db):
    c = doc["cues"][cid]
    _, _, _, x = S.read_wav((CUES.parent.parent / c["file"]).read_bytes())
    p = tmp_path / f"{cid}.wav"
    p.write_bytes(S.wav_bytes(x * 10 ** (db / 20)))
    return p


def test_detects_level_error(doc, tmp_path):
    cid = "play.start"
    ok = K.check_loudness(doc, CUES.parent.parent, cid, _write_scaled(tmp_path, doc, cid, 0.0))
    assert ok["ok"], ok["failures"]
    loud = K.check_loudness(doc, CUES.parent.parent, cid, _write_scaled(tmp_path, doc, cid, -0.8))
    assert not loud["ok"]
    assert any("LUFS-M" in f for f in loud["failures"])
    assert any("ピーク" in f for f in loud["failures"])   # 音量を下げるとピークも -1 から外れる


def test_detects_wrong_gain_in_table(doc):
    bad = json.loads(json.dumps(doc))
    bad["cues"]["click.confirm"]["gainDb"] += 1.0   # 表の gainDb だけがずれた
    res = K.check_loudness(bad, CUES.parent.parent, "click.confirm")
    assert not res["ok"]


def test_lufs_measure_is_bs1770_reference():
    """既知の値: BS.1770 では 997Hz のフルスケールのサイン（モノラル）が約 -3.01 LUFS（400ms 窓の最大でも同じ）。"""
    t = np.arange(int(S.SR * 1.0)) / S.SR
    x = np.sin(2 * np.pi * 997.0 * t)
    assert abs(S.momentary_max(x, S.SR) - (-3.01)) < 0.05


# ------------------------------------------------------------------ sync
def make_inputs(doc, n=6, offset_ms=0.0, origin=1000.0, delay=0, skip_log=None, extra_ms=None):
    """動きの開始フレームと、それに追従する音のログを組み立てる。差はすべて offset_ms（正 = 音が遅い）。"""
    cues = moving_cues(doc)[:n]
    events, entries = [], []
    for i, cid in enumerate(cues):
        frame = 30 + i * 20
        events.append({"cue": cid, "startFrame": frame, "motion": doc["cues"][cid]["motion"]})
        t = origin + frame * FRAME + offset_ms - delay + (extra_ms or {}).get(i, 0.0)
        entries.append({"seq": i + 1, "tMs": t, "cue": cid, "play": True, "delayMs": delay})
    if skip_log is not None:
        entries.pop(skip_log)
    return {"result": {"entries": entries}}, {"frameMs": FRAME, "originMs": origin, "events": events}


def run(doc, log, motion, **kw):
    return K.check_sync(doc, log, motion, **kw)


def test_in_sync_passes(doc):
    log, motion = make_inputs(doc)
    res = run(doc, log, motion)
    assert res["ok"], res["failures"]
    assert res["pairs"] == 6 and abs(res["medianDiffFrames"]) < 1e-6


def test_delay_ms_is_compensated(doc):
    """音の時刻 = tMs + delayMs（avSyncDelay）。遅延を足して動きに合うログは合格。"""
    log, motion = make_inputs(doc, delay=40)
    assert run(doc, log, motion)["ok"]


def test_one_frame_jitter_allowed(doc):
    log, motion = make_inputs(doc, extra_ms={2: FRAME * 0.9})
    assert run(doc, log, motion)["ok"]


def test_two_frame_error_fails(doc):
    log, motion = make_inputs(doc, extra_ms={2: FRAME * 2.0})
    res = run(doc, log, motion)
    assert not res["ok"] and any("フレーム" in f for f in res["failures"])


def test_detects_16ms_uniform_shift(doc):
    """全体が 16ms（約 1 フレーム）遅れていると、個々は ±1 フレーム以内でも一様なずれとして落とす。"""
    log, motion = make_inputs(doc, offset_ms=16.0)
    res = run(doc, log, motion)
    assert not res["ok"]
    assert any("一様" in f for f in res["failures"])
    # 同じ量が逆向き（音が早い）でも落ちる
    log, motion = make_inputs(doc, offset_ms=-16.0)
    assert not run(doc, log, motion)["ok"]


def test_small_shift_below_half_frame_passes(doc):
    log, motion = make_inputs(doc, offset_ms=4.0)
    assert run(doc, log, motion)["ok"]


def test_align_first_hides_uniform_shift_but_not_relative(doc):
    log, motion = make_inputs(doc, offset_ms=16.0)
    motion.pop("originMs")
    assert run(doc, log, motion, align_first=True)["ok"]
    log, motion = make_inputs(doc, offset_ms=16.0, extra_ms={3: FRAME * 2.0})
    motion.pop("originMs")
    assert not run(doc, log, motion, align_first=True)["ok"]


def test_missing_sound_fails(doc):
    log, motion = make_inputs(doc, skip_log=3)
    res = run(doc, log, motion)
    assert not res["ok"] and any("音のログ" in f for f in res["failures"])


def test_suppressed_sound_reports_reason(doc):
    log, motion = make_inputs(doc)
    e = log["result"]["entries"][1]
    e["play"], e["reason"] = False, "dedupe"
    res = run(doc, log, motion)
    assert not res["ok"] and any("dedupe" in f for f in res["failures"])


def test_motion_name_mismatch_fails(doc):
    log, motion = make_inputs(doc)
    motion["events"][0]["motion"] = "someOtherMotion"
    assert not run(doc, log, motion)["ok"]


def test_cue_without_motion_in_table_fails(doc):
    still = [cid for cid, c in doc["cues"].items() if c["motion"] is None]
    if not still:
        pytest.skip("表に動きの無い音が無い")
    cid = still[0]
    log = {"entries": [{"seq": 1, "tMs": 1000.0, "cue": cid, "play": True}]}
    motion = {"originMs": 1000.0, "events": [{"cue": cid, "startFrame": 0}]}
    assert not run(doc, log, motion)["ok"]


def test_event_tms_needs_no_origin(doc):
    log, motion = make_inputs(doc)
    for ev in motion["events"]:
        ev["tMs"] = motion["originMs"] + ev["startFrame"] * FRAME
    motion.pop("originMs")
    assert run(doc, log, motion)["ok"]


def test_input_errors(doc):
    log, motion = make_inputs(doc)
    motion.pop("originMs")
    with pytest.raises(K.InputError):
        run(doc, log, motion)
    with pytest.raises(K.InputError):
        run(doc, {"nope": 1}, {"events": [{"cue": "x", "startFrame": 0}]})
    with pytest.raises(K.InputError):
        run(doc, log, {"originMs": 0, "events": [{"cue": "no.such", "startFrame": 0}]})


def test_cli_sync_roundtrip(doc, tmp_path):
    log, motion = make_inputs(doc)
    (tmp_path / "log.json").write_text(json.dumps(log), encoding="utf-8")
    (tmp_path / "motion.json").write_text(json.dumps(motion), encoding="utf-8")
    out = tmp_path / "res.json"
    args = ["sync", "--log", str(tmp_path / "log.json"), "--motion", str(tmp_path / "motion.json"), "--json", str(out)]
    assert K.main(args) == 0 and json.loads(out.read_text(encoding="utf-8"))["ok"]
    log2, _ = make_inputs(doc, offset_ms=16.0)
    (tmp_path / "log.json").write_text(json.dumps(log2), encoding="utf-8")
    assert K.main(args) == 1
    assert K.main(["sync", "--log", str(tmp_path / "missing.json"), "--motion", str(tmp_path / "motion.json")]) == 2
