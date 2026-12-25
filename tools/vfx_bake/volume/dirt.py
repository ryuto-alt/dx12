"""着弾の土煙（p_impact_dirt）の計算。弾が当たった 1 点から、細い噴き → 太い塊 → 低く広がる裾。gas3d.py を使う。
  python dirt.py --out DIR [--n 144] [--set 名前=値 ...]
書き出す S = 粉の濃さ、T = 空の見え方（gas3d.sky_visible）。
"""
import argparse
import json
import os
import time

import numpy as np

import gas3d as g3
from explosion import save, smooth

F32 = np.float32
CFG = dict(
    size0=2.6, size1=6.0, zoom=1.2, until=3.4,
    # 噴き出し（向き x y z, 届く長さ m, 幅 rad, 量）。弾は左手前から来て、右奥へ跳ね返る
    jets=[(0.13, 1.0, 0.06, 1.85, 0.125, 1.0), (0.55, 0.88, 0.22, 1.45, 0.12, 0.95), (-0.36, 0.93, 0.28, 1.25, 0.12, 0.9), (-0.10, 0.92, -0.55, 1.15, 0.12, 0.8),
          (0.92, 0.52, -0.30, 1.15, 0.11, 0.75), (0.25, 0.66, 0.85, 0.85, 0.12, 0.7), (-0.90, 0.50, -0.1, 0.95, 0.11, 0.7)],
    reach=17.0,
    jet_until=0.09, burst=24.0, skirt=25.0, skirt_until=0.11, slump=7.0, flow=3.0, dust=1.0,
    fall=1.5, drag=2.1, confine0=9.0, confine1=2.2, turb0=70.0, turb1=2.6, turb_tau=0.16, wind=0.22, fade=0.003, sigma=16.0,
)


def times(until):
    t, o = 0.0, []
    while t < until + 1e-6:
        o.append(round(t, 5))
        t += 1 / 60 if t < 0.15 else 1 / 36 if t < 0.35 else 1 / 22 if t < 0.9 else 1 / 12 if t < 1.8 else 1 / 7
    return o


def run(c, n, out, seed):
    os.makedirs(out, exist_ok=True)
    N = (n, n, n)
    G = g3.Gas(N, c["size0"] / n, ("F", "S", "T", "D", "cx", "cy", "cz"))
    big, small = g3.noise_tile(seed, 64, 2, 7), g3.noise_tile(seed + 1, 64, 5, 20, -1.2)

    def reset():
        X, Y, Z = G.centers()
        for k, a in zip(("cx", "cy", "cz"), (X, Y, Z)):
            G.q[k] = np.broadcast_to(a, N).astype(F32).copy()
    reset()
    ts, idx, step, t0, meta = times(c["until"]), 0, 0, time.time(), []
    dx1 = c["size1"] / n
    while idx < len(ts):
        if G.t >= ts[idx] - 1e-6:
            G.q["T"] = g3.sky_visible(G.q["S"], G.dx, c["sigma"])
            save(G, out, idx, meta); reset(); idx += 1
            continue
        dt = min(1 / 60, 2.4 * G.dx / max(G.max_speed(), 0.5), ts[idx] - G.t)
        if G.t < 0.08:
            dt = min(dt, 0.0025)
        if G.near_edge("S", 0.02, 0.06) and G.dx < dx1:
            X, Y, Z = G.centers()
            for k, a in (("cx", X), ("cy", Y), ("cz", Z)):
                G.q[k] = G.q[k] - a
            G.grow(min(c["zoom"], dx1 / G.dx))
            X, Y, Z = G.centers()
            for k, a in (("cx", X), ("cy", Y), ("cz", Z)):
                G.q[k] = G.q[k] + a
        div = np.zeros(N, F32)
        X, Y, Z = G.centers()
        S, t = G.q["S"], G.t
        R = np.sqrt(X ** 2 + Y ** 2 + Z ** 2) + 1e-4
        far = np.sqrt(X ** 2 + Z ** 2) + 1e-4
        nb = g3.sample_tile(big, N, G.org - np.array([0, 0.5 * t, 0]), G.dx, F32(0.55), (0.1, 0.2, 0.3))
        ns = g3.sample_tile(small, N, G.org - np.array([0, 0.5 * t, 0]), G.dx, F32(1.1), (0.6, 0.4, 0.9))
        # 出どころ: 噴き出す間、着弾点の小さな半球を、むらのある粉で満たし続ける
        if t < c["jet_until"]:
            k = 1 - t / c["jet_until"]
            core = smooth(0.17, 0.07, R)
            jet = np.zeros((3,) + N, F32); wsum = np.zeros(N, F32)
            for x, y, z, sp, wd, am in c["jets"]:
                d = np.array([x, y, z]) / np.linalg.norm([x, y, z])
                ca = np.clip((X * d[0] + Y * d[1] + Z * d[2]) / R, -1, 1)
                g = 1 - np.exp(-c["reach"] * (t + dt)); tip = sp * g      # 噴きの先。ここまでを粉で満たし、奥ほど速く動かす
                wob = 1 + 0.20 * nb[0] + 0.13 * ns[1]
                w = np.exp(-2 * (1 - ca) / (wd * np.clip(wob, 0.4, 1.8)) ** 2) * smooth(tip * 1.02, tip * 0.80, R * (1 + 0.06 * ns[2] + 0.05 * nb[1]))
                S = np.maximum(S, (c["dust"] * am * np.clip(0.80 + 0.25 * ns[0], 0, 1.3) * w * smooth(0.0, 0.03, R)).astype(F32))
                for a in range(3):
                    jet[a] += (F32(d[a] * sp * c["reach"] * (1 - g)) * np.clip(R / max(tip, 0.05), 0.15, 1.1) * w).astype(F32)
                wsum += w
            m = np.clip(wsum, 0, 1)
            cv = G.center_vel()
            G.add_force((jet / np.maximum(wsum, 1) - cv) * m * F32(1 / max(dt, 1e-4) * 0.8), dt)
            S = np.maximum(S, (np.clip(0.8 + 0.5 * ns[0], 0, 1.2) * core).astype(F32))
            div = (c["burst"] * k * core).astype(F32)          # 掘られた土が押しのける体積（太い塊の芯）
        if t < c["skirt_until"]:       # 床すれすれに走る輪（向きごとに強さが違う）
            ang = np.arctan2(Z, X)
            lob = np.clip(0.62 + 0.38 * np.sin(3 * ang + 0.7) + 0.30 * np.sin(7 * ang + 2.1), 0.1, 1.3)
            w = (smooth(0.10, 0.02, Y) * smooth(0.36, 0.12, far) * smooth(0.02, 0.08, far) * lob).astype(F32)
            S = np.maximum(S, 0.75 * w * np.clip(0.8 + 0.4 * ns[1], 0, 1.2)).astype(F32)
            cv = G.center_vel(); f = np.zeros((3,) + N, F32)
            sp = c["skirt"] * (1 - 0.6 * t / c["skirt_until"])
            f[0] = (sp * X / far - cv[0]) * w; f[2] = (sp * Z / far - cv[2]) * w
            G.add_force(f * F32(0.7 / max(dt, 1e-4)), dt)
        S = np.maximum(S - c["fade"] * dt * smooth(0.5, 1.6, t), 0) * np.exp(-0.16 * dt)
        # 中央の柱は早く崩れて薄れる（雪だるまの形で残さない）
        S = S * np.exp(-F32(5.0 * dt * float(smooth(0.10, 0.28, t))) * smooth(0.45, 1.2, Y) * smooth(0.9, 0.3, far))
        G.q["S"] = S.astype(F32)
        mask = np.clip(2.0 * S, 0, 1).astype(F32)
        early = float(np.exp(-t / c["turb_tau"]))
        f = G.confine(c["confine1"] + (c["confine0"] - c["confine1"]) * early, mask)
        f += (0.8 * nb + 1.1 * ns) * ((c["turb1"] + c["turb0"] * early) * mask)
        f[1] -= c["fall"] * np.minimum(S, 1) + c["slump"] * float(smooth(0.14, 0.35, t) * smooth(1.6, 0.8, t)) * mask * smooth(0.5, 1.3, Y)
        # 床の近くは外へ流れ続ける
        ow = c["flow"] * float(smooth(0.08, 0.2, t) * np.exp(-t / 0.9)) * mask * smooth(1.0, 0.2, Y) * smooth(0.1, 0.5, far)
        f[0] += ow * X / far; f[2] += ow * Z / far
        f[0] += c["wind"] * mask * 1.5 * float(smooth(0.2, 0.8, t))
        G.add_force(f, dt)
        k = c["drag"] * float(smooth(0.03, 0.12, t)) * (0.25 + 0.75 * float(np.exp(-t / 0.5)))
        for a in (G.u, G.v, G.w):
            a *= F32(np.exp(-k * dt))
        G.project(div)
        G.advect(dt)
        G.t += dt; step += 1
        if step % 25 == 0:
            print(f"step {step} t={G.t:.3f} dx={G.dx:.4f} vmax={G.max_speed():.1f} wall={time.time() - t0:.0f}s", flush=True)
    with open(os.path.join(out, "meta.json"), "w", encoding="utf-8") as fp:
        json.dump({"frames": meta, "cfg": c, "n": n, "seed": seed}, fp)
    print(f"done {idx} frames {time.time() - t0:.0f}s", flush=True)


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True)
    ap.add_argument("--n", type=int, default=144)
    ap.add_argument("--seed", type=int, default=11)
    ap.add_argument("--set", nargs="*", default=[])
    a = ap.parse_args()
    cfg = dict(CFG)
    for kv in a.set:
        k, v = kv.split("=", 1)
        cfg[k] = json.loads(v)
    run(cfg, a.n, a.out, a.seed)
