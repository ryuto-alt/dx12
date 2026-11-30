// vfx_smoke_sort の検証（W2-D2 / VFX-04b）。「検査が効いている」ことを FLIP で確かめる。
//   1. vfx_smoke_sort（既定の sort:auto）を撮り直し、基準（tests/golden/vfx_smoke_sort.png）との FLIP 平均が 0.03 以下。
//   2. 同じ配置で sort:"none"（vfx_smoke_sort_none。group:negative）を撮り、基準との FLIP 平均が 0.03 を超える。
//   FLIP は tools/parity の venv（flip_evaluator）。環境変数 DX12_PARITY_PYTHON（venv の python）か tools/parity/.venv を使う。無ければ終了コード 77（SKIP）。
//   GPU の枠・エンジンの起動は golden.mjs が行う（--background。窓は出ない）。要: build\release に DLSS OFF のビルド。
//   使い方: node tests/golden/projects/golden_core/vfx_sort_check.mjs [--max 0.03]
import fs from "node:fs";
import path from "node:path";
import { spawnSync } from "node:child_process";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const repo = path.resolve(here, "..", "..", "..", "..");
const args = process.argv.slice(2);
const maxIdx = args.indexOf("--max");
const MAX = maxIdx >= 0 ? Number(args[maxIdx + 1]) : 0.03;

const cands = [process.env.DX12_PARITY_PYTHON, path.join(repo, "tools", "parity", ".venv", "Scripts", "python.exe"), path.join(repo, "tools", "parity", ".venv", "bin", "python")].filter(Boolean);
const py = cands.find((c) => fs.existsSync(c));
if (!py) { console.log("SKIP vfx_sort_check: FLIP の python が無い（DX12_PARITY_PYTHON か tools/parity/setup.ps1）"); process.exit(77); }

const flip = (a, b) => {
  const code = "import sys,flip_evaluator as f\nr=f.evaluate(sys.argv[1],sys.argv[2],'LDR',inputsRGB=True)\nprint(float(r[1]))";
  const r = spawnSync(py, ["-I", "-c", code, a, b], { encoding: "utf8", timeout: 120_000 });
  const v = Number(String(r.stdout ?? "").trim().split(/\r?\n/).pop());
  if (r.status !== 0 || !Number.isFinite(v)) throw new Error(`FLIP を計算できない: ${String(r.stderr ?? "").slice(0, 200)}`);
  return v;
};
const golden = (extra) => {
  const r = spawnSync(process.execPath, [path.join(repo, "tools", "bench", "golden.mjs"), ...extra], { cwd: repo, encoding: "utf8", timeout: 540_000 });
  return r;
};

const baseline = path.join(repo, "tests", "golden", "vfx_smoke_sort.png");
const outDir = path.join(repo, "build", "golden-out");
golden(["--only", "vfx_smoke_sort"]);   // 撮り直し（合否は後で FLIP で見る。ここでは画像が出ればよい）
golden(["--group", "negative", "--only", "vfx_smoke_sort_none"]);   // 基準が無いので不合格で返るが、画像は出る
let ok = true;
const sorted = flip(baseline, path.join(outDir, "vfx_smoke_sort.png"));
const none = flip(baseline, path.join(outDir, "vfx_smoke_sort_none.png"));
console.log(`FLIP(基準 vs 撮り直し sort:auto) = ${sorted.toFixed(5)} (<= ${MAX})`);
console.log(`FLIP(基準 vs sort:none)         = ${none.toFixed(5)} (> ${MAX})`);
if (!(sorted <= MAX)) { console.log("NG ソートありの撮り直しが基準から離れている"); ok = false; }
if (!(none > MAX)) { console.log("NG sort:none が閾値を超えない（検査が効いていない）"); ok = false; }
console.log(ok ? "OK vfx_sort_check" : "FAIL vfx_sort_check");
process.exit(ok ? 0 : 1);
