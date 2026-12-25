"""Poly Haven（https://polyhaven.com 、全部 CC0）の素材を assets/ph/ へ取ってくる: python -I tools/showcase/vfx_film/fetch.py
取った物はコミットしない。名前・URL・ライセンスの一覧を ASSETS.md に書く。もう有る物は取り直さない（MD5 を確かめる）。"""
import hashlib, json, urllib.request
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
OUT = HERE / "assets/ph"
UA = {"User-Agent": "asset-fetch/1.0"}
TEX = {   # 名前: 解像度
    "concrete_floor_damaged_01": "2k", "rusty_metal_04": "2k", "rust_coarse_01": "2k", "factory_brick": "2k", "rusty_corrugated_iron": "2k",
    "metal_plate": "2k", "concrete_debris": "2k", "concrete_wall_006": "2k",
}
MODEL = {
    "overhead_crane": "2k", "modular_industrial_pipes_01": "2k", "barrel_stove": "2k", "barrel_03": "1k", "concrete_road_barrier_02": "2k",
    "rusted_wheel_rim_01": "1k", "old_military_compressor": "1k", "worn_metal_rack": "1k", "hanging_industrial_lamp": "1k", "utility_box_02": "1k",
    "hand_truck": "1k", "metal_trash_can": "1k", "small_lpg_tank": "1k", "power_box_01": "1k", "modular_fire_escape": "1k",
    "bolt_action_rifle_7_62": "2k", "covered_car": "2k", "stick_grenade": "1k", "wooden_crate_02": "2k",
}


def get(url):
    with urllib.request.urlopen(urllib.request.Request(url, headers=UA), timeout=120) as r:
        return r.read()


def save(job):
    url, md5, dst = job
    if not url.startswith("https://dl.polyhaven.org/"):
        raise SystemExit(f"思っていない配布元: {url}")
    if dst.exists() and hashlib.md5(dst.read_bytes()).hexdigest() == md5:
        return 0
    data = get(url)
    if hashlib.md5(data).hexdigest() != md5:
        raise SystemExit(f"MD5 が違う: {url}")
    dst.parent.mkdir(parents=True, exist_ok=True)
    dst.write_bytes(data)
    return len(data)


jobs, rows = [], []
for name, res in TEX.items():
    f = json.loads(get(f"https://api.polyhaven.com/files/{name}"))
    for key, short in (("Diffuse", "diff"), ("nor_gl", "nor"), ("arm", "arm")):
        e = f[key][res]["jpg"]
        jobs.append((e["url"], e["md5"], OUT / name / f"{short}.jpg"))
    rows.append((name, "テクスチャ", res))
for name, res in MODEL.items():
    e = json.loads(get(f"https://api.polyhaven.com/files/{name}"))["gltf"][res]["gltf"]
    base = (OUT / name).resolve()
    jobs.append((e["url"], e["md5"], base / f"{name}.gltf"))
    for rel, inc in e["include"].items():
        dst = (base / rel).resolve()
        if base not in dst.parents:
            raise SystemExit(f"フォルダーの外を指している: {rel}")
        jobs.append((inc["url"], inc["md5"], dst))
    rows.append((name, "モデル", res))
with ThreadPoolExecutor(6) as ex:
    n = sum(ex.map(save, jobs))
md = ["# 映像で使う外の素材（全部 Poly Haven、CC0 1.0）", "", "`fetch.py` が取ってくる。リポジトリには入れない。", "", "| 名前 | 種類 | 解像度 | URL | ライセンス |", "|---|---|---|---|---|"]
md += [f"| {a} | {b} | {c} | https://polyhaven.com/a/{a} | CC0 1.0 |" for a, b, c in rows]
(HERE / "ASSETS.md").write_text("\n".join(md) + "\n", encoding="utf-8", newline="\n")
print(f"{len(jobs)} ファイル、新しく {n / 1e6:.0f} MB")
