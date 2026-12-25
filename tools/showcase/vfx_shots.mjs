// 撮影の表（JSON）どおりに、エフェクトの静止画・連番・GPU 時間を 1 回の起動でまとめて撮る。vfx_preset_sheet.mjs の、場面・カメラ・壁を選べる版。
//   node tools/showcase/vfx_shots.mjs <表.json> <出力先>
//   表: { "size": [1920,1080], "cases": [ { "name", "fx": "<.uvfx のパス>", "scene": "night|day", "camera": [x,y,z], "target": [x,y,z], "pos": [x,y,z],
//          "times": [秒...] か "range": [始まり, 終わり, fps], "wall": z（光線を受ける壁を z に立てる）, "gpu": true（DLSS Quality で GPU 時間も測る）, "repeat": true（2 回撮って一致を見る）, "screen": true,
//          "seed": 種（省くと 1）, "props": [[名前, [x,y,z], [幅,高さ,奥行き], [r,g,b], [回転 度]], ...]（銃身などの箱を置く）,
//          "rot": [x,y,z] 度（yaw の代わり。壁に当てるとき）, "more": [[位置, 回転, 種], ...]（同じエフェクトを同時に並べる）,
//          "lamp": [[x,y,z], [r,g,b], 強さ, 届く距離]（光る箱の街灯を 1 つ立てる）,
//          "dummy": [x, z]（背丈 1.8 m の目印を立てる）, "play": 秒（Play で 1/60 秒ずつ進めて撮る。timeScale が効く。"hits": [[ゲームの秒, 奥へ m/秒], ...] で目印がはじかれ、位置を stats.json に書く） } ] }
//   出力: <名前>.t<秒>.png（times）/ <名前>/00000.png…（range）と stats.json。headless（窓・カーソル・音なし）。
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { connect, findDefaultExe, launchEngine, sleep, REPO_ROOT } from "../bench/lib/engine.mjs";
import { waitEngineIdle } from "../bench/wait_engine_idle.mjs";

const [jobFile, outDir] = process.argv.slice(2).map((p) => path.resolve(p));
const job = JSON.parse(fs.readFileSync(jobFile, "utf8"));
const read = (...p) => JSON.parse(fs.readFileSync(path.join(REPO_ROOT, ...p), "utf8"));
const night = read("tools/showcase/fx_stage/assets/scenes/night_stage.json"), day = read("tools/showcase/vfx_gallery/base_day.json");
const box = (name, p, s, color, rot = [0, 0, 0]) => ({ name, primitive: "box", color, material: { metallic: 0, roughness: 0.8 }, transform: { position: p, rotation: rot, scale: s } });
const sceneOf = (c) => {
  const ents = structuredClone(night.entities).filter((e) => c.scene !== "day" || !["Moon"].includes(e.name));
  if (c.scene === "day") {
    ents.push(...day.entities.filter((e) => e.directionalLight));
    ents.find((e) => e.name === "Floor").color = [0.42, 0.40, 0.37];
    ents.find((e) => e.name === "Floor").material.roughness = 0.75;
  }
  if (c.wall) ents.push(box("Wall", [0, 2, c.wall + 0.25], [7, 4, 0.5], [0.32, 0.31, 0.3]), box("CrateA", [-2.3, 0.45, c.wall * 0.55], [0.9, 0.9, 0.9], [0.3, 0.24, 0.18], [0, 25, 0]), box("CrateB", [-1.9, 0.3, c.wall * 0.8], [0.6, 0.6, 0.6], [0.26, 0.22, 0.17], [0, -15, 0]));
  for (const [n, p, sz, col, rot] of c.props ?? []) ents.push(box(n, p, sz, col, rot));
  if (c.lamp) {
    const [p, col, k, r] = c.lamp, e = box("Lamp", p, [0.22, 0.12, 0.22], [0.1, 0.1, 0.1]);
    e.material = { ...e.material, emissive: col, emissiveIntensity: 9 };
    ents.push(e, box("LampPole", [p[0], p[1] / 2 + 0.03, p[2] + 0.17], [0.07, p[1], 0.07], [0.12, 0.12, 0.13]), { name: "LampLight", pointLight: { color: col, intensity: k, range: r }, transform: { position: [p[0], p[1] - 0.15, p[2]], rotation: [0, 0, 0], scale: [1, 1, 1] } });
  }
  if (c.dummy) {
    const [x, z] = c.dummy, col = [0.46, 0.44, 0.42], parts = [["Legs", 0.42, [0.30, 0.84, 0.20]], ["Body", 1.14, [0.46, 0.60, 0.24]], ["Head", 1.66, [0.20, 0.28, 0.22]]];
    for (const [n, y, s] of parts) ents.push({ ...box(`Dummy${n}`, [x, y, z], s, col), ...(c.play ? { luaScript: { scriptPath: "components/ShotDummy.lua", enabled: true } } : {}) });
  }
  if (c.play) {
    const cam = ents.find((e) => e.camera), d = c.target.map((v, k) => v - c.camera[k]);
    cam.transform = { position: c.camera, rotation: [-Math.atan2(d[1], Math.hypot(d[0], d[2])) * 180 / Math.PI, Math.atan2(d[0], d[2]) * 180 / Math.PI, 0], scale: [1, 1, 1] };
  }
  ents.push({ name: "Effect", vfx: { asset: `fx/${c.name}.uvfx`, seed: c.seed ?? 1, lights: true, ...(c.screen ? { screen: true } : {}) }, transform: { position: c.pos ?? [0, 1.1, 0], rotation: c.rot ?? [0, c.yaw ?? 0, 0], scale: [1, 1, 1] } });
  for (const [k, [pos, rot, seed]] of (c.more ?? []).entries()) ents.push({ name: `Effect${k + 2}`, vfx: { asset: `fx/${c.name}.uvfx`, seed: seed ?? k + 2, lights: true }, transform: { position: pos, rotation: rot ?? c.rot ?? [0, c.yaw ?? 0, 0], scale: [1, 1, 1] } });
  const { entities, ...set } = c.scene === "day" ? day : night;
  return { ...set, entities: ents };
};

if (!(await waitEngineIdle())) { console.error("ほかのエンジンが動き続けている"); process.exit(3); }
fs.mkdirSync(outDir, { recursive: true });
const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "fx-shots-"));
let eng = null, conn = null, code = 0; const stats = {};
try {
  const project = path.join(tmp, "project");
  fs.cpSync(path.join(REPO_ROOT, "tools/showcase/fx_stage"), project, { recursive: true });
  fs.mkdirSync(path.join(project, "scripts"), { recursive: true });
  fs.cpSync(path.join(REPO_ROOT, "assets/engine/vfx"), path.join(project, "assets/engine/vfx"), { recursive: true });
  fs.mkdirSync(path.join(project, "assets/fx"), { recursive: true });
  const hits = job.cases.find((c) => c.play && c.hits)?.hits ?? [];
  fs.mkdirSync(path.join(project, "assets/components"), { recursive: true });
  fs.writeFileSync(path.join(project, "assets/components/ShotDummy.lua"), `local hits = { ${hits.map(([t, v]) => `{ ${t}, ${v} }`).join(", ")} }
function OnStart(self) self.t, self.v, self.k = 0, 0, 1 end
function OnUpdate(self, dt)
  self.t = self.t + dt
  while hits[self.k] and self.t >= hits[self.k][1] do self.v = hits[self.k][2]; self.k = self.k + 1 end
  local p = self.transform.position
  self.transform.position = Vec3.new(p.x, p.y, p.z + self.v * dt)
  self.v = self.v * math.exp(-5 * dt)
end
`);
  for (const c of job.cases) {
    fs.copyFileSync(path.isAbsolute(c.fx) ? c.fx : path.join(REPO_ROOT, c.fx), path.join(project, "assets/fx", `${c.name}.uvfx`));
    fs.writeFileSync(path.join(project, "assets/scenes", `${c.name}.json`), JSON.stringify(sceneOf(c)));
  }
  eng = await launchEngine({ exe: findDefaultExe(), project, name: "fx-shots" });
  for (let i = 0; i < 240 && !conn; i++) { try { conn = await connect(eng.port); await conn.call("ping"); } catch { conn = null; await sleep(500); } }
  if (!conn) throw new Error("エンジンへ繋がらない");
  const step = (frames, extra = {}) => conn.call("step_frames", { frames, ...extra }, 300_000);
  for (const c of job.cases) {
    const size = c.size ?? job.size ?? [1920, 1080], t0 = Date.now();
    await conn.call("set_view_size", { width: size[0], height: size[1] });
    const open = async () => {
      for (let i = 0; ; i++) {
        try { await conn.call("open_scene", { path: `scenes/${c.name}.json` }, 300_000); break; }
        catch (e) { if (i > 118 || !/in progress|ModeConflict|MODE|loading/i.test(e.message)) throw e; await sleep(500); }
      }
      await conn.call("set_editor_camera", { position: c.camera, target: c.target });
      await step(c.scene === "day" ? 60 : 6, { deterministic: true });
      const st = await conn.call("vfx_stats");
      if (st.lastError?.includes(`fx/${c.name}.uvfx`) || st.gpuFailed) throw new Error(`${c.name}: ${st.lastError}`);
    };
    const shot = async (t, f, settle) => {
      await conn.call("vfx_seek", { t }); await step(2, { deterministic: true });
      await conn.call("screenshot_final", { path: f, deterministic: true, gizmos: false, settleFrames: settle, width: size[0], height: size[1] }, 300_000);
    };
    await open();
    const rows = [];
    for (const t of c.times ?? []) {
      const f = path.join(outDir, `${c.name}.t${t.toFixed(3)}.png`); await shot(t, f, 12); rows.push({ t, f });
    }
    if (c.range) {
      const [a, b, fps] = c.range, dir = path.join(outDir, c.name); fs.mkdirSync(dir, { recursive: true });
      for (let i = 0; a + i / fps <= b + 1e-6; i++) await shot(a + i / fps, path.join(dir, `${String(i).padStart(5, "0")}.png`), c.settle ?? 6);
    }
    if (c.play) {
      const dir = path.join(outDir, c.name), pos = []; fs.mkdirSync(dir, { recursive: true });
      await conn.call("play", {}, 60_000);
      for (let i = 0; i < c.play * 60; i++) {
        await conn.call("vfx_seek", { t: i / 60 });   // 撮っている間もエフェクトの時計は進むので、毎コマ合わせ直す
        await step(1, { deterministic: true, dt: 1 / 60, hold: true });
        const e = await conn.call("get_entity", { name: "DummyBody" }); pos.push(JSON.stringify(e).match(/"position":\s*(\{[^}]*\}|\[[^\]]*\])/)?.[1] ?? null);
        await conn.call("vfx_seek", { t: i / 60 });
        await conn.call("screenshot_final", { path: path.join(dir, `${String(i).padStart(5, "0")}.png`), deterministic: true, gizmos: false, settleFrames: 6, width: size[0], height: size[1] }, 300_000);
      }
      await conn.call("stop", {}, 60_000); rows.push({ t: 0, play: pos });
    }
    if (c.repeat) { await open(); for (const r of rows) { const g = `${r.f}.2.png`; await shot(r.t, g, 12); r.same = fs.readFileSync(r.f).equals(fs.readFileSync(g)); if (r.same) fs.rmSync(g); else code = 1; } }
    if (c.gpu) {
      await conn.call("set_upscaler", { mode: "dlss", quality: "quality" }); await conn.call("set_view_size", { width: 1920, height: 1080 });
      for (const r of rows) { await conn.call("vfx_seek", { t: r.t }); await step(40); const p = await conn.call("perf_stats", { window: 24 }); r.ms = p.gpuPassMs?.vfxDraw ?? null; r.total = p.gpuPassMs?.total ?? null; r.passes = p.gpuPassMs; }
    }
    stats[c.name] = rows.map(({ f, ...r }) => r);
    console.log(`${c.name}: ${((Date.now() - t0) / 1000).toFixed(1)} 秒 ` + rows.map((r) => `${r.t}${r.ms != null ? `=${r.ms.toFixed(2)}ms` : ""}${r.same === undefined ? "" : r.same ? " 一致" : " ★不一致"}`).join(" "));
  }
} catch (e) { console.error(`[vfx_shots] ${e.message}`); code = 2; }
finally {
  fs.writeFileSync(path.join(outDir, "stats.json"), JSON.stringify(stats, null, 1));
  try { conn?.close(); } catch { /* 切断済み */ }
  eng?.kill(); fs.rmSync(tmp, { recursive: true, force: true });
}
process.exit(code);
