// UI v2 R3（ノードグラフ・マテリアルグラフ・アセット・設定・パレット・メニュー・モーダル・トースト）の実機チェック。
// 窓・カーソル・音は使わない（--background + MCP の仮想入力）。
//   node tools/bench/ui_v2_r3_e2e.mjs [--exe <DX12Engine.exe のあるフォルダ>] [--shots <出力フォルダ>] [--size 2400x1350] [--only a,b]
// 撮る面: nodegraph / matgraph / assets / settings / palette / menu / toast / modal。どれも --ui-v2。使い捨てのプロジェクト。
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { launchInstance, connect, sleep, REPO_ROOT } from "./lib/engine.mjs";

const args = process.argv.slice(2);
const argOf = (k, d) => { const i = args.indexOf(k); return i >= 0 ? args[i + 1] : d; };
const buildDir = argOf("--exe", path.join(REPO_ROOT, "build", "release"));
const shotsDir = path.resolve(argOf("--shots", path.join(os.tmpdir(), "uiv2-r3-shots")));
const size = argOf("--size", "2400x1350");
const only = argOf("--only", "").split(",").filter(Boolean);
const want = (n) => only.length === 0 || only.includes(n);
fs.mkdirSync(shotsDir, { recursive: true });

let failures = 0;
const check = (cond, msg) => { if (!cond) { failures++; console.log(`FAIL ${msg}`); } else console.log(`ok   ${msg}`); };

const project = fs.mkdtempSync(path.join(os.tmpdir(), "uiv2r3-proj-"));
fs.mkdirSync(path.join(project, "assets", "scenes"), { recursive: true });
fs.mkdirSync(path.join(project, "assets", "textures"), { recursive: true });
fs.mkdirSync(path.join(project, "scripts"), { recursive: true });
fs.writeFileSync(path.join(project, "UiV2R3.dx12proj"), JSON.stringify({
  assetsDir: "assets", defaultScene: "scenes/main.json", lastOpenedScene: "", name: "UiV2R3", scriptsDir: "scripts", version: "0.1.0",
}, null, 2));
fs.writeFileSync(path.join(project, "scripts", "Demo.lua"), "-- demo\n");
const tr = (p, s = [1, 1, 1]) => ({ position: p, rotation: [0, 0, 0], scale: s });
fs.writeFileSync(path.join(project, "assets", "scenes", "main.json"), JSON.stringify({
  skybox: { iblIntensity: 1, skyboxIntensity: 1, drawSkybox: true },
  entities: [
    { name: "Sun", directionalLight: { direction: [-0.4, -1, -0.3], color: [1, 1, 1], intensity: 3 }, transform: tr([0, 5, 0]) },
    { name: "Ground", primitive: "plane", primitiveSize: 20, color: [0.4, 0.4, 0.42], transform: tr([0, 0, 0]) },
    { name: "Cam", transform: tr([0, 2, -6]), camera: { fovDegrees: 55, nearClip: 0.1, farClip: 100, isActive: true } },
    { name: "WatchBox", primitive: "box", color: [0.55, 0.62, 0.8], transform: tr([0, 4, 0]) },
  ],
}, null, 2));

let inst = null;
const shot = async (c, n) => {
  const p = path.join(shotsDir, `${n}.png`);
  await c.call("imgui_screenshot", { path: p, hideCursor: true });
  check(fs.existsSync(p) && fs.statSync(p).size > 20000, `スクショ ${n}.png（${fs.existsSync(p) ? fs.statSync(p).size : 0} bytes）`);
};
const noImguiErrors = async (c, n) => {
  const r = await c.call("get_log", { lines: 4000 });
  const lines = Array.isArray(r) ? r : (r.lines || r.log || []);
  const bad = lines.map((l) => (typeof l === "string" ? l : JSON.stringify(l))).filter((l) => l.includes("ImGui エラー"));
  check(bad.length === 0, `ImGui エラーなし（${n}）${bad.length ? " : " + bad[0].slice(0, 300) : ""}`);
};
const cmd = (c, id) => c.call("editor_command_run", { id }).catch((e) => { console.log(`${id}: ${e.message}`); return null; });
const click = async (c, label) => {
  const f = await c.call("imgui_find", { label, contains: true }).catch(() => null);
  const hit = f && (f.items || f.matches || f.results || [])[0];
  const ctr = hit && (hit.center || (hit.rect ? [(hit.rect[0] + hit.rect[2]) / 2, (hit.rect[1] + hit.rect[3]) / 2] : null));
  if (!ctr) { console.log(`find 失敗: ${label} ${JSON.stringify(f).slice(0, 200)}`); return false; }
  const [x, y] = Array.isArray(ctr) ? ctr : [ctr.x, ctr.y];
  await c.call("imgui_pointer", { action: "click", x, y });
  return true;
};

try {
  inst = await launchInstance({ name: "uiv2-r3", project, buildDir, mode: "background", extraArgs: ["--scene", "scenes/main.json", "--no-dred", "--size", size, "--ui-v2"] });
  const c = await connect(inst.port);
  const raw = c.call.bind(c);
  c.call = async (m, p, t) => { const r = await raw(m, p, t); return r && typeof r.result === "object" && r.result !== null ? r.result : r; };
  await c.call("ping", {});
  { const { token } = await c.call("guard_token", { method: "eval_lua" }); await c.call("eval_lua", { code: "audio:setMasterVolume(0)", confirm_token: token }); }
  await c.call("imgui_virtual_input", { enable: true }).catch(() => {});
  await sleep(5000);

  if (want("nodegraph")) {
    await cmd(c, "window.nodeGraphSandbox");
    await sleep(2500);
    await shot(c, "nodegraph");
    await cmd(c, "window.nodeGraphSandbox");
    await sleep(500);
  }
  if (want("matgraph")) {
    await cmd(c, "window.materialGraph");
    await sleep(1500);
    await cmd(c, "matgraph.sample");
    await sleep(2500);
    await shot(c, "matgraph");
    await cmd(c, "window.materialGraph");
    await sleep(500);
  }
  if (want("settings")) {
    await cmd(c, "window.engineSettings");
    await sleep(2000);
    await shot(c, "settings");
    await cmd(c, "window.engineSettings");
    await sleep(500);
  }
  if (want("assets")) {
    await cmd(c, "window.assetBrowser");
    await sleep(2500);
    await shot(c, "assets");
  }
  if (want("palette")) {
    await cmd(c, "palette.commands");
    await sleep(800);
    await c.call("imgui_key", { text: "再生" }).catch(() => {});
    await sleep(800);
    await shot(c, "palette");
    await c.call("imgui_key", { key: "Esc" }).catch(() => {});
    await sleep(600);
  }
  if (want("menu")) {
    if (await click(c, "編集")) {
      await sleep(800);
      await shot(c, "menu");
      await c.call("imgui_key", { key: "Esc" }).catch(() => {});
      await sleep(400);
    }
  }
  if (want("toast")) {
    await cmd(c, "file.save");
    await sleep(700);
    await shot(c, "toast");
  }
  if (want("modal")) {
    await cmd(c, "file.new");
    await sleep(1200);
    await shot(c, "modal");
    await c.call("imgui_key", { key: "Esc" }).catch(() => {});
  }
  await noImguiErrors(c, "all");
  c.close();
} catch (e) {
  failures++;
  console.log("EXCEPTION", e && e.stack ? e.stack : e);
} finally {
  try { inst && inst.kill(); } catch { /* 済 */ }
  try { fs.rmSync(project, { recursive: true, force: true }); } catch { /* 使用中 */ }
}
console.log(failures ? `FAILED (${failures})` : "PASSED");
process.exit(failures ? 1 : 0);
