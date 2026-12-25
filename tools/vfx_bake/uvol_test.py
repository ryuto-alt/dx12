"""試験用の焼いた立体（.uvol）を作る。右へ流れながら膨らむ火の玉。書式の最小の例も兼ねる（docs/VFX_LAYERS.md「焼いた立体」）。
  python tools/vfx_bake/uvol_test.py out.uvol [--n 32] [--frames 12]
"""
import argparse
import struct

import numpy as np


def bc4(a):
    """uint8 [z, y, x]（y と x は 4 の倍数）→ BC4_UNORM。塊の最大と最小を両端にした 8 段。"""
    nz, ny, nx = a.shape
    b = a.reshape(nz, ny // 4, 4, nx // 4, 4).transpose(0, 1, 3, 2, 4).reshape(-1, 16).astype(np.int64)
    hi, lo = b.max(1), b.min(1)
    s = np.rint((hi[:, None] - b) * 7 / np.maximum(hi - lo, 1)[:, None]).astype(np.uint64)   # 0 = hi .. 7 = lo
    idx = np.where(s == 0, 0, np.where(s == 7, 1, s + 1)).astype(np.uint64)
    idx[hi == lo] = 0
    bits = np.zeros(len(b), np.uint64)
    for k in range(16):
        bits |= idx[:, k] << np.uint64(3 * k)
    return (hi.astype(np.uint64) | lo.astype(np.uint64) << np.uint64(8) | bits << np.uint64(16)).astype("<u8").tobytes()


def grid(n, lo, hi):
    ax = [lo[i] + (np.arange(n) + 0.5) / n * (hi[i] - lo[i]) for i in range(3)]
    z, y, x = np.meshgrid(ax[2], ax[1], ax[0], indexing="ij")
    return x, y, z


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("out")
    ap.add_argument("--n", type=int, default=32, help="格子（4 の倍数）")
    ap.add_argument("--frames", type=int, default=12)
    a = ap.parse_args()
    nv, table, dens, temp, move = 8, b"", b"", b"", b""
    state = lambda i: (0.08 * i, 0.12 * i, 0.5 + 0.05 * i)      # 時刻, 中心の x, 半径
    for i in range(a.frames):
        t, cx, r = state(i)
        _, px, pr = state(max(i - 1, 0))
        lo, hi = (cx - r * 1.1, 0.0, -r * 1.1), (cx + r * 1.1, r * 2.2, r * 1.1)
        x, y, z = grid(a.n, lo, hi)
        d = np.sqrt((x - cx) ** 2 + (y - r) ** 2 + (z) ** 2) / r
        s = np.clip((1.0 - d) * 4.0, 0, 1)
        heat = np.clip(1.0 - d, 0, 1) * (1.0 - i / a.frames)
        for v in (s, heat):
            v[0] = v[-1] = 0; v[:, -1] = 0; v[:, :, 0] = v[:, :, -1] = 0
        x, y, z = grid(nv, lo, hi)                              # 前のコマの同じ所 = 中心からの向きを保って縮めた位置
        disp = np.stack([(px + (x - cx) * pr / r) - x, (pr + (y - r) * pr / r) - y, z * pr / r - z], -1)
        rng = max(float(np.abs(disp).max()), 1e-4)
        glow = np.clip(1.2 - np.sqrt((x - cx) ** 2 + (y - r) ** 2 + z ** 2) / r, 0, 1) * (1.0 - i / a.frames)
        table += struct.pack("<8f", t, *lo, *hi, rng)
        dens += bc4(np.rint(s * 255).astype(np.uint8)); temp += bc4(np.rint(heat * 255).astype(np.uint8))
        move += np.rint(np.concatenate([disp / rng, glow[..., None]], -1) * 127).astype(np.int8).tobytes()
    with open(a.out, "wb") as f:
        f.write(struct.pack("<4s8I3f", b"UVOL", 1, a.frames, a.n, a.n, a.n, nv, nv, nv, state(a.frames - 1)[0], 1.0, 1.0))
        f.write(table + dens + temp + move)


if __name__ == "__main__":
    main()
