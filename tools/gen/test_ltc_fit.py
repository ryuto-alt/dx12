# -*- coding: utf-8 -*-
"""tools/gen/ltc_fit.py のテスト（LTC 面光源の LUT）。実行: python -m pytest tools/gen/test_ltc_fit.py

- コミット済みの LUT（DDS）を自前でパースして形・NaN・健全性・roughness 方向の滑らかさを見る
- 精度: 矩形面光源の LTC 積分 * (F0 A + B) と、同じ BRDF の細かい求積（半ベクトル空間の決定論の格子 + 矩形の内外判定）の相対誤差
  （量子化後の float16 の値で評価）。平均相対誤差 2% 以内
- 円盤 / 線分の参照が矩形 / 多角形の参照と一貫していること
- 再生成してバイト一致（UNO_LTC_REGEN=1 のときだけ。約 1 分）
"""
import math
import os
import struct
import subprocess
import sys

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
LUT_PATH = os.path.join(ROOT, "assets", "engine", "ltc", "ltc_ggx_v2.dds")
sys.path.insert(0, HERE)
import ltc_fit  # noqa: E402

np = pytest.importorskip("numpy")
pytest.importorskip("scipy")

N = 64


# ---------------------------------------------------------------------------------------------------------------
# 参照の求積
# ---------------------------------------------------------------------------------------------------------------
def rect_corners(center, normal, roll_deg, size=1.0):
    """center を中心に normal に垂直な 1m 角の矩形（roll は面内の回転）。頂点の向きは任意（two_sided で揃う）。"""
    n = np.asarray(normal, float)
    n = n / np.linalg.norm(n)
    ref = np.array([0.0, 0.0, 1.0]) if abs(n[2]) < 0.9 else np.array([1.0, 0.0, 0.0])
    t = np.cross(ref, n)
    t /= np.linalg.norm(t)
    b = np.cross(n, t)
    r = math.radians(roll_deg)
    t, b = math.cos(r) * t + math.sin(r) * b, -math.sin(r) * t + math.cos(r) * b
    h = 0.5 * size
    c = np.asarray(center, float)
    return np.array([c - h * t - h * b, c + h * t - h * b, c + h * t + h * b, c - h * t + h * b])


def rect_configs():
    cfgs = []
    for h in (0.3, 1.0, 3.0):
        for dx, dy in ((0, 0), (1.2, 0), (-1.2, 0), (0.4, 1.5), (-0.8, -1.0)):
            c = np.array([dx, dy, h], float)
            for normal in (-c, (0.0, 0.0, -1.0)):
                for roll in (0.0, 37.0):
                    cfgs.append(rect_corners(c, normal, roll))
    # 地平線をまたぐ（垂直な壁の矩形。中心の高さ 0 と 0.15）
    for z in (0.0, 0.15):
        for ang in (0.0, 90.0, 180.0, 270.0):
            a = math.radians(ang)
            c = np.array([1.0 * math.cos(a), 1.0 * math.sin(a), z])
            for roll in (0.0, 25.0):
                cfgs.append(rect_corners(c, -np.array([math.cos(a), math.sin(a), 0.0]), roll))
    return cfgs


class RefQuad:
    """(roughness, NoV) の BRDF 求積。半ベクトルの GGX 逆 CDF 格子（全周）。内外判定は矩形（凸多角形）の錐。"""

    def __init__(self, r, nov, nu=160, nphi=360):
        alpha = max(r * r, ltc_fit.ALPHA_MIN)
        nov = max(nov, ltc_fit.NOV_MIN)
        L, wq, fcos, voh, up = ltc_fit.sample_brdf(nov, alpha, nu, nphi, full_circle=True)
        w = (1.0 - np.clip(voh, 0.0, 1.0)) ** 5
        g = fcos * wq
        m = up
        self.L = L[m]
        self.ga = (g * (1.0 - w))[m]
        self.gb = (g * w)[m]
        self.A = float(self.ga.sum())   # 全半球の鏡面アルベド（F0 の重み）
        self.B = float(self.gb.sum())

    def polygon(self, P):
        P = np.asarray(P, float)
        c = P.mean(0)
        n = len(P)
        planes = []
        for k in range(n):
            nk = np.cross(P[k], P[(k + 1) % n])
            if np.dot(nk, c) < 0:
                nk = -nk
            planes.append(nk)
        inside = np.ones(len(self.L), bool)
        for nk in planes:
            inside &= (self.L @ nk) > 0.0
        inside &= (self.L @ c) > 0.0
        return float(self.ga[inside].sum()), float(self.gb[inside].sum())


def ltc_value(P, r, nov, f0, lut):
    s0, s1 = ltc_fit.lut_lookup(r, nov, lut)
    abcd = tuple(s0)
    return ltc_fit.ltc_eval_rect(P, abcd) * (f0 * s1[0] + s1[1])


R_LIST = (0.05, 0.1, 0.2, 0.3, 0.4, 0.5, 0.6, 0.7, 0.8, 1.0)
TH_LIST = (0, 15, 30, 45, 60, 70, 80, 85, 89)
F0_LIST = (1.0, 0.2)


def evaluate_rects(lut, r_list=R_LIST, th_list=TH_LIST, f0_list=F0_LIST, cfgs=None):
    """全点の (r, theta, f0, 参照, LTC) を返す。"""
    cfgs = rect_configs() if cfgs is None else cfgs
    rows = []
    for r in r_list:
        for th in th_list:
            nov = math.cos(math.radians(th))
            q = RefQuad(r, nov)
            for P in cfgs:
                a, b = q.polygon(P)
                for f0 in f0_list:
                    rows.append((r, th, f0, f0 * a + b, ltc_value(P, r, nov, f0, lut), f0 * q.A + q.B))
    return np.array(rows)


def rel_errors(rows):
    # 誤差は「その (roughness, NoV, F0) の全半球の鏡面アルベド」に対する絶対誤差の割合（裾の小さい値の相対誤差は見ない）
    ref, got, tot = rows[:, 3], rows[:, 4], rows[:, 5]
    return np.abs(got - ref) / np.maximum(tot, 1.0e-3)


def error_table(rows):
    e = rel_errors(rows)
    out = []
    for r in sorted(set(rows[:, 0])):
        line = []
        for th in sorted(set(rows[:, 1])):
            m = (rows[:, 0] == r) & (rows[:, 1] == th)
            line.append(e[m].mean())
        out.append((r, line))
    return out


# ---------------------------------------------------------------------------------------------------------------
# テスト
# ---------------------------------------------------------------------------------------------------------------
@pytest.fixture(scope="module")
def lut():
    return ltc_fit.read_dds(LUT_PATH)


def test_dds_header_and_shape():
    raw = open(LUT_PATH, "rb").read()
    assert raw[:4] == b"DDS "
    size, flags, height, width, pitch, depth, mips = struct.unpack_from("<7I", raw, 4)
    assert (size, height, width, pitch, mips) == (124, N, N, N * 8, 1)
    assert raw[84:88] == b"DX10"
    dxgi, dim, misc, arr, misc2 = struct.unpack_from("<5I", raw, 128)
    assert (dxgi, dim, arr) == (10, 3, 2)
    assert len(raw) == 148 + 2 * N * N * 8


def test_lut_sane(lut):
    assert lut.shape == (2, N, N, 4)
    assert np.isfinite(lut).all()
    a, b, c, d = (lut[0, ..., k] for k in range(4))
    assert (a > 0).all() and (d >= 0).all()   # 視線が地平線すれすれ + 滑らかな面は d = 0 に潰れる
    assert (a * d - b * c >= 0).all()   # 向きを保つ
    A, B = lut[1, ..., 0], lut[1, ..., 1]
    assert (A >= 0).all() and (B >= 0).all()
    assert (A + B <= 1.0 + 2e-3).all()   # 方向アルベド（F=1）は 1 を超えない
    assert (lut[1, ..., 2:] == 0).all()
    # A + B（= ∫ f cos）の独立な検算: 半球の (theta, phi) 一様格子での直接積分（roughness >= 0.3 の数点）
    for (i, j) in ((63, 0), (40, 20), (30, 45), (25, 10)):
        alpha, nov = ltc_fit.texel_to_params(i, j)
        sv = math.sqrt(1 - nov * nov)
        V = np.array([sv, 0, nov])
        nt, npp = 1500, 720
        ct = (np.arange(nt) + 0.5) / nt
        ph = (np.arange(npp) + 0.5) / npp * 2 * math.pi
        st = np.sqrt(1 - ct * ct)
        Lx, Ly = np.outer(st, np.cos(ph)), np.outer(st, np.sin(ph))
        Lz = np.repeat(ct[:, None], npp, 1)
        H = np.stack([Lx + V[0], Ly + V[1], Lz + V[2]], -1)
        H /= np.linalg.norm(H, axis=-1, keepdims=True)
        f = ltc_fit.ggx_d(H[..., 2], alpha) * ltc_fit.smith_vis(Lz, nov, alpha) * Lz
        tot = float(f.sum() * (1.0 / nt) * (2 * math.pi / npp))
        assert abs(tot - (lut[1, j, i, 0] + lut[1, j, i, 1])) < 3e-3 + 3e-3 * tot


def test_lut_smooth_in_roughness(lut):
    """隣のテクセル（roughness 方向）との差。a, b, c, d は invM の形を相対値で見る（行列の大きさで割る）。"""
    s0 = lut[0]
    scale = np.sqrt(s0[..., 0] ** 2 + s0[..., 1] ** 2 + s0[..., 2] ** 2 + s0[..., 3] ** 2)
    n = s0 / scale[..., None]
    di = np.abs(np.diff(n, axis=1)).max(axis=-1)
    dj = np.abs(np.diff(n, axis=0)).max(axis=-1)
    assert di.max() < 0.2, di.max()
    assert dj.max() < 0.2, dj.max()
    ab = lut[1][..., :2]
    assert np.abs(np.diff(ab, axis=1)).max() < 0.15
    assert np.abs(np.diff(ab, axis=0)).max() < 0.15


def test_lookup_matches_texels(lut):
    for (i, j) in ((10, 20), (63, 0), (0, 63), (31, 31)):
        r = i / 63.0
        nov = 1.0 - (j / 63.0) ** 2
        s0, s1 = ltc_fit.lut_lookup(r, nov, lut)
        assert np.allclose(s0, lut[0, j, i], rtol=1e-6, atol=1e-6)
        assert np.allclose(s1, lut[1, j, i], rtol=1e-6, atol=1e-6)


def test_form_factor_identity():
    ident = (1.0, 0.0, 0.0, 1.0)
    # 真上の小さい矩形の余弦形状係数 ≈ A cos / (pi d^2) = 0.01 / pi（d = 10）
    P = rect_corners((0, 0, 10.0), (0, 0, -1), 0.0, size=1.0)
    v = ltc_fit.ltc_eval_rect(P, ident)
    assert abs(v - 1.0 / (math.pi * 100.0)) / (1.0 / (math.pi * 100.0)) < 0.01
    # 両面: 頂点の向きを逆にしても同じ
    assert ltc_fit.ltc_eval_rect(P[::-1], ident) == pytest.approx(v)
    # 全天を覆う巨大な矩形 -> 1 に近い
    big = rect_corners((0, 0, 0.01), (0, 0, -1), 0.0, size=2000.0)
    assert ltc_fit.ltc_eval_rect(big, ident) > 0.99


def test_disk_and_line_references():
    ident = (1.0, 0.0, 0.0, 1.0)
    # 真上の円盤: 立体角の余弦積分 = sin^2(alpha)（alpha = 半角）。clipped_sphere_form_factor は真上で厳密
    d = ltc_fit.ltc_eval_disk((0, 0, 2.0), (0, 0, -1), 0.5, ident)
    exact = 0.25 / (0.25 + 4.0)
    assert abs(d - exact) / exact < 0.01
    # 円盤の面積と等しい正方形は、遠方でほぼ同じ値
    sq = ltc_fit.ltc_eval_rect(rect_corners((0, 0, 8.0), (0, 0, -1), 0.0, size=math.sqrt(math.pi)), ident)
    dd = ltc_fit.ltc_eval_disk((0, 0, 8.0), (0, 0, -1), 1.0, ident)
    assert abs(sq - dd) / dd < 0.01
    # 線分は半径に比例する（細いので）
    l1 = ltc_fit.ltc_eval_line((-1, 0, 1.5), (1, 0, 1.5), 0.01, ident)
    l2 = ltc_fit.ltc_eval_line((-1, 0, 1.5), (1, 0, 1.5), 0.02, ident)
    assert l2 / l1 == pytest.approx(2.0, rel=0.02)


def test_disk_vs_bruteforce(lut):
    """円盤（24 角形）も矩形と同じ求積で照らす。平均相対誤差 3% 以内（矩形より緩い: 近似が 1 段増える）。"""
    errs = []
    for r in (0.3, 0.6, 1.0):
        for th in (0, 45, 80):
            nov = math.cos(math.radians(th))
            q = RefQuad(r, nov)
            for c, nrm in (((0.0, 0.0, 1.0), (0, 0, -1)), ((1.0, 0.5, 1.2), (-1.0, -0.5, -1.2)), ((-1.5, 0.0, 0.8), (1.5, 0, -0.8))):
                a_ref, b_ref = q.polygon(_disk_polygon(c, nrm, 0.5, 96))
                s0, s1 = ltc_fit.lut_lookup(r, nov, lut)
                got = ltc_fit.ltc_eval_disk(c, nrm, 0.5, tuple(s0)) * (s1[0] + s1[1])
                ref = a_ref + b_ref
                errs.append(abs(got - ref) / max(q.A + q.B, 1e-3))
    assert np.mean(errs) < 0.03, np.mean(errs)


def _disk_polygon(c, n, rad, k):
    n = np.asarray(n, float)
    n /= np.linalg.norm(n)
    ref = np.array([0.0, 1.0, 0.0]) if abs(n[1]) < 0.9 else np.array([1.0, 0.0, 0.0])
    t = np.cross(ref, n)
    t /= np.linalg.norm(t)
    b = np.cross(n, t)
    a = np.arange(k) * 2 * math.pi / k
    return np.asarray(c, float)[None] + rad * (np.cos(a)[:, None] * t + np.sin(a)[:, None] * b)


def test_rect_accuracy(lut):
    rows = evaluate_rects(lut)
    e = rel_errors(rows)
    table = error_table(rows)
    msg = "mean %.4f p95 %.4f max %.4f\n" % (e.mean(), np.percentile(e, 95), e.max())
    msg += "roughness x theta(%s)\n" % ",".join(str(t) for t in sorted(set(rows[:, 1])))
    for r, line in table:
        msg += "r=%.2f " % r + " ".join("%.3f" % x for x in line) + "\n"
    print(msg)
    assert e.mean() <= 0.02, msg


@pytest.mark.skipif(not os.environ.get("UNO_LTC_REGEN"), reason="UNO_LTC_REGEN=1 のときだけ（約 1 分）")
def test_committed_lut_reproduces(tmp_path):
    out = tmp_path / "ltc.dds"
    subprocess.check_call([sys.executable, "-X", "utf8", os.path.join(HERE, "ltc_fit.py"), "--out", str(out)])
    assert out.read_bytes() == open(LUT_PATH, "rb").read()
