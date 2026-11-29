"""gi_eval の shadingRevision=2 の条件(NB-C4。C9 の受け入れ (f))の単体テスト。合成画像だけ(エンジン不要)。"""
import argparse
import json

import numpy as np
import pytest

from parity import gi_eval as GE
from parity import gi_metrics as GM
from parity import gi_scene as GS
from parity.imgio import write_pfm


def test_v2_configs_are_derived_without_touching_the_base():
    for base in ("legacy", "ddgi_current", "gi_new"):
        v2 = GE.CONFIGS[f"{base}_v2"]
        assert GE.config_revision(base) == 1 and GE.config_revision(f"{base}_v2") == 2
        # 元の構成は set_shading を呼ばない(V1 の構成は従来どおり)
        assert all(m != "set_shading" for m, _ in GE.CONFIGS[base]["set"])
        assert v2["set"][-1] == ("set_shading", {"shadingRevision": 2})
        assert v2["reset"][-1] == ("set_shading", {"shadingRevision": 1})
        assert v2["base"] == base
        # 共通の項目(SSAO などの明示)は引き継ぐ
        assert v2["set"][:-1] == list(GE.CONFIGS[base]["set"])


def test_requires_collects_all_methods():
    assert GE.config_requires("legacy") == []
    assert GE.config_requires("legacy_v2") == ["set_shading"]
    assert GE.config_requires("gi_new_v2") == ["set_gi_mode", "set_shading"]
    assert GE.config_requires("gi_new") == ["set_gi_mode"]


class _FakeClient:
    def __init__(self, methods):
        self.methods = set(methods)

    def has_method(self, m):
        return m in self.methods


def test_config_available_needs_every_method():
    assert GE.config_available(_FakeClient({"set_shading"}), "legacy_v2")
    assert not GE.config_available(_FakeClient({"set_gi_mode"}), "gi_new_v2")
    assert GE.config_available(_FakeClient({"set_gi_mode", "set_shading"}), "gi_new_v2")


def _stats(ev):
    return {"main": {"regions": {GE.RECESS_REGION: {"evaluable": True, "ev_mean": ev}}}}


def _judge(ev1, ev2):
    stats = {"gr1": {"ddgi_current": _stats(ev1), "ddgi_current_v2": _stats(ev2)}}
    return GE.judge_recess(stats, "ddgi_current_v2", {"gr1": object()})


def test_recess_passes_within_tolerance_even_if_worse_than_v1():
    r = _judge(0.02, -0.09)
    assert r["status"] == GM.PASS


def test_recess_passes_when_improved_outside_tolerance():
    r = _judge(0.60, 0.30)
    assert r["status"] == GM.PASS and r["ev_v1"] == pytest.approx(0.60)


def test_recess_fails_when_not_improved():
    assert _judge(0.30, 0.45)["status"] == GM.FAIL
    assert _judge(0.30, -0.30)["status"] == GM.FAIL      # 符号が逆でも絶対値で比べる(同じ大きさは改善ではない)


def test_recess_unjudgeable_without_v1_or_region():
    stats = {"gr1": {"ddgi_current_v2": _stats(0.5)}}
    assert GE.judge_recess(stats, "ddgi_current_v2", {"gr1": object()})["status"] == GM.UNJUDGEABLE
    assert GE.judge_recess({}, "ddgi_current_v2", {"gr1": object()})["status"] == GM.UNJUDGEABLE
    assert GE.judge_recess(stats, "ddgi_current_v2", {})["status"] == GM.UNJUDGEABLE


def _write_run(tmp_path, scene, cam, mask, ev1, ev2):
    """PT = 一様 0.2、ラスタ = 凹部の領域だけ EV 差を付けた画像(V1 は pt.pfm と、V2 は pt_v2.pfm と比べる)。"""
    h, w = mask.shape
    cdir = tmp_path / scene.id / cam["name"]
    cdir.mkdir(parents=True)
    pt = np.full((h, w, 3), 0.2, np.float32)
    # V2 の PT は V1 の PT と違う明るさにして、取り違えを検出する
    pt2 = pt * 1.5

    def raster(base, ev):
        r = base.copy()
        r[mask] = base[mask] * (2.0 ** ev)
        return r

    write_pfm(cdir / "pt.pfm", pt)
    write_pfm(cdir / "pt_v2.pfm", pt2)
    write_pfm(cdir / "raster_ddgi_current.pfm", raster(pt, ev1))
    write_pfm(cdir / "raster_ddgi_current_v2.pfm", raster(pt2, ev2))


def test_evaluate_uses_the_v2_pt_for_v2_rasters(tmp_path):
    scenes = [s for s in GS.discover_scenes(GE.SCENES_DIR) if s.id == "gr1"]
    assert scenes
    s = scenes[0]
    cam = next(c for c in s.cameras if c["name"] == GE.RECESS_CAMERA)
    w, h = 160, 90
    masks = GS.build_masks(s, cam, w, h)
    mask = masks[GE.RECESS_REGION]
    assert int(mask.sum()) >= GM.MIN_PIXELS, "テストの前提: 凹部の領域が撮れている"
    _write_run(tmp_path, s, cam, mask, ev1=0.5, ev2=0.05)
    a = argparse.Namespace(configs=["ddgi_current", "ddgi_current_v2"], no_flip=True, recess_region=GE.RECESS_REGION)
    manifest = {"scenes": {"gr1": {"cameras": {GE.RECESS_CAMERA: {"configs": {}}}}}, "configAvailable": {}}
    result = GE.evaluate(a, scenes, tmp_path, manifest, lambda m: None)
    cams = result["scenes"]["gr1"]["cameras"][GE.RECESS_CAMERA]["configs"]
    # 各ラスタは「対応する PT との」EV 差になる(V2 のラスタを V1 の PT と比べると +0.58EV ずれて見える)
    assert cams["ddgi_current"]["regions"][GE.RECESS_REGION]["ev_mean"] == pytest.approx(0.5, abs=0.05)
    assert cams["ddgi_current_v2"]["regions"][GE.RECESS_REGION]["ev_mean"] == pytest.approx(0.05, abs=0.05)
    assert cams["ddgi_current_v2"]["shadingRevision"] == 2
    row = result["criteria"]["ddgi_current_v2"]["C9f_recess"]
    assert row["status"] == GM.PASS
    assert "C9f_recess" not in result["criteria"]["ddgi_current"]
    assert "C9f_recess" in GE.format_summary(result, ["ddgi_current", "ddgi_current_v2"])
    json.dumps(result, default=GE._json_default)


def test_evaluate_skips_v2_when_no_v2_pt(tmp_path):
    scenes = [s for s in GS.discover_scenes(GE.SCENES_DIR) if s.id == "gr1"]
    s = scenes[0]
    cam = next(c for c in s.cameras if c["name"] == GE.RECESS_CAMERA)
    masks = GS.build_masks(s, cam, 160, 90)
    _write_run(tmp_path, s, cam, masks[GE.RECESS_REGION], 0.5, 0.05)
    (tmp_path / "gr1" / GE.RECESS_CAMERA / "pt_v2.pfm").unlink()
    a = argparse.Namespace(configs=["ddgi_current", "ddgi_current_v2"], no_flip=True, recess_region=GE.RECESS_REGION)
    manifest = {"scenes": {"gr1": {"cameras": {GE.RECESS_CAMERA: {"configs": {}}}}}, "configAvailable": {}}
    result = GE.evaluate(a, scenes, tmp_path, manifest, lambda m: None)
    cfgs = result["scenes"]["gr1"]["cameras"][GE.RECESS_CAMERA]["configs"]
    assert "skipped" in cfgs["ddgi_current_v2"]
    assert result["criteria"]["ddgi_current_v2"]["C9f_recess"]["status"] == GM.UNJUDGEABLE


def test_snapshot_and_build_dir_are_exclusive():
    with pytest.raises(SystemExit):
        GE.main(["--snapshot", "g/abc", "--build-dir", "x", "--from-dir", "nowhere"])


def test_snapshot_launcher_passes_from_snapshot(monkeypatch):
    calls = []
    la = GE.SnapshotLauncher("g/latest", name="n", port=8899, mode="headless")

    class R:
        returncode = 0
        stdout = '{"name":"n","port":8899}'
        stderr = ""

    monkeypatch.setattr(la, "_run", lambda arglist, timeout=180.0: calls.append(arglist) or R())
    la.start("C:/proj")
    start = [c for c in calls if "-FromSnapshot" in c]
    assert len(start) == 1 and "-FromSnapshot 'g/latest'" in start[0] and "-BuildDir" not in start[0]
