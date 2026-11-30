# temporal_metrics.py / energy_check.py のテスト（エンジンも GPU も要らない。合成の PFM だけ）。
#   tools/parity/.venv/Scripts/python.exe -I -m pytest tools/bench/test_temporal_metrics.py -q
import sys
from pathlib import Path

import numpy as np
import pytest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import energy_check as ec  # noqa: E402
import temporal_metrics as tm  # noqa: E402

H, W = 48, 64


def write_pfm(path, a):
    a = np.asarray(a, dtype="<f4")
    if a.ndim == 2:
        a = np.stack([a] * 3, axis=-1)
    with open(path, "wb") as f:
        f.write(b"PF\n")
        f.write(f"{a.shape[1]} {a.shape[0]}\n".encode())
        f.write(b"-1.0\n")
        f.write(np.flipud(a).tobytes())
    return str(path)


def seq(tmp_path, tag, frames):
    return [write_pfm(tmp_path / f"{tag}_{i:03d}.pfm", f) for i, f in enumerate(frames)]


def flat(v):
    return np.full((H, W), v, dtype=np.float32)


def test_read_pfm_is_top_first(tmp_path):
    a = np.zeros((H, W, 3), np.float32)
    a[0, :, 0] = 5.0           # 画像の最上段が赤
    p = write_pfm(tmp_path / "a.pfm", a)
    r = tm.read_pfm(p)
    assert r[0, 0, 0] == 5.0 and r[-1, 0, 0] == 0.0


def test_flicker_static_is_zero_and_flicker_is_detected(tmp_path):
    still = seq(tmp_path, "s", [flat(0.5)] * 8)
    assert tm.flicker_metrics(still, None)["meanStd"] == pytest.approx(0.0, abs=1e-9)
    frames = []
    for i in range(8):
        f = flat(0.5)
        f[:, ::2] += 0.2 * (1 if i % 2 else -1)       # 1 画素おきに明滅
        frames.append(f)
    fl = tm.flicker_metrics(seq(tmp_path, "f", frames), None)
    assert fl["meanStd"] > 0.02
    # 明滅していない領域だけを測れば 0
    quiet = tm.flicker_metrics(seq(tmp_path, "f", frames), None)
    region_left = tm.flicker_metrics(seq(tmp_path, "f", [np.where(np.arange(W) < 8, f[:, :], 0.5) for f in frames]), [0.5, 0, 1, 1])
    assert region_left["meanStd"] == pytest.approx(0.0, abs=1e-9) and quiet["meanStd"] > 0.0


def orb(level):
    f = flat(0.1)
    f[20:28, 28:36] += level
    return f


def test_ghost_none_and_decaying(tmp_path):
    clean = [orb(10.0)] * 6 + [orb(0.0)] * 10
    g = tm.ghost_metrics(seq(tmp_path, "a", clean), [0.3, 0.3, 0.7, 0.7], 5)
    assert g["meanRatio"] < 1e-6 and g["halfLifeFrames"] == 1
    decay = [orb(10.0)] * 6 + [orb(10.0 * 0.6 ** (k + 1)) for k in range(16)]
    g = tm.ghost_metrics(seq(tmp_path, "b", decay), [0.3, 0.3, 0.7, 0.7], 5)
    assert 0.55 < g["ratio"][0] < 0.65 and g["halfLifeFrames"] == 2      # 0.6, 0.36 → 2 枚目で 0.5 未満
    assert g["meanRatio"] > 0.05


def test_ghost_ignores_noise_below_one_percent_of_peak(tmp_path):
    rng = np.random.default_rng(0)
    frames = [orb(10.0)] * 6 + [orb(0.0) + rng.normal(0, 0.01, (H, W)).astype(np.float32) for _ in range(10)]
    g = tm.ghost_metrics(seq(tmp_path, "n", frames), None, 5)
    assert g["meanRatio"] < 1e-3


def test_ghost_rejects_region_without_object(tmp_path):
    frames = [orb(10.0)] * 4 + [orb(0.0)] * 6
    with pytest.raises(ValueError):
        tm.ghost_metrics(seq(tmp_path, "r", frames), [0.0, 0.0, 0.2, 0.2], 3)


def test_ssim_identity_and_difference(tmp_path):
    rng = np.random.default_rng(1)
    base = rng.uniform(0.2, 2.0, (H, W)).astype(np.float32)
    ref = [base] * 4
    other = np.roll(base, 3, axis=1)                         # 3 画素ずらした絵（カット直後の別の絵）
    s = tm.ssim_metrics(seq(tmp_path, "s", [other, base, base, base, base, base]), None, ref_count=4)
    assert s["perFrame"][0] < 0.8 and s["perFrame"][1] > 0.999 and s["firstFrame"] < s["mean"]
    # マスク外の違いは見ない
    half = base.copy(); half[:, : W // 2] = other[:, : W // 2]
    s2 = tm.ssim_metrics(seq(tmp_path, "m", [half, base, base, base, base, base]), [0.75, 0, 1, 1], ref_count=4)
    assert s2["perFrame"][0] > 0.99


def test_box_filter_matches_bruteforce():
    rng = np.random.default_rng(2)
    a = rng.uniform(0, 1, (11, 13))
    got = tm._box(a, 7)
    p = np.pad(a, 3, mode="constant"); c = np.pad(np.ones_like(a), 3, mode="constant")
    for (y, x) in [(0, 0), (5, 6), (10, 12), (0, 12)]:
        assert got[y, x] == pytest.approx(p[y:y + 7, x:x + 7].sum() / c[y:y + 7, x:x + 7].sum())


def test_compare_two_runs():
    a = {"flicker": {"meanStd": 0.0064, "p95Std": 0.034, "frames": 32}, "ssim": {"mean": 0.996, "min": 0.99}}
    b = {"flicker": {"meanStd": 0.00641, "p95Std": 0.0341, "frames": 32}, "ssim": {"mean": 0.9961, "min": 0.9905}}
    assert tm.compare(a, b)["within1pct"]
    c = {"flicker": {"meanStd": 0.0070, "p95Std": 0.034, "frames": 32}, "ssim": {"mean": 0.996, "min": 0.99}}
    r = tm.compare(a, c)
    assert not r["within1pct"] and r["worst"] == "flicker.meanStd"


def test_run_manifest_phases(tmp_path):
    man = {"exposure": 1.0, "phases": {
        "flicker": {"files": seq(tmp_path, "f", [flat(0.5)] * 5), "region": [0, 0, 1, 1]},
        "ghost": {"files": seq(tmp_path, "g", [orb(10.0)] * 3 + [orb(0.0)] * 5), "region": None, "peakIndex": 2, "bgCount": 3},
        "ssim": {"files": seq(tmp_path, "s", [flat(0.5)] * 6), "region": None, "refCount": 2}}}
    out = tm.run_manifest(man)
    assert set(out) >= {"flicker", "ghost", "ssim"} and out["ssim"]["min"] == pytest.approx(1.0, abs=1e-6)


def trail_seq(tmp_path, tag, move, tail0, decay=0.5, after=12):
    """move 枚の間 orb(10)、その後は orb(tail0 * decay^i) の連番（尾の減り方を指定した合成）。"""
    return seq(tmp_path, tag, [orb(10.0)] * move + [orb(tail0 * decay ** i) for i in range(after)])


def test_trail_no_tail_and_decaying_tail(tmp_path):
    reg = [0.3, 0.3, 0.7, 0.7]
    none = tm.trail_metrics(trail_seq(tmp_path, "n", 8, 0.0), reg, 8)
    assert none["tailEnergy"] == 0.0 and none["tailRatio"] == 0.0 and none["halfLifeFrames"] == 1
    t = tm.trail_metrics(trail_seq(tmp_path, "t", 8, 5.0), reg, 8)
    # ピーク = 消す直前 4 枚の平均。尾の合計はその 0.9〜1.0 倍（初項 0.5、公比 0.5 → 1.0 に近づく。しきい値の 1% 未満は数えない）
    assert 0.9 < t["tailRatio"] < 1.01 and t["tailEnergy"] == pytest.approx(t["tailRatio"] * t["peakEnergy"])
    assert t["peakFrames"] == 4 and len(t["energy"]) == 12
    # 尾が長ければ合計は増える（quality=0 比の合否の物差しとして単調。背景は最後の 4 枚の中央値なので、長い尾の末尾は背景に吸われて 3 倍までは出ない）
    long = tm.trail_metrics(trail_seq(tmp_path, "l", 8, 5.0, decay=0.85), reg, 8)
    assert long["tailEnergy"] > 1.5 * t["tailEnergy"]


def test_trail_peak_is_mean_of_last_moving_frames(tmp_path):
    reg = [0.3, 0.3, 0.7, 0.7]
    frames = [orb(2.0)] * 4 + [orb(10.0)] * 4 + [orb(0.0)] * 8     # 動かしている間に明るさが変わる（最初の 4 枚は数えない）
    t = tm.trail_metrics(seq(tmp_path, "p", frames), reg, 8, peak_window=4)
    base = tm.trail_metrics(seq(tmp_path, "q", [orb(10.0)] * 8 + [orb(0.0)] * 8), reg, 8, peak_window=4)
    assert t["peakEnergy"] == pytest.approx(base["peakEnergy"])


def test_trail_rejects_bad_arguments(tmp_path):
    f = trail_seq(tmp_path, "b", 8, 1.0, after=2)
    with pytest.raises(ValueError):
        tm.trail_metrics(f, None, 10)                                 # 消した後が 2 枚に満たない
    with pytest.raises(ValueError):
        tm.trail_metrics(seq(tmp_path, "e", [flat(0.1)] * 10), None, 5)   # 粒子が無い（region が通り道を外している）


def test_run_manifest_kinds_and_compare_floors(tmp_path):
    man = {"exposure": 1.0, "phases": {
        "thin_wire": {"kind": "flicker", "files": seq(tmp_path, "w", [flat(0.5)] * 5), "region": None},
        "particle_trail": {"kind": "trail", "files": trail_seq(tmp_path, "r", 6, 4.0), "region": [0.3, 0.3, 0.7, 0.7], "moveFrames": 6}}}
    out = tm.run_manifest(man)
    assert out["thin_wire"]["meanStd"] == pytest.approx(0.0, abs=1e-9) and out["particle_trail"]["tailRatio"] > 0.5
    with pytest.raises(ValueError):
        tm.run_manifest({"phases": {"x": {"kind": "nope", "files": []}}})
    # 尾がほぼ無いとき（尾の合計がピークの 24 枚ぶんの 1% 未満）の揺れは決定論の乱れに数えない。尾があるときは 1% 超の差を検出する
    a = {"particle_trail": {"tailEnergy": 1.0, "peakEnergy": 1000.0, "tailRatio": 0.001}}
    b = {"particle_trail": {"tailEnergy": 2.0, "peakEnergy": 1000.0, "tailRatio": 0.002}}
    assert tm.compare(a, b)["within1pct"]
    c = {"particle_trail": {"tailEnergy": 300.0, "peakEnergy": 1000.0, "tailRatio": 0.3}}
    d = {"particle_trail": {"tailEnergy": 310.0, "peakEnergy": 1000.0, "tailRatio": 0.31}}
    assert not tm.compare(c, d)["within1pct"] and tm.compare(c, c)["within1pct"]


# ─── energy_check ───────────────────────────────────────────────────────
def point(sigma):
    yy, xx = np.mgrid[0:H, 0:W]
    g = np.exp(-(((xx - W / 2) ** 2) + ((yy - H / 2) ** 2)) / (2 * sigma ** 2))
    return (0.05 + 50.0 * g / g.sum()).astype(np.float32)


def test_energy_ratio_and_nonfinite(tmp_path):
    a = write_pfm(tmp_path / "a.pfm", point(1.0))
    b = write_pfm(tmp_path / "b.pfm", point(1.0) * 1.05)
    r = ec.analyze(a, b)
    assert r["total"]["ratio"] == pytest.approx(1.05, abs=1e-4) and r["nonFinite"] == {"a": 0, "b": 0}
    bad = point(1.0); bad[3, 3] = np.nan
    r = ec.analyze(write_pfm(tmp_path / "bad.pfm", bad), b)
    assert r["nonFinite"]["a"] == 1


def test_energy_profile_widens_with_blur(tmp_path):
    a = write_pfm(tmp_path / "a.pfm", point(0.8))
    b = write_pfm(tmp_path / "b.pfm", point(3.0))
    r = ec.analyze(a, b, center=[0.5, 0.5], rmax=0.3, bins=32)
    p = r["profile"]
    assert p["halfRadius"]["b"] > 2 * p["halfRadius"]["a"]
    assert p["l1"] > 0.3 and sum(p["a"]) == pytest.approx(1.0, abs=1e-6)
    same = ec.analyze(a, a, center=[0.5, 0.5], rmax=0.3)["profile"]
    assert same["l1"] == pytest.approx(0.0, abs=1e-9)


def test_energy_size_mismatch(tmp_path):
    a = write_pfm(tmp_path / "a.pfm", flat(1.0))
    b = write_pfm(tmp_path / "b.pfm", np.ones((H + 1, W), np.float32))
    with pytest.raises(ValueError):
        ec.analyze(a, b)


def _line_seq(tmp_path, tag, amp, n=12, seed=3):
    """y=24 の 1 行だけ白い線（線の画素）。amp の大きさで毎フレーム明るさが揺れる。それ以外は 0.2 の一定の背景。"""
    rng = np.random.default_rng(seed)
    frames = []
    for _ in range(n):
        f = flat(0.2)
        f[24, :] = 1.0 + amp * rng.uniform(-1, 1, W)
        frames.append(f)
    return seq(tmp_path, tag, frames)


def test_region_std_masked_measures_only_line_pixels(tmp_path):
    mask_img = flat(0.0)
    mask_img[24, :] = 5.0
    mask = write_pfm(tmp_path / "mask.pfm", mask_img)
    noisy = _line_seq(tmp_path, "n", 0.8)
    quiet = _line_seq(tmp_path, "q", 0.0)
    a = tm.region_std_metrics(noisy, None, 1.0, mask, 0.25)
    b = tm.region_std_metrics(quiet, None, 1.0, mask, 0.25)
    assert a["pixels"] == W and a["masked"] is True
    assert b["meanStd"] == pytest.approx(0.0, abs=1e-9) and b["rmsStd"] == pytest.approx(0.0, abs=1e-9)
    assert a["meanStd"] > 0.02 and a["rmsStd"] >= a["meanStd"]
    # マスク無しだと背景（一定）の画素が平均を薄める = マスクの方が大きい
    assert tm.region_std_metrics(noisy, None, 1.0)["meanStd"] < a["meanStd"]


def test_region_std_frame_mean_and_errors(tmp_path):
    # 面全体が同じ位相で明滅する場合は regionMeanStd に出る
    frames = [flat(0.3 if i % 2 else 0.6) for i in range(8)]
    r = tm.region_std_metrics(seq(tmp_path, "b", frames), None, 1.0)
    assert r["regionMeanStd"] > 0.05 and r["regionMeanStd"] == pytest.approx(r["meanStd"], rel=1e-6)
    empty = write_pfm(tmp_path / "e.pfm", flat(0.0))
    with pytest.raises(ValueError):
        tm.region_std_metrics(seq(tmp_path, "b", frames), None, 1.0, empty, 0.25)
    with pytest.raises(ValueError):
        tm.region_std_metrics(seq(tmp_path, "b", frames[:2]), None, 1.0)


def test_region_std_ratio_and_run_manifest(tmp_path):
    mask_img = flat(0.0)
    mask_img[24, :] = 5.0
    mask = write_pfm(tmp_path / "mask.pfm", mask_img)
    man = lambda files: {"exposure": 1.0, "phases": {"g": {"kind": "region_std", "files": files, "region": [0, 0, 1, 1], "maskFile": mask}}}
    new = tm.run_manifest(man(_line_seq(tmp_path, "n", 0.2)))
    old = tm.run_manifest(man(_line_seq(tmp_path, "o", 0.8, seed=4)))
    r = tm.ratio_metrics(new, old, 0.5)["ratio"]["g"]
    assert r["meanStd"] < 0.5 and r["pass"] is True and r["maxRatio"] == 0.5
    assert "pass" not in tm.ratio_metrics(new, old)["ratio"]["g"]
    assert tm.ratio_metrics(old, new, 0.5)["ratio"]["g"]["pass"] is False
    again = tm.run_manifest(man(_line_seq(tmp_path, "n", 0.2)))
    assert tm.compare(new, again)["maxRelDiff"] == 0.0
    with pytest.raises(ValueError):
        tm.ratio_metrics({"x": {"a": 1}}, {"y": {"a": 1}})


def write_png(path, a8, filt=0):
    """8bit RGB の PNG を書く（filt: 0=None 1=Sub 2=Up。デコーダのフィルタを通すため）。"""
    import struct
    import zlib
    a8 = np.asarray(a8, dtype=np.uint8)
    if a8.ndim == 2:
        a8 = np.stack([a8] * 3, axis=-1)
    h, w, _ = a8.shape
    rows, prev = [], np.zeros(w * 3, np.int32)
    for y in range(h):
        cur = a8[y].reshape(-1).astype(np.int32)
        if filt == 1:
            f = cur.copy(); f[3:] = (cur[3:] - cur[:-3]) & 255
        elif filt == 2:
            f = (cur - prev) & 255
        else:
            f = cur
        rows.append(bytes([filt]) + f.astype(np.uint8).tobytes())
        prev = cur
    def chunk(t, d):
        c = struct.pack(">I", len(d)) + t + d
        return c + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(b"".join(rows))) + chunk(b"IEND", b"")
    Path(path).write_bytes(png)
    return str(path)


def test_region_std_png_measures_post_overlay_values(tmp_path):
    # PNG = overlay 後の表示値。マスクは白（255）の線の行だけ。PFM と違い squash は掛けない
    m = np.zeros((H, W), np.uint8); m[24, :] = 255
    mask = write_png(tmp_path / "mask.png", m, filt=1)
    def series(tag, amp, filt):
        out = []
        for i in range(8):
            f = np.full((H, W), 40, np.uint8)
            f[24, :] = 200 + (amp if i % 2 else -amp)
            out.append(write_png(tmp_path / f"{tag}{i}.png", f, filt=filt))
        return out
    a = tm.region_std_metrics(series("a", 5, 2), None, 1.0, mask, 0.25)
    b = tm.region_std_metrics(series("b", 40, 0), None, 1.0, mask, 0.25)
    assert a["pixels"] == W and b["pixels"] == W
    assert a["meanStd"] == pytest.approx(5 / 255, rel=1e-4) and b["meanStd"] == pytest.approx(40 / 255, rel=1e-4)
    assert a["meanLevel"] == pytest.approx(200 / 255, rel=1e-4)
