#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""起動画面 BA-13 の質感の層（BD-B8）の数値の受け入れ。W1-NB6 の静止画モックと、実機のキーフレームのベゼルの環を比べる（NB-B6）。

  python -I tools/gen/splash_material_compare.py --mock kf_1628_rich.png --candidate selftest_kf_1628.png [--json out.json]
  python -I tools/gen/splash_material_compare.py --mock-dir DIR --candidate-dir DIR2     # config の keyframes を kf_<N>_rich.png と kf_<N>.png で組にして比べる

環のマスク = 文字盤の中心から ringInnerDip..ringOuterDip の画素（画像の幅 / 1600 を倍率として DIP を画素へ直す。1600x900 と同じ比の画像だけ）。
判定（どれも candidate をモックに対して測る。閾値は splash_material_compare.json だけが持つ）:
  1. 鏡面の帯の平均輝度の比: 環の中で輝度の高い上位 bandTopFraction の画素の平均（線形光の Y）。candidate / mock が [min, max] の中。
  2. 縁のコントラスト比: 環の外縁（ringOuterDip）の内側 edgeWidthDip と外側 edgeWidthDip の平均輝度の比（内 / 外）。candidate / mock >= min。
  3. ΔE2000 の平均: 環のマスクの中の同じ画素どうし（CIE76 ではなく CIEDE2000、sRGB D65）。<= max。
終了コード: 0 = 全部合格 / 1 = 不合格 / 2 = 入力の誤り。mock と candidate が同じ画像なら比は 1.0、ΔE は 0。
"""
import argparse
import json
import math
import os
import sys

import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_CONFIG = os.path.join(HERE, "splash_material_compare.json")


def load_config(path=DEFAULT_CONFIG):
    with open(path, "r", encoding="utf-8") as f:
        return json.load(f)


def _load_rgb(path):
    return np.asarray(Image.open(path).convert("RGB"), np.float64) / 255.0


def _srgb_to_linear(c):
    return np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)


def _luminance(lin):
    return 0.2126 * lin[..., 0] + 0.7152 * lin[..., 1] + 0.0722 * lin[..., 2]


def _lab(lin):
    m = np.array([[0.4124564, 0.3575761, 0.1804375],
                  [0.2126729, 0.7151522, 0.0721750],
                  [0.0193339, 0.1191920, 0.9503041]])
    xyz = lin @ m.T
    white = np.array([0.95047, 1.0, 1.08883])
    t = xyz / white
    d = 6.0 / 29.0
    f = np.where(t > d ** 3, np.cbrt(t), t / (3 * d * d) + 4.0 / 29.0)
    return np.stack([116.0 * f[..., 1] - 16.0, 500.0 * (f[..., 0] - f[..., 1]), 200.0 * (f[..., 1] - f[..., 2])], axis=-1)


def delta_e2000(lab1, lab2):
    """CIEDE2000（Sharma 2005 の式。kL = kC = kH = 1）。入力 (..., 3)。"""
    L1, a1, b1 = lab1[..., 0], lab1[..., 1], lab1[..., 2]
    L2, a2, b2 = lab2[..., 0], lab2[..., 1], lab2[..., 2]
    C1, C2 = np.hypot(a1, b1), np.hypot(a2, b2)
    Cm = (C1 + C2) / 2.0
    G = 0.5 * (1.0 - np.sqrt(Cm ** 7 / (Cm ** 7 + 25.0 ** 7)))
    a1p, a2p = (1 + G) * a1, (1 + G) * a2
    C1p, C2p = np.hypot(a1p, b1), np.hypot(a2p, b2)
    h1p = np.degrees(np.arctan2(b1, a1p)) % 360.0
    h2p = np.degrees(np.arctan2(b2, a2p)) % 360.0
    dLp = L2 - L1
    dCp = C2p - C1p
    dh = h2p - h1p
    dh = np.where(dh > 180, dh - 360, np.where(dh < -180, dh + 360, dh))
    dh = np.where(C1p * C2p == 0, 0.0, dh)
    dHp = 2.0 * np.sqrt(C1p * C2p) * np.sin(np.radians(dh) / 2.0)
    Lpm = (L1 + L2) / 2.0
    Cpm = (C1p + C2p) / 2.0
    hs = h1p + h2p
    hm = np.where(np.abs(h1p - h2p) <= 180, hs / 2.0, np.where(hs < 360, (hs + 360) / 2.0, (hs - 360) / 2.0))
    hm = np.where(C1p * C2p == 0, hs, hm)
    T = (1 - 0.17 * np.cos(np.radians(hm - 30)) + 0.24 * np.cos(np.radians(2 * hm)) +
         0.32 * np.cos(np.radians(3 * hm + 6)) - 0.20 * np.cos(np.radians(4 * hm - 63)))
    dth = 30 * np.exp(-(((hm - 275) / 25.0) ** 2))
    Rc = 2.0 * np.sqrt(Cpm ** 7 / (Cpm ** 7 + 25.0 ** 7))
    Sl = 1 + 0.015 * (Lpm - 50) ** 2 / np.sqrt(20 + (Lpm - 50) ** 2)
    Sc = 1 + 0.045 * Cpm
    Sh = 1 + 0.015 * Cpm * T
    Rt = -np.sin(np.radians(2 * dth)) * Rc
    return np.sqrt((dLp / Sl) ** 2 + (dCp / Sc) ** 2 + (dHp / Sh) ** 2 + Rt * (dCp / Sc) * (dHp / Sh))


def ring_masks(shape, cfg):
    """(環のマスク, 外縁の内側のマスク, 外縁の外側のマスク)。shape = (H, W)。"""
    g = cfg["geometry"]
    h, w = shape
    s = w / float(g["designWidth"])
    if abs(h / float(g["designHeight"]) - s) > 1e-3:
        raise ValueError("画像の縦横比が 1600:900 ではない: %dx%d" % (w, h))
    ys, xs = np.mgrid[0:h, 0:w]
    r = np.hypot(xs + 0.5 - g["dcx"] * s, ys + 0.5 - g["dcy"] * s) / s     # DIP
    ew = float(cfg["edgeWidthDip"])
    ro = float(g["ringOuterDip"])
    ring = (r >= g["ringInnerDip"]) & (r < ro)
    return ring, (r >= ro - ew) & (r < ro), (r >= ro) & (r < ro + ew)


def measure(mock_rgb, cand_rgb, cfg):
    if mock_rgb.shape != cand_rgb.shape:
        raise ValueError("画像の大きさが違う: %s と %s" % (mock_rgb.shape, cand_rgb.shape))
    ring, edge_in, edge_out = ring_masks(mock_rgb.shape[:2], cfg)
    ml, cl = _srgb_to_linear(mock_rgb), _srgb_to_linear(cand_rgb)
    my, cy = _luminance(ml), _luminance(cl)
    q = float(cfg["bandTopFraction"])

    def band_mean(y):
        v = np.sort(y[ring])
        k = max(1, int(round(len(v) * q)))
        return float(v[-k:].mean())

    def edge_contrast(y):
        return float(y[edge_in].mean() / max(float(y[edge_out].mean()), 1e-9))

    de = delta_e2000(_lab(ml)[ring], _lab(cl)[ring])
    bm, bc = band_mean(my), band_mean(cy)
    em, ec = edge_contrast(my), edge_contrast(cy)
    return {
        "bandMeanMock": bm, "bandMeanCandidate": bc, "bandMeanRatio": bc / max(bm, 1e-9),
        "edgeContrastMock": em, "edgeContrastCandidate": ec, "edgeContrastRatio": ec / max(em, 1e-9),
        "deltaE2000Mean": float(de.mean()),
        "ringPixels": int(ring.sum()),
    }


def judge(m, cfg):
    t = cfg["thresholds"]
    checks = {
        "bandMeanRatio": t["bandMeanRatioMin"] <= m["bandMeanRatio"] <= t["bandMeanRatioMax"],
        "edgeContrastRatio": m["edgeContrastRatio"] >= t["edgeContrastRatioMin"],
        "deltaE2000Mean": m["deltaE2000Mean"] <= t["deltaE2000MeanMax"],
    }
    return checks, all(checks.values())


def compare_files(mock_path, cand_path, cfg):
    m = measure(_load_rgb(mock_path), _load_rgb(cand_path), cfg)
    checks, ok = judge(m, cfg)
    return {"mock": os.path.basename(mock_path), "candidate": os.path.basename(cand_path), "metrics": m, "checks": checks, "pass": ok}


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--mock")
    ap.add_argument("--candidate")
    ap.add_argument("--mock-dir", help="kf_<N>_rich.png を置いたフォルダ（W1-NB6 のモック）")
    ap.add_argument("--candidate-dir", help="kf_<N>.png を置いたフォルダ")
    ap.add_argument("--config", default=DEFAULT_CONFIG)
    ap.add_argument("--json", help="結果の JSON の出力先")
    a = ap.parse_args(argv)
    try:
        cfg = load_config(a.config)
        pairs = []
        if a.mock and a.candidate:
            pairs.append((a.mock, a.candidate))
        elif a.mock_dir and a.candidate_dir:
            for kf in cfg["keyframes"]:
                pairs.append((os.path.join(a.mock_dir, "kf_%d_rich.png" % kf), os.path.join(a.candidate_dir, "kf_%d.png" % kf)))
        else:
            ap.error("--mock と --candidate、または --mock-dir と --candidate-dir が要る")
        results = [compare_files(m, c, cfg) for m, c in pairs]
    except (OSError, ValueError, KeyError) as e:
        print("ERROR:", e, file=sys.stderr)
        return 2
    ok = all(r["pass"] for r in results)
    for r in results:
        m = r["metrics"]
        print("%s vs %s: band x%.3f  edge x%.3f  dE2000 %.3f  -> %s" % (
            r["mock"], r["candidate"], m["bandMeanRatio"], m["edgeContrastRatio"], m["deltaE2000Mean"], "PASS" if r["pass"] else "FAIL " + ",".join(k for k, v in r["checks"].items() if not v)))
    if a.json:
        with open(a.json, "w", encoding="utf-8") as f:
            json.dump({"pass": ok, "results": results}, f, ensure_ascii=False, indent=2)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
