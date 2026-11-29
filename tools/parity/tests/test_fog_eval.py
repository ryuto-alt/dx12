"""体積光ハーネス(parity.fog_eval)の通し試験(W2-NB-C3)。物理どおりにフォグを描く「模擬エンジン」を相手に、
撮影 → 散乱光の取り出し → 閉形式との比較 → 判定 → JSON までを GPU 無しで通す。
模擬エンジンの調整つまみ(supports_v2 / fogvolume / t_scale / ins_scale / ghost_blend)で、
「正しいエンジンは通る」「V2 を持たないエンジンは pending」「透過率や散乱が 10% ずれたら落ちる」「残像が減らなければ落ちる」を確かめる。
"""
import json
import time
from pathlib import Path

import numpy as np
import pytest

from parity import analytic as A
from parity import fog_eval as FE
from parity import lighting_scene as LS
from parity.fake_engine import FakeEngine, FakeError
from parity.imgio import write_pfm

NOOP = {"set_ssgi", "set_ssr", "set_upscaler", "set_ssao", "set_contact_shadow", "set_shadow_pcss", "set_dxr", "set_sun"}


class SimFogEngine(FakeEngine):
    def __init__(self, supports_v2=True, fogvolume=True, t_scale=1.0, ins_scale=1.0, ghost_blend_v1=0.08, ghost_blend_v2=0.5,
                 cloud_under_fog_v2=True):
        super().__init__(96, 54)
        self.busy_once = False
        self.supports_v2, self.fogvolume = supports_v2, fogvolume
        self.t_scale, self.ins_scale = t_scale, ins_scale
        self.blend = {1: ghost_blend_v1, 2: ghost_blend_v2}
        self.cloud_under_fog_v2 = cloud_under_fog_v2
        self.scenes = {s.id: s for s in FE.load_scenes()}
        self.sid = None
        self.sun = {}
        self.fog = {"enabled": False}
        self.clouds = False
        self.spot = [0.0, -50.0, 0.0]
        self.hist = None

    # 受けた欄: V2 を持たないエンジンは V2 の欄を無視する(読み戻しで一致しない = 受けていない)
    def _store_fog(self, p):
        for k, v in p.items():
            if k in FE.V2_KEYS and not self.supports_v2:
                continue
            self.fog[k] = v

    def _ver(self):
        return int(self.fog.get("version", 1))

    def handle(self, method, p):
        self.calls.append((method, p))
        if method == "open_scene":
            self.current_scene = p["path"]
            self.sid = Path(p["path"]).name.replace(".fv.json", "").replace(".json", "")
            return {"ok": True}
        if method in NOOP:
            if method == "set_sun":
                self.sun.update(p)
            return {}
        if method == "set_volumetric_fog":
            self._store_fog(p)
            return {"ok": True}
        if method == "get_volumetric_fog":
            return dict(self.fog)
        if method == "describe_components":
            return {"components": ["Transform", "FogVolume"] if self.fogvolume else ["Transform"]}
        if method == "set_scene_settings":
            self.clouds = bool(p["atmosphere"]["clouds"]["enabled"])
            return {}
        if method == "set_transform":
            self.spot = list(p["position"])
            return {}
        if method == "step_frames":
            for _ in range(int(p.get("frames", 1))):
                self._tick()
            return {"frames": p.get("frames", 1)}
        if method == "screenshot_final":
            return self._shot(p)
        return super().handle(method, p)

    # ── 描画 ──
    def _s(self):
        return self.scenes[self.sid]

    def _rays(self, w, h):
        return A.camera_rays(self.cam[0], self.cam[1], w, h, 45.0)

    def _glow(self, w, h):
        eye, dirs = self._rays(w, h)
        v = np.asarray(self.spot) - eye
        v = v / np.linalg.norm(v)
        return np.exp(-(1.0 - dirs @ v) / 0.0015)

    def _tick(self):
        s = self._s()
        if s.data["kind"] != "spot_path":
            return
        w, h = self.w, self.h
        cur = self._glow(w, h) * (0.5 if self.fog.get("enabled") else 0.0) if self.spot[1] > -10 else np.zeros((h, w))
        if self.hist is None or self.hist.shape != cur.shape:
            self.hist = np.zeros_like(cur)
        self.hist = self.hist + (cur - self.hist) * self.blend[self._ver()]

    def _check_for(self, s):
        ver = str(self._ver())
        return {"kind": "inscatter", "fog": self.fog, "phase": {ver: "hg" if ver == "1" else "hg_draine"},
                "useWindows": s.id == "LS-E-FV"}

    def _shot(self, p):
        w, h = int(p.get("width", self.w)), int(p.get("height", self.h))
        self.w, self.h = w, h
        s = self._s()
        k = s.data["kind"]
        eye, dirs = self._rays(w, h)
        if k == "analytic_box":
            t_surf, ok = FE.surface_of(s, eye, dirs)
            base = np.where(ok, 0.02, 0.5)[..., None] * np.ones(3)
            img = base
            if self.fog.get("enabled") and float(self.fog.get("density", 0.0)) > 0:
                c = self._check_for(s)
                ex = FE.expected_for(s, {"position": self.cam[0], "target": self.cam[1]}, c, str(self._ver()), w, h)
                T = np.exp(-float(self.fog["density"]) * self.t_scale * ex["chord"])
                img = base * T[..., None] + ex["ins"] * self.ins_scale
        elif k == "spot_path":
            if self.hist is None or self.hist.shape != (h, w):
                self.hist = np.zeros((h, w))
            img = (0.05 + self.hist)[..., None] * np.ones(3)
        else:   # compose_order
            sky = np.full((h, w), 0.4)
            cloud = (dirs[..., 1] > 0.55) & (dirs[..., 2] > 0.0)           # 空の上の方に雲
            base = np.where(self.clouds & cloud, 1.5, sky)
            if self.fog.get("enabled"):
                T = np.exp(-float(self.fog["density"]) * 150.0)
                I = 0.05
                fogged = base * T + I
                if self._ver() == 2 and self.supports_v2 and self.cloud_under_fog_v2:
                    img = fogged                                               # 雲 → フォグ(V2)
                else:
                    img = np.where(self.clouds & cloud, 1.5, sky * T + I)      # フォグ → 雲(V1: 雲はフォグを受けない)
            else:
                img = base
            img = img[..., None] * np.ones(3)
        path = p.get("path") or "shot"
        pp = str(Path(path).with_suffix(".pfm"))
        write_pfm(pp, np.asarray(img, dtype=np.float32))
        return {"path": pp, "files": {"pfm": pp}, "width": w, "height": h}


def _run(engine, tmp_path, *extra, scenes="all", name="run"):
    out = tmp_path / name
    argv = ["--attach", str(engine.port), "--out", str(out), "--width", "96", "--height", "54", "--det-settle", "1",
            "--scenes", scenes, "--quiet", *extra]
    rc = FE.main(argv)
    return rc, json.loads((out / "fog_eval.json").read_text(encoding="utf-8")), out


@pytest.fixture
def sim():
    e = SimFogEngine()
    yield e
    e.close()


def _statuses(res, sid):
    r = res["scenes"][sid]
    out = {}
    for cam, crec in (r.get("cameras") or {}).items():
        for k, c in crec.items():
            out[f"{cam}/{k}"] = c["status"]
    return out


# ── シーンの形 ───────────────────────────────────────────────────────────────

def test_scene_files_match_generator_and_do_not_leak_into_lighting_eval():
    import importlib.util
    spec = importlib.util.spec_from_file_location("fog_scenes_gen", Path(__file__).resolve().parents[1] / "gen" / "fog_scenes.py")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    for name, fn in mod.SCENES.items():
        disk = json.loads((FE.SCENES_DIR / f"{name}.json").read_text(encoding="utf-8"))
        assert disk == json.loads(json.dumps(fn()))
    assert [s.id for s in LS.load_scenes()] == ["LS-A", "LS-B", "LS-C", "LS-D", "LS-E", "LS-F"]      # lighting/*.json に混ざらない
    assert sorted(s.id for s in FE.load_scenes()) == ["FOG-BOX", "FOG-CLOUD", "FOG-SPOT", "LS-E-FV"]


def test_scenes_have_documented_checks():
    by = {s.id: s for s in FE.load_scenes()}
    box = by["FOG-BOX"].data
    assert [c["id"] for c in box["checks"]] == ["sun_inscatter", "ambient_inscatter", "transmittance"]
    assert box["checks"][0]["tolerance"]["median_rel"] == 0.05                      # C7 の 5%
    assert box["checks"][2]["tolerance"]["median_rel"] == 0.03                      # C8 の 3%
    assert box["checks"][0]["judge"] == {"1": "record", "2": "judge"}               # V1 は記録だけ
    assert by["LS-E-FV"].data["requires"] == ["FogVolume"]
    ct = {c["id"]: c for c in by["LS-E-FV"].data["checks"]}
    assert ct["shaft_contrast"]["tolerance"]["ratio_rel"] == 0.10                   # LS-E の ±10%
    sp = by["FOG-SPOT"].data["path"]
    speed = np.linalg.norm(np.asarray(sp["to"]) - np.asarray(sp["from"])) / (sp["visibleFrames"] - 1) * 60.0
    assert speed > 30.0                                                              # 速く動く(42 m/s)
    assert by["FOG-SPOT"].data["criteria"]["ghost_reduction"]["min"] == 0.5


def test_phase_report_is_offline_and_passes(tmp_path):
    rc = FE.main(["--offline", "--out", str(tmp_path / "o"), "--quiet"])
    res = json.loads((tmp_path / "o" / "fog_eval.json").read_text(encoding="utf-8"))
    assert rc == 0 and res["phase"]["status"] == "pass"
    assert all(r["err"] < 1e-3 for r in res["phase"]["rows"].values())


# ── 通し ────────────────────────────────────────────────────────────────────

def test_correct_engine_passes_everything(sim, tmp_path):
    rc, res, out = _run(sim, tmp_path)
    assert rc == 0, FE.format_summary(res)
    st = _statuses(res, "FOG-BOX")
    assert len(st) == 2 * 3 * 2 and set(st.values()) == {"record", "pass"}
    for cam in ("toward_sun", "away_from_sun"):
        for c in ("sun_inscatter", "ambient_inscatter", "transmittance"):
            assert st[f"{cam}/{c}/v1"] == "record" and st[f"{cam}/{c}/v2"] == "pass"
    sc = res["scenes"]["FOG-BOX"]["cameras"]["toward_sun"]["sun_inscatter/v2"]
    assert sc["median_rel"] < 1e-3 and sc["pixels"] > 500
    assert sc["info_lightExtinction_median_rel"] is not None and sc["info_lightExtinction_median_rel"] > 0.1   # 光の減衰を入れるとこれだけ違う(情報)
    # 窓の光芒(FogVolume がある模擬エンジン)
    fv = _statuses(res, "LS-E-FV")
    assert fv and set(fv.values()) == {"pass"}
    ct = res["scenes"]["LS-E-FV"]["cameras"]["main"]["shaft_contrast/v2"]
    assert ct["ratio_expected"] > 2.0 and abs(ct["ratio_rel"]) < 1e-3
    # 速いスポット: V2 の残像は V1 比で 50% 以上減る
    sp = res["scenes"]["FOG-SPOT"]
    assert sp["ghost_reduction"] >= 0.5 and sp["judge"]["status"] == "pass"
    assert sp["versions"]["1"]["pixelFrames"] > sp["versions"]["2"]["pixelFrames"] > 0
    # 合成順: V2 は雲にもフォグが掛かる / V1 は掛からない
    cl = res["scenes"]["FOG-CLOUD"]["versions"]
    assert cl["2"]["status"] == "pass" and cl["2"]["ratio"] > 0.9
    assert cl["1"]["status"] == "record" and cl["1"]["ratio"] < 0.05
    assert (out / "summary.txt").exists() and (out / "manifest.json").exists()
    # エンジンを止めた(attach では止めない)後も JSON がある
    assert res["scorecard"]


def test_engine_without_v2_is_pending_not_failed(tmp_path):
    e = SimFogEngine(supports_v2=False, fogvolume=False)
    try:
        rc, res, _ = _run(e, tmp_path)
    finally:
        e.close()
    assert rc == 0
    st = _statuses(res, "FOG-BOX")
    assert {v for k, v in st.items() if k.endswith("/v1")} == {"record"}
    assert {v for k, v in st.items() if k.endswith("/v2")} == {"pending"}
    assert "version" in res["scenes"]["FOG-BOX"]["cameras"]["toward_sun"]["sun_inscatter/v2"]["reasons"][0]
    assert res["scenes"]["LS-E-FV"]["pending"]["reason"].count("FogVolume") == 1
    assert res["scenes"]["FOG-SPOT"]["judge"]["status"] == "pending"
    assert res["scenes"]["FOG-CLOUD"]["versions"]["2"]["status"] == "pending"


def test_wrong_transmittance_and_scatter_fail(tmp_path):
    e = SimFogEngine(t_scale=1.15)
    try:
        rc, res, _ = _run(e, tmp_path, scenes="FOG-BOX")
    finally:
        e.close()
    st = _statuses(res, "FOG-BOX")
    assert rc == 1
    assert st["toward_sun/transmittance/v2"] == "fail" and st["toward_sun/transmittance/v1"] == "record"
    assert st["toward_sun/sun_inscatter/v2"] == "pass"           # 透過率の誤差は散乱の検査に混ざらない(計測した T で割る)
    e = SimFogEngine(ins_scale=1.10)
    try:
        rc, res, _ = _run(e, tmp_path, scenes="FOG-BOX", name="run2")
    finally:
        e.close()
    st = _statuses(res, "FOG-BOX")
    assert rc == 1 and st["toward_sun/sun_inscatter/v2"] == "fail" and st["toward_sun/transmittance/v2"] == "pass"


def test_ghost_not_reduced_fails(tmp_path):
    e = SimFogEngine(ghost_blend_v2=0.08)
    try:
        rc, res, _ = _run(e, tmp_path, scenes="FOG-SPOT")
    finally:
        e.close()
    assert rc == 1 and res["scenes"]["FOG-SPOT"]["judge"]["status"] == "fail"


def test_cloud_order_v1_style_fails_v2(tmp_path):
    e = SimFogEngine(cloud_under_fog_v2=False)
    try:
        rc, res, _ = _run(e, tmp_path, scenes="FOG-CLOUD")
    finally:
        e.close()
    assert rc == 1 and res["scenes"]["FOG-CLOUD"]["versions"]["2"]["status"] == "fail"


def test_two_runs_are_deterministic_and_from_dir_recomputes(sim, tmp_path):
    rc1, r1, out1 = _run(sim, tmp_path, name="a")
    rc2, r2, out2 = _run(sim, tmp_path, name="b")
    assert FE.compare(r1, r2)["deterministic"]
    assert FE.main(["--compare", str(out1 / "fog_eval.json"), str(out2 / "fog_eval.json")]) == 0
    # 撮影済みから再計算しても同じ
    FE.main(["--from-dir", str(out1), "--quiet"])
    r3 = json.loads((out1 / "fog_eval.json").read_text(encoding="utf-8"))
    assert FE.compare(r1, r3)["deterministic"]
    # 違う値を混ぜると検出する
    bad = json.loads(json.dumps(r2))
    k = next(k for k in bad["scorecard"] if k.endswith("median_rel"))
    bad["scorecard"][k] += 0.01
    assert not FE.compare(r1, bad)["deterministic"]


def test_fogvolume_scene_json_has_volume_entity(tmp_path):
    s = {x.id: x for x in FE.load_scenes()}["LS-E-FV"]
    sc = FE.fogvolume_scene(s)
    fv = [e for e in sc["entities"] if "fogVolume" in e]
    assert len(fv) == 1 and fv[0]["transform"]["scale"] == [8.0, 3.2, 6.0] and fv[0]["fogVolume"]["shape"] == 0
    assert "primitive" not in fv[0]
    rels = FE.write_project([s], tmp_path)
    assert (tmp_path / "assets" / "scenes" / "LS-E-FV.fv.json").exists() and rels["LS-E-FV"]["fv"].endswith(".fv.json")
