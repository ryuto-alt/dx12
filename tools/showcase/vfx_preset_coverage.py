"""DN5: vfx_preset_sheet.mjs の出力から、各枠の被覆(baseline との差が閾値を超える画素の割合)とシートを作る。
使い方: python -X utf8 tools/showcase/vfx_preset_coverage.py DIR [--min 0.005]
"""
import sys, os, json
import numpy as np
from PIL import Image

TIMES = ["0.25", "0.5", "1", "1.5", "2", "3"]

def load(p):
    return np.asarray(Image.open(p).convert("RGB"), dtype=np.int16)

def main(argv):
    d = argv[0]
    mn = float(argv[argv.index("--min") + 1]) if "--min" in argv else 0.005
    base = load(os.path.join(d, "baseline.png"))
    out, bad = {}, 0
    for p in sorted(x for x in os.listdir(d) if x.startswith("p_") and os.path.isdir(os.path.join(d, x))):
        cov, tiles = {}, []
        for t in TIMES:
            f = os.path.join(d, p, f"t{t}.png")
            if not os.path.exists(f):
                continue
            im = load(f)
            c = float((np.abs(im - base).max(axis=2) > 12).mean())
            cov[t] = round(c, 5)
            if c <= mn:
                bad += 1
            tiles.append(Image.fromarray(im.astype(np.uint8)).resize((480, 270)))
        if tiles:
            sheet = Image.new("RGB", (480 * 3, 270 * 2))
            for i, tl in enumerate(tiles[:6]):
                sheet.paste(tl, ((i % 3) * 480, (i // 3) * 270))
            sheet.save(os.path.join(d, f"{p}_sheet.png"))
        out[p] = cov
        print(p, cov)
    json.dump(out, open(os.path.join(d, "coverage.json"), "w"), indent=1)
    print("被覆が閾値以下の枠:", bad)
    return 1 if bad else 0

if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
