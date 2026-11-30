"""TAAU の FLIP 比較（W2-BD-B7。tools/bench/taau_eval.mjs が呼ぶ）。

入力 JSON: {"ref": [pfm...], "configs": {"name": [pfm...], ...}, "regions": {"full": [x0,y0,x1,y1], ...}, "refScale": 2}
  ref の最後の 1 枚（64 フレーム蓄積した表示解像度の 2 倍）を refScale x refScale の箱で縮めて参照にする。
  各 config の各 PFM（リニア HDR）と参照の FLIP（LDR。0..1 へ clip したリニア値）を領域ごとに平均する。
出力: {config: {region: {mean, min, max, n}}}
依存: numpy と flip_evaluator（pip install flip-evaluator）。見つからないときは --flip-pkg で site-packages の親を足す。
実行は python -X utf8 -I ではなく -X utf8（-I だと --flip-pkg の追加パスが効かない。入力は自分で撮った PFM だけ）。
"""
import argparse
import json
import sys

import numpy as np


def read_pfm(path):
    with open(path, "rb") as f:
        assert f.readline().strip() == b"PF", "PFM（3 チャンネル）ではない: " + path
        w, h = map(int, f.readline().split())
        s = float(f.readline())
        a = np.frombuffer(f.read(), dtype="<f4" if s < 0 else ">f4").reshape(h, w, 3)
    return np.ascontiguousarray(a[::-1]).astype(np.float32)


def bilinear_resize(img, H, W):
    """画素の中心を合わせたバイリニア拡大（GPU のサンプラと同じ座標: (o + 0.5) * (in / out) - 0.5）。"""
    h, w = img.shape[:2]
    ys = np.clip((np.arange(H) + 0.5) * (h / H) - 0.5, 0, h - 1)
    xs = np.clip((np.arange(W) + 0.5) * (w / W) - 0.5, 0, w - 1)
    y0 = np.floor(ys).astype(int); y1 = np.minimum(y0 + 1, h - 1); fy = (ys - y0)[:, None, None]
    x0 = np.floor(xs).astype(int); x1 = np.minimum(x0 + 1, w - 1); fx = (xs - x0)[None, :, None]
    top = img[y0][:, x0] * (1 - fx) + img[y0][:, x1] * fx
    bot = img[y1][:, x0] * (1 - fx) + img[y1][:, x1] * fx
    return (top * (1 - fy) + bot * fy).astype(np.float32)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("manifest")
    ap.add_argument("--flip-pkg", default=None)
    ap.add_argument("--out", default=None)
    a = ap.parse_args()
    if a.flip_pkg:
        sys.path.insert(0, a.flip_pkg)
    import flip_evaluator as flip

    m = json.load(open(a.manifest, encoding="utf-8"))
    k = int(m.get("refScale", 2))
    ref = read_pfm(m["ref"][-1])
    ref = ref.reshape(ref.shape[0] // k, k, ref.shape[1] // k, k, 3).mean(axis=(1, 3)).astype(np.float32)
    H, W = ref.shape[:2]

    def region(img, r):
        return img[int(r[1] * H):int(r[3] * H), int(r[0] * W):int(r[2] * W)]

    def prep(img):
        return np.ascontiguousarray(np.clip(img, 0, 1).astype(np.float32))

    out = {}
    for name, files in m["configs"].items():
        out[name] = {}
        for rn, r in m["regions"].items():
            vals = []
            for f in files:
                t = read_pfm(f)
                if t.shape[:2] != (H, W):
                    # 空間レンダースケール（TAA + render_scale）の撮影は内部解像度。uber が表示へ拡大するのと同じバイリニアで合わせる。
                    t = bilinear_resize(t, H, W)
                vals.append(float(flip.evaluate(prep(region(ref, r)), prep(region(t, r)), "LDR", inputsRGB=False)[1]))
            out[name][rn] = {"mean": float(np.mean(vals)), "min": min(vals), "max": max(vals), "n": len(vals)}
    txt = json.dumps(out, indent=1)
    print(txt)
    if a.out:
        open(a.out, "w", encoding="utf-8").write(txt)


if __name__ == "__main__":
    main()
