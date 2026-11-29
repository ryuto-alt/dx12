"""体積光の閉形式(parity.analytic の fog_* / 位相関数)の単体テスト(W2-NB-C3)。エンジン不要。

閉形式は「別の方法(視線に沿った細かい数値積分)」と突き合わせる。式を 2 通りで書いて一致させることで、
閉形式の取り違え(cosθ の向き・弦の取り方・減衰の掛け方)を落とす。
"""
import numpy as np
import pytest

from parity import analytic as A

TOL_PHASE = 1e-3


# ── 位相関数 ────────────────────────────────────────────────────────────────

@pytest.mark.parametrize("d", [5.0, 10.0, 20.0, 35.0, 50.0])
def test_hg_draine_integrates_to_one(d):
    assert A.integrate_phase_sphere(lambda c: A.hg_draine_phase(c, d)) == pytest.approx(1.0, abs=TOL_PHASE)


@pytest.mark.parametrize("g", [0.0, 0.3, 0.6, 0.8, 0.95])
def test_hg_integrates_to_one(g):
    assert A.integrate_phase_sphere(lambda c: A.hg_phase(c, g)) == pytest.approx(1.0, abs=TOL_PHASE)


def test_draine_integrates_to_one():
    for g, alpha in ((0.5, 0.0), (0.6, 27.0), (0.3, 5.0)):
        assert A.integrate_phase_sphere(lambda c: A.draine_phase(c, g, alpha)) == pytest.approx(1.0, abs=TOL_PHASE)


def test_hg_draine_params_table():
    """C7 が HLSL に書く係数の表(論文の式から自作)。値を変えたら C7 の HLSL も揃える。"""
    want = {5.0: (0.970677964, 0.508341616, 17.068098494, 0.447829490),
            20.0: (0.994610049, 0.593790585, 27.113693722, 0.498159484),
            50.0: (0.997952443, 0.625084470, 32.315427791, 0.507618324)}
    for d, (g_hg, g_d, alpha, w_d) in want.items():
        p = A.hg_draine_params(d)
        assert p["g_hg"] == pytest.approx(g_hg, abs=1e-8)
        assert p["g_d"] == pytest.approx(g_d, abs=1e-8)
        assert p["alpha"] == pytest.approx(alpha, abs=1e-7)
        assert p["w_d"] == pytest.approx(w_d, abs=1e-8)


def test_hg_draine_has_forward_peak_and_back_halo():
    c = np.array([1.0, 0.0, -1.0])
    p = A.hg_draine_phase(c, 20.0)
    iso = 1.0 / (4.0 * np.pi)
    assert p[0] > 20 * iso          # 前方の鋭いピーク
    assert p[2] > 0.05 * iso        # 後方の暈(HG だけだとほぼ 0)
    assert A.hg_phase(c, 0.9946)[2] < p[2]


def test_hg_draine_rejects_out_of_range():
    for d in (4.0, 60.0):
        with pytest.raises(ValueError):
            A.hg_draine_params(d)


def test_phase_direction_convention_forward_when_looking_at_sun():
    """cosθ = dot(視線, 太陽へ向かう向き)。太陽を見ているとき(cos=+1)は g>0 で最大(エンジンの dot(-V, L))。"""
    toward = A.toward_sun(120.0, 35.0)
    assert toward == pytest.approx(np.array([np.cos(np.radians(35)) * np.sin(np.radians(120)), np.sin(np.radians(35)),
                                             np.cos(np.radians(35)) * np.cos(np.radians(120))]))
    assert A.hg_phase(1.0, 0.6) > A.hg_phase(-1.0, 0.6)


# ── 幾何 ────────────────────────────────────────────────────────────────────

def test_ray_box_chord_basic():
    d = np.array([[[1.0, 0.0, 0.0], [0.0, 1.0, 0.0], [-1.0, 0.0, 0.0]]])
    tin, tout, hit = A.ray_box_chord(np.array([-5.0, 0.0, 0.0]), d, [-1, -1, -1], [1, 1, 1])
    assert hit.tolist() == [[True, False, False]]
    assert (tin[0, 0], tout[0, 0]) == (4.0, 6.0)
    # 箱の内側から出る: t_in < 0
    tin, tout, hit = A.ray_box_chord(np.array([0.0, 0.0, 0.0]), d[:, :1], [-1, -1, -1], [1, 1, 1])
    assert hit[0, 0] and tin[0, 0] == -1.0 and tout[0, 0] == 1.0


def test_ray_parallelepiped_matches_axis_box_and_shear():
    d = np.array([[[0.6, 0.0, 0.8]]])
    eye = np.array([0.0, 0.5, 0.0])
    a = A.ray_box_chord(eye, d, [1, 0, 1], [3, 1, 3])
    b = A.ray_parallelepiped_chord(eye, d, [1, 0, 1], [2, 0, 0], [0, 1, 0], [0, 0, 2])
    assert all(np.allclose(x, y) for x, y in zip(a, b))
    # ずらした柱: 点が柱の中にあることを座標で確かめる
    c0, e1, e2, e3 = np.array([0.0, 0.0, 0.0]), np.array([0.0, 1.0, 0.0]), np.array([0.0, 0.0, 1.0]), np.array([2.0, -1.0, 0.0])
    tin, tout, hit = A.ray_parallelepiped_chord(np.array([-1.0, 0.5, 0.5]), np.array([[[1.0, 0.0, 0.0]]]), c0, e1, e2, e3)
    assert hit[0, 0]
    for t in (tin[0, 0], tout[0, 0]):
        p = np.array([-1.0 + t, 0.5, 0.5]) - c0
        u = np.linalg.solve(np.stack([e1, e2, e3], 1), p)
        assert np.all(u >= -1e-9) and np.all(u <= 1 + 1e-9)


# ── 単一散乱の閉形式 vs 視線に沿った数値積分 ──────────────────────────────────────

def _march(eye, dirs, t_surf, medium, st, albedo, L, sun, phase, ambient, prisms, extinction, n=6000):
    """独立な実装: 視線を n 分割して、各点の媒質の中か・日向か・光の減衰を直接評価する。"""
    H, W = dirs.shape[:2]
    acc = np.zeros((H, W, 3))
    tmax = np.minimum(t_surf, 60.0)
    ds = tmax / n
    cos = dirs @ L
    ph = phase(cos)
    lo, hi = np.asarray(medium["min"]), np.asarray(medium["max"])
    inb = lambda p: np.all((p >= lo) & (p <= hi), axis=-1)
    inside_prev_len = np.zeros((H, W))
    for i in range(n):
        s = (i + 0.5) * ds
        p = eye[None, None, :] + dirs * s[..., None]
        m = inb(p)
        lit = np.ones((H, W), bool)
        if prisms:
            for (c0, e1, e2, e3) in prisms:
                u = (p - c0) @ np.linalg.inv(np.stack([e1, e2, e3], 1)).T
                lit &= np.all((u >= 0) & (u <= 1), axis=-1)
        tr = np.exp(-st * inside_prev_len)
        src = (ambient / (4 * np.pi))[None, None, :] + sun[None, None, :] * ph[..., None] * lit[..., None] * \
              (np.exp(-st * np.clip(A.ray_box_chord(p, np.broadcast_to(L, p.shape), lo, hi)[1], 0, None))[..., None] if extinction else 1.0)
        acc += np.where(m[..., None], src * (st * np.asarray(albedo))[None, None, :] * (tr * ds)[..., None], 0.0)
        inside_prev_len += np.where(m, ds, 0.0)
    return acc, np.exp(-st * inside_prev_len)


def _setup():
    eye = np.array([0.0, 4.0, 0.0])
    _, dirs = A.camera_rays(eye, [7.1, 0.0, -4.1], 24, 14, 45.0)
    t_surf = A.plane_hit_distance(eye, dirs, [0, 0, 0], [0, 1, 0])
    return eye, dirs, t_surf


@pytest.mark.parametrize("phase_name", ["hg", "hg_draine", "iso"])
def test_single_scatter_matches_ray_march(phase_name):
    eye, dirs, t_surf = _setup()
    medium = {"min": [-40, 0, -40], "max": [40, 40, 40]}
    L = A.toward_sun(120, 35)
    sun = np.array([3.0, 2.5, 2.0])
    phase = A.phase_by_name(phase_name, 0.6, 20.0)
    amb = np.array([0.2, 0.24, 0.32])
    ins, T, chord = A.fog_single_scatter(eye, dirs, t_surf, medium, 0.08, [1, 0.9, 0.8], L, sun, phase, amb)
    ref, Tref = _march(eye, dirs, t_surf, medium, 0.08, [1, 0.9, 0.8], L, sun, phase, amb, None, False)
    assert np.allclose(ins, ref, rtol=2e-3, atol=1e-6)
    assert np.allclose(T, Tref, rtol=2e-3)
    assert np.allclose(T, A.fog_transmittance(chord, 0.08))


def test_camera_outside_box_and_partial_chord():
    eye, dirs, t_surf = _setup()
    medium = {"min": [-3, 1.0, -3], "max": [3, 2.5, 3]}     # カメラ(y=4)は箱の外。視線は箱の上から入り、床の手前で出る
    L = A.toward_sun(200, 50)
    ins, T, chord = A.fog_single_scatter(eye, dirs, t_surf, medium, 0.2, [1, 1, 1], L, np.array([3.0] * 3), A.phase_by_name("hg", 0.5), [0.1] * 3)
    ref, Tref = _march(eye, dirs, t_surf, medium, 0.2, [1, 1, 1], L, np.array([3.0] * 3), A.phase_by_name("hg", 0.5), np.array([0.1] * 3), None, False)
    assert (chord > 0).any() and (chord == 0).any()
    assert np.allclose(ins, ref, rtol=3e-3, atol=2e-3 * ref.max())   # 箱の縁は刻みの量子化で数 1e-4 ずれる
    assert np.allclose(T, Tref, rtol=3e-3)


def test_window_shaft_matches_ray_march():
    """窓から差す光の柱の中だけ太陽が届く(LS-E)。"""
    eye = np.array([3.3, 1.7, -2.7])
    _, dirs = A.camera_rays(eye, [-2, 0.9, 1], 40, 24, 45.0)
    room = {"min": [-4.0, 0.0, -3.0], "max": [4.0, 3.2, 3.0]}
    t_surf, ok = A.room_surface(eye, dirs, room["min"], room["max"], [{"axis": "x", "value": -4.0, "range": {"y": [1.0, 2.4], "z": [-1.0, 1.0]}, "tol": 0.05}])
    L = A.toward_sun(270, 33)
    prisms = A.window_prisms([{"axis": "x", "values": [-4.0, -4.2], "range": {"y": [1.0, 2.4], "z": [-1.0, 1.0]}}], L)
    sun = np.array([3.0] * 3)
    ph = A.phase_by_name("hg_draine", 0.3, 20.0)
    ins, T, chord = A.fog_single_scatter(eye, dirs, t_surf, room, 0.05, [1, 1, 1], L, sun, ph, [0.2, 0.24, 0.32], lit_prisms=prisms)
    ref, Tref = _march(eye, dirs, np.where(np.isfinite(t_surf), t_surf, 0.0), room, 0.05, [1, 1, 1], L, sun, ph, np.array([0.2, 0.24, 0.32]), prisms, False)
    sel = ok
    assert sel.sum() > 100
    assert np.allclose(ins[sel], ref[sel], rtol=5e-3, atol=1e-5)
    a, b, l1, l2, okm, lit = A.fog_segments(eye, dirs, t_surf, room, prisms)
    assert lit[sel].any() and (~lit[sel & okm]).any()            # 日向と日陰の両方の画素がある
    assert np.all(l2[lit] > l1[lit]) and np.all(l1[lit] >= a[lit] - 1e-9) and np.all(l2[lit] <= b[lit] + 1e-9)


def test_room_surface_masks_the_window():
    eye = np.array([3.3, 1.7, -2.7])
    _, dirs = A.camera_rays(eye, [-4.0, 1.7, 0.0], 40, 24, 45.0)         # 窓をまっすぐ見る
    opening = {"axis": "x", "value": -4.0, "range": {"y": [1.0, 2.4], "z": [-1.0, 1.0]}, "tol": 0.05}
    _, ok_all = A.room_surface(eye, dirs, [-4, 0, -3], [4, 3.2, 3], [])
    _, ok = A.room_surface(eye, dirs, [-4, 0, -3], [4, 3.2, 3], [opening])
    assert ok_all.all() and (~ok).any() and ok.any()


def test_light_extinction_reduces_sun_term_and_is_info_only():
    eye, dirs, t_surf = _setup()
    medium = {"min": [-40, 0, -40], "max": [40, 12, 40]}
    L = A.toward_sun(120, 35)
    args = (eye, dirs, t_surf, medium, 0.08, [1, 1, 1], L, np.array([3.0] * 3), A.phase_by_name("hg", 0.6), [0, 0, 0])
    ins0, _, _ = A.fog_single_scatter(*args)
    ins1, _, _ = A.fog_single_scatter(*args, light_extinction=True)
    ref, _ = _march(eye, dirs, t_surf, medium, 0.08, [1, 1, 1], L, np.array([3.0] * 3), A.phase_by_name("hg", 0.6), np.zeros(3), None, True)
    assert np.all(ins1 <= ins0 + 1e-12) and (ins1 < ins0 * 0.99).any()
    assert np.allclose(ins1, ref, rtol=5e-3, atol=1e-6)


def test_zero_density_is_zero():
    eye, dirs, t_surf = _setup()
    ins, T, chord = A.fog_single_scatter(eye, dirs, t_surf, {"min": [-40, 0, -40], "max": [40, 40, 40]}, 0.0, [1, 1, 1],
                                         A.toward_sun(0, 40), np.array([3.0] * 3), A.phase_by_name("iso"), [0.2] * 3)
    assert np.all(ins == 0) and np.all(T == 1)


def test_compare_ratio_stats():
    exp = np.full((4, 4), 2.0)
    meas = exp * 1.04
    st = A.compare_ratio(exp, meas, np.ones((4, 4), bool))
    assert st["median_rel"] == pytest.approx(0.04) and st["bias"] == pytest.approx(0.04) and st["pixels"] == 16
    assert A.compare_ratio(exp, meas, np.zeros((4, 4), bool))["pixels"] == 0
