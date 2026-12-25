"""計算の結果（.npz の並び）を、1 つの立体の素材（.uvol）にまとめる。
  python pack.py DIR out.uvol [--n 80 80 80] [--start 0.07] [--skip 0] [--vel 20]
  python pack.py DIR out.uvol --loop 3.2 1.7 2.0 --n 128 96 48 --vel 24   継ぎ目の無い繰り返し（周期 秒、入れ替わりにかける秒、昇る速さ m/s）
コマごとに中身のある箱を切り直して同じ格子の数へ縮め、濃さと温度を 8 bit → BC4、コマの間の動きを粗い格子に入れる。
"""
import argparse
import glob
import os
import struct

import numpy as np
from numba import njit, prange
from scipy.ndimage import gaussian_filter


@njit(parallel=True, fastmath=True)
def shrink(a, lo, size, n):
    """a（格子の番号の空間）の箱 lo..lo+size を、n の格子へ面積平均で縮める（細かいときは線形でつなぐ）。順は z, y, x。"""
    o = np.zeros(n, np.float32)
    nz, ny, nx = a.shape
    sz, sy, sx = size[0] / n[0], size[1] / n[1], size[2] / n[2]
    mz, my, mx = max(1, int(np.ceil(sz * 1.5))), max(1, int(np.ceil(sy * 1.5))), max(1, int(np.ceil(sx * 1.5)))
    for k in prange(n[0]):
        for j in range(n[1]):
            for i in range(n[2]):
                s = 0.0
                for c in range(mz):
                    z = lo[0] + (k + (c + 0.5) / mz) * sz - 0.5
                    for b in range(my):
                        y = max(lo[1] + (j + (b + 0.5) / my) * sy - 0.5, 0.0)
                        for e in range(mx):
                            x = lo[2] + (i + (e + 0.5) / mx) * sx - 0.5
                            k0 = int(np.floor(z)); j0 = int(np.floor(y)); i0 = int(np.floor(x))
                            fz = z - k0; fy = y - j0; fx = x - i0
                            for q in range(8):
                                kk = k0 + (q >> 2); jj = j0 + ((q >> 1) & 1); ii = i0 + (q & 1)
                                if 0 <= kk < nz and 0 <= jj < ny and 0 <= ii < nx:
                                    s += a[kk, jj, ii] * (fz if q >> 2 else 1 - fz) * (fy if (q >> 1) & 1 else 1 - fy) * (fx if q & 1 else 1 - fx)
                o[k, j, i] = s / (mz * my * mx)
    return o


@njit(parallel=True)
def bc4(a):
    """uint8 [z, y, x]（y と x は 4 の倍数）→ BC4_UNORM。スライスごと。戻りは [z, y/4, x/4, 8]。"""
    nz, ny, nx = a.shape
    o = np.zeros((nz, ny // 4, nx // 4, 8), np.uint8)
    for k in prange(nz):
        for j in range(ny // 4):
            for i in range(nx // 4):
                lo = 255; hi = 0
                for b in range(4):
                    for c in range(4):
                        v = a[k, j * 4 + b, i * 4 + c]
                        lo = min(lo, v); hi = max(hi, v)
                if hi == lo:
                    o[k, j, i, 0] = hi; o[k, j, i, 1] = lo
                    continue
                # 端を少しだけ内側へ寄せた候補も試し、誤差の小さい方を取る
                best = 1 << 30; br0 = hi; br1 = lo; bits = np.uint64(0)
                for ins in range(3):
                    r0 = int(hi) - ins * (int(hi) - int(lo)) // 32; r1 = int(lo) + ins * (int(hi) - int(lo)) // 32
                    if r0 <= r1:
                        continue
                    err = 0; bb = np.uint64(0)
                    for b in range(4):
                        for c in range(4):
                            v = int(a[k, j * 4 + b, i * 4 + c])
                            t = min(max((r0 - v) * 7 / (r0 - r1), 0.0), 7.0)
                            s = int(t + 0.5)                      # 0 = r0 .. 7 = r1
                            d = v - (r0 * (7 - s) + r1 * s) / 7
                            err += int(d * d * 16)
                            idx = 0 if s == 0 else 1 if s == 7 else s + 1
                            bb |= np.uint64(idx) << np.uint64(3 * (b * 4 + c))
                    if err < best:
                        best = err; br0 = r0; br1 = r1; bits = bb
                o[k, j, i, 0] = br0; o[k, j, i, 1] = br1
                for q in range(6):
                    o[k, j, i, 2 + q] = (bits >> np.uint64(8 * q)) & np.uint64(255)
    return o


def frames(src):
    return sorted(glob.glob(os.path.join(src, "f*.npz")))


def load(f, n, nv, th, tmax, fix=None):
    """1 コマ → (時刻, 箱 lo hi [x y z] m, 濃さ u8, 温度 u8, 動き m [3, z, y, x], 近くの火 [z, y, x])。動きは前のコマのどこから来たか。"""
    d = np.load(f) if isinstance(f, str) else f
    S, T = d["S"].astype(np.float32), d["T"].astype(np.float32)
    dx, box = float(d["dx"]), d["box"].astype(np.float64)
    m = S > th
    lo, hi = np.zeros(3), np.array(S.shape, float)
    for ax in range(3):
        i = np.nonzero(m.any(axis=tuple(a for a in range(3) if a != ax)))[0]
        if len(i):
            lo[ax], hi[ax] = i[0] - 1.5, i[-1] + 2.5
    if fix is not None:
        lo, hi = fix
    lo[1] = 0.0
    size = hi - lo
    # 端の 1 つは必ず 0 にして、箱の外へ続けて読んでも切り口が出ないようにする（床の側は除く）
    s = shrink(S, lo, size, n); t = shrink(T, lo, size, n)
    aged = "V" in d                                       # T が年齢（plume.py）のときは、縁も値を残す
    for a in (s,) if aged else (s, t):
        a[0] = a[-1] = 0; a[:, -1] = 0; a[:, :, 0] = a[:, :, -1] = 0
    # 動きは煙のある所の値だけで平均する（外の 0 に引っぱられない）
    w = np.clip(S, 0.0, 1.0) + 1e-3
    ws = shrink(w, lo, size, nv)
    disp = np.stack([shrink(d["disp"][c].astype(np.float32) * w, lo, size, nv) / np.maximum(ws, 1e-6) for c in range(3)])
    disp[:, ws < 2e-4] = 0
    # 近くの火の明るさ（温度の高い所を 0.3 m ほどぼかす）。煙が内側から照らされる分
    hot = np.clip((T - 0.17) / 0.93, 0, 1) ** 2 * np.clip(S * 3, 0, 1)
    glow = shrink(gaussian_filter(hot, 0.30 / dx, truncate=2.5), lo, size, nv)
    if aged:                                              # 近くの火の欄に、空の見え方（影の側の暗さ）を入れる
        glow = shrink(d["V"].astype(np.float32), lo, size, nv)
    b0 = box[:3] + lo[::-1] * dx
    b1 = box[:3] + hi[::-1] * dx
    q = lambda a, mx: np.clip(np.rint(a / mx * 255), 0, 255).astype(np.uint8)
    return float(d["t"]), b0, b1, q(s, 1.0), q(t, tmax), disp, glow


def loop_frames(src, L, W, rise, th, life=8.0):
    """計算の L 秒ぶんを、継ぎ目の無い繰り返しにする。戻りは (コマの並び, 全コマ共通の箱)。
    始まりの W 秒は、「L 秒後の続き」（古い気体）の下から「始まりの気体」が昇って入れ替わる。境目は気体と同じ速さで昇るので、混ざる所が見えにくい。"""
    fs = [dict(np.load(f)) for f in frames(src)]
    k = int(round(L / float(fs[1]["t"] - fs[0]["t"])))
    out = []
    for i in range(k + 1):
        t = i * L / k
        a = fs[i] if i < k else fs[k]
        if i < k and t < W and i + k < len(fs):
            y = ((np.arange(a["S"].shape[1]) + 0.5) * float(a["dx"]))[None, :, None]
            H = a["S"].shape[1] * float(a["dx"])
            s = t / W
            front = -0.35 + (H + 0.7) * (0.55 * s + 0.45 * s * s) if rise <= 0 else -0.35 + rise * t * (1 + 0.25 * t)
            x = np.clip((front - y) / 0.7 + 0.5, 0, 1); x = x * x * (3 - 2 * x)
            if t > W - 0.3:
                x = np.maximum(x, 1 - (W - t) / 0.3)
            b = fs[i + k]
            if "V" in a:                                    # 年齢があるときは、始まりより後に口を出た煙（若い方）から入れ替える。境目が煙と一緒に流れる
                sa, sb = a["S"].astype(np.float32) + 1e-3, b["S"].astype(np.float32) + 1e-3
                age = (sa * a["T"] + sb * b["T"]) / (sa + sb) * life
                x = np.clip((-0.35 + t + (life + 0.7 - W) * s * s - age) / 0.7 + 0.5, 0, 1); x = x * x * (3 - 2 * x)
                wa, wb = sa * x, sb * (1 - x)
                a, b = dict(a, T=(wa * a["T"] + wb * b["T"]) / np.maximum(wa + wb, 1e-6), V=a["V"] * x + b["V"] * (1 - x)), dict(b)
                b["T"] = a["T"]
            a = dict(a, S=a["S"] * x + b["S"] * (1 - x), T=a["T"] * x + b["T"] * (1 - x), disp=a["disp"] * x[None] + b["disp"] * (1 - x[None]))
        out.append(dict(a, t=t))
    m = np.max([o["S"] for o in out], axis=0) > th
    lo, hi = np.zeros(3), np.array(m.shape, float)
    for ax in range(3):
        i = np.nonzero(m.any(axis=tuple(a for a in range(3) if a != ax)))[0]
        lo[ax], hi[ax] = max(i[0] - 1.5, 0), min(i[-1] + 2.5, m.shape[ax])
    lo[1] = 0
    return out, (lo, hi)


MAGIC = b"UVOL"
HEAD = "<4sIIIIIIIIfff"   # 印, 版, コマ数, 格子 x y z, 動きの格子 x y z, 終わりの時刻 s, 濃さ 1.0 の値, 温度 1.0 の値
FRAME = "<f3f3ff"         # 時刻 s, 箱の角 lo xyz m, hi xyz m, 動きの 1.0 が表す長さ m


def write_uvol(path, items, n, nv, tmax):
    """.uvol（仮の書式。土台の書式が決まったらここだけ直す）:
      頭（HEAD）→ コマの表（FRAME × コマ数）→ 全コマの濃さ BC4 → 全コマの温度 BC4 → 全コマの動き RGBA8_SNORM。
      BC4 はコマごとに z スライスの順、スライスは 4x4 の塊が行優先。動きは [z][y][x]、xyz = 「前のコマのどこから来たか」（m、表の長さで割った値）、w = 近くの火の明るさ 0..1。
      コマ i と i+1 の間（f = 0..1）は、d = コマ i+1 の動き(p) として、A = コマ i を p + f*d で、B = コマ i+1 を p - (1-f)*d で読み、f で混ぜる。"""
    with open(path, "wb") as fp:
        fp.write(struct.pack(HEAD, MAGIC, 1, len(items), n[2], n[1], n[0], nv[2], nv[1], nv[0], items[-1][0], 1.0, tmax))
        rng = [max(float(np.abs(it[5]).max()), 1e-4) for it in items]
        for it, r in zip(items, rng):
            fp.write(struct.pack(FRAME, it[0], *it[1], *it[2], r))
        for c in (3, 4):
            for it in items:
                fp.write(bc4(it[c]).tobytes())
        for it, r in zip(items, rng):
            q = np.zeros(nv + (4,), np.int8)
            q[..., :3] = np.rint(np.clip(np.moveaxis(it[5], 0, -1) / r, -1, 1) * 127)
            q[..., 3] = np.rint(np.clip(it[6], 0, 1) * 127)
            fp.write(q.tobytes())


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("src"); ap.add_argument("out")
    ap.add_argument("--n", type=int, nargs=3, default=(80, 80, 80), help="x y z（4 の倍数）")
    ap.add_argument("--vel", type=int, default=20)
    ap.add_argument("--first", type=int, default=0)
    ap.add_argument("--last", type=float, default=0.004, help="中身がこの割合より少なくなったコマで終わる")
    ap.add_argument("--until", type=float, default=99.0)
    ap.add_argument("--loop", type=float, nargs=3, default=None)
    ap.add_argument("--age", type=float, default=0.0, help="T が年齢のとき、1.0 が表す秒（plume.py の life）")
    a = ap.parse_args()
    n, nv, tmax = (a.n[2], a.n[1], a.n[0]), (a.vel,) * 3, 1.0 if a.age else 1.25
    if a.loop:
        m = max(a.n)
        nv = tuple(max(8, int(round(a.vel * c / m))) for c in n)
        fs, fix = loop_frames(a.src, *a.loop, 0.04, a.age or 8.0)
        items = [load(f, n, nv, 0.02, tmax, fix) for f in fs]
        print("box", np.round(items[0][1], 2), np.round(items[0][2], 2), "cell m", np.round((items[0][2] - items[0][1]) / np.array(a.n), 3))
        write_uvol(a.out, items, n, nv, tmax)
        print(f"{len(items)} コマ, {os.path.getsize(a.out) / 1e6:.1f} MB")
        raise SystemExit
    items, t0 = [], None
    for f in frames(a.src)[a.first:]:
        it = load(f, n, nv, 0.02, tmax)
        t0 = it[0] if t0 is None else t0
        it = (it[0] - t0,) + it[1:]          # 飛ばしたぶんを詰めて、最初のコマを 0 秒にする
        items.append(it)
        print(f"{it[0]:.3f} box={np.round(it[1], 2)} {np.round(it[2], 2)} fill={np.mean(it[3] > 4):.2f} Tmax={it[4].max()} |disp|={np.abs(it[5]).max():.2f}", flush=True)
    while len(items) > 2 and (items[-2][0] > a.until or np.mean(items[-2][3] > 8) < a.last):
        items.pop()
    write_uvol(a.out, items, n, nv, tmax)
    print(f"{len(items)} コマ, {os.path.getsize(a.out) / 1e6:.1f} MB")
