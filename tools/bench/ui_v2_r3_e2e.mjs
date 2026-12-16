// UI v2 R3（ノードグラフ・マテリアルグラフ・アセット・設定・パレット・メニュー・モーダル・トースト）の実機チェック。
// 窓・カーソル・音は使わない（--background + MCP の仮想入力）。面ごとに別のインスタンス（窓が重ならないように）。
//   node tools/bench/ui_v2_r3_e2e.mjs [--exe <DX12Engine.exe のあるフォルダ>] [--shots <出力フォルダ>] [--size 2400x1350] [--only a,b] [--off]
// 撮る面: nodegraph / matgraph / assets / settings / palette / menu / toast / modal（--ui-v2）。--off は v2 OFF で同じ面のうち 3 枚（変わらないことの目視用）。
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import zlib from "node:zlib";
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
fs.mkdirSync(path.join(project, "scripts"), { recursive: true });
fs.writeFileSync(path.join(project, "UiV2R3.dx12proj"), JSON.stringify({
  assetsDir: "assets", defaultScene: "scenes/main.json", lastOpenedScene: "", name: "UiV2R3", scriptsDir: "scripts", version: "0.1.0",
}, null, 2));
fs.writeFileSync(path.join(project, "scripts", "Demo.lua"), "-- demo\n");
// アセットブラウザに実物を並べる（画像はサムネ、他は大アイコン）。
{
  const crc = (() => { const t = []; for (let n = 0; n < 256; n++) { let c = n; for (let k = 0; k < 8; k++) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1; t[n] = c >>> 0; } return (b) => { let c = 0xffffffff; for (const x of b) c = t[(c ^ x) & 255] ^ (c >>> 8); return (c ^ 0xffffffff) >>> 0; }; })();
  const chunk = (type, data) => { const len = Buffer.alloc(4); len.writeUInt32BE(data.length); const td = Buffer.concat([Buffer.from(type), data]); const cr = Buffer.alloc(4); cr.writeUInt32BE(crc(td)); return Buffer.concat([len, td, cr]); };
  const png = (w, h, f) => { const raw = Buffer.alloc((w * 3 + 1) * h); for (let y = 0; y < h; y++) for (let x = 0; x < w; x++) { const [r, g, b] = f(x, y); const o = y * (w * 3 + 1) + 1 + x * 3; raw[o] = r; raw[o + 1] = g; raw[o + 2] = b; } const ih = Buffer.alloc(13); ih.writeUInt32BE(w, 0); ih.writeUInt32BE(h, 4); ih[8] = 8; ih[9] = 2; return Buffer.concat([Buffer.from([137, 80, 78, 71, 13, 10, 26, 10]), chunk("IHDR", ih), chunk("IDAT", zlib.deflateSync(raw)), chunk("IEND", Buffer.alloc(0))]); };
  const tex = path.join(project, "assets"); fs.mkdirSync(path.join(tex, "textures"), { recursive: true });
  fs.writeFileSync(path.join(tex, "brick_albedo.png"), png(128, 128, (x, y) => [150 + ((x >> 4) + (y >> 3)) % 2 * 40, 70, 55]));
  fs.writeFileSync(path.join(tex, "grass_albedo.png"), png(128, 128, (x, y) => [60, 120 + ((x * y) >> 6) % 50, 55]));
  fs.writeFileSync(path.join(tex, "sky_gradient.png"), png(128, 128, (x, y) => [60 + y, 100 + y, 200]));
  for (const n of ["Player.lua", "Enemy.lua", "Door.lua"]) fs.writeFileSync(path.join(project, "assets", n), "-- script\n");
  fs.writeFileSync(path.join(project, "assets", "hero.fbx"), "x".repeat(2048));
  fs.writeFileSync(path.join(project, "assets", "steel.mat"), "{}");
  fs.writeFileSync(path.join(project, "assets", "bgm_town.wav"), "x".repeat(4096));
  fs.writeFileSync(path.join(project, "assets", "ui.prefab"), "{}");
  fs.mkdirSync(path.join(project, "assets", "models"), { recursive: true });
}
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

async function session(name, extra, body) {
  const inst = await launchInstance({ name: `uiv2-r3-${name}`, project, buildDir, mode: "background", extraArgs: ["--scene", "scenes/main.json", "--no-dred", "--size", size, ...extra] });
  try {
    const c = await connect(inst.port);
    const raw = c.call.bind(c);
    c.call = async (m, p, t) => { const r = await raw(m, p, t); return r && typeof r.result === "object" && r.result !== null ? r.result : r; };
    await c.call("ping", {});
    { const { token } = await c.call("guard_token", { method: "eval_lua" }); await c.call("eval_lua", { code: "audio:setMasterVolume(0)", confirm_token: token }); }
    await c.call("imgui_virtual_input", { enable: true }).catch(() => {});
    await sleep(4500);
    await body(c);
    await noImguiErrors(c, name);
    c.close();
  } catch (e) {
    failures++;
    console.log(`EXCEPTION (${name})`, e && e.stack ? e.stack : e);
  } finally {
    try { inst.kill(); } catch { /* 済 */ }
  }
}

const v2 = ["--ui-v2"];
try {
  if (want("nodegraph")) await session("nodegraph", v2, async (c) => { await cmd(c, "window.nodeGraphSandbox"); await sleep(2500); await shot(c, "nodegraph"); });
  if (want("matgraph")) await session("matgraph", v2, async (c) => { await cmd(c, "window.materialGraph"); await sleep(1500); await cmd(c, "matgraph.sample"); await sleep(2500); await shot(c, "matgraph"); });
  if (want("settings")) await session("settings", v2, async (c) => { await cmd(c, "window.engineSettings"); await sleep(2000); await shot(c, "settings"); });
  if (want("settings")) await session("settings-project", v2, async (c) => {
    await cmd(c, "window.engineSettings"); await sleep(1500);
    await c.call("imgui_pointer", { action: "click", x: 400, y: 75 }); await sleep(1500);
    await shot(c, "settings-project");
  });
  if (want("profiler")) await session("profiler", v2, async (c) => { await cmd(c, "window.profiler"); await sleep(3500); await shot(c, "profiler"); });
  if (want("assets")) await session("assets", v2, async (c) => {
    await sleep(1500);
    await c.call("imgui_pointer", { action: "click", x: 587, y: 886 }); await sleep(1200); await shot(c, "assets-grid");
    await c.call("imgui_pointer", { action: "click", x: 1750, y: 929 }); await sleep(1000); await shot(c, "assets-list");
  });
  if (want("palette")) await session("palette", v2, async (c) => {
    await cmd(c, "palette.commands"); await sleep(800);
    await c.call("imgui_key", { text: "再生" }).catch(() => {}); await sleep(800);
    await shot(c, "palette");
  });
  if (want("menu")) await session("menu", v2, async (c) => {
    if (await click(c, "編集")) { await sleep(800); await shot(c, "menu"); }
  });
  if (want("toast")) await session("toast", v2, async (c) => {
    await c.call("editor_notify", { message: "MCP bridge に接続しました", level: "info", seconds: 30 });
    await c.call("editor_notify", { message: "シーンを保存しました（scenes/main.json）", level: "success", seconds: 30 });
    await c.call("editor_notify", { message: "ライトが上限に近づいています。合計 968 / 1024 灯", level: "warn", seconds: 30 });
    await c.call("editor_notify", { message: "components/DbgTest.lua:6: attempt to perform arithmetic on a nil value", level: "error", seconds: 30 });
    await sleep(900);
    await shot(c, "toast");
  });
  if (want("modal")) await session("modal", v2, async (c) => { await cmd(c, "file.new"); await sleep(1200); await shot(c, "modal"); });
  if (args.includes("--off")) {
    await session("off-nodegraph", ["--ui-v1"], async (c) => { await cmd(c, "window.nodeGraphSandbox"); await sleep(2500); await shot(c, "off-nodegraph"); });
  }
} catch (e) {
  failures++;
  console.log("EXCEPTION", e && e.stack ? e.stack : e);
} finally {
  try { fs.rmSync(project, { recursive: true, force: true }); } catch { /* 使用中 */ }
}
console.log(failures ? `FAILED (${failures})` : "PASSED");
process.exit(failures ? 1 : 0);
