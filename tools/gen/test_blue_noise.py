# -*- coding: utf-8 -*-
"""tools/gen/blue_noise.py のテスト（NB-C1: STBN）。実行: python -m pytest tools/gen

- 2D モードの出力が W1（BA-3）のときとビット一致のまま
- 小さい体積で、同じ引数なら同じバイト列
- コミット済みの STBN（DDS）: ヘッダ、サイズ、ヒストグラム、空間と時間のスペクトルが低域で凹む
再生成してコミット済みと照らす検証は UNO_STBN_REGEN=1（約 30 秒）。
"""
import hashlib
import os
import struct
import subprocess
import sys

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
NOISE = os.path.join(ROOT, "assets", "engine", "noise")
sys.path.insert(0, HERE)
import blue_noise  # noqa: E402

np = pytest.importorskip("numpy")

N, FRAMES = 64, 32
SCALAR = os.path.join(NOISE, "stbn_scalar_64x64x32.dds")
VEC2 = os.path.join(NOISE, "stbn_vec2_64x64x32.dds")
HEADER = 148


def _load(path, channels):
    raw = open(path, "rb").read()
    return raw[:HEADER], np.frombuffer(raw[HEADER:], np.uint8).reshape(FRAMES, N, N, channels).astype(np.float64)


def test_2d_mode_unchanged(tmp_path):
    out = tmp_path / "bn.png"
    rank = blue_noise.generate(64)
    blue_noise.write_png(str(out), 64, rank)
    assert hashlib.sha256(out.read_bytes()).hexdigest() == "92cdf1b110523b180bfdd0c9b3b5addd12773d5728aa8299874c4721128398bf"


def test_deterministic_small(tmp_path):
    a, b = tmp_path / "a", tmp_path / "b"
    pa = blue_noise.build_stbn_files(16, 10, str(a))
    pb = blue_noise.build_stbn_files(16, 10, str(b))
    for x, y in zip(pa, pb):
        assert open(x, "rb").read() == open(y, "rb").read()
    rank = blue_noise.generate_stbn(16, 10)
    assert sorted(rank.tolist()) == list(range(16 * 16 * 10))


@pytest.mark.parametrize("path,channels,fmt", [(SCALAR, 1, 61), (VEC2, 2, 49)])
def test_dds_header_and_size(path, channels, fmt):
    raw = open(path, "rb").read()
    assert raw[:4] == b"DDS "
    size, flags, height, width, pitch, depth, mips = struct.unpack_from("<7I", raw, 4)
    assert (size, height, width, pitch) == (124, N, N, N * channels)
    assert raw[84:88] == b"DX10"
    dxgi, dim, misc, arr, misc2 = struct.unpack_from("<5I", raw, 128)
    assert (dxgi, dim, arr) == (fmt, 3, FRAMES)
    assert len(raw) == HEADER + N * N * FRAMES * channels


def test_total_size_budget():
    # 384KB はデータ部の合計（64*64*32 * (1 + 2) = 384KiB ちょうど）。DX10 ヘッダ 148 バイト × 2 だけ超える
    payload = sum(os.path.getsize(p) - HEADER for p in (SCALAR, VEC2))
    assert payload <= 384 * 1024
    assert sum(os.path.getsize(p) for p in (SCALAR, VEC2)) <= 384 * 1024 + 512


@pytest.mark.parametrize("path,channels", [(SCALAR, 1), (VEC2, 2)])
def test_histogram_flat(path, channels):
    _, a = _load(path, channels)
    for c in range(channels):
        counts = np.bincount(a[..., c].astype(int).ravel(), minlength=256)
        assert counts.min() == counts.max() == N * N * FRAMES // 256
        # 各スライスでもほぼ平坦（空間の順位が偏っていない）
        sl = a[3, :, :, c].astype(int).ravel()
        assert abs(sl.mean() - 127.5) < 6


@pytest.mark.parametrize("path,channels", [(SCALAR, 1), (VEC2, 2)])
def test_spectra_blue(path, channels):
    _, a = _load(path, channels)
    f = np.fft.fftfreq(N) * N
    r = np.hypot(*np.meshgrid(f, f))
    for c in range(channels):
        v = a[..., c] - a[..., c].mean()
        # 各スライスの空間のスペクトル: 低域（0 < r <= 3）が中域（10..20）より 1/10 以下
        p = (np.abs(np.fft.fft2(v, axes=(1, 2))) ** 2).mean(0)
        assert p[(r > 0) & (r <= 3)].mean() < 0.1 * p[(r >= 10) & (r <= 20)].mean()
        # 画素ごとの時間のスペクトル: 低域（k=1..2）が高域（k=8..16）より小さい（白色なら 1.0。実測 0.71..0.74）
        t = (np.abs(np.fft.fft(v, axis=0)) ** 2).mean((1, 2))
        assert t[1:3].mean() < 0.85 * t[8:17].mean()


def test_white_noise_would_fail():
    rng = np.random.default_rng(1)
    v = rng.integers(0, 256, (FRAMES, N, N)).astype(np.float64)
    v -= v.mean()
    f = np.fft.fftfreq(N) * N
    r = np.hypot(*np.meshgrid(f, f))
    p = (np.abs(np.fft.fft2(v, axes=(1, 2))) ** 2).mean(0)
    assert p[(r > 0) & (r <= 3)].mean() > 0.5 * p[(r >= 10) & (r <= 20)].mean()
    t = (np.abs(np.fft.fft(v, axis=0)) ** 2).mean((1, 2))
    assert t[1:3].mean() > 0.85 * t[8:17].mean()


def test_scalar_equals_vec2_r_channel():
    _, s = _load(SCALAR, 1)
    _, v = _load(VEC2, 2)
    assert np.array_equal(s[..., 0], v[..., 0])
    assert not np.array_equal(v[..., 0], v[..., 1])


@pytest.mark.skipif(not os.environ.get("UNO_STBN_REGEN"), reason="UNO_STBN_REGEN=1 のときだけ（約 30 秒）")
def test_committed_assets_reproduce(tmp_path):
    subprocess.check_call([sys.executable, "-X", "utf8", os.path.join(HERE, "blue_noise.py"),
                           "--size", "64", "--frames", "32", "--out-dir", str(tmp_path)])
    for p in (SCALAR, VEC2):
        assert open(os.path.join(str(tmp_path), os.path.basename(p)), "rb").read() == open(p, "rb").read()
