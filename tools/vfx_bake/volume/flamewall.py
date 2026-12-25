"""炎の壁（p_fire_wall）の計算。床の細長い燃え床から、燃える気体が昇り続ける。gas3d.py を使い、一定の間隔でコマごとに .npz を書く。
  python flamewall.py --out DIR [--dx 0.025] [--set 名前=値 ...]
繰り返し: 燃料の量・風・乱れを周期 L で動かし、pack.py --loop が「古い気体の下から新しい気体が昇って入れ替わる」ように継ぐ。
"""
import argparse
import json
import os
import time

import numpy as np

import gas3d as g3
from explosion import smooth

F32 = np.float32
CFG = dict(
    size=(5.0, 5.8, 2.4),      # 箱 m（x, y, z）
    half=1.95, thick=0.19,     # 燃え床の長さの半分と、奥行きの半分
    L=3.2, W=1.7, warm=2.2, fps=20,
    fuel=1.15, burn=2.5, heat=1.75, soot=0.75, expand=0.9, base=0.74, floor=0.68,
    buoy=16.5, cool_rad=0.62, cool_mix=0.42, smoke_fade=0.10, smoke_buoy=1.1,
    confine=4.2, turb=9.0, drag=0.42, wind=0.55, gust=1.1, lift=1.2,
)


def wave(rng, n, L):
    """周期 L の揺れ（0 を中心、実効値 1）を作る関数。"""
    k = rng.integers(1, 7, n); a = rng.uniform(0.4, 1.0, n) / np.sqrt(k); p = rng.uniform(0, 2 * np.pi, n)
    s = np.sqrt((a ** 2).sum() / 2)
    return lambda t: float((a * np.sin(2 * np.pi * k * t / L + p)).sum() / s)


def run(c, dx, out, seed):
    os.makedirs(out, exist_ok=True)
    n = tuple(int(round(c["size"][i] / dx / 8)) * 8 for i in (2, 1, 0))
    G = g3.Gas(n, dx, ("F", "S", "T", "cx", "cy", "cz"))
    big, small = g3.noise_tile(seed, 64, 2, 7), g3.noise_tile(seed + 1, 64, 5, 20, -1.2)
    rng = np.random.default_rng(seed)
    X, Y, Z = G.centers()
    # 燃え床: 高さの違う 7 つの塊が並ぶ（同じ形の舌を横に並べない）
    cx = np.array([-1.72, -1.18, -0.70, -0.12, 0.42, 1.05, 1.62]); wd = np.array([0.27, 0.30, 0.20, 0.36, 0.24, 0.32, 0.27]); am = np.array([0.92, 0.88, 0.66, 1.0, 0.74, 0.92, 0.95])
    zc = np.array([0.05, -0.13, 0.12, 0.02, -0.15, 0.10, -0.04])
    puls = [wave(rng, 5, c["L"]) for _ in cx]
    gust, sway = wave(rng, 4, c["L"]), wave(rng, 4, c["L"])
    line = 0.10 * np.sin(2.1 * X[0, 0] + 0.6) + 0.05 * np.sin(5.3 * X[0, 0] + 2.0)
    low = smooth(0.13, 0.03, Y)

    def bed(t):
        f = np.zeros((n[0], 1, n[2]), F32)
        r = np.zeros_like(f)
        for x0, w, a, z0, p in zip(cx, wd, am, zc, puls):
            g = np.exp(-((X[:, :1] - x0) / w) ** 2 - ((Z[:, :1] - z0 - 0.4 * line[None, None, :]) / (c["thick"] * (0.6 + 0.6 * a))) ** 2)
            r = np.maximum(r, g * a * np.clip(0.88 + 0.36 * p(t), c["floor"], 1.4))
        base = c["base"] * np.exp(-((Z[:, :1] - line[None, None, :]) / (0.7 * c["thick"])) ** 2) * smooth(c["half"], c["half"] - 0.35, np.abs(X[:, :1]))   # 塊の間をつなぐ低い火
        return np.maximum(r, base).astype(F32)

    def reset():
        for k, a in zip(("cx", "cy", "cz"), (X, Y, Z)):
            G.q[k] = np.broadcast_to(a, n).astype(F32).copy()
    reset()
    total = c["warm"] + c["L"] + c["W"]
    times = [c["warm"] + i / c["fps"] for i in range(int(round((c["L"] + c["W"]) * c["fps"])) + 1)]
    idx, step, t0 = 0, 0, time.time()
    while idx < len(times):
        nxt = times[idx]
        if G.t >= nxt - 1e-6:
            disp = np.stack([G.q["cx"] - X, G.q["cy"] - Y, G.q["cz"] - Z]).astype(np.float16)
            o = G.org
            np.savez(os.path.join(out, f"f{idx:03d}.npz"), t=G.t - c["warm"], dx=dx, box=np.array([*o, *(o + np.array(n[::-1]) * dx)], F32),
                     S=G.q["S"].astype(np.float16), T=G.q["T"].astype(np.float16), disp=disp)
            reset(); idx += 1
            continue
        dt = min(1 / 60, 2.4 * dx / max(G.max_speed(), 0.5), nxt - G.t)
        if nxt - G.t - dt < 1e-3:
            dt = nxt - G.t
        t, F, S, T = G.t, G.q["F"], G.q["S"], G.q["T"]
        b0 = bed(t)
        F = np.maximum(F, c["fuel"] * b0 * low)
        T = np.maximum(T, 0.42 * b0 * low)
        b = F * (1 - np.exp(-c["burn"] * dt))
        F = (F - b) * np.exp(-0.5 * dt)
        T = np.minimum(T + c["heat"] * b, 1.25)
        S = np.minimum(S + c["soot"] * b, 1.2)
        T = T / (1 + 3 * c["cool_rad"] * dt * np.clip(T, 0, 2) ** 3) ** (1 / 3) * np.exp(-c["cool_mix"] * dt)
        S = np.maximum(S * np.exp(-0.10 * dt) - c["smoke_fade"] * dt * smooth(1.0, 3.0, Y), 0)
        for k, a in zip("FST", (F, S, T)):
            G.q[k] = a.astype(F32)
        mask = np.clip(2 * (S + F) + T, 0, 1).astype(F32)
        f = G.confine(c["confine"], mask)
        up = 1.6 * t
        L = c["L"]                                       # 乱れの模様も周期 L でそろえる（1 周 = 模様の 1 回り）
        nb = g3.sample_tile(big, n, G.org, dx, F32(0.42), (0.1, 0.2 - t / L * 2, 0.3 + t / L))
        ns = g3.sample_tile(small, n, G.org, dx, F32(0.85), (0.6, 0.4 - t / L * 4, 0.9 + t / L))
        f += (nb + 0.8 * ns) * (c["turb"] * mask * (0.35 + 0.65 * smooth(0.1, 0.9, Y)))
        f[1] += c["buoy"] * T + c["smoke_buoy"] * np.minimum(S, 1)
        f[0] += mask * smooth(0.1, 1.6, Y) * (c["wind"] + c["gust"] * max(gust(t), -0.4))
        f[2] += mask * smooth(0.1, 1.6, Y) * (0.45 * sway(t))
        G.add_force(f, dt)
        G.v[:, 1:4] += F32(c["lift"] * dt * 6) * b0      # 床から噴き出す勢い
        for a, m in ((G.u, 1.0), (G.w, 1.0), (G.v, 0.55)):
            a *= F32(np.exp(-c["drag"] * m * dt))
        G.project((c["expand"] * b / dt).astype(F32))
        G.advect(dt)
        G.t += dt; step += 1
        if step % 40 == 0:
            print(f"step {step} t={G.t:.2f}/{total:.1f} vmax={G.max_speed():.1f} Tmax={G.q['T'].max():.2f} Smean={G.q['S'].mean():.3f} wall={time.time() - t0:.0f}s", flush=True)
    with open(os.path.join(out, "meta.json"), "w", encoding="utf-8") as fp:
        json.dump({"cfg": c, "dx": dx, "seed": seed, "n": n}, fp)
    print(f"done {idx} frames {time.time() - t0:.0f}s", flush=True)


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True)
    ap.add_argument("--dx", type=float, default=0.025)
    ap.add_argument("--seed", type=int, default=5)
    ap.add_argument("--set", nargs="*", default=[])
    a = ap.parse_args()
    cfg = dict(CFG)
    for kv in a.set:
        k, v = kv.split("=", 1)
        cfg[k] = json.loads(v)
    run(cfg, a.dx, a.out, a.seed)
