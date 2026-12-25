"""前半 0〜28.6 秒（夜明けの銃撃戦）: python -I dawn.py。film.py の時刻表と光だけを差し替えて、場面 dawn を書き出す。後半は night.py
  屋根の抜けた広間に、横の窓から低い朝日が筋で入り、床は乾き、道路用の障壁とドラム缶が遮蔽物になる。
  0 全景に曳光弾 → 2.5 連射 → 5 着弾 4 種 → 10 手榴弾 → 15 外れたロケットの大きな爆発 → 19 車両の爆発 → 27 火の粉だけ"""
import math, sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
import film as F
import wreck
from dawn_fx import embers, NIGHT_FX

NEW = {"m_burst": "p_muzzle_burst", "m_flash": "p_muzzle_flash", "i_con": "p_impact_concrete", "i_met": "p_impact_metal", "i_wood": "p_impact_wood", "i_glass": "p_impact_glass", "i_break": "p_glass_shatter", "tracer": "p_tracer", "rocket": "p_tracer", "haze": "p_smoke_plume",
       "gren": "p_blast_grenade", "shell": "p_blast_shell", "boom": "p_explosion", "burn": "p_fire_wreck", "sparks_o": "p_tracer"}
LIGHT = {"m_burst": (0.35, 0.8), "m_flash": (0.35, 0.8), "gren": (0.10, 1.2), "shell": (0.08, 1.1), "boom": (0.08, 1.3), "burn": (0.35, 1.0)}
F.FILM_FX.clear()
for n, p in NEW.items():
    F.FILM_FX[n] = (p, LIGHT.get(n, (1.0, 1.0))); F.EVENTS[n] = F.preset(p).get("events", []); F.LENGTH[n] = F.preset(p).get("duration", 0)
S = F.S = lambda t: t if t is None else round(t - min(max(t - 2.5, 0.0), 0.1) - min(max(t - 3.6, 0.0), 0.3) + (0.5 if t >= 9.0 else 0.0), 4)      # この表の秒 → 映像の秒。ガラスのカット（8.0〜）だけ 1.5 秒に延ばしたので、9.0 から後ろは 0.5 秒おくれる。撃つ前の 0.1 秒（2.5〜2.6）と、撃った後の 0.3 秒（3.6〜3.9）は抜く
F.NAME, F.NEXT = "dawn", "scenes/night.json"
F.LOOP = S(28.6)
GUN = (-1.72, 1.02, 4.25)
Z = lambda y: 10.85 - 0.218 + 0.205 * (y - 0.3)     # 障壁の手前の面（11.5 度ねている）
WALL = (1.55, 0.62, Z(0.62))                 # 奥の障壁の、手前の面
CAR, GR, FOE, VOID = (2.5, 0.0, 16.6), (0.35, 0.02, 9.3), (-0.6, 1.35, 21.5), (0.0, 400.0, 0.0)
def fly(a, b): d = [q - p for p, q in zip(a, b)]; return dict(yaw=math.degrees(math.atan2(d[0], d[2])), pitch=-math.degrees(math.atan2(d[1], math.hypot(d[0], d[2]))))
c = F.cue; Q = F.CUES; Q[:] = [c(0.0, "haze", (5.2, 0.02, 24.0), scale=1.6, until=13.0)]
def wall(t, x, y): Q.append(c(None, "i_con", (WALL[0] + x, y, Z(y)), at=[("hit", t)], pitch=-78.5))
def floor(t, x, z): Q.append(c(None, "i_con", (x, 0.0, z), at=[("hit", t)], yaw=t * 777 % 360))
def drum(t, x, y): Q.append(c(None, "i_met", (-1.55 + x, y, 11.52), at=[("hit", t)], pitch=-90))
CRATE, PANE = (-3.4, 0.0, 9.2), (-2.4, 0.80, 7.0)      # 木箱（2 段）とガラスの板。そのカットの間だけ置く
def crate(t, x, y): Q.append(c(None, "i_wood", (CRATE[0] + x, y, CRATE[2] - 0.317), at=[("hit", t)], pitch=-90, until=8.0))
PYAW = 12.0; PC, PS = math.cos(math.radians(PYAW)), math.sin(math.radians(PYAW))      # 透けるガラス。奥に、ドラム缶と炉のある工場の中が見える
def pane(t, x, y, fx="i_glass", until=None): Q.append(c(None, fx, (PANE[0] + x * PC - 0.012 * PS, PANE[1] + y, PANE[2] - x * PS - 0.012 * PC), at=[("hit", t)], pitch=-90, yaw=PYAW, until=until))
def show(name, pos, rot, t0, t1): F.MOVES[name] = [(0.0, (0, -30, 0), rot), (t0 - 0.02, (0, -30, 0), rot), (t0, pos, rot), (t1, pos, rot), (t1 + 0.02, (0, -30, 0), rot)]
def incoming(t, to, src=FOE): Q.append(c(None, "tracer", src, at=[("fire", t)], **fly(src, to)))
SH4 = [22 * k / 60 for k in range(4)]
# 0 全景: 奥で撃ち始め、曳光弾が頭の上を抜ける
FOE2, FOE3 = (3.4, 2.3, 22.0), (-4.5, 2.2, 20.0)
for t, a, to in ((0.55, FOE3, (3.6, 1.0, 0.6)), (0.78, FOE, (1.7, 1.2, 0.4)), (0.98, FOE3, (2.4, 0.7, 0.6)), (1.22, FOE2, (-2.4, 0.9, 1.0)), (1.44, FOE2, (-0.6, 1.3, 0.4)), (1.70, FOE3, (3.0, 1.5, 0.6)), (1.86, FOE, (0.2, 0.8, 0.4)), (2.08, FOE2, (-1.6, 1.1, 0.8)), (2.24, FOE3, (2.8, 0.8, 0.6))):
    incoming(t, to, a); Q.append(c(None, "m_flash", a, at=[("fire", t)], scale=2.4, **fly(a, to)))
for t, x, z in ((0.92, 0.2, 7.6), (1.12, 1.6, 5.2), (1.40, 0.3, 4.4), (1.62, 0.9, 6.2), (1.90, 1.25, 3.7), (2.18, 0.1, 5.4)): floor(t, x, z)
# 2.5 銃口の横顔 → 3.9 肩ごし。どちらも 4 連射の 3 発までを見せる
for t0 in (2.70, 4.05): Q.append(c(None, "m_burst", GUN, at=[("fire", t0)], **fly(GUN, WALL)))
for k, (x, y) in enumerate(((0.0, 0.62), (-0.45, 0.74), (0.35, 0.42))): wall(4.08 + SH4[k], x, y)
drum(4.18 + SH4[1], 0.05, 0.60); floor(4.15 + SH4[2], 0.6, 9.7)
# 5.1 着弾を 4 種、畳みかける: コンクリート → 金属 → 木 → ガラス
wall(5.22, 0.02, 0.60); wall(5.42, 0.36, 0.44); wall(5.76, -0.16, 0.78)
for t, x, y in ((6.20, 0.08, 0.58), (6.40, -0.07, 0.72), (6.68, 0.14, 0.44)): drum(t, x, y)
for t, x, y in ((7.12, 0.05, 0.62), (7.34, -0.30, 0.34), (7.62, 0.28, 0.78)): crate(t, x, y)
BREAK = 8.70                                     # 1・2 発目は穴とひび、3 発目で全体が割れて崩れ落ちる
for t, x, y in ((8.14, -0.17, 0.12), (8.40, 0.22, -0.04)): pane(t, x, y, until=BREAK)
pane(BREAK, 0, 0, "i_break")
show("Crate1", CRATE, (0, 90, 0), S(6.9), S(8.0)); show("Crate2", (CRATE[0] + 0.05, 0.545, CRATE[2]), (0, 90, 0), S(6.9), S(8.0))
show("Pane", PANE, (0, PYAW, 0), S(7.9), S(BREAK) + 0.004);      # 位置の表は Lua の時計より 1 コマ早く進む
show("PaneFrame", PANE, (0, PYAW, 0), S(7.9), S(9.0)); show("Screen", (-2.9, 1.7, 9.6), (0, PYAW + 4, 0), S(7.98), S(9.0) - 0.02)
# 9.0 撃ち返し（1 秒）: 床の着弾が手前へ歩いてくる
Q.append(c(None, "m_burst", FOE, at=[("fire", 9.05)], **fly(FOE, (-0.6, 0.9, 3.0))))
for t, to in ((9.08, (-1.6, 1.5, 2.0)), (9.38, (0.6, 1.25, 2.0)), (9.70, (-0.9, 1.7, 2.0))): incoming(t, to)
for k, (x, z) in enumerate(((0.3, 12.4), (0.1, 10.8), (-0.25, 9.0), (-0.1, 7.2), (-0.5, 5.6))): floor(9.18 + 0.14 * k, x, z)
# 10.0 手榴弾が転がり込み、11.5 に爆発
F.MOVES["Gren"] = [(0.0, (0, -30, 0), (0, 0, 0)), (9.98, (0, -30, 0), (0, 0, 0)), (10.0, (-0.9, 0.85, 7.3), (20, 0, 60)), (10.12, (-0.55, 0.62, 7.75), (80, 40, 160)), (10.26, (-0.2, 0.07, 8.25), (160, 70, 250)), (10.36, (0.0, 0.20, 8.52), (230, 90, 330)), (10.48, (0.16, 0.05, 8.85), (300, 110, 400)),
    (10.62, (0.24, 0.05, 9.02), (300, 160, 440)), (10.9, (0.31, 0.045, 9.18), (300, 200, 448)), (11.2, (GR[0], 0.045, GR[2]), (300, 214, 450)), (11.52, (GR[0], 0.045, GR[2]), (300, 214, 450)), (11.54, (0, -30, 0), (0, 0, 0))]
Q.append(c(None, "gren", GR, at=[("hit", 11.5)], after=[(0, 1.0), (0.12, 0.45), (0.8, 0.85), (1.7, 2.2)], yaw=35, scale=1.25))
SLOW = [(0, 1.0), (0.10, 0.35), (1.24, 1.0)]      # 当たりの 0.1〜0.5 秒ぶんを 0.35 倍で見せる（カメラは普通の速さ）
# 15.35 1 発目のロケットは車を外れて、大きな爆発
SHELL = (-2.4, 0.0, 15.2); RK1 = (1.2, 1.6, 2.6)
Q.append(c(None, "rocket", RK1, at=[("fire", 15.02)], **fly(RK1, (SHELL[0], 0.3, SHELL[2])))); Q.append(c(None, "shell", SHELL, at=[("hit", 15.35)], after=SLOW, yaw=20, until=27.2))
# 19.9 2 発目が車に当たる（前半の山） → 燃える
RK = (-0.1, 1.95, 5.4); HITCAR = (2.2, 0.95, 15.3)
Q.append(c(None, "rocket", RK, at=[("fire", 19.58)], **fly(RK, HITCAR)))
Q.append(c(None, "boom", (2.4, 0.0, 16.3), at=[("hit", 19.9)], after=SLOW, yaw=30, scale=1.35, until=23.58))      # 7.4 秒ある煙は、燃える車を隠すので寄りの頭で終える
# 燃える車。骨組みと同じ原点と向き（車の長さ = X）に置く。黒煙は +X = 画面の右奥へ流れる
Q.append(c(22.8, "burn", (2.65, 0.0, 16.70), yaw=-24) | {"stop": S(23.6) - 0.02})
Q.append(c(16.6, "burn", (2.65, 0.0, 16.70), yaw=-24, until=27.2) | {"show": S(23.6) - 0.02})      # 寄りで見せる方。先に床の下で燃やしておき、黒煙が昇り切った所から見せる
# 27.3 間: 黒い中を、火の粉だけが昇る
Q.append(c(25.4, "sparks_o", (VOID[0], VOID[1] - 0.4, VOID[2] + 3.2), until=28.6))
s = F.shot
F.SHOTS[:] = [
    s(0, 2.5, (0.9, 0.55, 1.2), (-0.4, 1.7, 14), 24, (0.5, 0.70, 1.8), focus=(1, 1, 9), ap=8),
    s(2.5, 3.9, (-0.26, 1.10, 3.72), (-1.62, 1.02, 4.52), 35, (-0.34, 1.07, 3.76), focus=(-1.60, 1.02, 4.5), ap=4),
    s(3.9, 5.1, (-2.15, 1.34, 2.95), (0.8, 0.74, 10.0), 35, (-2.12, 1.34, 3.03), focus=(0.6, 0.8, 9.0), ap=5.6),
    s(5.1, 6.1, (1.10, 0.70, 9.50), (1.62, 0.58, 10.7), 28, (1.18, 0.68, 9.62), focus=(1.6, 0.6, 10.6), ap=4),
    s(6.1, 7.0, (-1.02, 0.66, 10.50), (-1.56, 0.58, 11.6), 35, (-1.08, 0.65, 10.60), focus=(-1.55, 0.6, 11.5), ap=4),
    s(7.0, 8.0, (-2.75, 0.74, 7.70), (-3.42, 0.52, 9.0), 35, (-2.82, 0.72, 7.82), focus=(-3.4, 0.55, 8.9), ap=4),
    s(8.0, 9.0, (-2.52, 0.90, 5.82), (-2.38, 0.88, 7.0), 24, (-2.50, 0.72, 5.55), (-2.38, 0.52, 7.0), ease="in", focus=(-2.4, 0.85, 7.0), ap=1.2),
    s(9.0, 10.0, (-0.75, 0.42, 2.7), (-0.4, 0.95, 14), 28, (-0.75, 0.40, 2.85), focus=(-0.3, 0.4, 7.5), ap=5.6, ev=-0.4),
    s(10.0, 11.3, (1.05, 0.16, 7.7), (0.1, 0.12, 8.9), 35, (1.10, 0.15, 7.8), (0.30, 0.10, 9.2), focus=(0.2, 0.05, 9.0), ap=2.8, ev=-0.2),
    s(11.3, 13.3, (1.3, 0.55, 3.4), (0.35, 1.05, 9.2), 28, (1.05, 0.62, 3.9), (0.35, 1.25, 9.2), ease="out", focus=GR, ap=5.6, ev=-0.2),
    s(13.3, 15.22, (-0.3, 1.30, 5.0), (0.2, 1.1, 15), 28, (0.25, 1.15, 8.3), (-0.9, 1.1, 15.4), ease="lin", focus=(0, 0.8, 14), ap=5.6),
    s(15.22, 18.9, (0.6, 0.62, 8.0), (-2.2, 2.0, 15.2), 24, (0.3, 0.80, 8.7), (-2.3, 2.7, 15.2), ease="out", focus=(-2.3, 1, 14.5), ap=8, ev=-0.45),
    s(18.9, 19.8, (-0.7, 1.25, 5.3), (1.9, 1.05, 15.0), 35, (-0.62, 1.25, 5.5), focus=(2.2, 0.9, 15), ap=8),
    s(19.8, 23.6, (-1.3, 0.55, 6.4), (2.2, 2.0, 16.3), 24, (-1.0, 0.70, 7.2), (2.2, 2.5, 16.3), ease="out", focus=(2.4, 1, 15.5), ap=8, ev=-0.4),
    s(23.6, 25.7, (0.1, 0.32, 11.6), (2.3, 1.05, 16.4), 28, (0.5, 0.40, 12.0), focus=(2.3, 0.8, 15.6), ap=5.6, ev=-0.2),
    s(25.7, 27.3, (5.4, 0.60, 12.4), (2.3, 0.85, 16.4), 35, (5.1, 0.75, 12.0), focus=(2.6, 0.8, 15.8), ap=4, ev=-0.3),
    s(27.3, 28.6, VOID, (VOID[0], VOID[1] + 0.25, VOID[2] + 4), 35, focus=(VOID[0], VOID[1], VOID[2] + 3.2), ap=2.0, ev=0.6),
]
F.SHAKES[:] = [(15.35, 1.8), (19.9, 1.6), (19.58, 0.3)] + [(t0 + x, 0.25) for t0 in (2.70, 4.05) for x in SH4[:3]] + [(t, 0.25) for t in (5.22, 5.42, 5.76, 6.20, 6.40, 6.68, 7.12, 7.34, 7.62, 8.14, 8.40, 8.70)]
F.FADE[:] = [(0, 0), (0.1, 0), (0.6, 1), (26.8, 1), (27.25, 0), (27.3, 0), (27.6, 1), (28.4, 1), (28.55, 0), (28.6, 0)]; F.HEAT[:] = [(100.0, 0.0), (101.0, None)]
F.LIGHTS.clear(); F.LIGHTS["Moon"] = [(0, 5.0), (2.5, 1.3), (3.9, 2.8), (5.1, 3.6), (6.1, 4.0), (8.0, 2.2), (9.0, 3.0), (10.0, 5.0), (18.9, 3.0), (23.6, 5.0), (27.3, 0.0)]      # 銃口と障壁の寄りは、朝日の筋の中にいるので、かすみを減らす。火の粉だけの間は光なし
for v in (F.SHAKES, F.FADE): v[:] = [(S(t), x) for t, x in v]
F.LIGHTS["Moon"] = [(S(t), x) for t, x in F.LIGHTS["Moon"]]; F.MOVES["Gren"] = [(S(t), p, r) for t, p, r in F.MOVES["Gren"]]
F.PROPS[:] = [("DCar", 0.0, S(19.913)), ("DWreck", S(19.913), 1e6)]
F.MZ = GUN; F.GUN.update(fly(GUN, WALL))
# エフェクトは空と太陽の光を影なしで受けるので、暗い屋内では白く浮く。照らされる層の反射率だけを、部屋の暗さに合わせて下げる（自分の灯りの受け方は保つ）
DIMS = {"i_con": 0.030, "i_met": 0.035, "i_wood": 0.026, "i_glass": 0.040, "i_break": 0.040, "shell": 0.10, "m_burst": 0.040, "haze": 0.06, "gren": 0.10, "boom": 0.10, "burn": 0.5}; LIT = {"GlassBreak": "ABC", "HitPuff": "B", "HitChip": "AB", "HitMark": "AB", "MuzzleGas": "B", "GasDust": "B", "Debris": "A", "RingDust": "B", "SmokePlume": "B", "DustSpike": "B", "GroundMark": "BC", "Casing": "AB", "BlastCine": "BC", "BlastFire": "BC", "GroundShock": "B", "DustRing": "B", "SmokeTrail": "B", "BlastScar": "C", "FireWall": "B"}
_fx = F.fx
def fx(name, src, light=(1.0, 1.0), mirror=0):
    _fx(name, src, light, 0); q = F.A / "fx" / f"{name}.uvfx"; d = F.json.loads(q.read_text(encoding="utf-8"))
    DIM = DIMS.get(name, 0.05); GL = name in ("i_glass", "i_break")
    if name.startswith("sparks_"): d = embers(name, (9.0, 2.6, 0.40))
    if name.startswith("m_"):                       # 発射のガスは薄く。火を隠さない
        for l in d["layers"]:
            if l["shader"] == "MuzzleGas": l["params"]["p1"][2] = round(l["params"]["p1"][2] * 0.20, 3)
    if name in ("gren", "shell", "boom"):           # 火は、屋内の露出で白く飛ばないように
        for l in d["layers"]:
            if l["shader"] in ("BlastCine", "BlastFire", "ExplosionCine", "ExplosionFire"): l["intensity"] = round(l["intensity"] * 0.5, 3)
            if l["shader"] == "BlastFlash": l["intensity"] = 0.05 if l["name"] == "sky_glow" else 0.2
    if name == "boom":                              # 閃光は 1 コマだけ。次のコマからは火の玉と火花が見える
        for l in d["layers"]:
            if l["shader"] == "BlastFlash": l["duration"] = 0.017 if l["name"] == "flash" else 0.05
            if l["shader"] == "GroundShock": l["intensity"] = round(l["intensity"] * 0.3, 3)
        g = d["lights"][0]; g["start"] = 0.07; g["envelope"] = [[0, 1], [0.026, 1], [0.05, 0.35], [0.4, 0.22], [1, 0]]
    if name == "burn":                              # 炎の明るさを、昼の露出で橙の階調が残る強さに
        for l in d["layers"]:
            if l["shader"] == "FireWall": l["intensity"] = 0.55
            if l["shader"] == "SmokePlume": l["params"]["p4"][0] = 8.0; l["colorC"] = [0.75, 0.75, 0.75, 1]; l["colorB"] = [round(v * 0.45, 4) for v in l["colorB"][:3]] + [1]; l["light"]["sigma"] = 3.5      # 炎の照り返しで茶色くなるので、下の縁だけに残す。日なたの白と陰の黒の差を縮めて、1 つの煙に見せる
        # 車の下の炎は、大きな炎の根元が車体の下から帯に見えていた。大きな炎は車体の中から上だけにし、下は大きさと時刻の違う 5 か所の小さな炎にする（元の立体は高さ約 4m。舌先が車の底より下に見える背丈に縮める）
        big = next(l for l in d["layers"] if l["name"] == "flames"); i = d["layers"].index(big)
        for k, (x, z, m, t0) in enumerate(((-1.50, -0.30, 1.1, 0.9), (-0.15, -0.30, 1.5, 0.0), (0.50, 0.25, 0.6, 2.1), (0.95, -0.15, 1.0, 3.2), (1.40, 0.25, 0.5, 1.5))):
            u = F.json.loads(F.json.dumps(big)); u.update(name=f"under{k}", offset=[x, 0.0, z], scale=[round(0.10 * m, 3), round(0.060 * m, 3), round(0.16 * m, 3)], start=t0, bounds=1.5)
            u["light"].update(res=32, shadow=0.0); d["layers"].insert(i + 1 + k, u)
        big["offset"] = [0, 0.40, 0]
    if name == "tracer":                            # 目で追える速さと太さにする
        d["duration"] = 0.6; l = d["layers"][0]; l["duration"] = 0.58; l["params"] = {"p0": [90, 40, 0.012, 0.030], "p1": [0.8, 0.3, 0, 0]}
    if name == "rocket":
        d["duration"] = 0.7; l = d["layers"][0]; l["duration"] = 0.68; l["params"] = {"p0": [40, 13.2, 0.016, 0.040], "p1": [0.3, 0.25, 0, 0]}
    for l in d["layers"]:
        for c in LIT.get(l["shader"], "") + ("C" if GL and l["shader"] in ("HitMark", "HitChip") else ""):
            k = 0.026 if l["shader"] == "Casing" else (1.0 if GL and l["shader"] == "HitMark" and c == "C" else DIM * (2.0 if GL and l["shader"] != "HitPuff" else 1.0)); l["color" + c] = [round(v * k, 5) for v in l["color" + c][:3]] + [1]
        if l["shader"] in ("HitPuff", "RingDust"): l["colorC"] = [round(v * 0.6 / DIM, 3) for v in l["colorC"][:3]] + [1]
    if name in ("i_con", "i_wood") or GL:      # 細かい粒は光を受けない固定の色なので、屋内では白い点に見える
        for e in d["emitters"]:
            for m in e["init"]:
                if m["module"] == "color":
                    for w in ("start", "end"): m[w] = [round(v * 0.12, 4) for v in m[w][:3]] + m[w][3:]
    if name == "haze":
        d["layers"] = [l for l in d["layers"] if l["shader"] == "SmokePlume"]; d["lights"] = []; d["layers"][0]["colorB"] = [0.060, 0.056, 0.052, 1]; d["layers"][0]["colorC"] = [0.4, 0.4, 0.4, 1]
    if name == "i_con":                             # 割れた面の白さを 4 割、粉の煙の画面での明るさを 2.5 割落とす（影の中の壁に対して白すぎた。表示の曲線で縮むので、値は半分にする）
        for l in d["layers"]:
            if l["shader"] == "HitMark": l["colorA"] = [round(v * 0.6, 5) for v in l["colorA"][:3]] + [1]
            if l["shader"] == "HitPuff": l["colorB"] = [round(v * 0.48, 5) for v in l["colorB"][:3]] + [1]
    F.dump(q, d)
F.fx = fx
old = F.scene
def scene():
    d = old(); es = [e for e in d["entities"] if e["name"] not in ("Water", "BeamA", "BeamB", "CupolaGlow")]; d["entities"] = es
    m = next(e for e in es if e["name"] == "Moon"); m["directionalLight"] = {"ambient": 0.03, "color": [1.0, 0.70, 0.44], "direction": [0.86, -0.36, 0.36], "intensity": 5.0}
    d["atmosphere"].update(sunMode=1, timeOfDay=6.35, moonIlluminance=0.25)
    d["skybox"].update(iblIntensity=0.8, skyboxIntensity=0.8)
    d["volumetricFog"].update(density=0.0062, albedo=[1.0, 0.95, 0.88], ambient=[0.010, 0.013, 0.019], anisotropy=0.62, sunIntensity=1.6)
    d["postProcess"].update(evComp=-0.6, saturation=0.82, bloom=0.22, contrastOn=True, contrast=1.10)
    P = lambda n: f"ph/{n}/{n}.gltf"; M = F.model
    es += [M("DBar1", P("concrete_road_barrier_02"), (1.55, 0, 10.85), 0, 1.1), M("DBar2", P("concrete_road_barrier_02"), (3.6, 0, 11.6), 24, 1.1), M("DBar3", P("concrete_road_barrier_02"), (-1.9, 0, 3.75), 8, 1.1), M("DBar4", P("concrete_road_barrier_02"), (-5.3, 0, 13.4), -38, 1.1),
           M("DDrum1", P("barrel_03"), (-1.45, 0, 11.8), 40), M("DDrum2", P("barrel_stove"), (-2.05, 0, 12.0), 110), M("DDrum3", P("barrel_03"), (-0.5, 0.28, 12.6), 65, pitch=90), M("DTank", P("small_lpg_tank"), (3.3, 0, 13.4), 200, 1.3),
           M("DCar", P("covered_car"), CAR, 62), {**M("DWreck", "set/wreck.gltf", (CAR[0] + 0.15, -30, CAR[2] + 0.1), 66), "materialRemap": {"burnt": "materials/burnt.dxmat"}},
           M("Gren", P("stick_grenade"), (0, -30, 0)), {**F.ent("Black", (VOID[0], VOID[1], VOID[2] + 9), (0, 0, 0), (60, 60, 1)), "primitive": "box", "color": [0, 0, 0], "material": {"metallic": 1.0, "roughness": 1.0}, "castShadows": False}]
    CR = wreck.mirrored(F.A, "wooden_crate_02"); wreck.pane(F.A)
    es += [M("Crate1", CR, (0, -30, 0), 90, 1.2), M("Crate2", CR, (0, -30, 0), 90, 1.2), {**M("Pane", "set/pane.gltf", (0, -30, 0)), "castShadows": False}, {**M("PaneFrame", "set/pane_frame.gltf", (0, -30, 0)), "materialRemap": {"frame": "materials/steel.dxmat"}}, {**M("Screen", "set/screen.gltf", (0, -30, 0)), "materialRemap": {"burnt": "materials/burnt.dxmat"}}]
    wreck.build(F.A); from PIL import Image, ImageEnhance
    ImageEnhance.Brightness(ImageEnhance.Color(Image.open(F.A / "ph/rust_coarse_01/diff.jpg").convert("RGB")).enhance(0.35)).enhance(0.16).save(F.A / "tex/burnt.jpg", quality=92)
    F.dump(F.A / "materials/burnt.dxmat", {"version": 1, "name": "burnt", "albedo": "tex/burnt.jpg", "normal": "ph/rust_coarse_01/nor.jpg", "metalRoughness": "ph/rust_coarse_01/arm.jpg", "metallic": 0.1, "roughness": 1.0, "uvTiling": [3.0, 3.0], "aoStrength": 1.0})
    # 銃は先の 40 cm だけが画面の端に入る（+X が銃身、銃口は模型の (0.596, 0.051, 0)）
    a = math.radians(F.GUN["yaw"]); f = (math.sin(a), math.cos(a)); es[:] = [e for e in es if e["name"] not in ("Gun", "GunMount")]
    es += [M("DRifle", P("bolt_action_rifle_7_62"), (GUN[0] - 0.59 * f[0], GUN[1] - 0.051, GUN[2] - 0.59 * f[1]), F.GUN["yaw"] - 90)]
    return d
F.scene = scene
F.WARM_MORE[:] = NIGHT_FX; F.PRELOAD[:] = ["dawn", "night"]; F.EV = -0.6
F.main()
