"""発煙筒（p_smoke_plume）の計算。口から速く噴き、渦を巻いて太りながら昇って風下へ流れ、冷えた分は床へこぼれてはう。gas3d.py を使う。
  python plume.py --out DIR [--dx 0.04] [--set 名前=値 ...]
書き出す S = 煙の濃さ、T = 煙の年齢（口を出てからの秒 ÷ life。出始めと終わりの形は、描く側がこれで作る）、V = 空の見え方（gas3d.sky_visible）。
繰り返しは pack.py --loop で継ぐ（V と T の扱いは pack.py --age）。素材 smoke_plume.uvol（17.6 MB）は次の 2 つで作り直せる。
  python plume.py --out DIR --dx 0.042
  python pack.py DIR smoke_plume.uvol --loop 7.0 2.5 1.0 --n 84 56 48 --vel 24 --age 8
"""
import argparse
import json
import os
import time

import numpy as np
from scipy.ndimage import gaussian_filter

import gas3d as g3
from explosion import smooth
from flamewall import wave

F32 = np.float32
CFG = dict(
    size=(6.0, 4.0, 3.6), off=-1.7,      # 箱 m（x, y, z）と、口の x（風上へ寄せる）
    L=7.5, W=2.5, warm=7.0, fps=10, life=8.0,
    mouth=0.10, high=0.18, speed=5.2, dir=(0.10, 1.0, 0.03), swell=5.0,
    lift=2.6, cool=0.36, wind=0.80, gust=0.35, thin=0.05, fade=0.010,
    spill=0.75, spill_speed=0.65, weight=0.2,
    confine=2.6, turb=2.4, drag=0.30, sigma=5.0,
)


def run(c, dx, out, seed):
    os.makedirs(out, exist_ok=True)
    n = tuple(int(round(c["size"][i] / dx / 8)) * 8 for i in (2, 1, 0))
    G = g3.Gas(n, dx, ("S", "H", "A", "cx", "cy", "cz"))   # H = 熱さ（負は冷えて重い）× S、A = 年齢 × S（煙の量で重みを付けて運ぶ。まわりの空気の年齢が混ざらない）
    big, small = g3.noise_tile(seed, 64, 2, 7), g3.noise_tile(seed + 1, 64, 5, 20, -1.2)
    rng = np.random.default_rng(seed)
    X, Y, Z = G.centers()
    L = c["L"]; turns = max(1, round(L / 4))                 # 乱れの模様が流れる速さを、周期の長さに依らずそろえる（1 周期で整数回）
    puls, sx, sz, gust, spl, spa = (wave(rng, 5, L) for _ in range(6))
    x0 = X - c["off"]
    R = np.sqrt(x0 ** 2 + (Y - c["high"]) ** 2 + Z ** 2)
    core = smooth(1.35 * c["mouth"], 0.55 * c["mouth"], R).astype(F32)
    # こぼれる煙: 筒の風下側と奥の足もと（手前は空けて、口元が見えるようにする）
    r2 = np.sqrt(x0 ** 2 + Z ** 2) + 1e-4; ang = np.arctan2(Z, x0)
    ring = smooth(0.34, 0.26, r2) * smooth(0.05, 0.11, r2) * smooth(0.36, 0.18, Y)
    edge = smooth(0.0, 0.35, G.nx * dx / 2 - np.abs(X)) * smooth(0.0, 0.35, n[0] * dx / 2 - np.abs(Z)) * smooth(0.0, 0.35, n[1] * dx - Y)   # 箱の縁では薄くして、切り口を作らない

    def reset():
        for k, a in zip(("cx", "cy", "cz"), (X, Y, Z)):
            G.q[k] = np.broadcast_to(a, n).astype(F32).copy()
    reset()
    total = c["warm"] + L + c["W"]
    times = [c["warm"] + i / c["fps"] for i in range(int(round((L + c["W"]) * c["fps"])) + 1)]
    idx, step, t0 = 0, 0, time.time()
    shift = np.array([-c["off"], 0, 0] * 2, F32)
    while idx < len(times):
        if G.t >= times[idx] - 1e-6:
            disp = np.stack([G.q["cx"] - X, G.q["cy"] - Y, G.q["cz"] - Z]).astype(np.float16)
            o = G.org; S = (G.q["S"] * edge).astype(F32)
            # 年齢は煙の外へも延ばしておく（縁で 0 へ引かれない）
            a, w = gaussian_filter(G.q["A"], 0.9), gaussian_filter(G.q["S"], 0.9)
            for s in (1.5, 4.0):
                a += 1e-2 * gaussian_filter(a, s); w += 1e-2 * gaussian_filter(w, s)
            age = np.clip(a / np.maximum(w, 1e-7) / c["life"], 0, 1)
            np.savez(os.path.join(out, f"f{idx:03d}.npz"), t=G.t - c["warm"], dx=dx, box=np.array([*o, *(o + np.array(n[::-1]) * dx)], F32) + shift,
                     S=S.astype(np.float16), T=age.astype(np.float16), V=g3.sky_visible(S, dx, c["sigma"]).astype(np.float16), disp=disp)
            reset(); idx += 1
            continue
        dt = min(1 / 50, 2.4 * dx / max(G.max_speed(), 0.5), times[idx] - G.t)
        if times[idx] - G.t - dt < 1e-3:
            dt = times[idx] - G.t
        t, S, H, A = G.t, G.q["S"], G.q["H"], G.q["A"]
        keep = np.maximum(S * np.exp(-c["thin"] * dt) - c["fade"] * dt, 0) / np.maximum(S, 1e-5)
        S = S * keep; H = H * keep * np.exp(-c["cool"] * dt); A = A * keep + S * dt
        ps = 0.35 + 0.65 * max(0.0, 0.5 + 0.7 * spl(t))                         # こぼれる量は波打つ
        a0 = 0.55 + 0.7 * spa(t)
        src = ring * np.clip(0.15 + 0.85 * np.cos((ang - a0) * 0.75), 0, 1) * ps
        for m, s1, h1 in ((core, float(np.clip(0.95 + 0.12 * puls(t), 0.6, 1.2)), 1.0), (src.astype(F32), c["spill"], -1.0)):
            S = S + m * (np.maximum(S, s1) - S); H = H + m * (h1 * s1 - H); A = A * (1 - m)
        G.q["S"], G.q["H"], G.q["A"] = S.astype(F32), H.astype(F32), A.astype(F32)
        mask = np.clip(2.5 * S, 0, 1).astype(F32)
        d = np.array(c["dir"], F32) + np.array([0.13 * sx(t), 0, 0.15 * sz(t)], F32); d /= np.linalg.norm(d)
        cv = G.center_vel()
        f = G.confine(c["confine"], mask)
        nb = g3.sample_tile(big, n, G.org, dx, F32(0.42), (0.1, 0.2 - t / L * 2 * turns, 0.3 + t / L * turns))
        ns = g3.sample_tile(small, n, G.org, dx, F32(0.95), (0.6, 0.4 - t / L * 3 * turns, 0.9 + t / L * turns))
        f += (nb + 0.7 * ns) * (c["turb"] * mask * (0.7 + 0.3 * smooth(0.1, 1.0, Y)))
        f[1] += c["lift"] * np.maximum(H, 0) + c["weight"] * np.minimum(H, 0)
        w = c["wind"] * (1 + c["gust"] * gust(t)) * (0.35 + 0.90 * smooth(0.0, 2.6, Y))
        f[0] += 0.9 * (w - cv[0])
        f[2] += -0.25 * cv[2]
        sp = c["speed"] * (0.9 + 0.16 * puls(t))
        for a in range(3):
            f[a] += (F32(d[a] * sp) - cv[a]) * core * F32(0.8 / max(dt, 1e-3))
        q = src * F32(6.0)
        f[0] += (c["spill_speed"] * x0 / r2 - cv[0]) * q; f[2] += (c["spill_speed"] * Z / r2 - cv[2]) * q; f[1] += (0.5 - cv[1]) * q
        G.add_force(f.astype(F32), dt)
        for a, m in ((G.u, 1.0), (G.w, 1.0), (G.v, 1.0)):
            a *= F32(np.exp(-c["drag"] * m * dt))
        G.project((c["swell"] * core + 1.5 * src).astype(F32))
        G.advect(dt)
        G.t += dt; step += 1
        if step % 60 == 0:
            print(f"step {step} t={G.t:.2f}/{total:.1f} vmax={G.max_speed():.1f} Smean={G.q['S'].mean():.3f} wall={time.time() - t0:.0f}s", flush=True)
    with open(os.path.join(out, "meta.json"), "w", encoding="utf-8") as fp:
        json.dump({"cfg": c, "dx": dx, "seed": seed, "n": n}, fp)
    print(f"done {idx} frames {time.time() - t0:.0f}s", flush=True)


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True)
    ap.add_argument("--dx", type=float, default=0.04)
    ap.add_argument("--seed", type=int, default=9)
    ap.add_argument("--set", nargs="*", default=[])
    a = ap.parse_args()
    cfg = dict(CFG)
    for kv in a.set:
        k, v = kv.split("=", 1)
        cfg[k] = json.loads(v)
    run(cfg, a.dx, a.out, a.seed)
