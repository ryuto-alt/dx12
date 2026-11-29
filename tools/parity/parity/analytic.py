"""Q2: 閉形式(解析解)との照合。パストレーサーを介さず「物理の式そのもの」でエンジンの線形出力を検算する。

  * ランバート平面 + 点光源(逆二乗): 平面上の各画素について
        L = albedo/π · Σ_i I_i · max(cosθ_i, 0) / d_i²        [nit]   (I_i = 光度 cd)
    を計算し、エンジンの線形画像(物理ライティング単位 = nit)と比べる。
  * カメラはエンジンの set_editor_camera と同じ: 左手系 Y-up・LookAtLH・垂直 FOV(既定 45°)・アスペクト = 幅/高さ。

これは**拡散だけの理想**なので、エンジン画像との差は「鏡面(F0=0.04 の GGX がわずかに足される)・環境光・相互反射」の分だけ出る。
仕様の `analytic` に許容(median / p95 の相対誤差)を書いて、逆二乗と cosθ と光度の単位が式どおりに効いているかを機械判定する。
UE も PT も要らない(UE は再インストールしない方針)。
"""
from __future__ import annotations

import numpy as np


def camera_rays(position, target, width: int, height: int, fov_deg: float = 45.0, up=(0.0, 1.0, 0.0)) -> tuple[np.ndarray, np.ndarray]:
    """画素中心を通る視線(原点 = カメラ位置、方向 = 正規化)。戻り値 (origin[3], dirs[H,W,3])。左手系 LookAtLH。"""
    eye = np.asarray(position, dtype=np.float64)
    fwd = np.asarray(target, dtype=np.float64) - eye
    fwd /= np.linalg.norm(fwd)
    right = np.cross(np.asarray(up, dtype=np.float64), fwd)
    right /= np.linalg.norm(right)
    upv = np.cross(fwd, right)
    t = np.tan(np.radians(fov_deg) / 2.0)
    aspect = width / height
    xs = (2.0 * (np.arange(width) + 0.5) / width - 1.0) * t * aspect
    ys = (1.0 - 2.0 * (np.arange(height) + 0.5) / height) * t
    d = xs[None, :, None] * right[None, None, :] + ys[:, None, None] * upv[None, None, :] + fwd[None, None, :]
    d /= np.linalg.norm(d, axis=-1, keepdims=True)
    return eye, d


def lambert_plane_point_lights(cam: dict, size: tuple[int, int], plane: dict, lights: list[dict]) -> tuple[np.ndarray, np.ndarray]:
    """平面の期待放射輝度 [nit]。戻り値 (L[H,W] (平面に当たらない画素は 0), mask[H,W] (当たった画素))。

    cam    = {position, target, fovDeg?}
    plane  = {point, normal, albedo, bounds?: {axis: [min, max]...}(平面上の有効範囲を世界座標の軸で切る。例 {"x":[-5,5],"y":[0.05,3.5]})}
    lights = [{pos, cd}]
    """
    w, h = size
    eye, dirs = camera_rays(cam["position"], cam["target"], w, h, float(cam.get("fovDeg", 45.0)))
    n = np.asarray(plane["normal"], dtype=np.float64)
    n /= np.linalg.norm(n)
    p0 = np.asarray(plane["point"], dtype=np.float64)
    denom = dirs @ n
    with np.errstate(divide="ignore", invalid="ignore"):
        tt = ((p0 - eye) @ n) / denom
    hit = eye[None, None, :] + dirs * tt[..., None]
    mask = (denom != 0) & (tt > 0)
    for ax, (lo, hi) in (plane.get("bounds") or {}).items():
        i = "xyz".index(ax)
        mask &= (hit[..., i] >= lo) & (hit[..., i] <= hi)
    L = np.zeros((h, w), dtype=np.float64)
    for li in lights:
        lp = np.asarray(li["pos"], dtype=np.float64)
        to = lp[None, None, :] - hit
        d2 = np.maximum((to * to).sum(-1), 1e-12)
        d = np.sqrt(d2)
        cos = np.maximum((to @ n) / d, 0.0)
        L += float(li["cd"]) * cos / d2
    L *= float(plane["albedo"]) / np.pi
    L[~mask] = 0.0
    return L, mask


def compare(expected: np.ndarray, mask: np.ndarray, lin_rgb: np.ndarray, min_luminance: float = 0.0) -> dict:
    """エンジンの線形画像(グレー面なので輝度 = 平均チャンネル)と期待値の相対誤差の統計。min_luminance 未満の画素は除く(暗部の量子化・環境光)。"""
    lum = lin_rgb.mean(-1).astype(np.float64)
    sel = mask & (expected > max(min_luminance, 1e-9))
    if not sel.any():
        return {"pixels": 0, "median_rel": None, "p95_rel": None, "mean_rel": None, "bias": None}
    rel = (lum[sel] - expected[sel]) / expected[sel]
    return {"pixels": int(sel.sum()), "median_rel": float(np.median(np.abs(rel))), "p95_rel": float(np.percentile(np.abs(rel), 95)),
            "mean_rel": float(np.mean(np.abs(rel))), "bias": float(np.median(rel)),
            "expected_range_nit": [float(expected[sel].min()), float(expected[sel].max())]}


def check(spec_analytic: dict, cameras: dict[str, dict], camera_name: str, lin_rgb: np.ndarray) -> dict | None:
    """仕様の analytic[] のうち camera_name に該当するものを評価する。無ければ None。"""
    out = []
    for a in spec_analytic if isinstance(spec_analytic, list) else [spec_analytic]:
        if a.get("camera") != camera_name:
            continue
        cam = cameras[camera_name]
        h, w = lin_rgb.shape[:2]
        if a["kind"] != "lambert_plane_point_lights":
            raise ValueError(f"analytic.kind が不明: {a['kind']}")
        expected, mask = lambert_plane_point_lights(cam, (w, h), a["plane"], a["lights"])
        stats = compare(expected, mask, lin_rgb, float(a.get("minLuminanceNit", 0.0)))
        tol = a.get("tolerance") or {}
        reasons = []
        if stats["pixels"] == 0:
            reasons.append("平面に当たる画素が無い(カメラと平面の指定を確認)")
        for k in ("median_rel", "p95_rel", "mean_rel"):
            if k in tol and stats.get(k) is not None and stats[k] > float(tol[k]):
                reasons.append(f"analytic: {k} = {stats[k]:.3g} が許容 {float(tol[k]):g} を超えた")
        if "bias_abs" in tol and stats.get("bias") is not None and abs(stats["bias"]) > float(tol["bias_abs"]):
            reasons.append(f"analytic: 系統誤差 bias = {stats['bias']:+.3g} が許容 ±{float(tol['bias_abs']):g} を超えた")
        out.append({"kind": a["kind"], "name": a.get("name", a["kind"]), **stats, "tolerance": tol, "reasons": reasons})
    return {"checks": out, "reasons": [r for c in out for r in c["reasons"]]} if out else None


# ══════════════════════════════════════════════════════════════════════════════
# 体積光(フォグ)の閉形式(W2-NB-C3)。C7(フォグ V2)・C8(FogVolume)の受け入れの物差し。
#
# ここの式は「エンジンの froxel フォグが解くはずの物理」そのもの。エンジンの画像を見ずに期待値を作る(エンジンのコードを写さない)。
#   * 単一散乱(太陽 1 灯 + 等方の環境光)。多重散乱は無い(エンジンも持たない)。
#   * 均質な媒質の箱(消散 σ_t = density、散乱 σ_s = density × albedo)。視線が箱を横切る弦の長さ [a,b] だけ散乱・減衰する。
#   * 光が媒質の中で弱まる分(光の消散)は既定で入れない = エンジンの froxel は太陽を CSM の可視率だけで引き、媒質の中の減衰を持たない
#     (FogScatter.hlsl)。`light_extinction=True` で入れた値は「情報」(密度が大きいシーンでどれだけ差が出るか)。
#   * 位相関数: V1 は Henyey-Greenstein(g = anisotropy)。V2 は HG + Draine の混合(Jendersie & d'Eon, SIGGRAPH 2023 Talks
#     "An Approximate Mie Scattering Function for Fog and Cloud Rendering" の近似式。水滴径 d µm → 4 つの係数)。
#     どちらも全球の積分が 1(`integrate_phase_sphere`)。★V2 の係数の当てはめ式は論文の式から自作したもの。C7 は同じ式を
#     HLSL に書き、`hg_draine_params` の値と 1e-5 で突き合わせる(test_fog_analytic.py の表)。
# 座標・カメラはこのファイルの先頭と同じ(左手系 Y-up・LookAtLH・垂直 FOV)。太陽の向きは lighting_scene.to_toward_sun と同じ。
# ══════════════════════════════════════════════════════════════════════════════

FOG_D_MIN_UM, FOG_D_MAX_UM = 5.0, 50.0     # 論文の当てはめが有効な水滴径(µm)


def hg_phase(cos_t, g: float):
    """Henyey-Greenstein。p = (1-g²) / (4π (1+g²-2g cosθ)^1.5)。球面の積分は 1。cosθ = dot(視線の向き, 太陽へ向かう向き)。"""
    g2 = g * g
    d = np.maximum(1.0 + g2 - 2.0 * g * np.asarray(cos_t, dtype=np.float64), 1e-12)
    return (1.0 - g2) / (4.0 * np.pi * d * np.sqrt(d))


def draine_phase(cos_t, g: float, alpha: float):
    """Draine(2003)の位相関数。p = (1-g²) / (4π (1+α(1+2g²)/3)) × (1+α cos²θ) / (1+g²-2g cosθ)^1.5。球面の積分は 1。"""
    c = np.asarray(cos_t, dtype=np.float64)
    g2 = g * g
    d = np.maximum(1.0 + g2 - 2.0 * g * c, 1e-12)
    norm = (1.0 - g2) / (4.0 * np.pi * (1.0 + alpha * (1.0 + 2.0 * g2) / 3.0))
    return norm * (1.0 + alpha * c * c) / (d * np.sqrt(d))


def hg_draine_params(d_um: float) -> dict:
    """水滴の直径 d [µm](5〜50)→ {g_hg, g_d, alpha, w_d}。Jendersie & d'Eon 2023 の当てはめ式(論文の式。コードは写していない)。"""
    d = float(d_um)
    if not (FOG_D_MIN_UM <= d <= FOG_D_MAX_UM):
        raise ValueError(f"水滴径 {d} µm は当てはめの範囲({FOG_D_MIN_UM:g}〜{FOG_D_MAX_UM:g})の外")
    return {"g_hg": float(np.exp(-0.0990567 / (d - 1.67154))),
            "g_d": float(np.exp(-2.20679 / (d + 3.91029) - 0.428934)),
            "alpha": float(np.exp(3.62489 - 8.29288 / (d + 5.52825))),
            "w_d": float(np.exp(-0.599085 / (d - 0.641583) - 0.665888))}


def hg_draine_phase(cos_t, d_um: float):
    """HG と Draine の混合 (1-w_d)·HG(g_hg) + w_d·Draine(g_d, α)。前方の鋭いピークと後方の暈の両方を持つ。球面の積分は 1。"""
    p = hg_draine_params(d_um)
    return (1.0 - p["w_d"]) * hg_phase(cos_t, p["g_hg"]) + p["w_d"] * draine_phase(cos_t, p["g_d"], p["alpha"])


def integrate_phase_sphere(phase_fn, n_theta: int = 200_000, n_phi: int = 8) -> float:
    """位相関数を全球(θ × φ の中点則。方向は 3 次元のベクトルで作り、軸との内積を渡す)で積分する。戻り値は 1 に近いはず。
    鋭いピーク(d=50µm で g≈0.998、幅 ~0.06 rad)も dθ = π/200000 で十分に解像する。"""
    th = (np.arange(n_theta) + 0.5) * (np.pi / n_theta)
    ph = (np.arange(n_phi) + 0.5) * (2.0 * np.pi / n_phi)
    axis = np.array([0.0, 0.0, 1.0])
    total = 0.0
    chunk = 20_000
    for i in range(0, n_theta, chunk):
        t = th[i:i + chunk]
        dirs = np.stack([np.sin(t)[:, None] * np.cos(ph)[None, :], np.sin(t)[:, None] * np.sin(ph)[None, :],
                         np.broadcast_to(np.cos(t)[:, None], (len(t), n_phi))], axis=-1)
        c = dirs @ axis
        total += float((phase_fn(c) * np.sin(t)[:, None]).sum())
    return total * (np.pi / n_theta) * (2.0 * np.pi / n_phi)


def phase_by_name(kind: str, anisotropy: float = 0.3, droplet_um: float = 20.0):
    """位相関数の名前(spec の phase)→ cosθ の関数。'hg'(V1。g = anisotropy)| 'hg_draine'(V2。水滴径 droplet_um)| 'iso'。"""
    if kind == "hg":
        return lambda c: hg_phase(c, anisotropy)
    if kind == "hg_draine":
        return lambda c: hg_draine_phase(c, droplet_um)
    if kind == "iso":
        return lambda c: np.full_like(np.asarray(c, dtype=np.float64), 1.0 / (4.0 * np.pi))
    raise ValueError(f"位相関数が不明: {kind}")


def ray_box_chord(origin, dirs, lo, hi) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    """光線 origin + t·dirs(正規化済み)と軸平行の箱 [lo,hi] の交差(スラブ法)。戻り値 (t_in, t_out, hit)。
    origin は [3] か dirs と同じ形。箱の内側から出る光線は t_in < 0(呼び出し側で max(t_in, 0))。dirs は [...,3]。"""
    o = np.broadcast_to(np.asarray(origin, dtype=np.float64), dirs.shape)
    lo = np.asarray(lo, dtype=np.float64)
    hi = np.asarray(hi, dtype=np.float64)
    tn = np.full(dirs.shape[:-1], -np.inf)
    tf = np.full(dirs.shape[:-1], np.inf)
    ok = np.ones(dirs.shape[:-1], bool)
    for a in range(3):
        d = dirs[..., a]
        parallel = np.abs(d) < 1e-12
        safe = np.where(parallel, 1.0, d)
        t0 = np.where(parallel, -np.inf, (lo[a] - o[..., a]) / safe)
        t1 = np.where(parallel, np.inf, (hi[a] - o[..., a]) / safe)
        ok &= ~parallel | ((o[..., a] >= lo[a]) & (o[..., a] <= hi[a]))
        tn = np.maximum(tn, np.minimum(t0, t1))
        tf = np.minimum(tf, np.maximum(t0, t1))
    hit = ok & (tf >= np.maximum(tn, 0.0))
    return tn, tf, hit


def plane_hit_distance(eye, dirs, point, normal) -> np.ndarray:
    """視線と平面の交点までの距離 t(当たらない画素は inf)。"""
    n = np.asarray(normal, dtype=np.float64)
    n = n / np.linalg.norm(n)
    denom = dirs @ n
    with np.errstate(divide="ignore", invalid="ignore"):
        t = ((np.asarray(point, dtype=np.float64) - np.asarray(eye, dtype=np.float64)) @ n) / denom
    return np.where((denom != 0) & (t > 0), t, np.inf)


def toward_sun(azimuth_deg: float, elevation_deg: float) -> np.ndarray:
    """太陽が見える向き(+Z = 方位 0°・+X = 90°。LightMath.h の SunAnglesToDirection と同じ)。lighting_scene.to_toward_sun と同値。"""
    az, el = np.radians(azimuth_deg), np.radians(elevation_deg)
    return np.array([np.cos(el) * np.sin(az), np.sin(el), np.cos(el) * np.cos(az)], dtype=np.float64)




def ray_parallelepiped_chord(eye, dirs, corner, e1, e2, e3) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    """視線と平行六面体 {corner + u1·e1 + u2·e2 + u3·e3 | u ∈ [0,1]³} の交差 (t_in, t_out, hit)。
    窓から差す光の柱(光芒)のように、斜めに押し出した箱の弦を出すのに使う。dirs は正規化していなくてもよい(t は同じ媒介変数)。"""
    M = np.stack([np.asarray(e1, dtype=np.float64), np.asarray(e2, dtype=np.float64), np.asarray(e3, dtype=np.float64)], axis=1)
    Minv = np.linalg.inv(M)
    u0 = Minv @ (np.asarray(eye, dtype=np.float64) - np.asarray(corner, dtype=np.float64))
    du = dirs @ Minv.T
    return ray_box_chord(u0, du, np.zeros(3), np.ones(3))


def window_prisms(windows: list[dict], to_sun, length: float = 40.0) -> list[tuple]:
    """窓の開口(平面 axis = value 上の矩形)から太陽の向きの逆(光の進む向き)へ length だけ押し出した光の柱の一覧 [(corner, e1, e2, e3)]。
    windows の要素 = {"axis": "x", "values": [x0, x1(壁の厚みの内と外。複数なら全部を通る柱 = 積集合)], "range": {"y": [lo, hi], "z": [lo, hi]}}。
    柱の中の点は、太陽へ向かう直線が開口を通る = 日向。部屋の外側(開口より太陽側)は呼び出し側が箱で切る。"""
    L = np.asarray(to_sun, dtype=np.float64)
    L = L / np.linalg.norm(L)
    out = []
    for w in windows:
        ax = "xyz".index(w["axis"])
        others = [a for a in range(3) if a != ax]
        for v in w["values"]:
            # 開口の矩形の 2 辺 + 光の進む向き(-L)。-L の ax 成分が 0 だと柱が潰れる(太陽が窓の面と平行)ので弾く
            if abs(L[ax]) < 1e-6:
                raise ValueError("太陽の向きが窓の面と平行(柱が作れない)")
            lo = np.zeros(3)
            lo[ax] = float(v)
            e1 = np.zeros(3)
            e2 = np.zeros(3)
            for a, e in zip(others, (e1, e2)):
                rng = w["range"]["xyz"[a]]
                lo[a] = float(rng[0])
                e[a] = float(rng[1]) - float(rng[0])
            e3 = -L * (float(length) / abs(L[ax]))      # 光の進む向き(-L)へ押し出す。軸方向の長さ = length
            out.append((lo, e1, e2, e3))
    return out


def room_surface(eye, dirs, lo, hi, openings=()) -> tuple[np.ndarray, np.ndarray]:
    """部屋(箱の内側。eye は内側)の壁・床・天井までの距離と、有効な画素のマスク。
    openings = [{"axis": "x", "value": -4.0, "range": {"y": [..], "z": [..]}, "tol": 0.05}] … 壁の開口(窓)。視線がそこから外へ出る画素は無効(空が見える)。"""
    _, tout, hit = ray_box_chord(eye, dirs, lo, hi)
    t = np.where(hit, tout, np.inf)
    ok = hit & np.isfinite(t)
    pts = np.asarray(eye, dtype=np.float64)[None, None, :] + dirs * np.where(ok, t, 0.0)[..., None]
    for o in openings:
        ax = "xyz".index(o["axis"])
        near = np.abs(pts[..., ax] - float(o["value"])) <= float(o.get("tol", 0.05))
        inside = np.ones(near.shape, bool)
        for k, rng in o["range"].items():
            a = "xyz".index(k)
            inside &= (pts[..., a] >= rng[0]) & (pts[..., a] <= rng[1])
        ok &= ~(near & inside)
    return t, ok


def fog_segments(eye, dirs, t_surface, medium: dict, lit_prisms=None):
    """視線の媒質の中の区間 [a,b] と、そのうち太陽が届く区間 [l1,l2]。戻り値 (a, b, l1, l2, ok, lit)(ok = 媒質を通る画素、lit = 日向の区間がある画素)。
    a = max(箱に入る距離, 0)、b = min(出る距離, t_surface)、[l1,l2] = [a,b] ∩ 光の柱の弦(lit_prisms が None なら [a,b])。lit でない画素は l1 = l2 = a。"""
    tin, tout, hit = ray_box_chord(eye, dirs, medium["min"], medium["max"])
    a = np.clip(tin, 0.0, None)
    b = np.minimum(tout, t_surface)
    ok = hit & (b > a)
    l1, l2 = a.copy(), b.copy()
    if lit_prisms:
        for (c0, e1, e2, e3) in lit_prisms:
            pin, pout, phit = ray_parallelepiped_chord(eye, dirs, c0, e1, e2, e3)
            l1 = np.where(phit, np.maximum(l1, pin), np.inf)
            l2 = np.where(phit, np.minimum(l2, pout), -np.inf)
    lit = ok & (l2 > l1)
    l1 = np.where(lit, l1, a)
    l2 = np.where(lit, l2, a)
    return a, b, l1, l2, ok, lit


def fog_single_scatter(eye, dirs, t_surface, medium: dict, sigma_t: float, albedo, sun_dir_to_sun, sun_radiance, phase_fn,
                       ambient=(0.0, 0.0, 0.0), light_extinction: bool = False, lit_prisms=None, n_quad: int = 64):
    """均質な箱の媒質を視線が通るときの単一散乱の閉形式。

    eye[3]・dirs[H,W,3](正規化)・t_surface[H,W](不透明な面までの距離。空は inf)・medium = {min:[3], max:[3]}(箱)。
    sigma_t = 消散(density)、albedo[3] = 散乱アルベド(σ_s = σ_t·albedo)、sun_dir_to_sun[3] = 太陽へ向かう向き、
    sun_radiance[3] = 太陽の色 × 強さ(エンジンの lightColorF3)、phase_fn(cosθ)、ambient[3] = 環境散乱(等方)。
    cosθ = dot(視線の向き, 太陽へ向かう向き)(= エンジンの dot(-V, L))。
    lit_prisms = None(太陽は全域に届く)| window_prisms() の戻り値(その積集合の中だけ太陽が届く。窓から差す光芒)。
    戻り値 (inscatter[H,W,3], transmittance[H,W](面までの透過率), chord[H,W](媒質の中の距離 b-a))。
    inscatter = ∫_a^b σ_s · iso · e^{-σ_t(s-a)} ds + ∫_{l1}^{l2} σ_s · sun · p(cosθ) · e^{-σ_t(s-a)} ds
      a = max(箱に入る距離, 0)、b = min(出る距離, t_surface)、[l1,l2] = [a,b] ∩ 光の柱の弦(柱が無ければ [a,b])、iso = ambient/4π。
    light_extinction=False(既定)は太陽が媒質の中で減衰しない(エンジンの froxel と同じ)→ 全部が閉形式。
    True は光路上の減衰 exp(-σ_t·l_sun(s))(l_sun = 点から媒質の箱を太陽の向きに出るまで)を [l1,l2] 上で数値積分する(情報用)。
    """
    eye = np.asarray(eye, dtype=np.float64)
    albedo = np.asarray(albedo, dtype=np.float64)
    sun_radiance = np.asarray(sun_radiance, dtype=np.float64)
    ambient = np.asarray(ambient, dtype=np.float64)
    L = np.asarray(sun_dir_to_sun, dtype=np.float64)
    L = L / np.linalg.norm(L)
    a, b, l1, l2, ok, lit = fog_segments(eye, dirs, t_surface, medium, lit_prisms)
    chord = np.where(ok, b - a, 0.0)
    st = float(sigma_t)
    T = np.exp(-st * chord)

    def seg(x0, x1):                                            # ∫_{x0}^{x1} exp(-σ_t (s-a)) ds
        if st <= 0:
            return x1 - x0
        return (np.exp(-st * (x0 - a)) - np.exp(-st * (x1 - a))) / st

    iso = ambient / (4.0 * np.pi)
    ph = phase_fn(dirs @ L)                                     # [H,W]
    amb = (iso * st * albedo)[None, None, :] * np.where(ok, seg(a, b), 0.0)[..., None]
    if not light_extinction:
        sun = sun_radiance[None, None, :] * ph[..., None] * (st * albedo)[None, None, :] * np.where(lit, seg(l1, l2), 0.0)[..., None]
    else:
        x, w = np.polynomial.legendre.leggauss(n_quad)
        acc = np.zeros(dirs.shape[:-1])
        for xi, wi in zip(0.5 * (x + 1.0), 0.5 * w):
            s = l1 + (l2 - l1) * xi
            pts = eye[None, None, :] + dirs * s[..., None]
            _, t_exit, _ = ray_box_chord(pts, np.broadcast_to(L, pts.shape), medium["min"], medium["max"])
            acc += wi * (l2 - l1) * np.exp(-st * (s - a)) * np.exp(-st * np.clip(t_exit, 0.0, None))
        sun = sun_radiance[None, None, :] * ph[..., None] * (st * albedo)[None, None, :] * np.where(lit, acc, 0.0)[..., None]
    return amb + sun, T, chord


def fog_transmittance(chord, sigma_t: float) -> np.ndarray:
    """媒質の中の弦の長さ → 透過率 exp(-σ_t·chord)(C8 の 3% の物差し)。"""
    return np.exp(-float(sigma_t) * np.asarray(chord, dtype=np.float64))


def compare_ratio(expected: np.ndarray, measured: np.ndarray, mask: np.ndarray, min_expected: float = 1e-6) -> dict:
    """measured と expected(同じ形のスカラー画像)の相対誤差の統計。compare() と同じキー(median_rel / p95_rel / mean_rel / bias)。"""
    sel = mask & (expected > min_expected)
    if not sel.any():
        return {"pixels": 0, "median_rel": None, "p95_rel": None, "mean_rel": None, "bias": None}
    rel = (measured[sel] - expected[sel]) / expected[sel]
    return {"pixels": int(sel.sum()), "median_rel": float(np.median(np.abs(rel))), "p95_rel": float(np.percentile(np.abs(rel), 95)),
            "mean_rel": float(np.mean(np.abs(rel))), "bias": float(np.median(rel)),
            "expected_range": [float(expected[sel].min()), float(expected[sel].max())]}
