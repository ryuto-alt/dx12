"""VFX-02b(W2 / DN4)の検査: 降水・ほこり・霧・煙の柱・溶接の火花・蛍・歪みの法線。
被覆 5〜90%、+Y が -Y の 1.5 倍以上、MV の補間がクロスフェードより +3dB、雪片の 60° 回転誤差 2% 以下、
歪みの法線の長さ 1 ± 1/255 とタイルの継ぎ目、コミット済み資産の整合。sha の固定は test_bake.py の test_bake_sha_stable(全資産を 2 回焼く)。"""
import os

import numpy as np
import pytest

import bake
import ddsio
import distort
import flipbook as fb
import precip
import sprites
import test_bake as tb

ASSET_DIR = bake.DEFAULT_OUT


def coverage(alpha):
    """枠ごとの被覆率(不透明度 > 0.1 の画素の割合)。alpha: [F,h,w]"""
    return (alpha > 0.1).mean(axis=(1, 2))


def _sprite_sets():
    return {
        "rain_streak": precip.rain_streak(),
        "rain_splash": precip.rain_splash(),
        "snowflake": precip.snowflake(),
        "weld_spark": sprites.weld_spark(),
        "glow_soft": sprites.glow_soft(),
    }


# ---------------------------------------------------------------- スプライト
@pytest.mark.parametrize("name", ["rain_streak", "rain_splash", "snowflake", "weld_spark", "glow_soft"])
def test_sprite_coverage_and_range(name):
    fr = _sprite_sets()[name]
    assert fr.dtype == np.float32 and fr.min() >= 0 and fr.max() <= 1
    cov = coverage(fr[..., 1])
    assert cov.min() >= 0.05 and cov.max() <= 0.90, f"{name}: 被覆 {cov.min():.3f}..{cov.max():.3f}"
    assert fr[:, 0, :, 1].max() < 0.05 and fr[:, :, 0, 1].max() < 0.05 and fr[:, :, -1, 1].max() < 0.05  # 枠の端が切れていない


def test_rain_streak_shape():
    fr = precip.rain_streak()
    assert fr.shape == (16, 128, 32, 4)  # 縦長
    a = fr[..., 1]
    prof = a.max(axis=2)  # 行ごとの最大の不透明度 [16,128]
    assert (prof.argmax(axis=1) >= 64).all()  # いちばん濃い所(頭)は枠の下半分
    assert prof[:, :8].max() < 0.05 and prof[:, -3:].max() < 0.05  # 上下の端は空
    assert (prof.max(axis=1) > 0.5).all()
    assert len({round(float(x.sum()), 3) for x in a}) >= 14  # 16 種が違う形


def test_rain_splash_evolves():
    a = precip.rain_splash()[..., 1]
    xs = np.arange(a.shape[2], dtype=np.float64)

    def spread(f):  # 列方向の広がり(標準偏差)
        w = f.sum(axis=0).astype(np.float64)
        m = (w * xs).sum() / w.sum()
        return np.sqrt((w * (xs - m) ** 2).sum() / w.sum())
    assert spread(a[-1]) > spread(a[0]) * 1.8  # 輪が広がる
    assert a.max() > 0.8


def _rot60(img):
    """画像を中心まわりに 60° 回す(2 次線形の再標本化。枠は正方形で、中心は枠の中心)。"""
    h, w = img.shape
    v, u = np.mgrid[0:h, 0:w].astype(np.float32)
    x = (u + 0.5) / w * 2 - 1
    y = (v + 0.5) / h * 2 - 1
    c, s = np.cos(np.pi / 3), np.sin(np.pi / 3)
    xs, ys = c * x + s * y, -s * x + c * y   # 逆写像
    return fb._bilinear(img[..., None], (xs + 1) / 2, (ys + 1) / 2)[..., 0]


def test_snowflake_six_fold_symmetry():
    fr = precip.snowflake()
    assert fr.shape == (16, 64, 64, 4)
    errs = []
    for f in fr:
        a = f[..., 1]
        # 60° 回した絵が元の絵と合う。誤差 = 平均絶対差(階調 0..1 に対する割合)
        errs.append(float(np.abs(_rot60(a) - a).mean()))
        assert np.allclose(a, a[::-1], atol=1e-4), "上下の鏡映は一致する"
    assert max(errs) <= 0.02, f"60° 回転の誤差 {max(errs) * 100:.2f}% > 2%"
    assert len({round(float(f[..., 1].sum()), 2) for f in fr}) >= 14  # 16 種が互いに違う


# ---------------------------------------------------------------- 歪みの法線
def _decode_n(a):
    return a[..., :3].astype(np.float64) / 32767.0


@pytest.mark.parametrize("make", [lambda: distort.heat_haze_n(256), lambda: distort.shockwave_n(512)], ids=["heat_haze_n", "shockwave_n"])
def test_distort_normals_unit_length(make):
    a = make()
    L = np.sqrt((_decode_n(a) ** 2).sum(axis=-1))
    assert np.abs(L - 1.0).max() <= 1.0 / 255, f"法線の長さの誤差 {np.abs(L - 1).max():.5f}"
    assert _decode_n(a)[..., 2].min() > 0.3  # 手前向き
    assert a[..., 3].min() >= 0


def test_heat_haze_tiles_seamlessly():
    n = _decode_n(distort.heat_haze_n(256))

    def seam_err(x, axis):
        """継ぎ目をまたぐ 2 階差分(直線からのずれ)の最大。周期的なタイルなら、内部と同じく小さい。"""
        x = np.moveaxis(x, axis, 0)
        return max(np.abs(x[-1] - 2 * x[0] + x[1]).max(), np.abs(x[-2] - 2 * x[-1] + x[0]).max())
    for axis in (0, 1):
        assert seam_err(n, axis) <= 1.0 / 255, f"継ぎ目の誤差(axis {axis})"
    # 継ぎ目が周期的でなければ(例: 端を 1 画素ずらして貼ると)この指標は大きく外れる = 指標が効いている
    bad = np.concatenate([n[:, :-1], n[:, 1:2]], axis=1)  # 1 列ずらした別物ではなく、故意に不連続にした版
    bad[:, 0] = n[:, n.shape[1] // 2]
    assert seam_err(bad, 1) > 1.0 / 255
    assert np.sqrt((n[..., :2] ** 2).sum(-1)).max() > 0.25 and n[..., 0].std() > 0.03  # 単調でない


def test_shockwave_ring():
    n = _decode_n(distort.shockwave_n(512))
    c = 256
    # 輪の外側(r = 0.7)は外向き、内側(r = 0.5)は内向き。右方向の列で見る
    assert n[c, c + int(0.70 * 256), 0] > 0.15 and n[c, c + int(0.50 * 256), 0] < -0.15
    assert n[c - int(0.70 * 256), c, 1] > 0.15  # 上の外側は +y(上向き)
    assert np.abs(n[0, :, :2]).max() < 1e-3 and np.abs(n[c, c, :2]).max() < 1e-3  # 枠の端と中心は歪まない
    assert 0.5 < np.sqrt((n[..., :2] ** 2).sum(-1)).max() <= distort.TILT_SHOCK + 1e-3


# ---------------------------------------------------------------- コミット済みの W2 資産
def _manifest():
    return tb._manifest()


def _entry(name):
    return _manifest()["files"][name]


def _load_rlu_dbf(prefix):
    e = _entry(f"{prefix}_6way_rlu.dds")
    _d, r = ddsio.read_dds(os.path.join(ASSET_DIR, f"{prefix}_6way_rlu.dds"))
    _d, b = ddsio.read_dds(os.path.join(ASSET_DIR, f"{prefix}_6way_dbf.dds"))
    return (e, fb.unpack_atlas(r.astype(np.float32) / 255.0, e["cols"], e["rows"]),
            fb.unpack_atlas(b.astype(np.float32) / 255.0, e["cols"], e["rows"]))


@pytest.mark.parametrize("prefix", ["dust_puff", "mist", "smoke_column"])
def test_committed_w2_fluid_assets(prefix):
    e, rlu, dbf = _load_rlu_dbf(prefix)
    a = rlu[..., 3]
    cov = coverage(a)
    assert cov.min() >= 0.05 and cov.max() <= 0.90, f"{prefix}: 被覆 {cov.min():.3f}..{cov.max():.3f}"
    assert a[:, 0, :].max() < 0.05 and a[:, :, 0].max() < 0.05 and a[:, :, -1].max() < 0.05  # 上と左右が切れていない
    # 上から照らした(RLU の B)ほうが、下から照らした(DBF の R)より明るい。不透明度で重み付けた総量の比
    ratio = float((rlu[..., 2] * a).sum() / (dbf[..., 0] * a).sum())
    assert ratio >= 1.5, f"{prefix}: +Y / -Y = {ratio:.2f}"
    # MV: 非圧縮の R16G16_SNORM、クリップ無し、動きがある、枠の寸法は色と整合(MV は色より低解像度)
    mvname = "mist_mv.dds" if prefix == "mist" else f"{prefix}_mv.dds"
    em = _entry(mvname)
    assert em["dxgi"] == ddsio.DXGI_R16G16_SNORM and em["kind"] == "motionVectors" and em["mvRange"] == bake.MV_RANGE
    _d, mv = ddsio.read_dds(os.path.join(ASSET_DIR, mvname))
    assert np.abs(mv).max() < 32767 * 0.95 and np.abs(mv).mean() > 15
    assert em["frameSize"] * em["cols"] == em["width"] and em["frameHeight"] * em["rows"] == em["height"]
    assert e["frameSize"] * e["cols"] == e["width"] and e["frameHeight"] * e["rows"] == e["height"]
    assert em["frames"] == e["frames"] and e["wave"] == "W2"


def test_committed_smoke_column_is_tall_1_to_2():
    e = _entry("smoke_column_6way_rlu.dds")
    assert e["frameHeight"] == 2 * e["frameSize"] and e["cols"] == 6 and e["rows"] == 6
    assert _entry("dust_puff_6way_rlu.dds")["frames"] == 32
    _e, rlu, _dbf = _load_rlu_dbf("smoke_column")
    a = rlu[..., 3]
    rows = np.where(a.max(axis=2) > 0.1)[1]
    cols = np.where(a.max(axis=1) > 0.1)[1]
    assert (rows.max() - rows.min()) > 1.6 * (cols.max() - cols.min())  # 柱は縦に長い


def test_committed_w2_sprites_and_distort():
    spr = {"rain_streak.dds": (4, 4, 32, 128), "rain_splash.dds": (4, 4, 64, 64), "snowflake.dds": (4, 4, 64, 64),
           "weld_spark.dds": (2, 1, 64, 64), "glow_soft.dds": (3, 1, 64, 64)}
    for name, (cols, rows, w, h) in spr.items():
        e = _entry(name)
        assert (e["cols"], e["rows"], e["frameSize"], e["frameHeight"]) == (cols, rows, w, h) and e["dxgi"] == ddsio.DXGI_R8G8B8A8_UNORM
        assert e["width"] == cols * w and e["height"] == rows * h and e["wave"] == "W2"
        _d, a = ddsio.read_dds(os.path.join(ASSET_DIR, name))
        cov = coverage(fb.unpack_atlas(a.astype(np.float32) / 255.0, cols, rows)[..., 1])
        assert cov.min() >= 0.05 and cov.max() <= 0.90
    for name, n in (("heat_haze_n.dds", 256), ("shockwave_n.dds", 512)):
        e = _entry(name)
        assert e["dxgi"] == ddsio.DXGI_R16G16B16A16_SNORM and e["width"] == n and e["height"] == n
        _d, a = ddsio.read_dds(os.path.join(ASSET_DIR, name))
        assert np.abs(np.sqrt((_decode_n(a) ** 2).sum(-1)) - 1.0).max() <= 1.0 / 255
    assert _entry("heat_haze_n.dds")["wrap"] == "periodic"


# ---------------------------------------------------------------- 煙の描画系(W2)の MV の補間精度(1 ステップ刻みの縮小系列。素の seed と別の seed)
W2_SEQS = [("dust32", "dust_puff"), ("mist32", "mist"), ("col32", "smoke_column"),
           ("dust32h", "dust_puff"), ("mist32h", "mist"), ("col32h", "smoke_column")]


@pytest.mark.parametrize("held_seq", [pytest.param(p, id=p[0]) for p in W2_SEQS], indirect=True)
def test_w2_mv_blend_psnr_gain(held_seq, request):
    """dust_puff / mist / smoke_column の MV の補間が、クロスフェードより平均 +3dB 以上(seed が違う系列でも)。"""
    name, kind = request.node.callspec.params["held_seq"]
    gains = tb._gains(held_seq, "smoke")
    assert np.mean(gains) >= 3.0, f"{kind}({name}): PSNR 利得 {np.mean(gains):.2f}dB"
    assert min(gains) > 0.0
    assert np.abs(held_seq["mv"]).max() < bake.MV_RANGE * 0.95  # クリップ無し


@pytest.mark.parametrize("held_seq", [pytest.param(p, id=p[0]) for p in W2_SEQS[:3]], indirect=True)
def test_w2_top_lit_brighter_than_bottom_fresh_bake(held_seq):
    """焼き直した直後の縮小系列でも、上から照らした光は下からの 1.5 倍以上(地面の遮蔽込み)。"""
    a = held_seq["tex"][..., 3]
    ratio = float((held_seq["tex"][..., 2] * a).sum() / (held_seq["tex2"][..., 0] * a).sum())
    assert ratio >= 1.5, f"+Y / -Y = {ratio:.2f}"


def test_w2_lit_axis_orientation_raw():
    """体積自身の向きの検査(地面の遮蔽とは無関係): 中ほどに濃い層があるとき、上から照らす光は層の上面で明るく下面で暗い。
    下から照らす光はその逆。軸の取り違えや自己遮蔽の欠落があると落ちる。"""
    sig = np.zeros((4, 16, 4), np.float32)
    sig[:, 6:10, :] = 1.0
    kappa = 0.5
    top, bot = fb._lit(sig, kappa, "top"), fb._lit(sig, kappa, "bottom")
    assert top[0, 9, 0] > top[0, 6, 0] + 0.1 and bot[0, 6, 0] > bot[0, 9, 0] + 0.1
    assert top[0, 12, 0] == pytest.approx(1.0) and bot[0, 3, 0] == pytest.approx(1.0)  # 層の外側は遮られない


def test_w2_ground_occluder_is_height_dependent():
    """地面の遮蔽は高さの関数: 地面すれすれで強く、高いところでは 1 に戻る(一律の倍率ではない)。"""
    y = np.linspace(0.01, 0.99, 50, dtype=np.float32)
    g = fb.ground_transmit(y, 0.1, 0.6)
    assert np.all(np.diff(g) > 0) and g[0] < 0.2 and g[-1] > 0.8
    for k in ("dust_puff", "mist", "smoke_column"):
        assert 0.0 < fb.PRESETS[k]["ground"] < 0.5 and 0.3 <= fb.PRESETS[k]["ground_h"] <= 1.0


def test_w2_presets_leave_fire_smoke_untouched():
    """W2 のプリセットを足しても fire / smoke の値は変わらない(既存資産の sha を保つため)。"""
    for k in ("wind", "ground", "ground_h", "opacity", "mv_gain", "seed_off"):
        assert k not in fb.FIRE and k not in fb.SMOKE
    assert fb.PRESETS["fire"] is fb.FIRE and fb.PRESETS["smoke"] is fb.SMOKE and fb.MV_GAIN == 0.7
