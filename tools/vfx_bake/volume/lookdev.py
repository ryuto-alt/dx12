"""FxBlastFire.hlsl の色と光を、エンジンを使わずに確かめる（調整用）。pack.py と同じ縮小とコマの間のつなぎを使う。
  python lookdev.py DIR out.png --times 0.1,0.3 [--w 960 --h 540] [--set p0x=14 ...]
"""
import argparse
import os

import numpy as np
from numba import njit, prange
from PIL import Image

import gas3d as g3
import pack

P = dict(sigma=26.0, det=0.40, nf=0.7, edge=0.26, t0=0.16, t1=1.08, gain=1.0, red=1.0, near=1.6, amb=3.0, alb=0.075, key=1.9, ember=0.8, steps=64, warp=0.10, f1=2.0, tn=0.2, jw=0.5)


@njit(inline="always", fastmath=True)
def tri0(a, z, y, x):   # 外は 0
    if z < 0 or y < 0 or x < 0 or z >= 1 or y >= 1 or x >= 1:
        return 0.0
    return g3._tri(a, z * a.shape[0] - 0.5, y * a.shape[1] - 0.5, x * a.shape[2] - 0.5)


@njit(inline="always", fastmath=True)
def tile(a, z, y, x):
    n = a.shape[0]
    z = (z % 1.0) * n; y = (y % 1.0) * n; x = (x % 1.0) * n
    k = int(z); j = int(y); i = int(x); fz = z - k; fy = y - j; fx = x - i
    s = 0.0
    for q in range(8):
        s += a[(k + (q >> 2)) % n, (j + ((q >> 1) & 1)) % n, (i + (q & 1)) % n] * (fz if q >> 2 else 1 - fz) * (fy if (q >> 1) & 1 else 1 - fy) * (fx if q & 1 else 1 - fx)
    return s


@njit(inline="always", fastmath=True)
def ss(a, b, x):
    t = min(max((x - a) / (b - a), 0.0), 1.0)
    return t * t * (3 - 2 * t)


@njit(inline="always", fastmath=True)
def vol(A, B, f, px, py, pz):
    """A, B = (濃さ, 温度, 箱 lo, 箱 hi, 動き, 近くの火)"""
    lo, hi = B[2], B[3]
    ux = (px - lo[0]) / (hi[0] - lo[0]); uy = (py - lo[1]) / (hi[1] - lo[1]); uz = (pz - lo[2]) / (hi[2] - lo[2])
    m = B[4]
    cz = min(max(uz, 0.0), 0.9999); cy = min(max(uy, 0.0), 0.9999); cx = min(max(ux, 0.0), 0.9999)
    dx = tri0(m[0], cz, cy, cx); dy = tri0(m[1], cz, cy, cx); dz = tri0(m[2], cz, cy, cx)
    g = 1 - f
    bx = (px - g * dx - lo[0]) / (hi[0] - lo[0]); by = (py - g * dy - lo[1]) / (hi[1] - lo[1]); bz = (pz - g * dz - lo[2]) / (hi[2] - lo[2])
    l2, h2 = A[2], A[3]
    ax = (px + f * dx - l2[0]) / (h2[0] - l2[0]); ay = (py + f * dy - l2[1]) / (h2[1] - l2[1]); az = (pz + f * dz - l2[2]) / (h2[2] - l2[2])
    by = max(by, 0.5 / B[0].shape[1]); ay = max(ay, 0.5 / A[0].shape[1])
    return (tri0(A[0], az, ay, ax) * g + tri0(B[0], bz, by, bx) * f, tri0(A[1], az, ay, ax) * g + tri0(B[1], bz, by, bx) * f,
            tri0(A[5], az, ay, ax) * g + tri0(B[5], bz, by, bx) * f)


@njit(inline="always", fastmath=True)
def field(A, B, f, N0, N1, x, y, z, nf, ext, warp, f1, det, edge):
    """細かい渦で読む場所を曲げ、模様で縁を割った濃さ 0..1 と、温度ほか"""
    qx = x * nf + 0.3; qy = (y - 0.3 * ext) * nf + 0.1; qz = z * nf + 0.7
    n0 = tile(N0, qz, qy, qx); n1 = tile(N1, qy * f1, qx * f1, qz * f1)
    wa = warp * ext * 0.29
    wx = wa * (n0 + 0.30 * n1); wy = wa * (tile(N0, qx + 0.37, qz, qy) + 0.30 * tile(N1, qz * f1 + 0.2, qy * f1, qx * f1)); wz = wa * (tile(N0, qy, qx + 0.71, qz) + 0.30 * tile(N1, qx * f1, qz * f1 + 0.6, qy * f1))
    s0, T0, gl = vol(A, B, f, x + wx, max(y + wy, 0.0), z + wz)
    n = 0.60 * n0 + 0.34 * n1
    s = s0 + det * n * ss(0.0, 0.25, s0) * (1 - 0.6 * ss(0.5, 1.0, s0))
    return (ss(0.025, 0.025 + edge, s) if s0 > 0.004 else 0.0), T0, gl, s0, n0, n, wx, wy, wz


@njit(parallel=True, fastmath=True)
def render(A, B, f, N0, N1, W, H, cam, tgt, fov, P):
    sigma, det, nf0, edge, t0_, t1_, gain, red, near, ambk, albk, keyk, ember, steps, warp, f1, tn, jw = P
    img = np.zeros((H, W, 3), np.float32)
    fw = tgt - cam; fw /= np.sqrt((fw ** 2).sum())
    r = np.array([fw[2], 0.0, -fw[0]]); r /= np.sqrt((r ** 2).sum())
    u = np.array([fw[1] * r[2] - fw[2] * r[1], fw[2] * r[0] - fw[0] * r[2], fw[0] * r[1] - fw[1] * r[0]])
    th = np.tan(fov * 0.5)
    lo = np.minimum(A[2], B[2]); hi = np.maximum(A[3], B[3])
    ext = max(hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2])
    fine = ext / 62.0
    nf = nf0 * 3.4 / max(ext, 0.5)
    for py in prange(H):
        for px in range(W):
            d = fw + r * ((px + 0.5) / W * 2 - 1) * th * W / H + u * (1 - (py + 0.5) / H * 2) * th
            d = d / np.sqrt((d ** 2).sum())
            ta, tb = 0.0, 1e9
            for a in range(3):
                iv = 1.0 / (d[a] if abs(d[a]) > 1e-6 else 1e-6)
                p, q = (lo[a] - cam[a]) * iv, (hi[a] - cam[a]) * iv
                ta = max(ta, min(p, q)); tb = min(tb, max(p, q))
            c0 = c1 = c2 = 0.0; tr = 1.0
            jit = (((px & 1) * 2 + (py & 1) * 3 - (px & 1) * (py & 1) * 4) + 0.5) * 0.25
            t = ta + fine * 1.7 * (0.5 + (jit - 0.5) * jw); tl = ta; dl = 0.0; e0 = e1 = e2 = 0.0; bis = 0; inside = False; th0 = ta
            for k in range(int(steps)):
                if t >= tb or tr < 0.012:
                    break
                x = cam[0] + d[0] * t; y = cam[1] + d[1] * t; z = cam[2] + d[2] * t
                den, T0, gl, s0, n0, n, wx, wy, wz = field(A, B, f, N0, N1, x, y, z, nf, ext, warp, f1, det, edge)
                if not inside:
                    # 表面を探す。当たったら二分して、表面の位置を歩幅より細かく決める（歩幅のばらつきが砂の粒に見えるのを防ぐ）
                    if bis > 0:
                        if den > 0.02: th0 = t
                        else: tl = t
                        bis -= 1
                    elif den > 0.02:
                        th0 = t; bis = 4
                    else:
                        tl = t; t += max(fine * (1.7 if s0 < 0.004 else 0.8), (tb - t) / (steps - k) * 0.5)
                        continue
                    if bis > 0:
                        t = 0.5 * (tl + th0)
                        continue
                    t = th0; inside = True; dl = -1.0
                    x = cam[0] + d[0] * t; y = cam[1] + d[1] * t; z = cam[2] + d[2] * t
                    den, T0, gl, s0, n0, n, wx, wy, wz = field(A, B, f, N0, N1, x, y, z, nf, ext, warp, f1, det, edge)
                g0 = g1 = g2 = 0.0
                if den > 0.002:
                    T0 *= 1 + tn * n0
                    h = min(max((T0 - t0_) / (t1_ - t0_), 0.0), 1.0)
                    e = gain * (1.5 * h * red + 26.0 * h ** 3.1)
                    # もこもこの 1 つずつの陰影: 曲げた位置のまま、光の方・上・下へ少し進んだ所の濃さで、面の向きを知る
                    xw = x + wx; yw = max(y + wy, 0.0); zw = z + wz; r1 = 0.035 * ext
                    su = vol(A, B, f, xw, yw + r1, zw)[0]; sf = vol(A, B, f, x, y + 4.0 * r1, z)[0]
                    sk = vol(A, B, f, xw - 0.55 * r1, yw + 0.55 * r1, zw - 0.62 * r1)[0]
                    sd = vol(A, B, f, xw, max(yw - r1, 0.0), zw)[0]
                    crev = 0.55 + 0.9 * min(max(0.5 - n, 0.0), 1.0)
                    sky = (0.75 * np.exp(-5.0 * su) + 0.25 * np.exp(-1.6 * sf)) * crev
                    ky = keyk * np.exp(-5.5 * sk) * crev
                    em = ember * np.exp(-4.0 * sd) * np.exp(-max(y, 0.0) * 0.42) * crev
                    a_ = albk * (0.82 + 0.7 * n)
                    gg = gl * near * 26.0
                    g0 = e + a_ * (0.10 * ambk * (0.55 * sky + 1.5 * ky + 0.02) + gg + 1.1 * em)
                    g1 = e * (0.07 + 0.56 * h) + a_ * (0.12 * ambk * (0.55 * sky + 1.4 * ky + 0.02) + gg * 0.27 + 0.17 * em)
                    g2 = e * (0.004 + 0.50 * h ** 3) + a_ * (0.17 * ambk * (0.55 * sky + 1.2 * ky + 0.02) + gg * 0.035 + 0.02 * em)
                if dl >= 0.0:   # 区間の両端の平均で積む
                    w1 = den / max(den + dl, 1e-5); w0 = 1 - w1
                    al = 1 - np.exp(-0.5 * (den + dl) * sigma * (t - tl))
                    c0 += tr * al * (e0 * w0 + g0 * w1); c1 += tr * al * (e1 * w0 + g1 * w1); c2 += tr * al * (e2 * w0 + g2 * w1)
                    tr *= 1 - al
                e0 = g0; e1 = g1; e2 = g2; tl = t
                if dl >= 0.0 and den < 0.002 and dl < 0.002:   # 外へ出た
                    inside = False; dl = 0.0; t += fine
                    continue
                dl = den
                t += max(min(max(0.40 / (max(den, 0.02) * sigma), fine * 0.30), fine), (tb - t) / (steps - k) * 0.5)
            b = 0.012 if d[1] < 0 else 0.006 + 0.01 * d[1]
            img[py, px, 0] = c0 + tr * b * 0.7; img[py, px, 1] = c1 + tr * b; img[py, px, 2] = c2 + tr * b * 1.7
    return img


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("dir"); ap.add_argument("out"); ap.add_argument("--times", default="0.1,0.3")
    ap.add_argument("--w", type=int, default=960); ap.add_argument("--h", type=int, default=540); ap.add_argument("--cols", type=int, default=3)
    ap.add_argument("--n", type=int, nargs=3, default=(80, 80, 80)); ap.add_argument("--set", nargs="*", default=[])
    ap.add_argument("--seq", type=float, default=0, help="0 秒からこの秒まで 1/60 秒ごとに、out をフォルダーとして連番で書く")
    ap.add_argument("--dist", type=float, default=9.0)
    a = ap.parse_args()
    p = dict(P); p.update({k: float(v) for k, v in (x.split("=") for x in a.set)})
    n, nv = (a.n[2], a.n[1], a.n[0]), (20, 20, 20)
    fs = pack.frames(a.dir); ts = np.array([float(np.load(f)["t"]) for f in fs])
    cache = {}
    def get(i):
        if i not in cache:
            it = pack.load(fs[i], n, nv, 0.02, 1.25)
            cache[i] = (it[3] / np.float32(255), it[4].astype(np.float32) / np.float32(255) * np.float32(1.25), it[1], it[2], it[5].astype(np.float32), it[6].astype(np.float32))
        return cache[i]
    v0 = g3.noise_tile(5, 64, 4, 24, -1.6)[..., 0] * 0.16; v1 = g3.noise_tile(6, 64, 5, 26, -1.2)[..., 0] * 0.16
    tiles = []
    from scipy.ndimage import gaussian_filter
    if a.seq > 0:
        os.makedirs(a.out, exist_ok=True)
    for no, t in enumerate(np.arange(0, a.seq, 1 / 60) if a.seq > 0 else [float(x) for x in a.times.split(",")]):
        i = int(np.clip(np.searchsorted(ts, t, "right") - 1, 0, len(ts) - 2)); f = float(np.clip((t - ts[i]) / (ts[i + 1] - ts[i]), 0, 1))
        q = dict(p); k = float(np.clip((t - 0.2) / 0.8, 0, 1)); k = k * k * (3 - 2 * k)
        q['t0'] *= 1 - 0.68 * k; q['t1'] = q['t0'] + (p['t1'] * (1 - 0.62 * k) - q['t0']) / (1 - 0.25 * k)
        q['ember'] *= float(np.clip((t - 0.25) / 0.5, 0, 1) * np.exp(-max(t - 0.9, 0) / 1.3))
        im = render(get(i), get(i + 1), f, v0, v1, a.w // 2, a.h // 2, np.array([0, 1.7, -a.dist]), np.array([0, 2.0, 0.0]), 0.785, tuple(q[c] for c in P))
        lo = np.clip(im.mean(-1) * 0.8, 0, 1) ** (1 / 2.2); ck = (lo[:-1, :-1] - lo[1:, :-1] - lo[:-1, 1:] + lo[1:, 1:]) * 0.25; ck = 100 * float(ck[lo[:-1, :-1] > 0.45].std()) if (lo > 0.45).any() else 0.0
        # エンジンと同じく、半分の解像度で描いて線形で 2 倍にする
        im = np.stack([np.asarray(Image.fromarray(im[..., c]).resize((a.w, a.h), Image.BILINEAR)) for c in range(3)], -1)
        im = np.clip(im * (2.51 * im + 0.03) / (im * (2.43 * im + 0.59) + 0.14), 0, 1) ** (1 / 2.2)
        lum = im.mean(-1); m = im[..., 0] > 0.18; hi = lum > 0.45
        if a.seq == 0 and m.any():
            ys, xs = np.nonzero(m); pm = 2 * a.dist * np.tan(0.3925) / a.h
            hp = lum - gaussian_filter(lum, 1.2 * a.h / 540)
            print(f"t={t:.2f} 幅 {(np.percentile(xs, 99.5) - np.percentile(xs, 0.5)) * pm:.2f} m 高さ {(np.percentile(ys, 99.5) - np.percentile(ys, 0.5)) * pm:.2f} m 同じ広さの円 {2 * np.sqrt(m.sum() / np.pi) * pm:.2f} m 細部 {100 * hp[hi].std() if hi.any() else 0:.2f} 市松 {ck:.2f}", flush=True)
        if a.seq > 0:
            Image.fromarray((im * 255).astype(np.uint8)).save(os.path.join(a.out, f"{no:04d}.png"))
            continue
        tiles.append((im * 255).astype(np.uint8))
    if a.seq > 0:
        return
    while len(tiles) % a.cols: tiles.append(np.zeros_like(tiles[0]))
    Image.fromarray(np.concatenate([np.concatenate(tiles[i:i + a.cols], 1) for i in range(0, len(tiles), a.cols)], 0)).save(a.out)


main()
