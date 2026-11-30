// 残光の測定（W2-D3 / VFX-07）。UnoFX の焚き火（Campfire）を出して消した後の TAA の尾を、反応マスクの被覆あり / なしで比べる。
//   決定論: 固定 dt の step_frames（deterministic）、VFX のシードは固定（シーンの seed）、vfx_seek で時刻を固定、5 回の平均。
//   既定の手順（runTrailDet + 直列の撮影）は、焚き火を置く → 2 フレーム → seek → 2 フレームの順で、seek を処理するフレームで位置が確定している。
//   旧手順（--no-det --no-seq）は set_transform と vfx_seek が同じフレームに競合し、焚き火の見えが run ごとに 2 桁違った（peak 150〜380 と 9600）。
//   残る揺れ: TAA のジッタ位相が run ごとにずれる（ピークは run 間で 0.1% 以内、尾は ±15%）。そのため 5 回の平均で比べる。--probe on|off で同じ設定の run 間の差を確かめる。
//   使い方: node tools/bench/vfx_afterimage.mjs [--runs 5] [--json out.json] [--exe <exe>] [--extra '{"reactiveScale":1}'] [--probe on|off]
//   被覆あり / なし = VFX の被覆（vfx::DrawReactiveCoverage）だけを切る（エンジンの環境変数 UNO_VFX_COVERAGE_OFF。reactiveEnabled は両方 ON、quality 1 の TAA v2）。
//   減り = 1 - 平均(あり) / 平均(なし)。
//   要: DLSS OFF のビルド。エンジンは --background / --headless のみ（lib/engine.mjs）。
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { createHash } from "node:crypto";
import { REPO_ROOT, findDefaultExe, resolveProject, launchEngine, connect, sleep, portOpen } from "./lib/engine.mjs";
import { loadGoldenEntries } from "./lib/goldenStore.mjs";
import { loadScenarios, resolveEntry, scenePositions, Rig, runTrail, phaseManifest, analyzeManifest, findPython } from "./temporal_metrics.mjs";

const argv = process.argv.slice(2);
const opt = (k, d) => { const i = argv.indexOf(k); return i >= 0 ? argv[i + 1] : d; };
const RUNS = Number(opt("--runs", 5));
const extra = JSON.parse(opt("--extra", "{}"));
const SEQ = !argv.includes("--no-seq");   // 既定: 直列の撮影
const DET = !argv.includes("--no-det");   // 既定: 決定論版の手順（runTrailDet）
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

// runTrail の決定論版（--det）。runTrail は「set_transform → vfx_seek」を続けて送るので、seek を処理するフレームで焚き火の位置が
// まだ退避位置のままのことがある（放出体は seek の瞬間の位置に固定されるため、run ごとに別の絵になる）。ここでは、先に位置を入れて 2 フレーム進めてから seek し、
// seek も 2 フレーム進めて確実に処理させてから撮り始める。消す側も、退避 → 1 フレーム → seek(0) の順で、尾の最初の撮影が消えた絵になるようにする。
async function runTrailDet(rig, name, p, camOf, common) {
  const hidden = p.hiddenPosition ?? [0, -50, 0];
  await rig.setCamera(camOf());
  for (const e of p.hide ?? []) await rig.hide(e, hidden);
  await rig.hide(p.entity, hidden);
  await rig.advance(common.warmupFrames + common.settleFrames, { resetParticles: p.resetParticles !== false });
  await rig.hide(p.entity, p.visiblePosition);
  await rig.advance(2);
  if (p.vfxSeek) { await rig.eng.call("vfx_seek", { name: p.entity, t: p.vfxSeek.t }); await rig.advance(2); }
  const files = [];
  for (let k = 0; k < p.moveFrames; k++) files.push(await rig.capture(name));
  await rig.hide(p.entity, hidden);
  if (p.vfxSeek) await rig.eng.call("vfx_seek", { name: p.entity, t: 0 });
  await rig.advance(1);
  for (let k = 0; k < p.afterFrames; k++) files.push(await rig.capture(name));
  await rig.restore([...(p.hide ?? []), p.entity]);
  return phaseManifest(name, p, files);
}

async function one(coverage, run) {
  // VFX の被覆だけを切る A/B（エンジンの UNO_VFX_COVERAGE_OFF）。反応マスクの diff 側（reactiveEnabled）は両方 ON のまま
  if (coverage) delete process.env.UNO_VFX_COVERAGE_OFF; else process.env.UNO_VFX_COVERAGE_OFF = "1";
  const eng = await launchEngine({ exe, project: proj, scene: entry.scene });
  let conn;
  try {
    conn = await connect(eng.port);
    await openScene(conn, entry.scene);
    // ジッタを 0 にする: step_frames の間に何フレーム余計に描かれたかでジッタ位相が run ごとにずれ、尾が ±15% 揺れるため（位相が効かなければ run は一致する）。
    // 尾は履歴の再投影と反応マスクで決まるので、ジッタ 0 でも A/B の意味は保たれる（--jitter 1 で従来のジッタに戻せる）
    await conn.call("set_taa", { enabled: true, jitterScale: Number(opt("--jitter", 0)) });
    await conn.call("set_taa_v2", { quality: 1, reactiveEnabled: true, ...extra });
    const outDir = path.join(tmp, `${coverage ? "on" : "off"}${run}`);
    fs.mkdirSync(outDir, { recursive: true });
    const rig = new Rig(conn, { position: entry.camera.position, target: entry.camera.target }, cfg.common, outDir, home);
    const p = sc.phases[PHASE];
    let drawn = false;
    if (SEQ) {   // step と screenshot を直列にする（Promise.all だと撮影が何フレーム目に載るかが揺れる疑い）
      rig.capture = async (tag, { resetParticles = false } = {}) => {
        const file = path.join(rig.outDir, `${tag}_${String(rig.n++).padStart(3, "0")}.png`);
        const sa = { frames: 1, deterministic: true, dt: rig.dt, hold: true };
        if (resetParticles) sa.reset_particles = true;
        await conn.call("step_frames", sa, 300_000);
        const r = await conn.call("screenshot_final", { format: "pfm", gizmos: false, path: file }, 300_000);
        return r.files?.pfm ?? r.path;
      };
    }
    const cap = rig.capture.bind(rig);
    rig.capture = async (...a) => { const f = await cap(...a); if (rig.n <= p.moveFrames) { const st = await conn.call("get_reactive_stats", {}); drawn = drawn || st.coverageDrawn; } return f; };
    const m = await (DET ? runTrailDet : runTrail)(rig, PHASE, p, () => ({ position: entry.camera.position, target: entry.camera.target }), cfg.common);
    const hashes = m.files.map((f) => createHash("md5").update(fs.readFileSync(f)).digest("hex").slice(0, 6));   // 決定論の診断: 画像が run 間で同じか
    const res = analyzeManifest(python, { exposure: cfg.common.exposure, phases: { [PHASE]: m } }, tmp);
    fs.rmSync(outDir, { recursive: true, force: true });   // PFM は 1 枚が大きい。解析後すぐ消す
    return { tail: res[PHASE].tailEnergy, peak: res[PHASE].peakEnergy, energy: res[PHASE].energy, hashes, coverageDrawn: drawn };
  } finally {
    try { conn?.close(); } catch {}
    eng.kill();
    for (let i = 0; i < 100 && (await portOpen(eng.port, 150)); i++) await sleep(300);
  }
}
const out = { runs: RUNS, extra, on: [], off: [] };
// 決定論の確認（--probe on|off）: 同じ設定を RUNS 回走らせ、フレームごとのエネルギー列が一致するかを見る（一致 = 測定が決定論）
const probe = opt("--probe", null);
if (probe) {
  const rs = [];
  for (let r = 0; r < RUNS; r++) rs.push(await one(probe === "on", r));
  out.probe = { coverage: probe === "on", tails: rs.map((x) => x.tail), peaks: rs.map((x) => x.peak),
                identical: rs.every((x) => JSON.stringify(x.energy) === JSON.stringify(rs[0].energy)), firstEnergy: rs.map((x) => x.energy.slice(0, 6)), hashes: rs.map((x) => x.hashes.join(" ")) };
  console.log(JSON.stringify(out, null, 1));
  if (opt("--json", null)) fs.writeFileSync(opt("--json", null), JSON.stringify(out, null, 1));
  fs.rmSync(tmp, { recursive: true, force: true });
  process.exit(0);
}
for (let r = 0; r < RUNS; r++) { out.off.push(await one(false, r)); out.on.push(await one(true, r)); }
const mean = (a) => a.reduce((s, x) => s + x.tail, 0) / a.length;
out.meanOff = mean(out.off); out.meanOn = mean(out.on);
out.reduction = out.meanOff > 0 ? 1 - out.meanOn / out.meanOff : null;   // null = 被覆なしでも尾が無い（測れる残光が無い）
out.deterministic = out.on.every((x) => JSON.stringify(x.energy) === JSON.stringify(out.on[0].energy)) && out.off.every((x) => JSON.stringify(x.energy) === JSON.stringify(out.off[0].energy));
console.log(JSON.stringify(out, null, 1));
const j = opt("--json", null);
if (j) fs.writeFileSync(j, JSON.stringify(out, null, 1));
fs.rmSync(tmp, { recursive: true, force: true });
