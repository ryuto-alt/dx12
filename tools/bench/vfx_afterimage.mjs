// 残光の測定（W2-D3 / VFX-07）。UnoFX の焚き火（Campfire）を出して消した後の TAA の尾を、反応マスクの被覆あり / なしで比べる。
//   決定論: 固定 dt の step_frames（deterministic）、VFX のシードは固定（エンティティ名から）、vfx_seek で時刻を固定、5 回の平均。
//   使い方: node tools/bench/vfx_afterimage.mjs [--runs 5] [--json out.json] [--exe <exe>] [--extra '{"reactiveScale":1}']
//   被覆あり = taaV2.reactiveEnabled:true、なし = false（どちらも quality 1 の TAA v2）。減り = 1 - 平均(あり) / 平均(なし)。
//   要: DLSS OFF のビルド。エンジンは --background / --headless のみ（lib/engine.mjs）。
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { REPO_ROOT, findDefaultExe, resolveProject, launchEngine, connect, sleep, portOpen } from "./lib/engine.mjs";
import { loadGoldenEntries } from "./lib/goldenStore.mjs";
import { loadScenarios, resolveEntry, scenePositions, Rig, runTrail, phaseManifest, analyzeManifest, findPython } from "./temporal_metrics.mjs";

const argv = process.argv.slice(2);
const opt = (k, d) => { const i = argv.indexOf(k); return i >= 0 ? argv[i + 1] : d; };
const RUNS = Number(opt("--runs", 5));
const extra = JSON.parse(opt("--extra", "{}"));
const SCENE = "taa_torture_fx", PHASE = "particle_trail_fx";

async function openScene(eng, scene) {
  for (let i = 0; i < 600; i++) {
    const p = await eng.call("ping");
    if (p.currentScene === scene && !p.sceneLoading) return;
    try { await eng.call("open_scene", { path: scene }, 300_000); } catch (e) { if (!/already in progress/.test(e.message)) throw e; }
    await sleep(500);
  }
  throw new Error("scene not opened");
}

const cfg = loadScenarios();
const sc = cfg.scenes[SCENE];
const entry = resolveEntry(SCENE, sc, loadGoldenEntries(path.join(REPO_ROOT, "tests", "golden")).scenes);
const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "vfxafter-"));
const proj = path.join(tmp, "proj");
fs.cpSync(resolveProject(entry.project), proj, { recursive: true });
const home = scenePositions(proj, entry.scene);
const python = findPython(null);
const exe = opt("--exe", null) ?? findDefaultExe();

async function one(coverage, run) {
  const eng = await launchEngine({ exe, project: proj, scene: entry.scene });
  let conn;
  try {
    conn = await connect(eng.port);
    await openScene(conn, entry.scene);
    await conn.call("set_taa", { enabled: true });
    await conn.call("set_taa_v2", { quality: 1, reactiveEnabled: coverage, ...extra });
    const outDir = path.join(tmp, `${coverage ? "on" : "off"}${run}`);
    fs.mkdirSync(outDir, { recursive: true });
    const rig = new Rig(conn, { position: entry.camera.position, target: entry.camera.target }, cfg.common, outDir, home);
    const p = sc.phases[PHASE];
    let drawn = false;
    const cap = rig.capture.bind(rig);
    rig.capture = async (...a) => { const f = await cap(...a); if (rig.n <= p.moveFrames) { const st = await conn.call("get_reactive_stats", {}); drawn = drawn || st.coverageDrawn; } return f; };
    const m = await runTrail(rig, PHASE, p, () => ({ position: entry.camera.position, target: entry.camera.target }), cfg.common);
    const res = analyzeManifest(python, { exposure: cfg.common.exposure, phases: { [PHASE]: m } }, tmp);
    fs.rmSync(outDir, { recursive: true, force: true });   // PFM は 1 枚が大きい。解析後すぐ消す
    return { tail:res[PHASE].tailEnergy, peak: res[PHASE].peakEnergy, coverageDrawn: drawn };
  } finally {
    try { conn?.close(); } catch {}
    eng.kill();
    for (let i = 0; i < 100 && (await portOpen(eng.port, 150)); i++) await sleep(300);
  }
}
const out = { runs: RUNS, extra, on: [], off: [] };
for (let r = 0; r < RUNS; r++) { out.off.push(await one(false, r)); out.on.push(await one(true, r)); }
const mean = (a) => a.reduce((s, x) => s + x.tail, 0) / a.length;
out.meanOff = mean(out.off); out.meanOn = mean(out.on);
out.reduction = 1 - out.meanOn / out.meanOff;
console.log(JSON.stringify(out, null, 1));
const j = opt("--json", null);
if (j) fs.writeFileSync(j, JSON.stringify(out, null, 1));
fs.rmSync(tmp, { recursive: true, force: true });
