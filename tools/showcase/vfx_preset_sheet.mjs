// DN5: VFX プリセットのシート撮影(スナップショットのエンジンで vfx_place → vfx_seek → 決定論スクリーンショット)。
//   node tools/showcase/vfx_preset_sheet.mjs --snapshot <lane>/<sha> [--out DIR] [--port N] [--only p_a,p_b]
// 出力: DIR/<preset>/t<秒>.png と DIR/baseline.png(VFX なし)、DIR/stats.json(vfx_stats)。被覆は vfx_preset_coverage.py で測る。
// 窓もカーソルも使わない(engine_instance.ps1 の headless、スナップショットから)。終了コード: 0 / 2 エラー / 3 枠が空かない。
import fs from "node:fs";
import path from "node:path";
import { spawnSync } from "node:child_process";
import { fileURLToPath } from "node:url";
import { connect, sleep, REPO_ROOT } from "../bench/lib/engine.mjs";
import { buildProject } from "./lib/c9_project.mjs";

const TIMES = [0.25, 0.5, 1, 1.5, 2, 3];
const SIZE = [960, 540];
// 置き場所(ワールド)。雨・雪・ほこり・蛍の箱は位置が中心なので地面の上へ上げる。
const PLACE = { p_rain_heavy: [0, 3.5, 0], p_snow_blizzard: [0, 3.5, 0], p_dust_motes: [0, 1.5, 0], p_fireflies: [0, 1.2, 0] };
const PRESETS = ["p_smoke_column", "p_dust_motes", "p_snow_blizzard", "p_rain_heavy", "p_fireflies", "p_waterfall_mist", "p_sparks_weld"];
const CAMERA = { position: [0, 2.2, -8.5], target: [0, 1.4, -2] };   // 太陽つきの lookdev_metal_normal(球は z=0、VFX は z=-2 に置く)

export function parseArgs(argv, env = process.env) {
  const a = { snapshot: null, out: path.join(env.USERPROFILE ?? ".", "dx12-scorecard", "w2", "dn5"), port: 8886, only: null };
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

export async function main(argv) {
  const a = parseArgs(argv);
  fs.mkdirSync(a.out, { recursive: true });
  const built = buildProject(path.join(a.out, "_project"), { only: ["lookdev_metal_normal"] });
  const scene = built.scenes.lookdev_metal_normal;
  // スナップショットのエンジンの ASSETS_DIR はビルド元(メインのチェックアウト)を指す。ここの新しい vfx2 は、使い捨てプロジェクトの assets へ写して読ませる。
  for (const d of ["vfx", "vfx2"]) fs.cpSync(path.join(REPO_ROOT, "assets", "engine", d), path.join(built.project, "assets", "engine", d), { recursive: true });
  const script = path.join(REPO_ROOT, "tools", "engine_instance.ps1");
  const name = `dn5-sheet-${process.pid}`;
  const q = (s) => `'${String(s).replace(/'/g, "''")}'`;
  const stop = () => spawnSync("pwsh", ["-NoProfile", "-File", script, "-Name", name, "-Stop"], { stdio: "ignore" });
  stop();
  const r = spawnSync("pwsh", ["-NoProfile", "-Command", `& ${q(script)} -Name ${q(name)} -Port ${a.port} -Mode headless -Project ${q(built.project)} -FromSnapshot ${q(a.snapshot)} -IdleExitMin 20`], { encoding: "utf8" });
  if (r.status !== 0) { console.error((r.stderr || r.stdout || "").trim().slice(0, 400)); return r.status === 3 ? 3 : 2; }
  process.once("exit", stop);
  let conn = null;
  try {
    for (let i = 0; i < 240 && !conn; i++) { try { conn = await connect(a.port); await conn.call("ping"); } catch { conn = null; await sleep(500); } }
    if (!conn) throw new Error("エンジンへ繋がらない");
    await conn.call("audio:setMasterVolume", { volume: 0 }).catch(() => {});
    const stats = {};
    await openScene(conn, scene);
    await shoot(conn, path.join(a.out, "baseline"));
    for (const p of PRESETS.filter((x) => !a.only || a.only.includes(x))) {
      fs.mkdirSync(path.join(a.out, p), { recursive: true });
      stats[p] = {};
      for (const t of TIMES) {
        await openScene(conn, scene);
        const pl = await conn.call("vfx_place", { asset: `engine/vfx2/presets/${p}.uvfx`, position: (PLACE[p] ?? [0, 0, 0]).map((v, i) => (i === 2 ? v - 2 : v)) });
        await conn.call("step_frames", { frames: 4 }, 300_000);
        await conn.call("vfx_seek", { entity: pl.entityId, t });
        await conn.call("step_frames", { frames: 6 }, 300_000);
        await shoot(conn, path.join(a.out, p, `t${t}`));
        if (t === 1.5) stats[p] = await conn.call("vfx_stats", {}).catch((e) => ({ error: e.message }));
      }
      console.log(`${p}: 撮影完了`);
    }
    fs.writeFileSync(path.join(a.out, "stats.json"), JSON.stringify(stats, null, 1));
    return 0;
  } catch (e) {
    console.error(`[vfx_preset_sheet] ${e.message}`);
    return 2;
  } finally {
    try { conn?.close(); } catch { /* 切断済み */ }
    stop();
  }
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) process.exit(await main(process.argv.slice(2)));
