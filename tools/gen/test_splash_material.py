# -*- coding: utf-8 -*-
"""splash_material_tex.py と splash_material_compare.py の検査（NB-B6）。pytest tools/gen"""
import hashlib
import json
import os
import re
import sys

import numpy as np
import pytest
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import splash_material_compare as cmp  # noqa: E402
import splash_material_tex as tex  # noqa: E402

REPO = tex.REPO
ASSET_DIR = tex.DEFAULT_OUT


def _mock_dir():
    d = os.environ.get("UNO_BA13_MOCK_DIR") or os.path.join(os.path.expanduser("~"), "dx12-scorecard", "w1", "ba13_mock")
    return d if os.path.isdir(d) else None


def test_generation_is_byte_identical_twice():
    a = {k: hashlib.sha256(tex.encode_png(v)).hexdigest() for k, v in tex.generate(1.0).items()}
    b = {k: hashlib.sha256(tex.encode_png(v)).hexdigest() for k, v in tex.generate(1.0).items()}
    assert a == b


def test_committed_assets_match_generator():
    assert tex.main(["--check"]) == 0


def test_committed_asset_size_and_format():
    total = 0
    n = tex._size(2.0)
    for name in tex.NAMES:
        p = os.path.join(ASSET_DIR, name)
        total += os.path.getsize(p)
        im = Image.open(p)
        assert im.mode == "RGBA" and im.size == (n, n), name
    assert total <= tex.TOTAL_BYTES_MAX


def test_dust_alpha_cap():
    a = np.asarray(Image.open(os.path.join(ASSET_DIR, "glass_dust.png")))[..., 3]
    assert a.max() <= tex.DUST_ALPHA_MAX and a.max() / 255.0 <= 0.03
    assert a.max() > 0


def test_hairline_is_confined_to_ring_and_has_texture():
    a = np.asarray(Image.open(os.path.join(ASSET_DIR, "hairline_aniso.png")))[..., 3].astype(float)
    n = a.shape[0]
    ys, xs = np.mgrid[0:n, 0:n]
    r = np.hypot(xs + 0.5 - n / 2, ys + 0.5 - n / 2) / 2.0
    assert a[(r < tex.RING_INNER - 1) | (r > tex.RING_OUTER + 1)].max() == 0
    ring = a[(r > tex.RING_INNER + 2) & (r < tex.RING_OUTER - 2)]
    assert ring.std() > 20 and ring.min() > 0
    # 同心円: 同じ半径の環の上の高さの分散は、半径方向の分散より十分小さい
    rb = np.rint(r * 4).astype(int)
    sel = (r > tex.RING_INNER + 2) & (r < tex.RING_OUTER - 2)
    within = np.mean([a[sel & (rb == k)].var() for k in np.unique(rb[sel])])
    assert within < ring.var() * 0.4


def test_engrave_has_recessed_glyphs_inside_face():
    a = np.asarray(Image.open(os.path.join(ASSET_DIR, "engrave_height.png")))[..., 3]
    assert a.max() == tex.ENGRAVE_FACE
    assert a[a > 0].min() < tex.ENGRAVE_FACE - 40
    assert a[0, 0] == 0


def test_engrave_font_is_the_splash_font():
    assert os.path.samefile(tex.FONT_PATH, os.path.join(REPO, "assets", "editor", "splash", "fonts", "splash_subset.ttf"))
    from PIL import ImageFont
    f = ImageFont.truetype(tex.FONT_PATH, 20)
    assert "Uno Splash Mono" in " ".join(f.getname())


def test_no_external_or_personal_strings_in_license():
    s = open(os.path.join(ASSET_DIR, "LICENSE.md"), encoding="utf-8").read()
    assert "CC0" in s and "C:\\Users" not in s


def test_label_layout_matches_renderer():
    # DrawLabels と同じ: 10 本の数字（0% の位置は 100 と 000 の 2 つ）+ 銘板
    texts = [t[0] for t in tex.label_texts()]
    assert texts.count("100") == 1 and texts.count("000") == 1
    for v in range(10, 100, 10):
        assert "%03d" % v in texts


def test_geometry_matches_gauge_tokens_header():
    src = open(os.path.join(REPO, "src", "core", "SplashGaugeTokens.h"), encoding="utf-8").read()
    m = re.search(r"float dcx = ([\d.]+)f, dcy = ([\d.]+)f;", src)
    assert (float(m.group(1)), float(m.group(2))) == (tex.DCX, tex.DCY)
    m = re.search(r"rBezel = ([\d.]+)f, rTickOut = [\d.]+f, rLabel = ([\d.]+)f", src)
    assert (float(m.group(1)), float(m.group(2))) == (tex.R_BEZEL, tex.R_LABEL)
    cfg = cmp.load_config()["geometry"]
    assert (cfg["dcx"], cfg["dcy"], cfg["rBezel"]) == (tex.DCX, tex.DCY, tex.R_BEZEL)
    assert cfg["ringOuterDip"] > cfg["rBezel"] - 1 and cfg["ringInnerDip"] < cfg["rBezel"]


# ---------------------------------------------------------------- 比較スクリプト
def _synthetic(seed=0, boost=1.0):
    rng = np.random.default_rng(seed)
    cfg = cmp.load_config()
    h, w = 900, 1600
    ys, xs = np.mgrid[0:h, 0:w]
    r = np.hypot(xs + 0.5 - 520, ys + 0.5 - 450)
    th = np.arctan2(ys - 450, xs - 520)
    img = np.full((h, w, 3), 24.0)
    ring = (r >= 256) & (r < 269)
    spec = 60 + 100 * np.clip(np.cos(th - 0.8), 0, 1) ** 4
    img[ring] = (spec[ring] * boost + rng.normal(0, 1, ring.sum()))[:, None]
    return np.clip(img, 0, 255).astype(np.uint8) / 255.0, cfg


def test_compare_identical_is_zero_difference():
    img, cfg = _synthetic()
    m = cmp.measure(img, img, cfg)
    assert m["bandMeanRatio"] == pytest.approx(1.0)
    assert m["edgeContrastRatio"] == pytest.approx(1.0)
    assert m["deltaE2000Mean"] == 0.0
    assert cmp.judge(m, cfg)[1]


def test_compare_flags_weak_specular():
    img, cfg = _synthetic()
    weak, _ = _synthetic(boost=0.6)
    m = cmp.measure(img, weak, cfg)
    checks, ok = cmp.judge(m, cfg)
    assert not ok and not checks["bandMeanRatio"] and not checks["deltaE2000Mean"]


def test_compare_rejects_size_mismatch():
    img, cfg = _synthetic()
    with pytest.raises(ValueError):
        cmp.measure(img, img[:450, :800], cfg)


def test_deltae2000_reference_pairs():
    # Sharma 2005 の検証表の最初の 3 組
    pairs = [((50.0, 2.6772, -79.7751), (50.0, 0.0, -82.7485), 2.0425),
             ((50.0, 3.1571, -77.2803), (50.0, 0.0, -82.7485), 2.8615),
             ((50.0, 2.8361, -74.0200), (50.0, 0.0, -82.7485), 3.4412)]
    for a, b, want in pairs:
        got = float(cmp.delta_e2000(np.array(a), np.array(b)))
        assert got == pytest.approx(want, abs=1e-4)


@pytest.mark.skipif(_mock_dir() is None, reason="W1-NB6 のモックが無い（UNO_BA13_MOCK_DIR で指す）")
def test_mocks_against_themselves_zero_difference():
    cfg = cmp.load_config()
    for kf in cfg["keyframes"]:
        p = os.path.join(_mock_dir(), "kf_%d_rich.png" % kf)
        r = cmp.compare_files(p, p, cfg)
        m = r["metrics"]
        assert r["pass"] and m["deltaE2000Mean"] == 0.0
        assert m["bandMeanRatio"] == 1.0 and m["edgeContrastRatio"] == 1.0


@pytest.mark.skipif(_mock_dir() is None, reason="W1-NB6 のモックが無い")
def test_standard_mock_fails_rich_thresholds():
    # 標準のベゼルはモックのリッチより明らかに弱い。数値の関門が空振りしていないことの確認
    cfg = cmp.load_config()
    d = _mock_dir()
    r = cmp.compare_files(os.path.join(d, "kf_1628_rich.png"), os.path.join(d, "kf_1628_standard.png"), cfg)
    assert not r["pass"]
