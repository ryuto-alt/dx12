// vfx_half_check.mjs - layers の resolution: half を、full と並べて確かめる（docs/VFX_LAYERS.md）。headless。窓・カーソル・音は使わない。
//   node tools/bench/vfx_half_check.mjs [--exe <DX12Engine.exe>] [--fx <.uvfx>] [--pos x,y,z] [--t 秒] [--out DIR]
//   柱に重ねて置き、アップスケーラごとに (1) 十分に落ち着いた絵の full との差 (2) 止まった場面の連続 8 コマの揺れ (3) VfxDraw の GPU 時間 を出す。
//   DIR には <アップスケーラ>.<full|half>.png（柱の周りを 3 倍に切り出したもの）を残す。終了コード: 0 / 1 基準の外 / 3 枠が空かない。
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { createRequire } from "node:module";
import { connect, findDefaultExe, launchEngine, sleep, REPO_ROOT } from "./lib/engine.mjs";
import { waitEngineIdle } from "./wait_engine_idle.mjs";

const args = process.argv.slice(2);
const opt = (k, d) => (args.includes(k) ? args[args.indexOf(k) + 1] : d);
const { PNG } = createRequire(import.meta.url)(path.join(REPO_ROOT, "tools/mcp-server/node_modules/pngjs"));
const src = JSON.parse(fs.readFileSync(path.resolve(opt("--fx", path.join(REPO_ROOT, "assets/engine/vfx_core/p_core_fog_ball.uvfx"))), "utf8"));
const pos = opt("--pos", "1.5,0,2.0").split(",").map(Number), t = Number(opt("--t", "2"));
const out = path.resolve(opt("--out", path.join(os.homedir(), "dx12-scorecard", "vfx", "half")));
if (!(await waitEngineIdle())) process.exit(3);
fs.mkdirSync(out, { recursive: true });
const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "vfx-half-")), project = path.join(tmp, "project");
fs.cpSync(path.join(REPO_ROOT, "tools/showcase/fx_stage"), project, { recursive: true });
fs.mkdirSync(path.join(project, "scripts"), { recursive: true });
fs.mkdirSync(path.join(project, "assets", "fx"), { recursive: true });
const stage = JSON.parse(fs.readFileSync(path.join(project, "assets/scenes/night_stage.json"), "utf8"));
stage.postProcess.debandOn = false; stage.ssr.enabled = false;   // 毎コマ変わるディザと SSR のノイズを、揺れの測定から除く
const kinds = ["none", "full", "half"];
for (const k of kinds) {
  const layers = src.layers.map((l) => (l.resolution === "half" ? { ...l, resolution: k === "half" ? "half" : "full" } : l));
  fs.writeFileSync(path.join(project, "assets/fx", `${k}.uvfx`), JSON.stringify({ ...src, layers }));
  const fx = { name: "Effect", vfx: { asset: `fx/${k}.uvfx`, seed: 1, lights: true }, transform: { position: pos, rotation: [0, 0, 0], scale: [1, 1, 1] } };
  fs.writeFileSync(path.join(project, "assets/scenes", `${k}.json`), JSON.stringify({ ...stage, entities: k === "none" ? stage.entities : [...stage.entities, fx] }));
}
// 描く大きさはパネルに合わせる（最終画が縮まない）。DLSS は決定論の撮影では使われないので、実時間で撮る
let eng = null, conn = null, fail = 0;
try {
  eng = await launchEngine({ exe: opt("--exe", null) ?? findDefaultExe(), project, name: "vfx-half" });
  for (let i = 0; i < 240 && !conn; i++) { try { conn = await connect(eng.port); await conn.call("ping"); } catch { conn = null; await sleep(500); } }
  const step = (frames, extra = {}) => conn.call("step_frames", { frames, ...extra }, 300_000);
  let n = 0;
  const shot = async () => { const f = path.join(tmp, `s${n++}.png`); const r = await conn.call("screenshot_final", { path: f, gizmos: false }, 300_000); return PNG.sync.read(fs.readFileSync(r.path ?? f)); };
  // 平均・最大・8/255 を超えた画素の割合（%）
  const diff = (a, b) => { let s = 0, m = 0, c = 0; for (let o = 0; o < a.data.length; o += 4) { const d = Math.max(...[0, 1, 2].map((k) => Math.abs(a.data[o + k] - b.data[o + k]))); s += d; m = Math.max(m, d); c += d > 8; } const px = a.data.length / 4; return { mean: +(s / px).toFixed(3), max: m, over8: +((c / px) * 100).toFixed(3) }; };
  const crop = (img, name) => {
    const W = img.width, [cw, ch, z] = [260, 220, 4], x0 = Math.floor(W * 0.55), y0 = Math.floor(img.height * 0.24), o = new PNG({ width: cw * z, height: ch * z });
    for (let y = 0; y < ch * z; y++) for (let x = 0; x < cw * z; x++) img.data.copy(o.data, (y * cw * z + x) * 4, ((y0 + Math.floor(y / z)) * W + x0 + Math.floor(x / z)) * 4, ((y0 + Math.floor(y / z)) * W + x0 + Math.floor(x / z)) * 4 + 4);
    fs.writeFileSync(path.join(out, name), PNG.sync.write(o));
  };
  await conn.call("set_view_size", { width: 0, height: 0 });
  for (const up of [{ mode: "off" }, { mode: "taa" }, { mode: "dlss", quality: "quality" }]) {
    const res = {};
    for (const k of kinds) {
      for (let i = 0; ; i++) { try { await conn.call("open_scene", { path: `scenes/${k}.json` }, 300_000); break; } catch (e) { if (i > 120) throw e; await sleep(500); } }
      await conn.call("set_editor_camera", { position: [0, 1.7, -5.2], target: [0, 1, 0] });
      const u = await conn.call("set_upscaler", up);
      await step(4, { deterministic: true, hold: false });
      if (k !== "none") await conn.call("vfx_seek", { t });
      await step(60);
      const seq = [];
      for (let i = 0; i < 8; i++) { await step(1); seq.push(await shot()); }
      const s = await conn.call("vfx_stats"), p = await conn.call("perf_stats", { window: 24 });
      const sway = seq.slice(1).map((x, i) => diff(seq[i], x));
      res[k] = { img: seq[7], active: u.active ?? u.mode, half: s.layersHalf, ms: p.gpuPassMs?.vfxDraw ?? 0, sway: { mean: Math.max(...sway.map((d) => d.mean)), max: Math.max(...sway.map((d) => d.max)), over8: Math.max(...sway.map((d) => d.over8)) } };
      if (k !== "none") crop(seq[7], `${up.mode}.${k}.png`);
      if (k !== "none") fs.writeFileSync(path.join(out, `${up.mode}.${k}.all.png`), PNG.sync.write(seq[7]));
      console.log(`${up.mode}(${res[k].active}) ${k}: 揺れ ${JSON.stringify(res[k].sway)} VfxDraw ${res[k].ms.toFixed?.(3)}ms half=${s.layersHalf}`);
    }
    const d = diff(res.full.img, res.half.img);
    const ok = res.half.half === true && !res.full.half && d.mean < 1.0 && res.half.sway.mean <= res.full.sway.mean + 0.1 && diff(res.none.img, res.half.img).mean > 1;
    if (!ok) fail++;
    console.log(`${ok ? "ok  " : "FAIL"} ${up.mode}: full との差 ${JSON.stringify(d)}`);
  }
} catch (e) { fail++; console.log(`EXCEPTION ${e.stack ?? e}`); }
finally { try { conn?.close(); } catch { /* 切断済み */ } eng?.kill(); }
fs.rmSync(tmp, { recursive: true, force: true, maxRetries: 20, retryDelay: 250 });   // 止めた直後はまだ掴まれている
process.exit(fail ? 1 : 0);
