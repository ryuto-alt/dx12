"""VFX 見本プロジェクトを作り直す: python -I tools/showcase/vfx_gallery/gen.py（要 Pillow。Windows の BIZ UDゴシックで名札を描く）

assets/engine/vfx2/presets の .uvfx は書き換えない。1 回で終わるものは「loop + 間」に直した写しを assets/gallery/ に作る
（loop のエフェクトは Play を押さなくても、duration ごとにレイヤー・光・バーストを出し直す）。
出し続けるものは engine/vfx2/presets/ を直接指す。プリセットが変わったらこれを流し直すだけでよい。
場面の設定（画質・大気・露出）は base_*.json = 「新規シーン」を v3.9.0 のエンジンで保存したもの（night は夜のプリセットを当てた後）。
"""
import json, math, random
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont, ImageFilter

HERE = Path(__file__).resolve().parent
PRESETS = HERE.parents[2] / "assets/engine/vfx2/presets"
A = HERE / "assets"
LABEL = {
    "p_slash_arcane": "青い斬撃", "p_slash_crimson": "赤い三連斬り", "p_shield_hex": "六角シールド", "p_portal": "渦の門",
    "p_beam_arcane": "魔法の光線", "p_lightning_chain": "連なる稲妻", "p_summon_circle": "召喚の魔法陣", "p_ice_nova": "氷のとげ",
    "p_explosion": "爆発", "p_muzzle_flash": "銃口の炎", "p_impact_dirt": "着弾の土煙", "p_fire_wall": "燃える壁",
    "p_smoke_plume": "発煙筒", "p_molten_sparks": "溶けた金属",
}
# 1 回で終わるものの、次に出し直すまでの間（秒）
GAP = {"p_slash_arcane": 1.1, "p_slash_crimson": 1.2, "p_shield_hex": 0.6, "p_beam_arcane": 1.1, "p_lightning_chain": 1.2,
       "p_summon_circle": 0.8, "p_ice_nova": 0.8, "p_explosion": 1.2, "p_muzzle_flash": 0.5, "p_impact_dirt": 0.9}


def write_json(p, d):
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_text(json.dumps(d, ensure_ascii=False, indent=1) + "\n", encoding="utf-8", newline="\n")


def looped(name):
    fx = json.loads((PRESETS / f"{name}.uvfx").read_text(encoding="utf-8"))
    d = fx["duration"]
    if fx.get("loop", True):
        return f"engine/vfx2/presets/{name}.uvfx"
    for part in fx.get("layers", []) + fx.get("lights", []):   # loop では duration 0 = 出し続ける、になるので長さを書く
        rest = round(d - part.get("start", 0), 4)
        part["duration"] = min(part.get("duration") or rest, rest)
    for em in fx.get("emitters", []):   # loop では rate が止まらないので、0.1 秒ごとのバーストに直す
        s = em.get("spawn", {})
        rate, t = s.get("rate", 0), s.get("startDelay", 0)
        if rate:
            owed = 0.0
            while t < d - 0.05:
                owed += rate * 0.1
                n, owed = int(owed), owed % 1
                if n:
                    s.setdefault("bursts", []).append({"t": round(t, 3), "count": n})
                t += 0.1
            s["rate"], s["startDelay"] = 0, 0
            s["bursts"].sort(key=lambda b: b["t"])
    fx.pop("budget", None)   # エンジンは読まない（未知のキーの警告が出る）
    fx["loop"], fx["duration"] = True, round(d + GAP[name], 3)
    write_json(A / "gallery" / f"{name}.uvfx", fx)
    return f"gallery/{name}.uvfx"


def label_png(name):
    img = Image.new("RGBA", (640, 144), (0, 0, 0, 0))
    dr = ImageDraw.Draw(img)
    f = ImageFont.truetype("C:/Windows/Fonts/BIZ-UDGothicB.ttc", 92)
    w = dr.textlength(LABEL[name], font=f)
    dr.rounded_rectangle((320 - w / 2 - 24, 6, 320 + w / 2 + 24, 138), 14, fill=(10, 12, 16, 225))
    dr.text((320, 72), LABEL[name], font=f, fill=(255, 255, 255, 255), anchor="mm")
    p = A / "gallery/labels" / f"{name}.png"
    p.parent.mkdir(parents=True, exist_ok=True)
    img.save(p)


def paving():
    """石畳（1 枚 = 4 m、1 マス 1 m）。色と凹凸。"""
    rnd, n = random.Random(7), 1024
    col, h = Image.new("RGB", (n, n), (52, 51, 49)), Image.new("L", (n, n), 40)
    dc, dh = ImageDraw.Draw(col), ImageDraw.Draw(h)
    c = n // 4
    for y in range(4):
        for x in range(4):
            v = rnd.randint(104, 132)
            box = (x * c + 5, y * c + 5, x * c + c - 6, y * c + c - 6)
            dc.rounded_rectangle(box, 9, fill=(v, v - 1, v - 5))
            dh.rounded_rectangle(box, 9, fill=rnd.randint(150, 165))
    noise = Image.effect_noise((n, n), 34).filter(ImageFilter.GaussianBlur(1.2))
    col = Image.blend(col, Image.merge("RGB", (noise,) * 3), 0.22)
    h = Image.blend(h.filter(ImageFilter.GaussianBlur(2)), noise, 0.10)
    d = h.load()
    nm = Image.new("RGB", (n, n))
    px = nm.load()
    for y in range(n):
        for x in range(n):
            dx = (d[(x + 1) % n, y] - d[x - 1, y]) / 60
            dy = (d[x, (y + 1) % n] - d[x, y - 1]) / 60
            s = (dx * dx + dy * dy + 1) ** -0.5
            px[x, y] = (int(127.5 - 127 * dx * s), int(127.5 - 127 * dy * s), int(127.5 + 127 * s))
    (A / "gallery").mkdir(parents=True, exist_ok=True)
    col.save(A / "gallery/paving.png")
    nm.save(A / "gallery/paving_n.png")


def tf(p, r=(0, 0, 0), s=(1, 1, 1)):
    return {"position": list(p), "rotation": list(r), "scale": list(s)}


def box(name, p, s, color=(0.30, 0.29, 0.28), rough=0.8, metal=0, r=(0, 0, 0), **kw):
    return {"name": name, "primitive": "box", "color": list(color), "material": {"metallic": metal, "roughness": rough}, "transform": tf(p, r, s), **kw}


def tube(name, front, yaw, radius, length, color=(0.09, 0.09, 0.095), pitch=0):
    """筒（銃身・缶・るつぼ）。front は前の端の中心、筒は後ろへ伸びる。箱 6 本を 30 度ずつ回して丸く見せる（vfx_preset_sheet.mjs の --tube と同じ）。"""
    p, w = math.radians(pitch), math.radians(yaw)
    f = (math.sin(w) * math.cos(p), -math.sin(p), math.cos(w) * math.cos(p))
    s = (2 * radius * math.cos(math.pi / 12), 2 * radius * math.sin(math.pi / 12), length)
    return [box(f"{name}{k}", [round(front[i] - f[i] * length / 2, 4) for i in range(3)], s, color, 0.42, 0.6, (pitch, yaw, k * 30)) for k in range(6)]


def lamp(name, x, z, intensity):
    return [box(f"{name}Pillar", (x, 1.7, z), (0.5, 3.4, 0.5)), box(f"{name}Base", (x, 0.2, z), (0.95, 0.4, 0.95)),
            box(f"{name}Lamp", (x, 3.62, z), (0.34, 0.44, 0.34), (1.0, 0.72, 0.4), material_emissive=1),
            {"name": f"{name}Light", "pointLight": {"color": [1.0, 0.66, 0.36], "intensity": intensity, "range": 9.0, "castShadows": False},
             "transform": tf((x, 3.62, z))}]


def effect(name, p, yaw=0, scale=1.0, seed=1, tag=None, tag_size=1.0):
    """tag = 名札の位置（エフェクトからのずれ）。名札は常にカメラを向く。"""
    off = tag or (0, 0.42, -2.5)
    return [
        {"name": LABEL[name], "vfx": {"asset": looped(name), "seed": seed, "lights": True}, "transform": tf(p, (0, yaw, 0), (scale,) * 3)},
        {"name": f"名札 {LABEL[name]}", "sprite2d": {"texturePath": f"gallery/labels/{name}.png", "size": [3.2 * tag_size, 0.72 * tag_size],
         "billboard": True, "worldSpace": True, "layer": 10}, "transform": tf((p[0] + off[0], off[1] * tag_size, p[2] + off[2]))},
    ]


def camera(p, pitch):
    return {"name": "MainCamera", "camera": {"fovDegrees": 45.0, "isActive": True, "nearClip": 0.1, "farClip": 1000.0}, "transform": tf(p, (pitch, 0, 0)),
            "luaScript": {"scriptPath": "components/GalleryWalk.lua", "enabled": True}}


def floor(size, color, rough):
    return {"name": "Floor", "primitive": "plane", "primitiveSize": size, "color": list(color), "material": {"metallic": 0, "roughness": rough},
            "materialTextureOverrides": [{"albedo": "gallery/paving.png", "normal": "gallery/paving_n.png"}],
            "uvTiling": {"u": 0.25, "v": 0.25}, "transform": tf((0, 0, 0))}


# エディタは、開いたときの視点がシーンのカメラによらずいつもここ（Application.cpp の LookAt）。
# 並びは「カメラが (0, 9.6, CAM_Z) から +Z を見る」座標で書き、この視点に合わせて丸ごと回して置く。
EYE, CAM_Z = (-14.7, 9.6, -9.0), -12.5
YAW = math.degrees(math.atan2(14.7, 9.0))
PITCH = math.degrees(math.atan2(9.6, math.hypot(14.7, 9.0)))


def scene(name, ents, tweak):
    base = json.loads((HERE / f"base_{name}.json").read_text(encoding="utf-8"))
    sun = [e for e in base["entities"] if "directionalLight" in e]
    c, s = math.cos(math.radians(YAW)), math.sin(math.radians(YAW))
    for e in ents:
        if e.pop("material_emissive", 0):
            e["material"] = {"metallic": 0, "roughness": 0.6, "emissiveColor": e["color"], "emissiveIntensity": 6.0}
        t = e["transform"]
        x, y, z = t["position"]
        z -= CAM_Z
        t["position"] = [round(EYE[0] + c * x + s * z, 4), y, round(EYE[2] - s * x + c * z, 4)]
        t["rotation"] = [t["rotation"][0], round(t["rotation"][1] + YAW, 4), t["rotation"][2]]
    # 並び: 名札（目のアイコン 1 回で全部消える）→ エフェクト → 背景 → 太陽とカメラ。親は配列の番号で指す
    tags, fx = [e for e in ents if e["name"].startswith("名札 ")], [e for e in ents if "vfx" in e]
    cam = [e for e in ents if "camera" in e]
    # エディタの床の格子は、グリッドの板を床の下へ沈めて見えなくする（無いと読み込み時に y = 0 へ足される）
    props = [e for e in ents if e not in tags + fx + cam] + [{"name": "Grid", "gridPlane": {"size": 20000.0}, "transform": tf((0, -50, 0))}]
    out = []
    for title, group in (("名札", tags), (None, fx), ("背景", props), (None, sun + cam)):
        if title:
            out.append({"name": title, "folder": {}, "transform": tf((0, 0, 0))})
            parent = len(out) - 1
            group = [{**e, "parent": parent} for e in group]
        out += group
    for i, e in enumerate(out):
        e["siblingOrder"] = i + 1
    base["entities"] = out
    for k, v in tweak.items():
        base[k].update(v)
    write_json(A / "scenes" / f"{name}.json", base)


def night():
    e = [floor(160, (0.80, 0.82, 0.86), 0.42), box("BackWall", (0, 1.6, 24), (50, 3.2, 0.8)), box("BackWallTop", (0, 3.3, 24), (50.6, 0.25, 1.2))]
    for i, (x, z) in enumerate([(-21, 21.5), (-1.5, 21.5), (8, 21.5), (21, 21.5), (-15.5, 2), (15.5, 2)]):
        e += lamp(f"Lamp{i + 1}", x, z, 3.0)
    # 前の列（手元で見る小さい技）
    e += effect("p_slash_arcane", (-8.2, 1.1, 0))
    e += effect("p_slash_crimson", (-4.3, 1.1, 0))
    e += effect("p_shield_hex", (0, 1.15, 0))
    e += effect("p_muzzle_flash", (4.3, 1.15, 0), yaw=90, scale=2.4)
    e += tube("GunBarrel", (4.3, 1.15, 0), 90, 0.085, 1.3) + [box("GunStand", (3.3, 0.52, 0), (0.22, 1.04, 0.22))]
    e += effect("p_impact_dirt", (8.3, 0, 0))
    # 中の列
    e += effect("p_ice_nova", (-11.0, 0, 7), tag=(0, 0.42, -4.2), tag_size=1.1)
    e += effect("p_portal", (-5.0, 0, 7), tag=(0.3, 0.42, -1.9), tag_size=1.2)
    e += effect("p_summon_circle", (0, 0, 6.5), tag=(3.5, 0.42, -3.3))
    e += effect("p_molten_sparks", (5.8, 0, 6.5), tag=(1.7, 0.42, -1.7), tag_size=1.1)
    iron = ((0.12, 0.11, 0.11), 0.55, 0.7)
    e += tube("Ladle", (5.8, 2.84, 6.5), 0, 0.42, 0.75, pitch=90) + [box("LadleArm", (5.8, 3.3, 7.4), (0.2, 0.2, 1.6), *iron), box("LadlePost", (5.8, 1.7, 8.2), (0.3, 3.4, 0.3), *iron)]
    x, z = 11.8, 5.6
    e += effect("p_lightning_chain", (x, 1.2, z), tag=(-0.6, 0.42, -1.1), tag_size=1.2)
    e += [box("Rod0", (x, 0.5, z), (0.16, 1.0, 0.16)), box("Rod1", (x - 2.2, 0.7, z + 2.6), (0.3, 1.4, 0.3)), box("Rod2", (x + 2.2, 0.58, z + 4.6), (0.3, 1.16, 0.3))]
    # 奥の列（大きい技）
    e += effect("p_beam_arcane", (-18.5, 1.3, 16.5), yaw=90, tag=(6, 0.42, -1.6), tag_size=1.5)
    e += [box("BeamTarget", (-6.1, 1.4, 16.5), (0.7, 2.8, 2.2)), box("BeamStand", (-18.9, 0.5, 16.5), (0.5, 1.0, 0.5))]
    e += effect("p_explosion", (3.4, 0, 16.5), tag=(0, 0.42, -4.0), tag_size=1.5)
    e += effect("p_fire_wall", (11.4, 0, 17), tag=(0.5, 0.42, -3.4), tag_size=1.5)
    e += effect("p_smoke_plume", (17.6, 0, 16.5), tag=(0.6, 0.42, -2.6), tag_size=1.5) + tube("FlareCan", (17.6, 0.17, 16.5), 0, 0.105, 0.17, (0.45, 0.06, 0.05), -90)
    e.append(camera((0, 9.6, CAM_Z), PITCH))
    # 夜のプリセットは技の間が真っ暗になるので、月と環境光を少し上げる。霧は新規シーンと同じ OFF（光の玉が宙に出るのを避ける）
    # evComp はエディタの画面（ポスト後）で夜に見える値。下げた分、名札の白が沈むので色で戻す
    for t in e:
        if "sprite2d" in t:
            t["sprite2d"]["color"] = [3.0, 3.0, 3.0, 1.0]
    scene("night", e, {"volumetricFog": {"enabled": False}, "skybox": {"iblIntensity": 0.5}, "atmosphere": {"moonIlluminance": 20000.0}, "postProcess": {"evComp": -2.6}})


def day():
    stone = (0.62, 0.58, 0.52)
    e = [floor(160, (0.95, 0.92, 0.86), 0.8), box("BackWall", (0, 1.4, 14), (40, 2.8, 0.8), stone), box("BackWallTop", (0, 2.9, 14), (40.6, 0.25, 1.2), stone)]
    e += [box("Crate1", (-13, 0.6, 10), (1.2, 1.2, 1.2), (0.45, 0.32, 0.2), r=(0, 20, 0)), box("Crate2", (-11.6, 0.45, 10.8), (0.9, 0.9, 0.9), (0.42, 0.3, 0.19), r=(0, -12, 0)),
          box("Block", (13.5, 0.5, 10.4), (2.6, 1.0, 0.9), (0.6, 0.58, 0.55), r=(0, 14, 0))]
    e += effect("p_explosion", (-8.2, 0, 3), tag=(0, 0.42, -3.2), tag_size=1.1)
    e += effect("p_impact_dirt", (-2.7, 0, 3), tag=(0, 0.42, -3.2), tag_size=1.1)
    e += effect("p_smoke_plume", (2.2, 0, 3), tag=(0.3, 0.42, -3.2), tag_size=1.1) + tube("FlareCan", (2.2, 0.17, 3), 0, 0.105, 0.17, (0.45, 0.06, 0.05), -90)
    e += effect("p_fire_wall", (8.6, 0, 3), tag=(0, 0.42, -3.2), tag_size=1.1)
    e.append(camera((0, 9.6, CAM_Z), PITCH))
    scene("day", e, {})


if __name__ == "__main__":
    for n in LABEL:
        label_png(n)
    paving()
    night()
    day()
    print("ok")
