"""VFX 映像「廃鋳造所」のプロジェクトを作る: python -I tools/showcase/vfx_film/film.py [--set]（要 numpy。--set はセットの .glb も作り直す）

先に fetch.py で素材を取ってくること。出力はこのフォルダー（scenes / sequences / fx / materials / set / scripts）。
時刻は映像の秒。120 BPM なので 0.5 秒 = 1 拍。カットと大きな当たりは拍の上に置く。
  Shot = カメラ 1 つ。Cue = その時刻に出すエフェクト。
  エフェクトの出し始めと再生の速さは、プリセットの events[]（"hit" などの名前と時刻）から逆算する。プリセットを差し替えても、
  カットと当たりの時刻（at）はそのままで合う。長さや当たりの時刻をここに書き写さないこと。
"""
import json, math, sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
ROOT = HERE.parents[2]
PRESETS = ROOT / "assets/engine/vfx2/presets"
A = HERE / "assets"
INSERT = [(20.25, 1.0), (22.5, -0.75), (25.0, -0.5), (32.0, -1.5), (44.5, -0.5)]      # (時刻, 秒): 下の表のその時刻で間を足す・詰める。表の時刻は動かす前の秒で書く。詰める分は、その直前の区間を空けておく
S = lambda t: None if t is None else t + sum(d for at, d in INSERT if t >= at - 1e-6)
NAME, NEXT, WARM_SEC = "film", "", 3.0 if "--hitch" in sys.argv and "--fast" not in sys.argv else 0.3      # 場面の名前、終わったら読む次の場面（空 = 頭へ戻る）、始める前の温め（真っ黒）の秒
PROPS, MOVES = [], {}       # PROPS = (物の名前, 出す秒, しまう秒)、MOVES = {物の名前: [(秒, 位置, 向き), …]}
LOOP = S(54.5)                  # 頭へ戻る時刻（絵は LOOP の 1.5 秒前までに暗転する）
WATER = -0.004
MM = {24: 53.1, 28: 46.4, 35: 37.8, 50: 27.0, 85: 16.1}


def dump(p, d, **k):
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_text(json.dumps(d, ensure_ascii=False, **(k or {"indent": 1})) + "\n", encoding="utf-8", newline="\n")


# ------------------------------------------------------------------ エフェクトの写し
def preset(name):
    d = json.loads((PRESETS / f"{name}.uvfx").read_text(encoding="utf-8"))
    d.pop("budget", None)
    return d


NO_LAYER = {"BlastDome"}        # 使わない層: 暗い屋内では、爆風のドームの縁が壁に落ちた円い線に見える


def fx(name, src, light=(1.0, 1.0), mirror=1.7):
    """プリセットの写しを assets/fx/<name>.uvfx に作る。場面に合わせて変えるのは、周りを照らす光の (強さ, 届く距離) の倍率と、床の映り込みだけ"""
    d = preset(src); d["name"] = name
    for l in d.get("lights", []):
        l["intensity"] = round(l["intensity"] * light[0], 3); l["range"] = round(l["range"] * light[1], 3); l.setdefault("radius", 1.1)   # 霧の中で光源が玉に見えないように、光を広げる
    d["layers"] = [l for l in d.get("layers", []) if l["shader"] not in NO_LAYER]
    if d.get("screen"): d["screen"] = [x for x in d["screen"] if x["type"] != "timeScale"]     # 時計を遅くするとカットと当たりがずれる。スローは cue の after で付ける
    if mirror and d["layers"]:
        d["floorMirror"] = {"strength": mirror, "height": WATER}      # 高さは cue が出るときの原点ではなくワールド
    dump(A / "fx" / f"{name}.uvfx", d)


FILM_FX = {   # 名前: (プリセット, 光の倍率)
    "molten": ("p_molten_sparks", (3.0, 2.0)), "smoke": ("p_smoke_plume", (1, 1)), "portal": ("p_portal", (3.0, 2.2)), "slash": ("p_slash_arcane", (2.4, 1.8)), "shield": ("p_shield_hex", (2.2, 1.6)),
    "crimson": ("p_slash_crimson", (1.3, 1.6)), "muzzle": ("p_muzzle_burst", (0.45, 1.2)), "dirt": ("p_impact_dirt", (1.5, 1.8)), "beam": ("p_beam_arcane", (2.6, 1.8)), "explosion": ("p_explosion", (1.15, 1.8)),
    "fire": ("p_fire_wall", (2.0, 1.8)), "bolt": ("p_lightning_chain", (2.2, 1.9)), "ice": ("p_ice_nova", (2.6, 1.8)), "circle": ("p_summon_circle", (1.3, 1.8)), "embers": ("p_embers_drift", (1, 1)),
}
EVENTS = {n: preset(p).get("events", []) for n, (p, _) in FILM_FX.items()}
LENGTH = {n: preset(p).get("duration", 0) for n, (p, _) in FILM_FX.items()}
SHAKE_BY_FX = {n: any(x["type"] == "shake" for x in preset(p).get("screen", [])) for n, (p, _) in FILM_FX.items()}     # プリセットが画面の揺れを持っているか


# ------------------------------------------------------------------ 進行
E = (-1.6, 0.0, 8.6)            # 光線が当たって爆発し、燃え、凍る場所
SRC = (1.4, 1.45, 20.0)         # 光線の出どころ
C = (0.0, 0.02, 15.0)           # 魔法陣の中心
SH = 16.0                       # シールドが立ち上がる時刻
FIRE, BOOM = 26.5, 29.0         # 光線を撃つ / 標的が爆発する
MZ = (-4.30, 1.35, 7.00)        # 銃口（三脚の銃は hall.py の build_gun）
HIT = (2.8, 0.0, 10.9)          # 弾が当たる所。月の筋が落ちる、乾いた床


def event(asset, spec):
    """events[] から 1 つ選ぶ。spec = "名前" か "名前:番号"（名前は前方一致。番号は -1 で最後）。無ければ None"""
    name, _, k = spec.partition(":")
    m = [e for e in EVENTS[asset] if e["name"].startswith(name)]; k = int(k or 0)
    if not (-len(m) <= k < len(m)) and any(e["name"].startswith(name) for e in EVENTS[asset]): return None      # 当たりの数が違う版でも、ある分だけで合わせる
    if not (-len(m) <= k < len(m)):
        print(f"注意: {asset} に event {spec} が無い"); return None
    return m[k]


def cue(t, asset, pos, at=(), after=(), lead=None, yaw=0, pitch=0, roll=0, scale=1.0, until=None):
    """エフェクトを出す。t = 出す時刻（at があれば None でよい。None = 最初の当たりまで等速か lead の速さで届く時刻）
    at = [(event, 映像の秒), …]: その event がその時刻に起きるように、出し始めと速さを決める
    after = [(最後の当たりからの秒, 速さ), …]: 当たりのあとの速さ（スロー）"""
    t, until, pts = S(t), S(until), []
    for e, s in sorted(((event(asset, n), S(s)) for n, s in at), key=lambda x: x[1]):      # 同じ event を 2 回指したときは後の時刻に合わせる
        if e: pts = [q for q in pts if q[0] < e["t"] - 1e-6] + [(e["t"], s)]
    speed = []
    if pts:
        e0, s0 = pts[0]
        if t is None: t = s0 - e0 / (lead or 1.0)
        chain = [(0.0, t)] + pts
        for (ea, sa), (eb, sb) in zip(chain, chain[1:]):
            if sb - sa > 1e-4: speed.append((round(sa, 4), round(max(eb - ea, 0.0) / (sb - sa), 4)))
        speed.append((pts[-1][1], 1.0))
    base = pts[-1][1] if pts else t
    if after:
        speed = [q for q in speed if q[0] < base - 1e-6] + [(round(base + d, 4), v) for d, v in after]
    return dict(t=round(t, 4), asset=f"fx/{asset}.uvfx", x=pos[0], y=pos[1], z=pos[2], yaw=yaw, pitch=pitch, roll=roll, scale=scale, speed=speed, stop=until or 0)


def aim(asset, spec, a, b):
    """a に置いて、event の場所がちょうど b に来る向きと大きさ（光線・稲妻の長さを書き写さない）"""
    e = event(asset, spec); v = e["offset"]; d = [q - p for p, q in zip(a, b)]
    n, L_ = math.hypot(*v), math.hypot(*d); v = [x / n for x in v]; d = [x / L_ for x in d]
    r = math.hypot(v[1], v[2])                                # X 軸まわり p 回すと y = v.y cos p - v.z sin p。これを d.y に合わせる
    p = math.acos(max(-1, min(1, d[1] / r))) - math.atan2(v[2], v[1]) if r > 1e-6 else 0
    z = v[1] * math.sin(p) + v[2] * math.cos(p)
    return dict(yaw=math.degrees(math.atan2(d[0], d[2]) - math.atan2(v[0], z)), pitch=math.degrees(p), scale=L_ / n)


GUN = dict(yaw=math.degrees(math.atan2(HIT[0] - MZ[0], HIT[2] - MZ[2])), pitch=math.degrees(math.atan2(MZ[1] - HIT[1], math.hypot(HIT[0] - MZ[0], HIT[2] - MZ[2]))))      # 銃口から当たる所への向き
B1, B2, B3 = ((5.4, 9.6, 14.5), (2.4, 0.0, 13.2)), ((0.8, 9.9, 17.5), (4.4, 0.0, 14.6)), ((4.8, 9.9, 15.0), (3.0, 0.0, 12.4))      # 稲妻の (天井, 床)

CUES = [
    # 溶けた金属・発煙筒
    cue(0.0, "molten", (-3.5, 0.02, 10.0), yaw=180, until=12.5),
    cue(0.0, "smoke", (3.1, 0.02, 9.5), scale=1.35, until=12.5),
    # 門
    cue(None, "portal", (0, 0.0, 19.0), at=[("open", 8.25)], yaw=180, scale=1.45, until=12.5),
    # 青い斬撃: 拍ごとに。1 発目と最後は振り抜く途中で遅くなる
    cue(None, "slash", (-0.2, 1.25, 9.0), at=[("hit", 12.75)], after=[(0, 1.0), (0.03, 0.20), (0.48, 0.9)], yaw=195, roll=-14, scale=0.80),
    cue(None, "slash", (0.2, 1.30, 9.2), at=[("hit", 13.5)], yaw=172, roll=38, scale=0.82),
    cue(None, "slash", (0.2, 1.25, 9.2), at=[("hit", 14.0)], yaw=186, roll=-30, scale=0.85),
    cue(None, "slash", (-0.1, 1.30, 9.0), at=[("hit", 14.5)], yaw=170, roll=24, scale=0.90),
    cue(None, "slash", (0.0, 1.45, 8.8), at=[("hit", 15.0)], after=[(0, 1.0), (0.05, 0.22), (0.6, 0.7)], yaw=184, roll=-62, scale=1.10),
    # シールドと赤い三連斬り。当たり: 17.0 / 18.0 / 19.0（3 撃目はスロー）
    cue(SH - 0.2, "shield", (0, 1.34, 9.0), at=[("ready", SH + 0.35), ("hit", 17.0), ("hit:1", 18.0), ("hit:-1", 19.0), ("end", 19.5)], after=[(0, 1.0), (0.06, 0.28), (1.1, 0.7)], yaw=180),
    cue(None, "crimson", (0.0, 1.12, 6.22), at=[("hit", 17.0), ("hit:1", 18.0), ("hit:-1", 19.0)], after=[(0, 0.18), (0.7, 0.8)]),
    # 銃口の炎 4 連射 → 3 発は奥で小さく跳ね、4 発目でカットして大きな土煙
    cue(None, "muzzle", MZ, at=[("fire", 20.5), ("fire:1", 20.87), ("fire:2", 21.24), ("fire:3", 21.61)], until=21.75, scale=1.25, **GUN),
    *[cue(None, "dirt", (HIT[0] + x, 0.0, HIT[2] + z), at=[("hit", t)], yaw=y, scale=k) for t, x, z, y, k in ((20.53, -0.7, 0.5, 40, 0.42), (20.90, 0.8, 0.9, 160, 0.48), (21.27, 0.3, -0.5, 290, 0.45))],
    cue(None, "dirt", HIT, at=[("hit", 22.55)], after=[(0, 1.0), (0.22, 0.45), (1.0, 0.8)], yaw=240, scale=1.35),
    # 光線: 溜め 1.5 秒 → 撃つ → 標的が焼ける → 終わりと同時に爆発
    cue(25.0, "beam", SRC, at=[("fire", FIRE), ("hit", FIRE + 0.1), ("end", BOOM)], until=BOOM + 0.03, **aim("beam", "hit", SRC, (E[0], 1.0, E[2]))),
    # 爆発: 等速で膨らむ → スロー → 等速へ戻る。火はカットで燃え広がっている。氷の当たりで消える
    cue(None, "explosion", E, at=[("hit", BOOM)], after=[(0, 1.0), (0.20, 0.24), (1.15, 0.24), (1.5, 0.6), (2.1, 1.0)], yaw=30, scale=1.25, until=32.0),
    cue(29.9, "fire", (E[0] - 0.1, 0.0, E[2]), yaw=8, scale=0.95, until=38.04), cue(30.4, "fire", (E[0] + 3.0, 0.0, E[2] + 2.8), yaw=-34, scale=0.80, until=34.5),
    # 稲妻: 炎から離れた、奥の暗い床へ。3 発目は本撃の瞬間を引き伸ばす
    cue(None, "bolt", B1[0], at=[("hit", 34.6), ("hit:-1", 34.72)], **aim("bolt", "hit:-1", *B1)),
    cue(None, "bolt", B2[0], at=[("hit", 35.2), ("hit:-1", 35.32)], **aim("bolt", "hit:-1", *B2)),
    cue(None, "bolt", B3[0], at=[("hit", 36.1), ("hit:-1", 36.2)], after=[(0, 0.22), (0.40, 1.0)], **aim("bolt", "hit:-1", *B3)),
    # 氷: 38.0 に生え、39.0 に割れる（割れた所はスロー）
    cue(None, "ice", E, at=[("hit", 38.0), ("break", 39.0)], after=[(0, 1.0), (0.05, 0.18), (1.6, 0.5)], yaw=20, scale=1.15, until=41.5),
    cue(None, "ice", (E[0] + 2.7, 0, E[2] + 2.5), at=[("hit", 38.2), ("break", 39.25)], after=[(0, 1.0), (0.05, 0.30), (1.3, 0.5)], yaw=140, scale=0.70, until=41.5),
    # 魔法陣: 3 秒で描き上がり、44.5 に柱が立ち、49.0 に縮む
    cue(41.0, "circle", C, at=[("burst", 44.5), ("end", 49.0)], scale=2.0),
    cue(44.5, "embers", (0, 0.5, 13.0), scale=1.5, until=54.4),
    cue(48.5, "molten", (-3.5, 0.02, 10.0), yaw=180, until=54.4),
]


def shot(t0, t1, pos, tgt, mm, pos1=None, tgt1=None, mm1=None, ease="inout", focus=None, ap=2.8, ev=0.0, hand=1.0):
    t0, t1 = S(t0), S(t1)
    return dict(t0=t0, t1=t1, p0=pos, p1=pos1 or pos, g0=tgt, g1=tgt1 or tgt, f0=MM.get(mm, mm), f1=MM.get(mm1 or mm, mm1 or mm), ease=ease, focus=focus, ap=ap, ev=ev, hand=hand)


SHOTS = [
    shot(0, 4, (-1.6, 0.42, 6.2), (-3.35, 0.42, 10), 50, (-1.2, 0.66, 5.7), (-3.4, 1.10, 10), focus=(-3.5, 0.3, 9.8), ap=2.8, ev=-0.4),
    shot(4, 7.5, (3.6, 0.42, 3.4), (1.2, 1.6, 14), 24, (1.0, 0.75, 1.6), (0.2, 2.9, 16), focus=(1.5, 1, 9), ap=8, ev=0.5),
    shot(7.5, 10.5, (1.9, 0.30, 11.0), (0.1, 1.8, 19), 35, (0.9, 0.42, 13.2), (0.0, 2.1, 19), focus=(0, 2, 19), ap=2.8),
    shot(10.5, 12.5, (-1.7, 0.7, 14.4), (0, 2.2, 19), 35, (0.0, 2.2, 16.9), (0, 2.35, 19), ease="in", focus=(0, 2.3, 19), ap=2.8),
    shot(12.5, 13.75, (1.9, 1.7, 3.6), (-0.1, 1.45, 9), 35, (0.9, 1.45, 3.0), (-0.2, 1.75, 9), ease="out", focus=(-0.2, 1.3, 8.0), ap=2.4),
    shot(13.75, 16, (-3.5, 1.9, 4.2), (0.1, 1.50, 9), 28, (-1.3, 1.50, 2.8), (0.1, 1.80, 9), focus=(0.1, 1.4, 8.0), ap=2.8),
    shot(16, 18.75, (4.6, 0.55, 5.4), (0.0, 1.30, 7.9), 35, (3.5, 0.62, 4.9), (0.0, 1.35, 7.7), focus=(0, 1.3, 8), ap=2.8),
    shot(18.75, 20.25, (-1.9, 0.62, 13.0), (0.0, 1.32, 8.4), 35, (-0.8, 0.50, 13.8), (0.0, 1.45, 8.6), focus=(0, 1.35, 8.8), ap=4.0),
    shot(20.25, 21.75, (-5.23, 1.70, 4.78), (-1.98, 1.03, 9.24), 35, (-5.08, 1.65, 4.96), (-1.88, 1.01, 9.24), focus=(-3.9, 1.33, 7.2), ap=5.6, ev=-0.2),
    shot(22.5, 24.5, (1.1, 1.30, 6.3), (2.75, 0.85, 11.0), 35, (1.6, 1.10, 6.9), (2.75, 1.15, 11.0), ease="out", focus=HIT, ap=2.8, ev=0.0),
    shot(25, 26.5, (2.9, 1.0, 17.1), (1.3, 1.45, 19.8), 35, (2.4, 1.20, 17.6), (1.25, 1.42, 19.5), focus=SRC, ap=2.0),
    shot(26.5, 27.75, (0.35, 0.42, 8.2), (0.1, 1.35, 14.0), 28, (-0.65, 0.60, 8.9), (0.3, 1.35, 14.4), ease="out", focus=(0.2, 1.2, 13), ap=4.0),
    shot(27.75, 29, (2.0, 0.62, 10.6), (-1.35, 0.95, 8.9), 35, (1.1, 0.55, 10.0), (-1.5, 0.90, 8.7), ease="in", focus=(-1.5, 0.9, 8.7), ap=2.8),
    shot(29, 30.5, (1.5, 0.34, 2.6), (-1.5, 1.75, 8.8), 24, (0.4, 0.42, 3.6), (-1.5, 2.1, 8.8), ease="out", focus=E, ap=5.6),
    shot(32, 34.5, (-4.7, 0.42, 5.7), (-2.6, 1.05, 9.0), 28, (1.5, 0.60, 5.5), (-0.7, 1.25, 9.4), ease="lin", focus=(-1.6, 0.9, 8.2), ap=2.8),
    shot(34.5, 36, (3.4, 0.45, 1.6), (3.2, 3.0, 14), 24, (3.2, 0.55, 2.6), (3.0, 3.2, 14), focus=(3, 2, 13), ap=8),
    shot(36, 37.5, (1.9, 0.32, 7.4), (3.2, 2.5, 13.2), 24, (2.1, 0.42, 8.2), (3.2, 2.7, 13.2), ease="out", focus=(3, 1, 12.4), ap=5.6),
    shot(37.5, 38.75, (1.5, 0.30, 4.6), (-1.3, 1.05, 8.7), 28, (0.8, 0.40, 4.0), (-1.4, 1.35, 8.7), ease="out", focus=(-1.6, 1, 7.4), ap=4.0),
    shot(38.75, 41.5, (0.5, 0.95, 4.4), (-1.55, 1.35, 8.4), 35, (0.1, 0.70, 4.0), (-1.7, 1.30, 8.6), ease="out", focus=(-1.4, 1.2, 7.4), ap=2.8),
    shot(41.5, 42.75, (3.6, 2.7, 6.6), (0.2, 0.0, 14.2), 28, (2.4, 2.5, 6.6), (0.0, 0.2, 14.6), focus=(0.4, 0, 12.6), ap=5.6, ev=-0.2),
    shot(42.75, 44, (1.6, 6.6, 6.2), (0, 0.0, 14.8), 28, (-0.8, 5.0, 5.4), (0, 0.5, 14.8), focus=(0, 0, 13), ap=5.6),
    shot(44.5, 47, (0.7, 0.36, 6.0), (0.0, 3.6, 15), 24, (0.3, 0.55, 3.0), (0.0, 3.8, 15), ease="out", focus=(0, 2, 14), ap=6.3, ev=-0.15),
    shot(47, 49.5, (-4.4, 0.40, 8.4), (0.1, 2.7, 15), 28, (-1.0, 0.50, 6.6), (0.0, 3.1, 15), focus=(0, 1.5, 13.5), ap=5.6, ev=-0.25),
    shot(49.5, 53, (-2.6, 0.16, 7.0), (-3.5, 0.55, 10), 35, (1.6, 1.30, 3.6), (-2.9, 1.9, 11.0), focus=(-3.4, 0.8, 10), ap=2.8),
]
# 当たりの揺れ: (時刻, 強さ, エフェクト)。プリセットが screen[] で自分の揺れを持つようになったら、その分はここでは揺らさない
SHAKES = [(S(s), a) for s, a, n in ((12.75, 0.4, "slash"), (13.5, 0.4, "slash"), (14.0, 0.4, "slash"), (14.5, 0.45, "slash"), (15.0, 0.7, "slash"), (17.0, 0.5, "crimson"), (18.0, 0.55, "crimson"), (19.0, 1.0, "crimson"), (20.5, 0.3, "muzzle"), (20.87, 0.3, "muzzle"), (21.24, 0.3, "muzzle"), (21.61, 0.3, "muzzle"),
    (22.55, 0.9, "dirt"), (FIRE, 0.9, "beam"), (BOOM, 2.0, "explosion"), (34.72, 0.5, "bolt"), (35.32, 0.5, "bolt"), (36.2, 0.8, "bolt"), (38.0, 0.9, "ice"), (39.0, 0.7, "ice"), (44.5, 1.3, "circle")) if not SHAKE_BY_FX[n]]
FADE = [(0, 0), (0.25, 0), (1.3, 1), (S(51.4), 1), (S(52.9), 0), (LOOP, 0)]
LIGHTS = {   # 灯りの強さの切り替え（カットに合わせる）。月の筋は、魔法陣の床に半分だけかかるので落とす。土煙では後ろから当てて縁を光らせる
    "BeamA": [(0, 150), (25, 60), (32, 150), (34.5, 40), (37.5, 150), (41.5, 10), (49.5, 150)], "BeamB": [(0, 130), (22.5, 120), (25, 130), (34.5, 40), (37.5, 130), (41.5, 30), (49.5, 130)],
}
LIGHTS = {n: [(S(t), v) for t, v in k] for n, k in LIGHTS.items()}
HEAT = [(24.9, 0.0)] + [(FIRE + 1.25 + 0.125 * i, 0.8 * 1.40 ** i) for i in range(10)] + [(BOOM, None)]     # 光線が当たった標的が赤く焼ける: (時刻, 光る強さ)。強さの違う同じ物を順に入れ替え、爆発で消す
HEAT = [(S(t), v) for t, v in HEAT]
TARGETS = (("tank", "small_lpg_tank", 0, 0, 30, 1.35), ("drum", "barrel_stove", -0.75, -0.30, 100, 1.0), ("drum2", "barrel_stove", 0.62, -0.45, 215, 1.0))     # 名前, 素材, x, z, 向き, 倍率（E から）


WARM_MORE, PRELOAD = [], []      # 後の場面で使うエフェクトとシーケンスも、最初の黒い間に準備する（場面の境目で止まらないように）
AE_MIN = []   # 自動の露出が暗い絵で開く限界（EV100）: (時刻, 値)。書いたときだけ
EVS = []      # カットの途中で露出を動かす: (時刻, 足す EV, つなぎ方)


def camera_keys(s, hz=30):
    """カメラの道を 1/30 秒ごとの点にする（手ぶれと当たりの揺れを足す）"""
    out = []
    n = round((s["t1"] - s["t0"]) * hz)
    for i in range(n + 1):
        t = s["t0"] + i / hz; u = i / n
        k = {"inout": u * u * (3 - 2 * u), "out": 1 - (1 - u) ** 2.6, "in": u ** 2.4, "lin": u + 0.0}[s["ease"]]
        p = [a + (b - a) * k for a, b in zip(s["p0"], s["p1"])]; g = [a + (b - a) * k for a, b in zip(s["g0"], s["g1"])]
        d = [b - a for a, b in zip(p, g)]
        yaw = math.degrees(math.atan2(d[0], d[2])); pitch = math.degrees(math.atan2(-d[1], math.hypot(d[0], d[2])))
        fov = s["f0"] + (s["f1"] - s["f0"]) * k
        w = 0.0045 * fov * s["hand"]            # 手ぶれは画角に比例させて、どのレンズでも同じ見え方にする
        yaw += w * (math.sin(t * 1.31 + 0.4) + 0.6 * math.sin(t * 2.93 + 2.1)); pitch += w * (math.sin(t * 1.07 + 1.9) + 0.6 * math.sin(t * 2.51 + 0.2)); roll = w * 0.7 * math.sin(t * 0.83)
        for st, amp in SHAKES:
            if 0 <= t - st < 0.9:
                q = amp * 0.013 * fov * math.exp(-(t - st) * 6.5) * min(1, (t - st) * 60 + 0.4)
                yaw += q * math.sin((t - st) * 71 + st); pitch += q * math.sin((t - st) * 83 + 1.3 * st + 1); roll += q * 0.5 * math.sin((t - st) * 64 + 2)
        f = s["focus"] or g
        cy, sy, cp, sp = math.cos(math.radians(yaw)), math.sin(math.radians(yaw)), math.cos(math.radians(pitch)), math.sin(math.radians(pitch))
        fd = (f[0] - p[0]) * sy * cp + (f[1] - p[1]) * -sp + (f[2] - p[2]) * cy * cp
        out.append((t, p, (pitch, yaw, roll), fov, max(0.3, fd)))
    return out


def sequence():
    T = lambda t: round(t * 6000)
    seq = {"format": "dxseq", "version": 1, "name": NAME, "ticksPerSecond": 6000, "frameRate": 60, "range": [0, T(LOOP)], "cuts": [], "markers": [], "bindings": []}
    for i, s in enumerate(SHOTS):
        k = camera_keys(s); b = f"b_cam{i:02d}"; name = f"Cam{i:02d}"
        ch = lambda f: {"keys": [[T(x[0]), round(f(x), 5), "l"] for x in k]}
        seq["bindings"].append({"id": b, "name": name, "kind": "entity", "hint": {"name": name}, "tracks": [
            {"id": f"t_tr{i:02d}", "type": "transform", "rotation": "euler", "channels": {**{f"position.{a}": ch(lambda x, j=j: x[1][j]) for j, a in enumerate("xyz")}, **{f"rotation.{a}": ch(lambda x, j=j: x[2][j]) for j, a in enumerate("xyz")}}},
            {"id": f"t_cm{i:02d}", "type": "camera", "channels": {"fov": ch(lambda x: x[3]), "dofFocusDist": ch(lambda x: x[4]), "dofAperture": {"keys": [[0, s["ap"], "s"]]}, "dofBlurSize": {"keys": [[0, 16, "s"]]}}}]})
        seq["cuts"].append({"id": f"c_{i:02d}", "start": T(s["t0"]), "end": T(s["t1"]) if i + 1 < len(SHOTS) else T(LOOP), "camera": b})
    fade = {"keys": [[T(t), v, "e:inOutSine"] for t, v in FADE]}
    ev = {T(s["t0"]): [T(s["t0"]), round(EV + s["ev"], 3), "s"] for s in SHOTS}
    ev.update({T(t): [T(t), round(EV + v, 3), ip] for t, v, ip in EVS})
    seq["bindings"].append({"id": "b_scene", "name": "Scene", "kind": "scene", "tracks": [{"id": "t_post", "type": "post", "channels": {
        "tint.r": fade, "tint.g": fade, "tint.b": fade, "evComp": {"keys": [ev[k] for k in sorted(ev)]}, **({"aeMinEv100": {"keys": [[T(t), v, "s"] for t, v in AE_MIN]}} if AE_MIN else {})}}]})
    def prop(name, path, keys, ip):
        seq["bindings"].append({"id": f"b_{name}", "name": name, "kind": "entity", "hint": {"name": name}, "tracks": [{"id": f"t_{name}", "type": "property", "path": path, "channels": {"value": {"keys": [[T(t), v, ip] for t, v in keys]}}}]})
    for n, k in LIGHTS.items(): prop(n, "DirectionalLight.intensity" if n == "Moon" else "Light.intensity", k, "s")
    for n, k in MOVES.items():
        seq["bindings"].append({"id": f"b_mv_{n}", "name": n, "kind": "entity", "hint": {"name": n}, "tracks": [{"id": f"t_mv_{n}", "type": "transform", "rotation": "euler", "channels": {
            **{f"position.{a}": {"keys": [[T(q[0]), round(q[1][j], 4), "l"] for q in k]} for j, a in enumerate("xyz")}, **{f"rotation.{a}": {"keys": [[T(q[0]), round(q[2][j], 2), "l"] for q in k]} for j, a in enumerate("xyz")}}}]})
    return seq


# ------------------------------------------------------------------ 場面
EV = -1.2
TINT = {   # 素材: (明るさ, 彩度)。夜の絵で錆の橙とれんがが浮かないように、色の画像を暗く・くすませた写しを作る
    "rust_coarse_01": (0.42, 0.60), "rusty_metal_04": (0.70, 0.75), "factory_brick": (0.55, 0.65), "rusty_corrugated_iron": (0.60, 0.7), "concrete_floor_damaged_01": (0.55, 0.6), "concrete_debris": (0.30, 0.5), "concrete_wall_006": (0.55, 0.6),
}
MATS = {   # 名前: (素材, 粗さの倍率, 金属, 材質の別指定)
    "steel": ("rusty_metal_04", 0.85, 1.0, {}), "steel2": ("rust_coarse_01", 0.8, 0.6, {}), "rust": ("rust_coarse_01", 0.75, 0.7, {}),
    "brick": ("factory_brick", 0.85, 0.0, {}), "sheet": ("rusty_corrugated_iron", 0.8, 0.8, {}), "concrete": ("concrete_wall_006", 0.7, 0.0, {}),
    "floor": ("concrete_floor_damaged_01", 0.40, 0.0, {}), "rubble": ("concrete_wall_006", 0.8, 0.0, {}), "sand": ("concrete_debris", 1.0, 0.0, {}),
}
PLAIN = {   # 名前: (粗さ, 金属, 色 0..255, 光る強さ)
    "rail": (0.30, 1.0, (120, 116, 112), 0), "glass2": (0.7, 0.0, (17, 21, 26), 0), "glass3": (0.8, 0.0, (28, 34, 41), 0), "chain": (0.45, 0.9, (58, 50, 44), 0), "dark": (0.95, 0.0, (10, 8, 7), 0), "glass": (0.75, 0.0, (22, 27, 33), 0), "ember": (0.9, 0.0, (255, 84, 18), 9.0),
}


def png(p, c):
    from PIL import Image
    p.parent.mkdir(parents=True, exist_ok=True); Image.new("RGB", (16, 16), c).save(p)


def ent(name, pos=(0, 0, 0), rot=(0, 0, 0), scale=(1, 1, 1), **k):
    return {"name": name, "transform": {"position": list(pos), "rotation": list(rot), "scale": list(scale)}, **k}


def model(name, path, pos=(0, 0, 0), yaw=0, scale=1.0, pitch=0, roll=0, **k):
    return ent(name, pos, (pitch, yaw, roll), (scale,) * 3, meshRenderer={"modelPath": path}, **k)


def hot_model(name, src, x, z, yaw, sc):
    """当たった所ほど強く光る発光の絵を UV に焼き、それを足した glTF を隣に書く（のっぺりした一色の光にしない）"""
    import numpy as np
    from PIL import Image, ImageFilter
    d = A / "ph" / src; g = json.loads((d / f"{src}.gltf").read_text(encoding="utf-8")); raw = (d / g["buffers"][0]["uri"]).read_bytes()
    def acc(i):
        a = g["accessors"][i]; v = g["bufferViews"][a["bufferView"]]; n = {"SCALAR": 1, "VEC2": 2, "VEC3": 3}[a["type"]]; ty = {5123: "<u2", 5125: "<u4", 5126: "<f4"}[a["componentType"]]
        assert v.get("byteStride", 0) in (0, n * int(ty[2]))
        return np.frombuffer(raw, ty, a["count"] * n, v.get("byteOffset", 0) + a.get("byteOffset", 0)).reshape(-1, n)
    pr = g["meshes"][0]["primitives"][0]; pos, uv, idx = acc(pr["attributes"]["POSITION"]), acc(pr["attributes"]["TEXCOORD_0"]), acc(pr["indices"]).reshape(-1, 3)
    c, s = math.cos(math.radians(yaw)), math.sin(math.radians(yaw)); wx, wz = -x, -z                   # 当たった点を、置いた向きの逆で物の座標へ
    hit = np.array([c * wx - s * wz, 1.0, s * wx + c * wz]) / sc
    N = 512; heat = np.zeros((N, N))
    val = np.exp(-np.linalg.norm(pos - hit, axis=1) * sc / 0.26)
    for tri in idx:
        q = uv[tri] % 1.0 * N if (np.ptp(uv[tri] // 1.0, axis=0) == 0).all() else uv[tri] * N
        lo, hi = np.floor(q.min(0)).astype(int) - 1, np.ceil(q.max(0)).astype(int) + 2
        lo, hi = np.maximum(lo, 0), np.minimum(hi, N)
        if (hi <= lo).any(): continue
        X, Y = np.meshgrid(np.arange(lo[0], hi[0]) + 0.5, np.arange(lo[1], hi[1]) + 0.5)
        (ax, ay), (bx, by), (cx, cy) = q; D = (by - cy) * (ax - cx) + (cx - bx) * (ay - cy)
        if abs(D) < 1e-9: continue
        u = ((by - cy) * (X - cx) + (cx - bx) * (Y - cy)) / D; v = ((cy - ay) * (X - cx) + (ax - cx) * (Y - cy)) / D; w = 1 - u - v
        m = (u > -0.15) & (v > -0.15) & (w > -0.15); sub = heat[lo[1]:hi[1], lo[0]:hi[0]]
        sub[m] = np.maximum(sub[m], np.clip(u * val[tri[0]] + v * val[tri[1]] + w * val[tri[2]], 0, 1)[m])
    dif = Image.open(next((d / "textures").glob("*_diff_*"))).convert("L").resize((N, N)); a = np.asarray(dif, float); a = a / max(np.asarray(dif.filter(ImageFilter.GaussianBlur(20)), float).mean(), 1)
    h = np.clip(heat * np.clip(0.55 + 0.45 * a, 0.4, 1.5), 0, 1)
    rgb = np.stack([h ** 1.7, 0.36 * h ** 2.9, 0.10 * h ** 4.5], -1)
    Image.fromarray((np.where(rgb <= 0.0031308, rgb * 12.92, 1.055 * rgb ** (1 / 2.4) - 0.055) * 255).round().astype("uint8")).save(d / f"textures/hot_{name}.png")
    g["images"].append({"uri": f"textures/hot_{name}.png", "mimeType": "image/png"}); g["textures"].append({"source": len(g["images"]) - 1, "sampler": 0})
    g["materials"][0].update(emissiveTexture={"index": len(g["textures"]) - 1}, emissiveFactor=[1, 1, 1])
    (d / f"{src}_{name}.gltf").write_text(json.dumps(g), encoding="utf-8")


def scene():
    s = json.loads((HERE.parent / "vfx_gallery/base_night.json").read_text(encoding="utf-8"))
    s.pop("entities")
    s["atmosphere"].update(driveSun=False, aerialPerspective=False, moonIlluminance=2500.0)
    s["raytracing"]["ddgi"].update(followCamera=False, originX=-10.2, originY=0.35, originZ=-6.0, probeCountX=14, probeCountY=7, probeCountZ=26, spacing=1.6, hysteresis=0.93)
    s["skybox"].update(iblIntensity=0.10, skyboxIntensity=0.35)
    s["postProcess"].update(evComp=EV, tintOn=True, tint=[0.0, 0.0, 0.0], bloom=0.30, bloomRadius=0.7, bloomThreshold=1.3, saturation=0.95, vignette=0.42, vignetteSoftness=0.6,
                            grainOn=True, grain=0.08, grainSize=1.2, motionBlurOn=True, mbStrength=0.45, mbSamples=10)
    s["settingsV2"]["volumetricFog"]["localLightRadius"] = 2.6    # 光源の玉を消して、霧全体を染める
    s["volumetricFog"].update(density=0.0115, albedo=[0.72, 0.80, 1.0], ambient=[0.010, 0.014, 0.024], anisotropy=0.45, heightFalloff=0.05, distance=60.0, sunIntensity=2.2)
    s["settingsV2"]["volumetricFog"]["spatialFilter"] = True      # 影の境目の階段と縞をならす
    s["settingsV2"]["volumetricFog"]["sliceCount"] = 64; s["contactShadow"]["enabled"] = False     # 見分けが付かない所を軽くする
    s["volumetricFog"]["temporal"] = False   # 時間再投影は、カメラが動くと強い光が尾を引く
    if "--nomb" in sys.argv: s["postProcess"]["motionBlurOn"] = False
    # 絵が変わらないことを静止画で確かめて軽くした分（1 コマ 2.0〜2.7ms）: 反射は半分の解像度、画面内の反射は RT 反射と二重なので切る、間接光の更新は 1 コマ 0.5ms まで
    s["raytracing"]["reflectionHalfRes"] = True; s["ssr"]["enabled"] = False; s["raytracing"]["ddgi"]["budgetMs"] = 0.5
    s["taa"].update(upscaler="dlss", dlssQuality="quality")      # 品質は文字列で書く（数は読まれず、黙って quality になる）
    from PIL import Image, ImageEnhance
    for src, (br, sat) in TINT.items():
        out = A / "tex" / f"{src}.jpg"; key = A / "tex" / f"{src}.txt"
        if not out.exists() or not key.exists() or key.read_text() != f"{br} {sat}":
            out.parent.mkdir(exist_ok=True)
            ImageEnhance.Brightness(ImageEnhance.Color(Image.open(A / f"ph/{src}/diff.jpg").convert("RGB")).enhance(sat)).enhance(br).save(out, quality=94); key.write_text(f"{br} {sat}")
    dxm = {}
    for n, (src, r, m, extra) in MATS.items():
        dump(A / "materials" / f"{n}.dxmat", {"version": 1, "name": n, "albedo": f"tex/{src}.jpg", "normal": f"ph/{src}/nor.jpg", "metalRoughness": f"ph/{src}/arm.jpg", "metallic": m, "roughness": r, "uvTiling": [1.0, 1.0], "aoStrength": 1.0, **extra})
        dxm[n] = f"materials/{n}.dxmat"
    for n, (r, m, c, e) in PLAIN.items():
        d = {"version": 1, "name": n, "albedo": f"tex/p_{n}.png", "metallic": m, "roughness": r, "uvTiling": [1.0, 1.0]}
        if e: d.update(emissiveIntensity=e, emissiveColor=[1.0, 0.30, 0.06])
        dump(A / "materials" / f"{n}.dxmat", d); dxm[n] = f"materials/{n}.dxmat"
    ents = [
        {"name": "Grid", "gridPlane": {"size": 10}, "primitive": "plane", "primitiveSize": 10, "transform": {"position": [0, -80, 0]}},
        ent("Moon", (0, 20, 0), directionalLight={"ambient": 0.012, "color": [0.55, 0.72, 1.0], "direction": [0.30, -0.80, -0.52], "intensity": 0.8}, sunDisk={"angularDiameterDeg": 0.53, "linkPenumbra": True}),
        model("Floor", "set/floor.glb", materialRemap=dxm, castShadows=False),
        {**ent("Water", (0, WATER, 14.5), (0, 0, 0), (1, 1, 1)), "primitive": "plane", "primitiveSize": 50, "color": [0.012, 0.013, 0.014], "material": {"metallic": 0.0, "roughness": 0.045}, "castShadows": False},
        model("Hall", "set/hall.glb", materialRemap=dxm), model("Props", "set/props.glb", materialRemap=dxm), model("Gun", "set/gun.glb", MZ, GUN["yaw"], pitch=GUN["pitch"], materialRemap=dxm), model("GunMount", "set/gun_mount.glb", MZ, GUN["yaw"], materialRemap=dxm),
        ent("CupolaGlow", (-3.0, 1.9, 30.9), pointLight={"color": [1.0, 0.32, 0.08], "intensity": 6.0, "range": 9.0, "castShadows": False}),
        # 天窓からの月の筋（影つきのスポット 2 本。太陽の影と同じ向き）
        ent("BeamA", (-3.4, 16.0, 22.0), spotLight={"color": [0.55, 0.72, 1.0], "intensity": 150, "range": 34, "direction": [0.30, -0.80, -0.52], "innerConeDeg": 9, "outerConeDeg": 15, "castShadows": True}),
        ent("BeamB", (-2.6, 16.0, 30.0), spotLight={"color": [0.55, 0.72, 1.0], "intensity": 130, "range": 34, "direction": [0.30, -0.80, -0.52], "innerConeDeg": 7, "outerConeDeg": 13, "castShadows": True}),
        ent("Director", luaScript={"scriptPath": f"components/Director_{NAME}.lua", "enabled": True}),
    ]
    P = lambda n: f"ph/{n}/{n}.gltf"
    ents += [
        model("Crane", P("overhead_crane"), (0, 9.05, 22.5), scale=0.98),
        model("Compressor", P("old_military_compressor"), (8.3, 0, 12.0), 140), model("Rack", P("worn_metal_rack"), (9.2, 0, 5.2), 90), model("Rack2", P("worn_metal_rack"), (9.2, 0, 6.3), 93),
        model("UBox", P("utility_box_02"), (-9.7, 0, 5.0), 90, 1.2), model("Truck", P("hand_truck"), (-7.4, 0, 11.4), 60), model("Bins", P("metal_trash_can"), (7.6, 0, 20.4), 30),
        model("Drum1", P("barrel_stove"), (-5.6, 0, 5.2), 20), model("Drum2", P("barrel_03"), (-6.3, 0, 5.0), 80), model("Drum3", P("barrel_stove"), (-5.2, 0.3, 4.3), 40, pitch=90),
        model("Drum4", P("barrel_stove"), (5.6, 0, 15.2), 70), model("Drum5", P("barrel_03"), (5.1, 0, 16.0), 10), model("Drum6", P("barrel_03"), (5.8, 0, 16.3), 200),
        model("Barrier1", P("concrete_road_barrier_02"), (4.4, 0, 21.5), 62, 1.1), model("Barrier2", P("concrete_road_barrier_02"), (-4.9, 0, 22.6), -70, 1.1),
        model("Rim1", P("rusted_wheel_rim_01"), (4.0, 0.06, 7.7), 0, pitch=88), model("Rim2", P("rusted_wheel_rim_01"), (4.15, 0.2, 8.0), 30, pitch=20),
    ]
    for k, (_, h) in enumerate(HEAT[:-1]):         # 光線の標的。出し入れは Director.lua の STAGE
        for n, src, x, z, yaw, sc in TARGETS:
            ents.append(model(f"Target_{n}{k}", P(src).replace(".gltf", f"_{n}.gltf") if h else P(src), (E[0] + x, -30, E[2] + z), yaw, sc, **({"material": {"emissiveColor": [1.0, 1.0, 1.0], "emissiveIntensity": h}} if h else {})))
    for i, z in enumerate((3, 9, 15, 21)):
        ents.append(model(f"Lamp{i}", P("hanging_industrial_lamp"), ((-1) ** i * 3.0, 9.9, z), i * 40, 1.5))
    for i, sh in enumerate(SHOTS):
        k = camera_keys(sh)[0]
        ents.append(ent(f"Cam{i:02d}", [round(x, 3) for x in k[1]], [round(x, 3) for x in k[2]], camera={"fovDegrees": round(k[3], 2), "isActive": i == 0, "nearClip": 0.05, "farClip": 300}))
    s["entities"] = ents
    return s


def lua_value(v):
    if isinstance(v, bool): return "true" if v else "false"
    if isinstance(v, (int, float)): return repr(round(v, 4))
    if isinstance(v, str): return json.dumps(v)
    if isinstance(v, dict): return "{" + ", ".join(f"{k}={lua_value(x)}" for k, x in v.items()) + "}"
    return "{" + ", ".join(lua_value(x) for x in v) + "}"


def main():
    if "--set" in sys.argv or not (A / "set/hall.glb").exists():
        import hall
        hall.build(A / "set")
    if "--set" in sys.argv or not (A / "set/gun.glb").exists():
        import hall
        hall.build_gun(A / "set", MZ[1], GUN["pitch"])
    for name, src, *at in TARGETS:
        hot_model(name, src, *at)
    for name, (src, light) in FILM_FX.items():
        fx(name, src, light)
    for n, (r, m, c, e) in PLAIN.items():
        png(A / "tex" / f"p_{n}.png", c)
    dump(A / f"scenes/{NAME}.json", scene(), separators=(",", ":"))
    dump(A / f"sequences/{NAME}.dxseq", sequence(), separators=(",", ":"))
    d = (HERE / "Director.lua").read_text(encoding="utf-8")
    d = d.replace("--[[CUES]]", "{\n" + "".join(f"  {lua_value(c)},\n" for c in sorted(CUES, key=lambda c: c["t"])) + "}").replace("--[[WARM]]", lua_value([f"fx/{n}.uvfx" for n in [*FILM_FX, *WARM_MORE]])).replace("--[[PRELOAD]]", lua_value(PRELOAD)).replace("--[[STAGE]]", lua_value([[f"Target_{n}{k}", HEAT[k][0], HEAT[k + 1][0]] for k in range(len(HEAT) - 1) for n in ("tank", "drum", "drum2")] + [list(q) for q in PROPS])).replace("--[[NAME]]", lua_value(NAME)).replace("--[[NEXT]]", lua_value(NEXT)).replace("--[[WARM_SEC]]", lua_value(WARM_SEC)).replace("--[[CAM]]", lua_value([round(x, 3) for x in SHOTS[0]["p0"]]))
    for sub in ("assets/components",):
        (HERE / sub).mkdir(parents=True, exist_ok=True); (HERE / "scripts").mkdir(exist_ok=True); (HERE / sub / f"Director_{NAME}.lua").write_text(d, encoding="utf-8", newline="\n")
    if "--hitch" in sys.argv:
        q = A / f"components/Director_{NAME}.lua"
        q.write_text(q.read_text(encoding="utf-8").replace("  last = t\n", "  if dt > 0.0205 then log(string.format('HITCH t=%.2f dt=%.1fms', t, dt * 1000)) end\n  if t < 3 then log(string.format('FILMTIME %s %.4f', NAME, t)) end\n  if math.floor(t * 2) ~= math.floor((last or -9) * 2) then log(string.format('FILMSEC %s %.3f', NAME, t)) end\n  last = t\n")
                     .replace("  input:setMouseCapture(true)\n", "  input:setMouseCapture(true)\n  log('BLACK start')\n").replace("  if fx.preload then", "  log('BLACK sequences')\n  if fx.preload then")
                     .replace("  if #warm < #WARM then\n", "  if dt > 0.05 and not self.started then log(string.format('BLACK stall %.0fms', dt * 1000)) end\n  if #warm == 0 then log('BLACK ready') end\n  if #warm < #WARM then\n")
                     .replace("    self.started = true\n", "    self.started = true\n    log('BLACK go')\n"), encoding="utf-8", newline="\n")
    dump(HERE / "vfx_film.dx12proj", {"assetsDir": "assets", "defaultScene": "scenes/dawn.json", "lastOpenedScene": "scenes/dawn.json", "name": "vfx_film", "scriptsDir": "scripts", "version": "0.1.0"})
    dump(HERE / "settings.json", {"quality_auto": 0.0, "quality_preset": 3.0, "vg_auto": 0.0})
    print("OK")


if __name__ == "__main__":
    main()
