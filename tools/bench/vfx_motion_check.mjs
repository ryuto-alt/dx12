// vfx_motion_check.mjs - 速く動く layers が、TAA / DLSS で尾を引いたり薄まったりしないかを、実時間で動かして撮った連続コマで見る。headless。
//   node tools/bench/vfx_motion_check.mjs [--exe <DX12Engine.exe>] [--fx <.uvfx>] [--out DIR]
//   fast: 短いエフェクト（既定は 0.12 秒の衝撃波）を 1 コマ = 1/60 秒になる速さで繰り返し再生して撮り続け、時刻の順に 8 枚並べる
//         （撮るコマは選べないので多めに撮り、撮った直後の時計で並べ替える。時計は撮影から数コマ遅れる）。
//   half: 半解像度の霧の球を 6 m/s で横へ動かしながら撮る。
//   行 = off（基準）/ TAA / TAA v2（マスク無し・有り）/ DLSS（マスク無し・有り）。DIR に fast.png / half.png。GPU の結果に頼る合否は付けない（目で見る）。終了コード: 0 / 1 例外 / 3 枠が空かない。
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { createRequire } from "node:module";
import { connect, findDefaultExe, launchEngine, sleep, REPO_ROOT } from "./lib/engine.mjs";
import { waitEngineIdle } from "./wait_engine_idle.mjs";

const args = process.argv.slice(2);
const opt = (k, d) => (args.includes(k) ? args[args.indexOf(k) + 1] : d);
const { PNG } = createRequire(import.meta.url)(path.join(REPO_ROOT, "tools/mcp-server/node_modules/pngjs"));
const out = path.resolve(opt("--out", path.join(os.homedir(), "dx12-scorecard", "vfx", "motion")));
if (!(await waitEngineIdle())) process.exit(3);
fs.mkdirSync(out, { recursive: true });
const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "vfx-motion-")), project = path.join(tmp, "project");
fs.cpSync(path.join(REPO_ROOT, "tools/showcase/fx_stage"), project, { recursive: true });
fs.mkdirSync(path.join(project, "scripts"), { recursive: true });
fs.mkdirSync(path.join(project, "assets/fx"), { recursive: true });
const stage = JSON.parse(fs.readFileSync(path.join(project, "assets/scenes/night_stage.json"), "utf8"));
const read = (p) => JSON.parse(fs.readFileSync(p, "utf8"));
const core = path.join(REPO_ROOT, "assets/engine/vfx_core");
const ring = read(path.join(core, "p_core_shock_ring.uvfx"));
ring.duration = 0.2; ring.loop = true; ring.layers[0].duration = 0.12; ring.lights = []; ring.events = [];
const fast = opt("--fx", null) ? read(path.resolve(opt("--fx"))) : ring;
const fog = read(path.join(core, "p_core_fog_ball.uvfx"));

let eng = null, conn = null, fail = 0;
try {
  eng = await launchEngine({ exe: opt("--exe", null) ?? findDefaultExe(), project, name: "vfx-motion" });
  for (let i = 0; i < 240 && !conn; i++) { try { conn = await connect(eng.port); await conn.call("ping"); } catch { conn = null; await sleep(500); } }
  const step = (frames, extra = {}) => conn.call("step_frames", { frames, ...extra }, 300_000);
  let n = 0;
  const shot = async () => { const f = path.join(tmp, `s${n++}.png`); const r = await conn.call("screenshot_final", { path: f, gizmos: false }, 300_000); return PNG.sync.read(fs.readFileSync(r.path ?? f)); };
  const open = async (kind, scale) => {
    const doc = kind === "fast" ? fast : fog;
    fs.writeFileSync(path.join(project, "assets/fx", `${kind}.uvfx`), JSON.stringify(doc));
    const fx = { name: "Effect", vfx: { asset: `fx/${kind}.uvfx`, seed: 1, timeScale: scale, lights: true }, transform: { position: [0, kind === "fast" ? 0.6 : 0, 0.5], rotation: [0, 0, 0], scale: [1, 1, 1] } };
    fs.writeFileSync(path.join(project, "assets/scenes", `${kind}.json`), JSON.stringify({ ...stage, entities: [...stage.entities, fx] }));
    for (let i = 0; ; i++) { try { await conn.call("open_scene", { path: `scenes/${kind}.json` }, 300_000); break; } catch (e) { if (i > 120) throw e; await sleep(500); } }
    await conn.call("set_editor_camera", { position: [0, 1.7, -5.2], target: [0, 1, 0] });
  };
  await conn.call("set_view_size", { width: 0, height: 0 });
  const modes = [["off", { mode: "off" }, null], ["taa", { mode: "taa" }, { quality: 0 }], ["taa2-nomask", { mode: "taa" }, { quality: 1, reactiveEnabled: false }], ["taa2", { mode: "taa" }, { quality: 1, reactiveEnabled: true }],
    ["dlss-nomask", { mode: "dlss", quality: "quality" }, { quality: 0, reactiveEnabled: false }], ["dlss", { mode: "dlss", quality: "quality" }, { quality: 0, reactiveEnabled: true }]];
  const Z = 0.42, N = 8;
  for (const kind of ["fast", "half"]) {
    const rows = [];
    for (const [name, up, v2] of modes) {
      await open(kind, 1);
      const u = await conn.call("set_upscaler", up);
      if (v2) await conn.call("set_taa_v2", v2);
      await step(4, { deterministic: true, hold: false });
      await step(60);
      const fps = 1000 / ((await conn.call("perf_stats", { window: 24 })).frameMs?.avg ?? 1000 / ((await conn.call("perf_stats", {})).fps ?? 60));
      const scale = Math.max(1, fps / 60), cells = [], times = [];
      if (kind === "fast") { await open(kind, scale); await conn.call("set_upscaler", up); if (v2) await conn.call("set_taa_v2", v2); }
      await step(60);
      let mask = false;
      const rec0 = (await conn.call("get_reactive_stats", {})).recordedFrames;
      for (let k = 0; k < (kind === "fast" ? 28 : N); k++) {
        if (kind === "fast") {
          cells.push(await shot());
        } else {
          let stop = false; const x = (ms) => -2.4 + (((ms / 1000) * 6 * scale) % 4.8);   // 1 コマ 0.1 m
          const t0 = performance.now(), mover = (async () => { while (!stop) await conn.call("set_transform", { name: "Effect", position: [x(performance.now() - t0), 0, 0.5] }); })();
          await sleep(180 + k * 21); cells.push(await shot()); stop = true; await mover;
        }
        const s = await conn.call("vfx_stats"); times.push(s.fx?.[0]?.time?.toFixed(3) ?? "-");
        times[k] = times[k] === "-" ? 0 : Number(times[k]) % (kind === "fast" ? fast.duration || 1 : 1e9);
      }
      mask = (await conn.call("get_reactive_stats", {})).recordedFrames > rec0;
      if (kind === "fast") {   // 時刻の順に等間隔で 8 枚
        const by = cells.map((img, i) => ({ img, t: times[i] })).sort((a, b) => a.t - b.t), pick = Array.from({ length: N }, (_, i) => by[Math.round((i * (by.length - 1)) / (N - 1))]);
        cells.splice(0, cells.length, ...pick.map((p) => p.img)); times.splice(0, times.length, ...pick.map((p) => p.t));
      }
      rows.push(cells);
      console.log(`${kind} ${name} (${u.active ?? u.mode}) fps=${fps.toFixed(0)} scale=${scale.toFixed(2)} mask=${mask} t=${times.join(" ")}`);
    }
    const W = rows[0][0].width, H = rows[0][0].height, x0 = Math.floor(W * 0.12), cw = Math.floor(W * 0.76 * Z / 1.6), y0 = Math.floor(H * 0.2), ch = Math.floor(H * 0.62 * Z / 1.6), sc = 1.6 / Z;
    const sheet = new PNG({ width: (cw + 4) * N, height: (ch + 4) * rows.length });
    rows.forEach((cells, r) => cells.forEach((img, c) => {
      for (let y = 0; y < ch; y++) for (let x = 0; x < cw; x++) {
        const s = ((y0 + Math.floor(y * sc)) * W + x0 + Math.floor(x * sc)) * 4, d = ((r * (ch + 4) + y) * sheet.width + c * (cw + 4) + x) * 4;
        img.data.copy(sheet.data, d, s, s + 3); sheet.data[d + 3] = 255;
      }
      if (c === 3 || c === 5) fs.writeFileSync(path.join(out, `${kind}.${modes[r][0]}.${c}.png`), PNG.sync.write(img));
    }));
    fs.writeFileSync(path.join(out, `${kind}.png`), PNG.sync.write(sheet));
  }
} catch (e) { fail++; console.log(`EXCEPTION ${e.stack ?? e}`); }
finally { try { conn?.close(); } catch { /* 切断済み */ } eng?.kill(); }
fs.rmSync(tmp, { recursive: true, force: true, maxRetries: 20, retryDelay: 250 });   // 止めた直後はまだ掴まれている
process.exit(fail ? 1 : 0);
