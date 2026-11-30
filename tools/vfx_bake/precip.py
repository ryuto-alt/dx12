"""降水のスプライト(W2 / DN4): rain_streak(雨粒の筋 16 種)、rain_splash(しぶき 16 枠)、snowflake(雪片 16 種)。

チャネルは『sprite family』= 炎と同じ 4 ch の並び: R = 明るさ(0..1)、G = 不透明度、B = 浸食場(小さいほど先に削れる)、A = 自己発光の重み。
すべて手続き生成・固定シード(numpy の Generator)。外部の素材は無い。
"""
import numpy as np

import noise


def _smooth(e0, e1, x):
    t = np.clip((x - e0) / (e1 - e0), 0, 1)
    return t * t * (3 - 2 * t)


def _grid(w, h):
    """x: -1..1(右)、y: -1..1(下向き)。画素の中心で評価する。"""
    y, x = np.mgrid[0:h, 0:w].astype(np.float32)
    return (x + 0.5) / w * 2 - 1, (y + 0.5) / h * 2 - 1


def _seg_dist(x, y, x0, y0, x1, y1):
    dx, dy = x1 - x0, y1 - y0
    L2 = dx * dx + dy * dy + 1e-12
    t = np.clip(((x - x0) * dx + (y - y0) * dy) / L2, 0, 1)
    return np.sqrt((x - (x0 + t * dx)) ** 2 + (y - (y0 + t * dy)) ** 2)


def _soft(d, r):
    """距離 d の線(半幅 r)の柔らかい縁。d=0 で 1、d=r で 0。"""
    return 1.0 - _smooth(r * 0.35, r, d)


def rain_streak(frames=16, w=32, h=128, seed=61):
    """縦長の動きのブラーの筋。頭(最も明るい)が下、尾が上へ消える。長さ・太さ・濃さ・位置が枠ごとに違う。"""
    rng = np.random.default_rng(seed)
    lats = [noise.make_lattice(seed + 3 + i) for i in range(2)]
    x, y = _grid(w, h)
    yy = (y + 1) * 0.5  # 0 上 .. 1 下
    out = []
    for i in range(frames):
        L = 0.50 + 0.35 * rng.random()
        head = 0.5 + L * 0.5 + (rng.random() - 0.5) * 0.06
        cx = (rng.random() - 0.5) * 0.14
        sig = 0.17 + 0.09 * rng.random()
        peak = 0.58 + 0.34 * rng.random()
        t = np.clip((yy - (head - L)) / L, 0, 1)            # 0 尾 .. 1 頭
        inside = ((yy >= head - L) & (yy <= head + 0.015)).astype(np.float32)
        along = _smooth(0.0, 0.6, t) * (1.0 - _smooth(0.94, 1.0, t)) * inside
        sx = sig * (0.45 + 0.55 * t)
        a = np.exp(-(((x - cx) / sx) ** 2)) * along * peak
        # 2 本目の細い筋(二重に見える雨粒)
        if rng.random() < 0.5:
            c2 = cx + (rng.random() - 0.5) * 0.3
            a = np.maximum(a, np.exp(-(((x - c2) / (sx * 0.5)) ** 2)) * along * peak * 0.55)
        tone = np.clip(0.55 + 0.45 * t, 0, 1) * (a > 0.004)
        n = noise.fbm3(lats, (x + 1) * 2.0, yy * 6.0, np.full_like(x, i * 0.41), base=1.0)
        eros = np.clip(0.55 * (1 - t) + 0.45 * n, 0, 1) * (a > 0.004)
        out.append(np.stack([tone, a, eros, (a > 0.004).astype(np.float32)], axis=-1))   # A = 自己発光の重み(絵のある所は 1。0 だと fire チャンネルの加算が真っ黒になる)
    return np.stack(out).astype(np.float32)


def rain_splash(frames=16, res=64, seed=67):
    """地面に落ちた雨のしぶき(横から見た図)。接地の楕円の輪が広がり、王冠状の壁が立ち上がって落ち、放物線の水滴が飛ぶ。
    枠は時間順(0 = 着弾の直後 .. 最後 = ほぼ消える)。"""
    rng = np.random.default_rng(seed)
    lats = [noise.make_lattice(seed + 1 + i) for i in range(2)]
    x, y = _grid(res, res)
    yg = 0.60                                        # 地面の高さ(下向きの y)
    nw = 20
    ang = np.linspace(0, 2 * np.pi, nw, endpoint=False) + rng.random() * 0.3
    wall_k = 0.75 + 0.25 * rng.random(nw)
    nd = 11
    d_x0 = (rng.random(nd) - 0.5) * 0.3
    d_vx = (rng.random(nd) - 0.5) * 2 * (0.30 + 0.45 * rng.random(nd))
    d_vy = 0.75 + 0.6 * rng.random(nd)
    out = []
    for i in range(frames):
        t = i / max(frames - 1, 1)
        R = 0.37 + 0.35 * t ** 0.65
        ry = 0.24 * R
        fade = 1.0 - 0.7 * t ** 1.5
        e = np.sqrt((x / R) ** 2 + ((y - yg) / ry) ** 2)
        ring = np.exp(-(((e - 1.0) / 0.16) ** 2)) * 0.8 * fade
        a = ring.copy()
        tone = ring * 0.85
        H = 0.52 * np.sin(np.pi * np.clip(0.15 + 0.75 * t, 0, 1))
        # 王冠の壁 = 薄い水の膜。横幅は輪と同じ、高さは縁ほど低く、上端はぎざぎざ(山)。上端ほど透ける
        xr = x / R
        prof = np.sqrt(np.clip(1.0 - xr * xr, 0, 1))
        scallop = 0.78 + 0.22 * np.cos(ang[0] * 3 + xr * 4.5 * np.pi)
        hx = H * prof * scallop
        top = yg - hx
        base = yg + ry * prof
        inside = ((y >= top) & (y <= base)).astype(np.float32) * (1.0 - _smooth(0.82, 1.0, np.abs(xr)))
        v = np.clip((y - top) / np.maximum(base - top, 1e-3), 0, 1)
        sheet = inside * _smooth(0.0, 0.30, v) * (1.0 - 0.75 * _smooth(0.55, 1.0, v)) * 0.42 * (1.0 - 0.55 * t)
        rim = np.exp(-(((y - top) / 0.028) ** 2)) * inside * 0.85 * (1.0 - 0.5 * t)
        a = np.maximum(a, np.maximum(sheet, rim))
        tone = np.maximum(tone, np.maximum(sheet * 0.9, rim))
        for k in range(nw // 3):  # 上端から立つ細い山(王冠の突起)
            sx = R * np.cos(ang[k] * 2.3)
            sp = np.sqrt(max(1.0 - (sx / R) ** 2, 0.0))
            sy = yg - H * sp * (0.78 + 0.22 * np.cos(ang[0] * 3 + (sx / R) * 4.5 * np.pi))
            d = _seg_dist(x, y, sx, sy + 0.01, sx * (1.0 + 0.08 * t), sy - 0.07 * wall_k[k] * (0.4 + 1.2 * np.sin(np.pi * min(1.0, 0.2 + t))))
            wa = _soft(d, 0.035) * 0.9 * (1.0 - 0.55 * t)
            a = np.maximum(a, wa)
            tone = np.maximum(tone, wa)
        for k in range(nd):
            px = d_x0[k] + d_vx[k] * t * 1.0
            py = yg - (d_vy[k] * t * 1.3 - 1.25 * t * t)
            if py > yg + 0.03:
                continue
            qx = px - d_vx[k] * 0.07
            qy = py + (d_vy[k] - 2.5 * t) * 0.07
            dd = _seg_dist(x, y, qx, qy, px, py)
            da = _soft(dd, 0.045) * 0.95 * (1.0 - 0.5 * t)
            a = np.maximum(a, da)
            tone = np.maximum(tone, da)
        a = np.clip(a, 0, 1)
        n = noise.fbm3(lats, (x + 1) * 2.5, (y + 1) * 2.5, np.full_like(x, t * 2.0), base=1.0)
        eros = np.clip(0.45 * (1 - np.clip((yg - y) / 0.5, 0, 1)) + 0.55 * n, 0, 1) * (a > 0.004)
        out.append(np.stack([np.clip(tone, 0, 1) * (a > 0.004), a, eros, (a > 0.004).astype(np.float32)], axis=-1))
    return np.stack(out).astype(np.float32)


def _fold_hex(x, y):
    """6 回回転 + 鏡映(D6)の基本領域へ折り畳む。X = 最も近い腕の軸に沿う成分、Y = 軸からの距離(>= 0)。"""
    r = np.sqrt(x * x + y * y)
    ang = np.arctan2(y, x)
    phi = np.abs(np.mod(ang + np.pi / 6, np.pi / 3) - np.pi / 6)  # 0..30°
    return r * np.cos(phi), r * np.sin(phi), r


def snowflake_variant(x, y, rng):
    """1 種の雪片(不透明度の場)。折り畳んだ座標だけで描くので、60° 回転・鏡映で厳密に同じ形になる。
    枝は腕の根元側 X_j で 60° 開き、長さを 0.9*X_j 以下にして基本領域(30° 楔)の外へ出さない。"""
    X, Y, r = _fold_hex(x, y)
    L = 0.60 + 0.22 * rng.random()
    arm_w = 0.098 + 0.020 * rng.random()   # 線の半幅(約 3 画素)。細すぎると 60° 回転の再標本化の誤差が 2% を超える
    a = _soft(Y, arm_w) * (X >= -0.02) * (1.0 - _smooth(L - 0.06, L + 0.02, X))
    nb = int(rng.integers(1, 4))
    pos = np.sort(0.28 + 0.62 * rng.random(nb)) * L
    for xj in pos:
        bl = min(0.9 * xj, (0.14 + 0.16 * rng.random()) * (1.0 - 0.3 * xj / L) + 0.04)
        d = _seg_dist(X, Y, xj, 0.0, xj + 0.5 * bl, 0.866 * bl)
        a = np.maximum(a, _soft(d, arm_w * 0.82))
    # 先端の二股
    if rng.random() < 0.6:
        xt = L * 0.97
        bl = min(0.9 * xt, 0.10 + 0.06 * rng.random())
        d = _seg_dist(X, Y, xt, 0.0, xt + 0.5 * bl, 0.866 * bl)
        a = np.maximum(a, _soft(d, arm_w * 0.75))
    # 中央の六角板(外周は 30° 方向の辺の距離 = X*cos30 + Y*sin30)
    if rng.random() < 0.6:
        rho = 0.10 + 0.14 * rng.random()
        hexd = X * 0.8660254 + Y * 0.5
        plate = 1.0 - _smooth(rho - 0.03, rho + 0.03, hexd)
        if rng.random() < 0.5:  # 中が抜けた六角の輪
            plate = plate * _smooth(rho * 0.35, rho * 0.35 + 0.06, hexd)
        a = np.maximum(a, plate * 0.9)
    else:
        a = np.maximum(a, np.exp(-((r / (0.05 + 0.04 * rng.random())) ** 2)) * 0.9)
    return np.clip(a * (0.80 + 0.20 * rng.random()), 0, 1).astype(np.float32)


def snowflake(frames=16, res=64, seed=71):
    """6 回対称の雪片 16 種。R = 明るさ、G = 不透明度、B = 浸食(中心ほど遅く削れる)。"""
    rng = np.random.default_rng(seed)
    lats = [noise.make_lattice(seed + 1 + i) for i in range(2)]
    x, y = _grid(res, res)
    r = np.sqrt(x * x + y * y)
    out = []
    for i in range(frames):
        a = snowflake_variant(x, y, rng)
        X, Y, _r = _fold_hex(x, y)
        n = noise.fbm3(lats, X * 3.0 + 4, Y * 3.0 + 4, np.full_like(x, i * 0.3), base=1.0)  # 折り畳み座標のノイズ = 対称
        eros = np.clip(0.6 * r + 0.4 * n, 0, 1) * (a > 0.004)
        tone = np.clip(0.80 + 0.20 * a, 0, 1) * (a > 0.004)
        out.append(np.stack([tone, a, eros, (a > 0.004).astype(np.float32)], axis=-1))   # A = 自己発光の重み(絵のある所は 1。0 だと fire チャンネルの加算が真っ黒になる)
    return np.stack(out).astype(np.float32)
