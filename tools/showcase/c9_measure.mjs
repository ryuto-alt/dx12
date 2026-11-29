// C9(MH-2 直接光の BRDF v2)の受け入れ (e)(f) を測る道具(NB-C4。NB-S の道具なので tools/showcase/ に置く)。
//   highlight … lookdev_sphere_light: 球光(0.2m)の床のハイライトの直径(理論値の ±10%)と縦横比(0.9〜1.1)。G34 の期待値
//   leaks     … lookdev_metal_normal: 法線マップ付きの金属球の地平線の漏れの画素(V2 が V1 比 -50% 以下)
//   paths     … lookdev_three_paths: 地形・植生・VG の 3 経路を V1 / V2 / PT で撮り、V1・V2 それぞれの PT 基準との FLIP を記録(合否なし)
//   all       … 上の 3 つ(既定)
// 使い方:
//   node tools/showcase/c9_measure.mjs [highlight|leaks|paths|all] --snapshot <lane>/<sha> [--out DIR] [--port N] [--spp 1024]
//   node tools/showcase/c9_measure.mjs all --attach <port> --project-dir <出力先/_project>   # 起動済みのエンジン(kit engine-start)へ接続
//   node tools/showcase/c9_measure.mjs all --from-dir <出力先>                              # 撮影済みの PFM から指標だけ再計算(エンジン不要)
// ★PT の参照は V2 のリビジョンで撮る(V2 のラスタは V2 の PT と比べる。V1 は V1 の PT)。
// ★窓もカーソルも使わない: エンジンは engine_instance.ps1 の --headless(スナップショットから。他レーンの build フォルダからは起動しない)。
// 終了コード: 0 全部合格 / 1 不合格 / 2 エラー・判定不能 / 3 GPU の枠が空かなかった(あとでもう一度)。
import fs from "node:fs";
import path from "node:path";
import { spawnSync } from "node:child_process";
import { fileURLToPath } from "node:url";
import { connect, sleep, REPO_ROOT } from "../bench/lib/engine.mjs";
import { buildProject } from "./lib/c9_project.mjs";
import { FOV_V_DEG, METAL_NORMAL, SPHERE_LIGHT, THREE_PATHS } from "./lib/c9_scenes.mjs";
import { countHorizonLeaks, highlightTheory, judgeHighlight, judgeLeaks, luminance, measureHighlight, readPfm } from "./lib/c9_metrics.mjs";

export const SCHEMA = "lookdev-c9-measure/1";
const SIZE = [960, 540];

export function parseArgs(argv, env = process.env) {
  const a = { mode: "all", snapshot: null, attach: 0, projectDir: null, fromDir: null, port: Number(env.C9_PORT) || 0, spp: 1024, ptMaxSeconds: 180,
    out: path.join(env.USERPROFILE ?? env.HOME ?? ".", "dx12-scorecard", "w2", "c9"), flipPython: null, help: false };
  const rest = [...argv];
  if (rest[0] && !rest[0].startsWith("--")) a.mode = rest.shift();
  for (let i = 0; i < rest.length; i++) {
    const k = rest[i], v = () => rest[++i];
    if (k === "--snapshot") a.snapshot = v();
    else if (k === "--attach") a.attach = Number(v());
    else if (k === "--project-dir") a.projectDir = v();
    else if (k === "--from-dir") a.fromDir = v();
    else if (k === "--port") a.port = Number(v());
    else if (k === "--spp") a.spp = Number(v());
    else if (k === "--pt-max-seconds") a.ptMaxSeconds = Number(v());
    else if (k === "--out") a.out = v();
    else if (k === "--flip-python") a.flipPython = v();
    else if (k === "--help" || k === "-h") a.help = true;
    else throw new Error(`不明な引数: ${k}`);
  }
  if (!["all", "highlight", "leaks", "paths"].includes(a.mode)) throw new Error(`モードが不明: ${a.mode}`);
  if (a.snapshot && a.attach) throw new Error("--snapshot と --attach は同時に使えない");
  return a;
}

const wanted = (a, m) => a.mode === "all" || a.mode === m;
const rel = (a, ...p) => path.join(a.out, ...p);

// ── 計測(撮影済みの PFM から。エンジン不要) ─────────────────────────────────
export function measureHighlightFile(file) {
  const img = readPfm(file);
  const theory = highlightTheory(SPHERE_LIGHT.camera, SPHERE_LIGHT.light, SPHERE_LIGHT.floor.y, img.width, img.height, FOV_V_DEG);
  const m = measureHighlight(luminance(img), img.width, img.height, theory);
  const { mask, ...rest } = m;
  return { measure: rest, verdict: judgeHighlight(m) };
}

export function measureLeaksFile(file) {
  const img = readPfm(file);
  const spheres = METAL_NORMAL.spheres.map((s) => ({ center: s.center, radius: s.radius }));
  return countHorizonLeaks(luminance(img), img.width, img.height, METAL_NORMAL.camera, spheres, METAL_NORMAL.sunDir, { fovVDeg: FOV_V_DEG });
}

function analyse(a, report) {
  if (wanted(a, "highlight")) {
    const f = rel(a, "lookdev_sphere_light.v2.pfm");
    report.highlight = fs.existsSync(f) ? { revision: 2, ...measureHighlightFile(f) } : { verdict: { status: "unjudgeable", reason: `撮影が無い: ${f}` } };
    // 参考: V1 の球光(sourceRadius を読まない)も記録する。合否には使わない
    const f1 = rel(a, "lookdev_sphere_light.v1.pfm");
    if (fs.existsSync(f1)) report.highlightV1 = { revision: 1, ...measureHighlightFile(f1) };
  }
  if (wanted(a, "leaks")) {
    const f1 = rel(a, "lookdev_metal_normal.v1.pfm"), f2 = rel(a, "lookdev_metal_normal.v2.pfm");
    if (fs.existsSync(f1) && fs.existsSync(f2)) {
      const v1 = measureLeaksFile(f1), v2 = measureLeaksFile(f2);
      report.leaks = { v1, v2, verdict: judgeLeaks(v1, v2) };
    } else report.leaks = { verdict: { status: "unjudgeable", reason: "V1 / V2 の撮影が揃っていない" } };
  }
  if (wanted(a, "paths")) report.paths = pathsFlip(a);
}

function findFlipPython(a) {
  const c = [a.flipPython, process.env.LOOKDEV_FLIP_PYTHON, path.join(REPO_ROOT, "tools", "parity", ".venv", "Scripts", "python.exe")].filter(Boolean);
  return c.find((p) => fs.existsSync(p)) ?? null;
}

function runFlip(py, refPfm, testPng, outDir) {
  if (!py) return { skipped: "tools/parity の venv が無い(pwsh tools/parity/setup.ps1)" };
  const r = spawnSync(py, ["-X", "utf8", "-m", "parity", "compare", "--metrics", "flip", "--json", "--out", outDir, "--tonemap", "engine_aces", "--exposure", "none", refPfm, testPng],
    { cwd: path.join(REPO_ROOT, "tools", "parity"), encoding: "utf8", env: { ...process.env, PYTHONIOENCODING: "utf-8" } });
  if (r.status !== 0 && r.status !== 1) return { error: (r.stderr || r.stdout || "").trim().slice(0, 300) };
  try { const j = JSON.parse(r.stdout); const v = (j.metrics ?? j)?.flip_ldr_mean; return typeof v === "number" ? { flipLdrMean: v } : { error: "flip_ldr_mean が無い" }; }
  catch { return { error: "JSON を読めない" }; }
}

function pathsFlip(a) {
  const py = findFlipPython(a), out = { cameras: {}, note: "記録のみ(合否なし)。V1 / V2 のラスタは、それぞれ同じリビジョンの PT と比べる" };
  for (const cam of THREE_PATHS.cameras) {
    const row = {};
    for (const rev of [1, 2]) {
      const pt = rel(a, `lookdev_three_paths.${cam.name}.pt_v${rev}.pfm`), png = rel(a, `lookdev_three_paths.${cam.name}.v${rev}.png`);
      row[`v${rev}`] = fs.existsSync(pt) && fs.existsSync(png) ? runFlip(py, pt, png, rel(a, "flip", `${cam.name}.v${rev}`)) : { skipped: "撮影が無い" };
    }
    out.cameras[cam.name] = row;
  }
  return out;
}

// ── 撮影(エンジン) ──────────────────────────────────────────────────────────
function startFromSnapshot(a, project) {
  const script = path.join(REPO_ROOT, "tools", "engine_instance.ps1");
  const name = `c9-measure-${process.pid}`;
  const q = (s) => `'${String(s).replace(/'/g, "''")}'`;
  const port = a.port || 8885;
  const stop = () => spawnSync("pwsh", ["-NoProfile", "-File", script, "-Name", name, "-Stop"], { stdio: "ignore" });
  stop();
  const r = spawnSync("pwsh", ["-NoProfile", "-Command", `& ${q(script)} -Name ${q(name)} -Port ${port} -Mode headless -Project ${q(project)} -FromSnapshot ${q(a.snapshot)} -IdleExitMin 20`], { encoding: "utf8" });
  if (r.status !== 0) {
    const e = new Error(`engine_instance.ps1 -FromSnapshot が失敗(${r.status}): ${(r.stderr || r.stdout || "").trim().slice(0, 400)}`);
    e.exitCode = r.status === 3 ? 3 : 2;
    throw e;
  }
  process.once("exit", stop);
  return { port, stop };
}

async function waitPing(conn) {
  for (let i = 0; i < 240; i++) { try { return await conn.call("ping"); } catch (e) { if (i === 239) throw e; await sleep(500); } }
}

async function openScene(conn, scene) {
  for (let i = 0; i < 60; i++) {
    try { await conn.call("open_scene", { path: scene }, 300_000); break; }
    catch (e) { if (i === 59 || !/in progress|ModeConflict|MODE/i.test(e.message)) throw e; await sleep(500); }
  }
  await conn.call("step_frames", { frames: 30 }, 300_000);
}

async function shoot(conn, base, format, extra = {}) {
  const r = await conn.call("screenshot_final", { path: base, format, width: SIZE[0], height: SIZE[1], gizmos: false, deterministic: true, settleFrames: 8, ...extra }, 300_000);
  const f = r.files?.[format] ?? r.path ?? `${base}.${format}`;
  const want = `${base}.${format}`;
  if (path.resolve(f) !== path.resolve(want) && fs.existsSync(f)) fs.copyFileSync(f, want);
  if (!fs.existsSync(want)) throw new Error(`撮影の出力が無い: ${want}`);
}

async function setView(conn, cam, rev) {
  await conn.call("set_shading", { shadingRevision: rev });
  await conn.call("set_editor_camera", { position: cam.position, target: cam.target });
  await conn.call("step_frames", { frames: 60 }, 300_000);   // PSO の切替は次フレーム先頭。温めてから撮る
}

async function renderPt(conn, a, base) {
  await conn.call("render_reference", { spp: a.spp, bounces: 8, size: SIZE, seed: 1, output: base, formats: ["pfm"], frameBudgetMs: 40, maxSeconds: a.ptMaxSeconds }, 60_000);
  const t0 = Date.now();
  for (;;) {
    const st = await conn.call("render_reference_status", {}, 30_000);
    if (st.state === "done") return st;
    if (st.state === "failed" || st.state === "cancelled") throw new Error(`PT 基準が ${st.state}: ${st.error ?? ""}`);
    if (Date.now() - t0 > (a.ptMaxSeconds + 120) * 1000) throw new Error("PT 基準が時間切れ");
    await sleep(1000);
  }
}

// vg_stats.autoCook は { active: [job...], recent: [job...] }(job.model = assets 相対パス)。
// vg_cook 直後は job がまだ積まれていないことがあるので、model が active か recent に現れてから active が空になるまで待つ。
// 猶予内に現れなければ、すでに cook 済み(キャッシュ命中)とみなして抜ける。
export async function waitVgCook(conn, model, timeoutSec, graceSec = 20) {
  const t0 = Date.now();
  let seen = false;
  for (;;) {
    const st = await conn.call("vg_stats", {}, 30_000);
    const ac = st.autoCook ?? {};
    const active = Array.isArray(ac.active) ? ac.active : (ac.active ? [ac.active] : []);
    const recent = Array.isArray(ac.recent) ? ac.recent : [];
    const has = (xs) => xs.some((j) => j && j.model === model);
    if (has(active)) seen = true;
    if (active.length === 0 && (seen || has(recent))) return st;
    const el = (Date.now() - t0) / 1000;
    if (active.length === 0 && !seen && el > graceSec) return st;
    if (el > timeoutSec) throw new Error("VG の cook が時間切れ");
    await sleep(1000);
  }
}

async function capture(a, conn, scenes) {
  if (wanted(a, "highlight")) {
    await openScene(conn, scenes.lookdev_sphere_light);
    for (const rev of [1, 2]) { await setView(conn, SPHERE_LIGHT.camera, rev); await shoot(conn, rel(a, `lookdev_sphere_light.v${rev}`), "pfm"); }
  }
  if (wanted(a, "leaks")) {
    await openScene(conn, scenes.lookdev_metal_normal);
    for (const rev of [1, 2]) { await setView(conn, METAL_NORMAL.camera, rev); await shoot(conn, rel(a, `lookdev_metal_normal.v${rev}`), "pfm"); }
  }
  if (wanted(a, "paths")) {
    await openScene(conn, scenes.lookdev_three_paths);
    for (const p of THREE_PATHS.prepare) {
      await conn.call(p.method, p.params, 300_000);
      if (p.method === "vg_cook") await waitVgCook(conn, p.params.path, THREE_PATHS.vgWait.timeoutSec, THREE_PATHS.vgWait.queueGraceSec);
    }
    await conn.call("step_frames", { frames: 120 }, 300_000);
    for (const cam of THREE_PATHS.cameras) for (const rev of [1, 2]) {
      await setView(conn, cam, rev);
      await shoot(conn, rel(a, `lookdev_three_paths.${cam.name}.v${rev}`), "png");
      await renderPt(conn, a, rel(a, `lookdev_three_paths.${cam.name}.pt_v${rev}`));
    }
  }
  await conn.call("set_shading", { shadingRevision: 1 });
}

export function exitCodeOf(report) {
  const vs = [report.highlight?.verdict, report.leaks?.verdict].filter(Boolean);
  if (vs.some((v) => v.status === "fail")) return 1;
  if (vs.some((v) => v.status === "unjudgeable")) return 2;
  return 0;
}

export async function main(argv) {
  const a = parseArgs(argv);
  if (a.help) { console.log(fs.readFileSync(fileURLToPath(import.meta.url), "utf8").split("\n").filter((l) => l.startsWith("//")).slice(0, 16).join("\n")); return 0; }
  fs.mkdirSync(a.out, { recursive: true });
  const report = { schema: SCHEMA, mode: a.mode, capturedAt: new Date().toISOString(), fovVDeg: FOV_V_DEG, size: SIZE, spp: a.spp, snapshot: a.snapshot ?? null };
  let stop = null, conn = null;
  try {
    if (!a.fromDir) {
      if (!a.snapshot && !a.attach) throw new Error("--snapshot <lane>/<sha>、--attach <port>、--from-dir のどれかが要る(ビルドしないレーンは他レーンの build フォルダから起動しない)");
      const proj = a.projectDir ? path.resolve(a.projectDir) : rel(a, "_project");
      const built = buildProject(proj, { only: ["lookdev_metal_normal", "lookdev_sphere_light", "lookdev_three_paths"].filter((n) => wanted(a, { lookdev_sphere_light: "highlight", lookdev_metal_normal: "leaks", lookdev_three_paths: "paths" }[n])) });
      let port = a.attach;
      if (a.snapshot) { const s = startFromSnapshot(a, built.project); port = s.port; stop = s.stop; }
      conn = await connect(port);
      await waitPing(conn);
      if (a.attach) await conn.call("open_project", { path: built.project }, 120_000).then(() => sleep(3000));
      await capture(a, conn, built.scenes);
    } else a.out = path.resolve(a.fromDir);
    analyse(a, report);
    fs.writeFileSync(rel(a, "c9_measure.json"), JSON.stringify(report, null, 1));
    for (const k of ["highlight", "leaks"]) if (report[k]) console.log(`${k}: ${report[k].verdict.status} - ${report[k].verdict.reason}`);
    if (report.paths) console.log("paths:", JSON.stringify(Object.fromEntries(Object.entries(report.paths.cameras).map(([k, v]) => [k, { v1: v.v1.flipLdrMean ?? v.v1.skipped ?? v.v1.error, v2: v.v2.flipLdrMean ?? v.v2.skipped ?? v.v2.error }]))));
    console.log(`結果: ${rel(a, "c9_measure.json")}`);
    return exitCodeOf(report);
  } catch (e) {
    console.error(`[c9_measure] ${e.message}`);
    return e.exitCode ?? 2;
  } finally {
    try { conn?.close(); } catch { /* 切断済み */ }
    if (stop) stop();
  }
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) process.exit(await main(process.argv.slice(2)));
