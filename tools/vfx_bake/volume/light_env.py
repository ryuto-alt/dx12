"""繰り返しの .uvol から、炎の量に合わせた灯りの envelope を作る（.uvfx の lights[].envelope に貼る）。
  python light_env.py fire_wall.uvol [--split 0.3] [--points 16] [--depth 0.28]
近くの火の明るさ（動きの格子の w）を、x が split より左と右で足し合わせ、平均との差を depth（最大の振れ幅）にそろえる。始まりと終わりは同じ値。
"""
import argparse
import struct

import numpy as np

if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("uvol"); ap.add_argument("--split", type=float, default=0.3); ap.add_argument("--points", type=int, default=16); ap.add_argument("--depth", type=float, default=0.28)
    a = ap.parse_args()
    b = open(a.uvol, "rb").read()
    h = struct.unpack_from("<4sIIIIIIIIfff", b, 0)
    n, res, nv, end = h[2], h[3:6], h[6:9], h[9]
    fr = [struct.unpack_from("<f3f3ff", b, 48 + 32 * i) for i in range(n)]
    off = 48 + 32 * n + n * (res[0] * res[1] * res[2])      # BC4 2 枚 = 1 格子 1 byte
    v = np.frombuffer(b, np.int8, n * nv[0] * nv[1] * nv[2] * 4, off).reshape(n, nv[2], nv[1], nv[0], 4)[..., 3].astype(float) / 127
    lo, hi = fr[0][1], fr[0][4]
    x = lo + (np.arange(nv[0]) + 0.5) / nv[0] * (hi - lo)
    t = np.array([f[0] for f in fr]) / end
    for name, m in (("left", x < a.split), ("right", x >= a.split)):
        s = v[..., m].sum(axis=(1, 2, 3)); s[-1] = s[0]
        p = np.linspace(0, 1, a.points); q = np.interp(p, t, s); q[-1] = q[0]
        q = q / q.mean() - 1; q *= a.depth / np.abs(q).max()
        print(name, "raw±%.2f" % (np.abs(s / s.mean() - 1).max()), "[" + ", ".join(f"[{u:.3f}, {1 + w:.2f}]" for u, w in zip(p, q)) + "]")
