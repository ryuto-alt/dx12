#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""起動画面 BA-13 の質感の層（BD-B8）が使う素材の焼き込み（NB-B6）。numpy と Pillow だけ。シード固定で決定的。

  python -I tools/gen/splash_material_tex.py                       # assets/editor/splash/material/ へ書く
  python -I tools/gen/splash_material_tex.py --out DIR [--scale 2.0]
  python -I tools/gen/splash_material_tex.py --check               # コミット済みの 3 枚が、いまの生成器の出力と画素で一致するか

出力（すべて 8bit RGBA PNG、正方形。大きさ = 2 * 274 DIP * scale。既定 scale = 2.0（DPI 2.0 の文字盤）で 1096 x 1096）:
  hairline_aniso.png   同心円のヘアラインのベゼル。アルファ = 高さ（0..255）。環の外は 0。
  glass_dust.png       カバーガラスの埃と細い傷。アルファ = 埃の濃さ。最大でも 7/255（約 2.7%。「埃は α 3% 以下」を素材側でも守る）。
  engrave_height.png   刻印（目盛りの数字と図番）の高さ。アルファ = 高さ。文字盤の面 = 224、刻印の底 = 96（凹み）、文字盤の外 = 0。

座標: どの画像も中心 = 文字盤の中心（SplashGaugeTokens.h の dcx, dcy）。1 DIP = scale 画素。
RGB は無彩色の白（255）。アルファが 0 の画素は RGB も 0（PNG を小さく保つ）。黄は足さない（GG の原則。BS は色を塗らず、白の鏡面だけを使う）。
層の合成の側（BS）は D2D の DistantSpecular / DistantDiffuse の高さに「アルファ」を使う。凹みは光の向きで見える。

数値の出どころ: 文字盤の寸法・数字の配置は SplashGaugeRenderer.cpp の DrawLabels と SplashGaugeTokens.h の MakeGaugeGeo(L)。
刻印の字形は assets/editor/splash/fonts/splash_subset.ttf（Uno Splash Mono Light。起動画面の書体そのもの）。外の素材は 0。
"""
import argparse
import hashlib
import io
import math
import os
import sys

import numpy as np
from PIL import Image, ImageDraw, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
DEFAULT_OUT = os.path.join(REPO, "assets", "editor", "splash", "material")
FONT_PATH = os.path.join(REPO, "assets", "editor", "splash", "fonts", "splash_subset.ttf")

NAMES = ("hairline_aniso.png", "glass_dust.png", "engrave_height.png")
TOTAL_BYTES_MAX = 1_500_000
SEED = 0x13BA0B6  # 固定。変えると素材が変わる（ゴールデンも変わる）

# 文字盤の寸法（DIP。SplashGaugeTokens.h の L 段階と同じ。tests/test_splash_material_tex.py が見張る）
DCX, DCY = 520.0, 450.0
R_BEZEL, R_LABEL = 268.0, 214.0
HALF_EXTENT = 274.0          # 画像の半幅（DIP）。ベゼルの外 6 DIP まで
RING_INNER, RING_OUTER = 250.0, 272.0   # ヘアラインを焼く環（DIP）。ベゼルの環（256..269）より少し広く、端は 1 画素でなだらかに 0 へ
LABEL_PT = 11.0              # 目盛りの数字の大きさ（DIP）
PLATE_PT = 11.0
DUST_ALPHA_MAX = 7           # 7/255 = 2.7% <= 3%
ENGRAVE_FACE, ENGRAVE_FLOOR = 224, 96


def _size(scale):
    return int(round(2.0 * HALF_EXTENT * scale))


def _grid(n):
    c = n / 2.0
    ys, xs = np.mgrid[0:n, 0:n]
    return xs + 0.5 - c, ys + 0.5 - c


def _smoothstep(e0, e1, x):
    t = np.clip((x - e0) / (e1 - e0), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def _gauss_smooth_1d(a, sigma_samples):
    rad = int(math.ceil(sigma_samples * 4))
    k = np.exp(-0.5 * (np.arange(-rad, rad + 1) / sigma_samples) ** 2)
    k /= k.sum()
    pad = np.pad(a, rad, mode="wrap")
    return np.convolve(pad, k, mode="valid")


def _rgba(alpha):
    """alpha (uint8, HxW) -> RGBA。アルファ 0 の画素は RGB も 0。"""
    out = np.zeros(alpha.shape + (4,), np.uint8)
    on = alpha > 0
    out[..., 0:3][on] = 255
    out[..., 3] = alpha
    return out


# ---------------------------------------------------------------- ヘアライン
def make_hairline(scale):
    n = _size(scale)
    rng = np.random.default_rng(SEED)
    x, y = _grid(n)
    r = np.hypot(x, y) / scale          # DIP
    th = np.arctan2(y, x)

    # 半径方向の 1 次元の高さ（同心円の溝）。0.05 画素刻みの細かい列を、3 つの太さの雑音で作る
    step = 0.05
    rho0 = (RING_INNER - 2.0) * scale
    rho1 = (RING_OUTER + 2.0) * scale
    m = int(math.ceil((rho1 - rho0) / step)) + 8
    prof = np.zeros(m)
    for sigma_px, w in ((0.35, 1.0), (0.9, 0.7), (2.6, 0.35)):
        prof += w * _gauss_smooth_1d(rng.standard_normal(m), sigma_px / step)
    prof = (prof - prof.min()) / (prof.max() - prof.min())
    lo, hi = np.percentile(prof, (3, 97))
    prof = np.clip((prof - lo) / (hi - lo), 0.0, 1.0)

    # 方位方向のゆるいうねり（溝が完全な同心円にならない。0.12 画素 / 次数）
    wob = np.zeros_like(th)
    for k in range(1, 7):
        wob += (0.12 / k) * np.sin(k * th + rng.uniform(0, 2 * math.pi))
    rho = np.hypot(x, y) + wob
    h = np.interp((rho - rho0) / step, np.arange(m), prof)
    h = np.clip(h + 0.03 * rng.standard_normal(h.shape), 0.0, 1.0)   # 微小な粒状感

    a = 255.0 * (0.12 + 0.76 * h)
    taper = _smoothstep(RING_INNER * scale, RING_INNER * scale + 1.0, np.hypot(x, y)) * \
        (1.0 - _smoothstep(RING_OUTER * scale - 1.0, RING_OUTER * scale, np.hypot(x, y)))
    alpha = np.rint(a * taper).astype(np.uint8)
    return _rgba(alpha)


# ---------------------------------------------------------------- 埃
def make_dust(scale):
    n = _size(scale)
    ss = 4
    rng = np.random.default_rng(SEED + 1)
    big = Image.new("L", (n * ss, n * ss), 0)
    d = ImageDraw.Draw(big)
    cx = cy = n * ss / 2.0
    rmax = (R_BEZEL + 2.0) * scale * ss

    def inside():
        while True:
            px, py = rng.uniform(-rmax, rmax, 2)
            if px * px + py * py <= rmax * rmax:
                return cx + px, cy + py

    # 粒（小さく淡い）
    for _ in range(420):
        px, py = inside()
        rad = float(np.exp(rng.uniform(math.log(0.45), math.log(1.9)))) * scale * ss
        v = int(rng.uniform(70, 255))
        d.ellipse((px - rad, py - rad, px + rad, py + rad), fill=v)
    # 繊維（短い曲線）
    for _ in range(16):
        px, py = inside()
        ang = rng.uniform(0, 2 * math.pi)
        ln = rng.uniform(18, 70) * scale * ss
        bend = rng.uniform(-0.6, 0.6)
        pts = []
        for t in np.linspace(0.0, 1.0, 24):
            a = ang + bend * (t - 0.5)
            pts.append((px + math.cos(a) * ln * t, py + math.sin(a) * ln * t))
        d.line(pts, fill=int(rng.uniform(60, 150)), width=max(1, int(round(0.8 * scale * ss))))
    # 細い傷（長い弧。ごく淡い）
    for _ in range(5):
        px, py = inside()
        ang = rng.uniform(0, 2 * math.pi)
        ln = rng.uniform(260, 560) * scale * ss
        curv = rng.uniform(-0.25, 0.25)
        pts = []
        for t in np.linspace(0.0, 1.0, 60):
            a = ang + curv * (t - 0.5)
            pts.append((px + math.cos(a) * ln * t, py + math.sin(a) * ln * t))
        d.line(pts, fill=int(rng.uniform(25, 55)), width=max(1, int(round(0.6 * scale * ss))))

    f = np.asarray(big, np.float64).reshape(n, ss, n, ss).mean(axis=(1, 3))   # 箱形で縮小（AA）
    x, y = _grid(n)
    f *= (np.hypot(x, y) <= (R_BEZEL + 2.0) * scale)
    alpha = np.rint(f / 255.0 * DUST_ALPHA_MAX).astype(np.uint8)
    alpha = np.minimum(alpha, DUST_ALPHA_MAX).astype(np.uint8)
    return _rgba(alpha)


# ---------------------------------------------------------------- 刻印
def _polar(r_dip, deg):
    a = math.radians(deg)
    return math.sin(a) * r_dip, -math.cos(a) * r_dip   # 文字盤の中心からの DIP（上 = -y。DrawLabels の Polar と同じ）


def label_texts():
    """(文字列, 中心からの dx, dy [DIP], anchor) の一覧。DrawLabels と同じ配置（0% の位置だけ左に 100 / 右に 000）。"""
    out = []
    for i in range(10):
        dx, dy = _polar(R_LABEL, i * 36.0)
        if i == 0:
            out.append(("100", dx - 7.0, dy, "rm"))
            out.append(("000", dx + 7.0, dy, "lm"))
        else:
            out.append(("%03d" % (i * 10), dx, dy, "mm"))
    # 図番の銘板: 主マークの下、文字盤の面の内側（版は動的に変わるので、変わらない部分 = 図番の見出しと「UN」だけを刻む）
    out.append(("図番 UN", 0.0, 100.0, "mm"))
    return out


def make_engrave(scale):
    n = _size(scale)
    ss = 4
    px = LABEL_PT * scale * ss
    font = ImageFont.truetype(FONT_PATH, size=int(round(px)), layout_engine=ImageFont.Layout.BASIC)
    plate_font = ImageFont.truetype(FONT_PATH, size=int(round(PLATE_PT * scale * ss)), layout_engine=ImageFont.Layout.BASIC)
    big = Image.new("L", (n * ss, n * ss), 0)
    d = ImageDraw.Draw(big)
    c = n * ss / 2.0
    for text, dx, dy, anchor in label_texts():
        fnt = plate_font if text.startswith("図") else font
        d.text((c + dx * scale * ss, c + dy * scale * ss), text, fill=255, font=fnt, anchor=anchor)
    cov = np.asarray(big, np.float64).reshape(n, ss, n, ss).mean(axis=(1, 3)) / 255.0   # 文字の被覆率

    # 側面をなだらかに（刻印の縁が光る。標準偏差 0.6 画素の分離ガウス）
    k = np.exp(-0.5 * (np.arange(-3, 4) / 0.6) ** 2)
    k /= k.sum()
    for ax in (0, 1):
        cov = np.apply_along_axis(lambda v: np.convolve(np.pad(v, 3, mode="edge"), k, mode="valid"), ax, cov)

    x, y = _grid(n)
    face = np.hypot(x, y) <= (R_BEZEL + 3.0) * scale
    h = ENGRAVE_FACE - (ENGRAVE_FACE - ENGRAVE_FLOOR) * np.clip(cov, 0.0, 1.0)
    alpha = np.where(face, np.rint(h), 0).astype(np.uint8)
    return _rgba(alpha)


# ---------------------------------------------------------------- 出力
def encode_png(rgba):
    buf = io.BytesIO()
    Image.fromarray(rgba, "RGBA").save(buf, "PNG", optimize=True, compress_level=9)
    return buf.getvalue()


def generate(scale=2.0):
    """{ファイル名: RGBA の配列}"""
    return {
        "hairline_aniso.png": make_hairline(scale),
        "glass_dust.png": make_dust(scale),
        "engrave_height.png": make_engrave(scale),
    }


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--out", default=DEFAULT_OUT)
    ap.add_argument("--scale", type=float, default=2.0, help="DPI 倍率（既定 2.0）")
    ap.add_argument("--check", action="store_true", help="--out の 3 枚が生成器の出力と画素で一致するか（書かない）")
    a = ap.parse_args(argv)
    tex = generate(a.scale)
    if a.check:
        bad = 0
        total = 0
        for name, arr in tex.items():
            p = os.path.join(a.out, name)
            if not os.path.isfile(p):
                print("MISSING", name)
                bad += 1
                continue
            total += os.path.getsize(p)
            got = np.asarray(Image.open(p).convert("RGBA"))
            if got.shape != arr.shape or not np.array_equal(got, arr):
                print("DIFF", name)
                bad += 1
        if total > TOTAL_BYTES_MAX:
            print("TOO BIG", total)
            bad += 1
        print("OK" if not bad else "NG", "total bytes", total)
        return 1 if bad else 0
    os.makedirs(a.out, exist_ok=True)
    total = 0
    for name, arr in tex.items():
        data = encode_png(arr)
        with open(os.path.join(a.out, name), "wb") as f:
            f.write(data)
        total += len(data)
        print("%-20s %8d bytes  sha256 %s" % (name, len(data), hashlib.sha256(data).hexdigest()[:16]))
    print("total", total, "bytes (limit %d)" % TOTAL_BYTES_MAX)
    return 0 if total <= TOTAL_BYTES_MAX else 1


if __name__ == "__main__":
    sys.exit(main())
