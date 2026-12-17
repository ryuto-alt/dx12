// 狭いパネルでの重なりの実機チェック（v3.8.3）。窓・カーソル・音は使わない（--background + MCP 仮想入力）。
//   node tools/bench/viewport_narrow_e2e.mjs [--exe <build フォルダ>] [--shots <出力フォルダ>] [--size 2400x1350] [--warm 5000]
// 撮る絵（シーンビューとアセットブラウザ・コンソール・ヒエラルキーの幅を変える）:
//   w1600 : 中央のパネル幅 約 1600（左のドックを少し狭める）
//   w900  : 約 900（左右のスプリッタを内側へ）
//   w450  : 約 450（縦長。上下に大きな帯）
//   w450-console : 450 のままコンソールのタブ
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { launchInstance, connect, sleep, REPO_ROOT } from "./lib/engine.mjs";

const args = process.argv.slice(2);
const argOf = (k, d) => { const i = args.indexOf(k); return i >= 0 ? args[i + 1] : d; };
const buildDir = argOf("--exe", path.join(REPO_ROOT, "build", "release"));
const shotsDir = path.resolve(argOf("--shots", path.join(os.tmpdir(), "vpnarrow-shots")));
const size = argOf("--size", "2400x1350");
const warmMs = Number(argOf("--warm", "5000"));
fs.mkdirSync(shotsDir, { recursive: true });

let failures = 0;
const check = (cond, msg) => { if (!cond) { failures++; console.log(`FAIL ${msg}`); } else console.log(`ok   ${msg}`); };

const project = fs.mkdtempSync(path.join(os.tmpdir(), "vpnarrow-proj-"));
fs.mkdirSync(path.join(project, "assets", "scenes"), { recursive: true });
fs.mkdirSync(path.join(project, "scripts"), { recursive: true });
fs.writeFileSync(path.join(project, "VpNarrow.dx12proj"), JSON.stringify({
  assetsDir: "assets", defaultScene: "scenes/main.json", lastOpenedScene: "", name: "VpNarrow", scriptsDir: "scripts", version: "0.1.0",
}, null, 2));
const tr = (p, s = [1, 1, 1]) => ({ position: p, rotation: [0, 0, 0], scale: s });
const spheres = [];
for (let i = 0; i < 5; i++) spheres.push({ name: `S${i}`, primitive: "sphere", color: [0.8, 0.25 + 0.1 * i, 0.35], transform: tr([-2 + i, 0.5, 0]) });
fs.writeFileSync(path.join(project, "assets", "scenes", "main.json"), JSON.stringify({
  skybox: { iblIntensity: 1, skyboxIntensity: 1, drawSkybox: true },
  entities: [
    { name: "Sun", directionalLight: { direction: [-0.4, -1, -0.3], color: [1, 1, 1], intensity: 3 }, transform: tr([0, 5, 0]) },
    { name: "Ground", primitive: "plane", primitiveSize: 20, color: [0.4, 0.4, 0.42], transform: tr([0, 0, 0]) },
    ...spheres,
    { name: "Cam", transform: tr([0, 2, -6]), camera: { fovDegrees: 55, nearClip: 0.1, farClip: 100, isActive: true } },
  ],
}, null, 2));

const inst = await launchInstance({ name: "vpnarrow", project, buildDir, mode: "background", extraArgs: ["--scene", "scenes/main.json", "--no-dred", "--size", size, "--ui-v2"] });
const c = await connect(inst.port);
const raw = c.call.bind(c);
c.call = async (m, p, t) => { const r = await raw(m, p, t); return r && typeof r.result === "object" && r.result !== null ? r.result : r; };

const shot = async (n) => {
  const p = path.join(shotsDir, `${n}.png`);
  await c.call("step_frames", { frames: 6, deterministic: true }, 60000);
  await c.call("imgui_screenshot", { path: p, hideCursor: true });
  check(fs.existsSync(p) && fs.statSync(p).size > 20000, `スクショ ${n}.png`);
};
const drag = async (x, y, toX, toY) => { await c.call("imgui_pointer", { action: "drag", x, y, toX, toY, steps: 30 }); await sleep(500); };

try {
  await c.call("ping", {});
  { const { token } = await c.call("guard_token", { method: "eval_lua" }); await c.call("eval_lua", { code: "audio:setMasterVolume(0)", confirm_token: token }); }
  await sleep(warmMs);
  await c.call("imgui_virtual_input", { enable: true });
  // 既定の境: ヒエラルキー | 3D は x≈433、3D | インスペクターは x≈1926（2400x1350 基準）
  await drag(433, 500, 330, 500);   // 中央を左へ広げる → 約 1600
  await shot("w1600");
  await drag(330, 500, 433, 500);
  await drag(433, 500, 800, 500);   // 約 900（右は 1926 のまま → 左を寄せて 1126、さらに右を寄せる）
  await drag(1926, 500, 1700, 500);
  await shot("w900");
  await drag(800, 500, 1050, 500);  // 約 450 の縦長
  await drag(1700, 500, 1500, 500);
  await shot("w450");
  // コンソールのタブ（下部ドック。座標は 450 幅の状態の 05 コンソール）
  const r = await c.call("imgui_find", { label: "コンソール" });
  const tab = (r.items || r.matches || r.results || [])[0];
  if (tab && tab.rect) {
    const cx = tab.rect.x + tab.rect.w / 2, cy = tab.rect.y + tab.rect.h / 2;
    await c.call("imgui_pointer", { action: "click", x: cx, y: cy });
    await sleep(500);
    await shot("w450-console");
  } else console.log("コンソールのタブが見つからない（スキップ）");
} catch (e) {
  failures++;
  console.log("エラー:", e && e.stack || e);
} finally {
  c.close();
  inst.kill();
}
console.log(failures === 0 ? "ALL OK" : `${failures} FAILURES`);
process.exit(failures === 0 ? 0 : 1);
