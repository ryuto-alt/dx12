"""3D の気体の計算（燃える・膨らむ・昇る・渦を巻く）。numba + scipy、CPU、決定論。立体の VFX（.uvol）の素材を作る。

Blender（Mantaflow）ではなく自前にした理由: 爆発の主役は「燃えた所が膨らんで外を押す」動き（発散）で、Mantaflow の炎はそれを直接は持てない。
圧力は箱全体を直交変換（DST / DCT）で厳密に解くので、反復の残りが無い。

座標は a[z, y, x]。y が上で、床は y = 0（壁）、側面と天井は開いている。速度は面に置く（MAC 格子）、単位は m と秒。
炎が箱の端に近づいたら、箱を広げて格子を引き直す（grow）。始まりの小さい火の玉も、終わりの大きい煙も、同じ格子の数で細かく見える。
"""
import numpy as np
import scipy.fft as sf
from numba import njit, prange

F32 = np.float32


@njit(inline="always", fastmath=True)
def _tri(a, z, y, x):
    nz, ny, nx = a.shape
    z = min(max(z, 0.0), nz - 1.001); y = min(max(y, 0.0), ny - 1.001); x = min(max(x, 0.0), nx - 1.001)
    k = int(z); j = int(y); i = int(x)
    fz = z - k; fy = y - j; fx = x - i
    c00 = a[k, j, i] * (1 - fx) + a[k, j, i + 1] * fx
    c01 = a[k, j + 1, i] * (1 - fx) + a[k, j + 1, i + 1] * fx
    c10 = a[k + 1, j, i] * (1 - fx) + a[k + 1, j, i + 1] * fx
    c11 = a[k + 1, j + 1, i] * (1 - fx) + a[k + 1, j + 1, i + 1] * fx
    return (c00 * (1 - fy) + c01 * fy) * (1 - fz) + (c10 * (1 - fy) + c11 * fy) * fz


@njit(inline="always", fastmath=True)
def _vel(u, v, w, z, y, x):   # z, y, x はセルの番号（中心 = 整数）
    return _tri(u, z, y, x + 0.5), _tri(v, z, y + 0.5, x), _tri(w, z + 0.5, y, x)


@njit(inline="always", fastmath=True)
def _trace(u, v, w, z, y, x, h):   # h = dt / dx。中点法で h だけ戻る（負なら進む）
    a, b, c = _vel(u, v, w, z, y, x)
    a, b, c = _vel(u, v, w, z - 0.5 * h * c, y - 0.5 * h * b, x - 0.5 * h * a)
    return z - h * c, y - h * b, x - h * a


@njit(parallel=True, fastmath=True, cache=True)
def _back(q, u, v, w, h, oz, oy, ox):
    o = np.empty_like(q)
    nz, ny, nx = q.shape
    for k in prange(nz):
        for j in range(ny):
            for i in range(nx):
                z, y, x = _trace(u, v, w, k + oz, j + oy, i + ox, h)
                o[k, j, i] = _tri(q, z - oz, y - oy, x - ox)
    return o


@njit(parallel=True, fastmath=True, cache=True)
def _correct(q, q1, u, v, w, h, oz, oy, ox, zero_out):
    """MacCormack: 進めて戻した誤差の半分を引き、元の 8 点の範囲に収める。"""
    o = np.empty_like(q)
    nz, ny, nx = q.shape
    for k in prange(nz):
        for j in range(ny):
            for i in range(nx):
                z, y, x = _trace(u, v, w, k + oz, j + oy, i + ox, -h)
                b = _tri(q1, z - oz, y - oy, x - ox)
                z, y, x = _trace(u, v, w, k + oz, j + oy, i + ox, h)
                z -= oz; y -= oy; x -= ox
                if zero_out and (z < -0.5 or x < -0.5 or z > nz - 0.5 or x > nx - 0.5 or y > ny - 0.5):
                    o[k, j, i] = 0.0
                    continue
                kk = int(min(max(z, 0.0), nz - 1.001)); jj = int(min(max(y, 0.0), ny - 1.001)); ii = int(min(max(x, 0.0), nx - 1.001))
                lo = hi = q[kk, jj, ii]
                for c in range(1, 8):
                    e = q[kk + (c >> 2), jj + ((c >> 1) & 1), ii + (c & 1)]
                    lo = min(lo, e); hi = max(hi, e)
                r = q1[k, j, i] + 0.5 * (q[k, j, i] - b)
                o[k, j, i] = min(max(r, lo), hi)
    return o


@njit(parallel=True, fastmath=True, cache=True)
def _center_vel(u, v, w):
    nz, ny, nx = v.shape[0], u.shape[1], v.shape[2]
    o = np.empty((3, nz, ny, nx), np.float32)
    for k in prange(nz):
        for j in range(ny):
            for i in range(nx):
                o[0, k, j, i] = 0.5 * (u[k, j, i] + u[k, j, i + 1])
                o[1, k, j, i] = 0.5 * (v[k, j, i] + v[k, j + 1, i])
                o[2, k, j, i] = 0.5 * (w[k, j, i] + w[k + 1, j, i])
    return o


@njit(parallel=True, fastmath=True, cache=True)
def _confine(c, dx, eps, mask):
    """渦の補正の力（m/s2）。格子でなまった小さい渦を立て直す。"""
    _, nz, ny, nx = c.shape
    om = np.zeros((4, nz, ny, nx), np.float32)
    s = 0.5 / dx
    for k in prange(1, nz - 1):
        for j in range(1, ny - 1):
            for i in range(1, nx - 1):
                a = s * ((c[2, k, j + 1, i] - c[2, k, j - 1, i]) - (c[1, k + 1, j, i] - c[1, k - 1, j, i]))
                b = s * ((c[0, k + 1, j, i] - c[0, k - 1, j, i]) - (c[2, k, j, i + 1] - c[2, k, j, i - 1]))
                d = s * ((c[1, k, j, i + 1] - c[1, k, j, i - 1]) - (c[0, k, j + 1, i] - c[0, k, j - 1, i]))
                om[0, k, j, i] = a; om[1, k, j, i] = b; om[2, k, j, i] = d
                om[3, k, j, i] = np.sqrt(a * a + b * b + d * d)
    f = np.zeros((3, nz, ny, nx), np.float32)
    for k in prange(2, nz - 2):
        for j in range(2, ny - 2):
            for i in range(2, nx - 2):
                if mask[k, j, i] < 0.01:
                    continue
                gx = om[3, k, j, i + 1] - om[3, k, j, i - 1]
                gy = om[3, k, j + 1, i] - om[3, k, j - 1, i]
                gz = om[3, k + 1, j, i] - om[3, k - 1, j, i]
                g = eps * dx * min(mask[k, j, i] * 4.0, 1.0) / (np.sqrt(gx * gx + gy * gy + gz * gz) + 1e-3)
                f[0, k, j, i] = g * (gy * om[2, k, j, i] - gz * om[1, k, j, i])
                f[1, k, j, i] = g * (gz * om[0, k, j, i] - gx * om[2, k, j, i])
                f[2, k, j, i] = g * (gx * om[1, k, j, i] - gy * om[0, k, j, i])
    return f


@njit(parallel=True, fastmath=True, cache=True)
def _add_force(u, v, w, f, dt):
    _, nz, ny, nx = f.shape
    for k in prange(nz):
        for j in range(ny):
            for i in range(1, nx):
                u[k, j, i] += 0.5 * dt * (f[0, k, j, i - 1] + f[0, k, j, i])
        for j in range(1, ny):
            for i in range(nx):
                v[k, j, i] += 0.5 * dt * (f[1, k, j - 1, i] + f[1, k, j, i])
    for k in prange(1, nz):
        for j in range(ny):
            for i in range(nx):
                w[k, j, i] += 0.5 * dt * (f[2, k - 1, j, i] + f[2, k, j, i])


@njit(parallel=True, fastmath=True, cache=True)
def _div(u, v, w, dx, src):
    o = np.empty_like(src)
    nz, ny, nx = src.shape
    for k in prange(nz):
        for j in range(ny):
            for i in range(nx):
                o[k, j, i] = (u[k, j, i + 1] - u[k, j, i] + v[k, j + 1, i] - v[k, j, i] + w[k + 1, j, i] - w[k, j, i]) / dx - src[k, j, i]
    return o


@njit(parallel=True, fastmath=True, cache=True)
def _sub_grad(u, v, w, p, dx):
    nz, ny, nx = p.shape
    s = 1.0 / dx
    for k in prange(nz):
        for j in range(ny):
            u[k, j, 0] -= s * 2 * p[k, j, 0]
            u[k, j, nx] += s * 2 * p[k, j, nx - 1]
            for i in range(1, nx):
                u[k, j, i] -= s * (p[k, j, i] - p[k, j, i - 1])
        for i in range(nx):
            v[k, 0, i] = 0.0
            v[k, ny, i] += s * 2 * p[k, ny - 1, i]
        for j in range(1, ny):
            for i in range(nx):
                v[k, j, i] -= s * (p[k, j, i] - p[k, j - 1, i])
    for k in prange(nz + 1):
        for j in range(ny):
            for i in range(nx):
                if k == 0:
                    w[k, j, i] -= s * 2 * p[0, j, i]
                elif k == nz:
                    w[k, j, i] += s * 2 * p[nz - 1, j, i]
                else:
                    w[k, j, i] -= s * (p[k, j, i] - p[k - 1, j, i])


@njit(parallel=True, fastmath=True, cache=True)
def resample(q, shape, scale, off):
    """新しい格子の番号 n の所を、古い格子の n * scale + off で読む。外は 0。off と scale は (z, y, x)。"""
    o = np.zeros(shape, np.float32)
    nz, ny, nx = q.shape
    for k in prange(shape[0]):
        z = k * scale[0] + off[0]
        for j in range(shape[1]):
            y = j * scale[1] + off[1]
            for i in range(shape[2]):
                x = i * scale[2] + off[2]
                if z < -0.5 or x < -0.5 or z > nz - 0.5 or x > nx - 0.5 or y < -1.0 or y > ny - 0.5:
                    continue
                o[k, j, i] = _tri(q, z, y, x)
    return o


@njit(parallel=True, fastmath=True, cache=True)
def sample_tile(tex, shape, org, dx, freq, ofs):
    """繰り返す立体（3 成分 [n, n, n, 3]）を、ワールドの位置で読む。戻りは (3, z, y, x)。"""
    n = tex.shape[0]
    o = np.empty((3, shape[0], shape[1], shape[2]), np.float32)
    for k in prange(shape[0]):
        for j in range(shape[1]):
            for i in range(shape[2]):
                x = ((org[0] + (i + 0.5) * dx) * freq + ofs[0]) * n
                y = ((org[1] + (j + 0.5) * dx) * freq + ofs[1]) * n
                z = ((org[2] + (k + 0.5) * dx) * freq + ofs[2]) * n
                x0 = np.floor(x); y0 = np.floor(y); z0 = np.floor(z)
                fx = x - x0; fy = y - y0; fz = z - z0
                a = int(x0) % n; b = int(y0) % n; c = int(z0) % n
                a1 = (a + 1) % n; b1 = (b + 1) % n; c1 = (c + 1) % n
                for m in range(3):
                    lo = (tex[c, b, a, m] * (1 - fx) + tex[c, b, a1, m] * fx) * (1 - fy) + (tex[c, b1, a, m] * (1 - fx) + tex[c, b1, a1, m] * fx) * fy
                    hi = (tex[c1, b, a, m] * (1 - fx) + tex[c1, b, a1, m] * fx) * (1 - fy) + (tex[c1, b1, a, m] * (1 - fx) + tex[c1, b1, a1, m] * fx) * fy
                    o[m, k, j, i] = lo * (1 - fz) + hi * fz
    return o


def noise_tile(seed, n=64, lo=2.0, hi=12.0, slope=-1.4):
    """渦だけの雑音（発散 0、全方向に繰り返す、実効値 1）。lo..hi = 1 周に入る波の数。"""
    rng = np.random.default_rng(seed)
    k = np.fft.fftfreq(n, 1.0 / n)
    kz, ky, kx = np.meshgrid(k, k, k, indexing="ij")
    kk = np.sqrt(kx * kx + ky * ky + kz * kz)
    amp = np.where((kk >= lo) & (kk <= hi), np.maximum(kk, 1e-6) ** (slope - 1.0), 0.0)
    pot = [np.fft.fftn(rng.standard_normal((n, n, n))) * amp for _ in range(3)]
    cx = 1j * (ky * pot[2] - kz * pot[1]); cy = 1j * (kz * pot[0] - kx * pot[2]); cz = 1j * (kx * pot[1] - ky * pot[0])
    o = np.stack([np.fft.ifftn(c).real for c in (cx, cy, cz)], -1)
    return (o / np.sqrt((o ** 2).mean())).astype(F32)


class Gas:
    """scalars = 運ぶ量の名前。self.q[名前] が [z, y, x]。"""

    def __init__(self, n, dx, scalars):
        self.nz, self.ny, self.nx = n
        self.dx = float(dx)
        self.t = 0.0
        self.q = {s: np.zeros(n, F32) for s in scalars}
        self.u = np.zeros((self.nz, self.ny, self.nx + 1), F32)
        self.v = np.zeros((self.nz, self.ny + 1, self.nx), F32)
        self.w = np.zeros((self.nz + 1, self.ny, self.nx), F32)
        self._eig()
        # 開いた面の近くで速度を弱める（外から吹き込む流れが育って発散するのを止める）
        def ramp(m, both):
            i = np.arange(m, dtype=F32); d = np.minimum(i, m - 1 - i) if both else m - 1 - i
            return 1.0 - 0.12 * np.clip(1 - d / 8.0, 0, 1) ** 2
        self.sponge = [(ramp(a.shape[0], True)[:, None, None] * ramp(a.shape[1], False)[None, :, None] * ramp(a.shape[2], True)[None, None, :]).astype(F32)
                       for a in (self.u, self.v, self.w)]

    def _eig(self):
        ex = -4 * np.sin(np.pi * (np.arange(self.nx) + 1) / (2 * self.nx)) ** 2
        ez = -4 * np.sin(np.pi * (np.arange(self.nz) + 1) / (2 * self.nz)) ** 2
        ey = -4 * np.sin(np.pi * (np.arange(self.ny) + 0.5) / (2 * self.ny)) ** 2
        self.eig = (ez[:, None, None] + ey[None, :, None] + ex[None, None, :]).astype(F32)

    @property
    def org(self):   # 箱の角（m）。x と z は原点が真ん中
        return np.array([-0.5 * self.nx * self.dx, 0.0, -0.5 * self.nz * self.dx])

    def centers(self):
        o = self.org
        x = (o[0] + (np.arange(self.nx) + 0.5) * self.dx).astype(F32)
        y = ((np.arange(self.ny) + 0.5) * self.dx).astype(F32)
        z = (o[2] + (np.arange(self.nz) + 0.5) * self.dx).astype(F32)
        return x[None, None, :], y[None, :, None], z[:, None, None]

    def project(self, src):
        d = _div(self.u, self.v, self.w, F32(self.dx), src)
        h = sf.dstn(d, type=2, axes=(0, 2), norm="ortho", workers=-1, overwrite_x=True)
        h = sf.dct(h, type=4, axis=1, norm="ortho", workers=-1, overwrite_x=True)
        h *= self.dx * self.dx / self.eig
        h = sf.dct(h, type=4, axis=1, norm="ortho", workers=-1, overwrite_x=True)
        p = sf.idstn(h, type=2, axes=(0, 2), norm="ortho", workers=-1, overwrite_x=True).astype(F32)
        _sub_grad(self.u, self.v, self.w, p, F32(self.dx))

    def advect(self, dt):
        u, v, w = self.u, self.v, self.w
        h = F32(dt / self.dx)
        for s, a in self.q.items():
            self.q[s] = _correct(a, _back(a, u, v, w, h, 0.0, 0.0, 0.0), u, v, w, h, 0.0, 0.0, 0.0, True)
        n = [_correct(a, _back(a, u, v, w, h, *o), u, v, w, h, *o, False)
             for a, o in ((u, (0.0, 0.0, -0.5)), (v, (0.0, -0.5, 0.0)), (w, (-0.5, 0.0, 0.0)))]
        self.u, self.v, self.w = (a * b for a, b in zip(n, self.sponge))

    def center_vel(self):
        return _center_vel(self.u, self.v, self.w)

    def add_force(self, f, dt):
        _add_force(self.u, self.v, self.w, f.astype(F32, copy=False), F32(dt))

    def confine(self, eps, mask):
        return _confine(self.center_vel(), F32(self.dx), F32(eps), mask)

    def max_speed(self):
        return float(max(np.abs(self.u).max(), np.abs(self.v).max(), np.abs(self.w).max()))

    def near_edge(self, name, th, margin):
        a = self.q[name]; m = max(2, int(margin * self.nx))
        return float(max(a[:m].max(), a[-m:].max(), a[:, :, :m].max(), a[:, :, -m:].max(), a[:, -m:].max())) > th

    def grow(self, k):
        """箱を k 倍に広げる（格子の数は同じ）。"""
        old = self.dx
        self.dx = old * k
        def re(a, sx, sy, sz):   # s* = 面に置いた軸は 1
            n = a.shape
            # 中心の座標（x, z は箱の真ん中が 0、y は床が 0）
            o = lambda m, s: ((0.0 if s else 0.5) - 0.5 * (m - s)) * k + 0.5 * (m - s) - (0.0 if s else 0.5)
            oy = 0.0 if sy else 0.5 * k - 0.5
            return resample(a, n, (k, k, k), (o(n[0], sz), oy, o(n[2], sx)))
        self.q = {s: re(a, 0, 0, 0) for s, a in self.q.items()}
        self.u, self.v, self.w = re(self.u, 1, 0, 0), re(self.v, 0, 1, 0), re(self.w, 0, 0, 1)


@njit(parallel=True, fastmath=True)
def _march_dir(S, L, step, reach):
    """各点から向き L（z, y, x）へ進んだ濃さの積み重ね（格子の数の単位）。"""
    nz, ny, nx = S.shape
    o = np.zeros(S.shape, np.float32)
    for k in prange(nz):
        for j in range(ny):
            for i in range(nx):
                s = 0.0; r = 0.7 * step
                while r < reach:
                    z = k + L[0] * r; y = j + L[1] * r; x = i + L[2] * r
                    if z < 0 or y < 0 or x < 0 or z > nz - 1 or y > ny - 1 or x > nx - 1:
                        break
                    s += _tri(S, z, y, x) * step
                    r += step
                o[k, j, i] = s
    return o


def sky_visible(S, dx, sigma, res=2):
    """空の見え方 0..1（上と、斜め 4 方向と、横 4 方向の、煙に遮られない割合）。煙と土煙の陰影として .uvol の温度の欄に入れる。"""
    from scipy.ndimage import zoom
    a = S[:S.shape[0] // res * res, :S.shape[1] // res * res, :S.shape[2] // res * res]
    a = a.reshape(a.shape[0] // res, res, a.shape[1] // res, res, a.shape[2] // res, res).mean((1, 3, 5)).astype(np.float32)
    o = np.zeros_like(a); tw = 0.0
    for d, w in [((0, 1, 0), 1.0)] + [((sz * 0.6, 0.75, sx * 0.6), 0.6) for sz, sx in ((1, 1), (1, -1), (-1, 1), (-1, -1))] + [((sz, 0.15, sx), 0.25) for sz, sx in ((1, 0), (-1, 0), (0, 1), (0, -1))]:
        v = np.array(d, np.float32); v /= np.linalg.norm(v)
        o += w * np.exp(-sigma * dx * res * _march_dir(a, v, 1.0, 40.0)); tw += w
    o = zoom(o / tw, res, order=1, mode="nearest", grid_mode=True)
    r = np.ones(S.shape, np.float32)
    r[:o.shape[0], :o.shape[1], :o.shape[2]] = o
    return r
