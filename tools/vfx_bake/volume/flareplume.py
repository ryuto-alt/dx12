"""発煙筒（p_smoke_plume）の計算の GPU 版。動きの作りは plume.py と同じで、格子を細かくし（既定 216x144x128）、口元と縁の渦を足した。
  python flareplume.py --out DIR [--dx 0.028] [--set 名前=値 ...]        計算して、継ぎ目の無い 1 周ぶんの .npz を書く
  python pack2.py DIR out.uvol --n 192 136 112 --floor 0.03               .uvol 版 2 へ
  python firewall.py --period out.uvol 7.0                                ファイルの頭に、繰り返しの周期を書く
S = 煙の濃さ, T = 煙の年齢（口を出てからの秒 ÷ life。出始めと終わりの形は描く側がこれで作る）, V = 速度, G = 0。影と空の見え方は描く側の光の格子が作る。
"""
import argparse
import glob
import json
import os
import time

import numpy as np
import torch
import torch.nn.functional as F

import gasgpu as gg
from firewall import slim, wave
from gasgpu import smooth

CFG = dict(
    size=(6.05, 4.05, 3.6), off=-1.7,
    L=7.0, W=2.5, warm=7.0, fps=10, life=8.0,
    mouth=0.10, high=0.18, speed=5.2, dir=(0.10, 1.0, 0.03), swell=5.0,
    lift=2.6, cool=0.36, wind=0.80, gust=0.35, thin=0.05, fade=0.010,
    spill=0.75, spill_speed=0.65, weight=0.2,
    confine=3.0, turb=2.4, edge=3.5, edge_cells=7.0, drag=0.30, calm=0.08, cfl=1.8,
)


def run(c, dx, out, seed):
    n = tuple(int(round(c["size"][i] / dx / 8)) * 8 for i in (2, 1, 0))
    G = gg.Gas(n, dx, ("S", "H", "A"))                        # A = 濃さ × 年齢
    big, small = gg.noise_tile(seed, 64, 2, 7), gg.noise_tile(seed + 1, 64, 5, 20, -1.2)
    rng = np.random.default_rng(seed)
    X, Y, Z = G.centers()
    L = c["L"]; turns = max(1, round(L / 4))
    puls, sx, sz, gust, spl, spa = (wave(rng, 5, L) for _ in range(6))
    x0 = X - c["off"]
    core = smooth(1.35 * c["mouth"], 0.55 * c["mouth"], torch.sqrt(x0 ** 2 + (Y - c["high"]) ** 2 + Z ** 2))
    r2, ang = torch.sqrt(x0 ** 2 + Z ** 2) + 1e-4, torch.atan2(Z.expand(n[0], 1, n[2]), x0.expand(n[0], 1, n[2]))
    ring = smooth(0.34, 0.26, r2) * smooth(0.05, 0.11, r2) * smooth(0.36, 0.18, Y)
    edge = smooth(0, 0.35, n[2] * dx / 2 - X.abs()) * smooth(0, 0.35, n[0] * dx / 2 - Z.abs()) * smooth(0, 0.35, n[1] * dx - Y)
    P = lambda a, k: F.avg_pool3d(a[None], k)[0]
    total = c["warm"] + L + c["W"]
    times = [c["warm"] + i / c["fps"] for i in range(int(round((L + c["W"]) * c["fps"])) + 1)]
    fr, step, t0 = [], 0, time.time()
    while len(fr) < len(times):
        nxt = times[len(fr)]
        if G.t >= nxt - 1e-6:
            S = G["S"] * edge
            a, w = P(G["A"][None], 2)[0], P(G["S"][None], 2)[0]            # 年齢は煙の外へも延ばしておく（縁で 0 へ引かれない）
            a, w = gg.soft(a, 1), gg.soft(w, 1)
            for k in (3, 12):
                a = a + 1e-2 * gg.soft(a, k); w = w + 1e-2 * gg.soft(w, k)
            m = S.clamp(0, 1) + 1e-3
            h = lambda q: q.to(torch.float16).cpu().numpy()
            fr.append(dict(S=h(S), T=h((a / w.clamp(min=1e-7) / c["life"]).clamp(0, 1)), V=h(P(G.center_vel() * m, 4) / P(m[None], 4)), G=np.zeros([q // 4 for q in n], np.float16)))
            continue
        dt = min(1 / 50, c["cfl"] * dx / max(G.max_speed(), 0.5), nxt - G.t)
        if nxt - G.t - dt < 1e-3:
            dt = nxt - G.t
        t = G.t; S, H, A = G.Q
        keep = (S * float(np.exp(-c["thin"] * dt)) - c["fade"] * dt).clamp(min=0) / S.clamp(min=1e-5)
        S = S * keep; H = H * keep * float(np.exp(-c["cool"] * dt)); A = A * keep + S * dt
        ps = 0.35 + 0.65 * max(0.0, 0.5 + 0.7 * spl(t)); a0 = 0.55 + 0.7 * spa(t)
        src = ring * (0.15 + 0.85 * torch.cos((ang - a0) * 0.75)).clamp(0, 1) * ps
        for m, s1, h1 in ((core, min(max(0.95 + 0.12 * puls(t), 0.6), 1.2), 1.0), (src, c["spill"], -1.0)):
            S = S + m * (S.clamp(min=s1) - S); H = H + m * (h1 * s1 - H); A = A * (1 - m)
        G["S"], G["H"], G["A"] = S, H, A
        mask = (2.5 * S).clamp(0, 1)
        d = np.array(c["dir"]) + np.array([0.13 * sx(t), 0, 0.15 * sz(t)]); d /= np.linalg.norm(d)
        f = G.confine(c["confine"], mask)
        k = lambda tex, fq, tn, o: G.tile(tex, fq, o, t / L * tn / fq)
        f += (k(big, 0.42, 2 * turns, (0.1, 0.2, 0.3)) + 0.7 * k(small, 0.95, 3 * turns, (0.6, 0.4, 0.9))) * (c["turb"] * mask * (0.7 + 0.3 * smooth(0.1, 1.0, Y)))
        fq = 1 / (c["edge_cells"] * dx * 11.0)
        f += k(small, fq, max(1, round(1.2 * L * fq)), (0.15, 0.55, 0.35)) * (c["edge"] * 4 * mask * (1 - mask))
        f[1] += c["lift"] * H.clamp(min=0) + c["weight"] * H.clamp(max=0)
        cv = G.center_vel()
        f[0] += 0.9 * (c["wind"] * (1 + c["gust"] * gust(t)) * (0.35 + 0.90 * smooth(0.0, 2.6, Y)) - cv[0])
        f[2] += -0.25 * cv[2]
        sp = c["speed"] * (0.9 + 0.16 * puls(t))
        for a in range(3):
            f[a] += (float(d[a] * sp) - cv[a]) * core * (0.8 / max(dt, 1e-3))
        q = src * 6.0
        f[0] += (c["spill_speed"] * x0 / r2 - cv[0]) * q; f[2] += (c["spill_speed"] * Z / r2 - cv[2]) * q; f[1] += (0.5 - cv[1]) * q
        G.add_force(f, dt); del f, cv
        G.calm(c["calm"])
        for a in (G.u, G.v, G.w):
            a *= float(np.exp(-c["drag"] * dt))
        G.project(gg.soft((c["swell"] * core + 1.5 * src).expand(n)))
        G.advect(dt)
        G.t += dt; step += 1
        if step % 200 == 0:
            print(f"step {step} t={G.t:.2f}/{total:.1f} vmax={G.max_speed():.1f} wall={time.time() - t0:.0f}s", flush=True)

    # 1 周へ継ぐ: 始まりより後に口を出た煙（若い方）から入れ替える。境目が煙と一緒に流れる
    k, life, W = int(round(L * c["fps"])), c["life"], c["W"]
    box = np.array([-n[2] * dx / 2 - c["off"], 0, -n[0] * dx / 2, n[2] * dx / 2 - c["off"], n[1] * dx, n[0] * dx / 2], np.float32)
    up = lambda q, s: F.interpolate(q[None, None], size=s, mode="trilinear")[0, 0]
    for i in range(k + 1):
        t = i / c["fps"]; a = dict(fr[i])
        if i + k < len(fr):
            b = fr[i + k]; s = t / W; g = lambda q: gg.ten(q.astype(np.float32))
            sa, sb, ta, tb = P(g(a["S"])[None], 2)[0] + 1e-3, P(g(b["S"])[None], 2)[0] + 1e-3, g(a["T"]), g(b["T"])
            x = smooth(0, 1, ((-0.35 + t + (life + 0.7 - W) * s * s - (sa * ta + sb * tb) / (sa + sb) * life) / 0.7 + 0.5).clamp(0, 1))
            wa, wb = sa * x, sb * (1 - x)
            h = lambda q: q.to(torch.float16).cpu().numpy()
            xs, xv = up(x, a["S"].shape), P(x[None], 2)[0]
            a.update(S=h(g(a["S"]) * xs + g(b["S"]) * (1 - xs)), T=h((wa * ta + wb * tb) / (wa + wb).clamp(min=1e-6)), V=h(g(a["V"]) * xv + g(b["V"]) * (1 - xv)))
        np.savez(os.path.join(out, f"f{i:03d}.npz"), t=t, dx=dx, box=box, **slim(a))
    print(f"DONE {k + 1} コマ {step} 刻み {time.time() - t0:.0f}s 最大メモリ {torch.cuda.max_memory_allocated() >> 20}MB", flush=True)


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True); ap.add_argument("--dx", type=float, default=0.028); ap.add_argument("--seed", type=int, default=9)
    ap.add_argument("--set", nargs="*", default=[])
    a = ap.parse_args()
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
