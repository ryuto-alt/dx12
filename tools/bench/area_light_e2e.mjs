// 面光源（AreaLight。W3-C4 / LS-06）のエンジン実機チェック。窓は出さない（--background）。
//   node tools/bench/area_light_e2e.mjs [--exe <build/release>] [--out <画像の出力先>] [--port N] [--debug-layer]
//
// 確かめること（tests/golden/projects/golden_core の pbr_spheres。太陽を消して面光源だけで照らす）:
//   1. V1 のシーンに面光源を置く -> 中心のスポットへ縮退して光る（get_shading の areaLights.v1Fallback = 1）。床が明るくなる
//   2. shadingRevision=2 にすると LTC（areaLights.ltc = 1、ltcTableReady = true）。矩形・円盤・チューブのそれぞれで床と球が照らされ、
//      粗い球ほどハイライトが広い（左から右へ roughness が増える）。画像は --out へ保存（比較用に V1 の縮退も保存）
//   3. 面光源を消す（delete_entity）と、絵は面光源を置く前と 1 ビットも違わない（オプトイン）
//   4. --debug-layer: D3D12 デバッグレイヤーの ERROR が 0 件
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { createRequire } from "node:module";
import { spawnSync } from "node:child_process";
import { launchInstance, connect, sleep, REPO_ROOT } from "./lib/engine.mjs";

const args = process.argv.slice(2);
const argOf = (k, d) => { const i = args.indexOf(k); return i >= 0 ? args[i + 1] : d; };
const buildDir = argOf("--exe", path.join(REPO_ROOT, "build", "release"));
const port = Number(argOf("--port", "8893"));
const outDir = argOf("--out", path.join(os.tmpdir(), "area-light-e2e"));
const debugLayer = args.includes("--debug-layer");
fs.mkdirSync(outDir, { recursive: true });

const require = createRequire(import.meta.url);
function loadPng() {
  const common = spawnSync("git", ["rev-parse", "--path-format=absolute", "--git-common-dir"], { cwd: REPO_ROOT, encoding: "utf8" }).stdout.trim();
  for (const root of [REPO_ROOT, path.dirname(common)]) {
    try { return require(path.join(root, "tools", "mcp-server", "node_modules", "pngjs")).PNG; } catch { /* 次へ */ }
  }
  throw new Error("pngjs が見つからない（tools/mcp-server で npm ci）");
}
const PNG = loadPng();

const project = fs.mkdtempSync(path.join(os.tmpdir(), "area-light-proj-"));
fs.cpSync(path.join(REPO_ROOT, "tests", "golden", "projects", "golden_core"), project, { recursive: true });

let failures = 0, checks = 0;
const check = (cond, msg) => { checks++; if (!cond) { failures++; console.log(`FAIL ${msg}`); } else console.log(`ok   ${msg}`); };
if (debugLayer) process.env.DX12_D3D_DEBUG = "1";

const readPng = (file) => { const p = PNG.sync.read(fs.readFileSync(file)); return { w: p.width, h: p.height, d: p.data }; };
const meanLum = (img, fx0, fy0, fx1, fy1) => {
  let n = 0, s = 0;
  for (let y = Math.floor(img.h * fy0); y < Math.floor(img.h * fy1); y++)
    for (let x = Math.floor(img.w * fx0); x < Math.floor(img.w * fx1); x++) { const i = (y * img.w + x) * 4; s += 0.2126 * img.d[i] + 0.7152 * img.d[i + 1] + 0.0722 * img.d[i + 2]; n++; }
  return s / n;
};
const sameBits = (a, b) => a.w === b.w && a.h === b.h && Buffer.compare(Buffer.from(a.d), Buffer.from(b.d)) === 0;

const inst = await launchInstance({
  name: "w3-ltc-e2e", project, port, buildDir, mode: "background",
  extraArgs: ["--scene", "scenes/pbr_spheres.json", "--size", "960x540", "--no-dred"],
});
let c;
try {
  c = await connect(port);
  const waitFor = async (pred, ms = 30000) => { const t0 = Date.now(); for (;;) { const v = await pred(); if (v) return v; if (Date.now() - t0 > ms) return null; await sleep(200); } };
  await waitFor(async () => (await c.call("ping")).currentScene);
  await c.call("set_editor_camera", { position: [0, 3.4, 6.2], target: [0, 0.4, 1.0] });
  const shot = async (name) => {
    await c.call("step_frames", { frames: 30, deterministic: true }, 120000);
    const r = await c.call("screenshot_final", { deterministic: true, gizmos: false, settleFrames: 8, path: path.join(outDir, `${name}.png`) }, 120000);
    return readPng(r.path);
  };
  const shading = async () => (await c.call("get_shading")).areaLights ?? {};
  const setRev = async (rev) => {
    await c.call("set_shading", { shadingRevision: rev });
    await waitFor(async () => (await c.call("get_shading")).appliedRevision === rev);
    await c.call("step_frames", { frames: 4, deterministic: true }, 60000);
  };

  // 太陽を消す（面光源だけで照らす）
  await c.call("set_component", { name: "Sun", component: "directionalLight", data: { intensity: 0.0 } });
  const dark = await shot("0_no_light_v1");
  const darkMean = meanLum(dark, 0.1, 0.4, 0.9, 0.9);

  // ---- 1. V1 の縮退 ----
  const made = await c.call("create_entity", { type: "area_light", name: "Panel", position: [0, 2.6, 1.1] });
  await waitFor(async () => (await shading()).count === 1);
  await c.call("set_component", { name: "Panel", component: "areaLight", data: { width: 4.0, height: 1.0, intensity: 30.0 } });
  const v1 = await shot("1_rect_v1_fallback");
  const a1 = await shading();
  check(a1.v1Fallback === 1 && a1.ltc === 0, `V1 のシーン: 中心のスポットへ縮退（${JSON.stringify(a1)}）`);
  check(meanLum(v1, 0.1, 0.4, 0.9, 0.9) > darkMean + 3, "V1 の縮退でも床が明るくなる");

  // ---- 2. V2 の LTC ----
  await setRev(2);
  const darkV2 = await shot("2_no_light_v2_probe");   // 面光源ありの V2（確認用）
  const a2 = await shading();
  check(a2.ltc === 1 && a2.ltcTableReady === true, `V2 のシーン: LTC で評価（${JSON.stringify(a2)}）`);
  check(meanLum(darkV2, 0.1, 0.4, 0.9, 0.9) > darkMean + 3, "V2 の LTC で床が明るくなる");
  for (const [shape, data] of [["rect", { shape: "rect" }], ["disk", { shape: "disk", width: 2.0 }], ["tube", { shape: "tube", width: 4.0, height: 0.2 }]]) {
    await c.call("set_component", { name: "Panel", component: "areaLight", data });
    const img = await shot(`3_${shape}_v2`);
    check(meanLum(img, 0.1, 0.4, 0.9, 0.9) > darkMean + 2, `V2 の ${shape} で床が明るくなる（${meanLum(img, 0.1, 0.4, 0.9, 0.9).toFixed(1)} > ${darkMean.toFixed(1)}）`);
  }
  // バーンドア: 絞ると狭い範囲だけ（床の平均輝度が下がる）
  await c.call("set_component", { name: "Panel", component: "areaLight", data: { shape: "rect", width: 4.0, height: 1.0, barnDoorLength: 0.0 } });
  const open = await shot("4_barn_open");
  await c.call("set_component", { name: "Panel", component: "areaLight", data: { barnDoorLength: 1.5, barnDoorAngle: 10 } });
  const closed = await shot("4_barn_closed");
  check(meanLum(closed, 0.1, 0.4, 0.9, 0.9) < meanLum(open, 0.1, 0.4, 0.9, 0.9), "バーンドアを絞ると床の平均輝度が下がる");

  // ---- 3. 消すと元の絵（オプトイン）----
  await setRev(1);
  await c.call("delete_entity", { name: "Panel" });
  await waitFor(async () => (await shading()).count === 0);
  const back = await shot("5_removed_v1");
  check(sameBits(dark, back), "面光源を消すと、置く前の絵と 1 ビットも違わない（V1）");

  const ping = await c.call("ping");
  check(!!ping, "落ちない");
} finally {
  const logPath = path.join(inst.dir, "dx12_engine.log");
  const log = fs.existsSync(logPath) ? fs.readFileSync(logPath, "utf8") : "";
  if (debugLayer) {
    const errors = log.split(/\r?\n/).filter((l) => /\[D3D12 id=\d+\]/.test(l) && /ERROR|CORRUPTION/.test(l));
    console.log(`--- D3D12 デバッグレイヤー ERROR ${errors.length} 件 ---`);
    errors.slice(0, 20).forEach((l) => console.log("  " + l.slice(0, 300)));
    check(errors.length === 0, "D3D12 デバッグレイヤーの ERROR / CORRUPTION が 0 件");
  }
  const lt = log.split(/\r?\n/).filter((l) => /面光源|LTC/.test(l));
  lt.slice(0, 10).forEach((l) => console.log("  log: " + l.slice(0, 200)));
  if (c) c.close();
  inst.kill();
}
console.log(`\n${checks - failures}/${checks} ok。画像: ${outDir}`);
process.exit(failures ? 1 : 0);
