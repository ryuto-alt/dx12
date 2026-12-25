"""計算の結果を、エンジンを使わずに見る（調整用）。コマごとの .npz を箱の中だけ進んで描き、1 枚に並べる。
  python preview.py DIR out.png [--times 0.05,0.1,...] [--size 420]
"""
import argparse
import glob
import os

import numpy as np
from numba import njit, prange
from PIL import Image

import gas3d as g3


@njit(parallel=True, fastmath=True)
def shadow(S, dx, L, res):   # 光へ向かう濃さの積み重ね（粗い格子）
    nz, ny, nx = S.shape
    mz, my, mx = nz // res + 2, ny // res + 2, nx // res + 2
    o = np.zeros((mz, my, mx), np.float32)
    for k in prange(mz):
        for j in range(my):
            for i in range(mx):
                z, y, x = k * res * 1.0, j * res * 1.0, i * res * 1.0
                s = 0.0
                for _ in range(200):
                    z += L[2] * 1.5; y += L[1] * 1.5; x += L[0] * 1.5
                    if z < 0 or y < 0 or x < 0 or z > nz - 1 or y > ny - 1 or x > nx - 1:
                        break
                    s += g3._tri(S, z, y, x) * 1.5 * dx
                o[k, j, i] = s
    return o


@njit(inline="always")
def ss(a, b, x):
    t = min(max((x - a) / (b - a), 0.0), 1.0)
    return t * t * (3 - 2 * t)


@njit(parallel=True, fastmath=True)
def render(S, T, D, sh, gw, box, dx, res, W, H, cam, tgt, fov, sigma):
    img = np.zeros((H, W, 3), np.float32)
    f = tgt - cam; f /= np.sqrt((f ** 2).sum())
    r = np.array([f[2], 0.0, -f[0]]); r /= np.sqrt((r ** 2).sum())
    u = np.array([f[1] * r[2] - f[2] * r[1], f[2] * r[0] - f[0] * r[2], f[0] * r[1] - f[1] * r[0]])
    th = np.tan(fov * 0.5)
    lo, hi = box[:3], box[3:]
    for py in prange(H):
        for px in range(W):
            d = f + r * ((px + 0.5) / W * 2 - 1) * th * W / H + u * (1 - (py + 0.5) / H * 2) * th
            d = d / np.sqrt((d ** 2).sum())
            t0, t1 = 0.0, 1e9
            for a in range(3):
                iv = 1.0 / (d[a] if abs(d[a]) > 1e-6 else 1e-6)
                p, q = (lo[a] - cam[a]) * iv, (hi[a] - cam[a]) * iv
                t0 = max(t0, min(p, q)); t1 = min(t1, max(p, q))
            bg = 0.035 + 0.03 * max(d[1], 0.0)
            if d[1] < 0 and -cam[1] / d[1] < 60: bg = 0.05
            c0 = c1 = c2 = 0.0; tr = 1.0
            t = t0 + 0.5 * dx
            while t < t1 and tr > 0.01:
                x = (cam[0] + d[0] * t - lo[0]) / dx - 0.5; y = (cam[1] + d[1] * t - lo[1]) / dx - 0.5; z = (cam[2] + d[2] * t - lo[2]) / dx - 0.5
                s = g3._tri(S, z, y, x); dd = g3._tri(D, z, y, x)
                den = ss(0.02, 0.45, s) * sigma + dd * 3.0
                if den > 0.01:
                    T0 = g3._tri(T, z, y, x)
                    al = 1 - np.exp(-den * dx)
                    q = g3._tri(sh, z / res, y / res, x / res)
                    gl = g3._tri(gw, z / res, y / res, x / res)      # 近くの火に照らされる分
                    li = 0.10 + 0.55 * np.exp(-q * sigma * 0.35) + 0.25 * np.exp(-q * sigma * 0.08)
                    k = dd * 3.0 / den
                    alb = 0.13 * (1 - k) + 0.34 * k
                    h = min(max((T0 - 0.17) / 0.93, 0.0), 1.0)
                    e = 26.0 * h ** 3.1 + 1.5 * h
                    c0 += tr * al * (alb * li + e + 1.6 * gl * alb)
                    c1 += tr * al * (alb * li * 0.95 + e * (0.13 + 0.62 * h) + 0.42 * gl * alb)
                    c2 += tr * al * (alb * li * 0.9 + e * (0.006 + 0.50 * h ** 3) + 0.08 * gl * alb)
                    tr *= 1 - al
                t += dx
            img[py, px, 0] = c0 + tr * bg; img[py, px, 1] = c1 + tr * bg; img[py, px, 2] = c2 + tr * bg * 1.2
    return img


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("dir"); ap.add_argument("out")
    ap.add_argument("--times", default="0.034,0.084,0.15,0.3,0.45,0.6,0.9,1.2,1.8,2.5,3.3,4.2")
    ap.add_argument("--size", type=int, default=420); ap.add_argument("--cols", type=int, default=4)
    ap.add_argument("--sigma", type=float, default=16.0)
    a = ap.parse_args()
    files = sorted(glob.glob(os.path.join(a.dir, "f*.npz")))
    ts = np.array([float(np.load(f)["t"]) for f in files])
    L = np.array([0.35, 0.85, -0.4]); L /= np.sqrt((L ** 2).sum())
    tiles = []
    for t in [float(x) for x in a.times.split(",")]:
        if t > ts[-1] + 0.2:
            continue
        z = np.load(files[int(np.abs(ts - t).argmin())])
        S, T, D = (z[k].astype(np.float32) if k in z.files else np.zeros(z["S"].shape, np.float32) for k in "STD")
        dx = float(z["dx"])
        sh = shadow(S, dx, L, 4)
        from scipy.ndimage import gaussian_filter
        gw = np.zeros_like(sh); c = np.clip((T - 0.17) / 0.93, 0, 1)[::4, ::4, ::4] ** 2 * 30
        gw[:c.shape[0], :c.shape[1], :c.shape[2]] = c
        gw = gaussian_filter(gw, 0.28 / (4 * dx)).astype(np.float32)
        im = render(S, T, D, sh, gw, z["box"].astype(np.float64), dx, 4, a.size, a.size, np.array([0, 1.7, -7.5]), np.array([0, 2.0, 0.0]), 0.75, a.sigma)
        im = im * 1.1
        im = np.clip(im * (2.51 * im + 0.03) / (im * (2.43 * im + 0.59) + 0.14), 0, 1) ** (1 / 2.2)
        tiles.append((im * 255).astype(np.uint8))
    while len(tiles) % a.cols: tiles.append(np.zeros_like(tiles[0]))
    rows = [np.concatenate(tiles[i:i + a.cols], 1) for i in range(0, len(tiles), a.cols)]
    Image.fromarray(np.concatenate(rows, 0)).save(a.out)


main()
