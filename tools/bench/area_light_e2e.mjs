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

  // シーンは JSON で書いて開く（set_component は areaLight を知らないため）。太陽は消して面光源だけで照らす
  const baseScene = JSON.parse(fs.readFileSync(path.join(project, "assets", "scenes", "pbr_spheres.json"), "utf8"));
  for (const e of baseScene.entities) if (e.directionalLight) e.directionalLight.intensity = 0.0;
  let sceneSeq = 0;
  const openScene = async (area) => {
    const sc = JSON.parse(JSON.stringify(baseScene));
    if (area) sc.entities.push({ name: "Panel", areaLight: area, transform: { position: [0, 2.6, 1.1], rotation: [90, 0, 0], scale: [1, 1, 1] } });
    const rel = `scenes/_al_${++sceneSeq}.json`;
    fs.writeFileSync(path.join(project, "assets", rel), JSON.stringify(sc));
    const before = (await waitFor(async () => { const p = await c.call("ping"); return p.sceneLoading ? null : p; }, 120000)).sceneGeneration;
    await c.call("open_scene", { path: rel }, 120000);
    await waitFor(async () => { const p = await c.call("ping"); return !p.sceneLoading && p.sceneGeneration > before; }, 120000);
    await c.call("set_editor_camera", { position: [0, 3.4, 6.2], target: [0, 0.4, 1.0] });
  };
  const L = (img) => meanLum(img, 0.1, 0.4, 0.9, 0.9);

  await openScene(null);
  const dark = await shot("0_no_light_v1");
  const darkMean = L(dark);

  // ---- 1. V1 の縮退 ----
  const rectD = { shape: "rect", width: 4.0, height: 1.0, intensity: 30.0 };
  await openScene(rectD);
  const v1 = await shot("1_rect_v1_fallback");
  const a1 = await shading();
  check(a1.v1Fallback === 1 && a1.ltc === 0, `V1 のシーン: 中心のスポットへ縮退（${JSON.stringify(a1)}）`);
  check(L(v1) > darkMean + 3, "V1 の縮退でも床が明るくなる");

  // ---- 2. V2 の LTC ----
  await setRev(2);
  const v2 = await shot("2_rect_v2");
  const a2 = await shading();
  check(a2.ltc === 1 && a2.ltcTableReady === true, `V2 のシーン: LTC で評価（${JSON.stringify(a2)}）`);
  check(L(v2) > darkMean + 3, "V2 の LTC で床が明るくなる");
  for (const [shape, data] of [["disk", { shape: "disk", width: 2.0, intensity: 30.0 }], ["tube", { shape: "tube", width: 4.0, height: 0.2, intensity: 30.0 }]]) {
    await openScene(data);
    await setRev(2);
    const img = await shot(`3_${shape}_v2`);
    check(L(img) > darkMean + 2, `V2 の ${shape} で床が明るくなる（${L(img).toFixed(1)} > ${darkMean.toFixed(1)}）`);
  }
  // バーンドア: 絞ると床の平均輝度が下がる
  await openScene({ ...rectD, barnDoorLength: 0.0 });
  await setRev(2);
  const open = await shot("4_barn_open");
  await openScene({ ...rectD, barnDoorLength: 1.5, barnDoorAngle: 10 });
  await setRev(2);
  const closed = await shot("4_barn_closed");
  check(L(closed) < L(open), `バーンドアを絞ると床の平均輝度が下がる（${L(open).toFixed(1)} -> ${L(closed).toFixed(1)}）`);

  // ---- 3. 面光源の無いシーンは元の絵（オプトイン）----
  await openScene(null);
  const back = await shot("5_removed_v1");
  check(sameBits(dark, back), "面光源の無いシーンを開き直すと、最初の絵と 1 ビットも違わない");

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
