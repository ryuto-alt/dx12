"""3D の気体の計算の GPU 版（PyTorch の CUDA）。gas3d.py と同じ約束: a[z, y, x]、y が上、床は壁、側面と天井は開いている。速度は面（MAC 格子）、m と秒。

- 移流は MacCormack。まわりの値からはみ出した所だけ semi-Lagrangian の値に戻す
- 圧力は固有関数（x と z は DST-II、y は DCT-IV）の行列を掛けて直に解く。反復の残りが無いので、multigrid の V サイクルより正確で、GPU では行列の積なので速い
- 乱数は numpy の種つきだけ。同じ GPU とドライバーなら毎回同じ結果になる
"""
import numpy as np
import torch
import torch.nn.functional as F

DEV = "cuda" if torch.cuda.is_available() else "cpu"
SLAB = 48


def ten(a):
    return torch.as_tensor(np.asarray(a, np.float32), device=DEV)


def smooth(a, b, x):
    if torch.is_tensor(x):
        t = ((x - a) / (b - a)).clamp(0, 1)
    else:
        t = min(max((x - a) / (b - a), 0.0), 1.0)
    return t * t * (3 - 2 * t)


def samp(Q, z, y, x, mode="bilinear"):
    """Q [C, D, H, W] を番号の位置（中心 = 整数）で読む。外は端の値。"""
    d, h, w = Q.shape[1:]
    g = torch.stack((x * (2.0 / (w - 1)) - 1, y * (2.0 / (h - 1)) - 1, z * (2.0 / (d - 1)) - 1), -1)
    return F.grid_sample(Q[None], g[None], mode=mode, padding_mode="border", align_corners=True)[0]


def index(shape, z0, z1, o=(0.0, 0.0, 0.0)):
    z = torch.arange(z0, z1, device=DEV, dtype=torch.float32)[:, None, None] + o[0]
    y = torch.arange(shape[1], device=DEV, dtype=torch.float32)[None, :, None] + o[1]
    x = torch.arange(shape[2], device=DEV, dtype=torch.float32)[None, None, :] + o[2]
    s = (z1 - z0, shape[1], shape[2])
    return z.expand(s), y.expand(s), x.expand(s)


def trace(V, z, y, x, h):
    """V [3(xyz), ...] = セルの真ん中の速度。中点法で h = dt/dx だけ戻る（負なら進む）。"""
    a = samp(V, z, y, x)
    a = samp(V, z - 0.5 * h * a[2], y - 0.5 * h * a[1], x - 0.5 * h * a[0])
    return z - h * a[2], y - h * a[1], x - h * a[0]


def advect(Q, V, h, o=(0.0, 0.0, 0.0)):
    """MacCormack。Q の全部の成分で、戻る位置の計算を 1 回にまとめる。結果は Q に書く。"""
    n = Q.shape[1:]
    hat, hi, lo = torch.empty_like(Q), torch.empty_like(Q, dtype=torch.float16), torch.empty_like(Q, dtype=torch.float16)
    for a in range(0, n[0], SLAB):
        b = min(a + SLAB, n[0])
        z, y, x = trace(V, *index(n, a, b, o), h)
        hat[:, a:b] = samp(Q, z - o[0], y - o[1], x - o[2])
    for i in range(len(Q)):
        P = F.pad(Q[None, i:i + 1], (0, 1, 0, 1, 0, 1), mode="replicate")
        hi[i] = F.max_pool3d(P, 2, 1)[0, 0]
        lo[i] = F.max_pool3d(P.neg_(), 2, 1)[0, 0].neg_()
        del P
    out = torch.empty_like(Q)
    for a in range(0, n[0], SLAB):
        b = min(a + SLAB, n[0])
        p = index(n, a, b, o)
        z, y, x = trace(V, *p, -h)
        r = hat[:, a:b] + 0.5 * (Q[:, a:b] - samp(hat, z - o[0], y - o[1], x - o[2]))
        z, y, x = trace(V, *p, h)
        z, y, x = (c.sub(d).clamp(0, m - 1).floor().long() for c, d, m in zip((z, y, x), o, n))
        k = (z * n[1] + y) * n[2] + x
        for i in range(len(Q)):
            q = r[i]
            bad = (q > hi[i].flatten()[k]) | (q < lo[i].flatten()[k])
            out[i, a:b] = torch.where(bad, hat[i, a:b], q)
    return out


def noise_tile(seed, n=64, lo=2.0, hi=12.0, slope=-1.4):
    """渦だけの雑音（発散 0、全方向に繰り返す、実効値 1）。[3, n+1, n+1, n+1]（端を 1 つ重ねてある）。"""
    rng = np.random.default_rng(seed)
    k = np.fft.fftfreq(n, 1.0 / n)
    kz, ky, kx = np.meshgrid(k, k, k, indexing="ij")
    kk = np.sqrt(kx * kx + ky * ky + kz * kz)
    amp = np.where((kk >= lo) & (kk <= hi), np.maximum(kk, 1e-6) ** (slope - 1.0), 0.0)
    pot = [np.fft.fftn(rng.standard_normal((n, n, n))) * amp for _ in range(3)]
    o = np.stack([np.fft.ifftn(1j * c).real for c in (ky * pot[2] - kz * pot[1], kz * pot[0] - kx * pot[2], kx * pot[1] - ky * pot[0])])
    o = o / np.sqrt((o ** 2).mean())
    return ten(np.pad(o, ((0, 0), (0, 1), (0, 1), (0, 1)), mode="wrap"))


def soft(a, k=1):
    """1-2-1 のぼかしを k 回。"""
    for _ in range(k):
        for ax in range(3):
            m = a.shape[ax]
            b = 0.5 * a
            b.narrow(ax, 1, m - 1).add_(a.narrow(ax, 0, m - 1), alpha=0.25); b.narrow(ax, 0, m - 1).add_(a.narrow(ax, 1, m - 1), alpha=0.25)
            a = b
    return a


class Gas:
    def __init__(self, n, dx, names):
        self.nz, self.ny, self.nx = n
        self.dx, self.t, self.names = float(dx), 0.0, tuple(names)
        self.ox = 0.0                       # 箱の中心の x（風下へ流れる煙を追う）
        z = lambda *s: torch.zeros(s, device=DEV)
        self.Q = z(len(names), *n)
        self.u, self.v, self.w = z(self.nz, self.ny, self.nx + 1), z(self.nz, self.ny + 1, self.nx), z(self.nz + 1, self.ny, self.nx)
        # 模様の座標 2 組（半分の格子）。値は「いまここにある気体が、作り直したときに居た場所 - いまの場所」（m）
        self.C = z(6, self.nz // 2, self.ny // 2, self.nx // 2)
        self.Ct = [0.0, 0.0]
        self._mats()

    def __getitem__(self, k):
        return self.Q[self.names.index(k)]

    def __setitem__(self, k, a):
        self.Q[self.names.index(k)] = a

    def _mats(self):
        def dst2(m):
            j, k = np.arange(m)[None], np.arange(m)[:, None]
            a = np.sqrt(2 / m) * np.sin(np.pi * (k + 1) * (2 * j + 1) / (2 * m)); a[-1] /= np.sqrt(2)
            return ten(a)
        def dct4(m):
            j, k = np.arange(m)[None], np.arange(m)[:, None]
            return ten(np.sqrt(2 / m) * np.cos(np.pi * (2 * k + 1) * (2 * j + 1) / (4 * m)))
        self.mx, self.mz, self.my = dst2(self.nx), dst2(self.nz), dct4(self.ny)
        e = lambda m, s: -4 * np.sin(np.pi * (np.arange(m) + s) / (2 * m)) ** 2
        self.eig = ten(1.0 / (e(self.nz, 1)[:, None, None] + e(self.ny, 0.5)[None, :, None] + e(self.nx, 1)[None, None, :]))
        def ramp(m, both):
            i = np.arange(m); d = np.minimum(i, m - 1 - i) if both else m - 1 - i
            return ten(1.0 - 0.12 * np.clip(1 - d / 8.0, 0, 1) ** 2)
        self.sponge = [(ramp(a.shape[0], True)[:, None, None], ramp(a.shape[1], False)[None, :, None], ramp(a.shape[2], True)[None, None, :]) for a in (self.u, self.v, self.w)]

    def centers(self, s=1):
        d = self.dx * s
        c = lambda m, mid: (torch.arange(m // s, device=DEV, dtype=torch.float32) + 0.5) * d - (0.5 * m * self.dx if mid else 0.0)
        return c(self.nx, True)[None, None, :] + self.ox, c(self.ny, False)[None, :, None], c(self.nz, True)[:, None, None]

    def tile(self, tex, freq, ofs, drift=0.0, rows=None):
        """繰り返す雑音をワールドの位置で読む [3, z, y, x]。drift = 模様が昇った高さ m。"""
        m = tex.shape[1] - 1
        X, Y, Z = self.centers()
        s = (self.nz, self.ny, self.nx)
        o = torch.empty((3,) + s, device=DEV, dtype=torch.float16)
        for a in range(0, self.nz, SLAB):
            b = min(a + SLAB, self.nz)
            p = [(torch.remainder(c * freq + f, 1.0) * m).expand(b - a, self.ny, self.nx) for c, f in ((Z[a:b], ofs[2]), (Y - drift, ofs[1]), (X, ofs[0]))]
            o[:, a:b] = samp(tex, *p)
        return o

    def project(self, src):
        dx = self.dx
        d = (self.u[:, :, 1:] - self.u[:, :, :-1] + self.v[:, 1:] - self.v[:, :-1] + self.w[1:] - self.w[:-1]) / dx - src
        s = d.shape
        fz = lambda m, a: (m @ a.reshape(s[0], -1)).reshape(s)
        d = fz(self.mz, torch.matmul(self.my, d @ self.mx.T))
        d *= self.eig; d *= dx * dx
        p = fz(self.mz.T, torch.matmul(self.my, d)) @ self.mx
        del d
        k = 1.0 / dx
        self.u[:, :, 1:-1] -= k * (p[:, :, 1:] - p[:, :, :-1]); self.u[:, :, 0] -= 2 * k * p[:, :, 0]; self.u[:, :, -1] += 2 * k * p[:, :, -1]
        self.v[:, 1:-1] -= k * (p[:, 1:] - p[:, :-1]); self.v[:, 0] = 0; self.v[:, -1] += 2 * k * p[:, -1]
        self.w[1:-1] -= k * (p[1:] - p[:-1]); self.w[0] -= 2 * k * p[0]; self.w[-1] += 2 * k * p[-1]

    def center_vel(self):
        return torch.stack((0.5 * (self.u[:, :, 1:] + self.u[:, :, :-1]), 0.5 * (self.v[:, 1:] + self.v[:, :-1]), 0.5 * (self.w[1:] + self.w[:-1])))

    def add_force(self, f, dt):
        self.u[:, :, 1:-1] += 0.5 * dt * (f[0][:, :, 1:] + f[0][:, :, :-1])
        self.v[:, 1:-1] += 0.5 * dt * (f[1][:, 1:] + f[1][:, :-1])
        self.w[1:-1] += 0.5 * dt * (f[2][1:] + f[2][:-1])

    def advect(self, dt, period=0.6):
        V, h = self.center_vel(), dt / self.dx
        self.Q = advect(self.Q, V, h)
        n = [advect(a[None], V, h, o)[0] for a, o in ((self.u, (0.0, 0.0, -0.5)), (self.v, (0.0, -0.5, 0.0)), (self.w, (-0.5, 0.0, 0.0)))]
        for a, (p, q, r) in zip(n, self.sponge):
            a *= p; a *= q; a *= r
        self.u, self.v, self.w = n
        # 模様の座標。半分の格子で、流れに乗せる。2 組を period の半分ずらして 0 へ作り直す
        W = F.avg_pool3d(V[None], 2)[0]; hh = 0.5 * h
        z, y, x = index(W.shape[1:], 0, W.shape[1])
        a, b, c = trace(W, z, y, x, hh)
        d2 = 2 * self.dx
        self.C = samp(self.C, a, b, c) + torch.stack((c - x, b - y, a - z)).repeat(2, 1, 1, 1) * d2
        for i in (0, 1):
            ph = int(np.floor((self.t + dt) / period + 0.5 * i))
            if ph != self.Ct[i]:
                self.Ct[i] = ph; self.C[3 * i:3 * i + 3] = 0

    def confine(self, eps, mask):
        if eps <= 0:
            return torch.zeros((3,) + mask.shape, device=DEV)
        V, s = self.center_vel(), 0.5 / self.dx
        d = lambda a, ax: (torch.roll(a, -1, ax) - torch.roll(a, 1, ax))
        ox = s * (d(V[2], 1) - d(V[1], 0)); oy = s * (d(V[0], 0) - d(V[2], 2)); oz = s * (d(V[1], 2) - d(V[0], 1))
        del V
        m = torch.sqrt(ox * ox + oy * oy + oz * oz)
        gx, gy, gz = d(m, 2), d(m, 1), d(m, 0)
        g = eps * self.dx * (mask * 4).clamp(max=1) / (torch.sqrt(gx * gx + gy * gy + gz * gz) + 1e-3)
        del m
        f = torch.stack((g * (gy * oz - gz * oy), g * (gz * ox - gx * oz), g * (gx * oy - gy * ox)))
        f[:, :2] = 0; f[:, -2:] = 0; f[:, :, :1] = 0; f[:, :, -2:] = 0; f[:, :, :, :2] = 0; f[:, :, :, -2:] = 0
        return f

    def calm(self, c):
        """格子 2〜3 個分の細かすぎる波だけを消す（4 階差分）。格子に沿った筋を防ぐ。8 個分より大きい渦はほぼそのまま。"""
        for a in (self.u, self.v, self.w):
            for ax in range(3):
                m = a.shape[ax]
                n = lambda i: a.narrow(ax, i, m - 4)
                a.narrow(ax, 2, m - 4).sub_((n(0) - 4 * n(1) + 6 * n(2) - 4 * n(3) + n(4)) * (c / 16))

    def max_speed(self):
        return float(torch.stack([a.abs().max() for a in (self.u, self.v, self.w)]).max())

    def near_edge(self, name, th, margin):
        a, m = self[name], max(2, int(margin * self.nx))
        return float(torch.stack([a[:m].max(), a[-m:].max(), a[:, :, :m].max(), a[:, :, -m:].max(), a[:, -m:].max()]).max()) > th

    def follow(self, k):
        """箱を x へ k 格子（4 の倍数、正）動かす。"""
        def mv(a, s):
            b = torch.zeros_like(a); b[..., :-s] = a[..., s:]
            return b
        self.Q, self.C, self.u, self.v, self.w = mv(self.Q, k), mv(self.C, k // 2), mv(self.u, k), mv(self.v, k), mv(self.w, k)
        self.ox += k * self.dx

    def grow(self, k):
        """箱を k 倍に広げる（格子の数は同じ）。"""
        self.dx *= k
        def re(A, sz, sy, sx):   # s* = 面に置いた軸は 1
            n, o = A.shape[1:], torch.zeros_like(A)
            f = lambda m, s: ((0.0 if s else 0.5) - 0.5 * (m - s)) * k + 0.5 * (m - s) - (0.0 if s else 0.5)
            oy = 0.0 if sy else 0.5 * k - 0.5
            for a in range(0, n[0], SLAB):
                b = min(a + SLAB, n[0])
                z, y, x = index(n, a, b)
                z, y, x = z * k + f(n[0], sz), y * k + oy, x * k + f(n[2], sx)
                out = (z < -0.5) | (x < -0.5) | (z > n[0] - 0.5) | (x > n[2] - 0.5) | (y > n[1] - 0.5)
                o[:, a:b] = samp(A, z, y, x).masked_fill(out, 0)
            return o
        self.Q = re(self.Q, 0, 0, 0); self.C = re(self.C, 0, 0, 0)
        self.u, self.v, self.w = re(self.u[None], 0, 0, 1)[0], re(self.v[None], 0, 1, 0)[0], re(self.w[None], 1, 0, 0)[0]
