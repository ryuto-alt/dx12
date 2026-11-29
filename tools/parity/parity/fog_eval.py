"""体積光(フォグ)の検証ハーネス(W2-NB-C3)。C7(フォグ V2)・C8(FogVolume)の受け入れの物差しを 1 コマンドで JSON にする。

  pwsh -NoProfile -File tools\\parity\\fog_eval.ps1 --snapshot lane-c/<sha>          # 全シーン(NB はスナップショットから起動する。K28)
  pwsh -NoProfile -File tools\\parity\\fog_eval.ps1 --build-dir <build\\release のあるフォルダ>   # ビルドするレーン用
  pwsh -NoProfile -File tools\\parity\\fog_eval.ps1 --offline                         # エンジン無し(位相関数の積分・閉形式の自己検査だけ)
  pwsh -NoProfile -File tools\\parity\\fog_eval.ps1 --from-dir .dx12\\parity\\fog\\<日時>   # 撮影済みから指標だけ再計算
  pwsh -NoProfile -File tools\\parity\\fog_eval.ps1 --compare a\\fog_eval.json b\\fog_eval.json   # 2 回の差が決定論の範囲か

検査(シーンは scenes/lighting/fog/*.json。gen/fog_scenes.py が書く):
  phase(エンジン不要)   HG と HG+Draine(水滴径 5〜50µm)の全球の積分が 1 ± 1e-3(C7)
  FOG-BOX               均質な箱 + 平行光の単一散乱の閉形式と 5%(C7)、環境散乱、箱の透過率 3%(C8)
  FOG-SPOT              速く動くスポットの残像: version=2 の残像の画素が version=1 比で 50% 以上減る(C7)
  FOG-CLOUD             雲 + フォグの合成順: 雲の芯の画素にも手前のフォグが掛かる(C7 の composeOrderV2)
  LS-E-FV               LS-E を FogVolume で組み直した版: 光芒と影のコントラスト比 ±10%、箱の透過率 3%(C8。FogVolume が入るまで pending)
散乱光の取り出し: 画像 = シーン × T + 散乱 なので、散乱 = (フォグあり) − T_計測 × (フォグなし)。T_計測 = 散乱 0 の吸収だけの撮影 / フォグなし。
  エンジンの透過率の誤差が散乱の検査に混ざらない(透過率は別に測る)。
判定: judge が "record" の version は数値を記録するだけ(version=1 は C7 の前の値)。"judge" は合否。エンジンが version=2 を受けなければ pending。
撮り方: DLSS OFF・TAA OFF・決定論モード・フォグのテンポラル OFF(残像の検査だけ ON)。エンジンは engine_instance.ps1 で背景起動(窓は出ない・マウスに触らない)。
出力: <repo>/.dx12/parity/fog/<日時>/(git 管理外)の fog_eval.json / summary.txt / 撮影した PFM。
"""
from __future__ import annotations

import argparse
import datetime as dt
import hashlib
import json
import sys
import time
from pathlib import Path

import numpy as np

from . import analytic as A
from . import gi_eval as GE
from . import gi_scene as GS
from . import lighting_eval as LE
from . import paths
from .engine import EngineClient, EngineError, PwshLauncher, wait_ping
from .imgio import load_image

SCENES_DIR = paths.TOOL_DIR / "scenes" / "lighting" / "fog"
DEFAULT_PORT = 8858
DEFAULT_NAME = "fogeval"
SCHEMA = 1
FOV_V = 45.0

# C7 / C8 の受け入れ(EXEC_W2)。シーン JSON の tolerance が正で、ここは位相関数の積分だけ(シーンを持たない)。
PHASE_TOL = 1e-3
PHASE_DROPLETS_UM = [5.0, 10.0, 20.0, 35.0, 50.0]
PHASE_HG_G = [0.0, 0.3, 0.6, 0.8, 0.95]

# set_volumetric_fog の V2 の欄(C1 が VolumetricFogSettings に足した)。エンジンが受けるか、読み戻して確かめる。
V2_KEYS = ("version", "sliceCount", "ambientMode", "cloudShadow", "varianceClip", "stbnJitter", "godRaysAuto", "composeOrderV2",
           "dropletDiameterUm", "particleFogMode")


# ── シーンの読み込み ─────────────────────────────────────────────────────────

def load_scenes(dir_: Path | None = None) -> list[GS.GiScene]:
    out = []
    for s in GS.discover_scenes(dir_ or SCENES_DIR):
        if s.data.get("harness") != "fog_eval":
            continue
        validate(s)
        out.append(s)
    return out


def validate(s: GS.GiScene) -> None:
    kind = s.data.get("kind")
    if kind not in ("analytic_box", "spot_path", "compose_order"):
        raise ValueError(f"{s.id}: kind は analytic_box | spot_path | compose_order")
    if "versions" not in s.data or "fogBase" not in s.data:
        raise ValueError(f"{s.id}: versions / fogBase が要る")
    if kind == "analytic_box":
        for k in ("geometry", "checks"):
            if k not in s.data:
                raise ValueError(f"{s.id}: '{k}' が要る")
        for c in s.data["checks"]:
            for k in ("id", "kind", "fog", "tolerance", "judge"):
                if k not in c:
                    raise ValueError(f"{s.id}: checks の要素に '{k}' が無い")
            if c["kind"] not in ("inscatter", "contrast", "transmittance"):
                raise ValueError(f"{s.id}: 検査の kind が不明: {c['kind']}")
            for v, how in c["judge"].items():
                if how not in ("record", "judge"):
                    raise ValueError(f"{s.id}/{c['id']}: judge は record | judge")
                if c["kind"] != "transmittance" and v not in c.get("phase", {}):
                    raise ValueError(f"{s.id}/{c['id']}: version {v} の位相関数(phase)が無い")
    if kind == "spot_path" and "path" not in s.data:
        raise ValueError(f"{s.id}: path が要る")


# ── 幾何(エンジンを見ずに期待値を作る) ─────────────────────────────────────────

def cam_rays(cam: dict, w: int, h: int):
    return A.camera_rays(cam["position"], cam["target"], w, h, FOV_V)


def surface_of(s: GS.GiScene, eye, dirs) -> tuple[np.ndarray, np.ndarray]:
    """視線が当たる面までの距離 t[H,W] と、期待値を作れる画素のマスク。"""
    g = s.data["geometry"]["surface"]
    if g["kind"] == "plane":
        t = A.plane_hit_distance(eye, dirs, g["point"], g["normal"])
        ok = np.isfinite(t)
        hit = np.asarray(eye, dtype=np.float64)[None, None, :] + dirs * np.where(ok, t, 0.0)[..., None]
        for ax, (lo, hi) in (g.get("bounds") or {}).items():
            i = "xyz".index(ax)
            ok &= (hit[..., i] >= lo) & (hit[..., i] <= hi)
        return t, ok
    if g["kind"] == "room_box":
        return A.room_surface(eye, dirs, g["min"], g["max"], g.get("openings") or [])
    raise ValueError(f"{s.id}: surface.kind が不明: {g['kind']}")


def sun_to(s: GS.GiScene) -> np.ndarray:
    return A.toward_sun(float(s.data["sun"]["azimuth"]), float(s.data["sun"]["elevation"]))


def sun_radiance(s: GS.GiScene, fog: dict) -> np.ndarray:
    sun = s.data["sun"]
    return float(sun["intensity"]) * np.asarray(sun.get("color", [1.0, 1.0, 1.0]), dtype=np.float64) * float(fog.get("sunIntensity", 1.0))


def expected_for(s: GS.GiScene, cam: dict, check: dict, ver: str, w: int, h: int, light_extinction: bool = False) -> dict:
    """検査 1 件・カメラ 1 台・version 1 つの期待値。{ins[H,W,3], T[H,W], chord[H,W], mask[H,W], lit_frac[H,W]}。"""
    eye, dirs = cam_rays(cam, w, h)
    t_surf, ok = surface_of(s, eye, dirs)
    geom = s.data["geometry"]
    fog = check["fog"]
    prisms = None
    if check.get("useWindows"):
        prisms = A.window_prisms(geom["windows"], sun_to(s))
    ver_args = s.data["versions"].get(ver, {})
    phase = None
    if check["kind"] != "transmittance":
        phase = A.phase_by_name(check["phase"][ver], float(fog.get("anisotropy", 0.3)), float(ver_args.get("dropletDiameterUm", 20.0)))
    ins, T, chord = A.fog_single_scatter(eye, dirs, t_surf, geom["medium"], float(fog["density"]), fog.get("albedo", [1, 1, 1]), sun_to(s),
                                        sun_radiance(s, fog), phase or (lambda c: np.zeros_like(c)), fog.get("ambient", [0, 0, 0]),
                                        light_extinction=light_extinction, lit_prisms=prisms)
    a, b, l1, l2, okm, lit = A.fog_segments(eye, dirs, t_surf, geom["medium"], prisms)
    frac = np.where(okm & (b > a), (l2 - l1) / np.maximum(b - a, 1e-12), 0.0)
    return {"ins": ins, "T": T, "chord": chord, "mask": ok & (chord > 0), "lit_frac": frac}


# ── 判定 ────────────────────────────────────────────────────────────────────

def judge_stats(stats: dict, tol: dict, how: str) -> dict:
    """stats(median_rel など)を許容 tol と比べる。how = record(数値を記録するだけ)| judge(合否)。"""
    reasons = []
    if stats.get("pixels", 0) == 0:
        reasons.append("比べられる画素が無い(カメラと面・媒質の置き方を確認)")
    for k, lim in tol.items():
        v = stats.get(k)
        if v is not None and abs(v) > float(lim):
            reasons.append(f"{k} = {v:.4g} が許容 {float(lim):g} を超えた")
    if how == "record":
        status = "record"
    else:
        status = "fail" if reasons else "pass"
    return {"status": status, "reasons": reasons if how == "judge" else [], "tolerance": tol}


def lum(img: np.ndarray) -> np.ndarray:
    return img.astype(np.float64).mean(axis=-1)


def measure_T(off: np.ndarray, absorb: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
    """吸収だけの撮影 / フォグなし = 計測した透過率(輝度)。戻り値 (T[H,W], 信頼できる画素のマスク)。"""
    lo, la = lum(off), lum(absorb)
    ok = lo > max(1e-5, 1e-3 * float(lo.max()))
    with np.errstate(divide="ignore", invalid="ignore"):
        T = np.where(ok, la / np.where(ok, lo, 1.0), 0.0)
    return T, ok


def eval_analytic_check(s: GS.GiScene, cam: dict, check: dict, ver: str, d: Path, w: int, h: int) -> dict:
    """撮影済みの PFM(off / <check>_v<ver> / <check>_v<ver>_abs)と閉形式を比べる。"""
    how = check["judge"].get(ver, "record")
    f_on = d / f"{check['id']}_v{ver}.pfm"
    f_off = d / "off.pfm"
    if not f_on.exists() or not f_off.exists():
        return {"status": "skipped", "reasons": ["撮影した画像が無い"], "tolerance": check["tolerance"]}
    on, off = load_image(str(f_on), "linear").rgb, load_image(str(f_off), "linear").rgb
    h, w = off.shape[:2]                                  # 大きさは画像から(--from-dir で撮ったときの大きさを指定し直さなくてよい)
    frac_min = float(s.data.get("minExpectedFrac", 0.02))
    ex = expected_for(s, cam, check, ver, w, h)
    res: dict = {"kind": check["kind"], "title": check.get("title", check["id"])}
    if check["kind"] == "transmittance":
        T, okT = measure_T(off, on)
        stats = A.compare_ratio(ex["T"], T, ex["mask"] & okT, min_expected=1e-6)
        stats["chord_range_m"] = [float(ex["chord"][ex["mask"]].min()), float(ex["chord"][ex["mask"]].max())] if ex["mask"].any() else None
        res.update(stats)
        res.update(judge_stats(stats, check["tolerance"], how))
        return res
    f_abs = d / f"{check['id']}_v{ver}_abs.pfm"
    if not f_abs.exists():
        return {"status": "skipped", "reasons": ["吸収だけの撮影が無い"], "tolerance": check["tolerance"]}
    T, okT = measure_T(off, load_image(str(f_abs), "linear").rgb)
    ins_eng = lum(on) - T * lum(off)
    exp = lum(ex["ins"])
    mask = ex["mask"] & okT & (exp > frac_min * float(exp.max() if exp.size else 0.0))
    if check["kind"] == "inscatter":
        stats = A.compare_ratio(exp, ins_eng, mask, min_expected=1e-9)
        if s.data.get("lightExtinctionInfo"):
            ex2 = expected_for(s, cam, check, ver, w, h, light_extinction=True)
            e2 = lum(ex2["ins"])
            sel = mask & (e2 > 0)
            stats["info_lightExtinction_median_rel"] = float(np.median(np.abs(e2[sel] - exp[sel]) / exp[sel])) if sel.any() else None
        res.update(stats)
        res.update(judge_stats(stats, {k: v for k, v in check["tolerance"].items()}, how))
        return res
    # contrast: 日向の弦が多い画素と少ない画素の散乱の平均の比
    hi = mask & (ex["lit_frac"] >= float(check.get("litFractionHi", 0.9)))
    lo = mask & (ex["lit_frac"] <= float(check.get("litFractionLo", 0.02)))
    stats = {"pixels": int(min(hi.sum(), lo.sum())), "pixels_hi": int(hi.sum()), "pixels_lo": int(lo.sum())}
    if hi.any() and lo.any() and exp[lo].mean() > 0 and ins_eng[lo].mean() > 0:
        r_exp = float(exp[hi].mean() / exp[lo].mean())
        r_eng = float(ins_eng[hi].mean() / ins_eng[lo].mean())
        stats.update({"ratio_expected": r_exp, "ratio_measured": r_eng, "ratio_rel": (r_eng - r_exp) / r_exp})
    else:
        stats["pixels"] = 0
    res.update(stats)
    res.update(judge_stats(stats, check["tolerance"], how))
    return res


# ── エンジン操作 ────────────────────────────────────────────────────────────

def _same(a, b) -> bool:
    if isinstance(a, (list, tuple)) and isinstance(b, (list, tuple)):
        return len(a) == len(b) and all(_same(x, y) for x, y in zip(a, b))
    if isinstance(a, bool) or isinstance(b, bool):
        return bool(a) == bool(b)
    if isinstance(a, (int, float)) and isinstance(b, (int, float)):
        return abs(float(a) - float(b)) <= 1e-4 * max(1.0, abs(float(a)))
    return a == b


def set_fog(cli: EngineClient, args: dict) -> list[str]:
    """set_volumetric_fog を送り、読み戻して V2 の欄がエンジンに受け入れられたか確かめる。受けられなかった欄の一覧を返す。"""
    try:
        cli.call("set_volumetric_fog", args, timeout=60)
    except EngineError:
        v1 = {k: v for k, v in args.items() if k not in V2_KEYS}
        cli.call("set_volumetric_fog", v1, timeout=60)           # V1 の欄まで拒否されたら本物のエラー
        return [k for k in args if k in V2_KEYS]
    got = cli.call("get_volumetric_fog", {}, timeout=60)
    return [k for k in args if k in V2_KEYS and not _same(got.get(k), args[k])]


# C7 より前のエンジンは V2 の欄(version を含む)を持たず、動きは常に V1。version="1" はその場合 V2 の欄を 1 つも送らない
# (= 今のエンジンでそのまま動く。C7 の前に V1 の値を記録できる)。エンジンが version の欄を持つなら "version": 1 を明示して送る。
_CAPS = {"explicit_v1": False}


def fog_args(s: GS.GiScene, fog: dict, ver: str) -> dict:
    extra = dict(s.data["versions"][ver])
    if ver == "1" and _CAPS["explicit_v1"]:
        extra["version"] = 1
    return {**s.data["fogBase"], **fog, **extra}


def version_supported(cli: EngineClient, s: GS.GiScene, ver: str) -> list[str]:
    """version の欄をエンジンが受けるか。受けない欄の一覧(空 = 受ける)。V1 は常に動く(V2 の欄を持たないエンジンでも)。"""
    if ver == "1":
        _CAPS["explicit_v1"] = not set_fog(cli, {"version": 1})
        return set_fog(cli, fog_args(s, {}, ver)) and []
    return set_fog(cli, fog_args(s, {}, ver))


def fogvolume_supported(cli: EngineClient) -> bool:
    try:
        r = cli.call("describe_components", {}, timeout=60)
    except EngineError:
        return False
    return "fogvolume" in json.dumps(r).lower()


def _guid(name: str) -> str:
    return hashlib.md5(name.encode("utf-8")).hexdigest()[:16]


def fogvolume_scene(s: GS.GiScene) -> dict:
    """エンジンのシーン JSON に FogVolume の実体(Transform + fogVolume。描画物なし)を足したもの。C8 の直列化の名前('fogVolume')に合わせる。"""
    sc = GS.to_engine_scene(s)
    for fv in s.data.get("fogVolumes", []):
        sc["entities"].append({"guid": _guid(fv["name"]), "name": fv["name"], "fogVolume": dict(fv["fogVolume"]),
                               "transform": {"position": [float(x) for x in fv["at"]], "rotation": [0.0, 0.0, 0.0],
                                             "scale": [float(x) for x in fv["size"]]}})
    return sc


def write_project(scenes: list[GS.GiScene], out: Path) -> dict[str, dict]:
    rels = GS.write_project(scenes, out)
    res = {}
    for s in scenes:
        r = {"plain": rels[s.id]}
        if s.data.get("fogVolumes"):
            rel = f"scenes/{s.id}.fv.json"
            (out / "assets" / "scenes" / f"{s.id}.fv.json").write_text(json.dumps(fogvolume_scene(s), indent=1), encoding="utf-8")
            r["fv"] = rel
        res[s.id] = r
    return res


def settle(cli: EngineClient, frames: int = 4) -> None:
    cli.call("step_frames", {"frames": frames, "deterministic": True}, timeout=300)


def snap(cli: EngineClient, base: Path, size: tuple[int, int], det_settle: int) -> None:
    GE.capture_raster(cli, base, size, "det", 0, det_settle)


def capture_analytic(cli, s, rels, a, out, log, sup: dict) -> dict:
    size = (a.width, a.height)
    sun = dict(s.data["sun"])
    cli.call("set_sun", sun, timeout=60)
    LE.apply_condition(cli, "flat", s)
    cli.call("set_sun", sun, timeout=60)
    rec: dict = {"cameras": {}}
    for cam in s.cameras:
        d = out / s.id / cam["name"]
        d.mkdir(parents=True, exist_ok=True)
        cli.call("set_editor_camera", {"position": cam["position"], "target": cam["target"]}, timeout=60)
        set_fog(cli, {**s.data["fogBase"], "enabled": False})
        snap(cli, d / "off", size, a.det_settle)
        for ver in s.data["versions"]:
            if sup.get(ver):
                continue                                          # エンジンが受けない version は撮らない(pending)
            for c in s.data["checks"]:
                if ver not in c["judge"]:
                    continue
                fog = c["fog"]
                set_fog(cli, fog_args(s, fog, ver))
                snap(cli, d / f"{c['id']}_v{ver}", size, a.det_settle)
                if c["kind"] != "transmittance":
                    set_fog(cli, fog_args(s, {**fog, "ambient": [0.0, 0.0, 0.0], "sunIntensity": 0.0}, ver))
                    snap(cli, d / f"{c['id']}_v{ver}_abs", size, a.det_settle)
            log(f"  {s.id}/{cam['name']}/v{ver}: 撮影")
    return rec


def capture_spot(cli, s, a, out, log, sup: dict) -> None:
    p = s.data["path"]
    size = (a.width, a.height)
    cam = s.cameras[0]
    cli.call("set_sun", dict(s.data["sun"]), timeout=60)
    LE.apply_condition(cli, "flat", s)
    cli.call("set_sun", dict(s.data["sun"]), timeout=60)
    cli.call("set_editor_camera", {"position": cam["position"], "target": cam["target"]}, timeout=60)
    n, m = int(p["visibleFrames"]), int(p["afterFrames"])
    f0, f1 = np.asarray(p["from"], dtype=np.float64), np.asarray(p["to"], dtype=np.float64)
    for ver in s.data["versions"]:
        if sup.get(ver):
            continue
        d = out / s.id / f"path_v{ver}"
        d.mkdir(parents=True, exist_ok=True)
        cli.call("set_transform", {"name": p["entity"], "position": p["hiddenPosition"]}, timeout=60)
        set_fog(cli, fog_args(s, s.data["fog"], ver))
        cli.call("step_frames", {"frames": int(p["warmupFrames"]), "deterministic": True}, timeout=300)
        idx = 0
        for k in range(n):
            pos = f0 + (f1 - f0) * (k / max(n - 1, 1))
            cli.call("set_transform", {"name": p["entity"], "position": [float(x) for x in pos]}, timeout=60)
            settle(cli, 1)
            LE.capture_native(cli, d / f"f{idx:03d}")
            idx += 1
        cli.call("set_transform", {"name": p["entity"], "position": p["hiddenPosition"]}, timeout=60)
        for k in range(m):
            settle(cli, 1)
            LE.capture_native(cli, d / f"f{idx:03d}")
            idx += 1
        log(f"  {s.id}/v{ver}: {idx} フレーム")


def capture_clouds(cli, s, a, out, log, sup: dict) -> dict:
    size = (a.width, a.height)
    cam = s.cameras[0]
    cli.call("set_sun", dict(s.data["sun"]), timeout=60)
    LE.apply_condition(cli, "flat", s)
    cli.call("set_sun", dict(s.data["sun"]), timeout=60)
    cli.call("set_editor_camera", {"position": cam["position"], "target": cam["target"]}, timeout=60)
    d = out / s.id
    d.mkdir(parents=True, exist_ok=True)
    note: dict = {}
    try:
        for name, settings in s.data["sceneSettings"].items():
            cli.call("set_scene_settings", settings, timeout=60)
            set_fog(cli, {**s.data["fogBase"], "enabled": False})
            snap(cli, d / f"{name}_off", size, a.det_settle)
            for ver in s.data["versions"]:
                if sup.get(ver):
                    continue
                set_fog(cli, fog_args(s, s.data["fog"], ver))
                snap(cli, d / f"{name}_v{ver}", size, a.det_settle)
            log(f"  {s.id}/{name}: 撮影")
    except EngineError as e:
        note["error"] = str(e)[:300]
    return note


def _temporal_metrics():
    import importlib.util
    f = paths.REPO_ROOT / "tools" / "bench" / "temporal_metrics.py"
    spec = importlib.util.spec_from_file_location("temporal_metrics", f)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def spot_residual(files: list[Path], region, peak_index: int, bg_count: int = 4) -> dict:
    """消えたあとの残像。ghost_metrics(エネルギー)に加えて、残像として数える画素 × フレームの数(しきい値は対象のピークの 1%)。"""
    tm = _temporal_metrics()
    g = tm.ghost_metrics([str(f) for f in files], region, peak_index, bg_count)
    lin = np.stack([tm.luma(tm.read_pfm(str(f))) for f in files])
    m = tm.region_mask(lin.shape[1:], region)
    bg_n = max(1, min(bg_count, len(files) - peak_index - 1))
    bg = np.median(lin[-bg_n:][:, m], axis=0)
    thr = float(g["threshold"])
    after = lin[peak_index + 1:][:, m] - bg[None, :]
    return {"pixelFrames": int((after > thr).sum()), "threshold": thr, "meanRatio": g["meanRatio"], "halfLifeFrames": g["halfLifeFrames"],
            "peakEnergy": g["peakEnergy"], "frames": g["frames"]}


# ── 評価(撮影済みの画像から) ────────────────────────────────────────────────

def eval_scene(s: GS.GiScene, a, out: Path, avail: dict) -> dict:
    kind = s.data["kind"]
    w, h = a.width, a.height
    rec: dict = {"title": s.data["title"], "kind": kind}
    missing = [r for r in s.data.get("requires", []) if not avail.get(r, False)]
    if missing:
        rec["pending"] = {"reason": f"エンジンに {', '.join(missing)} が無い(C8 が入ったら動く)"}
        return rec
    unsupported = avail.get("unsupported", {})
    if kind == "analytic_box":
        rec["cameras"] = {}
        for cam in s.cameras:
            d = out / s.id / cam["name"]
            crec: dict = {}
            for c in s.data["checks"]:
                for ver in c["judge"]:
                    if unsupported.get(s.id, {}).get(ver):
                        crec[f"{c['id']}/v{ver}"] = {"status": "pending",
                                                    "reasons": [f"エンジンが version={ver} の欄を受けない: {unsupported[s.id][ver]}(C7 が入ったら動く)"],
                                                    "tolerance": c["tolerance"]}
                    else:
                        crec[f"{c['id']}/v{ver}"] = eval_analytic_check(s, cam, c, ver, d, w, h)
            rec["cameras"][cam["name"]] = crec
        return rec
    if kind == "spot_path":
        p = s.data["path"]
        n = int(p["visibleFrames"]) + int(p["afterFrames"])
        vers: dict = {}
        for ver in s.data["versions"]:
            d = out / s.id / f"path_v{ver}"
            files = [d / f"f{i:03d}.pfm" for i in range(n)]
            if unsupported.get(s.id, {}).get(ver):
                vers[ver] = {"status": "pending", "reasons": [f"エンジンが version={ver} の欄を受けない: {unsupported[s.id][ver]}"]}
            elif not all(f.exists() for f in files):
                vers[ver] = {"status": "skipped", "reasons": ["撮影した画像が無い"]}
            else:
                vers[ver] = spot_residual(files, p.get("region"), int(p["visibleFrames"]) - 1)
        rec["versions"] = vers
        v1, v2 = vers.get("1", {}), vers.get("2", {})
        crit = s.data["criteria"]["ghost_reduction"]
        red = None
        if "pixelFrames" in v1 and "pixelFrames" in v2 and v1["pixelFrames"] > 0:
            red = 1.0 - v2["pixelFrames"] / v1["pixelFrames"]
        rec["ghost_reduction"] = red
        if red is None:
            rec["judge"] = {"status": "pending", "reasons": ["version=1 と version=2 の両方が撮れていない"], "tolerance": {"min": crit["min"]}}
        else:
            ok = red >= float(crit["min"])
            how = crit["judge"].get("2", "judge")
            rec["judge"] = {"status": "record" if how == "record" else ("pass" if ok else "fail"),
                            "reasons": [] if ok or how == "record" else [f"残像の画素の減り {red:.3f} が {crit['min']} 未満"],
                            "tolerance": {"min": crit["min"]}}
        return rec
    # compose_order
    crit = s.data["criteria"]["cloud_fog_ratio"]
    vers = {}
    d = out / s.id
    for ver in s.data["versions"]:
        if unsupported.get(s.id, {}).get(ver):
            vers[ver] = {"status": "pending", "reasons": [f"エンジンが version={ver} の欄を受けない: {unsupported[s.id][ver]}"]}
            continue
        names = ["clouds_on_off", "clouds_off_off", f"clouds_on_v{ver}", f"clouds_off_v{ver}"]
        if not all((d / f"{n}.pfm").exists() for n in names):
            vers[ver] = {"status": "skipped", "reasons": ["撮影した画像が無い(雲の設定をエンジンが受けなかった可能性)"]}
            continue
        on_off, off_off, on_fog, off_fog = (lum(load_image(str(d / f"{n}.pfm"), "linear").rgb) for n in names)
        core = np.abs(on_off - off_off) > 0.3 * np.maximum(off_off, 1e-4)         # 雲が空より 30% 以上明るさを変える画素 = 雲の芯
        sky = ~(np.abs(on_off - off_off) > 0.02 * np.maximum(off_off, 1e-4))
        ch_cloud = float((np.abs(on_fog - on_off) / np.maximum(on_off, 1e-4))[core].mean()) if core.any() else None
        ch_sky = float((np.abs(off_fog - off_off) / np.maximum(off_off, 1e-4))[sky].mean()) if sky.any() else None
        ratio = (ch_cloud / ch_sky) if ch_cloud is not None and ch_sky and ch_sky > 1e-9 else None
        stats = {"pixels": int(core.sum()), "pixels_sky": int(sky.sum()), "change_cloud": ch_cloud, "change_sky": ch_sky, "ratio": ratio}
        how = crit["judge"].get(ver, "record")
        if ratio is None:
            vers[ver] = {**stats, "status": "skipped", "reasons": ["雲の芯か空の画素が無い(雲が出ていない)"]}
        else:
            ok = ratio >= float(crit["min"])
            vers[ver] = {**stats, "status": "record" if how == "record" else ("pass" if ok else "fail"),
                         "reasons": [] if ok or how == "record" else [f"雲の芯のフォグの効き / 空 = {ratio:.3f} が {crit['min']} 未満(手前のフォグが雲に掛かっていない)"],
                         "tolerance": {"min": crit["min"]}}
    rec["versions"] = vers
    return rec


# ── 位相関数(エンジン不要) ──────────────────────────────────────────────────

def phase_report() -> dict:
    rows = {}
    for d in PHASE_DROPLETS_UM:
        integ = A.integrate_phase_sphere(lambda c, d=d: A.hg_draine_phase(c, d))
        rows[f"hg_draine_{d:g}um"] = {"integral": integ, "err": abs(integ - 1.0), "params": A.hg_draine_params(d)}
    for g in PHASE_HG_G:
        integ = A.integrate_phase_sphere(lambda c, g=g: A.hg_phase(c, g))
        rows[f"hg_g{g:g}"] = {"integral": integ, "err": abs(integ - 1.0)}
    bad = [k for k, v in rows.items() if v["err"] > PHASE_TOL]
    return {"tolerance": PHASE_TOL, "rows": rows, "status": "fail" if bad else "pass",
            "reasons": [f"{k}: 積分 {rows[k]['integral']:.6f}" for k in bad]}


# ── スコアカード・比較 ────────────────────────────────────────────────────────

def _put(sc: dict, key: str, v) -> None:
    if isinstance(v, (int, float)) and not isinstance(v, bool) and np.isfinite(v):
        sc[key] = float(v)


def build_scorecard(result: dict) -> dict:
    sc: dict = {}
    for k, r in result["phase"]["rows"].items():
        _put(sc, f"phase/{k}/integral", r["integral"])
    for sid, s in result["scenes"].items():
        for cam, crec in (s.get("cameras") or {}).items():
            for ck, c in crec.items():
                for m in ("median_rel", "p95_rel", "mean_rel", "bias", "ratio_rel", "ratio_expected", "ratio_measured"):
                    _put(sc, f"{sid}/{cam}/{ck}/{m}", c.get(m))
        for ver, v in (s.get("versions") or {}).items():
            for m in ("pixelFrames", "meanRatio", "ratio", "change_cloud", "change_sky"):
                _put(sc, f"{sid}/v{ver}/{m}", v.get(m))
        _put(sc, f"{sid}/ghost_reduction", s.get("ghost_reduction"))
    return sc


DET_TOL = 1e-5


def compare(a_json: dict, b_json: dict) -> dict:
    sa, sb = a_json.get("scorecard", {}), b_json.get("scorecard", {})
    rows, bad = [], []
    for k in sorted(set(sa) | set(sb)):
        if k not in sa or k not in sb:
            bad.append(k)
            rows.append({"key": k, "a": sa.get(k), "b": sb.get(k), "ok": False, "why": "片方に無い"})
            continue
        d = abs(sa[k] - sb[k])
        ok = d <= DET_TOL
        rows.append({"key": k, "a": sa[k], "b": sb[k], "diff": d, "tol": DET_TOL, "ok": ok})
        if not ok:
            bad.append(k)
    return {"keys": len(rows), "outOfTolerance": bad, "deterministic": not bad, "rows": rows}


def all_statuses(result: dict) -> list[tuple[str, str]]:
    out = [("phase", result["phase"]["status"])]
    for sid, s in result["scenes"].items():
        if s.get("pending"):
            out.append((sid, "pending"))
        for cam, crec in (s.get("cameras") or {}).items():
            for ck, c in crec.items():
                out.append((f"{sid}/{cam}/{ck}", c.get("status", "?")))
        for ver, v in (s.get("versions") or {}).items():
            out.append((f"{sid}/v{ver}", v.get("status", "-") if "status" in v else "record"))
        if s.get("judge"):
            out.append((f"{sid}/judge", s["judge"]["status"]))
    return out


def format_summary(result: dict) -> str:
    L = ["== 体積光の検証(W2-NB-C3) =="]
    p = result["phase"]
    L.append(f"  位相関数の全球の積分(1 ± {p['tolerance']:g}): {p['status']}  最大の誤差 {max(r['err'] for r in p['rows'].values()):.2e}")
    for sid, s in result["scenes"].items():
        L.append(f"-- {sid} {s['title']} --")
        if s.get("pending"):
            L.append(f"  pending: {s['pending']['reason']}")
            continue
        for cam, crec in (s.get("cameras") or {}).items():
            for ck, c in crec.items():
                med = c.get("median_rel")
                extra = f" median {med:.4f} p95 {c['p95_rel']:.4f} bias {c['bias']:+.4f}" if med is not None and c.get("p95_rel") is not None else ""
                if "ratio_rel" in c:
                    extra = f" 比 期待 {c['ratio_expected']:.3f} 計測 {c['ratio_measured']:.3f}"
                L.append(f"  {cam}/{ck}: {c['status']}{extra}" + ("  " + "; ".join(c["reasons"]) if c.get("reasons") else ""))
        for ver, v in (s.get("versions") or {}).items():
            if "pixelFrames" in v:
                L.append(f"  v{ver}: 残像の画素×フレーム {v['pixelFrames']}  半減 {v['halfLifeFrames']} フレーム  meanRatio {v['meanRatio']:.4f}")
            elif "ratio" in v:
                L.append(f"  v{ver}: {v['status']}  雲の芯 / 空 = {v['ratio']}")
            else:
                L.append(f"  v{ver}: {v.get('status')}  " + "; ".join(v.get("reasons", [])))
        if s.get("judge"):
            L.append(f"  残像の減り {s.get('ghost_reduction')}: {s['judge']['status']}  " + "; ".join(s["judge"]["reasons"]))
    return "\n".join(L)


# ── 撮影 ────────────────────────────────────────────────────────────────────

def capture_all(a, scenes: list[GS.GiScene], out: Path, log) -> dict:
    proj = out / "_project"
    rels = write_project(scenes, proj)
    manifest: dict = {"engine": {}, "unsupported": {}, "avail": {}}
    state = {"launcher": None, "client": None}

    def stop():
        if state["client"] is not None:
            state["client"].close()
            state["client"] = None
        if state["launcher"] is not None:
            state["launcher"].stop()

    try:
        if a.attach:
            port = a.attach
        else:
            port = a.port
            kw = dict(name=DEFAULT_NAME, port=port, mode="headless")
            state["launcher"] = GE.SnapshotLauncher(a.snapshot, **kw) if a.snapshot else PwshLauncher(build_dir=a.build_dir, **kw)
            log(f"エンジンを起動: name={DEFAULT_NAME} port={port}")
            state["launcher"].start(str(proj), [f"--view-size={a.width}x{a.height}"])
        cli = EngineClient(port, connect_timeout=(30 if a.attach else 120))
        state["client"] = cli
        manifest["engine"] = {"ping": wait_ping(cli, 240.0)}
        avail = {"FogVolume": fogvolume_supported(cli)}
        manifest["avail"] = avail
        from .runner import _open_scene
        for s in scenes:
            missing = [r for r in s.data.get("requires", []) if not avail.get(r, False)]
            if missing:
                log(f"[{s.id}] pending({', '.join(missing)} が無い)")
                continue
            log(f"[{s.id}] {s.data['title']}")
            r = rels[s.id]
            _open_scene(cli, r.get("fv") if r.get("fv") and avail.get("FogVolume") else r["plain"], log)
            sup = {ver: version_supported(cli, s, ver) for ver in s.data["versions"]}
            manifest["unsupported"][s.id] = {k: v for k, v in sup.items() if v}
            for ver, miss in sup.items():
                if miss:
                    log(f"  version={ver}: エンジンが受けない欄 {miss} → pending")
            k = s.data["kind"]
            if k == "analytic_box":
                capture_analytic(cli, s, r, a, out, log, sup)
            elif k == "spot_path":
                capture_spot(cli, s, a, out, log, sup)
            else:
                manifest.setdefault("notes", {})[s.id] = capture_clouds(cli, s, a, out, log, sup)
            set_fog(cli, {**s.data["fogBase"], "enabled": False})
    finally:
        stop()
    return manifest


def evaluate(a, scenes: list[GS.GiScene], out: Path, manifest: dict) -> dict:
    avail = dict(manifest.get("avail") or {})
    avail["unsupported"] = manifest.get("unsupported") or {}
    result: dict = {"schema": SCHEMA, "phase": phase_report(), "scenes": {}}
    for s in scenes:
        result["scenes"][s.id] = eval_scene(s, a, out, avail)
    result["scorecard"] = build_scorecard(result)
    return result


def _json_default(o):
    if isinstance(o, (np.floating, np.integer)):
        return o.item()
    if isinstance(o, np.ndarray):
        return o.tolist()
    return str(o)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(prog="fog_eval", description=__doc__.split("\n")[0])
    ap.add_argument("--scenes", default="all", help="FOG-BOX,FOG-SPOT,FOG-CLOUD,LS-E-FV のカンマ区切り(既定 all)")
    ap.add_argument("--out")
    ap.add_argument("--from-dir", help="撮影済みのディレクトリから指標だけ再計算(エンジンを起動しない)")
    ap.add_argument("--offline", action="store_true", help="エンジンを起動せず、位相関数の積分だけ(撮影が要る検査は pending)")
    ap.add_argument("--compare", nargs=2, metavar=("A_JSON", "B_JSON"), help="2 つの fog_eval.json の scorecard を比べて決定論の範囲か判定")
    ap.add_argument("--width", type=int, default=960)
    ap.add_argument("--height", type=int, default=540)
    ap.add_argument("--det-settle", type=int, default=120)
    ap.add_argument("--port", type=int, default=DEFAULT_PORT)
    ap.add_argument("--attach", type=int)
    ap.add_argument("--build-dir", help="engine_instance.ps1 -BuildDir(ビルドするレーン用)")
    ap.add_argument("--snapshot", help="engine_instance.ps1 -FromSnapshot <lane>/<sha>(ビルドしないレーンはこれで起動する。--build-dir とは同時に使えない)")
    ap.add_argument("--quiet", action="store_true")
    a = ap.parse_args(argv)
    for st in (sys.stdout, sys.stderr):
        try:
            st.reconfigure(encoding="utf-8", errors="replace")
        except Exception:
            pass
    log = (lambda m: None) if a.quiet else (lambda m: print(m, flush=True))

    if a.compare:
        r = compare(json.loads(Path(a.compare[0]).read_text(encoding="utf-8")), json.loads(Path(a.compare[1]).read_text(encoding="utf-8")))
        print(f"キー {r['keys']} 件・範囲外 {len(r['outOfTolerance'])} 件 → " + ("決定論の範囲" if r["deterministic"] else "差あり"))
        for k in r["outOfTolerance"]:
            print("  範囲外:", k)
        return 0 if r["deterministic"] else 1

    if a.snapshot and a.build_dir:
        raise SystemExit("--snapshot と --build-dir は同時に使えない")
    scenes = load_scenes()
    if a.scenes != "all":
        want = [x.strip() for x in a.scenes.split(",")]
        scenes = [s for s in scenes if s.id in want]
        if not scenes:
            raise SystemExit(f"シーンが無い: {a.scenes}")

    if a.from_dir:
        out = Path(a.from_dir).resolve()
        mf = out / "manifest.json"
        manifest = json.loads(mf.read_text(encoding="utf-8")) if mf.exists() else {}
    elif a.offline:
        out = Path(a.out).resolve() if a.out else (paths.REPO_ROOT / ".dx12" / "parity" / "fog" / dt.datetime.now().strftime("%Y%m%d-%H%M%S"))
        out.mkdir(parents=True, exist_ok=True)
        manifest = {"offline": True, "avail": {"FogVolume": False}, "unsupported": {}}
        scenes = []
    else:
        stamp = dt.datetime.now().strftime("%Y%m%d-%H%M%S")
        out = Path(a.out).resolve() if a.out else (paths.REPO_ROOT / ".dx12" / "parity" / "fog" / stamp)
        out.mkdir(parents=True, exist_ok=True)
        log(f"出力: {out}")
        t0 = time.time()
        manifest = capture_all(a, scenes, out, log)
        manifest["elapsedSec"] = round(time.time() - t0, 1)
        manifest["size"] = [a.width, a.height]
        (out / "manifest.json").write_text(json.dumps(manifest, indent=1, ensure_ascii=False, default=_json_default), encoding="utf-8")

    result = evaluate(a, scenes, out, manifest)
    result["meta"] = {"out": str(out), "size": manifest.get("size") or [a.width, a.height], "manifest": {k: manifest.get(k) for k in ("avail", "unsupported", "offline")},
                      "capture": "決定論(screenshot_final deterministic:true・settleFrames=%d)・DLSS OFF・TAA OFF・フォグのテンポラル OFF(FOG-SPOT だけ ON)" % a.det_settle}
    (out / "fog_eval.json").write_text(json.dumps(result, indent=1, ensure_ascii=False, default=_json_default), encoding="utf-8")
    summary = format_summary(result)
    (out / "summary.txt").write_text(summary + "\n", encoding="utf-8")
    print(summary)
    print(f"\n結果: {out / 'fog_eval.json'}")
    fails = [k for k, st in all_statuses(result) if st == "fail"]
    if fails:
        print("不合格:", ", ".join(fails))
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
