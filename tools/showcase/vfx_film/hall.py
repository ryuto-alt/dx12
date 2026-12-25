"""夜の廃鋳造所のセットを作る: hall.glb（建物）/ floor.glb（床）/ props.glb（るつぼ・鎖・瓦礫）。film.py から呼ぶ。"""
from pathlib import Path
import numpy as np
from geo import Mesh, rot, align

Z0, Z1 = -9.0, 38.0            # 奥行き
W = 10.5                       # 壁の内側まで
COLX, BAY = 6.4, 6.0           # 柱の列と間隔
COLZ = np.arange(-6.0, 37.0, BAY)
EAVE, RIDGE = 10.4, 13.2       # 小屋組みの下端と棟
WATER = -0.004                 # 水面の高さ
GLASS = ("glass", "glass2", "glass3")
TILE = {"steel": 2.2, "steel2": 1.7, "rust": 1.6, "brick": 2.6, "sheet": 2.4, "concrete": 2.6, "plate": 1.2, "floor": 3.2, "rubble": 1.4, "dark": 1.0, "chain": 0.6, "rail": 1.0}


def noise(seed, x, z, scale, octaves=4):
    """格子の値ノイズ（0..1 くらい）"""
    out, amp, tot = 0, 1.0, 0
    for o in range(octaves):
        g = np.random.default_rng(seed + o * 31).random((128, 128))
        u, v = x / scale * 2 ** o + 37.3, z / scale * 2 ** o + 51.7
        i, j = np.floor(u).astype(int), np.floor(v).astype(int); fu, fv = u - i, v - j
        fu, fv = fu * fu * (3 - 2 * fu), fv * fv * (3 - 2 * fv)
        a = lambda p, q: g[(i + p) % 128, (j + q) % 128]
        out = out + amp * ((a(0, 0) * (1 - fu) + a(1, 0) * fu) * (1 - fv) + (a(0, 1) * (1 - fu) + a(1, 1) * fu) * fv); tot += amp; amp *= 0.5
    return out / tot


POOLS = ((-0.6, 6.8, 3.4, 3.4), (-2.2, 9.6, 2.6, 1.9), (0.5, 13.2, 3.6, 3.0), (0.0, 18.2, 2.9, 2.6), (1.0, 1.4, 1.9, 2.0))


def broken(rng, a, b, ox, oy):
    """割れて抜けたガラス: まばらに散らさず、かたまりで抜く"""
    return noise(41, np.array(a * 0.55 + ox), np.array(b * 0.55 + oy), 1.0, 2) > 0.66


def floor_h(x, z):
    # 水たまりは大きく不規則に: 低い周波数のノイズを、別のノイズで曲げた座標で引く
    wx, wz = (noise(5, x, z, 2.6, 2) - 0.5) * 2.4, (noise(6, x, z, 2.6, 2) - 0.5) * 2.4
    h = (noise(11, x + wx, z + wz, 5.6, 2) - 0.47) * 0.16 + 0.05 * np.clip((np.abs(x) - 5.0) / 4.0, 0, 1)
    # 見せ場の足もとは、とぎれない水たまりにする (x, z, 半径 x, 半径 z)
    edge = (noise(9, x, z, 2.2, 3) - 0.5) * 1.3
    for cx, cz, rx, rz in POOLS:
        d = np.hypot((x + wx * 0.5 - cx) / rx, (z + wz * 0.5 - cz) / rz)
        h = np.minimum(h, 0.10 * (d - 1.0 + edge * np.clip(d * 1.6 - 0.5, 0, 1)))
    h = h + 0.004
    fine = (noise(77, x, z, 0.35, 2) - 0.5) * 0.004          # ざらつきは乾いた所だけ（水際をまだらにしない）
    return np.where(h > 0, 0.014 * np.tanh(h / 0.03) + fine * np.clip(h / 0.03, 0, 1), 0.045 * np.tanh(h / 0.045)) - 0.001


def build_floor(path):
    m = Mesh(TILE)
    xs, zs = np.arange(-W - 0.3, W + 0.31, 0.12), np.arange(Z0 - 0.3, Z1 + 0.31, 0.12)
    X, Z = np.meshgrid(xs, zs, indexing="ij"); H = floor_h(X, Z)
    gx, gz = np.gradient(H, 0.12)
    N = np.stack([-gx, np.ones_like(H), -gz], -1); N /= np.linalg.norm(N, axis=-1, keepdims=True)
    a, b = X.shape; i, j = np.meshgrid(np.arange(a - 1), np.arange(b - 1), indexing="ij"); k = (i * b + j).ravel()
    m.add("floor", np.stack([X, H, Z], -1).reshape(-1, 3), N.reshape(-1, 3), np.stack([X, Z], -1).reshape(-1, 2), np.concatenate([np.stack([k, k + 1, k + b], 1), np.stack([k + 1, k + b + 1, k + b], 1)]))
    m.write(path)
    print("床", m.tris(), "三角形、水の割合", round(float((H[(np.abs(X) < 5)] < WATER).mean()), 2))


def ibeam(m, mat, a, b, w, h, t=0.022, up=(0, 1, 0), bevel=0.006):
    """a から b への H 形鋼。h = 背（up の向き）、w = フランジの幅"""
    a, b, up = np.asarray(a, float), np.asarray(b, float), np.asarray(up, float)
    d = b - a; L = np.linalg.norm(d); d /= L; s = np.cross(up, d); s /= np.linalg.norm(s); u = np.cross(d, s)
    R = np.stack([s, d, u], 1); c = (a + b) / 2                # ローカル: x = 幅, y = 長さ, z = 背
    m.box(mat, c, (t, L, h - 2 * t), R, bevel)
    for k in (-1, 1):
        m.box(mat, c + u * k * (h - t) / 2, (w, L, t * 1.4), R, bevel)
    return R


def bar(m, mat, a, b, w, t, up=(0, 1, 0), bevel=0.005):
    a, b, up = np.asarray(a, float), np.asarray(b, float), np.asarray(up, float)
    d = b - a; L = np.linalg.norm(d); d /= L
    if abs(d @ up) > 0.95: up = np.array([0, 0, 1.0])
    s = np.cross(up, d); s /= np.linalg.norm(s)
    m.box(mat, (a + b) / 2, (w, L, t), np.stack([s, d, np.cross(d, s)], 1), bevel)


def column(m, x, z, rng):
    m.box("concrete", (x, 0.24, z), (0.86, 0.62, 0.94), rot(0, rng.uniform(-1, 1), 0), 0.035, jitter=0.05)
    m.box("steel2", (x, 0.575, z), (0.66, 0.05, 0.74), None, 0.008)
    for dx in (-0.27, 0.27):
        for dz in (-0.31, 0.31):
            m.cyl("rust", (x + dx, 0.60, z + dz), (x + dx, 0.66, z + dz), 0.032, 6)
            m.cyl("rust", (x + dx, 0.66, z + dz), (x + dx, 0.71, z + dz), 0.015, 6)
    # 2 本の溝形鋼を、斜めの帯で編んだ柱（古い工場の柱）
    y0, y1 = 0.6, EAVE
    for s in (-1, 1):
        m.box("steel", (x, (y0 + y1) / 2, z + s * 0.235), (0.40, y1 - y0, 0.024), None, 0.006)
        for q in (-1, 1):
            m.box("steel", (x + q * 0.19, (y0 + y1) / 2, z + s * 0.19), (0.022, y1 - y0, 0.09), None, 0.005)
    y, k = y0 + 0.75, 0
    for q in (-1, 1):
        m.box("steel", (x + q * 0.207, y0 + 0.33, z), (0.02, 0.66, 0.47), None, 0.005)
    while y < 8.0:
        for q in (-1, 1):
            a, b = (x + q * 0.207, y, z - 0.17 * (1 if k % 2 else -1) * q), (x + q * 0.207, y + 0.5, z + 0.17 * (1 if k % 2 else -1) * q)
            bar(m, "steel2", a, b, 0.014 if False else 0.065, 0.014, up=(1, 0, 0))
            m.rivet("rust", np.array(a) + (q * 0.012, 0, 0), (q, 0, 0), 0.018)
        y += 0.5; k += 1
    for s in (-1, 1):                                       # リベットの列
        for y in np.arange(0.72, 8.6, 0.155 if z < 20 else 0.31):
            for dx in (-0.155, 0.155):
                m.rivet("steel2", (x + dx, y, z + s * 0.248), (0, 0, s), 0.017)
    # クレーンの腕金
    inn = -np.sign(x)
    ibeam(m, "steel", (x + inn * 0.2, 8.05, z), (x + inn * 0.75, 8.05, z), 0.26, 0.42)
    for s in (-1, 1):
        m.box("steel2", (x + inn * 0.42, 7.72, z + s * 0.09), (0.56, 0.42, 0.018), rot(0, 0, inn * 38), 0.004)


def truss(m, z, rng, drop=False):
    H = lambda x: RIDGE - (RIDGE - EAVE - 0.55) * abs(x) / W
    for s in (-0.07, 0.07):
        bar(m, "steel", (-W, EAVE, z + s), (W, EAVE, z + s), 0.02, 0.14)
        for q in (-1, 1):
            bar(m, "steel", (q * W, H(W), z + s), (0, H(0), z + s), 0.02, 0.15)
    xs = np.linspace(-W, W, 13)
    for i, x in enumerate(xs):
        bar(m, "steel2", (x, EAVE, z), (x, H(x), z), 0.07, 0.05, up=(0, 0, 1))
        m.box("steel2", (x, EAVE + 0.02, z), (0.34, 0.26, 0.17), None, 0.004)
        if i + 1 < len(xs):
            a, b = (xs[i], xs[i + 1]) if x < -0.1 else (xs[i + 1], xs[i])
            bar(m, "steel2", (b, EAVE, z), (a, H(a), z), 0.06, 0.04, up=(0, 0, 1))
        if z < 24:
            for dx in (-0.1, 0, 0.1):
                m.rivet("rust", (x + dx, EAVE + 0.02, z - 0.088), (0, 0, -1), 0.02)


def build_hall(path):
    m = Mesh(TILE); rng = np.random.default_rng(3)
    for z in COLZ:
        for x in (-COLX, COLX):
            column(m, x, z, rng)
        truss(m, z, rng)
    for s in (-1, 1):                                       # クレーンの走る桁とレール、柱をつなぐ筋かい
        ibeam(m, "steel", (s * (COLX - 0.55), 8.55, Z0), (s * (COLX - 0.55), 8.55, Z1), 0.34, 0.62, 0.026)
        bar(m, "rail", (s * (COLX - 0.55), 8.91, Z0), (s * (COLX - 0.55), 8.91, Z1), 0.07, 0.08)
        for z in COLZ[1:-1:3]:
            bar(m, "steel2", (s * COLX, 4.6, z), (s * COLX, 8.1, z + BAY), 0.09, 0.05, up=(1, 0, 0)); bar(m, "steel2", (s * (COLX + 0.06), 8.1, z), (s * (COLX + 0.06), 4.6, z + BAY), 0.09, 0.05, up=(1, 0, 0))
    # 屋根: 母屋と波板。真ん中の天窓は骨だけ残り、所々の板も落ちている
    H = lambda x: RIDGE - (RIDGE - EAVE - 0.55) * abs(x) / W
    sl = np.degrees(np.arctan2(RIDGE - EAVE - 0.55, W))
    for s in (-1, 1):
        for x in (2.0, 3.7, 5.4, 7.1, 8.8, 10.4):
            bar(m, "steel2", (s * x, H(x) + 0.12, Z0), (s * x, H(x) + 0.12, Z1), 0.06, 0.11)
        for i, (xa, xb) in enumerate(((2.0, 5.5), (5.3, 8.9), (8.7, 11.3))):
            for j, z in enumerate(np.arange(Z0 + 1, Z1, 2.0)):
                u = rng.random()
                if u < 0.05 + 0.10 * (i == 0) and z > 0: continue          # 抜け落ちた板
                xc = (xa + xb) / 2; tilt = rng.normal(0, 0.4) + (rng.uniform(-9, -4) if u > 0.95 else 0)
                m.box("sheet", (s * xc, H(xc) + 0.21, z), ((xb - xa) / np.cos(np.radians(sl)), 0.02, 2.06), rot(rng.normal(0, 0.3), 0, -s * (sl + tilt)), 0.004)
    for z in np.arange(Z0, Z1, 0.75):                      # 天窓の桟
        if rng.random() < 0.86:
            for s in (-1, 1):
                if rng.random() < 0.9: bar(m, "steel2", (0, RIDGE + 0.55, z), (s * 2.0, H(2.0) + 0.25, z), 0.035, 0.05)
    for x, y in ((0, RIDGE + 0.55), (-1.0, RIDGE + 0.33), (1.0, RIDGE + 0.33)):
        bar(m, "steel2", (x, y, Z0), (x, y, Z1), 0.05, 0.06)
    # 横の壁: れんがの腰壁・窓の間の柱・まぐさ。窓は細い鉄の桟、ガラスは残りがまだら
    for s in (-1, 1):
        x = s * (W + 0.22)
        m.box("brick", (x, 1.35, (Z0 + Z1) / 2), (0.46, 3.3, Z1 - Z0 + 1), None, 0.01, uvrot=False)
        m.box("concrete", (x - s * 0.04, 3.06, (Z0 + Z1) / 2), (0.62, 0.13, Z1 - Z0), None, 0.015)
        m.box("brick", (x, 9.6, (Z0 + Z1) / 2), (0.46, 3.0, Z1 - Z0 + 1), None, 0.01)
        for z in COLZ:
            m.box("brick", (x - s * 0.06, 5.6, z), (0.6, 5.2, 1.7), None, 0.012)
            zc = z + BAY / 2; zw = BAY - 1.7
            if zc > Z1: continue
            for zz in np.linspace(zc - zw / 2, zc + zw / 2, 9):
                bar(m, "steel2", (x, 3.1, zz), (x, 8.1, zz), 0.03, 0.03, up=(0, 0, 1))
            for yy in np.linspace(3.1, 8.1, 10):
                bar(m, "steel2", (x, yy, zc - zw / 2), (x, yy, zc + zw / 2), 0.03, 0.03)
            ox, oy = rng.uniform(0, 60, 2)
            for a in range(8):
                for b in range(9):
                    if not broken(rng, a, b, ox, oy): m.box(GLASS[rng.choice(3, p=(0.6, 0.2, 0.2))], (x, 3.1 + (b + 0.5) * 5 / 9, zc - zw / 2 + (a + 0.5) * zw / 8), (0.006, 0.52, zw / 8 - 0.04), rot(0, rng.normal(0, 0.5), 0), 0.001)
    # 奥の壁: 大きな窓 3 つ。真ん中だけ高い
    z = Z1 + 0.25
    wins = [(-7.0, 3.2, 3.4, 8.2), (0.0, 5.2, 2.6, 11.0), (7.0, 3.2, 3.4, 8.2)]
    edges = [-W - 0.5] + [e for c, w, _, _ in wins for e in (c - w / 2, c + w / 2)] + [W + 0.5]
    for a, b in zip(edges[::2], edges[1::2]):
        m.box("brick", ((a + b) / 2, 6.8, z), (b - a, 14, 0.5), None, 0.012)
    for c, w, y0, y1 in wins:
        m.box("brick", (c, y0 / 2 - 0.1, z), (w, y0 + 0.2, 0.5), None, 0.01); m.box("brick", (c, (y1 + 14) / 2, z), (w, 14 - y1, 0.5), None, 0.01)
        m.box("concrete", (c, y0, z - 0.06), (w + 0.4, 0.14, 0.66), None, 0.015); m.box("steel", (c, y1, z - 0.2), (w + 0.6, 0.3, 0.2), None, 0.01)
        nx, ny = int(w / 0.52), int((y1 - y0) / 0.62)
        for i in range(nx + 1): bar(m, "steel2", (c - w / 2 + w * i / nx, y0, z), (c - w / 2 + w * i / nx, y1, z), 0.035 if i % 3 else 0.07, 0.04, up=(0, 0, 1))
        for i in range(ny + 1): bar(m, "steel2", (c - w / 2, y0 + (y1 - y0) * i / ny, z), (c + w / 2, y0 + (y1 - y0) * i / ny, z), 0.04, 0.035 if i % 3 else 0.07)
        ox, oy = rng.uniform(0, 60, 2)
        for i in range(nx):
            for j in range(ny):
                if not broken(rng, i, j, ox, oy): m.box(GLASS[rng.choice(3, p=(0.6, 0.2, 0.2))], (c - w / 2 + w * (i + 0.5) / nx, y0 + (y1 - y0) * (j + 0.5) / ny, z), (w / nx - 0.04, (y1 - y0) / ny - 0.04, 0.006), None, 0.001)
    m.box("brick", (0, 6.8, Z0 - 0.3), (2 * W + 1, 14, 0.5), None, 0.01)
    # 左の壁ぎわの通路: 鉄の格子の床と手すり
    y, xa, xb = 4.55, -9.9, -8.6
    for z in np.arange(3, Z1, 0.10): bar(m, "steel2", (xa, y, z), (xb, y, z), 0.03, 0.006)
    for x in (xa, (xa + xb) / 2, xb): bar(m, "steel", (x, y - 0.05, 3), (x, y - 0.05, Z1), 0.05, 0.1)
    for z in np.arange(3, Z1, 1.5):
        bar(m, "steel2", (xb, y, z), (xb, y + 1.05, z), 0.045, 0.045, up=(0, 0, 1))
        if (z - 3) % 3 == 0: bar(m, "steel", (xb, y - 0.1, z), (-W, y - 1.3, z), 0.06, 0.06)
    for h in (0.55, 1.05): m.cyl("rust", (xb, y + h, 3), (xb, y + h, Z1), 0.022, 8)
    # 壁に沿う太い管（弁と継ぎ目つき）
    for x, yy, r, mat in ((W - 0.45, 2.2, 0.17, "rust"), (W - 0.42, 2.75, 0.10, "steel2"), (W - 0.5, 9.0, 0.28, "rust")):
        m.cyl(mat, (x, yy, Z0), (x, yy, Z1), r, 16)
        for z in np.arange(Z0 + 1.5, Z1, 3.0):
            m.cyl("steel", (x, yy, z - 0.05), (x, yy, z + 0.05), r * 1.45, 16, 0.008)
            for a in np.arange(0, 6.2, 0.785): m.rivet("rust", (x + np.cos(a) * r * 1.25, yy + np.sin(a) * r * 1.25, z - 0.05), (0, 0, -1), 0.018)
    # 床に埋まったレール（溶けた鉄を運んだ台車の道）
    # 手前は水の下に沈める（水面すれすれの細い鉄は、映り込みを縦のぎざぎざの線で割る）
    R0 = 22.5
    for x in (-0.55, 0.55):
        m.box("rail", (x, -0.045, (R0 + Z1) / 2), (0.07, 0.12, Z1 - R0), None, 0.012)
        for s in (-1, 1): m.box("steel2", (x + s * 0.09, -0.052, (R0 + Z1) / 2), (0.05, 0.10, Z1 - R0), None, 0.006)
    m.write(path); print("建物", m.tris(), "三角形")


def pot(m, c, r, h, tilt=0.0, wall=0.07, mat="rust"):
    """取鍋: 太い鉄の鍋と帯、つり手。c = 底の中心"""
    R = rot(0, 0, tilt); T = lambda p: R @ np.asarray(p, float) + c
    prof = [(0.86 * r, 0), (0.95 * r, 0.06 * h), (1.0 * r, 0.5 * h), (1.06 * r, h)]
    m.tube(mat, [T((0, y, 0)) for _, y in prof], [p[0] for p in prof], 40, cap=True)
    m.tube("dark", [T((0, h + 0.002, 0)), T((0, 0.35 * h, 0))], [1.06 * r - wall, 0.9 * r], 40, cap=False)
    for y, q in ((0.16, 1.0), (0.52, 1.03), (0.93, 1.075)):
        m.cyl("steel", T((0, h * y - 0.05, 0)), T((0, h * y + 0.05, 0)), r * q + 0.022, 40, 0.008)
        for a in np.arange(0, 2 * np.pi, np.pi / 12): m.rivet("steel2", T((np.cos(a) * (r * q + 0.02), h * y, np.sin(a) * (r * q + 0.02))), R @ (np.cos(a), 0, np.sin(a)), 0.02)
    a = np.linspace(0, 2 * np.pi, 41)                      # 縁の輪
    m.torus("steel", T((0, h, 0)), R, r * 1.03, r * 1.03, 0.045, 40, 8)
    return T


def cupola(m, c, r=1.45, h=11.0):
    """奥のキューポラ炉: 帯と胴、足場、出湯口"""
    x, z = c
    for a in np.arange(0.4, 6.4, np.pi / 2): m.box("steel", (x + np.cos(a) * r * 0.85, 0.8, z + np.sin(a) * r * 0.85), (0.26, 1.7, 0.26), None, 0.01)
    m.cyl("rust", (x, 1.5, z), (x, h + 3, z), r, 40, 0.03)
    for y in np.arange(1.6, h, 1.05):
        m.cyl("steel", (x, y - 0.07, z), (x, y + 0.07, z), r + 0.035, 40, 0.01)
        for a in np.arange(np.pi, 2 * np.pi, np.pi / 16): m.rivet("steel2", (x + np.cos(a) * (r + 0.035), y, z + np.sin(a) * (r + 0.035)), (np.cos(a), 0, np.sin(a)), 0.026)
    m.cyl("rust", (x, 4.1, z), (x, 4.7, z), r + 0.42, 40, 0.03)
    for a in np.arange(np.pi * 1.1, 2 * np.pi, 0.45):
        d = np.array([np.cos(a), 0, np.sin(a)]); m.cyl("rust", np.array([x, 3.9, z]) + d * (r + 0.3), np.array([x, 2.7, z]) + d * (r + 0.02), 0.11, 12)
    m.box("rust", (x + 0.9, 1.9, z - r - 0.5), (0.5, 0.16, 1.5), rot(12, 0, 0), 0.02)
    for s in (-1, 1): m.box("rust", (x + 0.9 + s * 0.24, 2.0, z - r - 0.5), (0.05, 0.22, 1.5), rot(12, 0, 0), 0.01)
    m.box("ember", (x + 0.9, 2.04, z - r - 0.28), (0.34, 0.02, 0.9), rot(12, 0, 0), 0.004)
    m.box("ember", (x + 0.9, 2.15, z - r - 0.01), (0.30, 0.26, 0.06), None, 0.02)


def flask(m, c, size, yaw, rng, bars=4):
    """鋳型の枠: 肋のついた鉄の箱（ふたも底も無い）"""
    R = rot(0, yaw, 0); w, h, d = size; T = lambda p: R @ np.asarray(p, float) + c
    for s in (-1, 1):
        m.box("rust", T((s * w / 2, h / 2, 0)), (0.035, h, d), R, 0.008); m.box("rust", T((0, h / 2, s * d / 2)), (w, h, 0.035), R, 0.008)
        for y in (0.03, h - 0.03):
            m.box("rust", T((s * (w / 2 + 0.03), y, 0)), (0.09, 0.045, d + 0.1), R, 0.008); m.box("rust", T((0, y, s * (d / 2 + 0.03))), (w + 0.1, 0.045, 0.09), R, 0.008)
        for k in np.linspace(-0.4, 0.4, bars):
            m.box("rust", T((k * w, h / 2, s * (d / 2 + 0.03))), (0.03, h, 0.06), R, 0.005); m.box("rust", T((s * (w / 2 + 0.03), h / 2, k * d)), (0.06, h, 0.03), R, 0.005)
        m.cyl("steel", T((s * w / 2, h / 2, 0)), T((s * (w / 2 + 0.2), h / 2, 0)), 0.045, 12, 0.008)
    m.box("sand", T((0, h * 0.42, 0)), (w - 0.05, h * 0.8, d - 0.05), R, 0.02)


def heap(m, c, r, n, rng, big=0.6):
    for k in range(n):
        a, q = rng.uniform(0, 6.28), rng.random() ** 0.7 * r
        s = big * (1 - 0.65 * q / r) * rng.uniform(0.35, 1.0)
        x, z = c[0] + np.cos(a) * q, c[1] + np.sin(a) * q
        flat = rng.random() < 0.4
        m.rock("rubble", (x, max(0, (r - q) * 0.22) + s * 0.16, z), (s * 1.2, s * (0.3 if flat else 0.75), s), rot(*rng.uniform(-28, 28, 3)) @ rot(0, rng.uniform(0, 360), 0), int(rng.integers(1 << 30)), 6 if s > 0.25 else 4)
        if flat and s > 0.3:                                 # 折れた鉄筋
            for _ in range(2):
                p = np.array([x, 0.1 + s * 0.2, z]); d = rot(rng.uniform(-60, 60), rng.uniform(0, 360), 0) @ np.array([0, 0.25, s * 0.95]); m.cyl("rust", p, p + d, 0.009, 6)


def build_props(path):
    m = Mesh(TILE); rng = np.random.default_rng(21)
    # 1. 傾いた取鍋。口が (-3.5, 2.92, 10)。鎖 2 本で梁からつる
    T = pot(m, np.array([-4.50, 2.42, 10.0]), 0.56, 0.95, tilt=-52)
    m.box("rust", T((0.60, 0.93, 0)), (0.30, 0.09, 0.30), rot(0, 0, -52), 0.02)
    m.cyl("steel", T((0, 0.5, -0.86)), T((0, 0.5, 0.86)), 0.065, 14, 0.01)
    for s in (-1, 1):
        q = T((0, 0.5, s * 0.78)); m.box("steel", q + (0, 0.34, 0), (0.11, 0.86, 0.045), None, 0.01); m.chain("chain", (q[0], EAVE - 0.05, q[2]), int((EAVE - 0.05 - q[1] - 0.72) / (0.17 * 0.8)), 0.17, 0.02)
        m.box("steel2", (q[0], EAVE - 0.02, 10), (0.16, 0.2, 2.2), None, 0.01)
    # 2. 溶けた金属を受ける平たい鋳型
    flask(m, np.array([-5.4, 0, 8.1]), (1.3, 0.42, 1.0), 8, rng); flask(m, np.array([-5.3, 0.43, 8.15]), (1.3, 0.42, 1.0), 3, rng)
    flask(m, np.array([4.9, 0, 9.0]), (1.5, 0.45, 1.1), -12, rng); flask(m, np.array([5.0, 0.46, 9.1]), (1.5, 0.45, 1.1), -4, rng); flask(m, np.array([5.6, 0, 7.0]), (1.1, 0.4, 1.0), 25, rng)
    flask(m, np.array([-6.0, 0, 19.0]), (1.6, 0.5, 1.2), 5, rng); flask(m, np.array([7.9, 0, 3.0]), (1.6, 0.5, 1.2), 80, rng); flask(m, np.array([7.8, 0.5, 3.1]), (1.6, 0.5, 1.2), 86, rng)
    # 3. 奥の炉と、クレーンの取鍋
    cupola(m, (-3.9, 33.2))
    T = pot(m, np.array([2.3, 4.6, 27.6]), 0.95, 1.6)
    m.cyl("steel", (2.3 - 1.25, 5.7, 27.6), (2.3 + 1.25, 5.7, 27.6), 0.09, 14, 0.01)
    for s in (-1, 1): m.box("steel", (2.3 + s * 1.12, 6.55, 27.6), (0.07, 1.9, 0.2), None, 0.012)
    m.box("steel", (2.3, 7.5, 27.6), (2.6, 0.3, 0.26), None, 0.02)
    # 4. 台車（レールの上、奥）
    for z in (25.0,):
        m.box("steel", (0, 0.42, z), (1.5, 0.16, 2.2), None, 0.015); m.box("steel2", (0, 0.52, z), (1.7, 0.05, 2.4), None, 0.01)
        for x in (-0.55, 0.55):
            for dz in (-0.7, 0.7): m.cyl("rail", (x - 0.05, 0.22, z + dz), (x + 0.05, 0.22, z + dz), 0.2, 24, 0.012)
    # 5. 瓦礫。画面のふちと柱の足もとに寄せ、通りはあける
    for c, r, n, b in (((-6.7, 3.6), 1.6, 30, 0.75), ((6.9, 14.6), 1.8, 34, 0.8), ((-8.6, 14.0), 1.7, 26, 0.9), ((7.4, 26.5), 1.9, 26, 0.9), ((-7.2, 25.5), 1.6, 20, 0.8), ((8.8, -2.0), 1.7, 20, 0.8), ((-8.8, -3.0), 1.7, 20, 0.8)): heap(m, c, r, n, rng, b)
    for _ in range(120):                                    # 散らばった小石
        x, z = rng.uniform(-6, 6), rng.uniform(-3, 32); s = rng.uniform(0.03, 0.11) * (1.4 if abs(x) > 3.5 else 0.7)
        m.rock("rubble", (x, s * 0.2, z), (s * 1.3, s * 0.8, s), rot(*rng.uniform(0, 360, 3)), int(rng.integers(1 << 30)), 3)
    # 6. 落ちて斜めに寄りかかった梁（右の前景）と、床の鉄骨
    ibeam(m, "steel", (3.9, 0.12, 3.3), (6.2, 5.3, 6.4), 0.24, 0.40); ibeam(m, "steel", (-7.6, 0.2, 16.5), (-4.6, 0.16, 20.4), 0.22, 0.34, up=(0.3, 1, 0))
    m.box("sheet", (7.6, 1.3, 9.6), (2.4, 0.02, 2.1), rot(12, 20, 64), 0.004); m.box("sheet", (-7.9, 0.75, 7.0), (2.6, 0.02, 2.0), rot(6, -14, -48), 0.004)
    # 7. 垂れた鎖。長さをばらす
    for x, z, y in ((-2.1, 4.0, 3.6), (2.8, 6.0, 4.4), (1.5, 12.0, 6.6), (-1.7, 18.0, 5.8), (3.7, 18.0, 4.2), (-4.4, 24.0, 5.2), (4.6, 24.0, 3.2), (-4.9, 12.0, 6.3), (5.0, 12.0, 5.0)):
        e = m.chain("chain", (x, EAVE - 0.05, z), int((EAVE - y) / 0.112), 0.14, 0.017)
        if rng.random() < 0.6:                              # 先のかぎ
            m.torus("steel", (x, e - 0.10, z), rot(0, rng.uniform(0, 180), 0) @ rot(90, 0, 0), 0.075, 0.10, 0.024, 28, 10)
    m.write(path); print("小物", m.tris(), "三角形")


def build_gun(out, height, pitch):
    """三脚に据えた機関銃。原点が銃口、+Z が銃口の向き。height = 銃口の床からの高さ、pitch = 下向きの角度（三脚は傾けずに別の .glb にする）"""
    m = Mesh(TILE)
    m.cyl("steel2", (0, 0, -0.95), (0, 0, -0.10), 0.020, 20)
    m.tube("steel2", [(0, 0, -0.13), (0, 0, -0.11), (0, 0, -0.03), (0, 0, 0)], [0.024, 0.040, 0.040, 0.031], 20); m.cyl("dark", (0, 0, -0.03), (0, 0, 0.0015), 0.017, 16)
    for z in (-0.10, -0.07, -0.04): m.torus("dark", (0, 0, z), rot(90, 0, 0), 0.040, 0.040, 0.0035, 20, 6)
    m.cyl("steel", (0, 0, -0.92), (0, 0, -0.40), 0.036, 20, 0.006)                                    # 放熱の筒と穴
    for k in range(7):
        for a in range(6): d = np.array([np.cos(a * np.pi / 3 + k * 0.52), np.sin(a * np.pi / 3 + k * 0.52), 0]); m.cyl("dark", d * 0.030 + (0, 0, -0.46 - k * 0.062), d * 0.0368 + (0, 0, -0.46 - k * 0.062), 0.011, 10)
    m.box("steel", (0, 0.055, -0.43), (0.010, 0.055, 0.018), None, 0.003)                              # 照星
    m.box("steel", (0, -0.015, -1.24), (0.085, 0.135, 0.66), None, 0.010); m.box("steel2", (0, 0.062, -1.20), (0.098, 0.030, 0.40), None, 0.008); m.box("steel2", (0, 0.095, -1.38), (0.050, 0.050, 0.016), None, 0.004)
    m.cyl("steel2", (0.04, 0.0, -1.10), (0.12, 0.0, -1.10), 0.011, 12)                                # 引き手
    m.box("rust", (-0.135, -0.10, -1.15), (0.13, 0.20, 0.28), None, 0.010); m.box("steel2", (-0.07, 0.025, -1.15), (0.09, 0.018, 0.09), rot(0, 0, 18), 0.004)      # 弾の箱と送り口
    for x in (-0.055, 0.055): m.cyl("dark", (x, -0.085, -1.64), (x, 0.065, -1.64), 0.017, 14, 0.005); m.box("steel", (x, 0.055, -1.60), (0.016, 0.016, 0.09), None, 0.003); m.box("steel", (x, -0.075, -1.60), (0.016, 0.016, 0.09), None, 0.003)
    m.write(out / "gun.glb")
    m = Mesh(TILE); c = rot(pitch, 0, 0) @ np.array([0, -0.085, -1.10]); top = c - (0, 0.10, 0)
    m.box("steel", c - (0, 0.03, 0), (0.12, 0.09, 0.14), None, 0.010); m.cyl("steel", c, top, 0.035, 18, 0.006); m.cyl("steel2", top - (0, 0.05, 0), top + (0, 0.02, 0), 0.062, 20, 0.008)
    for x, z in ((0.0, 0.62), (0.46, -0.52), (-0.46, -0.52)):
        f = np.array([c[0] + x, -height + 0.02, c[2] + z]); m.cyl("steel", top - (0, 0.03, 0), top + (f - top) * 0.62, 0.024, 14, 0.005); m.cyl("steel2", top + (f - top) * 0.55, f, 0.017, 14); m.box("steel", f, (0.11, 0.025, 0.11), None, 0.006)
        q = top + (f - top) * 0.5; m.cyl("steel2", (top[0], top[1] - 0.42, top[2]), q, 0.008, 8)
    m.cyl("steel", top - (0, 0.05, 0), top - (0, 0.46, 0), 0.020, 14, 0.004)
    m.write(out / "gun_mount.glb"); print("銃", m.tris(), "三角形")


def build(out: Path):
    build_floor(out / "floor.glb"); build_hall(out / "hall.glb"); build_props(out / "props.glb")


if __name__ == "__main__":
    build(Path(__file__).resolve().parent / "assets/set")
