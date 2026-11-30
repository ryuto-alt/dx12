// DN5: VFX プリセットの受け入れ測定（スナップショットのエンジン、headless）。
//   node tools/showcase/vfx_preset_review.mjs --snapshot <lane>/<sha> [--out DIR] [--port N] [--only p_a,p_b]
// 1 プリセットごとに次を測って DIR/review.json へ書く。
//   shimmer : 一定の dt(0.1 秒)で 12 枚を撮り、tools/bench/vfx_shimmer.mjs の analyze に掛ける（TEMPORAL_SHIMMER の有無）
//   review  : DN1 の runShotReview(target=エンティティ, vfxSeek=1.5) のブロッキング件数
//   perf    : 再生したまま 240 フレーム流し、perf_stats の gpuPassMs.vfxSim + vfxDraw の平均と、プリセットの budget.epicMs
// 窓もカーソルも使わない。終了コード: 0 全部合格 / 1 不合格あり / 2 エラー / 3 枠が空かない。
import fs from "node:fs";
import path from "node:path";
import { spawnSync } from "node:child_process";
import { fileURLToPath } from "node:url";
import { createRequire } from "node:module";
import { connect, sleep, REPO_ROOT } from "../bench/lib/engine.mjs";
import { buildProject } from "./lib/c9_project.mjs";
import { analyze, loadLimits } from "../bench/vfx_shimmer.mjs";

const SIZE = [960, 540];
const PLACE = { p_rain_heavy: [0, 3.5, 0], p_snow_blizzard: [0, 3.5, 0], p_dust_motes: [0, 1.5, 0], p_fireflies: [0, 1.2, 0] };
const PRESETS = ["p_smoke_column", "p_dust_motes", "p_snow_blizzard", "p_rain_heavy", "p_fireflies", "p_waterfall_mist", "p_sparks_weld"];
const CAMERA = { position: [0, 2.2, -8.5], target: [0, 1.4, -2] };
const SEEK_T0 = 1.0, SEEK_DT = 1 / 60, SEEK_N = 16;   // 実フレーム刻み(60fps)の連続した動きにする

function parseArgs(argv, env = process.env) {
  const a = { snapshot: null, out: path.join(env.USERPROFILE ?? ".", "dx12-scorecard", "w2", "dn5", "review"), port: 8887, only: null };
  for (let i = 0; i < argv.length; i++) {
    const k = argv[i];
    if (k === "--snapshot") a.snapshot = argv[++i];
    else if (k === "--out") a.out = argv[++i];
    else if (k === "--port") a.port = Number(argv[++i]);
    else if (k === "--only") a.only = argv[++i].split(",");
    else throw new Error(`不明な引数: ${k}`);
  }
  if (!a.snapshot) throw new Error("--snapshot <lane>/<sha> が要る");
  return a;
}

async function shoot(conn, base) {
  const r = await conn.call("screenshot_final", { path: base, format: "png", width: SIZE[0], height: SIZE[1], gizmos: false, deterministic: true, settleFrames: 4 }, 300_000);
  const f = r.files?.png ?? r.path ?? `${base}.png`;
  if (path.resolve(f) !== path.resolve(`${base}.png`) && fs.existsSync(f)) fs.copyFileSync(f, `${base}.png`);
  if (!fs.existsSync(`${base}.png`)) throw new Error(`撮影の出力が無い: ${base}.png`);
}

async function openScene(conn, scene) {
  for (let i = 0; i < 60; i++) {
    try { await conn.call("open_scene", { path: scene }, 300_000); break; }
    catch (e) { if (i === 59 || !/in progress|ModeConflict|MODE/i.test(e.message)) throw e; await sleep(500); }
  }
  await conn.call("set_editor_camera", CAMERA);
  await conn.call("step_frames", { frames: 30 }, 300_000);
}

const place = async (conn, p) => conn.call("vfx_place", { asset: `engine/vfx2/presets/${p}.uvfx`, position: (PLACE[p] ?? [0, 0, 0]).map((v, i) => (i === 2 ? v - 2 : v)) });

function readPng(file) {
  const require = createRequire(path.join(REPO_ROOT, "tools", "mcp-server", "package.json"));
  const { PNG } = require("pngjs");
  const p = PNG.sync.read(fs.readFileSync(file));
  return { width: p.width, height: p.height, data: p.data };
}

async function main(argv) {
  const a = parseArgs(argv);
  fs.mkdirSync(a.out, { recursive: true });
  const built = buildProject(path.join(a.out, "_project"), { only: ["lookdev_metal_normal"] });
  const scene = built.scenes.lookdev_metal_normal;
  for (const d of ["vfx", "vfx2"]) fs.cpSync(path.join(REPO_ROOT, "assets", "engine", d), path.join(built.project, "assets", "engine", d), { recursive: true });
  {
    const night = JSON.parse(fs.readFileSync(path.join(REPO_ROOT, "tests", "golden", "projects", "golden_core", "assets", "scenes", "vfx_flipbook.json"), "utf8"));
    night.entities = night.entities.filter((e) => e.name !== "Fire");
    night.postProcess = { ...(night.postProcess ?? {}), exposureOn: true, exposure: 2.5 };   // 夜の場面の見えを持ち上げる（review の fix が示す exposureOn の手当て）
    fs.writeFileSync(path.join(built.project, "assets", "scenes", "vfx_review.json"), JSON.stringify(night));
  }
  const script = path.join(REPO_ROOT, "tools", "engine_instance.ps1");
  const name = `dn5-review-${process.pid}`;
  const q = (s) => `'${String(s).replace(/'/g, "''")}'`;
  const stop = () => spawnSync("pwsh", ["-NoProfile", "-File", script, "-Name", name, "-Stop"], { stdio: "ignore" });
  stop();
  const r = spawnSync("pwsh", ["-NoProfile", "-Command", `& ${q(script)} -Name ${q(name)} -Port ${a.port} -Mode headless -Project ${q(built.project)} -FromSnapshot ${q(a.snapshot)} -IdleExitMin 20`], { encoding: "utf8" });
  if (r.status !== 0) { console.error((r.stderr || r.stdout || "").trim().slice(0, 400)); return r.status === 3 ? 3 : 2; }
  process.once("exit", stop);
  let conn = null;
  let failed = 0;
  try {
    for (let i = 0; i < 240 && !conn; i++) { try { conn = await connect(a.port); await conn.call("ping"); } catch { conn = null; await sleep(500); } }
    if (!conn) throw new Error("エンジンへ繋がらない");
    await conn.call("audio:setMasterVolume", { volume: 0 }).catch(() => {});
    const { runShotReview } = await import(path.join(REPO_ROOT, "tools", "mcp-server", "shotReview.ts").replace(/\\/g, "/").replace(/^/, "file:///"));
    const limits = loadLimits();
    const result = {};
    await openScene(conn, scene);
    await shoot(conn, path.join(a.out, "baseline"));
    const bg = readPng(path.join(a.out, "baseline.png"));
    for (const p of PRESETS.filter((x) => !a.only || a.only.includes(x))) {
      const dir = path.join(a.out, p);
      fs.mkdirSync(dir, { recursive: true });
      const res = (result[p] = {});
      const epicMs = JSON.parse(fs.readFileSync(path.join(REPO_ROOT, "assets", "engine", "vfx2", "presets", `${p}.uvfx`), "utf8")).budget?.epicMs ?? null;

      // 1) シマー: 一定 dt の連番
      await openScene(conn, scene);
      const pl = await place(conn, p);
      await conn.call("step_frames", { frames: 4 }, 300_000);
      const frames = [];
      for (let k = 0; k < SEEK_N; k++) {
        await conn.call("vfx_seek", { entity: pl.entityId, t: Math.round((SEEK_T0 + SEEK_DT * k) * 10000) / 10000 });
        await conn.call("step_frames", { frames: 6 }, 300_000);
        const base = path.join(dir, `seq${String(k).padStart(2, "0")}`);
        await shoot(conn, base);
        frames.push(readPng(`${base}.png`));
      }
      const an = analyze(frames, { limits, background: bg });
      res.shimmer = { codes: an.issues.map((i) => i.code), coverageMaxPct: an.coverage.maxPct, ratio: an.shimmer.ratio, limit: an.shimmer.limit, roiPixels: an.shimmer.roiPixels };
      res.shimmer.pass = !JSON.stringify(res.shimmer.codes).includes("TEMPORAL_SHIMMER");
      if (!res.shimmer.pass) failed++;

      // 2) shot_review（VFX を対象）
      try {
        // 月と地面と石のある夜の場面（ゴールデンのヒーローと同じ）で見る。真っ黒な背景だと露出の検査が VFX と無関係に落ちる。
        await openScene(conn, "scenes/vfx_review.json");
        const pl2 = await place(conn, p);
        await conn.call("step_frames", { frames: 4 }, 300_000);
        pl.entityId = pl2.entityId;
        await conn.call("vfx_seek", { entity: pl.entityId, t: 1.5 });
        const h = await conn.call("get_hierarchy", { maxDepth: 0, limit: 50 });
        let anchor = null;
        for (const n of h?.roots ?? h?.nodes ?? []) {
          const b = await conn.call("get_bounds", { entity: n.entityId ?? n.id, includeChildren: true }).catch(() => null);
          // 床や空の巨大な箱は避ける(視点が遠くなりすぎて真っ黒になる)。大きさ 20m 未満のメッシュを選ぶ。
          if (b && b.hasMesh !== false && Array.isArray(b.min) && Math.max(...b.max.map((v, i) => v - b.min[i])) < 20) { anchor = n.entityId ?? n.id; break; }
        }
        const rv = await runShotReview({ call: (m, params, o) => {
          let q = params;
          if (m === "step_frames" && q?.hold) { q = { ...q }; delete q.hold; }   // headless では hold すると撮影が真っ黒になる(実測)
          if (m === "screenshot_final") q = { settleFrames: 4, ...q };
          if (process.env.DN5_DEBUG && ["set_editor_camera", "screenshot_final", "get_bounds"].includes(m)) console.error("[dbg]", m, JSON.stringify(q));
          return conn.call(m, q, o?.timeout ?? 300_000);
        } }, { target: { group: [pl.entityId, anchor] }, preset: "hero", vfxSeek: 1.5, returnImages: "none" }, { outDir: dir });
        res.review = { ...rv.structured.summary, issues: rv.structured.issues.slice(0, 3), views: rv.structured.views.map((v) => ({ name: v.name, metrics: v.metrics ?? v.stats })).slice(0, 2) };
        if (res.review.blocking > 0) failed++;
      } catch (e) { res.review = { error: e.message }; failed++; }

      // 3) 予算: 再生したまま流して perf_stats
      await openScene(conn, scene);
      await place(conn, p);
      await conn.call("step_frames", { frames: 240 }, 300_000);
      const ps = await conn.call("perf_stats", { window: 120 });
      const g = ps.gpuPassMs ?? {};
      const sim = Number(g.vfxSim ?? 0), draw = Number(g.vfxDraw ?? 0);
      const st = await conn.call("vfx_stats", {}).catch(() => ({}));
      res.perf = { vfxSimMs: sim, vfxDrawMs: draw, totalMs: +(sim + draw).toFixed(4), epicMs, alive: (st.list ?? []).map((x) => x.alive), pass: epicMs == null ? null : sim + draw <= epicMs };
      if (res.perf.pass === false) failed++;
      console.log(`${p}: shimmer=${res.shimmer.pass} blocking=${res.review.blocking ?? "ERR"} gpu=${res.perf.totalMs}ms/epic ${epicMs}`);
    }
    fs.writeFileSync(path.join(a.out, "review.json"), JSON.stringify(result, null, 1));
    return failed ? 1 : 0;
  } catch (e) {
    console.error(`[vfx_preset_review] ${e.stack ?? e.message}`);
    return 2;
  } finally {
    try { conn?.close(); } catch { /* 切断済み */ }
    stop();
  }
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) process.exit(await main(process.argv.slice(2)));
