"""後半 28.6〜60 秒（夜の鋳造所の魔法）: python -I night.py。film.py の時刻表を差し替えて、場面 night を書き出す。時刻はこの部の頭からの秒（映像の秒 - 37.5）。
  0 青い火の粉 → 2.5 魔法陣と柱 → 7.6 氷 → 10.4 水の斬撃 → 12.5 シールドが稲妻を受け、赤い三連で割れる → 21.6 門が開き、光線が貫く（山） → 29.4 溶けた金属が黒く冷える"""
import math
import sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
import film as F
import dawn_fx

S = lambda t: t if t is None or t <= 1.2 else 1.2 if t < 2.5 else round(t - 1.3 - min(max(t - 15.4, 0.0), 1.2), 4)      # 時刻表は、間が 2.5 秒だったときの秒で書いてある。火の粉だけの間を 1.2 秒に詰め、稲妻と赤い斬撃の間（15.4〜16.6）を抜く
F.S = S
F.NAME, F.NEXT, F.WARM_SEC, F.LOOP = "night", "scenes/dawn.json", 0.5, S(33.0)
for n in ("smoke", "muzzle", "dirt", "explosion", "fire", "embers"): del F.FILM_FX[n]
if "--hitch" in sys.argv and "--fast" not in sys.argv: F.WARM_SEC = 4.0      # 撮るときは、頭のコマが欠けないように長めに待つ（shoot.mjs --warm 4）
F.FILM_FX["sparks_b"] = ("p_tracer", (1, 1)); F.EVENTS["sparks_b"] = []
F.FILM_FX["slash2"] = ("p_slash_arcane", (2.4, 1.8)); F.EVENTS["slash2"] = F.EVENTS["slash"]      # 縦に振る方。床を走る水のひれは、傾けると端が切り口になって見えるので外す
F.FILM_FX["bolt"] = ("p_lightning_chain", (1.1, 1.9)); F.FILM_FX["crimson"] = ("p_slash_crimson", (0.06, 1.6))      # 霧が一面に染まらないように、光を弱める
c, s = F.cue, F.shot
E, C, VOID = (0.6, 0.0, 9.2), (0.0, 0.02, 15.0), (0.0, 400.0, 0.0)                      # 黒い間は、霧の届かない高さで撮る
SH, SHC = 12.6, (0, 1.34, 9.0)
BALL = (0.45, 2.45, 8.2)                              # シールドの、稲妻を受ける所
GATE, POT = (0, 0.0, 19.0), (-4.04, 2.74, 10.57)      # 門、傾いた取鍋の外壁（門の側。ここに穴があく）
CORE = (0.0, 2.35, 18.8)                              # 光線は、門の中から出る
TOP, HOOK = (1.5, 10.30, 12.0), (1.5, 6.47, 12.0)     # 稲妻: 天井の梁 → そこから下がる鎖のかぎ → シールド。当たりをすべて実物の面に合わせる
F.CUES[:] = [
    c(0.0, "sparks_b", (VOID[0], VOID[1] - 0.4, VOID[2] + 3.2), until=2.6),
    # 魔法陣: 3 秒で描き上がり、5.4 に柱、7.8 に縮む
    c(None, "circle", C, at=[("ready", 5.0), ("burst", 5.4), ("end", 7.9)], lead=0.45, scale=2.0, until=10.4),
    # 氷: 8.0 に生え、9.3 に割れる
    c(None, "ice", E, at=[("hit", 8.1), ("break", 9.4)], after=[(0, 1.0), (0.05, 0.22), (0.9, 0.6)], yaw=20, scale=1.15, until=12.5),
    # 水の斬撃
    c(None, "slash", (-0.2, 1.25, 9.0), at=[("hit", 10.9)], after=[(0, 1.0), (0.03, 0.25), (0.35, 0.9)], yaw=195, roll=-14, scale=0.80),
    c(None, "slash2", (0.0, 1.45, 8.8), at=[("hit", 11.65)], after=[(0, 1.0), (0.05, 0.25), (0.6, 0.7)], yaw=184, roll=-62, scale=1.10),
    # シールド: 稲妻を受け止め、赤い三連の最後で割れる
    c(SH, "shield", SHC, at=[("ready", SH + 0.9), ("hit", 14.9), ("hit:1", 16.9), ("hit:-1", 18.3), ("end", 18.75)], after=[(0, 1.0), (0.06, 0.30), (0.75, 1.0)], yaw=180),
    c(None, "bolt", TOP, at=[("hit", 14.78), ("hit:-1", 14.9)], after=[(0, 0.35), (0.4, 1.0)], **F.aim("bolt", "hit:-1", TOP, BALL)),
    c(None, "crimson", (0.0, 1.12, 6.22), at=[("hit", 16.9), ("hit:1", 17.35), ("hit:-1", 18.3)], after=[(0, 0.20), (0.7, 0.8)]),
    # 門が開き、中から光線。取鍋を貫き、溶けた金属が流れ出す
    c(None, "portal", GATE, at=[("rip", 22.4), ("open", 23.2)], yaw=180, scale=1.45, until=32.2) | {"close": S(30.7)},
    c(None, "beam", CORE, at=[("fire", 25.4), ("hit", 25.5), ("end", 27.1)], until=28.5, **F.aim("beam", "hit", CORE, POT)),
    c(26.9, "molten", (-4.04, 0.02, 10.92), yaw=90, until=33.0)      # あいた穴から、門の側へ流れ落ちる,
]
F.SHOTS[:] = [
    s(0, 2.5, VOID, (VOID[0], VOID[1] + 0.25, VOID[2] + 4), 35, focus=(VOID[0], VOID[1], VOID[2] + 3.2), ap=2.0, ev=1.2),
    s(2.5, 4.0, (3.6, 2.7, 6.6), (0.2, 0.0, 14.2), 28, (2.4, 2.5, 6.6), (0.0, 0.2, 14.6), focus=(0.4, 0, 12.6), ap=5.6, ev=-0.2),
    s(4.0, 5.2, (1.6, 6.6, 6.2), (0, 0.0, 14.8), 28, (-0.4, 5.4, 5.6), (0, 0.4, 14.8), focus=(0, 0, 13), ap=5.6),
    s(5.2, 7.6, (0.7, 0.36, 6.0), (0.0, 3.6, 15), 24, (0.3, 0.55, 3.6), (0.0, 3.8, 15), ease="out", focus=(0, 2, 14), ap=6.3, ev=-0.15),
    s(7.6, 9.1, (3.7, 0.30, 5.2), (0.9, 1.05, 9.3), 28, (3.0, 0.40, 4.6), (0.8, 1.35, 9.3), ease="out", focus=(0.6, 1, 8.0), ap=4.0),
    s(9.1, 10.5, (2.7, 0.95, 5.0), (0.65, 1.35, 9.0), 35, (2.3, 0.70, 4.6), (0.5, 1.30, 9.2), ease="out", focus=(0.8, 1.2, 8.0), ap=2.8),
    s(10.5, 11.3, (1.9, 1.7, 3.6), (-0.1, 1.45, 9), 35, (0.9, 1.45, 3.0), (-0.2, 1.75, 9), ease="out", focus=(-0.2, 1.3, 8.0), ap=2.4),
    s(11.3, 12.6, (-3.5, 1.9, 4.2), (0.1, 1.50, 9), 28, (-1.3, 1.50, 2.8), (0.1, 1.80, 9), focus=(0.1, 1.4, 8.0), ap=2.8),
    s(12.6, 14.4, (-3.4, 0.55, 4.9), (0.0, 1.30, 8.6), 35, (-2.6, 0.62, 4.5), (0.0, 1.35, 8.6), focus=(0, 1.3, 7.6), ap=2.8),
    s(14.4, 15.4, (3.6, 0.42, 3.9), (0.3, 2.6, 9.0), 24, (3.4, 0.50, 4.2), (0.3, 2.4, 9.0), focus=(0.3, 1.8, 8), ap=5.6, ev=-0.1),
    s(16.6, 18.05, (4.6, 0.55, 5.4), (0.0, 1.30, 7.9), 35, (3.5, 0.62, 4.9), (0.0, 1.35, 7.7), focus=(0, 1.3, 8), ap=2.8),
    s(18.05, 21.2, (-1.9, 0.62, 13.0), (0.0, 1.32, 8.4), 35, (-0.8, 0.50, 13.8), (0.0, 1.45, 8.6), focus=(0, 1.35, 8.8), ap=4.0),
    s(21.2, 23.6, (-1.5, 1.35, 10.6), (0.1, 2.15, 19), 35, (-1.1, 2.05, 11.6), (0.0, 2.40, 19), ease="out", focus=(0, 2, 19), ap=2.8),
    s(23.6, 25.2, (-0.95, 2.25, 12.9), (0, 2.45, 19), 35, (-0.45, 2.40, 15.9), (0, 2.45, 19), ease="in", focus=(0, 2.3, 19), ap=2.8),
    s(25.2, 26.4, (1.9, 0.60, 5.2), (-1.4, 2.5, 13.5), 24, (1.2, 0.75, 5.8), (-1.6, 2.5, 13.5), ease="out", focus=(-2.5, 2.5, 11.5), ap=5.6),
    s(26.4, 28.5, (-1.15, 1.15, 13.1), (-3.85, 2.55, 10.55), 35, (-1.45, 0.95, 12.9), (-3.95, 2.15, 10.6), ease="inout", focus=(-4.04, 2.7, 10.6), ap=4.0),
    s(28.5, 30.2, (-2.44, 0.42, 7.8), (-3.94, 0.62, 10.9), 50, (-2.54, 0.34, 8.1), (-3.99, 0.45, 10.9), focus=(-4.04, 0.25, 10.7), ap=2.8, ev=-0.3),
    s(30.2, 33.0, (-2.7, 0.42, 4.1), (-1.9, 1.75, 14), 24, (-2.6, 0.52, 3.4), (-1.9, 1.85, 14), focus=(-2.8, 1.5, 11), ap=5.6, ev=-0.1),
]
F.SHAKES[:] = [q for q, n in (((10.9, 0.4), "slash"), ((11.65, 0.6), "slash"), ((16.9, 0.5), "crimson"), ((17.35, 0.5), "crimson"), ((18.3, 1.0), "crimson"), ((14.9, 0.8), "bolt"), ((25.4, 1.2), "beam"), ((8.1, 0.8), "ice"), ((9.4, 0.6), "ice"), ((5.4, 1.2), "circle")) if not F.SHAKE_BY_FX[n]]; F.SHAKES[:] = [(S(t), a) for t, a in F.SHAKES]
F.FADE[:] = [(0, 0), (0.05, 0), (0.6, 1), (1.0, 1), (1.18, 0), (2.52, 0), (2.9, 1), (20.55, 1), (21.0, 0), (21.2, 0), (21.6, 1), (31.7, 1), (32.7, 0), (33.0, 0)]; F.FADE[:] = [(S(t), v) for t, v in F.FADE]
F.LIGHTS.clear(); F.LIGHTS.update({"BeamA": [(0, 10), (7.6, 150), (12.6, 110), (18.05, 0), (21.2, 60), (28.5, 110)], "BeamB": [(0, 30), (7.6, 130), (18.05, 0), (21.2, 60), (28.5, 100)], "Moon": [(0, 0.8), (18.05, 0.0), (21.2, 0.8)]}); F.LIGHTS.update({n: [(S(t), v) for t, v in k] for n, k in F.LIGHTS.items()})
# 壁の灰色の帯は、天窓から入る月の平行光（Moon）が作る。シールドが割れるカットの間だけ、天窓のスポット 2 本と一緒に消す
# 板が光の粒に溶けると画面が暗くなり、自動の露出が開いて、粒と板の青が白く飛ぶ。このカットの間は、露出が開く限界を決めておく
F.AE_MIN[:] = [(0, -10.0), (S(18.05), -4.125), (S(21.2), -10.0)]
F.HEAT[:] = [(100.0, 0.0), (101.0, None)]
_fx = F.fx
def fx(name, src, light=(1.0, 1.0), mirror=1.7):
    if name == "sparks_b": F.dump(F.A / "fx" / f"{name}.uvfx", dawn_fx.embers(name, (0.55, 2.6, 9.0)))
    else: _fx(name, src, light, mirror)
    if name == "bolt":
        q = F.A / "fx" / f"{name}.uvfx"; d = F.json.loads(q.read_text(encoding="utf-8")); a = F.aim("bolt", "hit:-1", TOP, BALL); v, w = [math.radians(a[k]) for k in ("yaw", "pitch")]
        x, y, z = [(p - o) / a["scale"] for p, o in zip(HOOK, TOP)]; x, z = x * math.cos(v) - z * math.sin(v), x * math.sin(v) + z * math.cos(v)
        hook = [round(k, 4) for k in (x, y * math.cos(w) + z * math.sin(w), -y * math.sin(w) + z * math.cos(w))]; ball = F.event("bolt", "hit:-1")["offset"]
        # 床の跡・床をはう放電・破片・土煙は、下に床がある前提の層なので出さない（かぎもシールドも宙にある）
        d["layers"] = [l for l in d["layers"] if l["name"].rsplit("_", 1)[0] not in ("ground", "scar", "spit", "chips", "dust", "crawl", "smoke")]
        for l in d["layers"]:
            if l["name"] == "bolt_a": l["params"]["p1"][:3] = hook
            if l["name"] == "bolt_b": l["params"]["p0"][:3] = hook
            if l["name"] in ("burst_a", "sparks_a"): l["offset"] = hook
            if l["name"].startswith("sparks"): l["params"]["p2"][3] = -(HOOK if l["name"] == "sparks_a" else BALL)[1] / a["scale"]      # 火花がはねる床の高さ
        d["events"][0]["offset"] = hook
        for g, p in zip(d["lights"], ([k / 2 for k in hook], hook, [(k + m) / 2 for k, m in zip(hook, ball)], [k * 0.96 + m * 0.04 for k, m in zip(ball, hook)])): g["offset"] = [round(k, 4) for k in p]
        F.dump(q, d)
    if name == "shield":                                                      # 1 発目は稲妻が受け持つ。同時に来る橙の弾（弾・当たり・火花・灯り）は出さない
        q = F.A / "fx" / "shield.uvfx"; d = F.json.loads(q.read_text(encoding="utf-8")); n = len(d["layers"])
        d["layers"] = [l for l in d["layers"] if l["name"] not in ("tracer1", "hit1", "sparks1")]; assert len(d["layers"]) == n - 3 and abs(d["lights"][1]["start"] - 1.595) < 1e-3
        del d["lights"][1]; F.dump(q, d)
    if name in ("beam", "molten"):                                            # 穴を鍋の外壁に収まる大きさにし、奥の内壁には焼き付けない。流れ落ちる高さは穴の下の縁から
        q = F.A / "fx" / f"{name}.uvfx"; d = F.json.loads(q.read_text(encoding="utf-8"))
        for l in d["layers"]:
            if l["name"] == "melt": l["params"]["p0"] = [0.36, 0.62, 0.38, 0.14]
            if l["name"] == "splash": l["params"]["p0"][0] = 0.62
            if l["name"] == "liquid": l["params"]["p0"][0] = 2.60; l["params"]["p0"][3] = 0.32
        F.dump(q, d)
    if name == "slash2":
        q = F.A / "fx" / "slash2.uvfx"; d = F.json.loads(q.read_text(encoding="utf-8")); d["layers"] = [l for l in d["layers"] if l["name"] != "wet" and not l["name"].startswith("fin")]; F.dump(q, d)
    if name == "circle":                                                      # 床をはう霧は、濡れた床の上で灰色のしみに見えるので外す
        q = F.A / "fx" / "circle.uvfx"; d = F.json.loads(q.read_text(encoding="utf-8")); d["layers"] = [l for l in d["layers"] if l["name"] != "mist"]; F.dump(q, d)
    if name == "crimson":                                                     # 当たりの黒いとげは、暗い背景で浮くので、赤い光にする
        q = F.A / "fx" / "crimson.uvfx"; d = F.json.loads(q.read_text(encoding="utf-8"))
        for l in d["layers"]:
            if l["shader"] == "ImpactBurst": l["colorB"] = [0.55, 0.008, 0.012, 1]
            if l["shader"] == "GroundMist": l["colorB"] = [round(v * 0.35, 4) for v in l["colorB"][:3]] + [1]      # 割れた後に、灰色の土煙が残らないように
        F.dump(q, d)
    if name == "shield":                                                      # 飛び散る板が、寄りで白く飛ばないように
        q = F.A / "fx" / "shield.uvfx"; d = F.json.loads(q.read_text(encoding="utf-8"))
        for l in d["lights"][1:]: l["intensity"] = round(l["intensity"] * 0.25, 2)      # 被弾の橙の光が、霧を一面に染めないように
        for l in d["layers"]:
            if l["name"] in ("dust3", "break_dust"): l["colorB"] = [0.10, 0.17, 0.27, 1]      # 溶けた後に、灰色の土煙だけが残らないように
            if l["shader"] == "ShieldPlates": l["intensity"] = 0.6; l["colorC"] = [round(v * 0.45, 3) for v in l["colorC"][:3]] + [1]
        F.dump(q, d)
F.fx = fx
old = F.scene
def scene():
    d = old(); d["entities"] += [{**F.ent("Black", (VOID[0], VOID[1], VOID[2] + 9), (0, 0, 0), (60, 60, 1)), "primitive": "box", "color": [0, 0, 0], "material": {"metallic": 1.0, "roughness": 1.0}, "castShadows": False}]
    return d
F.scene = scene
assert set(F.FILM_FX) == set(dawn_fx.NIGHT_FX), "dawn_fx.NIGHT_FX を合わせる"
F.PRELOAD[:] = ["night"]
F.main()
