# -*- coding: utf-8 -*-
"""
UI 効果音の合成器と資産の検査（W2-NB-B1）。 python -X utf8 -I -m pytest tools/sfxsynth

見るもの（G56）: 2 回合成でバイト一致 / ピーク -1 dBFS ±0.1 / 各音の LUFS-M が cues.json の表の ±0.5 /
音程のある音が D add9（+ G#3）の集合の中 / 動きに付く音の本体が動きの長さ以下 / 資産の合計 0.6MB 以下 /
cues.json ↔ EditorSfxCues.gen.h（--check）/ 起動音の noping + ping ステム。
ディスク上の資産（出荷されるもの）を測る。再合成との一致は決定論の検査で見る。
"""
import json
import math
import subprocess
import sys
from pathlib import Path

import numpy as np
import pytest

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(ROOT / "tools"))

import cues as C  # noqa: E402
import gen_cues_header as H  # noqa: E402
import gen_ui_sounds as G  # noqa: E402
import synth as S  # noqa: E402

UI = ROOT / "assets" / "editor" / "sounds" / "ui"


@pytest.fixture(scope="session")
def doc():
    return json.loads((UI / "cues.json").read_text(encoding="utf-8"))


@pytest.fixture(scope="session")
def built():
    return G.build_all()


def _all_assets(doc):
    """(cue id, 種別, WAV のパス, 素材の gainDb, 目標 LUFS-M)。通常版と Reduce Motion 版。"""
    out = []
    for cid, c in doc["cues"].items():
        out.append((cid, "main", UI.parent / c["file"], c["gainDb"], c["targetLufsM"]))
        if c.get("rm"):
            out.append((cid, "rm", UI.parent / c["rm"]["file"], c["rm"]["gainDb"], c["targetLufsM"]))
    return out


def _load(path):
    fs, ch, bits, x = S.read_wav(path.read_bytes())
    return fs, ch, bits, x


def test_cue_set(doc):
    assert len(doc["cues"]) == 27
    assert list(doc["cues"]) == [c.id for c in C.CUES]
    assert [c["enum"] for c in doc["cues"].values()] == [c.enum for c in C.CUES]
    rm = [cid for cid, c in doc["cues"].items() if c["rm"]]
    assert rm == ["palette.open", "play.start", "play.stop"]            # Reduce Motion の別版は 3 種
    assert len(_all_assets(doc)) == 30
    for cid, c in doc["cues"].items():
        assert c["bus"] == "editor" and c["group"] in "ABC"


def test_format_48k_16bit_mono(doc):
    for cid, kind, path, _, _ in _all_assets(doc):
        fs, ch, bits, x = _load(path)
        assert (fs, ch, bits) == (48000, 1, 16), f"{cid} {kind}"
        assert len(x) > 0


def test_peak_minus_1_dbfs(doc):
    for cid, kind, path, _, _ in _all_assets(doc):
        _, _, _, x = _load(path)
        pk = 20 * math.log10(np.abs(x).max())
        assert abs(pk + 1.0) <= 0.1, f"{cid} {kind}: peak {pk:.3f}"


def test_lufs_m_matches_table(doc):
    """素材に gainDb を掛けた LUFS-M が表（targetLufsM）の ±0.5 以内。到達できない音（gain が 0 で頭打ち）が無いこと。"""
    for cid, kind, path, gain, target in _all_assets(doc):
        _, _, _, x = _load(path)
        lm = S.momentary_max(x, S.SR) + gain
        if kind == "main":   # Reduce Motion 版は目標に合わせず、通常版と同じ再生音量（下のテスト）
            assert abs(lm - target) <= 0.5, f"{cid} {kind}: {lm:.2f} vs {target}"
        assert gain < 0.0, f"{cid} {kind}: gain {gain} が頭打ち"
    # 表そのものが群の規則どおり（A -30 / B -34 / C -40、連打される音は下げる）
    for cid, c in doc["cues"].items():
        want = C.GROUP_TARGET_LUFS_M[c["group"]] + C.LEVEL_OFFSET_DB.get(cid, 0.0)
        assert c["targetLufsM"] == want
        assert abs(c["lufsM"] - want) <= 0.5
    # 起動音（ショートターム -18）より 12 LU 以上小さい
    assert max(c["targetLufsM"] for c in doc["cues"].values()) <= -30.0 + 1e-9


def test_body_within_motion_length(doc):
    """動きに付く音の本体（2ms 窓の RMS が最大から -20dB を下回るまで）が動きの長さ以下。出来事の音は 240ms（build.ok / fail は 1000ms）まで。"""
    for cid, kind, path, _, _ in _all_assets(doc):
        _, _, _, x = _load(path)
        c = doc["cues"][cid]
        b = S.body_ms(x, S.SR)
        limit = c["motionMs"] if c["motionMs"] else (1000 if cid in ("build.ok", "build.fail") else 240)
        assert b <= limit, f"{cid} {kind}: 本体 {b}ms > {limit}ms"
        assert c["limitMs"] == limit
    # 動きに付く 17 種が表にある（hover / tab / chevron / release / palette / drag / play / toast）
    assert sum(1 for c in doc["cues"].values() if c["motion"]) == 17


def _hz_to_class(f):
    names = ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"]
    midi = 69 + 12 * math.log2(f / 440.0)
    k = round(midi)
    return names[k % 12], (midi - k) * 100.0


def test_pitched_cues_in_d_add9(doc):
    """宣言した音名が D add9（D E F# A）の中（G#3 だけ例外）で、実際の音にその周波数のピークがある。"""
    for cue in C.CUES:
        c = doc["cues"][cue.id]
        assert c["pitched"] == [n for n, _ in cue.notes]
        _, _, _, x = _load(UI.parent / c["file"])
        for name, at in cue.notes:
            f = S.NOTE[name]
            cls, cents = _hz_to_class(f)
            assert abs(cents) <= 3.0, f"{cue.id} {name}: 12 平均律から {cents:.1f} cents"
            if name in C.OUT_OF_KEY_ALLOWED:
                assert cue.id in C.OUT_OF_KEY_ALLOWED[name], f"{cue.id}: {name} は調の外"
            else:
                assert cls in C.KEY_PITCH_CLASSES, f"{cue.id}: {name} は D add9 の外"
            # 音の中にその周波数がある: 開始から 60ms（音が短ければ終わりまで）の窓のスペクトルで、f の ±3% の最大が窓の最大の -30dB 以内
            i0 = int(at * S.SR)
            seg = x[i0:i0 + int(0.060 * S.SR)]
            if len(seg) < 64:
                continue
            nfft = 1 << 17
            sp = np.abs(np.fft.rfft(seg * np.hanning(len(seg)), nfft))
            fr = np.fft.rfftfreq(nfft, 1 / S.SR)
            band = (fr > f * 0.97) & (fr < f * 1.03)
            assert 20 * math.log10(sp[band].max() / sp.max()) >= -30.0, f"{cue.id}: {name} ({f}Hz) のピークが見つからない"


def test_unpitched_not_in_pitch_table(doc):
    """音程のある音（宣言のある 14 種）以外は、音程の表に入れていない。"""
    pitched = [cid for cid, c in doc["cues"].items() if c["pitched"]]
    assert len(pitched) == 14
    for cid in ("hover.tick", "click.confirm", "ratchet", "build.step", "drop.settle", "drop.reject", "save.ok"):
        assert doc["cues"][cid]["pitched"] == []


def test_reduce_motion_variants_drop_sweep(doc):
    """_rm は通常版と違い（スイープ層が無い）、同じ長さで、通常版より高域のノイズ帯のエネルギーが少ない。"""
    for cid in ("palette.open", "play.start", "play.stop"):
        c = doc["cues"][cid]
        _, _, _, a = _load(UI.parent / c["file"])
        _, _, _, r = _load(UI.parent / c["rm"]["file"])
        assert len(a) == len(r) and not np.array_equal(a, r)
        # 同じ重ね合わせ（スイープを除く）を作り直して、_rm と一致する
        cue = C.BY_ID[cid]
        full = S.normalize(C.render(cue), -1.0)
        nos = S.normalize(C.render(cue, rm=True), -1.0)
        assert np.abs(np.round(nos * 32767) / 32768.0 - r).max() < 1e-4
        assert np.abs(full - nos).max() > 0.01


def test_reduce_motion_keeps_playback_level(doc):
    """スイープ層以外は、通常版と Reduce Motion 版で再生音量が同じ（±0.1 dB）。素材の正規化係数を gainDb で打ち消す。"""
    for cid in ("palette.open", "play.start", "play.stop"):
        c = doc["cues"][cid]
        cue = C.BY_ID[cid]
        raw_m = np.abs(C.render(cue)).max()
        raw_r = np.abs(C.render(cue, rm=True)).max()
        eff_main = c["gainDb"] - 20 * np.log10(raw_m)        # 生の合成波形に掛かる実効ゲイン（dB）
        eff_rm = c["rm"]["gainDb"] - 20 * np.log10(raw_r)
        assert abs(eff_main - eff_rm) <= 0.1, f"{cid}: {eff_main:.2f} vs {eff_rm:.2f}"
        assert c["rm"]["gainDb"] <= c["gainDb"] + 0.1


def test_total_size(doc):
    total = sum(p.stat().st_size for p in UI.iterdir() if p.is_file())
    assert total <= 0.6 * 1024 * 1024, f"資産の合計 {total} bytes"
    assert len(list(UI.glob("*.wav"))) == 30


def test_deterministic_and_matches_committed(built):
    files, _ = built
    files2, _ = G.build_all()
    assert files == files2                                   # 2 回でバイト一致
    for rel, data in files.items():                           # コミット済みとの残差（numpy の版の最下位ビットの揺れは許す）
        cur = (ROOT / rel).read_bytes()
        if rel.endswith(".wav"):
            fs, _, _, a = S.read_wav(cur)
            _, _, _, b = S.read_wav(data)
            assert len(a) == len(b)
            assert 20 * math.log10(np.abs(a - b).max() + 1e-12) <= -90.0, rel
        else:
            assert cur.replace(b"\r\n", b"\n") == data, rel


def test_header_check_green(doc):
    text = H.HEADER.read_text(encoding="utf-8")
    assert H.check(doc, text) == []
    r = subprocess.run([sys.executable, "-X", "utf8", "-I", str(HERE / "gen_cues_header.py"), "--check"],
                       capture_output=True, text=True, encoding="utf-8")
    assert r.returncode == 0, r.stdout + r.stderr


def test_header_check_detects_tampering(doc):
    text = H.HEADER.read_text(encoding="utf-8")
    assert H.check(doc, text.replace("'C', -11.0f", "'B', -11.0f", 1))                  # 群
    assert H.check(doc, text.replace("-11.0f", "-11.5f", 1))                            # gainDb
    assert H.check(doc, text.replace("-40.0f, 0, 20, 0, 1,", "-40.0f, 0, 21, 0, 1,", 1))  # 上限
    assert H.check(doc, text.replace("-14.9f, -30.0f, 1,", "-14.9f, -30.0f, 0,", 1))      # preDuck
    assert H.check(doc, text.replace("X(PaletteOpen, \"palette.open\", 'B', -18.1f, -34.0f, 0, 0, 0, 0, 1,",
                                     "X(PaletteOpen, \"palette.open\", 'B', -18.1f, -34.0f, 0, 0, 0, 0, 0,", 1))  # Reduce の有無
    assert H.check(doc, text.replace("X(HandoffPin, \"handoff.pin\")", "X(HandoffPinX, \"handoff.pin\")", 1))      # 列挙
    assert H.check(doc, text + "\n// 手で足した\n")                                                                # 手編集


def test_header_limits_come_from_table(doc):
    c = doc["cues"]
    assert (c["hover.tick"]["maxPerSec"], c["ratchet"]["maxPerSec"], c["build.step"]["maxPerSec"]) == (20, 30, 12)
    assert c["notify.error"]["mergeMs"] == 5000
    assert [k for k, v in c.items() if v["preDuck"]] == ["play.start", "play.pause", "play.resume", "play.stop"]
    assert doc["rules"]["dedupeMs"] == 30 and doc["rules"]["maxVoices"] == 8


def test_calibrate_assets_check():
    """起動音の資産（graphite_1_noping.wav / stems/ping.wav を含む）の検査。標準ライブラリだけの --check-assets。"""
    r = subprocess.run([sys.executable, "-X", "utf8", "-I", str(ROOT / "tools" / "gen_boot_sound_calibrate.py"), "--check-assets"],
                       capture_output=True, text=True, encoding="utf-8")
    assert r.returncode == 0, r.stdout[-3000:] + r.stderr
    assert "noping + ping のステム = full" in r.stdout
