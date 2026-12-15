#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""LTC（Linearly Transformed Cosines）面光源 LUT の生成器と参照実装。numpy / scipy を使う（決定的）。

  python tools/gen/ltc_fit.py                       -> assets/engine/ltc/ltc_ggx_v2.dds
  python tools/gen/ltc_fit.py --out PATH --size 16  （小さい表の試作。--size 64 が本番）

出力: DDS（DX10 ヘッダ）、DXGI_FORMAT_R16G16B16A16_FLOAT(10)、Texture2D 配列、64x64、arraySize=2、mip 1。
  スライス 0 = (a, b, c, d)  逆行列 invM = [[a,0,b],[0,1,0],[c,0,d]]（局所フレーム、行優先）
  スライス 1 = (A, B, 0, 0)  鏡面アルベド = F0 * A + B（A = ∫ f cos (1-w)、B = ∫ f cos w、w = (1-VoH)^5、F=1 の f）
  テクセル (i, j): i = 横 = roughness（perceptual r = i/63、alpha = max(r^2, 1e-3)）、j = 縦（NoV = 1 - (j/63)^2）。
  局所フレーム: Z = N、X = normalize(V - N (N.V))、Y = cross(N, X)。V = (sin, 0, cos)。
  LTC の密度 D_o(w) = max(wc.z, 0)/pi * |det invM| / |invM w|^3、wc = normalize(invM w)。

手法: Heitz, Dupuy, Hill, Neubelt "Real-Time Polygonal-Light Shading with Linearly Transformed Cosines"
(SIGGRAPH 2016) の論文の手法（等方 GGX を、BRDF の平均方向に向けた LTC = 3 自由度 (m11, m22, m13) + 回転で近似する）を
参考に自作したフィット。論文の文章と式だけを参照し、公開のコードと表は読んでいない。
  - 目的関数: 半球の BRDF*cos/norm と LTC 密度の二乗差。GGX の半ベクトル重点（NDF の逆 CDF の格子）で積分し、
    下半球（地平線の下）へ漏れる LTC の密度も target = 0 として罰する（形状係数は地平線で切らないため）
  - 最適化: scipy の Nelder-Mead。roughness を粗い方から細かい方へ、視線角を順に、隣のテクセルの解をウォームスタート。
    m11 / m22 は対数で持つ。
BRDF の式の出典（shaders/forward/BrdfV2.hlsli）:
  D        = UnoV2D(NoH, alpha, gain=1)     a2 / (pi d^2)、d = NoH^2 (a2 - 1) + 1
             ★hlsl の分母の下限 max(pi d^2, 1e-7) は float32 の針の頂点の保護。LUT は物理の D（下限なし）で積分する（D_DENOM_FLOOR = 0）。
  V        = UnoV2Vis(NoL, NoV, alpha)      0.5 / (NoL sqrt(NoV^2 (1-a2) + a2) + NoV sqrt(NoL^2 (1-a2) + a2))  （相関型 Smith）
  f        = D V F（UnoV2Specular の CORRELATED 経路、gain = 1）。F はこの LUT では A / B の分解で扱い、マルチスキャッタ補償は含めない。
  alpha    = roughness^2（LUT は max(r^2, 1e-3)）

公開関数（HLSL へ写す参照）: lut_lookup, ltc_eval_rect, ltc_eval_disk, ltc_eval_line, ltc_eval_polygon（地平線は厳密に切る）, clipped_sphere_form_factor（旧: 切らない近似。比較用）。
"""
import argparse
import math
import os
import struct
import sys

import numpy as np

SIZE = 64
D_DENOM_FLOOR = 0.0   # hlsl の UnoV2D は 1e-7。LUT は 0（物理の GGX）。
ALPHA_MIN = 1.0e-3
NOV_MIN = 1.0e-4      # NoV = 0 の完全な地平線は計算だけ 1e-4 に持ち上げる（テクセル値の引数は仕様どおり）
DXGI_R16G16B16A16_FLOAT = 10
HEADER_BYTES = 148


# ---------------------------------------------------------------------------------------------------------------
# BRDF
# ---------------------------------------------------------------------------------------------------------------
def ggx_d(noh, alpha):
    a2 = alpha * alpha
    d = noh * noh * (a2 - 1.0) + 1.0
    return a2 / np.maximum(math.pi * d * d, D_DENOM_FLOOR + 1.0e-300)


def smith_vis(nol, nov, alpha):
    a2 = alpha * alpha
    gv = nol * np.sqrt(nov * nov * (1.0 - a2) + a2)
    gl = nov * np.sqrt(nol * nol * (1.0 - a2) + a2)
    return 0.5 / np.maximum(gv + gl, 1.0e-12)


def texel_to_params(i, j, size=SIZE):
    """テクセル (i, j) -> (alpha, NoV)。i = roughness、j = sqrt(1 - NoV)。"""
    r = i / (size - 1.0)
    s = j / (size - 1.0)
    return max(r * r, ALPHA_MIN), 1.0 - s * s


def ggx_half_vector_grid(nu, nphi, alpha, full_circle):
    """GGX の NDF（pdf = D NoH）の逆 CDF の層別格子。(H [N,3], 重みの係数) を返す。"""
    u = (np.arange(nu) + 0.5) / nu
    t2 = alpha * alpha * u / (1.0 - u)
    cos_t = 1.0 / np.sqrt(1.0 + t2)
    sin_t = np.sqrt(t2) * cos_t
    span = 2.0 * math.pi if full_circle else math.pi
    phi = (np.arange(nphi) + 0.5) / nphi * span
    H = np.empty((nu, nphi, 3))
    H[..., 0] = sin_t[:, None] * np.cos(phi)[None, :]
    H[..., 1] = sin_t[:, None] * np.sin(phi)[None, :]
    H[..., 2] = cos_t[:, None]
    return H.reshape(-1, 3)


def sample_brdf(nov, alpha, nu, nphi, full_circle=False):
    """V = (sqrt(1-nov^2), 0, nov) に対する重点格子。
    戻り: L [M,3]、1/(N pdf_L) の重み wq [M]（dω の積分 = Σ g * wq）、f*cos（F=1）、VoH、有効（L.z > 0）。
    半円（full_circle=False）は y 対称を使い、積分値は wq を 2 倍して全周の代わりにする。"""
    sv = math.sqrt(max(0.0, 1.0 - nov * nov))
    V = np.array([sv, 0.0, nov])
    H = ggx_half_vector_grid(nu, nphi, alpha, full_circle)
    voh = H @ V
    keep = voh > 1.0e-9
    H, voh = H[keep], voh[keep]
    L = 2.0 * voh[:, None] * H - V[None, :]
    noh = H[:, 2]
    nol = L[:, 2]
    n_total = nu * nphi * (1 if full_circle else 1)
    pdf_l = ggx_d(noh, alpha) * noh / (4.0 * voh)
    wq = 1.0 / (n_total * np.maximum(pdf_l, 1.0e-300))
    if not full_circle:
        wq = wq * 2.0 / 2.0   # 半円の格子の平均 = 全周の平均（y 対称）。係数は付けない
    up = nol > 0.0
    fcos = np.where(up, ggx_d(noh, alpha) * smith_vis(np.maximum(nol, 1.0e-12), nov, alpha) * np.maximum(nol, 0.0), 0.0)
    return L, wq, fcos, voh, up


def lut_ab(nov, alpha, nu=384, nphi=192):
    """A = ∫ f cos (1-w) dL、B = ∫ f cos w dL（f は F=1、積分は半球全体）。重み付き積分は f cos / pdf = 4 V NoL VoH / NoH の平均。"""
    nov = max(nov, NOV_MIN)
    L, wq, fcos, voh, up = sample_brdf(nov, alpha, nu, nphi)
    w = (1.0 - np.clip(voh, 0.0, 1.0)) ** 5
    g = fcos * wq
    return float(np.sum(g * (1.0 - w))), float(np.sum(g * w))


# ---------------------------------------------------------------------------------------------------------------
# LTC の密度と形状係数
# ---------------------------------------------------------------------------------------------------------------
def make_inv_m(params, theta_a):
    """params = (log m11, log m22, m13)、theta_a = 平均方向の角度。戻り: 正規化済み (a, b, c, d)（invM = [[a,0,b],[0,1,0],[c,0,d]]）。
    invM_total = invM3 * R^T、invM3 = inverse([[m11,0,m13],[0,m22,0],[0,0,1]])、R^T の XZ ブロック = [[c,-s],[s,c]]。"""
    m11, m22, m13 = math.exp(params[0]), math.exp(params[1]), params[2]
    i3 = np.array([[1.0 / m11, -m13 / m11], [0.0, 1.0]])
    s, c = math.sin(theta_a), math.cos(theta_a)
    rt = np.array([[c, -s], [s, c]])
    blk = i3 @ rt / (1.0 / m22)
    return float(blk[0, 0]), float(blk[0, 1]), float(blk[1, 0]), float(blk[1, 1])


def ltc_density(L, abcd):
    """単位球上の LTC 密度 D_o(w)（全球で 1）。L は [N,3]。"""
    a, b, c, d = abcd
    x = a * L[:, 0] + b * L[:, 2]
    y = L[:, 1]
    z = c * L[:, 0] + d * L[:, 2]
    n2 = x * x + y * y + z * z
    n = np.sqrt(n2)
    det = abs(a * d - b * c)
    return np.maximum(z / n, 0.0) / math.pi * det / (n2 * n)


def clipped_sphere_form_factor(f):
    """Hill-Heitz の近似。f は辺の和（未正規化）の形状係数ベクトル。"""
    l = math.sqrt(float(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]))
    return max((l * l + float(f[2])) / (l + 1.0), 0.0)


def _edge_vec(v1, v2):
    """辺のベクトル形状係数への寄与 = acos(v1.v2) * normalize(v1 x v2)（v1, v2 は単位ベクトル）。"""
    cr = np.cross(v1, v2)
    s = float(np.linalg.norm(cr))
    th = math.acos(max(-1.0, min(1.0, float(np.dot(v1, v2)))))
    if s < 1.0e-9:
        return cr * (th / 1.0e-9) if th < 1.0e-6 else cr * 0.0
    return cr * (th / s)


def ltc_eval_polygon(points, inv_m):
    """局所フレームの凸多角形の LTC 積分（全球で 1 に正規化）。向きの規約: dot(cross(P1-P0, P2-P0), P0) > 0 の並びが表（正の値）。
    例: 真上（+Z）の水平な矩形は xy 平面へ射影して反時計回り。逆向きに並べると 0（片面）。
    inv_m = (a, b, c, d)。M^-1 で変換した多角形を地平線（z = 0）で**厳密に**切ってから、辺ごとのベクトル形状係数の z 成分の和 / (2π) を返す
    （シェーダ Ltc.hlsli の UnoLtcPolygon と同じ手順。球の LUT による近似は使わない: 切らない近似は M^-1 の変換後に地平線をまたぐ
    多角形で 10〜50% ずれたため。計画書 §2.8.2 C4 の「切らない」から読み替えた）。"""
    a, b, c, d = inv_m
    p = np.asarray(points, dtype=np.float64)
    q = np.stack([a * p[:, 0] + b * p[:, 2], p[:, 1], c * p[:, 0] + d * p[:, 2]], axis=1)
    q = clip_polygon_z(q)
    if len(q) < 3:
        return 0.0
    q = q / np.linalg.norm(q, axis=1, keepdims=True)
    fz = 0.0
    n = len(q)
    for k in range(n):
        fz += float(_edge_vec(q[k], q[(k + 1) % n])[2])
    return max(fz / (2.0 * math.pi), 0.0)


def clip_polygon_z(q):
    """多角形（[N,3]）を z >= 0 の半空間で切る（Sutherland-Hodgman）。頂点が 3 つ未満になったら空。"""
    out = []
    n = len(q)
    for k in range(n):
        a, b = q[k], q[(k + 1) % n]
        ia, ib = a[2] >= 0.0, b[2] >= 0.0
        if ia:
            out.append(a)
        if ia != ib:
            t = a[2] / (a[2] - b[2])
            out.append(a + (b - a) * t)
    return np.array(out) if out else np.zeros((0, 3))


def ltc_eval_rect(P, inv_m, two_sided=True):
    """局所フレームの矩形 4 頂点 P [4,3] の LTC 積分。two_sided の場合、裏から見ても同じ値（頂点の並びの向きを自動で揃える）。
    向きの規約は ltc_eval_polygon と同じ（片面のときの表）。"""
    p = np.asarray(P, dtype=np.float64)
    if two_sided:
        n = np.cross(p[1] - p[0], p[2] - p[0])
        if float(np.dot(n, p[0])) < 0.0:
            p = p[::-1]
    return ltc_eval_polygon(p, inv_m)


def ltc_eval_disk(center, normal, radius, inv_m, segments=24, two_sided=True):
    """円盤（局所フレーム）。24 角形の近似（円に外接しない: 頂点を円周上に置き、面積比 sin(2π/n)/(2π/n) = 0.9886 を半径で補正する）。"""
    c = np.asarray(center, dtype=np.float64)
    n = np.asarray(normal, dtype=np.float64)
    n = n / np.linalg.norm(n)
    ref = np.array([0.0, 1.0, 0.0]) if abs(n[1]) < 0.9 else np.array([1.0, 0.0, 0.0])
    t = np.cross(ref, n)
    t /= np.linalg.norm(t)
    bt = np.cross(n, t)
    rad = radius / math.sqrt(math.sin(2.0 * math.pi / segments) / (2.0 * math.pi / segments))
    ang = np.arange(segments) * (2.0 * math.pi / segments)
    pts = c[None, :] + rad * (np.cos(ang)[:, None] * t[None, :] + np.sin(ang)[:, None] * bt[None, :])
    if two_sided:
        if float(np.dot(np.cross(pts[1] - pts[0], pts[2] - pts[0]), pts[0])) < 0.0:
            pts = pts[::-1]
    return ltc_eval_polygon(pts, inv_m)


def ltc_eval_line(p0, p1, radius, inv_m):
    """線分（チューブ。局所フレーム）。Heitz & Hill 2017 の閉形式は使わず、太さ 2*radius の細い矩形（点から見て正対）で近似する。"""
    a = np.asarray(p0, dtype=np.float64)
    b = np.asarray(p1, dtype=np.float64)
    mid = 0.5 * (a + b)
    axis = b - a
    side = np.cross(axis, mid)
    ln = np.linalg.norm(side)
    if ln < 1.0e-9:
        side = np.cross(axis, np.array([0.0, 0.0, 1.0]))
        ln = np.linalg.norm(side)
    side = side / ln * radius
    return ltc_eval_rect(np.stack([a - side, a + side, b + side, b - side]), inv_m)


# ---------------------------------------------------------------------------------------------------------------
# テーブルの読み出し（HLSL の LTC_Sample の写し）
# ---------------------------------------------------------------------------------------------------------------
def lut_uv(r, nov, size=SIZE):
    """uv = (r, sqrt(1 - NoV)) * ((size-1)/size) + 0.5/size（テクセル中心規約）。"""
    s = math.sqrt(max(0.0, 1.0 - nov))
    k = (size - 1.0) / size
    return r * k + 0.5 / size, s * k + 0.5 / size


_LUT_CACHE = {}


def load_lut(path=None):
    """コミット済みの DDS を [2, 64, 64, 4] の float64（float16 で量子化された値）で返す。"""
    path = path or default_lut_path()
    if path not in _LUT_CACHE:
        _LUT_CACHE[path] = read_dds(path)
    return _LUT_CACHE[path]


def lut_lookup(r, nov, lut=None):
    """双線形補間（Texture2D 配列の LINEAR サンプラ、CLAMP）。戻り: (slice0 の 4 値, slice1 の 4 値)。"""
    t = load_lut() if lut is None else lut
    size = t.shape[1]
    u, v = lut_uv(r, nov, size)
    x = min(max(u * size - 0.5, 0.0), size - 1.0)
    y = min(max(v * size - 0.5, 0.0), size - 1.0)
    x0, y0 = int(math.floor(x)), int(math.floor(y))
    x1, y1 = min(x0 + 1, size - 1), min(y0 + 1, size - 1)
    fx, fy = x - x0, y - y0
    out = []
    for s in range(2):
        a = t[s, y0, x0] * (1 - fx) + t[s, y0, x1] * fx
        b = t[s, y1, x0] * (1 - fx) + t[s, y1, x1] * fx
        out.append(a * (1 - fy) + b * fy)
    return out[0], out[1]


# ---------------------------------------------------------------------------------------------------------------
# フィット
# ---------------------------------------------------------------------------------------------------------------
FIT_NU, FIT_NPHI = 48, 28


class _Cell:
    """1 テクセルのフィット用の標本（重点格子 + 粗い一様球）。"""

    def __init__(self, nov, alpha):
        nov = max(nov, NOV_MIN)
        self.nov, self.alpha = nov, alpha
        L, wq, fcos, voh, up = sample_brdf(nov, alpha, FIT_NU, FIT_NPHI)
        norm = float(np.sum(fcos * wq))   # ∫ f cos（F=1）= A + B
        self.norm = norm
        # 平均方向（y = 0）
        avg = np.sum((fcos * wq)[:, None] * L, axis=0) / max(norm, 1e-300)
        self.theta_a = math.atan2(avg[0], avg[2])
        # 二乗誤差を ∫ T^2 で正規化
        self.L_imp = L
        self.T_imp = fcos / max(norm, 1e-300)
        # 半円の格子は y >= 0 だけなので、y 反転を足して全周の標本にする（密度は y 対称）
        self.w_imp = 0.5 * 2.0 * wq   # 重点の重みの半分（もう半分は一様球）
        # 一様球（下半球の漏れと裾の安全網）
        nt, npp = 14, 24
        ct = (np.arange(nt) + 0.5) / nt * 2.0 - 1.0
        ph = (np.arange(npp) + 0.5) / npp * 2.0 * math.pi
        st = np.sqrt(1.0 - ct * ct)
        U = np.stack([(st[:, None] * np.cos(ph)[None, :]).ravel(), (st[:, None] * np.sin(ph)[None, :]).ravel(),
                      np.repeat(ct, npp)], axis=1)
        nol = U[:, 2]
        sv = math.sqrt(max(0.0, 1.0 - nov * nov))
        Vv = np.array([sv, 0.0, nov])
        Hh = U + Vv[None, :]
        hl = np.linalg.norm(Hh, axis=1)
        Hh = Hh / np.maximum(hl, 1e-12)[:, None]
        noh = Hh[:, 2]
        f = ggx_d(noh, alpha) * smith_vis(np.maximum(nol, 1e-9), nov, alpha) * np.maximum(nol, 0.0)
        self.L_uni = U
        self.T_uni = np.where(nol > 0.0, f, 0.0) / max(norm, 1e-300)
        self.w_uni = np.full(len(U), 0.5 * 4.0 * math.pi / len(U))
        self.L_all = np.concatenate([self.L_imp, self.L_uni])
        self.T_all = np.concatenate([self.T_imp, self.T_uni])
        self.w_all = np.concatenate([self.w_imp, self.w_uni])
        self.t2 = float(np.sum(self.w_all * self.T_all ** 2))

    def error(self, params):
        try:
            abcd = make_inv_m(params, self.theta_a)
        except (OverflowError, ValueError):
            return 1.0e30
        D = ltc_density(self.L_all, abcd)
        e = float(np.sum(self.w_all * (D - self.T_all) ** 2)) / self.t2
        if not math.isfinite(e):
            return 1.0e30
        return e


def fit_cell(i, j, inits, size=SIZE):
    """inits: 開始点の候補の列。最も誤差の小さい解 (params, error, theta_a, A, B, abcd) を返す。"""
    from scipy.optimize import minimize
    alpha, nov = texel_to_params(i, j, size)
    cell = _Cell(nov, alpha)
    best = None
    for p0 in inits:
        p = np.array(p0, dtype=np.float64)
        r = None
        for _ in range(3):   # 再始動（Nelder-Mead の停滞を外す）
            step = 0.15
            sim = np.array([p, p + [step, 0, 0], p + [0, step, 0], p + [0, 0, step * 0.5]])
            r = minimize(cell.error, p, method="Nelder-Mead",
                         options=dict(initial_simplex=sim, xatol=1e-5, fatol=1e-12, maxiter=500, maxfev=600))
            if np.linalg.norm(r.x - p) < 1e-4:
                p = r.x
                break
            p = r.x
        if best is None or r.fun < best[1]:
            best = (r.x.copy(), float(r.fun))
    return best[0], best[1], cell.theta_a, cell.norm


def _initial_params(alpha):
    s = max(alpha, 0.02)
    return (math.log(s), math.log(s), 0.0)


def _fit_job(args):
    i, j, inits, size = args
    return (i, j) + fit_cell(i, j, inits, size)


def build_tables(size=SIZE, workers=0, verbose=False):
    """全テクセルをフィットして slice0 [size,size,4]（行 = j、列 = i）と slice1 を返す。"""
    from concurrent.futures import ProcessPoolExecutor
    params = {}
    slice0 = np.zeros((size, size, 4))
    slice1 = np.zeros((size, size, 4))
    errs = np.zeros((size, size))
    # 波面: d = (size-1-i) + j。(i+1, j) と (i, j-1) の解を開始点にする。
    order = []
    for d in range(2 * size - 1):
        cells = [(size - 1 - (d - j), j) for j in range(size) if 0 <= d - j < size]
        order.append(cells)
    ex = ProcessPoolExecutor(max_workers=workers or None) if workers != 1 else None
    try:
        for cells in order:
            jobs = []
            for (i, j) in cells:
                inits = []
                if i + 1 < size and (i + 1, j) in params:
                    inits.append(params[(i + 1, j)])
                if j > 0 and (i, j - 1) in params:
                    inits.append(params[(i, j - 1)])
                if not inits:
                    inits.append(_initial_params(texel_to_params(i, j, size)[0]))
                jobs.append((i, j, inits, size))
            res = list(ex.map(_fit_job, jobs)) if ex else [_fit_job(x) for x in jobs]
            for (i, j, p, e, th, norm) in res:
                params[(i, j)] = tuple(p)
                a, b, c, d_ = make_inv_m(p, th)
                slice0[j, i] = (a, b, c, d_)
                errs[j, i] = e
                alpha, nov = texel_to_params(i, j, size)
                A, B = lut_ab(nov, alpha)
                slice1[j, i] = (A, B, 0.0, 0.0)
            if verbose:
                print("diag", len(cells), "max err", max(r[3] for r in res), file=sys.stderr, flush=True)
    finally:
        if ex:
            ex.shutdown()
    return slice0, slice1, errs


# ---------------------------------------------------------------------------------------------------------------
# DDS
# ---------------------------------------------------------------------------------------------------------------
def write_dds(path, slices):
    """slices: [N, H, W, 4] の float。float16 に量子化して DX10 ヘッダの Texture2D 配列（R16G16B16A16_FLOAT、mip 1）で書く。"""
    arr = np.asarray(slices)
    n, h, w, _ = arr.shape
    data = arr.astype("<f2").tobytes()
    ddsd = 0x1 | 0x2 | 0x4 | 0x1000 | 0x8   # CAPS | HEIGHT | WIDTH | PIXELFORMAT | PITCH
    header = b"DDS " + struct.pack("<7I11I", 124, ddsd, h, w, w * 8, 0, 1, *([0] * 11))
    header += struct.pack("<II4sIIIII", 32, 0x4, b"DX10", 0, 0, 0, 0, 0)
    header += struct.pack("<5I", 0x1000, 0, 0, 0, 0)
    header += struct.pack("<5I", DXGI_R16G16B16A16_FLOAT, 3, 0, n, 0)
    assert len(header) == HEADER_BYTES
    with open(path, "wb") as f:
        f.write(header + data)


def read_dds(path):
    """write_dds の出力（DX10 ヘッダ、R16G16B16A16_FLOAT）を [N, H, W, 4] の float64 で返す。"""
    raw = open(path, "rb").read()
    assert raw[:4] == b"DDS ", "DDS ではない"
    size, flags, h, w, pitch, depth, mips = struct.unpack_from("<7I", raw, 4)
    assert size == 124 and raw[84:88] == b"DX10", "DX10 ヘッダではない"
    dxgi, dim, misc, arr, misc2 = struct.unpack_from("<5I", raw, 128)
    assert dxgi == DXGI_R16G16B16A16_FLOAT and dim == 3, "形式が違う"
    body = np.frombuffer(raw, dtype="<f2", offset=HEADER_BYTES)
    assert body.size == arr * h * w * 4, "データ長が合わない"
    return body.reshape(arr, h, w, 4).astype(np.float64)


def default_lut_path():
    root = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
    return os.path.join(root, "assets", "engine", "ltc", "ltc_ggx_v2.dds")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--out", default=default_lut_path())
    ap.add_argument("--size", type=int, default=SIZE)
    ap.add_argument("--workers", type=int, default=0, help="0 = CPU 数、1 = 直列")
    ap.add_argument("--verbose", action="store_true")
    args = ap.parse_args()
    s0, s1, errs = build_tables(args.size, args.workers, args.verbose)
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    write_dds(args.out, np.stack([s0, s1]))
    print("wrote", args.out, "fit error (relative L2): max %.4g mean %.4g" % (errs.max(), errs.mean()))


if __name__ == "__main__":
    main()
