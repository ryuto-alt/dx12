#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
時間方向の画質指標の数値計算（PI-01b / W1-NB4）。tools/bench/temporal_metrics.mjs が撮った PFM の連番を読んで JSON を出す。
エンジンは起動しない（PFM を読むだけ）。numpy だけに依存する（tools/parity の venv で足りる）。実行は必ず -I で:

  tools/parity/.venv/Scripts/python.exe -I tools/bench/temporal_metrics.py --manifest m.json [--out out.json]
  ... -I tools/bench/temporal_metrics.py --compare a.json b.json [--out diff.json]   （2 回の実行の指標の差）

manifest（temporal_metrics.mjs が書く）:
  { "exposure": 1.0,                       # 線形値に掛けてから L/(1+L) で 0..1 に畳む（PFM は露出前・トーンマップ前）
    "phases": {
      "flicker": { "files": [..pfm..], "region": [x0,y0,x1,y1] },                 # 静止カメラ・静止領域の N フレーム
      "ghost":   { "files": [..pfm..], "region": [..], "peakIndex": k, "bgCount": 4 },  # files[k] まで対象が見え、k+1 から消してある
      "ssim":    { "files": [..pfm..], "region": [..], "refCount": 4 },             # 最後の refCount 枚の平均を参照にして、各枚のマスク内 SSIM
      "particle_trail": { "kind": "trail", "files": [..pfm..], "region": [..], "moveFrames": 12, "bgCount": 4, "peakWindow": 4 },
      "grid_horizon": { "kind": "region_std", "files": [..pfm..], "region": [..], "maskFile": "mask.pfm", "maskThreshold": 0.25 }
    } }
  段階名は任意。"kind"（flicker / ghost / ssim / trail / region_std）で計算を選ぶ。省略時は段階名が kind。結果は段階名のキーで返る。
  region は 0..1 の割合の矩形 [x0,y0,x1,y1]。省略なら全面。

指標（すべて region 内。2 回走らせた差は --compare で見る。決定論の受け入れは 1% 以内）:
  flicker.meanStd / p95Std / meanLevel : 各画素の「畳んだ輝度」の時間標準偏差の平均 / 95 パーセンタイル / 領域の平均の明るさ（参考）
  <region_std>.meanStd / p95Std / rmsStd / regionMeanStd / meanLevel / pixels : 領域（maskFile があれば、その中で明るい画素だけ）の「時間方向の標準偏差」（W2-NB-A3。グリッドの線のモアレ・点滅の物差し）
        meanStd = 各画素の時間標準偏差の平均 / rmsStd = 各画素の分散の平均の平方根（外れ値の画素に敏感）/ regionMeanStd = 領域の平均輝度そのものの時間標準偏差（面全体の明滅）。
        畳んだ輝度（flicker と同じ squash）で測る。maskFile = 同じ構図で線だけを撮った PFM（黒地に白。畳んだ輝度が maskThreshold を超えた画素が対象。空ならエラー）。
        2 つの結果の比（新 / 旧）は --ratio で出す（「旧比 50% 以下」のような判定の数値は呼び出し側が --max-ratio で渡す。ここには置かない）。
  ghost.peakEnergy / energy[k] / ratio[k] / halfLifeFrames / meanRatio : 対象が消えた後の残光エネルギー
        E_k = Σ max(L_k − L_bg − thr, 0)（L は線形輝度、L_bg は最後の bgCount 枚の中央値、thr = 対象のピーク輝度の 1%）、ratio = E_k / E_peak（peak は peakIndex の枚）
  ssim.perFrame / min / mean / firstFrame : 各枚と参照の、マスク内の平均 SSIM（7x7 の一様窓、畳んだ輝度）
  <trail>.peakEnergy / tailEnergy / tailRatio / meanRatio / halfLifeFrames : 粒子（放出器）を消した後の尾（W2-NB-B2）
        E_k は ghost と同じ（L_bg = 最後の bgCount 枚の中央値、thr = 動かしている間の最大の明るさの 1%）。
        peakEnergy = 消す直前 peakWindow 枚（files[moveFrames-peakWindow .. moveFrames-1]）の E の平均、
        tailEnergy = 消した後の全枚の E の合計（= 「放出器を消した後の差の積分」）、tailRatio = tailEnergy / peakEnergy（消えた後の枚数で割らない）、
        meanRatio = 消した後の E_k / peakEnergy の平均。TAA v2 の合否は quality=0 の値との比（tailEnergy 同士）で取る。
"""
from __future__ import annotations

import argparse
import json
import math
import sys
from pathlib import Path

import numpy as np

K1, K2 = 0.01, 0.03
GHOST_THRESHOLD = 0.01   # 残光として数える最小の明るさ（対象のピーク輝度に対する割合）
WIN = 7


def read_pfm(path) -> np.ndarray:
    """PFM → float32 HxWx3（上が先頭の並び。PFM は下から上に書かれているので反転する）。"""
    with open(path, "rb") as f:
        hdr = f.readline().strip()
        if hdr not in (b"PF", b"Pf"):
            raise ValueError(f"PFM ではない: {path}")
        ch = 3 if hdr == b"PF" else 1
        dims = f.readline().split()
        while len(dims) < 2:
            dims += f.readline().split()
        w, h = int(dims[0]), int(dims[1])
        scale = float(f.readline().strip())
        dt = "<f4" if scale < 0 else ">f4"
        data = np.frombuffer(f.read(w * h * ch * 4), dtype=dt)
    if data.size != w * h * ch:
        raise ValueError(f"PFM のサイズが合わない: {path}")
    a = np.flipud(data.reshape(h, w, ch) if ch == 3 else data.reshape(h, w)).astype(np.float32)
    if ch == 1:
        a = np.repeat(a[:, :, None], 3, axis=2)
    return np.nan_to_num(a, nan=0.0, posinf=65504.0, neginf=0.0)


def read_png(path) -> np.ndarray:
    """PNG（8bit・非インターレース・グレー / RGB / RGBA）→ float32 HxWx3（0..1、表示値のまま）。外部ライブラリ無し。"""
    import struct
    import zlib
    raw = Path(path).read_bytes()
    if raw[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(f"PNG ではない: {path}")
    pos, idat, w = 8, b"", 0
    h = ct = bd = il = 0
    while pos < len(raw):
        n, typ = struct.unpack(">I4s", raw[pos:pos + 8])
        body = raw[pos + 8:pos + 8 + n]
        pos += 12 + n
        if typ == b"IHDR":
            w, h, bd, ct, _, _, il = struct.unpack(">IIBBBBB", body)
        elif typ == b"IDAT":
            idat += body
    if bd != 8 or il != 0 or ct not in (0, 2, 6):
        raise ValueError(f"未対応の PNG（8bit・非インターレースのグレー / RGB / RGBA のみ）: {path}")
    ch = {0: 1, 2: 3, 6: 4}[ct]
    stride = w * ch
    data = zlib.decompress(idat)
    img = np.zeros((h, stride), dtype=np.uint8)
    prev = np.zeros(stride, dtype=np.int32)
    p = 0
    for y in range(h):
        ft = data[p]
        line = np.frombuffer(data, dtype=np.uint8, count=stride, offset=p + 1).astype(np.int32)
        p += 1 + stride
        if ft == 0:
            cur = line
        elif ft == 2:
            cur = (line + prev) & 255
        else:
            cur = line.copy()
            for i in range(stride):
                a = cur[i - ch] if i >= ch else 0
                b = prev[i]
                c = prev[i - ch] if i >= ch else 0
                if ft == 1:
                    pr = a
                elif ft == 3:
                    pr = (a + b) >> 1
                else:
                    pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                    pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                cur[i] = (cur[i] + pr) & 255
        img[y] = cur
        prev = cur
    a = img.reshape(h, w, ch).astype(np.float32) / 255.0
    if ch == 1:
        a = np.repeat(a, 3, axis=2)
    return a[:, :, :3]


def read_any(path) -> np.ndarray:
    return read_png(path) if str(path).lower().endswith(".png") else read_pfm(path)


def luma(rgb: np.ndarray) -> np.ndarray:
    return (0.2126 * rgb[..., 0] + 0.7152 * rgb[..., 1] + 0.0722 * rgb[..., 2]).astype(np.float64)


def squash(lin_luma: np.ndarray, exposure: float) -> np.ndarray:
    """線形輝度 → 0..1（露出を掛けて L/(1+L)）。SSIM とちらつきは表示に近い値で測る。"""
    v = lin_luma * float(exposure)
    return v / (1.0 + v)


def region_mask(shape, region) -> np.ndarray:
    h, w = shape[:2]
    m = np.zeros((h, w), dtype=bool)
    if not region:
        m[:] = True
        return m
    x0, y0, x1, y1 = region
    xs, xe = int(math.floor(x0 * w)), int(math.ceil(x1 * w))
    ys, ye = int(math.floor(y0 * h)), int(math.ceil(y1 * h))
    m[max(ys, 0):min(ye, h), max(xs, 0):min(xe, w)] = True
    if not m.any():
        raise ValueError(f"region が空: {region}")
    return m


def _box(a: np.ndarray, k: int) -> np.ndarray:
    """k x k の平均（縁は有効な範囲だけで割る）。cumsum で O(HW)。"""
    pad = k // 2
    h, w = a.shape
    s = np.pad(a, ((pad + 1, pad), (pad + 1, pad)), mode="constant")
    c = s.cumsum(0).cumsum(1)
    tot = c[k:, k:] - c[:-k, k:] - c[k:, :-k] + c[:-k, :-k]
    ones = np.pad(np.ones_like(a), ((pad + 1, pad), (pad + 1, pad)), mode="constant")
    co = ones.cumsum(0).cumsum(1)
    cnt = co[k:, k:] - co[:-k, k:] - co[k:, :-k] + co[:-k, :-k]
    return tot[:h, :w] / cnt[:h, :w]


def ssim_map(a: np.ndarray, b: np.ndarray, data_range: float = 1.0) -> np.ndarray:
    """同じ大きさの 2 枚（0..data_range）の SSIM マップ。7x7 の一様窓。"""
    c1, c2 = (K1 * data_range) ** 2, (K2 * data_range) ** 2
    mu_a, mu_b = _box(a, WIN), _box(b, WIN)
    saa = _box(a * a, WIN) - mu_a * mu_a
    sbb = _box(b * b, WIN) - mu_b * mu_b
    sab = _box(a * b, WIN) - mu_a * mu_b
    return ((2 * mu_a * mu_b + c1) * (2 * sab + c2)) / ((mu_a * mu_a + mu_b * mu_b + c1) * (saa + sbb + c2))


def _load(files):
    frames = [luma(read_pfm(f)) for f in files]
    shape = frames[0].shape
    for f, fr in zip(files, frames):
        if fr.shape != shape:
            raise ValueError(f"フレームの大きさが揃っていない: {f}")
    return np.stack(frames)


def flicker_metrics(files, region, exposure=1.0) -> dict:
    if len(files) < 3:
        raise ValueError("flicker は 3 枚以上要る")
    lin = _load(files)
    m = region_mask(lin.shape[1:], region)
    t = squash(lin, exposure)[:, m]
    std = t.std(axis=0)
    mean = t.mean(axis=0)
    return {
        "frames": len(files), "pixels": int(m.sum()),
        "meanStd": float(std.mean()), "p95Std": float(np.percentile(std, 95)),
        "meanLevel": float(mean.mean()),
    }


def region_std_metrics(files, region, exposure=1.0, mask_file=None, mask_threshold=0.25) -> dict:
    """領域（と、あれば線のマスク）の、畳んだ輝度の時間標準偏差。flicker と同じ量だが、マスクで対象の画素に絞れ、面全体の明滅（regionMeanStd）と RMS も出す。"""
    if len(files) < 3:
        raise ValueError("region_std は 3 枚以上要る")
    ldr = str(files[0]).lower().endswith(".png")   # PNG = post・overlay 後の表示値（新グリッドはここで初めて入る）。PFM = トーンマップ前（squash で畳む）
    frames = [luma(read_any(f)) for f in files]
    shape = frames[0].shape
    for f, fr in zip(files, frames):
        if fr.shape != shape:
            raise ValueError(f"フレームの大きさが揃っていない: {f}")
    fold = (lambda v: v) if ldr else (lambda v: squash(v, exposure))
    m = region_mask(shape, region)
    if mask_file:
        mk = fold(luma(read_any(mask_file)))
        if mk.shape != shape:
            raise ValueError(f"マスクの大きさがフレームと違う: {mask_file}")
        m = m & (mk > mask_threshold)
        if not m.any():
            raise ValueError("マスクが領域と重ならない（線の画素が 0。region かカメラを見直す）")
    t = fold(np.stack(frames))[:, m]
    std = t.std(axis=0)
    out = {
        "frames": len(files), "pixels": int(m.sum()),
        "meanStd": float(std.mean()), "p95Std": float(np.percentile(std, 95)),
        "rmsStd": float(math.sqrt(float((std * std).mean()))),
        "regionMeanStd": float(t.mean(axis=1).std()),
        "meanLevel": float(t.mean()),
    }
    if mask_file:
        out["masked"] = True
    return out


def ratio_metrics(new: dict, old: dict, max_ratio=None) -> dict:
    """2 つの結果（run_manifest の出力）の region_std 指標の比 new / old（段階名が両方にあるもの）。max_ratio があれば meanStd と rmsStd の比がそれ以下かを pass で返す。"""
    out = {}
    for name, a in new.items():
        b = old.get(name)
        if not (isinstance(a, dict) and isinstance(b, dict) and "rmsStd" in a and "rmsStd" in b):
            continue
        r = {k: float(a[k]) / max(float(b[k]), 1e-12) for k in ("meanStd", "p95Std", "rmsStd", "regionMeanStd") if k in a and k in b}
        r["newMeanStd"], r["oldMeanStd"] = float(a["meanStd"]), float(b["meanStd"])
        if max_ratio is not None:
            r["maxRatio"] = float(max_ratio)
            r["pass"] = bool(r["meanStd"] <= max_ratio and r["rmsStd"] <= max_ratio)
        out[name] = r
    if not out:
        raise ValueError("比べられる region_std の段階が無い")
    return {"ratio": out}


def ghost_metrics(files, region, peak_index, bg_count=4) -> dict:
    n = len(files)
    if not (0 <= peak_index < n - 2):
        raise ValueError(f"peakIndex={peak_index} は不正（枚数 {n}。消えた後が 2 枚以上要る）")
    lin = _load(files)
    m = region_mask(lin.shape[1:], region)
    bg_n = max(1, min(bg_count, n - peak_index - 1))
    bg = np.median(lin[-bg_n:][:, m], axis=0)
    # 対象の最大の明るさの 1% 未満の残りは数えない（TAA のジッタ由来の雑音を「整流」して足すと、残光ゼロでも比が 0.4% ほど出るため）
    thr = GHOST_THRESHOLD * float(np.max(lin[peak_index][m] - bg))
    energy = np.maximum(lin[:, m] - bg[None, :] - thr, 0.0).sum(axis=1)
    peak = float(energy[peak_index])
    if peak <= 0:
        raise ValueError("ピークの枚に対象のエネルギーが無い（region が対象を含んでいない）")
    after = energy[peak_index + 1:]
    ratio = after / peak
    half = next((i + 1 for i, r in enumerate(ratio) if r < 0.5), None)
    return {
        "frames": n, "peakIndex": peak_index, "pixels": int(m.sum()), "peakEnergy": peak,
        "threshold": float(thr), "energy": [float(x) for x in after], "ratio": [float(x) for x in ratio],
        "halfLifeFrames": half, "meanRatio": float(ratio.mean()),
        "bgFrames": bg_n,
    }


def trail_metrics(files, region, move_frames, bg_count=4, peak_window=4) -> dict:
    """粒子を move_frames 枚ぶん動かしてから消した連番の、消えた後の尾のエネルギー（ghost と同じ E_k。ピークは複数枚の平均）。"""
    n = len(files)
    if not (1 <= move_frames <= n - 2):
        raise ValueError(f"moveFrames={move_frames} は不正（枚数 {n}。消えた後が 2 枚以上要る）")
    lin = _load(files)
    m = region_mask(lin.shape[1:], region)
    bg_n = max(1, min(bg_count, n - move_frames))
    bg = np.median(lin[-bg_n:][:, m], axis=0)
    pw = max(1, min(peak_window, move_frames))
    moving = lin[move_frames - pw:move_frames][:, m] - bg[None, :]
    thr = GHOST_THRESHOLD * float(np.max(moving))
    energy = np.maximum(lin[:, m] - bg[None, :] - thr, 0.0).sum(axis=1)
    peak = float(energy[move_frames - pw:move_frames].mean())
    if peak <= 0:
        raise ValueError("動かしている間のエネルギーが無い（region が粒子の通り道を含んでいない）")
    after = energy[move_frames:]
    ratio = after / peak
    half = next((i + 1 for i, r in enumerate(ratio) if r < 0.5), None)
    return {
        "frames": n, "moveFrames": move_frames, "pixels": int(m.sum()), "peakEnergy": peak,
        "threshold": float(thr), "energy": [float(x) for x in after], "ratio": [float(x) for x in ratio],
        "tailEnergy": float(after.sum()), "tailRatio": float(after.sum() / peak),
        "halfLifeFrames": half, "meanRatio": float(ratio.mean()), "bgFrames": bg_n, "peakFrames": pw,
    }


def ssim_metrics(files, region, ref_count=4, exposure=1.0) -> dict:
    n = len(files)
    ref_count = max(1, min(ref_count, n - 1))
    lin = _load(files)
    m = region_mask(lin.shape[1:], region)
    t = squash(lin, exposure)
    ref = t[-ref_count:].mean(axis=0)
    per = [float(ssim_map(t[i], ref)[m].mean()) for i in range(n - ref_count)]
    return {"frames": n, "refFrames": ref_count, "pixels": int(m.sum()), "perFrame": per,
            "min": float(min(per)), "mean": float(np.mean(per)), "firstFrame": per[0]}


def run_manifest(man: dict) -> dict:
    exp = float(man.get("exposure", 1.0))
    out = {"version": 1, "exposure": exp}
    for name, p in man.get("phases", {}).items():
        kind = p.get("kind", name)
        if kind == "flicker":
            out[name] = flicker_metrics(p["files"], p.get("region"), exp)
        elif kind == "ghost":
            out[name] = ghost_metrics(p["files"], p.get("region"), int(p["peakIndex"]), int(p.get("bgCount", 4)))
        elif kind == "ssim":
            out[name] = ssim_metrics(p["files"], p.get("region"), int(p.get("refCount", 4)), exp)
        elif kind == "region_std":
            out[name] = region_std_metrics(p["files"], p.get("region"), exp, p.get("maskFile"), float(p.get("maskThreshold", 0.25)))
        elif kind == "trail":
            out[name] = trail_metrics(p["files"], p.get("region"), int(p["moveFrames"]), int(p.get("bgCount", 4)), int(p.get("peakWindow", 4)))
        else:
            raise ValueError(f"知らない kind: {kind}（段階 {name}）")
    return out


def _scalars(d: dict, prefix="") -> dict:
    """比較に使うスカラー（配列は平均の値だけ。perFrame / energy / ratio の配列は個別に見ない）。"""
    r = {}
    for k, v in d.items():
        if isinstance(v, dict):
            r.update(_scalars(v, f"{prefix}{k}."))
        elif isinstance(v, (int, float)) and not isinstance(v, bool) and k not in ("frames", "pixels", "version", "peakIndex", "bgFrames", "refFrames", "moveFrames", "peakFrames"):
            r[f"{prefix}{k}"] = float(v)
    return r


# 相対差の分母の下限（値が小さい指標は、小さな絶対差を拡大して見せない）。キーの末尾で引く。
#   ratio 系 = 残光が 1% 未満は「残光なし」で、その中の揺れは決定論の乱れではない / ssim 系 = 0..1 の値なので絶対差そのもの
_FLOORS = {"rmsStd": 1e-3, "regionMeanStd": 1e-3, "meanRatio": 0.01, "tailRatio": 0.24, "meanStd": 1e-3, "p95Std": 1e-3, "min": 1.0, "mean": 1.0, "firstFrame": 1.0,
           "halfLifeFrames": 4.0}


def compare(a: dict, b: dict) -> dict:
    """2 回の実行の指標の差。相対差 = |a−b| / max(|a|, |b|, 下限)。受け入れ（決定論）は maxRelDiff ≤ 0.01。"""
    sa, sb = _scalars(a), _scalars(b)
    rel = {}
    for k in sorted(set(sa) & set(sb)):
        leaf = k.rsplit(".", 1)[-1]
        floor = _FLOORS.get(leaf, 1e-9)
        if k.startswith("ssim."):
            floor = 1.0
        if leaf == "tailEnergy":          # 尾の合計がピークの 24 枚ぶんの 1%（= 0.24 倍。tailRatio の下限と同じ）未満は「尾なし」。その中の揺れは決定論の乱れではない
            floor = 0.24 * max(sa.get(k.replace("tailEnergy", "peakEnergy"), 0.0), sb.get(k.replace("tailEnergy", "peakEnergy"), 0.0))
        rel[k] = abs(sa[k] - sb[k]) / max(abs(sa[k]), abs(sb[k]), floor)
    worst = max(rel, key=rel.get) if rel else None
    return {"relDiff": rel, "maxRelDiff": rel[worst] if worst else 0.0, "worst": worst,
            "within1pct": all(v <= 0.01 for v in rel.values())}


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description="時間方向の画質指標（PFM の連番 → JSON）")
    g = ap.add_mutually_exclusive_group(required=True)
    g.add_argument("--manifest", help="撮った PFM の一覧と領域（temporal_metrics.mjs が書く）")
    g.add_argument("--compare", nargs=2, metavar=("A.json", "B.json"), help="2 回の結果の差")
    g.add_argument("--ratio", nargs=2, metavar=("NEW.json", "OLD.json"), help="region_std の比 new / old（run_manifest の出力 2 つ）")
    ap.add_argument("--max-ratio", type=float, help="--ratio の合否（meanStd と rmsStd の比がこれ以下）。省略で pass を出さない")
    ap.add_argument("--out", help="JSON の出力先（省略で標準出力）")
    args = ap.parse_args(argv)
    if args.manifest:
        res = run_manifest(json.loads(Path(args.manifest).read_text(encoding="utf-8")))
    elif args.ratio:
        res = ratio_metrics(*(json.loads(Path(p).read_text(encoding="utf-8")) for p in args.ratio), max_ratio=args.max_ratio)
    else:
        res = compare(*(json.loads(Path(p).read_text(encoding="utf-8")) for p in args.compare))
    text = json.dumps(res, ensure_ascii=False, indent=2)
    if args.out:
        Path(args.out).write_text(text + "\n", encoding="utf-8")
    else:
        sys.stdout.buffer.write((text + "\n").encode("utf-8"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
