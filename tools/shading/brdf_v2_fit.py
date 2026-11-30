"""BRDF v2（W2-C9 / MH-2）の数値基準と、解析近似の係数フィット。

  python -X utf8 tools/shading/brdf_v2_fit.py            # 今の係数の誤差の表（A / B の近似、LUT の双線形、EON の G(mu)）
  python -X utf8 tools/shading/brdf_v2_fit.py --fit      # A / B の係数を再フィットして印字（BrdfV2.hlsli の UnoV2AnalyticA / B と ShadingV2Math.h の AnalyticA / B へ手で写す）

作るもの（式は論文から自作。参照実装のコードは写していない）:
  * 相関型 Smith GGX（Heitz 2014）の split-sum A(mu, alpha) / B(mu, alpha) と E_1 = A + B（F0 = 1 の方向アルベド）。
  * A / B を別々に近似する有理式（光ごとの E_F(mu_i) 用。LUT を引かない）。分子 8 項 / 分母 7 項（1, m, r, m r, m^2, r^2, m^2 r, m r^2。分母は先頭の 1 を固定）。
  * EON（Portsmouth, Kutz, Hill 2025）の単一散乱の方向アルベド E_FON(mu) = A_f (1 + r G(mu)) の G(mu) の多項式近似。
D = GGX、V = height-correlated Smith。alpha = roughness^2。N = +Z。係数は roughness 0.04..1 の格子（mu 48 x roughness 48）で当てた（RMS: A 0.0137 / B 0.0025）。
"""
import sys
import numpy as np

PI = np.pi

# 今の係数（BrdfV2.hlsli / ShadingV2Math.h と同じ値）。並び = 分子 8 + 分母 7
COEF_A = np.array([-0.120782378, 3.20911388, 2.65753124, -18.9223994, 27.5928381, -1.54456685, -29.6217810, 18.9761540,
                   2.61262325, 0.121918267, -18.5495799, 26.0221529, 0.0157068389, -24.9752514, 21.9068114])
COEF_B = np.array([1.00687664, -2.26681848, -1.09414045, 2.19553611, 1.2261351, 0.40980452, -0.8922996, -0.59944291,
                   1.20854957, 0.40241278, -21.4072782, 18.64634954, 6.96790579, -29.12346537, 43.28952556])
# EON の G(mu) = ((((0.05163484 x - 0.28873711) x + 0.459733) x + 0.06617438) x),  x = 1 - mu
G_POLY = np.array([0.05163484, -0.28873711, 0.459733, 0.06617438, 0.0])


def split_sum(mu, rough, nu=1024, nphi=128):
    """相関型 V での (A, B)。H を GGX の CDF で重要度サンプル（u1 は中点則、phi は一様）。mu, rough はスカラまたは同形の配列。"""
    mu = np.asarray(mu, dtype=np.float64)
    rough = np.asarray(rough, dtype=np.float64)
    shp = np.broadcast(mu, rough).shape
    mu = np.broadcast_to(mu, shp).reshape(-1, 1, 1)
    a = np.broadcast_to(rough, shp).reshape(-1, 1, 1) ** 2
    a2 = a * a
    u1 = ((np.arange(nu) + 0.5) / nu).reshape(1, -1, 1)
    ph = (2.0 * PI * (np.arange(nphi) + 0.5) / nphi).reshape(1, 1, -1)
    ch = np.sqrt((1.0 - u1) / (1.0 + (a2 - 1.0) * u1))
    sh = np.sqrt(np.maximum(0.0, 1.0 - ch * ch))
    hx, hz = sh * np.cos(ph), ch
    vx, vz = np.sqrt(np.maximum(0.0, 1.0 - mu * mu)), mu
    voh = vx * hx + vz * hz
    lz = 2 * voh * hz - vz
    ok = (lz > 0) & (voh > 0)
    nol = np.maximum(lz, 0.0)
    vis = 0.5 / np.maximum(nol * np.sqrt(mu * mu * (1 - a2) + a2) + mu * np.sqrt(nol * nol * (1 - a2) + a2), 1e-12)
    w = np.where(ok, vis * nol * 4.0 * voh / np.maximum(hz, 1e-9), 0.0)   # f cos / pdf_L（pdf_H = D NoH、F = 1）
    fc = (1.0 - np.clip(voh, 0, 1)) ** 5
    A = (w * (1.0 - fc)).mean(axis=(1, 2)).reshape(shp)
    B = (w * fc).mean(axis=(1, 2)).reshape(shp)
    return A, B


def feats(m, r):
    return [np.ones_like(m), m, r, m * r, m * m, r * r, m * m * r, m * r * r]


def rat(c, m, r):
    f = feats(m, r)
    num = sum(c[i] * f[i] for i in range(8))
    den = 1.0 + sum(c[8 + i] * f[i + 1] for i in range(7))
    return num / np.maximum(den, 0.05)


def fit_rat(target, m, r):
    from scipy.optimize import least_squares
    F = np.stack([x.ravel() for x in feats(m, r)], 1)
    c0 = np.linalg.lstsq(F, target.ravel(), rcond=None)[0]
    best = None
    for s in range(4):
        x0 = np.concatenate([c0, np.random.default_rng(s).normal(0, 0.1, 7)])
        res = least_squares(lambda c: (rat(c, m, r) - target).ravel(), x0, method="lm", max_nfev=4000)
        e = np.abs(rat(res.x, m, r) - target)
        if best is None or e.max() < best[0]:
            best = (e.max(), res.x)
    return best[1]


def fon_g(mu, nth=400, nph=400):
    """Fujii Oren-Nayar の s/t 項の半球積分 G(mu) = (1/pi) * integral (s/t) mu_i dw_i（mu_o = mu、方位 0）。"""
    mu = np.asarray(mu, dtype=np.float64)
    out = np.zeros_like(mu)
    ct = (np.arange(nth) + 0.5) / nth
    ph = 2 * PI * (np.arange(nph) + 0.5) / nph
    CT, PH = np.meshgrid(ct, ph, indexing="ij")
    st = np.sqrt(1 - CT ** 2)
    for k, m in np.ndenumerate(mu):
        so = np.sqrt(max(0.0, 1 - m * m))
        dot = st * np.cos(PH) * so + CT * m
        s = dot - CT * m
        t = np.where(s > 0, np.maximum(CT, m), 1.0)
        out[k] = np.sum(s / t * CT) * (1.0 / nth) * (2 * PI / nph) / PI
    return out


def main():
    fit = "--fit" in sys.argv
    mus = (np.arange(48) + 0.5) / 48
    rs = 0.04 + 0.96 * (np.arange(48) + 0.5) / 48
    MU, R = np.meshgrid(mus, rs, indexing="ij")
    A, B = split_sum(MU, R, nu=256, nphi=48)
    cA, cB = (fit_rat(A, MU, R), fit_rat(B, MU, R)) if fit else (COEF_A, COEF_B)
    for name, c, t in (("A", cA, A), ("B", cB, B)):
        e = rat(c, MU, R) - t
        print(f"{name}: 近似の誤差 RMS {np.sqrt(np.mean(e ** 2)):.4f} / 最悪 {np.abs(e).max():.4f}")
    if fit:
        print("A coeffs", repr(cA))
        print("B coeffs", repr(cB))
    m = np.linspace(0.0, 1.0, 65)
    G = fon_g(np.clip(m, 1e-4, 1.0))
    x = 1.0 - m
    err = np.abs(np.polyval(G_POLY, x) - G).max()
    mid = (np.arange(200000) + 0.5) / 200000
    gavg = 2.0 * np.sum(np.polyval(G_POLY, 1 - mid) * mid) / len(mid)
    print(f"EON G(mu): G(0) = {G[0]:.6f}（c1 = 1/2 - 2/(3 pi) = {0.5 - 2 / (3 * PI):.6f}）、多項式の最悪誤差 {err:.5f}、半球平均 2∫G mu dmu = {gavg:.7f}")


if __name__ == "__main__":
    main()
