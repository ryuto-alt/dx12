"""爆発（p_explosion の火の玉と煙）の計算。gas3d.py を使い、出すコマごとに .npz を書く。
  python explosion.py --out DIR [--n 160] [--seed 7] [--until 4.4] [--set 名前=値 ...]
単位は m と秒。床は y = 0、x と z は 0 が中心。傘の半径は約 1.6 m。
"""
import argparse
import json
import os
import time

import numpy as np

import gas3d as g3

F32 = np.float32

CFG = dict(
    # 燃料: 不ぞろいな塊の集まり（中心 x y z, 半径, 点く時刻）。最後の 2 つが 0.35 秒の 2 度目の破裂
    blobs=[(0.02, 0.54, 0.00, 0.38, 0.0), (-0.12, 1.00, 0.04, 0.34, 0.0), (0.12, 1.38, -0.05, 0.25, 0.0), (0.34, 0.66, -0.12, 0.25, 0.0),
           (-0.38, 0.76, -0.06, 0.23, 0.0), (0.04, 0.42, 0.30, 0.18, 0.0), (-0.30, 1.22, -0.10, 0.15, 0.0)],
    second=[(0.55, 1.75, -0.50, 0.19, 0.34), (0.38, 1.98, -0.55, 0.14, 0.37)],
    # 主な噴き出し（向き x y z, 強さ, 幅）。左上・右前・真上の 3 本で左右の対称を崩す
    mains=[(-0.66, 0.70, -0.28, 1.0, 0.30), (0.62, 0.42, -0.62, 0.8, 0.26), (0.18, 0.97, 0.10, 1.15, 0.34)],
    # 大きな噴き出し（向き x y z, 届く長さ m, 幅 rad, 終わる秒）。火の玉の輪郭を突き破る、長さの不ぞろいな腕。0.3 秒ごろまで形が残る
    spouts=[(-0.80, 0.66, -0.12, 3.5, 0.17, 0.15), (0.90, 0.40, -0.20, 3.1, 0.15, 0.13), (0.34, 1.0, 0.05, 3.9, 0.15, 0.15), (-0.95, 0.20, -0.30, 2.5, 0.14, 0.11), (0.70, 0.95, -0.35, 2.7, 0.12, 0.12)],
    spout_rate=15.0, smoke_feed=2.2, smoke_until=2.5,
    lift=20.0, lift_until=0.07,          # 起爆の勢いの上向きの分（m/s）
    stem=0.62, stem_until=0.95,           # 根元で燃え続ける量（1/s）と終わり。細い首になる
    neck=34.0, roll=36.0, floor_eat=14.0, # 首へ吸い込む力 m/s2、傘を巻かせる力 m/s2、床に広がった煙が薄れる速さ 1/s
    flame_speed=22.0,     # 火が燃料を渡る速さ m/s
    burn=60.0,            # 燃える速さ 1/s
    expand=4.35,           # 燃え切ったときの体積の log
    jets=8, jet_speed=46.0, jet_width=0.20, jet_until=0.035,   # 星形の噴き出し
    buoy=11.0,            # T = 1 の浮力 m/s2
    cool_rad=0.34, cool_mix=0.22, diff_t=0.006,
    confine0=0.9, confine1=0.38,
    turb0=190.0, turb1=14.0, turb_tau=0.21,   # 乱れを足す力 m/s2（始まり → 終わり）
    patch=0.46, brake=3.6, fade=0.05, wind=0.16, dust=0.9, dust_speed=2.2,
    size0=2.6, size1=8.0, zoom=1.22,
)


def frame_times(until):
    """コマの時刻。速い始まりは細かく、遅い終わりは粗く。"""
    t, o = 0.0, []
    while t < until + 1e-6:
        o.append(round(t, 5))
        t += 1 / 60 if t < 0.10 else 1 / 40 if t < 0.25 else 1 / 24 if t < 0.8 else 1 / 14 if t < 1.6 else 1 / 9 if t < 2.6 else 1 / 6
    return o


def smooth(a, b, x):
    t = np.clip((x - a) / (b - a), 0, 1)
    return t * t * (3 - 2 * t)


def run(cfg, n, out, seed, until):
    os.makedirs(out, exist_ok=True)
    dx1 = cfg["size1"] / n
    G = g3.Gas((n, n, n), cfg["size0"] / n, ("F", "S", "T", "D", "H", "cx", "cy", "cz"))
    big, small = g3.noise_tile(seed, 64, 2, 7), g3.noise_tile(seed + 1, 64, 5, 20, -1.2)
    rng = np.random.default_rng(seed + 2)
    # 噴き出しの向き。上半球に散らす（強さもまちまち）
    k = np.arange(cfg["jets"]) + 0.5
    ph = k * 2.39996 + rng.uniform(-0.5, 0.5, k.size)
    cy = np.clip(0.18 + 0.80 * k / k.size + rng.uniform(-0.08, 0.08, k.size), 0.04, 0.99)
    dirs = np.stack([np.cos(ph) * np.sqrt(1 - cy ** 2), cy, np.sin(ph) * np.sqrt(1 - cy ** 2)], 1).astype(F32)
    amp = rng.uniform(0.2, 0.55, k.size).astype(F32)
    wid = np.full(k.size, cfg["jet_width"], F32)
    mn = np.array(cfg["mains"], F32)
    dirs = np.concatenate([dirs, mn[:, :3] / np.linalg.norm(mn[:, :3], axis=1, keepdims=True)]); amp = np.concatenate([amp, mn[:, 3]]); wid = np.concatenate([wid, mn[:, 4]])

    def blobs(lst):
        X, Y, Z = G.centers()
        r = g3.sample_tile(small, (n, n, n), G.org, G.dx, 0.9, (0.3, 0.1, 0.7))[0] * 0.05
        f = np.zeros((n, n, n), F32)
        for (x, y, z, rad, _) in lst:
            d = np.sqrt((X - x) ** 2 + (Y - y) ** 2 + (Z - z) ** 2) + r
            f = np.maximum(f, smooth(rad, rad * 0.72, d).astype(F32))
        return f

    def rich():   # 燃え方のむら。濃すぎる所は温度が上がらず、黒い煤のまま渦に巻かれる
        a = g3.sample_tile(big, (n, n, n), G.org, G.dx, 1.15, (0.8, 0.5, 0.2)) + 0.7 * g3.sample_tile(small, (n, n, n), G.org, G.dx, 1.0, (0.2, 0.9, 0.4))
        return np.clip(0.80 + cfg["patch"] * a[0], 0.12, 1.25).astype(F32)

    def reset_map():
        X, Y, Z = G.centers()
        s = (n, n, n)
        G.q["cx"], G.q["cy"], G.q["cz"] = (np.broadcast_to(a, s).copy() for a in (X, Y, Z))

    G.q["F"] = blobs(cfg["blobs"])
    G.q["S"] = 0.25 * G.q["F"]
    G.q["H"] = rich()   # 膨らむ気体と一緒に運ばれる
    reset_map()
    fired2 = False
    times, idx, t_wall, step = frame_times(until), 0, time.time(), 0
    meta = []
    while True:
        if G.t >= times[idx] - 1e-6:
            save(G, out, idx, meta)
            reset_map()
            idx += 1
            if idx >= len(times):
                break
        dt = min(1 / 60, 2.6 * G.dx / max(G.max_speed(), 0.5), times[idx] - G.t)
        if G.t < 0.12:
            dt = min(dt, 0.0035)
        if G.near_edge("S", 0.02, 0.06) and G.dx < dx1:
            X, Y, Z = G.centers()
            for c, a in (("cx", X), ("cy", Y), ("cz", Z)):
                G.q[c] = G.q[c] - a
            G.grow(min(cfg["zoom"], dx1 / G.dx))
            X, Y, Z = G.centers()
            for c, a in (("cx", X), ("cy", Y), ("cz", Z)):
                G.q[c] = G.q[c] + a
        F, S, T, D = (G.q[c] for c in "FSTD")
        X, Y, Z = G.centers()
        if not fired2 and G.t >= cfg["second"][0][4]:
            fired2 = True
            f = blobs(cfg["second"])
            F = np.maximum(F, f); S = np.maximum(S, 0.25 * f)
            G.q["H"] = np.where(f > 0.01, rich(), G.q["H"])
        # 燃える。火の先は中心から外へ渡る（燃え残りがまだらになる）
        if 0.06 < G.t < cfg["stem_until"]:   # 根元の火。首と、内側から見える火を保つ
            d = np.sqrt((X - 0.03) ** 2 + ((Y - 0.22) * 1.2) ** 2 + Z ** 2)
            F = F + F32(cfg["stem"] * dt * (1 - G.t / cfg["stem_until"])) * smooth(0.24, 0.10, d).astype(F32)
        if 0.7 < G.t < cfg["smoke_until"]:   # 幹と足元の煙。火が消えたあとも細く昇り続ける
            d = np.sqrt((X - 0.03) ** 2 + ((Y - 0.18) * 1.1) ** 2 + Z ** 2) * (1 + 0.25 * g3.sample_tile(small, (n, n, n), G.org - np.array([0, 1.2 * G.t, 0]), G.dx, 0.9, (0.4, 0.1, 0.6))[0])
            S = np.minimum(S + F32(cfg["smoke_feed"] * dt * float(smooth(0.7, 1.1, G.t) * smooth(cfg["smoke_until"], cfg["smoke_until"] - 0.8, G.t))) * smooth(0.46, 0.14, d).astype(F32), 1.3)
        if G.t < cfg["stem_until"] + 0.2:
            c0, t0 = ((0, 0.3, 0), 0.0) if not fired2 else (cfg["second"][0][:3], cfg["second"][0][4])
            R = np.sqrt((X - c0[0]) ** 2 + (Y - c0[1]) ** 2 + (Z - c0[2]) ** 2)
            lit = smooth(-0.06, 0.06, cfg["flame_speed"] * (G.t - t0 + 0.012) * (1 + 4 * (G.t - t0)) - R)
            if not fired2:
                lit = np.maximum(lit, smooth(0.04, 0.10, F32(G.t)))
            else:
                lit = np.maximum(lit, smooth(1.0, 0.8, Y))
            b = F * (1 - np.exp(-cfg["burn"] * dt)) * lit
        else:
            b = np.zeros_like(F)
        F = F - b
        T = np.minimum(T + 1.25 * b * G.q["H"] * (1 - 0.35 * float(smooth(0.25, 0.5, G.t)) * smooth(1.0, 0.4, Y)), 1.25)
        S = np.minimum(S + 1.0 * b, 1.3)
        T = T * np.exp(-2.0 * dt * float(smooth(0.35, 0.7, G.t)) * smooth(1.3, 0.2, Y))   # 根元は先に冷えて、赤い首になる（白い塊のまま残さない）
        src = (cfg["expand"] * b / dt).astype(F32)
        # 冷える（放射は高温ほど速い）
        T = T / (1 + 3 * cfg["cool_rad"] * dt * np.clip(T, 0, 2) ** 3) ** (1 / 3) * np.exp(-cfg["cool_mix"] * dt)
        kd = min(cfg["diff_t"] * dt / G.dx ** 2, 0.14)
        L = np.zeros_like(T)
        L[1:-1, 1:-1, 1:-1] = (T[2:, 1:-1, 1:-1] + T[:-2, 1:-1, 1:-1] + T[1:-1, 2:, 1:-1] + T[1:-1, :-2, 1:-1] + T[1:-1, 1:-1, 2:] + T[1:-1, 1:-1, :-2] - 6 * T[1:-1, 1:-1, 1:-1])
        T = T + kd * L
        S = np.maximum(S - cfg["fade"] * dt * smooth(0.6, 1.6, G.t), 0)   # 薄い所から食われて消える
        # 床に広がった煙は早く薄れる（裾の広い台形にしない。床の埃は別の層が描く）
        far = np.sqrt(X ** 2 + Z ** 2)
        S = S * np.exp(-cfg["floor_eat"] * dt * float(smooth(0.08, 0.20, G.t)) * smooth(0.9, 0.15, Y) * smooth(0.55, 1.2, far) * float(1 - 0.85 * smooth(0.7, 1.1, G.t)))
        # 床の埃: 床の近くの風が強い所から巻き上がる
        cv = G.center_vel()
        sp = np.sqrt(cv[0][:, :2] ** 2 + cv[2][:, :2] ** 2)
        r2 = np.sqrt(X ** 2 + Z ** 2)
        D = D.copy()
        D[:, :2] = np.minimum(D[:, :2] + cfg["dust"] * dt * np.maximum(sp - cfg["dust_speed"], 0) * smooth(3.6, 1.6, r2), 0.8)
        for c, a in zip("FSTD", (F, S, T, D)):
            G.q[c] = a.astype(F32)
        # 力
        mask = np.clip(S + D, 0, 1).astype(F32)
        early = float(np.exp(-G.t / cfg["turb_tau"]))
        if fired2:
            early += 0.35 * float(np.exp(-(G.t - 0.34) / 0.12))
        eps = cfg["confine1"] + (cfg["confine0"] - cfg["confine1"]) * min(early, 1)
        f = G.confine(eps * 9.0, mask)
        A = cfg["turb1"] + cfg["turb0"] * early
        size = 1.9 * (0.55 + 0.45 * min(G.t / 0.3, 1.0))   # 乱れの模様は火の玉と一緒に大きくなる
        up = 0.8 * G.t
        nb = g3.sample_tile(big, mask.shape, G.org - np.array([0, up, 0]), G.dx, F32(0.5 / size), (0.1, 0.2, 0.3))
        ns = g3.sample_tile(small, mask.shape, G.org - np.array([0, up, 0]), G.dx, F32(1.15 / size), (0.6, 0.4, 0.9))
        f += (0.8 * nb + 1.3 * ns) * (A * mask)
        f[1] += cfg["buoy"] * G.q["T"] + 0.12 * np.minimum(S, 1)
        f[0] += (cfg["wind"] - 0.0) * mask * 1.2
        # 足元の火と煙を、軸に沿って傘へ吸い上げる（足元だけの別の焚き火にしない）
        f[1] += (17.0 * float(smooth(0.15, 0.35, G.t) * (1 - 0.72 * smooth(0.9, 1.5, G.t)))) * mask * smooth(2.4, 1.2, Y) * np.exp(-(X ** 2 + Z ** 2) / 0.5 ** 2)
        # 傘と首: 火の高さを中心にした渦の輪（内側は上へ、外側は下へ）と、下の方で軸へ集まる流れ
        hot = G.q["T"] * mask
        tot = float(hot.sum()) + 1e-6
        yc = float((hot * Y).sum()) / tot * 1.15
        cx, cz = (float((hot * a).sum()) / tot for a in (X, Z))
        rr = np.sqrt((X - cx) ** 2 + (Z - cz) ** 2) + 1e-3
        ring = 0.95 + 0.55 * min(G.t, 1.2)
        g = float(smooth(0.10, 0.30, G.t) * (1 - smooth(1.1, 1.9, G.t)))
        if g > 0:
            h = np.exp(-((Y - yc) / (1.1 * ring)) ** 2) * mask * (g * cfg["roll"])
            f[1] += h * (1 - 1.8 * smooth(0.5 * ring, 1.4 * ring, rr))
            out_r = h * np.clip((Y - yc) / ring, -1, 1) * 0.9 * smooth(0.1, 0.5 * ring, rr) / rr   # 上では外へ、下では内へ
            f[0] += out_r * (X - cx); f[2] += out_r * (Z - cz)
            pull = mask * (g * cfg["neck"]) * smooth(yc * 0.85, yc * 0.45, Y) * smooth(0.15, 0.5, rr) / rr
            f[0] -= pull * (X - cx * Y / max(yc, 0.3)); f[2] -= pull * (Z - cz * Y / max(yc, 0.3))
            # 首のまわりに取り残された煙は薄れていく
            G.q["S"] *= np.exp(-F32(3.2 * g * dt * (1 - 0.8 * float(smooth(0.8, 1.2, G.t)))) * smooth(yc * 0.75, yc * 0.40, Y) * smooth(0.55, 1.25, rr)).astype(F32)
        G.add_force(f, dt)
        G.v *= F32(np.exp(-4.6 * float(smooth(0.30, 0.75, G.t)) * dt))   # 昇る勢いが落ちて、傘が画面の中にとどまる
        if G.t < cfg["lift_until"]:
            up1 = np.zeros((3,) + mask.shape, F32)
            up1[1] = np.exp(-(X ** 2 + Z ** 2) / 0.55 ** 2) * mask * (cfg["lift"] / cfg["lift_until"])
            G.add_force(up1, dt)
        if G.t < max(m[5] for m in cfg["spouts"]):
            # 腕: 先端 tip までの円錐を、熱い煤で満たしながら速さを合わせる。太さと長さは模様で崩す
            R = np.sqrt(X ** 2 + (Y - 0.45) ** 2 + Z ** 2) + 1e-4
            cv = G.center_vel(); jv = np.zeros((3,) + mask.shape, F32); ws = np.zeros(mask.shape, F32)
            S, T = G.q["S"], G.q["T"]
            for x, y, z, ln, wd, en in cfg["spouts"]:
                if G.t >= en:
                    continue
                d = np.array([x, y, z]) / np.linalg.norm([x, y, z])
                ca = np.clip((X * d[0] + (Y - 0.45) * d[1] + Z * d[2]) / R, -1, 1)
                e = 1 - np.exp(-cfg["spout_rate"] * (G.t + dt)); tip = ln * e
                wob = np.clip(1 + 0.28 * nb[0] + 0.20 * ns[1], 0.35, 1.9)
                w = np.exp(-2 * (1 - ca) / (wd * wob) ** 2) * smooth(tip * 1.04, tip * 0.72, R * (1 + 0.07 * ns[2] + 0.06 * nb[1]))
                fill = w * np.clip(0.75 + 0.35 * ns[0], 0, 1.2) * smooth(en, en - 0.05, G.t)
                S = np.maximum(S, 0.95 * fill); T = np.maximum(T, 1.05 * fill * G.q["H"].clip(0.45, 1.2))
                for a in range(3):
                    jv[a] += (d[a] * ln * cfg["spout_rate"] * (1 - e) * np.clip(R / max(tip, 0.1), 0.2, 1.1) * w).astype(F32)
                ws += w
            G.q["S"] = S.astype(F32); G.q["T"] = T.astype(F32)
            G.add_force((jv / np.maximum(ws, 1) - cv) * np.clip(ws, 0, 1) * F32(0.6 / max(dt, 1e-4)), dt)
        if G.t < cfg["jet_until"]:
            R = np.sqrt(X ** 2 + (Y - 0.32) ** 2 + Z ** 2) + 1e-4
            P = np.stack([np.broadcast_to(X / R, mask.shape), np.broadcast_to((Y - 0.32) / R, mask.shape), np.broadcast_to(Z / R, mask.shape)])
            jet = np.zeros(mask.shape, F32)
            for d, a, wd in zip(dirs, amp, wid):
                ca = np.clip(P[0] * d[0] + P[1] * d[1] + P[2] * d[2], -1, 1)
                jet += a * np.exp(-2 * (1 - ca) / wd ** 2)
            jet *= smooth(0.7, 0.2, R) * np.minimum(G.q["S"] * 6 + F, 1)
            G.add_force((P * jet * (cfg["jet_speed"] / cfg["jet_until"])).astype(F32), dt)
        # 爆風の勢いは周りの空気を押して急に衰える（粘って止まる）。床をはう流れはさらに速く弱る
        k = cfg["brake"] * float(smooth(0.05, 0.16, G.t) * (1 - 0.88 * smooth(0.35, 0.9, G.t)))
        if k > 0:
            for a, m in ((G.u, 2.1), (G.w, 2.1), (G.v, 0.8)):
                a *= F32(np.exp(-k * m * dt))
        G.project(src)
        G.advect(dt)
        G.t += dt
        step += 1
        if step % 20 == 0:
            print(f"step {step} t={G.t:.3f} dx={G.dx:.4f} vmax={G.max_speed():.1f} Tmax={G.q['T'].max():.2f} wall={time.time() - t_wall:.0f}s", flush=True)
    with open(os.path.join(out, "meta.json"), "w", encoding="utf-8") as fp:
        json.dump({"frames": meta, "cfg": cfg, "n": n, "seed": seed}, fp)
    print(f"done {idx} frames {time.time() - t_wall:.0f}s", flush=True)


def save(G, out, idx, meta):
    """中身のある箱だけを切り出して書く。disp = 前のコマのどこから来たか（m）。"""
    den = np.maximum(G.q["S"] + G.q["F"], G.q["D"])
    m = den > 0.012
    lo, hi = np.zeros(3, int), np.array(den.shape)
    if m.any():
        for ax in range(3):
            i = np.nonzero(m.any(axis=tuple(a for a in range(3) if a != ax)))[0]
            lo[ax], hi[ax] = max(i[0] - 2, 0), min(i[-1] + 3, den.shape[ax])
    lo[1] = 0
    s = tuple(slice(a, b) for a, b in zip(lo, hi))
    X, Y, Z = G.centers()
    disp = np.stack([(G.q["cx"] - X)[s], (G.q["cy"] - Y)[s], (G.q["cz"] - Z)[s]])
    o = G.org
    box = [o[0] + lo[2] * G.dx, lo[1] * G.dx, o[2] + lo[0] * G.dx, o[0] + hi[2] * G.dx, hi[1] * G.dx, o[2] + hi[0] * G.dx]
    np.savez(os.path.join(out, f"f{idx:03d}.npz"), t=G.t, dx=G.dx, box=np.array(box, F32), S=(G.q["S"] + G.q["F"])[s].astype(np.float16),
             T=G.q["T"][s].astype(np.float16), D=G.q["D"][s].astype(np.float16), disp=disp.astype(np.float16))
    meta.append({"t": G.t, "dx": G.dx, "box": [float(b) for b in box], "size": [int(b - a) for a, b in zip(lo, hi)]})
    print(f"frame {idx} t={G.t:.4f} dx={G.dx:.4f} cells(z,y,x)={hi - lo} box={np.round(box, 2)}", flush=True)


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True)
    ap.add_argument("--n", type=int, default=160)
    ap.add_argument("--seed", type=int, default=7)
    ap.add_argument("--until", type=float, default=4.4)
    ap.add_argument("--set", nargs="*", default=[])
    a = ap.parse_args()
    cfg = dict(CFG)
    for kv in a.set:
        k, v = kv.split("=", 1)
        cfg[k] = json.loads(v)
    run(cfg, a.n, a.out, a.seed, a.until)
