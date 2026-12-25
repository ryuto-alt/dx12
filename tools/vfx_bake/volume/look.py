"""計算の結果（blast.py / explosion.py の .npz）を、エンジンを使わずに GPU で描いて見る。形と時間の作りを決めるための道具。
  python look.py DIR out.png --times 0.1,0.3,... [--cam 0,1.7,-8] [--at 0,2.5,0] [--size 960 540] [--day] [--cols 4]
光の格子（τ）+ 多重散乱 3 段 + 温度を光に直した発光。docs/VFX_CINEMA.md の 2 章と同じ考え方。
"""
import argparse
import glob
import os

import numpy as np
import torch
import torch.nn.functional as F
from PIL import Image

import gasgpu as gg
from gasgpu import DEV, samp, smooth


def temp(T, mode):
    """up = 2 倍へ広げてぼかす（3 次の補間の代わり）、half = 半分の格子のままぼかす（ゲーム用の .uvol と同じ）、raw = そのまま"""
    if mode == "up":
        T = gg.soft(F.interpolate(T[None, None], scale_factor=2, mode="trilinear")[0, 0])
    elif mode == "half":
        T = 0.5 * (T + gg.soft(T))
    return T[None]


def load(f, mode="up"):
    d = np.load(f)
    g = lambda k: torch.as_tensor(d[k].astype(np.float32), device=DEV)
    return dict(t=float(d["t"]), box=d["box"].astype(float), S=g("S")[None], T=temp(g("T"), mode), G=g("G")[None] if "G" in d else None, E=g("E")[None] if "E" in d else None)


def at(Q, box, x, y, z):   # ワールドの位置で読む。箱の外は 0
    n = Q.shape[1:]
    p = [((c - box[a]) / (box[a + 3] - box[a])) for a, c in ((2, z), (1, y), (0, x))]
    ok = (p[0] > 0) & (p[0] < 1) & (p[1] > 0) & (p[1] < 1) & (p[2] > 0) & (p[2] < 1)
    return samp(Q, *[c * m - 0.5 for c, m in zip(p, n)]) * ok


def dens(s):
    return smooth(0.03, 0.42, s) * (0.25 + 0.75 * s.clamp(0, 1))


def fire(T):
    h = ((T - 0.30) / 0.80).clamp(0, 1.15)
    e = 0.55 * h + 11.0 * h ** 3.6
    return torch.stack((e, e * (0.045 + 0.52 * h ** 1.35), e * (0.003 + 0.34 * h ** 3.4)))


def tau_grid(fr, L, sigma, m=112, steps=72):
    b = fr["box"]; o = [np.linspace(b[a], b[a + 3], m + 1) for a in range(3)]
    c = [torch.as_tensor(0.5 * (v[1:] + v[:-1]), device=DEV, dtype=torch.float32) for v in o]
    z, y, x = torch.meshgrid(c[2], c[1], c[0], indexing="ij")
    ln = 0.9 * float(np.linalg.norm(np.array(b[3:]) - np.array(b[:3])))
    q = F.avg_pool3d(fr["S"][None], 2)[0]
    s, last = torch.zeros((m, m, m), device=DEV), 0.0
    for i in range(steps):       # 近くは細かく、遠くは粗く
        r = ln * ((i + 1) / steps) ** 2; mid = 0.5 * (r + last)
        s += dens(at(q, b, x + L[0] * mid, y + L[1] * mid, z + L[2] * mid)[0]) * (sigma * (r - last)); last = r
    return s[None]


SOIL = [0.165, 0.125, 0.088]      # 湿った土


def hg(c, g):
    return (1 - g * g) / (1 + g * g - 2 * g * c) ** 1.5 / (4 * np.pi)


def render(fr, W, H, cam, tgt, day, sigma=15.0, fov=60.0, step=0.014):
    cam, tgt = np.array(cam, float), np.array(tgt, float)
    f = tgt - cam; f /= np.linalg.norm(f)
    r = np.array([f[2], 0, -f[0]]); r /= np.linalg.norm(r); u = np.cross(f, r)
    th = np.tan(np.radians(fov) / 2)
    px = (torch.arange(W, device=DEV, dtype=torch.float32) + 0.5) / W * 2 - 1
    py = 1 - (torch.arange(H, device=DEV, dtype=torch.float32) + 0.5) / H * 2
    d = torch.stack([f[a] + r[a] * px[None] * th * W / H + u[a] * py[:, None] * th for a in range(3)])
    d = d / d.norm(dim=0, keepdim=True)
    L = np.array([0.55, 0.72, -0.42]) if day else np.array([-0.55, 0.62, -0.56]); L /= np.linalg.norm(L)
    sun = torch.tensor([5.2, 4.7, 4.0] if day else [0.10, 0.13, 0.20], device=DEV)[:, None, None]
    sky = torch.tensor([0.42, 0.58, 0.85] if day else [0.020, 0.030, 0.052], device=DEV)[:, None, None]
    b = fr["box"]
    tl, tu = tau_grid(fr, L, sigma), tau_grid(fr, np.array([0, 1.0, 0]), sigma, steps=48)
    # 背景: 床と空。床には煙の影と火の光
    up = d[1].clamp(min=0)
    bg = sky * (0.55 + 0.9 * up) if day else torch.tensor([0.004, 0.008, 0.018], device=DEV)[:, None, None] * (1 + up)
    tf = torch.where(d[1] < -1e-4, -cam[1] / d[1], torch.full_like(d[1], 1e6))
    fx, fz = cam[0] + d[0] * tf, cam[2] + d[2] * tf
    e = fr["G"] if fr["G"] is not None else fr["T"] * 0
    flo = torch.zeros_like(fx)
    if fr["G"] is not None:
        g = F.adaptive_avg_pool3d(e[None], (6, 6, 6))[0, 0]
        vol = float(np.prod(np.array(b[3:]) - np.array(b[:3]))) / 216
        for k in range(6):
            for j in range(6):
                for i in range(6):
                    p = [b[a] + (b[a + 3] - b[a]) * (q + 0.5) / 6 for a, q in zip(range(3), (i, j, k))]
                    r2 = (fx - p[0]) ** 2 + p[1] ** 2 + (fz - p[2]) ** 2 + 0.05
                    flo += float(g[k, j, i]) * vol * p[1] / r2 ** 1.5
    sh = torch.exp(-samp_box(tl, b, fx, torch.full_like(fx, b[1] + 0.02), fz, L))
    floor = 0.32 * (sun * (L[1] / np.pi) * sh + sky * 0.8) + torch.tensor([1.0, 0.42, 0.13], device=DEV)[:, None, None] * flo * 2.2
    fog = torch.exp(-tf / 40)
    bg = torch.where(tf < 1e5, floor * fog + bg * (1 - fog), bg)
    # 立体
    iv = [1.0 / torch.where(d[a].abs() < 1e-6, torch.full_like(d[a], 1e-6), d[a]) for a in range(3)]
    n = [torch.minimum((b[a] - cam[a]) * iv[a], (b[a + 3] - cam[a]) * iv[a]) for a in range(3)]
    q = [torch.maximum((b[a] - cam[a]) * iv[a], (b[a + 3] - cam[a]) * iv[a]) for a in range(3)]
    t0 = torch.stack(n).amax(0).clamp(min=0.05); t1 = torch.minimum(torch.stack(q).amin(0), tf)
    N = int(min(float((t1 - t0).amax().clamp(min=0)) / step, 900)) + 1
    C, Tr = torch.zeros((3, H, W), device=DEV), torch.ones((H, W), device=DEV)
    cs = d[0] * L[0] + d[1] * L[1] + d[2] * L[2]
    alb = torch.tensor([0.46, 0.43, 0.41] if day else [0.42, 0.41, 0.42], device=DEV)[:, None, None]
    soot, soil = 0.10, torch.tensor(SOIL, device=DEV)[:, None, None]      # 煤は暗い灰、土は茶
    ph = [0.72 * hg(cs, 0.7 * 0.5 ** k) + 0.28 * hg(cs, -0.2 * 0.5 ** k) for k in range(3)]
    dx = (b[3] - b[0]) / fr["S"].shape[3]
    for i in range(N):
        t = t0 + (i + 0.5) * step
        x, y, z = cam[0] + d[0] * t, cam[1] + d[1] * t, cam[2] + d[2] * t
        x, y, z = x[None], y[None], z[None]
        s = at(fr["S"], b, x, y, z)[0, 0]
        k = dens(s) * (t < t1)
        if not bool((k > 0.001).any()):
            continue
        T = at(fr["T"], b, x, y, z)[0, 0]
        st = k * sigma
        near = sum(dens(at(fr["S"], b, x + L[0] * o, y + L[1] * o, z + L[2] * o)[0, 0]) * w for o, w in ((1.2 * dx, 1.6 * dx), (3.2 * dx, 2.6 * dx))) * sigma
        far = at(tl, b, x + L[0] * 4.5 * dx, y + L[1] * 4.5 * dx, z + L[2] * 4.5 * dx)[0, 0]
        tau = near + far
        upt = at(tu, b, x, y, z)[0, 0]
        ms = sum(0.5 ** a * ph[a] * torch.exp(-(0.5 ** a) * tau) for a in range(3)) * (4 * np.pi) * 0.30
        amb = 0.75 * torch.exp(-0.55 * upt) * torch.exp(-0.8 * near) + 0.25 * torch.exp(-0.15 * upt)
        glow = at(e, b, x, y, z)[0, 0]
        al = alb if fr["E"] is None else alb * soot + (soil - alb * soot) * at(fr["E"], b, x, y, z)[0, 0].clamp(0, 1)
        src = al * (sun * ms + sky * amb * 0.9 + torch.tensor([1.0, 0.33, 0.075], device=DEV)[:, None, None] * glow * 5.0) + fire(T)
        a = 1 - torch.exp(-st * step)
        C += Tr * a * src
        Tr = Tr * (1 - a)
        if float(Tr.amax()) < 0.01:
            break
    img = (C + Tr * bg) * (0.62 if day else 1.0)
    img = (img * (2.51 * img + 0.03)) / (img * (2.43 * img + 0.59) + 0.14)
    img = img.clamp(0, 1) ** (1 / 2.2)
    return (img.permute(1, 2, 0) * 255 + 0.5).byte().cpu().numpy()


def samp_box(tl, b, x, y, z, L):
    """床の点から光へ向かう線が箱に入る所の τ。"""
    k = torch.linspace(0, 1, 24, device=DEV)
    o = torch.zeros_like(x)
    for a in k:                       # 線に沿って読んだ最大（箱に入った所の τ が一番大きい）
        h = float(a) * (b[4] - b[1])
        o = torch.maximum(o, at(tl, b, (x + L[0] / L[1] * h)[None], (y + h)[None], (z + L[2] / L[1] * h)[None])[0, 0])
    return o


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("src"); ap.add_argument("out")
    ap.add_argument("--times", default="0.05,0.1,0.15,0.2,0.3,0.45,0.6,0.9,1.2,1.6,2.1,3.0")
    ap.add_argument("--cam", default="0,1.7,-8"); ap.add_argument("--at", default="0,2.5,0")
    ap.add_argument("--size", type=int, nargs=2, default=(640, 360)); ap.add_argument("--cols", type=int, default=4)
    ap.add_argument("--soil", type=float, nargs=3, default=SOIL); ap.add_argument("--temp", choices=("up", "half", "raw"), default="up"); ap.add_argument("--day", action="store_true"); ap.add_argument("--sigma", type=float, default=15.0)
    a = ap.parse_args()
    SOIL = a.soil
    fs = sorted(glob.glob(os.path.join(a.src, "f*.npz")))
    ts = np.array([float(np.load(f)["t"]) for f in fs])
    v = lambda s: [float(c) for c in s.split(",")]
    im = []
    with torch.no_grad():
        for t in v(a.times):
            if t > ts[-1] + 0.05:
                break
            im.append(render(load(fs[int(np.abs(ts - t).argmin())], a.temp), *a.size, v(a.cam), v(a.at), a.day, a.sigma))
    c = min(a.cols, len(im)); r = -(-len(im) // c)
    o = np.zeros((r * a.size[1], c * a.size[0], 3), np.uint8)
    for i, m in enumerate(im):
        o[i // c * a.size[1]:(i // c + 1) * a.size[1], i % c * a.size[0]:(i % c + 1) * a.size[0]] = m
    Image.fromarray(o).save(a.out)
