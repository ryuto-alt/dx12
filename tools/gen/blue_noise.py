#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ブルーノイズ（void-and-cluster, Ulichney 1993）の生成器。標準ライブラリだけで動く（決定的）。

全ストリームで共有する唯一の生成器（BA-3 が W1 で作る。LS-05 / PI-10 / VFX は個別に作らず、これを流用する）。
  python tools/gen/blue_noise.py --size 64 --out assets/editor/splash/bluenoise64.png
出力: 8bit グレースケール PNG。各画素は 0..N-1 の順位を 0..255 へ等間隔に写した値（ヒストグラムがほぼ平坦）。
タイル可能（トーラス上の距離）。sigma = 1.5、種は固定（同じ引数なら同じバイト列）。

時空間モード（W2 の NB-C1、STBN = spatiotemporal blue noise）:
  python tools/gen/blue_noise.py --frames 32 --size 64 --out-dir assets/engine/noise
  -> stbn_scalar_64x64x32.dds（R8_UNORM）と stbn_vec2_64x64x32.dds（R8G8_UNORM）の Texture2DArray（DX10 ヘッダ）
論文（Wolfe et al. 2022、CC BY 4.0）のエネルギー（空間のガウス × 時間のガウス）で void-and-cluster を
(フレーム, y, x) の 3 次元トーラスへ広げた自作。NVIDIA の STBN の素材もコードも読んでいない（EXEC_W2 R9）。
エネルギーは整数（重みを 2^20 倍して丸める）で持ち、同順位は番号の小さい方を採るため、同じ引数なら同じバイト列になる。
vec2 は 2 本のスカラ体積を別の種で作って R / G に入れる（各成分は時空間で青い。R はスカラ版と同一）。
数値計算に numpy を使う（DDS の書き出しは標準ライブラリだけ）。2D モードは numpy 不要のまま。
"""
import argparse
import math
import os
import random
import struct
import sys
import zlib


def generate(n, sigma=1.5, seed=0x5EED):
    total = n * n
    rad = int(math.ceil(sigma * 4))
    kern = [(dx, dy, math.exp(-(dx * dx + dy * dy) / (2.0 * sigma * sigma))) for dy in range(-rad, rad + 1) for dx in range(-rad, rad + 1)]
    energy = [0.0] * total
    binary = [False] * total

    def splat(idx, sign):
        x, y = idx % n, idx // n
        for dx, dy, w in kern:
            energy[((y + dy) % n) * n + (x + dx) % n] += sign * w

    def pick(want_one):
        best, bi = None, -1
        for i in range(total):
            if binary[i] != want_one:
                continue
            e = energy[i]
            if bi < 0 or (e > best if want_one else e < best):
                best, bi = e, i
        return bi

    rng = random.Random(seed)
    ones = max(1, total // 10)
    for i in rng.sample(range(total), ones):
        binary[i] = True
        splat(i, +1.0)
    for _ in range(total * 4):
        c = pick(True)
        binary[c] = False
        splat(c, -1.0)
        v = pick(False)
        binary[v] = True
        splat(v, +1.0)
        if v == c:
            break
    init_bin = binary[:]
    rank = [0] * total
    # 位相 1: 初期パターンから 1 を 1 つずつ外し、順位 ones-1 .. 0
    for r in range(ones - 1, -1, -1):
        c = pick(True)
        rank[c] = r
        binary[c] = False
        splat(c, -1.0)
    # 初期パターンへ戻す
    energy[:] = [0.0] * total
    for i in range(total):
        binary[i] = init_bin[i]
        if binary[i]:
            splat(i, +1.0)
    # 位相 2: 最大の空きへ 1 を足し、順位 ones .. total/2
    r = ones
    while r < total // 2:
        v = pick(False)
        rank[v] = r
        binary[v] = True
        splat(v, +1.0)
        r += 1
    # 位相 3: 残りも同じ規則（0 のうちエネルギー最小 = 0 の塊が最も詰まった所）で埋める。反転して最大の塊を探す元の定式化と等価
    while r < total:
        v = pick(False)
        rank[v] = r
        binary[v] = True
        splat(v, +1.0)
        r += 1
    return rank


def write_png(path, n, rank):
    total = n * n
    raw = bytearray()
    for y in range(n):
        raw.append(0)
        for x in range(n):
            raw.append((rank[y * n + x] * 255 + (total - 1) // 2) // (total - 1))
    def chunk(tag, data):
        c = struct.pack(">I", len(data)) + tag + data
        return c + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", n, n, 8, 0, 0, 0, 0)) \
        + chunk(b"IDAT", zlib.compress(bytes(raw), 9)) + chunk(b"IEND", b"")
    with open(path, "wb") as f:
        f.write(png)


# ---------------------------------------------------------------------------
# 時空間ブルーノイズ（STBN）
# ---------------------------------------------------------------------------
STBN_SIGMA_S = 1.5   # 空間のガウスの標準偏差（画素）。2D 版と同じ
STBN_SIGMA_T = 1.0   # 時間のガウスの標準偏差（フレーム）
_WEIGHT_ONE = 1 << 20
_BIG = 1 << 50       # 「候補でない」印。エネルギーの総和（< 2^40）より十分大きい


def generate_stbn(n, frames, sigma_s=STBN_SIGMA_S, sigma_t=STBN_SIGMA_T, seed=0x5EED):
    """(frames, n, n) のトーラス上で void-and-cluster を行い、順位 0..frames*n*n-1 の numpy 配列(平坦、フレーム優先)を返す。

    エネルギー E(p) = sum_q exp(-|dxy|^2 / (2 sigma_s^2) - dt^2 / (2 sigma_t^2)) を整数で持つ。
    """
    import numpy as np

    total = frames * n * n
    rs = int(math.ceil(sigma_s * 4))
    rt = int(math.ceil(sigma_t * 4))
    if 2 * rs + 1 > n or 2 * rt + 1 > frames:
        raise ValueError("カーネルがトーラスより大きい（--size / --frames が小さすぎる）")
    dz, dy, dx = np.meshgrid(np.arange(-rt, rt + 1), np.arange(-rs, rs + 1), np.arange(-rs, rs + 1), indexing="ij")
    w = np.rint(_WEIGHT_ONE * np.exp(-(dx * dx + dy * dy) / (2.0 * sigma_s * sigma_s) - (dz * dz) / (2.0 * sigma_t * sigma_t))).astype(np.int64)
    keep = w > 0
    dz, dy, dx, w = dz[keep], dy[keep], dx[keep], w[keep]

    # k0: 0 の画素だけが候補の「小さいほど空いている」エネルギー（argmin）、k1: 1 の画素だけが候補の「大きいほど密」（argmax）
    k0 = np.zeros(total, dtype=np.int64)
    k1 = np.full(total, -_BIG, dtype=np.int64)

    def splat(i, sign):
        z, rem = divmod(i, n * n)
        y, x = divmod(rem, n)
        idx = ((z + dz) % frames) * (n * n) + ((y + dy) % n) * n + ((x + dx) % n)
        d = sign * w
        k0[idx] += d
        k1[idx] += d

    def set_bit(i, on):
        # 1 になった画素は k0 では候補外（+BIG）、k1 では候補に戻る（+BIG）。0 に戻るときは逆
        k0[i] += _BIG if on else -_BIG
        k1[i] += _BIG if on else -_BIG
        splat(i, +1 if on else -1)

    rng = random.Random(seed)
    ones = max(1, total // 10)
    for i in rng.sample(range(total), ones):
        set_bit(i, True)
    # 初期パターンの収束: 最も密な 1 を外し、最も空いた 0 に置く。同じ場所に戻ったら終わり
    for _ in range(total * 4):
        c = int(np.argmax(k1))
        set_bit(c, False)
        v = int(np.argmin(k0))
        set_bit(v, True)
        if v == c:
            break
    init_ones = np.flatnonzero(k0 >= _BIG // 2).tolist()
    rank = np.zeros(total, dtype=np.int64)
    # 位相 1: 初期パターンから最も密な 1 を 1 つずつ外し、順位 ones-1 .. 0
    for r in range(ones - 1, -1, -1):
        c = int(np.argmax(k1))
        rank[c] = r
        set_bit(c, False)
    # 初期パターンへ戻す
    for i in init_ones:
        set_bit(i, True)
    # 位相 2 / 3: 最も空いた 0 へ 1 を足す（位相 3 は元の定式化の「0 の最大の塊」と等価）。順位 ones .. total-1
    for r in range(ones, total):
        v = int(np.argmin(k0))
        rank[v] = r
        set_bit(v, True)
    return rank


def _stbn_bytes(rank, total):
    """順位 0..total-1 を 0..255 へ等間隔に写す（ヒストグラムがほぼ平坦）。"""
    return bytes(((r * 256) // total) for r in rank.tolist())


DXGI_R8_UNORM = 61
DXGI_R8G8_UNORM = 49


def write_dds_array(path, width, height, layers, dxgi_format, bytes_per_pixel, data):
    """DX10 ヘッダ付きの Texture2DArray（ミップ 1 段）。data は layer -> 行 -> 画素の順。標準ライブラリだけ。"""
    assert len(data) == width * height * layers * bytes_per_pixel
    ddsd = 0x1 | 0x2 | 0x4 | 0x8 | 0x1000  # CAPS | HEIGHT | WIDTH | PITCH | PIXELFORMAT
    header = b"DDS " + struct.pack("<7I11I", 124, ddsd, height, width, width * bytes_per_pixel, 0, 1, *([0] * 11))
    header += struct.pack("<II4sIIIII", 32, 0x4, b"DX10", 0, 0, 0, 0, 0)  # DDS_PIXELFORMAT（FourCC = DX10）
    header += struct.pack("<5I", 0x1000, 0, 0, 0, 0)  # caps = TEXTURE、caps2..4、reserved2
    header += struct.pack("<5I", dxgi_format, 3, 0, layers, 0)  # DX10: format、TEXTURE2D、misc、arraySize、misc2
    assert len(header) == 148, len(header)
    with open(path, "wb") as f:
        f.write(header + data)


def build_stbn_files(n, frames, out_dir, sigma_s=STBN_SIGMA_S, sigma_t=STBN_SIGMA_T, seed=0x5EED):
    """スカラ（R8）と vec2（R8G8）を out_dir へ書く。戻り値はファイルパスの組。"""
    total = frames * n * n
    ch0 = _stbn_bytes(generate_stbn(n, frames, sigma_s, sigma_t, seed), total)
    ch1 = _stbn_bytes(generate_stbn(n, frames, sigma_s, sigma_t, seed ^ 0xA5A5A5), total)
    inter = bytearray(2 * total)
    inter[0::2] = ch0
    inter[1::2] = ch1
    tag = "%dx%dx%d" % (n, n, frames)
    p0 = os.path.join(out_dir, "stbn_scalar_%s.dds" % tag)
    p1 = os.path.join(out_dir, "stbn_vec2_%s.dds" % tag)
    os.makedirs(out_dir, exist_ok=True)
    write_dds_array(p0, n, n, frames, DXGI_R8_UNORM, 1, ch0)
    write_dds_array(p1, n, n, frames, DXGI_R8G8_UNORM, 2, bytes(inter))
    return p0, p1


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--size", type=int, default=64)
    ap.add_argument("--sigma", type=float, default=1.5)
    ap.add_argument("--out", help="2D モードの出力 PNG")
    ap.add_argument("--frames", type=int, default=0, help="1 以上で時空間（STBN）モード。--out-dir へ DDS を 2 本書く")
    ap.add_argument("--sigma-t", type=float, default=STBN_SIGMA_T, help="STBN の時間のガウスの標準偏差（フレーム）")
    ap.add_argument("--out-dir", help="STBN モードの出力フォルダ")
    a = ap.parse_args()
    if a.frames > 0:
        if not a.out_dir:
            ap.error("--frames には --out-dir が要る")
        for p in build_stbn_files(a.size, a.frames, a.out_dir, a.sigma, a.sigma_t):
            print("OK %s" % p)
        return 0
    if not a.out:
        ap.error("--out が要る（2D モード）")
    rank = generate(a.size, a.sigma)
    assert sorted(rank) == list(range(a.size * a.size)), "順位が順列になっていません"
    write_png(a.out, a.size, rank)
    print("OK %s (%dx%d)" % (a.out, a.size, a.size))
    return 0


if __name__ == "__main__":
    sys.exit(main())
