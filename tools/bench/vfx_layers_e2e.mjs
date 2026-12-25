// vfx_layers_e2e.mjs - UnoFX の layers / lights の実機の確認（docs/VFX_LAYERS.md）。headless。窓・カーソル・音は使わない。
//   node tools/bench/vfx_layers_e2e.mjs [--exe <DX12Engine.exe>] [--no-debug-layer]
//   見るもの: 置く・seek の時計、同じ時刻のビット一致、エンティティごとの種、読めないシェーダー名のエラー、
//             リサイズ・段の切り替え・シーンの開き直し・エンティティの削除・Play / Stop で落ちないこと、D3D12 デバッグレイヤーの ERROR が 0 件。
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { connect, findDefaultExe, launchEngine, sleep, REPO_ROOT } from "./lib/engine.mjs";
import { waitEngineIdle } from "./wait_engine_idle.mjs";

const args = process.argv.slice(2);
const exe = args.includes("--exe") ? path.resolve(args[args.indexOf("--exe") + 1]) : findDefaultExe();
const debug = !args.includes("--no-debug-layer");
let checks = 0, failures = 0;
const check = (c, m) => { checks++; if (!c) failures++; console.log(`${c ? "ok  " : "FAIL"} ${m}`); };

if (!(await waitEngineIdle())) process.exit(3);
const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "vfx-layers-"));
const project = path.join(tmp, "project"), fxDir = path.join(project, "assets", "fx");
fs.cpSync(path.join(REPO_ROOT, "tools/showcase/fx_stage"), project, { recursive: true });
fs.mkdirSync(path.join(project, "scripts"), { recursive: true });
fs.mkdirSync(fxDir, { recursive: true });
const ring = (o) => ({ shader: "ShockRing", grid: [48, 6], intensity: 2, params: { p0: [1.5, 0.6, 0.4, 0] }, ...o });
const spark = { name: "s", maxParticles: 256, spawn: { rate: 100 }, init: [{ module: "shape", kind: "sphere", radius: 0.5 }, { module: "lifetime", range: [0.5, 1] }, { module: "size", start: 0.05, end: 0.02 }] };
const write = (n, o) => fs.writeFileSync(path.join(fxDir, `${n}.uvfx`), JSON.stringify({ uvfx: 1, name: n, ...o }));
// 不透明・奥・手前・粒子・光が全部入り
write("mix", { duration: 2, loop: true, emitters: [spark], layers: [
  ring({ blend: "solid", offset: [-0.8, 0.5, 0] }), ring({ blend: "alpha", duration: 1.5, softDistance: 0.3, bounds: 3 }), ring({ blend: "add", order: 100, offset: [0, 0.6, 0], resolution: "half" }),
  { shader: "FogBall", grid: [1, 1], blend: "alpha", resolution: "half", offset: [0, 1, 0], colorB: [1, 0.4, 0.1, 1], params: { p0: [0.8, 2, 0.5, 0.3] } }],
  lights: [{ offset: [0, 1, 0], intensity: 6, range: 6, flicker: { amount: 0.3, speed: 9 } }] });
write("once", { duration: 0.8, loop: false, layers: [ring({ duration: 0.8 })], events: [{ t: 0.1, name: "hit" }] });
write("bad", { layers: [ring({}), ring({ shader: "NoSuchShader" })] });
if (debug) process.env.DX12_D3D_DEBUG = "1";

let eng = null, conn = null;
try {
  eng = await launchEngine({ exe, project, name: "vfx-layers-e2e" });
  for (let i = 0; i < 240 && !conn; i++) { try { conn = await connect(eng.port); await conn.call("ping"); } catch { conn = null; await sleep(500); } }
  const step = (frames, extra = { deterministic: true }) => conn.call("step_frames", { frames, ...extra }, 300_000);
  const stats = () => conn.call("vfx_stats");
  const place = async (n, p) => (await conn.call("vfx_place", { asset: `fx/${n}.uvfx`, position: p ?? [0, 0, 0] })).entityId;
  const open = async () => {
    for (let i = 0; ; i++) { try { await conn.call("open_scene", { path: "scenes/night_stage.json" }, 300_000); break; } catch (e) { if (i > 120) throw e; await sleep(500); } }
    await conn.call("set_editor_camera", { position: [0, 1.7, -5.2], target: [0, 1, 0] });
    await step(4);
  };
  let n = 0;
  const shot = async () => { const f = path.join(tmp, `s${n++}.png`); const r = await conn.call("screenshot_final", { path: f, deterministic: true, gizmos: false, settleFrames: 12 }, 300_000); return fs.readFileSync(r.path ?? f); };

  await conn.call("set_view_size", { width: 640, height: 360 });
  await open();
  const empty = await shot();
  let s = await stats();
  check(s.fx === undefined && s.instances === 0, "VFX の無い場面: 時計もインスタンスも無い");

  const shots = [];
  for (let k = 0; k < 2; k++) {
    await open();
    const once = await place("once");
    await step(2);
    await conn.call("vfx_seek", { entity: once, t: 0.3 });
    await step(2);
    s = await stats();
    check(Math.abs(s.fx?.[0]?.time - 0.3) < 1e-6 && s.fx[0].paused && s.layersDrawn === 1, `seek: 時刻 ${s.fx?.[0]?.time}、描いた数 ${s.layersDrawn}`);
    shots.push(await shot());
    await conn.call("vfx_seek", { entity: once, t: 0.9 });
    await step(2);
    s = await stats();
    check(s.fx?.[0]?.finished === true && s.layersDrawn === 0, "loop:false は duration の後に描かない");
    if (k === 0) check((await shot()).equals(empty), "終わった後の絵は、置く前とビット一致");
  }
  check(shots[0].equals(shots[1]), "同じ時刻の 2 回の撮影がビット一致（シーンを開き直して seek）");
  check(!shots[0].equals(empty), "レイヤーが絵に出ている");

  await place("bad", [2, 0, 0]);
  await step(2);
  s = await stats();
  check(/layers\[1\]\.shader/.test(s.lastError ?? "") && /NoSuchShader/.test(s.lastError ?? ""), `読めないシェーダー名: ${s.lastError}`);

  await open();
  const a = await place("mix", [-1, 0, 0]), b = await place("mix", [1.2, 0, 0.5]);
  await step(2, { deterministic: true, hold: false });   // 決定論ステップの後の一時停止を外す
  await step(30, {});
  s = await stats();
  check(s.fx?.length === 2 && s.layersDrawn >= 4, `2 つ置いて再生: 時計 ${s.fx?.length}、描いた数 ${s.layersDrawn}`);
  check(s.fx?.every((x) => x.time > 0 && !x.paused), `再生中は時計が進む ${JSON.stringify(s.fx)}`);
  for (const [w, h] of [[1280, 720], [500, 900], [1920, 1080], [640, 360]]) { await conn.call("set_view_size", { width: w, height: h }); await step(4, {}); }
  for (const u of [{ mode: "taau", quality: "performance" }, { mode: "dlss", quality: "quality" }, { mode: "off" }, { mode: "taa" }]) { await conn.call("set_upscaler", u); await step(4, {}); }
  s = await stats();
  check(s.layersDrawn >= 4 && !s.gpuFailed && s.layersHalf === true, "リサイズと段の切り替えの後も描いている（半解像度の合成も）");
  await conn.call("delete_entity", { entity: a });
  await step(6, {});
  s = await stats();
  check(s.fx?.length === 1, "削除したエンティティの時計が消える");
  await conn.call("play"); await step(20, {});
  // Lua の fx:spawn（1 回再生と当たり）
  const lua = async (code) => { const { token } = await conn.call("guard_token", { method: "eval_lua" }); const r = await conn.call("eval_lua", { code, confirm_token: token }); return String(r.result ?? r.value ?? JSON.stringify(r)); };
  await lua("HITS = {}; fx:spawn{ asset='fx/once.uvfx', x=0, y=0.5, z=1, scale=2, onEvent=function(h) HITS[#HITS+1] = h.name .. ',' .. h.z end }");
  await step(3, {});
  s = await stats();
  check(s.fx?.length === 2 && s.layersActive >= 1, `fx:spawn: 時計 ${s.fx?.length}、見えるレイヤー ${s.layersActive}`);
  await sleep(1500); await step(2, {});
  s = await stats();
  const hits = await lua("return #HITS .. ':' .. tostring(HITS[1])");
  check(s.fx?.length === 1 && /1:hit,1/.test(hits), `fx:spawn: 終わったら消え、当たりは 1 回（時計 ${s.fx?.length}、${hits}）`);
  await conn.call("stop"); await step(6, {});
  s = await stats();
  check(s.fx?.length === 1, "Play / Stop の後も 1 つ");
  for (let k = 0; k < 3; k++) { await open(); await place("mix"); await step(3, {}); }
  await open(); await step(6, {});
  s = await stats();
  check(s.fx === undefined && s.instances === 0, "シーンの開き直しで全部消える");
  void b;

  // 光の有無: キーの無い場面は照らさない。新しく置いたものは照らす
  const lit = [];
  for (const lights of [undefined, true]) {
    const base = JSON.parse(fs.readFileSync(path.join(project, "assets/scenes/night_stage.json"), "utf8"));
    fs.writeFileSync(path.join(project, "assets/scenes/lit.json"), JSON.stringify({ ...base, entities: [...base.entities, { name: "Fire", vfx: { asset: "engine/vfx2/presets/p_campfire.uvfx", seed: 1, lights }, transform: { position: [0, 0, 0], rotation: [0, 0, 0], scale: [1, 1, 1] } }] }));
    await open(); await conn.call("open_scene", { path: "scenes/lit.json" }, 300_000); await step(4);
    await conn.call("vfx_seek", { name: "Fire", t: 2 }); await step(3);
    lit.push(await shot());
  }
  check(!lit[0].equals(lit[1]), "焚き火: lights の有無で絵が違う");

  const list = await conn.call("vfx_list", {});
  const by = (x) => list.presets.find((p) => p.name === x);
  check(by("p_campfire")?.lights?.length === 1 && by("p_core_shock_ring")?.hits?.[0]?.t === 0.05 && by("once")?.hits?.length === 1, `vfx_list: ${list.presets.length} 個（エンジン同梱とプロジェクト）`);
  check(list.shaders.ShockRing?.some((l) => l.includes("p0")), "vfx_list: シェーダーの params の意味が入る");
  check(list.presets.filter((p) => p.error && p.name !== "bad").length === 0, `vfx_list: 読めない .uvfx が無い ${JSON.stringify(list.presets.filter((p) => p.error).map((p) => p.name))}`);
  console.log(`vfx_list の大きさ: ${JSON.stringify(list).length} 文字`);
  const one = await conn.call("vfx_list", { name: "p_core_shock_ring" });
  check(one.presets.length === 1 && one.presets[0].layers[0].params.p0?.length === 4, "vfx_list: name を渡すと params の値まで返る");
} catch (e) { failures++; console.log(`EXCEPTION ${e.stack ?? e}`); }
finally {
  try { conn?.close(); } catch { /* 切断済み */ }
  eng?.kill();
}
if (debug && eng?.dir) {
  const f = path.join(eng.dir, "dx12_engine.log");
  const log = fs.existsSync(f) ? fs.readFileSync(f, "utf8") : "";
  const lines = log.split(/\r?\n/).filter((l) => /\[D3D12 id=\d+\]/.test(l));
  const bad = lines.filter((l) => /error|corruption|critical/i.test(l));
  console.log(`--- D3D12 デバッグレイヤー: ${lines.length} 件（ERROR ${bad.length}）`);
  [...new Set(lines.map((l) => l.slice(l.indexOf("[D3D12"), 260)))].slice(0, 12).forEach((l) => console.log("  " + l));
  if (log.includes("D3D12 Debug Layer enabled")) check(bad.length === 0, "D3D12 デバッグレイヤーの ERROR / CORRUPTION が 0 件");
  else console.log("未確認: この PC ではデバッグレイヤーが有効にならない（Windows の「グラフィックス ツール」が要る）");
}
fs.rmSync(tmp, { recursive: true, force: true, maxRetries: 20, retryDelay: 250 });   // 止めた直後はまだ掴まれている
console.log(`vfx_layers_e2e: ${checks} checks, ${failures} failures`);
process.exit(failures ? 1 : 0);
