// プレイ記録パネル（D3）の実機チェック。
//   node tools/bench/playlog_panel_e2e.mjs [--exe <DX12Engine.exe のフォルダ>] [--port N] [--shots <出力フォルダ>] [--dpi 1.5] [--keep]
//
// 使い捨てのプロジェクトで --background のエディタを起動し、MCP の仮想入力だけで操作する（窓・カーソル・音は使わない）:
//   A. fixture（tests/data/playlog/panel_fixture/playlogs）を .uno/playlogs へ置いて「プレイ記録」窓を開き、スクショ
//   B. Play → play.bookmark（F8 と同じ口）→ メモ入力ポップアップ → Enter → Stop → しおりとスクショが出る / パネルに載る
//   C. 既存の右クリックメニュー（インスペクターの「既定値へリセット」など）が仮想右クリックで開くかの確認（D5 の「ウォッチに追加」の切り分け用）
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { spawn } from "node:child_process";
import { connect, sleep, portOpen, REPO_ROOT } from "./lib/engine.mjs";

const args = process.argv.slice(2);
const argOf = (k, d) => { const i = args.indexOf(k); return i >= 0 ? args[i + 1] : d; };
const buildDir = argOf("--exe", path.join(REPO_ROOT, "build", "release"));
const port = Number(argOf("--port", "8947"));
const dpi = argOf("--dpi", "");
const shotsDir = path.resolve(argOf("--shots", path.join(os.tmpdir(), "playlog-panel-shots")));
const keep = args.includes("--keep");
fs.mkdirSync(shotsDir, { recursive: true });

let failures = 0, checks = 0;
const check = (cond, msg) => { checks++; if (!cond) { failures++; console.log(`FAIL ${msg}`); } else console.log(`ok   ${msg}`); };

const project = fs.mkdtempSync(path.join(os.tmpdir(), "playlog-panel-proj-"));
fs.mkdirSync(path.join(project, "assets", "scenes"), { recursive: true });
fs.mkdirSync(path.join(project, "assets", "components"), { recursive: true });
fs.writeFileSync(path.join(project, "PanelE2E.dx12proj"), JSON.stringify({
  assetsDir: "assets", defaultScene: "scenes/main.json", lastOpenedScene: "", name: "PanelE2E", scriptsDir: "scripts", version: "0.1.0",
}, null, 2));
const tr = (p) => ({ position: p, rotation: [0, 0, 0], scale: [1, 1, 1] });
fs.writeFileSync(path.join(project, "assets", "scenes", "main.json"), JSON.stringify({
  skybox: { iblIntensity: 1, skyboxIntensity: 1, drawSkybox: true },
  entities: [
    { name: "Sun", directionalLight: { direction: [-0.4, -1, -0.3], color: [1, 1, 1], intensity: 3 }, transform: tr([0, 5, 0]) },
    { name: "Cam", transform: tr([0, 2, -6]), camera: { fovDegrees: 55, nearClip: 0.1, farClip: 100, isActive: true } },
    { name: "Floor", primitive: "plane", primitiveSize: 20, color: [0.4, 0.4, 0.42], transform: tr([0, 0, 0]) },
    { name: "Player", primitive: "box", color: [0.8, 0.2, 0.2], transform: tr([0, 1, 0]), luaScript: { scriptPath: "components/Boom.lua", enabled: true } },
  ],
}, null, 2));
fs.writeFileSync(path.join(project, "assets", "components", "Boom.lua"), `
function OnStart(self) self.n = 0 end
function OnUpdate(self, dt)
  self.n = self.n + 1
  if self.n == 40 then local x = nil; x.boom = 1 end
end
`);
// fixture のセッションを置く（A 用）。
const fixture = path.join(REPO_ROOT, "tests", "data", "playlog", "panel_fixture", "playlogs");
fs.cpSync(fixture, path.join(project, ".uno", "playlogs"), { recursive: true });

const dataDir = fs.mkdtempSync(path.join(os.tmpdir(), "playlog-panel-data-"));
if (await portOpen(port)) { console.log(`ポート ${port} は使用中。--port で空きを指定`); process.exit(2); }
const proc = spawn(path.join(buildDir, "DX12Engine.exe"),
  ["--background", "--mcp-port", String(port), "--idle-exit", "30", "--project", project, "--scene", "scenes/main.json", "--size", "1600x900", "--no-dred",
   ...(dpi ? ["--dpi-scale", dpi] : [])],
  { cwd: buildDir, env: { ...process.env, DX12E_DATA_DIR: dataDir }, stdio: "ignore", windowsHide: true });
for (let i = 0; i < 360; i++) { if (await portOpen(port)) break; await sleep(500); }
let c;
const readJson = (p) => { try { return JSON.parse(fs.readFileSync(p, "utf8")); } catch { return null; } };
const shot = async (name) => {
  const p = path.join(shotsDir, name + (dpi ? `_dpi${dpi}` : "") + ".png");
  await c.call("imgui_screenshot", { path: p });
  console.log("shot:", p);
  return p;
};
const find = async (label, contains = true) => { try { return await c.call("imgui_find", { label, contains }); } catch { return null; } };
const click = async (x, y) => c.call("imgui_pointer", { action: "click", x, y });
try {
  c = await connect(port);
  const raw = c.call.bind(c);
  c.call = async (m, p, t) => { const r = await raw(m, p, t); return r && typeof r.result === "object" && r.result !== null ? r.result : r; };
  await c.call("ping", {});
  { const { token } = await c.call("guard_token", { method: "eval_lua" }); await c.call("eval_lua", { code: "audio:setMasterVolume(0)", confirm_token: token }); }

  // ---- A. fixture
  await c.call("editor_command_run", { id: "window.playLog" });
  await sleep(1500);
  await shot("d3_fixture_open");
  const win = await find("プレイ記録");
  check(!!win, "プレイ記録の窓が開く: " + JSON.stringify(win)?.slice(0, 160));
  await sleep(500);
  await shot("d3_fixture_open2");

  // ---- B. 実物: Play → play.bookmark → ポップアップ → Enter → Stop
  await c.call("play", {});
  await sleep(2500);
  const cur = await c.call("playlog_current", {});
  check(cur.recording === true, `Play で記録が始まる（${cur.sessionId}）`);
  await shot("d3_playing_toolbar");
  await c.call("editor_command_run", { id: "play.bookmark" });
  await sleep(700);
  await shot("d3_note_popup");
  const pop = await find("しおり");
  check(!!pop, "メモ入力ポップアップが出る");
  await c.call("imgui_key", { text: "e2e のメモ" });
  await sleep(300);
  await c.call("imgui_key", { key: "Enter" });
  await sleep(2500);
  const mid = await c.call("playlog_current", {});
  await c.call("stop", {});
  await sleep(2500);
  const dir = cur.dir;
  const meta = readJson(path.join(dir, "meta.json"));
  check(meta && meta.counts && meta.counts.bookmarks >= 1, "しおりが 1 件以上: " + JSON.stringify(meta?.counts));
  const evs = fs.existsSync(path.join(dir, "events.ndjson")) ? fs.readFileSync(path.join(dir, "events.ndjson"), "utf8").split("\n").filter(Boolean).map((l) => JSON.parse(l)) : [];
  const bm = evs.find((e) => e.k === "bookmark");
  check(!!bm && bm.d && bm.d.note === "e2e のメモ", "しおりのメモが入る: " + JSON.stringify(bm?.d));
  check(fs.existsSync(path.join(dir, "snapshots", "b1.json")), "snapshots/b1.json");
  const shotsOk = fs.existsSync(path.join(dir, "shots")) && fs.readdirSync(path.join(dir, "shots")).some((f) => f.includes("bookmark"));
  check(shotsOk, "しおりのスクショが出る");
  await sleep(1500);
  await shot("d3_after_stop");   // 新しいセッションが一覧に載る

  // 新しいセッションを選んでしおりの行をクリック（左の一覧の先頭）
  const row = await find("playlog.session." + path.basename(dir), false);
  const ri = row && row.items && row.items[0];
  check(!!ri, "新しいセッションの行が見つかる");
  if (ri) { await click(ri.center.x, ri.center.y); await sleep(1500); }
  const tl = await find("playlog.timeline", false);
  const ti = tl && tl.items && tl.items[0];
  if (ti) { await click(ti.rect.x + ti.rect.w * 0.5, ti.rect.y + ti.rect.h * 0.9); await sleep(800); }   // しおり/イベントのマーカー付近を選ぶ
  await shot("d3_real_session");

  // ---- C. 右クリックメニュー（既存）
  await c.call("editor_select", { names: ["Player"] }).catch(() => {});
  await sleep(800);
  await shot("d3_inspector");
  const reset = await find("Position");
  console.log("find Position:", JSON.stringify(reset)?.slice(0, 200));
  const pi = reset && reset.items && reset.items[0];
  console.log("Position items:", reset && reset.counts ? JSON.stringify(reset.counts) : "none");
  if (pi) {
    await c.call("imgui_pointer", { action: "click", x: pi.center.x, y: pi.center.y, button: "right" });
    await sleep(500);
    await shot("d3_rightclick");
    const menu = await find("既定値へリセット") ?? await find("リセット");
    console.log("右クリックメニュー:", menu ? "開いた" : "開かない");
    check(true, "右クリックの確認結果を出力: " + (menu ? "開いた" : "開かない"));
  }
} catch (e) {
  failures++;
  console.log("EXCEPTION", e && e.stack ? e.stack : e);
} finally {
  try { proc.kill(); } catch { /* 既に終了 */ }
  if (!keep) {
    for (const d of [project, dataDir]) { try { fs.rmSync(d, { recursive: true, force: true }); } catch { /* 使用中 */ } }
  }
}
console.log(`\n${checks - failures}/${checks} ok`);
process.exit(failures ? 1 : 0);
