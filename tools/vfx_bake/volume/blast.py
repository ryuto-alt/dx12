"""爆発（p_explosion）の計算の GPU 版。燃え残りが膨らみ続けて、もこもこが割れて出る。gasgpu.py を使う。
  python blast.py --out DIR [--type army|grenade|fuel] [--n 128] [--until 4.4] [--wall 540] [--set 名前=値 ...]
army = 榴弾・ロケット（地面で爆ぜる。火は一瞬、黒い煤と土の煙が主役）、fuel = 燃料の火の玉（大きな橙の火が昇る）
--wall 秒を超えたら途中の状態を DIR/state.pt に書いて終わる。同じ命令をもう 1 度流すと続きから計算する（結果は通しと同じ）。
出力: DIR/fNNN.npz = t, dx, box, S（濃さ = 煤 + 土、等倍）, E（そのうち土の割合、半分）, T（温度、半分）, V（速度 m/s xyz、1/4）, G（近くの火、1/4）, C（模様の座標 2 組 m、1/4）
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
from gasgpu import smooth, ten

CFG = dict(
    # 燃料の塊（中心 x y z, 半径）
    blobs=[(0.02, 0.54, 0.00, 0.38), (-0.12, 1.00, 0.04, 0.34), (0.12, 1.38, -0.05, 0.25), (0.34, 0.66, -0.12, 0.25),
           (-0.38, 0.76, -0.06, 0.23), (0.04, 0.42, 0.30, 0.18), (-0.30, 1.22, -0.10, 0.15)],
    igniters=[(0.02, 0.35, 0.0, 0.0), (0.30, 0.80, -0.10, 0.018), (-0.35, 0.95, 0.0, 0.034), (0.10, 1.35, -0.05, 0.050)],   # 起爆点（x y z, 点く秒）
    flame_speed=22.0,
    burn_fast=60.0, expand_fast=4.35,      # 起爆: 速く燃えて一気に膨らむ分
    resid=0.36, burn_slow=5.0, expand_slow=4.6, heat_slow=2.6,   # 燃え残り: 熱い所でゆっくり燃え、膨らみ続ける
    lump=0.55,                             # 燃え方と膨らみのむら（塊の大きさ）
    suck=1.6, suck_t=(0.11, 0.20),         # 膨らんだ直後の、少しのしぼみ（1/s）
    spouts=[(-0.80, 0.66, -0.12, 3.5, 0.17, 0.15), (0.90, 0.40, -0.20, 3.1, 0.15, 0.13), (0.34, 1.0, 0.05, 3.9, 0.15, 0.15), (-0.95, 0.20, -0.30, 2.5, 0.14, 0.11), (0.70, 0.95, -0.35, 2.7, 0.12, 0.12)],
    spout_rate=15.0,
    lift=20.0, lift_until=0.07,
    stem=0.62, stem_until=0.95, smoke_feed=2.2, smoke_until=2.5,
    neck=34.0, roll=36.0, floor_eat=14.0,
    wind_thin=1.0, lift_late=0.0,          # 薄い煙にも風を効かせる倍率、2 秒より後に根元の煙を細く昇らせる力 m/s2
    lean=(0.0, 0.0), uneven=0.0, slim=0.0,   # 首と傘の軸の傾き（x, z。高さ 1m あたり m）、傘の輪の不ぞろい 0..1、0.25 秒より後に下の方の膨らみと火を減らして首を細くする割合 0..1
    ring=(0.95, 0.55), roll_t=(1.1, 1.9), core=17.0, roll_smoke=0.0,   # 傘の渦の輪の半径（始まり m、広がり m/s）、渦が弱まる時間、中心だけを押し上げる力 m/s2、火が消えた後も煙で渦の中心を追う割合
    buoy=11.0, cool_rad=0.40, cool_mix=0.24,
    confine0=2.0, confine1=1.2, calm=0.2,
    turb0=150.0, turb1=11.0, turb_tau=0.21,
    edge0=260.0, edge1=26.0, edge_cells=11.0,   # 縁だけに掛ける細かい乱れ（強さ m/s2、波長 = 格子いくつ分）
    brake=3.6, fade=0.30, wind=0.16,
    size0=2.6, size1=7.4, zoom=1.22,
    sub0=8, sub1=2.5, cfl0=1.6, cfl1=2.6,       # 1/60 秒あたりの刻みと、1 刻みで進む格子の数

    soot=1.0,                              # 燃えて出る煤の倍率
    smoke_lift=0.12,                       # 冷えた煙がまだ昇る力 m/s2
    # 土（冷たく重い煙）
    bed=0.0, bed_r=0.8,                    # 起爆の前に地面にある土の濃さと半径
    earth=0, earth_len=(2.2, 5.6), earth_wid=(0.055, 0.12), earth_tilt=(8.0, 66.0), earth_end=(0.10, 0.22), earth_rate=11.0,   # 土の柱の数、長さ m、太さ rad、真上からの傾き、終わる秒
    puffs=[],                              # 遅れて次々に爆ぜる塊（x y z, 半径, 始まる秒, 長さ, 燃料の濃さ）。火の塊が 2〜3 個積み上がる
    vdamp=4.6,                             # 昇る勢いの止まり方 1/s
    wind_h=2.5,                            # 横風がこの高さで一番強くなる m
    rise=[], rise_t=(0.30, 0.75, 2.2),     # 煙を持ち上げる柱（x, z, 半径 m, 強さ m/s2）と、始まり・全開・弱まり始める秒。全体を同じ力で上げると箱のまま昇るので、数本に絞って頭をめくらせる
    wisp=0.0,                              # 高く飛んだ薄い切れ端を消す速さ 1/s
    soot_dip=0.0,                          # 0.3〜0.6 秒に湧く煤を減らす割合（裂け目の火を見せる）
    lobe=0.0,                              # 膨らみの止まり方のむら。大きいほど、輪郭が不ぞろいな塊になる
    fine=0.42,                             # 起爆の乱れのうち、細かい方の割合
    brake_xz=2.1, brake_y=0.8,
    streaks=0, streak_v=(15.0, 33.0), streak_tilt=(18.0, 80.0), streak_r=(0.045, 0.130), streak_end=(0.30, 0.95), streak_drag=3.1,   # 弾道で飛ぶ土の塊が引く細い尾: 本数、初速 m/s、仰角、太さ m、尾が切れる秒、空気抵抗 1/s
    out=(9.0, 10.0, 0.0),                  # 火が消えていく時間（始まり、終わり、速さ 1/s）
    darken=0.0,                            # 煤に巻かれた土が黒くなる速さ 1/s
    dust_fade=0.0, earth_grav=0.0, surge=0.0, surge_speed=2.0,   # 土が落ちる力 m/s2、床をはう風が巻き上げる量
)

ARMY = dict(
    # 大 1・中 3・小 7。中心は右へ寄せ、左右をそろえない
    blobs=[(0.12, 0.05, 0.02, 0.42), (-0.24, 0.12, 0.10, 0.25), (0.42, 0.20, -0.10, 0.23), (0.10, 0.44, -0.08, 0.22),
           (-0.46, 0.06, -0.08, 0.13), (0.30, 0.46, 0.14, 0.12), (-0.14, 0.40, 0.16, 0.13), (0.62, 0.06, 0.10, 0.12),
           (-0.30, 0.34, -0.12, 0.09), (0.50, 0.40, 0.02, 0.08), (0.02, 0.66, 0.04, 0.10)],
    igniters=[(0.12, 0.05, 0.0, 0.0), (0.40, 0.22, -0.08, 0.008), (-0.26, 0.15, 0.08, 0.016), (0.06, 0.5, 0.0, 0.022)],
    flame_speed=40.0, burn_fast=95.0, expand_fast=6.2, resid=0.40, burn_slow=3.8, expand_slow=4.4, heat_slow=3.0, lump=0.95, soot=2.5,
    puffs=[(0.42, 0.95, -0.14, 0.33, 0.050, 0.035, 1.0), (-0.34, 1.20, 0.05, 0.21, 0.095, 0.030, 0.95), (0.62, 0.55, 0.18, 0.15, 0.080, 0.030, 1.0),
           (0.10, 1.85, -0.10, 0.27, 0.165, 0.040, 0.95), (0.62, 1.55, 0.05, 0.14, 0.200, 0.030, 0.9), (-0.55, 0.60, -0.10, 0.12, 0.130, 0.030, 1.0),
           # 煤の殻のすぐ内側で爆ぜて、破って出る。裂け目の火を 0.6 秒まで残す。どこから見ても見えるように全方向へ
           (0.55, 1.35, -1.25, 0.30, 0.240, 0.050, 1.3), (-0.95, 1.10, -1.10, 0.26, 0.290, 0.050, 1.3), (1.45, 1.00, 0.55, 0.28, 0.270, 0.050, 1.3), (-0.35, 1.50, 1.30, 0.29, 0.300, 0.050, 1.3), (-1.50, 0.90, 0.45, 0.25, 0.330, 0.050, 1.3),
           (0.10, 2.35, -0.95, 0.27, 0.370, 0.060, 1.3), (1.15, 1.70, -1.05, 0.25, 0.410, 0.060, 1.3), (-0.55, 0.85, -1.85, 0.24, 0.440, 0.060, 1.3), (0.85, 2.10, 0.90, 0.26, 0.420, 0.060, 1.3), (-0.90, 2.05, -0.60, 0.22, 0.480, 0.060, 1.3)],
    cool_rad=0.22, cool_mix=0.12, out=(0.62, 0.92, 9.0), buoy=10.0, smoke_lift=0.9, vdamp=0.8, lobe=0.45, wisp=7.0,
    rise=[(0.15, 0.0, 0.85, 15.0), (-1.35, 0.55, 0.65, 9.5), (1.45, -0.75, 0.60, 13.0)],
    spouts=[(0.55, 0.80, -0.22, 2.9, 0.10, 0.10), (-0.70, 0.50, 0.25, 2.2, 0.09, 0.09)],
    spout_rate=19.0, lift=24.0, lift_until=0.06,
    stem=0.0, stem_until=0.0, smoke_feed=1.6, smoke_until=5.0, neck=6.0, roll=15.0, floor_eat=0.0, fade=0.15, wind=3.6, wind_h=4.5, soot_dip=0.25,
    confine0=5.0, confine1=2.2, calm=0.25, turb0=340.0, turb1=9.0, edge0=900.0, edge1=48.0, edge_cells=8.0, fine=0.75, turb_tau=0.27, brake=4.4, brake_xz=1.5, brake_y=1.15, cfl0=1.2, cfl1=1.6,
    bed=0.6, bed_r=0.85, streaks=36, streak_v=(16.0, 31.0), streak_r=(0.085, 0.20), streak_end=(0.24, 0.55), earth_grav=5.0, surge=1.5, dust_fade=0.24, darken=5.0,
    size0=2.4, size1=11.6,
)

# 手榴弾: 高さ約 3m。火は一瞬で小さく、土と埃が主役
GRENADE = dict(ARMY,
    blobs=[(0.03, 0.03, 0.0, 0.20), (-0.12, 0.05, 0.05, 0.12), (0.16, 0.10, -0.04, 0.10), (0.03, 0.22, 0.02, 0.09), (-0.05, 0.16, -0.12, 0.06)],
    igniters=[(0.0, 0.03, 0.0, 0.0), (0.12, 0.1, 0.0, 0.005)], puffs=[(-0.10, 0.45, 0.03, 0.09, 0.03, 0.02, 0.9)],
    resid=0.12, cool_rad=5.0, cool_mix=3.0, soot=1.3, out=(0.10, 0.20, 14.0), spouts=[(0.3, 0.9, -0.1, 1.5, 0.12, 0.07)],
    lift=16.0, lift_until=0.05, lobe=0.3, wisp=5.0, rise=[], bed=0.9, bed_r=0.45, streaks=32, streak_v=(9.0, 21.0), streak_r=(0.028, 0.080), streak_end=(0.22, 0.6), surge=1.1, darken=1.5,
    smoke_feed=0.0, roll=6.0, neck=0.0, smoke_lift=0.7, vdamp=1.5, dust_fade=0.55, fade=0.40, wind=1.0, wind_h=2.5, soot_dip=0.0, size0=1.5, size1=6.4,
)
# 着弾の土煙: 火も煤もほぼ無い。土が針のように噴き上がり、塊になって落ちる。高さ約 2m
DIRT = dict(GRENADE,
    blobs=[(0.0, 0.02, 0.0, 0.050), (0.04, 0.03, -0.02, 0.032), (-0.03, 0.05, 0.03, 0.028)], igniters=[(0.0, 0.02, 0.0, 0.0)], puffs=[],
    resid=0.0, soot=0.04, out=(0.0, 0.02, 60.0), expand_fast=4.6, spouts=[(0.10, 1.0, -0.05, 0.5, 0.10, 0.05)], lift=8.0, lift_until=0.05,
    bed=1.1, bed_r=0.18, streaks=46, streak_v=(4.0, 14.0), streak_tilt=(42.0, 88.0), streak_r=(0.024, 0.075), streak_end=(0.08, 0.30), streak_drag=3.4, lobe=0.45, wisp=3.5,
    surge=0.35, surge_speed=0.8, darken=0.0, buoy=0.0, smoke_lift=0.0, roll=0.0, turb0=70.0, turb1=4.0, edge0=220.0, edge1=20.0, earth_grav=6.5,
    dust_fade=0.40, wind=0.9, wind_h=1.4, size0=0.9, size1=3.4,
)
# 燃料の爆発（車両・ドラム缶）: 大きな橙の火の玉が、転がりながら昇って黒煙に変わる。火は 1.5 秒ほど、頭はきのこ形
FUEL = dict(ARMY,
    blobs=[(0.05, 0.50, 0.00, 0.44), (-0.30, 0.42, 0.16, 0.30), (0.42, 0.56, -0.16, 0.30), (0.06, 0.98, -0.06, 0.30), (-0.22, 0.80, -0.26, 0.20), (0.26, 0.84, 0.28, 0.21), (-0.52, 0.70, -0.04, 0.14), (0.66, 0.34, 0.12, 0.15)],
    igniters=[(0.05, 0.35, 0.0, 0.0), (0.40, 0.55, -0.15, 0.018), (-0.30, 0.45, 0.15, 0.034), (0.05, 1.0, -0.05, 0.050)],
    puffs=[(0.45, 1.70, -0.35, 0.30, 0.120, 0.050, 1.2), (-0.60, 1.40, 0.30, 0.28, 0.180, 0.050, 1.2), (0.15, 2.30, 0.10, 0.30, 0.260, 0.060, 1.2), (-0.35, 0.50, -0.80, 0.24, 0.330, 0.060, 1.2), (0.80, 0.55, 0.40, 0.22, 0.450, 0.060, 1.1)],
    flame_speed=24.0, burn_fast=60.0, expand_fast=4.6, resid=0.76, burn_slow=2.1, expand_slow=6.4, heat_slow=4.2, lump=0.75, soot=2.3, soot_dip=0.0,
    cool_rad=0.10, cool_mix=0.10, out=(1.45, 2.20, 5.0), buoy=9.0, smoke_lift=0.55, vdamp=1.05, lobe=0.45, wisp=5.0, rise=[(0.30, 0.10, 0.85, 7.0), (-0.95, 0.45, 0.60, 4.5), (1.05, -0.70, 0.55, 6.0)],
    wind_thin=5.0, lift_late=5.0, lean=(0.16, 0.06), uneven=0.8, slim=0.85,
    stem=0.36, stem_until=1.15, smoke_feed=3.2, smoke_until=7.0, neck=44.0, roll=74.0, ring=(1.15, 0.85), roll_t=(2.0, 3.6), core=5.0, roll_smoke=0.25, fade=0.02, wind=3.6, wind_h=7.0,
    turb0=190.0, turb1=9.0, edge0=420.0, edge1=44.0, brake=3.8, brake_xz=1.9, brake_y=0.75, suck=0.8,
    bed=0.22, bed_r=0.9, streaks=10, streak_v=(9.0, 20.0), surge=0.7, dust_fade=0.12, darken=6.0, size0=2.8, size1=12.0,
)
TYPES = dict(dirt=DIRT, army=ARMY, grenade=GRENADE, fuel=FUEL)


def frame_times(until):
    o, k = [], 0
    while k / 60 < until + 1e-6:
        o.append(k / 60)
        k += 1 if k < 30 else 2 if k < 72 else 3 if k < 150 else 6 if k < 270 else 12
    return o


def run(cfg, n, out, seed, until, wall):
    os.makedirs(out, exist_ok=True)
    G = gg.Gas((n, n, n), cfg["size0"] / n, ("F", "S", "T", "H", "D"))
    big, small = gg.noise_tile(seed, 64, 2, 7), gg.noise_tile(seed + 1, 64, 5, 20, -1.2)
    dx1, times = cfg["size1"] / n, frame_times(until)
    idx = step = 0
    rng = np.random.default_rng(seed + 5)      # 土の柱: 向き・長さ・太さ・終わりがまちまち
    m = cfg["earth"]; u = lambda r: rng.uniform(*r, m)
    az, tilt = (np.arange(m) + rng.uniform(-0.35, 0.35, m)) * 2.39996, np.radians(u(cfg["earth_tilt"]))
    ln = u(cfg["earth_len"]) * (1.12 - 0.55 * tilt)
    earth = list(zip(np.sin(tilt) * np.cos(az), np.cos(tilt), np.sin(tilt) * np.sin(az), ln, u(cfg["earth_wid"]), u(cfg["earth_end"])))
    st = os.path.join(out, "state.pt")
    if not os.path.exists(st) and os.path.exists(os.path.join(out, "done")):
        print("計算済み"); return
    if os.path.exists(st):
        d = torch.load(st, map_location=gg.DEV, weights_only=True)
        G.dx, G.ox, G.t, idx, step, G.Ct = d["dx"], d["ox"], d["t"], d["idx"], d["step"], d["Ct"]
        G.Q, G.C, G.u, G.v, G.w = (d[k] for k in ("Q", "C", "u", "v", "w"))
        print(f"続きから: t={G.t:.3f} コマ {idx}", flush=True)
        del d
    else:
        X, Y, Z = G.centers()
        r = G.tile(small, 0.9, (0.3, 0.1, 0.7))[0] * 0.07 + G.tile(big, 0.8, (0.2, 0.6, 0.1))[1] * 0.05
        f = torch.zeros((n, n, n), device=gg.DEV)
        for x, y, z, rad in cfg["blobs"]:
            f = torch.maximum(f, smooth(rad, rad * 0.72, torch.sqrt((X - x) ** 2 + (Y - y) ** 2 + (Z - z) ** 2) + r))
        G["F"] = f; G["S"] = 0.25 * f
        G["D"] = cfg["bed"] * smooth(0.26, 0.10, Y + 0.6 * r) * smooth(cfg["bed_r"], cfg["bed_r"] * 0.7, torch.sqrt(X ** 2 + Z ** 2) + 2 * r)
        a = G.tile(big, 1.15, (0.8, 0.5, 0.2))[0] + 0.8 * G.tile(small, 1.0, (0.2, 0.9, 0.4))[0]
        G["H"] = (0.80 + cfg["lump"] * a).clamp(0.08, 1.5)     # 燃料のむら。膨らむ気体と一緒に運ばれて、大小の塊になる
    m = cfg["streaks"]                         # 飛び散る土: 上半球の全方向へ。片側（+x）に少し多い
    az, el = (np.arange(m) + rng.uniform(-0.5, 0.5, m)) * 2.39996, np.radians(u(cfg["streak_tilt"]))
    v0 = u(cfg["streak_v"]) * (1 + 0.18 * np.cos(az))
    fly = list(zip(np.stack((np.cos(el) * np.cos(az), np.sin(el), np.cos(el) * np.sin(az)), 1) * v0[:, None], cfg["streak_r"][0] + np.diff(cfg["streak_r"])[0] * rng.random(m) ** 2, u(cfg["streak_end"])))
    t0 = time.time()
    cost, mark = {}, [t0]
    def tick(k):
        torch.cuda.synchronize()
        n_ = time.time(); cost[k] = cost.get(k, 0) + n_ - mark[0]; mark[0] = n_
    while True:
        if G.t >= times[idx] - 1e-6:
            save(G, out, idx)
            tick("保存")
            idx += 1
            if idx >= len(times):
                break
            if time.time() - t0 > wall:
                torch.save(dict(dx=G.dx, ox=G.ox, t=G.t, idx=idx, step=step, Ct=G.Ct, Q=G.Q, C=G.C, u=G.u, v=G.v, w=G.w), st)
                print(f"MORE t={G.t:.3f} コマ {idx}/{len(times)} step {step} 最大メモリ {torch.cuda.max_memory_allocated() >> 20}MB 内訳 { {k: round(v, 1) for k, v in cost.items()} }", flush=True)
                return
        early_t = G.t < 0.3
        dt = min(1 / 60 / (cfg["sub0"] if early_t else cfg["sub1"]), (cfg["cfl0"] if early_t else cfg["cfl1"]) * G.dx / max(G.max_speed(), 0.5), times[idx] - G.t)
        if G.dx < dx1 and (G.near_edge("S", 0.02, 0.06) or G.near_edge("D", 0.10, 0.04)):
            G.grow(min(cfg["zoom"], dx1 / G.dx))
        X, Y, Z = G.centers()
        t = G.t
        if t > 0.8 and step % 4 == 0:                           # 箱が風下の煙を追う。端では薄く消す
            q = (G["S"] + G["D"]).sum((0, 1))
            if float((q * (X[0, 0] - G.ox)).sum() / (q.sum() + 1e-6)) > 5 * G.dx:
                G.follow(4); X, Y, Z = G.centers()
        if t > 0.8 or G.dx >= dx1 * 0.999:
            q = 0.06 * n * G.dx; half = 0.5 * n * G.dx
            G.Q[[1, 4]] *= torch.exp(-6 * dt * (1 - smooth(0, q, half - (X - G.ox).abs()) * smooth(0, q, half - Z.abs()) * smooth(0, q, n * G.dx - Y)))
        Fu, S, T, H, D = G.Q
        if 0.06 < t < cfg["stem_until"]:
            d = torch.sqrt((X - 0.03) ** 2 + ((Y - 0.22) * 1.2) ** 2 + Z ** 2)
            Fu = Fu + cfg["stem"] * 1.6 * dt * (1 - t / cfg["stem_until"]) * smooth(0.24, 0.10, d)
        nb = G.tile(big, 0.5 / (1.9 * (0.55 + 0.45 * min(t / 0.3, 1.0))), (0.1, 0.2, 0.3), 0.8 * t)
        ns = G.tile(small, 1.15 / (1.9 * (0.55 + 0.45 * min(t / 0.3, 1.0))), (0.6, 0.4, 0.9), 0.8 * t)
        if 0.7 < t < cfg["smoke_until"]:
            d = torch.sqrt((X - 0.03) ** 2 + ((Y - 0.18) * 1.1) ** 2 + Z ** 2) * (1 + 0.25 * ns[0])
            S = (S + cfg["smoke_feed"] * dt * smooth(0.7, 1.1, t) * smooth(cfg["smoke_until"], cfg["smoke_until"] - 0.8, t) * smooth(0.46, 0.14, d)).clamp(max=1.3)
        # 火が渡る: 起爆点ごとに、時間をずらして外へ
        lit = torch.zeros_like(S)
        if t < 0.16:
            for x, y, z, ti in cfg["igniters"]:
                if t >= ti:
                    lit = torch.maximum(lit, smooth(-0.06, 0.06, cfg["flame_speed"] * (t - ti + 0.006) * (1 + 6 * (t - ti)) - torch.sqrt((X - x) ** 2 + (Y - y) ** 2 + (Z - z) ** 2)))
        else:
            lit += 1
        for x, y, z, r, ti, dur, amt in cfg["puffs"]:
            if ti <= t < ti + dur:
                q = smooth(r, r * 0.55, torch.sqrt((X - x) ** 2 + (Y - y) ** 2 + (Z - z) ** 2) * (1 + 0.16 * nb[0] + 0.12 * ns[1])) * (amt * min(dt / dur, 1.0))     # 全部で amt だけ足す
                Fu = Fu + q; lit = torch.maximum(lit, (q > 0).float())
                H = torch.where(q > 0.05 * amt * min(dt / dur, 1.0), torch.maximum(H, (0.8 + cfg["lump"] * nb[1]).clamp(0.2, 1.4)), H)
        # 速い分（燃え残りの量 resid まで）と、熱い所でゆっくり燃える分
        keep = cfg["resid"] * (1.6 - 0.75 * H).clamp(0.25, 1.6)
        bf = (Fu - keep).clamp(min=0) * (1 - np.exp(-cfg["burn_fast"] * dt)) * lit
        bs = torch.minimum(Fu - bf, cfg["burn_slow"] * dt * (T.clamp(0, 1) - 0.05).clamp(min=0) * (0.4 + 0.8 * H)) * lit
        Fu = Fu - bf - bs
        T = (T + (1.45 * bf + cfg["heat_slow"] * bs) * H.clamp(0.1, 1.25)).clamp(max=1.35)
        S = (S + cfg["soot"] * (1 - cfg["soot_dip"] * smooth(0.24, 0.32, t) * smooth(0.68, 0.58, t)) * (bf + 2.2 * bs) * (1.25 - 0.35 * H)).clamp(max=1.3)
        src = (cfg["expand_fast"] * bf + cfg["expand_slow"] * bs * (0.55 + 0.6 * H)) / dt
        if cfg["slim"] > 0:
            low = cfg["slim"] * smooth(0.25, 0.50, t) * smooth(0.35 + 5.5 * min(t, 1.2), 0.15 + 2.2 * min(t, 1.2), Y)
            src = src * (1 - low); T = T * torch.exp(-1.6 * dt * low * (1 + 0.8 * nb[1]))
        a, b = cfg["suck_t"]
        k = cfg["suck"] * smooth(a, 0.5 * (a + b), t) * smooth(b, 0.5 * (a + b), t)
        if k > 0:
            src = src - k * S.clamp(max=1)
        T = T * torch.exp(-2.0 * dt * smooth(0.35, 0.7, t) * smooth(1.3, 0.2, Y))
        T = T * float(np.exp(-cfg["out"][2] * dt * smooth(cfg["out"][0], cfg["out"][1], t)))
        T = T / (1 + 3 * cfg["cool_rad"] * dt * T.clamp(0, 2) ** 3) ** (1 / 3) * np.exp(-cfg["cool_mix"] * dt)
        S = S * float(np.exp(-cfg["fade"] * dt * smooth(0.6, 1.6, t)))      # 割合で薄める（一定量を引くと、広がった煙ほど早く消える）
        far = torch.sqrt(X ** 2 + Z ** 2)
        S = S * torch.exp(-cfg["floor_eat"] * dt * smooth(0.08, 0.20, t) * smooth(0.9, 0.15, Y) * smooth(0.55, 1.2, far) * (1 - 0.85 * smooth(0.7, 1.1, t)))
        S = torch.where(S < 0.002, torch.zeros_like(S), S)      # 見えない霞は残さない
        if cfg["surge"] > 0:                                    # 床をはう風が、土を巻き上げる
            cv = G.center_vel()
            sp = torch.sqrt(cv[0] ** 2 + cv[2] ** 2)
            D = (D + cfg["surge"] * dt * (sp - cfg["surge_speed"]).clamp(0, 12) * smooth(0.12, 0.03, Y) * (0.85 + 0.30 * nb[0] + 0.25 * ns[1]).clamp(min=0) * smooth(4.0, 2.2, torch.sqrt(X ** 2 + Z ** 2))).clamp(max=1.2)
            del cv, sp
        if cfg["darken"] > 0:
            c = D * (1 - np.exp(-cfg["darken"] * dt)) * smooth(0.7, 1.7, Y) * smooth(0.12, 0.4, S)
            D = D - c; S = (S + c).clamp(max=1.3)
            del c
        D = D * float(np.exp(-(0.6 * cfg["fade"] + cfg["dust_fade"]) * dt * smooth(0.6, 1.6, t)))
        if cfg["wisp"] > 0 and t > 0.24:
            D = D * torch.exp(-cfg["wisp"] * dt * smooth(0.24, 0.40, t) * smooth(0.55, 0.12, D + S) * smooth(1.2, 3.0, Y))
        D = torch.where(D < 0.002, torch.zeros_like(D), D)
        for i, a in enumerate((Fu, S, T, H, D)):
            G.Q[i] = a
        tick("燃焼")
        # 力
        mask = (S + Fu + D).clamp(0, 1)
        del bf, bs, lit, far, Fu, H, a
        early = float(np.exp(-t / cfg["turb_tau"]))
        late = 1 / (1 + 1.4 * max(t - 0.9, 0))                  # 後半は乱れも弱まる
        f = G.confine(cfg["confine1"] + (cfg["confine0"] - cfg["confine1"]) * early, mask) * (n / 128) ** 0.7      # 渦を強める力は格子の細かさに比例するので、その分を戻す
        f += (1.9 * (1 - cfg["fine"]) * nb + 2.6 * cfg["fine"] * ns) * ((cfg["turb1"] * late + cfg["turb0"] * early) * mask)
        edge = 4 * mask * (1 - mask)                            # 縁だけの細かい乱れ。塊 1 つに格子 8 つ以上を使う波長
        lam = cfg["edge_cells"] * G.dx * (n / 128) * 11.0                   # small は 1 周に波が 5〜20 個（主に 8〜14）。128 立方のときの長さに固定する（格子に合わせて縮めると、大きな塊が育たず、煙が真っすぐな柱になる）
        f += G.tile(small, 1.0 / lam, (0.15, 0.55, 0.35), 0.8 * t) * ((cfg["edge1"] * late + cfg["edge0"] * early) * edge)
        f[1] += cfg["buoy"] * T + cfg["smoke_lift"] * S.clamp(max=1) * smooth(9.0, 3.0, Y) - cfg["earth_grav"] * D.clamp(max=1) * smooth(0.10, 0.35, t)
        if cfg["rise"] and t > cfg["rise_t"][0]:
            k = smooth(cfg["rise_t"][0], cfg["rise_t"][1], t) / (1 + 0.8 * max(t - cfg["rise_t"][2], 0)); w = torch.zeros_like(mask)
            dr = 0.22 * cfg["wind"] * max(t - 0.9, 0)              # 柱の軸も、上ほど風下へ
            for i, (x, z, r, a) in enumerate(cfg["rise"]):
                s = 0.55 * smooth(0.8, 3.5, Y); x = x + s * torch.sin(1.25 * Y - 1.5 * t + 2.1 * i); z = z + s * torch.cos(1.05 * Y - 1.2 * t + 1.7 * i)   # まっすぐ昇らず、くねる
                q = (1 + 0.30 * nb[1]).clamp(0.55, 1.6)
                w += a * torch.exp(-((X - x - dr * smooth(0.3, 7.0, Y)) ** 2 + (Z - z) ** 2) * q / (r * (0.8 + 0.12 * Y)) ** 2)
            f[1] += w * (k * mask) * smooth(9.5, 4.0, Y) * smooth(0.1, 0.9, Y) * (S / (S + D + 0.05))
            del w
        # 横風: 上ほど強い
        f[0] += 0.9 * (cfg["wind"] * (0.25 + 0.75 * smooth(0.0, cfg["wind_h"], Y)) - 0.5 * (G.u[:, :, 1:] + G.u[:, :, :-1])) * (mask * cfg["wind_thin"]).clamp(max=1) * smooth(0.5, 1.4, t)
        if cfg["lift_late"] > 0 and t > 1.5:
            f[1] += cfg["lift_late"] * smooth(1.5, 2.6, t) * (S * 2).clamp(max=1) * smooth(7.5, 3.0, Y) * torch.exp(-((X - 0.25 * Y - 0.25 * torch.sin(1.3 * Y - 1.4 * t)) ** 2 + (Z - 0.2 * torch.cos(1.1 * Y - 1.1 * t)) ** 2) / (0.45 + 0.14 * Y) ** 2)
        if cfg["neck"] > 20:
            f[1] += cfg["core"] * smooth(0.15, 0.35, t) * (1 - 0.72 * smooth(0.9, 1.5, t)) * mask * smooth(2.4, 1.2, Y) * torch.exp(-((X - cfg["lean"][0] * Y) ** 2 + (Z - cfg["lean"][1] * Y) ** 2) / 0.5 ** 2)
        g = smooth(0.10, 0.30, t) * (1 - smooth(cfg["roll_t"][0], cfg["roll_t"][1], t))
        if g > 0:      # 傘と首
            hot = T * mask if cfg["roll_smoke"] <= 0 else (T + cfg["roll_smoke"] * S) * mask * (Y > 0.4)
            tot = float(hot.sum()) + 1e-6
            yc = float((hot * Y).sum()) / tot * 1.15
            ymid = max(yc, 0.3)
            cx, cz = float((hot * X).sum()) / tot, float((hot * Z).sum()) / tot
            rr = torch.sqrt((X - cx) ** 2 + (Z - cz) ** 2) + 1e-3
            cx += cfg["lean"][0] * yc * 0.5; cz += cfg["lean"][1] * yc * 0.5
            ring = cfg["ring"][0] + cfg["ring"][1] * min(t, cfg["roll_t"][0] + 0.1)
            if cfg["uneven"] > 0:      # 向きごとに輪の大きさと高さを変える（きれいな輪だと、円筒の柱に見える）
                th = torch.atan2(Z - cz, X - cx)
                ring = ring * (1 + cfg["uneven"] * (0.30 * torch.sin(th + 0.6 + 0.5 * t) + 0.20 * torch.sin(2 * th + 2.1) + 0.35 * nb[2]).clamp(-0.6, 0.6))
                yc = yc + cfg["uneven"] * (0.45 * torch.sin(th + 2.4) + 0.35 * torch.sin(3 * th + 0.4))
            h = torch.exp(-((Y - yc) / (1.1 * ring)) ** 2) * mask * (g * cfg["roll"])
            f[1] += h * (1 - 1.8 * smooth(0.5 * ring, 1.4 * ring, rr))
            o = h * ((Y - yc) / ring).clamp(-1, 1) * 0.9 * smooth(0.1, 0.5 * ring, rr) / rr
            f[0] += o * (X - cx); f[2] += o * (Z - cz)
            pull = mask * (g * cfg["neck"]) * smooth(0, 1, (yc * 0.85 - Y) / (yc * 0.40)) * smooth(0.15, 0.5, rr) / rr
            f[0] -= pull * (X - cx * Y / ymid); f[2] -= pull * (Z - cz * Y / ymid)
            G["S"] = G["S"] * torch.exp(-3.2 * g * dt * (1 - 0.8 * smooth(0.8, 1.2, t)) * smooth(ymid * 0.75, ymid * 0.40, Y) * smooth(0.55, 1.25, rr) * (1 + cfg["slim"]))
        G.add_force(f, dt)
        del f, edge
        G.calm(cfg["calm"])
        tick("力")
        G.v *= float(np.exp(-cfg["vdamp"] * smooth(0.30, 0.75, t) * dt))
        if t < cfg["lift_until"]:
            up = torch.exp(-(X ** 2 + Z ** 2) / 0.55 ** 2) * mask * (cfg["lift"] / cfg["lift_until"])
            G.v[:, 1:-1] += 0.5 * dt * (up[:, 1:] + up[:, :-1])
            del up
        if t < max(m[5] for m in cfg["spouts"] + earth):      # 火の玉の輪郭を突き破る、長さの不ぞろいな腕
            jv, ws = torch.zeros((3,) + mask.shape, device=gg.DEV), torch.zeros_like(mask)
            S, T, D = G["S"], G["T"], G["D"]
            y0 = 0.45 if cfg["bed"] <= 0 else 0.05
            R = torch.sqrt(X ** 2 + (Y - y0) ** 2 + Z ** 2) + 1e-4
            for k, (x, y, z, ln, wd, en) in enumerate(cfg["spouts"] + earth):
                soil = k >= len(cfg["spouts"]); rate = cfg["earth_rate"] if soil else cfg["spout_rate"]
                if t >= en:
                    continue
                d = np.array([x, y, z]) / np.linalg.norm([x, y, z])
                ca = ((X * d[0] + (Y - y0) * d[1] + Z * d[2]) / R).clamp(-1, 1)
                e = 1 - np.exp(-rate * (t + dt)); tip = ln * e
                wob = (1 + 0.32 * nb[0] + 0.24 * ns[1]).clamp(0.35, 1.9)
                w = torch.exp(-2 * (1 - ca) / (wd * wob) ** 2) * smooth(tip * 1.04, tip * 0.72, R * (1 + 0.08 * ns[2] + 0.07 * nb[1]))
                fill = w * (0.75 + 0.4 * ns[0]).clamp(0, 1.2) * smooth(en, en - 0.05, t)
                if soil:                                        # 土の柱。先は細かく崩れ、根元ほど濃い
                    D = torch.maximum(D, fill * (1.15 - 0.45 * (R / max(tip, 0.1)).clamp(0, 1)))
                else:                                           # 熱い煤の腕。燃えながら膨らむ
                    S = torch.maximum(S, 0.95 * fill); T = torch.maximum(T, 1.05 * fill * G["H"].clamp(0.45, 1.2))
                    G["F"] = torch.maximum(G["F"], min(0.22, cfg["resid"]) * fill)
                for a in range(3):
                    jv[a] += d[a] * ln * rate * (1 - e) * (R / max(tip, 0.1)).clamp(0.2, 1.1) * w
                ws += w
            G["S"] = S; G["T"] = T; G["D"] = D
            jv /= ws.clamp(min=1); jv -= G.center_vel(); jv *= ws.clamp(0, 1) * (0.6 / max(dt, 1e-3))
            G.add_force(jv, dt)
            del jv, ws, w, fill, ca, R, wob
        for v, r, en in fly:                                    # 弾道に沿って、細い土の煙を湧かせる
            if not 0.006 < t < en:
                continue
            kd = cfg["streak_drag"]
            at = lambda s: np.array([0.08, 0.05, 0.0]) + v * (1 - np.exp(-kd * s)) / kd - np.array([0, 9.8 / kd * (s - (1 - np.exp(-kd * s)) / kd), 0])
            p, q = at(t - 0.006), at(t - 0.006 + dt)
            if min(p[1], q[1]) < 0:
                continue
            e = max(r * (1.0 - 0.45 * t / en), 1.15 * G.dx)
            org = np.array([G.ox - 0.5 * G.nx * G.dx, 0.0, -0.5 * G.nz * G.dx])
            a, b = np.minimum(p, q) - 1.5 * e, np.maximum(p, q) + 1.5 * e
            i0 = np.clip(np.floor((a - org) / G.dx).astype(int), 0, n); i1 = np.clip(np.ceil((b - org) / G.dx).astype(int) + 1, 0, n)
            if (i1 - i0).min() < 1:
                continue
            w3 = (slice(i0[2], i1[2]), slice(i0[1], i1[1]), slice(i0[0], i1[0]))
            x, y, z = X[:, :, w3[2]], Y[:, w3[1]], Z[w3[0]]
            d = q - p; h = (((x - p[0]) * d[0] + (y - p[1]) * d[1] + (z - p[2]) * d[2]) / (d @ d + 1e-9)).clamp(0, 1)
            w = smooth(e * 1.4, e * 0.4, torch.sqrt((x - p[0] - h * d[0]) ** 2 + (y - p[1] - h * d[1]) ** 2 + (z - p[2] - h * d[2]) ** 2) * (1 + 0.35 * ns[0][w3]))
            c = G["D"][w3]
            torch.maximum(c, w * (1.15 * (1 - (t / en) ** 2) * min(1.0, (r * 2 / G.dx) ** 1.0)), out=c)
            for A, s in ((G.u, d[0]), (G.v, d[1]), (G.w, d[2])):
                c = A[w3]; c += (0.5 * s / dt - c) * w * 0.6
        k = cfg["brake"] * smooth(0.05, 0.16, t) * (1 - 0.88 * smooth(0.35, 0.9, t))
        if k > 0:
            D = G["D"]; heavy = (0.75 * D / (D + G["S"] + G["F"] + 0.05) + cfg["lobe"] * nb[2].float()).clamp(-0.6, 0.9)          # 土の塊は重く、空気では止まりにくい
            hold = lambda a, r: torch.exp(-r * (1 - F.interpolate(heavy[None, None], size=a.shape, mode="trilinear", align_corners=True)[0, 0]))
            for a, m in ((G.u, cfg["brake_xz"]), (G.w, cfg["brake_xz"]), (G.v, cfg["brake_y"])):
                a *= float(np.exp(-k * m * dt)) if cfg["bed"] <= 0 else hold(a, k * m * dt)
            del heavy
        del nb, ns, mask, S, T, D
        tick("腕")
        G.project(gg.soft(src))       # 格子 1 個だけの湧き出しは、格子の向きの筋になるので広げる
        del src
        tick("圧力")
        G.advect(dt)
        tick("移流")
        G.t += dt
        step += 1
        if step % 40 == 0:
            print(f"step {step} t={G.t:.3f} dx={G.dx:.4f} vmax={G.max_speed():.1f} Tmax={float(G['T'].max()):.2f} wall={time.time() - t0:.0f}s", flush=True)
    if os.path.exists(st):
        os.remove(st)
    open(os.path.join(out, "done"), "w").close()
    print(f"DONE {idx} コマ {step} 刻み {time.time() - t0:.0f}s 最大メモリ {torch.cuda.max_memory_allocated() >> 20}MB 内訳 { {k: round(v, 1) for k, v in cost.items()} }", flush=True)


def glow(T, S, dx):
    """近くの火の明るさ。光に直した温度を、半径を倍々にした 3 段でぼかして足す。"""
    e = ((T - 0.30) / 0.75).clamp(0, 1) ** 2.6 * (S * 3).clamp(0, 1)
    o = torch.zeros_like(e)
    for r, w in ((0.10, 0.45), (0.20, 0.33), (0.40, 0.22)):
        a = e[None, None]
        s = r / dx
        m = max(1, int(np.ceil(2.4 * s)))
        k = torch.exp(-0.5 * (torch.arange(-m, m + 1, device=gg.DEV) / s) ** 2); k /= k.sum()
        for ax in range(3):
            sh = [1, 1, 1, 1, 1]; sh[2 + ax] = -1
            pad = [0, 0, 0]; pad[ax] = m
            a = F.conv3d(a, k.reshape(sh), padding=pad)
        o += w * a[0, 0]
    return o


def save(G, out, idx):
    den = G["S"] + G["F"] + G["D"]
    m = den > 0.012
    n = np.array(den.shape); lo, hi = np.zeros(3, int), n.copy()
    if bool(m.any()):
        for ax in range(3):
            i = torch.nonzero(m.any(dim=(ax + 1) % 3 if (ax + 1) % 3 > (ax + 2) % 3 else (ax + 2) % 3).any(dim=min((ax + 1) % 3, (ax + 2) % 3)))[:, 0]
            lo[ax], hi[ax] = max(int(i[0]) - 4, 0), min(int(i[-1]) + 5, n[ax])
    lo[1] = 0; lo = lo // 4 * 4; hi = np.minimum(-(-hi // 4) * 4, n)
    s = tuple(slice(a, b) for a, b in zip(lo, hi))
    P = lambda a, k: F.avg_pool3d(a[None], k)[0]
    D = den[s]
    w = D.clamp(0, 1) + 1e-3
    T2 = P((G["T"][s] * w)[None], 2) / P(w[None], 2)
    w4 = P(w[None], 4)
    soil = P(G["D"][s][None], 2)[0] / (P(D[None], 2)[0] + 1e-3)
    V = P(G.center_vel()[(slice(None),) + s] * w, 4) / w4
    d2 = P(D[None], 2)[0]
    E = P(glow(T2[0], d2, G.dx * 2)[None], 2)[0]
    C = P(G.C[(slice(None),) + tuple(slice(a // 2, b // 2) for a, b in zip(lo, hi))], 2)
    h = lambda a: a.to(torch.float16).cpu().numpy()
    x0, z0 = G.ox - 0.5 * G.nx * G.dx, -0.5 * G.nz * G.dx
    box = [x0 + lo[2] * G.dx, lo[1] * G.dx, z0 + lo[0] * G.dx, x0 + hi[2] * G.dx, hi[1] * G.dx, z0 + hi[0] * G.dx]
    np.savez(os.path.join(out, f"f{idx:03d}.npz"), t=G.t, dx=G.dx, box=np.array(box, np.float32), S=h(D), E=h(soil), T=h(T2[0]), V=h(V), G=h(E), C=h(C), W=np.array([(G.t / 0.6 + 0.5 * i) % 1.0 for i in (0, 1)], np.float32))
    print(f"frame {idx} t={G.t:.4f} dx={G.dx:.4f} cells={hi - lo} box={np.round(box, 2)}", flush=True)


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True)
    ap.add_argument("--type", choices=tuple(TYPES), default="army")
    ap.add_argument("--n", type=int, default=128)
    ap.add_argument("--seed", type=int, default=7)
    ap.add_argument("--until", type=float, default=4.4)
    ap.add_argument("--wall", type=float, default=540)
    ap.add_argument("--set", nargs="*", default=[])
    a = ap.parse_args()
    cfg = dict(CFG, **TYPES[a.type])
    for kv in a.set:
        k, v = kv.split("=", 1)
        assert k in cfg, k
        cfg[k] = json.loads(v)
    with torch.no_grad():
        run(cfg, a.n, a.out, a.seed, a.until, a.wall)
