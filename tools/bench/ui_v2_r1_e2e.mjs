// UI v2 R1（エディタの外枠を A+ に）の実機チェック。窓・カーソル・音は使わない（--background + MCP）。
//   node tools/bench/ui_v2_r1_e2e.mjs [--exe <DX12Engine.exe のあるフォルダ>] [--shots <出力フォルダ>] [--size 2400x1350] [--warm 5000]
// 3 枚を撮る（どれも --ui-v2 の起動。使い捨てのプロジェクト）:
//   edit  : 編集中（WatchBox を選択）
//   play  : Play 中（0.5x）
//   dense : 詰め密度（--ui-v2-dense）の編集中
// 終わったらインスタンスとプロジェクトを消す。撮った画像は --shots に残る（報告の後に呼び出し側が消す）。
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { launchInstance, connect, sleep, REPO_ROOT } from "./lib/engine.mjs";

const args = process.argv.slice(2);
const argOf = (k, d) => { const i = args.indexOf(k); return i >= 0 ? args[i + 1] : d; };
const buildDir = argOf("--exe", path.join(REPO_ROOT, "build", "release"));
const shotsDir = path.resolve(argOf("--shots", path.join(os.tmpdir(), "uiv2-r1-shots")));
const size = argOf("--size", "2400x1350");
const warmMs = Number(argOf("--warm", "5000"));
const only = argOf("--only", "");
fs.mkdirSync(shotsDir, { recursive: true });

let failures = 0;
const check = (cond, msg) => { if (!cond) { failures++; console.log(`FAIL ${msg}`); } else console.log(`ok   ${msg}`); };

const project = fs.mkdtempSync(path.join(os.tmpdir(), "uiv2r1-proj-"));
fs.mkdirSync(path.join(project, "assets", "scenes"), { recursive: true });
fs.mkdirSync(path.join(project, "scripts"), { recursive: true });
fs.writeFileSync(path.join(project, "UiV2R1.dx12proj"), JSON.stringify({
  assetsDir: "assets", defaultScene: "scenes/main.json", lastOpenedScene: "", name: "UiV2R1", scriptsDir: "scripts", version: "0.1.0",
}, null, 2));
const tr = (p, s = [1, 1, 1]) => ({ position: p, rotation: [0, 0, 0], scale: s });
const spheres = [];
for (let i = 0; i < 5; i++) spheres.push({ name: `S_m0_r${i}`, primitive: "sphere", color: [0.8, 0.25, 0.35], transform: tr([-2 + i, 0.5, 0]) });
fs.writeFileSync(path.join(project, "assets", "scenes", "main.json"), JSON.stringify({
  skybox: { iblIntensity: 1, skyboxIntensity: 1, drawSkybox: true },
  entities: [
    { name: "Sun", directionalLight: { direction: [-0.4, -1, -0.3], color: [1, 1, 1], intensity: 3 }, transform: tr([0, 5, 0]) },
    { name: "Ground", primitive: "plane", primitiveSize: 20, color: [0.4, 0.4, 0.42], transform: tr([0, 0, 0]) },
    ...spheres,
    { name: "Cam", transform: tr([0, 2, -6]), camera: { fovDegrees: 55, nearClip: 0.1, farClip: 100, isActive: true } },
    { name: "WatchBox", primitive: "box", color: [0.55, 0.62, 0.8], transform: tr([0, 4, 0]) },
  ],
}, null, 2));

const instances = [];

async function session(mode, extra, body) {
  const name = `uiv2r1-${mode}`;
  const inst = await launchInstance({ name, project, buildDir, mode: "background", extraArgs: ["--scene", "scenes/main.json", "--no-dred", "--size", size, ...extra] });
  instances.push({ name, inst });
  const c = await connect(inst.port);
  const raw = c.call.bind(c);
  c.call = async (m, p, t) => { const r = await raw(m, p, t); return r && typeof r.result === "object" && r.result !== null ? r.result : r; };
  try {
    await c.call("ping", {});
    { const { token } = await c.call("guard_token", { method: "eval_lua" }); await c.call("eval_lua", { code: "audio:setMasterVolume(0)", confirm_token: token }); }
    await sleep(warmMs);
    await body(c);
  } finally {
    c.close();
    inst.kill();
  }
}

// --probe: 3D が黒いときの切り分け。render_health の診断と、ImGui 抜きの最終画面（screenshot_final）も撮る。
const probe = args.includes("--probe");
const probeShots = async (c, n) => {
  if (!probe) return;
  try {
    const d = await c.call("diagnose", { only: "render_health,gamma" });
    console.log("diagnose:", JSON.stringify(d).slice(0, 1500));
  } catch (e) { console.log("diagnose:", e.message); }
  try {
    await c.call("step_frames", { frames: 3 }, 60000);
    const p2 = path.join(shotsDir, `${n}-step.png`);
    await c.call("imgui_screenshot", { path: p2, hideCursor: true });
  } catch (e) { console.log("step_frames:", e.message); }
  try {
    const p = path.join(shotsDir, `${n}-final.png`);
    await c.call("screenshot_final", { path: p });
    console.log("final:", p, fs.existsSync(p) ? fs.statSync(p).size : 0);
  } catch (e) { console.log("screenshot_final:", e.message); }
};

const shot = async (c, n) => {
  const p = path.join(shotsDir, `${n}.png`);
  await c.call("imgui_screenshot", { path: p, hideCursor: true });
  check(fs.existsSync(p) && fs.statSync(p).size > 20000, `スクショ ${n}.png（${fs.existsSync(p) ? fs.statSync(p).size : 0} bytes）`);
  await probeShots(c, n);
  await noImguiErrors(c, n);
};

// ImGui の使い方の誤り（ImGuiManager の ErrorCallback がログへ「ImGui エラー: …」と 1 種類 1 回残す）が 1 件も無いこと。
const noImguiErrors = async (c, n) => {
  const r = await c.call("get_log", { lines: 4000 });
  const lines = Array.isArray(r) ? r : (r.lines || r.log || []);
  const bad = lines.map((l) => (typeof l === "string" ? l : JSON.stringify(l))).filter((l) => l.includes("ImGui エラー"));
  check(bad.length === 0, `ImGui エラーなし（${n}）${bad.length ? " : " + bad[0].slice(0, 300) : ""}`);
};

try {
  if (!only || only === "edit" || only === "play") {
    await session("v2", ["--ui-v2"], async (c) => {
      await c.call("editor_select", { names: ["WatchBox"] }).catch((e) => console.log("editor_select:", e.message));
      await sleep(1500);
      if (!only || only === "edit") await shot(c, "edit");
      if (!only || only === "play") {
        await c.call("play", {});
        await sleep(2500);
        await shot(c, "play");
        await c.call("editor_command_run", { id: "play.stop" }).catch(() => {});
      }
    });
  }
  if (!only || only === "dense") {
    await session("dense", ["--ui-v2-dense"], async (c) => {
      await c.call("editor_select", { names: ["WatchBox"] }).catch(() => {});
      await sleep(1500);
      await shot(c, "dense");
      await c.call("play", {});
      await sleep(2500);
      await shot(c, "dense-play");
      await c.call("editor_command_run", { id: "play.stop" }).catch(() => {});
      await sleep(800);
      await c.call("editor_command_run", { id: "view.toggle2D" }).catch((e) => console.log("toggle2D:", e.message));
      await sleep(1500);
      await shot(c, "dense-2d");
    });
  }
  if (!only || only === "off") {
    await session("off", ["--ui-v1"], async (c) => {
      await sleep(1000);
      await shot(c, "off-edit");
      await c.call("play", {});
      await sleep(2500);
      await shot(c, "off-play");
      await c.call("editor_command_run", { id: "play.stop" }).catch(() => {});
    });
  }
} catch (e) {
  failures++;
  console.log("EXCEPTION", e && e.stack ? e.stack : e);
} finally {
  for (const { inst } of instances) { try { inst.kill(); } catch { /* 済 */ } }
  try { fs.rmSync(project, { recursive: true, force: true }); } catch { /* 使用中 */ }
}
console.log(failures ? `FAILED (${failures})` : "PASSED");
process.exit(failures ? 1 : 0);
