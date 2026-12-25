"""炎の壁（p_fire_wall）の計算。床の細長い燃え床から燃える気体が昇り続け、舌に裂けて黒煙に変わる。gasgpu.py（GPU）を使う。
  python firewall.py --out DIR [--dx 0.02] [--set 名前=値 ...]          計算して、継ぎ目の無い 1 周ぶんの .npz を書く
  python pack2.py DIR out.uvol --n 176 160 80 --floor 0.05              .uvol 版 2 へ
  python firewall.py --period out.uvol 3.2                               ファイルの頭に、繰り返しの周期を書く
燃え方: 燃料は、まわりの空気と混ざった縁から燃える（芯は燃え残って暗い）。燃えた分だけ熱と煤が出て膨らみ、熱は放射で急に冷える。
繰り返し: 燃料の量・風・乱れを周期 L で動かす。最初の W 秒は、1 周あとの気体の下から新しい気体が昇って入れ替わる（境目が気体と一緒に動く）。
.npz の並びは blast.py と同じ（S 濃さ 等倍, T 温度 半分, V 速度 1/4, G 近くの火 1/4）。
"""
import argparse
import glob
import json
import os
import struct
import time

import numpy as np
import torch
import torch.nn.functional as F

CFG = dict(
    size=(5.12, 4.8, 2.4), half=2.1, thick=0.15,
    L=3.2, W=1.3, warm=1.8, fps=20, top=4.6,   # top = この高さまでに煙を消す（m）
    fuel=1.35, burn=2.3, core=0.86, heat=3.0, soot=0.8, expand=1.0,
    buoy=25.0, smoke_buoy=2.0, cool_rad=0.20, cool_mix=0.12, smoke_fade=0.55,
    confine=3.0, turb=4.5, fine=5.0, edge=13.0, edge_cells=7.0, drag=0.35, wind=0.5, gust=0.5, lift=1.6, calm=0.10, cfl=1.6,
)


def wave(rng, n, L):   # 周期 L の揺れ（実効値 1）
    k = rng.integers(1, 7, n); a = rng.uniform(0.4, 1.0, n) / np.sqrt(k); p = rng.uniform(0, 2 * np.pi, n)
    s = np.sqrt((a ** 2).sum() / 2)
    return lambda t: float((a * np.sin(2 * np.pi * k * t / L + p)).sum() / s)


def slim(d):
    """ファイルを小さくする: 速度をならしてから、最大の 1/96 刻みに丸め（コマの間を補うだけなので細かさは要らない。ならさずに粗く丸めると、速い煙に鱗のような段が出る）、描く側が使わない「近くの火」を 0 にする。"""
    v = F.avg_pool3d(F.pad(torch.as_tensor(d["V"].astype(np.float32))[None], (1,) * 6, mode="replicate"), 3, 1)[0].numpy(); q = max(float(np.abs(v).max()), 1e-3) / 96
    return dict(d, V=(np.rint(v / q) * q).astype(np.float16), G=np.zeros_like(d["G"]))


def run(c, dx, out, seed):
    import gasgpu as gg
    from blast import glow
    smooth = gg.smooth
    os.makedirs(out, exist_ok=True)
    n = tuple(int(round(c["size"][i] / dx / 8)) * 8 for i in (2, 1, 0))
    G = gg.Gas(n, dx, ("F", "S", "T"))
    big, small = gg.noise_tile(seed, 64, 2, 7), gg.noise_tile(seed + 1, 64, 5, 20, -1.2)
    rng = np.random.default_rng(seed)
    X, Y, Z = G.centers()
    L = c["L"]; gust, sway = wave(rng, 4, L), wave(rng, 4, L)
    low = smooth(0.07, 0.02, Y)
    edge = smooth(0, 0.25, n[2] * dx / 2 - X.abs()) * smooth(0, 0.25, n[0] * dx / 2 - Z.abs()) * smooth(0, 0.9, n[1] * dx - Y)
    line = 0.10 * torch.sin(2.1 * X + 0.6) + 0.05 * torch.sin(5.3 * X + 2.0)

    def bed(t):   # 燃え床。大小の塊が並び、周期 L でゆっくり入れ替わる
        def nz(tex, f, turns, ch, o):
            m = tex.shape[1] - 1
            s = (n[0], 1, n[2])
            p = [(torch.remainder(q, 1.0) * m).expand(s) for q in (Z * f + o, torch.full_like(Z, t / L * turns + 0.37 * o), X * f + 0.7 * o)]
            return gg.samp(tex, *p)[ch]
        a, b = nz(big, 0.32, 1, 0, 0.13), nz(small, 0.42, 2, 1, 0.41)
        wid = c["thick"] * (1 + 0.35 * b).clamp(0.4, 1.8)
        r = torch.exp(-((Z - line - 0.07 * a) / wid) ** 2) * smooth(c["half"], c["half"] - 0.45, X.abs() + 0.12 * b)
        return r * (0.72 + 0.34 * a + 0.22 * b).clamp(0.12, 1.25)

    total = c["warm"] + L + c["W"]
    times = [c["warm"] + i / c["fps"] for i in range(int(round((L + c["W"]) * c["fps"])) + 1)]
    fr, step, t0 = [], 0, time.time()
    P = lambda a, k: F.avg_pool3d(a[None], k)[0]
    while len(fr) < len(times):
        nxt = times[len(fr)]
        if G.t >= nxt - 1e-6:
            den = ((G["S"] + 0.55 * G["F"]) * edge).clamp(max=1.3)
            w = den.clamp(0, 1) + 1e-3
            T2 = P((G["T"] * w)[None], 2) / P(w[None], 2)
            h = lambda a: a.to(torch.float16).cpu().numpy()
            fr.append(dict(S=h(den), T=h(T2[0]), V=h(P(G.center_vel() * w, 4) / P(w[None], 4)), G=h(P(glow(T2[0], P(den[None], 2)[0], 2 * dx)[None], 2)[0])))
            continue
        dt = min(1 / 60, c["cfl"] * dx / max(G.max_speed(), 0.5), nxt - G.t)
        if nxt - G.t - dt < 1e-3:
            dt = nxt - G.t
        t = G.t; b0 = bed(t); src0 = b0 * low
        Fu, S, T = G.Q
        Fu = torch.maximum(Fu, c["fuel"] * src0)
        T = torch.maximum(T, 0.55 * src0)
        ox = (1 - c["core"] * Fu.clamp(0, 1))                                  # 芯は空気が足りず、縁から燃える
        b = Fu * (1 - torch.exp(-c["burn"] * dt * ox))
        Fu = Fu - b
        T = (T + c["heat"] * b * (0.35 + 0.65 * ox)).clamp(max=1.3)
        S = (S + c["soot"] * b).clamp(max=1.2)
        T = T / (1 + 3 * c["cool_rad"] * dt * T ** 3) ** (1 / 3) * float(np.exp(-c["cool_mix"] * dt))
        S = S * torch.exp(-c["smoke_fade"] * dt * (1 + 2.5 * smooth(2.2, 4.4, Y)))
        S = torch.where(S < 0.002, torch.zeros_like(S), S)
        G["F"], G["S"], G["T"] = Fu, S, T
        mask = (1.6 * (S + Fu) + T).clamp(0, 1)
        f = G.confine(c["confine"], mask)
        k = lambda tex, fq, turns, o: G.tile(tex, fq, o, t / L * turns / fq)    # 昇る模様。1 周で整数回まわる
        up = 0.30 + 0.70 * smooth(0.05, 0.8, Y)
        f += (c["turb"] * k(big, 0.42, 4, (0.1, 0.2, 0.3)) + c["fine"] * k(small, 0.62, 6, (0.6, 0.4, 0.9))) * (mask * up)
        lam = c["edge_cells"] * dx * 11.0; fq = 1 / lam
        f += k(small, fq, max(1, round(3.0 * L * fq)), (0.15, 0.55, 0.35)) * (c["edge"] * 4 * mask * (1 - mask))
        f[1] += c["buoy"] * T + c["smoke_buoy"] * S.clamp(max=1)
        lean = mask * smooth(0.1, 1.8, Y)
        f[0] += lean * (c["wind"] + c["gust"] * max(gust(t), -0.6)); f[2] += lean * (0.35 * sway(t))
        G.add_force(f, dt); del f
        G.v[:, 1:4] += c["lift"] * dt * 6 * b0
        G.calm(c["calm"])
        d = float(np.exp(-c["drag"] * dt)); G.u *= d; G.w *= d; G.v *= float(np.exp(-0.5 * c["drag"] * dt))
        G.project(gg.soft(c["expand"] * b / dt))
        G.advect(dt)
        G.t += dt; step += 1
        if step % 100 == 0:
            print(f"step {step} t={G.t:.2f}/{total:.1f} vmax={G.max_speed():.1f} Tmax={float(G['T'].max()):.2f} wall={time.time() - t0:.0f}s", flush=True)

    # 1 周へ継ぐ
    k, H = int(round(L * c["fps"])), n[1] * dx
    box = np.array([-n[2] * dx / 2, 0, -n[0] * dx / 2, n[2] * dx / 2, H, n[0] * dx / 2], np.float32)
    for i in range(k + 1):
        t = i / c["fps"]; a = dict(fr[i])
        if i + k < len(fr):
            b, s = fr[i + k], t / c["W"]
            front = -0.4 + (H + 0.8) * (0.5 * s + 0.5 * s * s)
            for key, q in b.items():
                y = (np.arange(q.shape[-2]) + 0.5) * H / q.shape[-2]
                x = np.clip((front - y) / 0.8 + 0.5, 0, 1); x = (x * x * (3 - 2 * x)).astype(np.float32)[:, None]
                a[key] = (a[key] * x + q * (1 - x)).astype(np.float16)
        y = np.clip((c["top"] - (np.arange(a["S"].shape[1]) + 0.5) * dx) / 0.9, 0, 1); a["S"] = (a["S"] * (y * y * (3 - 2 * y))[None, :, None]).astype(np.float16)
        np.savez(os.path.join(out, f"f{i:03d}.npz"), t=t, dx=dx, box=box, **slim(a))
    print(f"DONE {k + 1} コマ {step} 刻み {time.time() - t0:.0f}s 最大メモリ {torch.cuda.max_memory_allocated() >> 20}MB", flush=True)


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--out"); ap.add_argument("--dx", type=float, default=0.02); ap.add_argument("--seed", type=int, default=5)
    ap.add_argument("--set", nargs="*", default=[]); ap.add_argument("--period", nargs=2)
    a = ap.parse_args()
    if a.period:
        with open(a.period[0], "r+b") as fp:
            assert fp.read(4) == b"UVOL"
            fp.seek(60); fp.write(struct.pack("<f", float(a.period[1])))
        raise SystemExit
    cfg = dict(CFG)
    for kv in a.set:
        k, v = kv.split("=", 1)
        assert k in cfg, k
        cfg[k] = json.loads(v)
    os.makedirs(a.out, exist_ok=True)
    for f in glob.glob(os.path.join(a.out, "f*.npz")):
        os.remove(f)
    with torch.no_grad():
        run(cfg, a.dx, a.out, a.seed)
