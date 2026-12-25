// vfx_lowres の検証（W2-D3 / VFX-07）。半解像度の合成が、全解像度の参照と見た目で同等であること。
//   1. vfx_lowres（resolution:half）と vfx_lowres_full（resolution:full）を撮る（同じ配置・同じ seek）。
//   2. FLIP の平均が 0.05 以下。
//   3. 縁のハロー（深度の段差で、半解像度の方が全解像度より明るい縁取りで、幅が 2px を超えるもの）が 0 画素。
//      差分画像（半 - 全の輝度）がしきい値を超える画素のうち、柱 / 箱の輪郭の近く（輪郭の検出 = 全解像度の画像の勾配）にあり、
//      3x3 の縮小（erosion）を 1 回かけても残る（= 幅 3px 以上）ものを数える。
//   FLIP は tools/parity の venv（flip_evaluator）。環境変数 DX12_PARITY_PYTHON か tools/parity/.venv を使う。無ければ終了コード 77（SKIP）。
//   画像の読み込みと縁の検出は python（PIL / numpy / scipy。-I）。GPU の枠・エンジンの起動は golden.mjs が行う（--background。窓は出ない）。要: build\release に DLSS OFF のビルド。
//   使い方: node tests/golden/projects/golden_core/vfx_lowres_check.mjs [--max 0.05]
import fs from "node:fs";
import path from "node:path";
import { spawnSync } from "node:child_process";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const repo = path.resolve(here, "..", "..", "..", "..");
const args = process.argv.slice(2);
const maxIdx = args.indexOf("--max");
const MAX = maxIdx >= 0 ? Number(args[maxIdx + 1]) : 0.05;

const cands = [process.env.DX12_PARITY_PYTHON, path.join(repo, "tools", "parity", ".venv", "Scripts", "python.exe"), path.join(repo, "tools", "parity", ".venv", "bin", "python")].filter(Boolean);
const py = cands.find((c) => fs.existsSync(c));
if (!py) { console.log("SKIP vfx_lowres_check: FLIP の python が無い（DX12_PARITY_PYTHON か tools/parity/setup.ps1）"); process.exit(77); }

const flip = (a, b) => {
  const code = "import sys,flip_evaluator as f\nr=f.evaluate(sys.argv[1],sys.argv[2],'LDR',inputsRGB=True)\nprint(float(r[1]))";
  const r = spawnSync(py, ["-I", "-c", code, a, b], { encoding: "utf8", timeout: 120_000 });
  const v = Number(String(r.stdout ?? "").trim().split(/\r?\n/).pop());
  if (r.status !== 0 || !Number.isFinite(v)) throw new Error(`FLIP を計算できない: ${String(r.stderr ?? "").slice(0, 200)}`);
  return v;
};
// ハローの画素数（python -I。PIL / numpy / scipy）。
const halo = (half, full) => {
  const code = [
    "import sys, numpy as np",
    "from PIL import Image",
    "from scipy import ndimage as ndi",
    "h = np.asarray(Image.open(sys.argv[1]).convert('RGB'), dtype=np.float32) / 255.0",
    "f = np.asarray(Image.open(sys.argv[2]).convert('RGB'), dtype=np.float32) / 255.0",
    "L = lambda a: 0.2126 * a[..., 0] + 0.7152 * a[..., 1] + 0.0722 * a[..., 2]",
    "lh, lf = L(h), L(f)",
    "ex = (lh - lf) > 0.06",                                    // 半解像度の方が明るい
    "g = np.hypot(ndi.sobel(lf, axis=0), ndi.sobel(lf, axis=1))",
    "edge = ndi.binary_dilation(g > 0.25, iterations=3)",     // 輪郭の近く
    "m = ex & edge",
    "core = ndi.binary_erosion(m, structure=np.ones((3, 3), bool), iterations=1)",   // 幅 3px 以上だけ残る
    "print(int(core.sum()))",
  ].join("\n");
  const r = spawnSync(py, ["-I", "-c", code, half, full], { encoding: "utf8", timeout: 120_000 });
  const v = Number(String(r.stdout ?? "").trim().split(/\r?\n/).pop());
  if (r.status !== 0 || !Number.isFinite(v)) throw new Error(`ハローを数えられない: ${String(r.stderr ?? "").slice(0, 300)}`);
  return v;
};
const golden = (extra) => spawnSync(process.execPath, [path.join(repo, "tools", "bench", "golden.mjs"), ...extra], { cwd: repo, encoding: "utf8", timeout: 540_000 });

const outDir = path.join(repo, "build", "golden-out");
golden(["--only", "vfx_lowres"]);
golden(["--group", "negative", "--only", "vfx_lowres_full"]);   // 参照用で基準が無いので不合格で返るが、画像は出る
const half = path.join(outDir, "vfx_lowres.png"), full = path.join(outDir, "vfx_lowres_full.png");
if (!fs.existsSync(half) || !fs.existsSync(full)) { console.log("FAIL vfx_lowres_check: 画像が出ていない（golden.mjs の出力を確認）"); process.exit(1); }
let ok = true;
const f = flip(half, full);
const hp = halo(half, full);
console.log(`FLIP(半解像度 vs 全解像度) = ${f.toFixed(5)} (<= ${MAX})`);
console.log(`縁のハロー（幅 3px 以上の明るい縁取り）の画素数 = ${hp} (== 0)`);
if (!(f <= MAX)) { console.log("NG FLIP が閾値を超えた"); ok = false; }
if (hp !== 0) { console.log("NG 縁のハローがある"); ok = false; }
console.log(ok ? "OK vfx_lowres_check" : "FAIL vfx_lowres_check");
process.exit(ok ? 0 : 1);
