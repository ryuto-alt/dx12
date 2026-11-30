"""歪み(屈折)用の法線マップ(W2 / DN4。W3 の VFX-10 が使う): heat_haze_n、shockwave_n。

形式は R16G16B16A16_SNORM。xyz = 単位法線(x 右、y 上、z 手前。-1..1 をそのまま snorm に入れる。長さは 1 ± 1/255 以内)、
A = 歪みの強さの正規化値(|xy| / 最大。0..1。マスクや強さの変調に使う)。歪ませる向きは xy(画面の右・上)。
テクスチャの行は下向き(v)なので、v 方向のずれは -y に当たる。
"""
import numpy as np

import ddsio

TILT_HAZE = 0.30     # 陽炎の法線の最大の傾き(xy の最大の長さ)
TILT_SHOCK = 0.90    # 衝撃波の輪の法線の最大の傾き


def _encode(nx, ny, nz, a):
    return ddsio.snorm16(np.stack([nx, ny, nz, a], axis=-1))


def heat_haze_n(n=256, seed=81, modes=26, kmax=4):
    """タイル可能な陽炎の法線。周期フーリエのスカラーポテンシャルの 2D カール(解析的な微分)を使うので、
    端は厳密に周期的(整数周期の波数だけ)で、隙間のない渦の流れになる(W1 のカール場と同じ作り)。戻り値 [n,n,4] int16。"""
    rng = np.random.default_rng(seed)
    g = np.arange(n, dtype=np.float64) / n
    gy, gx = np.meshgrid(g, g, indexing="ij")
    vx = np.zeros((n, n))
    vy = np.zeros((n, n))
    for _ in range(modes):
        k = rng.integers(-kmax, kmax + 1, size=2)
        if not k.any():
            continue
        kn = float(np.linalg.norm(k))
        amp = 1.0 / kn ** 0.8
        ph = rng.random() * 2 * np.pi
        arg = 2 * np.pi * (k[0] * gx + k[1] * gy) + ph
        s = -np.sin(arg) * amp * 2 * np.pi  # d/darg(cos) * 2π
        vx += s * k[1]     # ∂ψ/∂y
        vy += -s * k[0]    # -∂ψ/∂x
    m = np.sqrt(vx * vx + vy * vy).max()
    nx, ny = vx / m * TILT_HAZE, -vy / m * TILT_HAZE   # 行は下向き。y は上向きなので反転
    nz = np.sqrt(1.0 - nx * nx - ny * ny)
    a = np.sqrt(nx * nx + ny * ny) / TILT_HAZE
    return _encode(nx, ny, nz, a)


def shockwave_n(n=512, r0=0.60, w=0.085, seed=83):
    """衝撃波の輪の法線。半径 r0 の輪の高さの山(ガウス)の勾配が法線。輪の外側は外向き、内側は内向き。
    輪の太さは角度でゆるく揺らす(整数周期の正弦なので継ぎ目なし)。端(r >= 1)は法線 (0,0,1)。"""
    rng = np.random.default_rng(seed)
    g = (np.arange(n, dtype=np.float64) + 0.5) / n * 2 - 1
    y, x = np.meshgrid(g, g, indexing="ij")          # y は行(下向き)
    r = np.sqrt(x * x + y * y)
    th = np.arctan2(y, x)
    mod = 1.0 + 0.07 * np.sin(5 * th + rng.random() * 6.28) + 0.04 * np.sin(9 * th + rng.random() * 6.28)
    u = (r - r0 * mod) / w
    mag = 2 * u * np.exp(-u * u) / 0.8578 * TILT_SHOCK    # 2u*exp(-u²) の最大は 0.8578(u=0.707)
    t = np.clip((r - 0.86) / (0.99 - 0.86), 0, 1)
    mag = mag * (1.0 - t * t * (3 - 2 * t))
    rr = np.maximum(r, 1e-9)
    nx, ny = mag * x / rr, -mag * y / rr             # 行は下向きなので、上向きの y 成分は反転
    nz = np.sqrt(1.0 - nx * nx - ny * ny)
    a = np.abs(mag) / TILT_SHOCK
    return _encode(nx, ny, nz, a)
