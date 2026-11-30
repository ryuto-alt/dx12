#!/usr/bin/env python3
"""ビューポートのアイコン（EditorIconsFeature）の SDF アトラスを作る（W2-A6 / RM-W2B2）。

入力  : assets/editor/icons/gg_icons.json   （W1-A6 の gen_gg_icons.py が展開した 113 個の折れ線。16px グリッド）
        ＋ このファイルの EXTRA（ビューポート専用の自作の図形。平行光源 / スポット / 反射プローブ / トリガー / デカール）
出力  : assets/editor/icons/viewport_sdf.dds   （R8_UNORM、1024x512、DX10 ヘッダ付きの DDS。16x8 セル、1 セル 64px）
        assets/editor/icons/viewport_sdf.json  （セルの割り当てと SDF の約束事。実行時には読まず、検査と他ツール用）
        src/editor/viewport/ViewportIcons.gen.h（セルの番号と SDF の定数。実行時に使う）

SDF の約束（C++ の ViewportIconsGen と HLSL の IconSdf.hlsl が同じ式で読む）:
  * 1 セル = 64 テクセル = 20 グリッド単位（アイコンの 16 単位の外側に 2 単位ずつの余白。光輪の膨張がセルの縁で切れない）。
    1 単位 = 3.2 テクセル。セルの中のグリッド座標 (x, y) -> テクセル ((x + 2) * 3.2, (y + 2) * 3.2)。
  * 値 = 描かれた線の「縁」までの符号つき距離（外が正・内が負）を ±8 テクセルに打ち切り、
    v = 0.5 + sdf / 16 を 0..255 に量子化（128 付近が縁）。線の太さは各パスの w（既定 1.25 単位）。
    塗りのパス（fill）は内側が負。複数のパスは min（和集合）。
  * 線の中心線までの距離は sdf + w0/2（w0 = 1.25 単位 = 4 テクセル）。実行時は線の太さをここから決め直す（1.35 論理 px）。

使い方:
    python -I tools/theme/gen_viewport_icons.py           # 生成
    python -I tools/theme/gen_viewport_icons.py --check   # 生成物が最新か検査（差分があれば 1 で終了。ctest の ViewportIconsGenCheck）
自作（GG のアイコンは本リポジトリの作者の成果物。EXTRA も自作）。numpy だけを使う。
"""
import argparse
import hashlib
import json
import math
import struct
import sys
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parents[2]
SRC_JSON = ROOT / "assets/editor/icons/gg_icons.json"
OUT_DDS = ROOT / "assets/editor/icons/viewport_sdf.dds"
OUT_JSON = ROOT / "assets/editor/icons/viewport_sdf.json"
OUT_H = ROOT / "src/editor/viewport/ViewportIcons.gen.h"

CELL = 64                 # テクセル
COLS, ROWS = 16, 8
CELL_UNITS = 20.0         # 1 セルが覆うグリッド単位
PAD_UNITS = 2.0
TEXELS_PER_UNIT = CELL / CELL_UNITS     # 3.2
SDF_RANGE = 8.0           # テクセル（±）
AUTHORED_STROKE = 1.25    # 単位（W1-A6 の既定の線幅）


def circle(cx, cy, r, n=48):
    return [(cx + r * math.cos(2 * math.pi * i / n), cy + r * math.sin(2 * math.pi * i / n)) for i in range(n)]


def ellipse(cx, cy, rx, ry, n=48):
    return [(cx + rx * math.cos(2 * math.pi * i / n), cy + ry * math.sin(2 * math.pi * i / n)) for i in range(n)]


def path(pts, closed=False, w=AUTHORED_STROKE, fill=False):
    return {"w": w, "closed": closed, "fill": fill, "pts": [[round(x, 3), round(y, 3)] for x, y in pts]}


def _sun():
    ps = [path(circle(8, 8, 2.8), True)]
    for i in range(8):
        a = math.pi * 2 * i / 8
        ps.append(path([(8 + 5.0 * math.cos(a), 8 + 5.0 * math.sin(a)), (8 + 7.2 * math.cos(a), 8 + 7.2 * math.sin(a))]))
    return ps


# ビューポート専用の自作の図形（16 単位のグリッド。線は GG と同じ 1.25）。
EXTRA = [
    ("vp-sun", _sun()),
    ("vp-spot", [path([(8, 2.2), (2.6, 13.4), (13.4, 13.4)], True), path(circle(8, 2.2, 1.0, 16), True, fill=True, w=0.0),
                 path([(4.2, 10.0), (11.8, 10.0)])]),
    ("vp-probe", [path(circle(8, 8, 6.2), True), path(ellipse(8, 8, 6.2, 2.2), True), path(ellipse(8, 8, 2.2, 6.2), True)]),
    ("vp-trigger", [path([(2.4, 6.0), (2.4, 2.4), (6.0, 2.4)]), path([(10.0, 2.4), (13.6, 2.4), (13.6, 6.0)]),
                    path([(13.6, 10.0), (13.6, 13.6), (10.0, 13.6)]), path([(6.0, 13.6), (2.4, 13.6), (2.4, 10.0)]),
                    path(circle(8, 8, 1.4, 16), True, fill=True, w=0.0)]),
    ("vp-decal", [path([(2.4, 2.4), (13.6, 2.4), (13.6, 8.2), (2.4, 8.2)], True), path([(8, 8.2), (8, 14.0)]),
                  path([(5.4, 11.4), (8, 14.0), (10.6, 11.4)])]),
    # ポイントライト: 電球（i-light は太陽の形で、平行光源の vp-sun と見分けが付かないため）。
    ("vp-bulb", [path(circle(8, 6.3, 4.7), True), path([(6.0, 11.4), (10.0, 11.4)]), path([(6.6, 13.4), (9.4, 13.4)])]),
]


def load_all():
    d = json.loads(SRC_JSON.read_text(encoding="utf-8"))
    out = []
    for ic in d["icons"]:
        k = 16.0 / ic["vb"]
        paths = []
        for p in ic["paths"]:
            paths.append({"w": p["w"] * k, "closed": p["closed"], "fill": p["fill"],
                          "pts": [[x * k, y * k] for x, y in p["pts"]]})
        out.append((ic["id"], paths))
    out.extend(EXTRA)
    return out


def _seg_dist(px, py, ax, ay, bx, by):
    dx, dy = bx - ax, by - ay
    l2 = dx * dx + dy * dy
    if l2 < 1e-12:
        return np.hypot(px - ax, py - ay)
    t = np.clip(((px - ax) * dx + (py - ay) * dy) / l2, 0.0, 1.0)
    return np.hypot(px - (ax + t * dx), py - (ay + t * dy))


def _inside(px, py, pts):
    n = len(pts)
    ins = np.zeros(px.shape, dtype=bool)
    for i in range(n):
        ax, ay = pts[i]
        bx, by = pts[(i + 1) % n]
        if ay == by:
            continue
        cond = ((ay > py) != (by > py)) & (px < (bx - ax) * (py - ay) / (by - ay) + ax)
        ins ^= cond
    return ins


def cell_sdf(paths):
    """1 セルぶんの符号つき距離（グリッド単位で計算して返す）。"""
    xs = (np.arange(CELL) + 0.5) / TEXELS_PER_UNIT - PAD_UNITS
    px, py = np.meshgrid(xs, xs)
    best = np.full(px.shape, 1e9)
    for p in paths:
        pts = p["pts"]
        half = p["w"] * 0.5
        segs = list(zip(pts[:-1], pts[1:]))
        if p["closed"] or p["fill"]:
            segs.append((pts[-1], pts[0]))
        d = np.full(px.shape, 1e9)
        for (a, b) in segs:
            d = np.minimum(d, _seg_dist(px, py, a[0], a[1], b[0], b[1]))
        if p["fill"]:
            d = np.where(_inside(px, py, pts), -d, d)       # 内側は負（縁からの距離）
            d = d - half if half > 0 else d
        else:
            d = d - half
        best = np.minimum(best, d)
    return best * TEXELS_PER_UNIT          # テクセル


def build_atlas(icons):
    assert len(icons) <= COLS * ROWS, "セルが足りない"
    img = np.zeros((ROWS * CELL, COLS * CELL), dtype=np.uint8)
    img[:] = 255          # 空きセルは「遠い」
    for i, (_id, paths) in enumerate(icons):
        s = cell_sdf(paths)
        v = np.clip(0.5 + s / (2.0 * SDF_RANGE), 0.0, 1.0)
        q = np.floor(v * 255.0 + 0.5).astype(np.uint8)
        r, c = divmod(i, COLS)
        img[r * CELL:(r + 1) * CELL, c * CELL:(c + 1) * CELL] = q
    return img


def build_dds(img):
    h, w = img.shape
    hdr = bytearray()
    hdr += b"DDS "
    flags = 0x1 | 0x2 | 0x4 | 0x1000 | 0x80000        # CAPS | HEIGHT | WIDTH | PIXELFORMAT | LINEARSIZE
    hdr += struct.pack("<7I", 124, flags, h, w, w, 0, 1)
    hdr += b"\0" * (11 * 4)
    hdr += struct.pack("<2I4s5I", 32, 0x4, b"DX10", 0, 0, 0, 0, 0)    # DDS_PIXELFORMAT（FOURCC DX10）
    hdr += struct.pack("<5I", 0x1000, 0, 0, 0, 0)                      # caps / caps2 / caps3 / caps4 / reserved2
    hdr += struct.pack("<5I", 61, 3, 0, 1, 0)                          # DXGI_FORMAT_R8_UNORM, TEXTURE2D, misc, array, misc2
    assert len(hdr) == 4 + 124 + 20
    return bytes(hdr) + img.tobytes()


def cname(i):
    return "kVpIcon_" + i.replace("-", "_")


def build_json(icons, sha):
    return json.dumps({
        "version": 1, "source": "gg_icons.json + EXTRA", "sourceSha256": sha,
        "format": "R8_UNORM", "width": COLS * CELL, "height": ROWS * CELL, "cols": COLS, "rows": ROWS, "cellPx": CELL,
        "cellUnits": CELL_UNITS, "padUnits": PAD_UNITS, "texelsPerUnit": TEXELS_PER_UNIT, "sdfRangeTexels": SDF_RANGE,
        "authoredStrokeUnits": AUTHORED_STROKE,
        "icons": {i: n for n, (i, _) in enumerate(icons)},
    }, ensure_ascii=False, separators=(",", ":")) + "\n"


def build_header(icons, sha):
    L = []
    L.append("// 生成物: tools/theme/gen_viewport_icons.py（手で編集しない）。ビューポートのアイコンの SDF アトラスのセル番号と定数。")
    L.append("// 入力 gg_icons.json + EXTRA の SHA-256: " + sha)
    L.append("#pragma once")
    L.append("namespace dx12e::vpicons")
    L.append("{")
    L.append("inline constexpr int   kAtlasCols = %d;" % COLS)
    L.append("inline constexpr int   kAtlasRows = %d;" % ROWS)
    L.append("inline constexpr int   kCellPx = %d;" % CELL)
    L.append("inline constexpr int   kAtlasW = %d;" % (COLS * CELL))
    L.append("inline constexpr int   kAtlasH = %d;" % (ROWS * CELL))
    L.append("inline constexpr float kCellUnits = %.1ff;        // 1 セルが覆うグリッド単位（アイコン本体は中央の 16 単位）" % CELL_UNITS)
    L.append("inline constexpr float kTexelsPerUnit = %.3ff;" % TEXELS_PER_UNIT)
    L.append("inline constexpr float kSdfRangeTexels = %.1ff;     // 値 = 0.5 + sdf / (2 * range)" % SDF_RANGE)
    L.append("inline constexpr float kAuthoredStrokeUnits = %.2ff;" % AUTHORED_STROKE)
    L.append("inline constexpr int   kIconCount = %d;" % len(icons))
    for n, (i, _) in enumerate(icons):
        L.append("inline constexpr int   %s = %d;" % (cname(i), n))
    L.append("} // namespace dx12e::vpicons")
    return "\n".join(L) + "\n"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--check", action="store_true")
    args = ap.parse_args()
    sha = hashlib.sha256(SRC_JSON.read_bytes().replace(b"\r\n", b"\n") + json.dumps(EXTRA, sort_keys=True).encode()).hexdigest()
    icons = load_all()
    ids = [i for i, _ in icons]
    assert len(ids) == len(set(ids)), "id が重複"
    dds = build_dds(build_atlas(icons))
    js = build_json(icons, sha)
    hdr = build_header(icons, sha)
    if args.check:
        bad = []
        if not OUT_DDS.exists() or OUT_DDS.read_bytes() != dds:
            bad.append(str(OUT_DDS))
        if not OUT_JSON.exists() or OUT_JSON.read_text(encoding="utf-8").replace("\r\n", "\n") != js:
            bad.append(str(OUT_JSON))
        if not OUT_H.exists() or OUT_H.read_text(encoding="utf-8").replace("\r\n", "\n") != hdr:
            bad.append(str(OUT_H))
        if bad:
            print("生成物が古い:", *bad, sep="\n  ")
            return 1
        print("OK: %d 個のアイコン" % len(icons))
        return 0
    OUT_DDS.write_bytes(dds)
    OUT_JSON.write_text(js, encoding="utf-8", newline="\n")
    OUT_H.write_text(hdr, encoding="utf-8", newline="\n")
    print("生成: %d 個のアイコン（%d 個は自作の追加）" % (len(icons), len(EXTRA)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
