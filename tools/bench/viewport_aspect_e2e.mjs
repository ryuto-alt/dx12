// シーンビューの画面比（16:9 固定・余りは帯）の実機チェック。窓・カーソル・音は使わない（--background + MCP）。
//   node tools/bench/viewport_aspect_e2e.mjs [--exe <DX12Engine.exe のあるフォルダ>] [--shots <出力フォルダ>] [--size 2400x1350] [--warm 5000]
// 撮る絵（どれも使い捨てのプロジェクト）:
//   default : 既定の配置（16:9）
//   wide    : 下部ドックを最大化して横長のパネルにした状態（左右に帯）
//   tall    : 左右のドックを広げて縦長のパネルにした状態（上下に帯）
//   v1-wide : 旧い見た目（--ui-v1）で横長（帯の色が v1 のトークンか）
// 3D の矩形（MCP の get_viewport 相当が無いので、ping の viewport ではなく画像から帯の色と矩形の比を測る）は目視 + 画像の走査で確かめる。
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { launchInstance, connect, sleep, REPO_ROOT } from "./lib/engine.mjs";

const args = process.argv.slice(2);
const argOf = (k, d) => { const i = args.indexOf(k); return i >= 0 ? args[i + 1] : d; };
const buildDir = argOf("--exe", path.join(REPO_ROOT, "build", "release"));
const shotsDir = path.resolve(argOf("--shots", path.join(os.tmpdir(), "vpaspect-shots")));
const size = argOf("--size", "2400x1350");
const warmMs = Number(argOf("--warm", "5000"));
fs.mkdirSync(shotsDir, { recursive: true });

let failures = 0;
const check = (cond, msg) => { if (!cond) { failures++; console.log(`FAIL ${msg}`); } else console.log(`ok   ${msg}`); };

const project = fs.mkdtempSync(path.join(os.tmpdir(), "vpaspect-proj-"));
fs.mkdirSync(path.join(project, "assets", "scenes"), { recursive: true });
fs.mkdirSync(path.join(project, "scripts"), { recursive: true });
fs.writeFileSync(path.join(project, "VpAspect.dx12proj"), JSON.stringify({
  assetsDir: "assets", defaultScene: "scenes/main.json", lastOpenedScene: "", name: "VpAspect", scriptsDir: "scripts", version: "0.1.0",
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

async function session(mode, extra, body) {
  const inst = await launchInstance({ name: `vpaspect-${mode}`, project, buildDir, mode: "background", extraArgs: ["--scene", "scenes/main.json", "--no-dred", ...(extra.includes("--game") ? [] : ["--size", size]), ...extra] });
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

const shot = async (c, n) => {
  const p = path.join(shotsDir, `${n}.png`);
  await c.call("step_frames", { frames: 6, deterministic: true }, 60000);
  await c.call("imgui_screenshot", { path: p, hideCursor: true });
  check(fs.existsSync(p) && fs.statSync(p).size > 20000, `スクショ ${n}.png`);
};

const winRect = async (c, label) => {
  const r = await c.call("imgui_find", { label });
  const w = (r.windows || []).find((x) => x.visible !== false && (x.title || x.name || "").includes(label));
  return w ? w.rect : null;
};

try {
  await session("v2", ["--ui-v2"], async (c) => {
    await c.call("imgui_virtual_input", { enable: true });
    await shot(c, "default");
    // 横長: 3D とアセットブラウザの間の横のスプリッタを上へ引く（既定の配置の座標。2400x1350 のスクショ基準）
    await c.call("imgui_pointer", { action: "drag", x: 1180, y: 855, toX: 1180, toY: 520, steps: 30 });
    await sleep(500);
    await shot(c, "wide");
    await c.call("imgui_pointer", { action: "drag", x: 1180, y: 520, toX: 1180, toY: 855, steps: 30 });
    await sleep(500);
    // 縦長: 左右のスプリッタを内側へ寄せる（ヒエラルキー | 3D の境 x≈433、3D | インスペクターの境 x≈1926）
    await c.call("imgui_pointer", { action: "drag", x: 433, y: 500, toX: 1050, toY: 500, steps: 30 });
    await sleep(500);
    await c.call("imgui_pointer", { action: "drag", x: 1926, y: 500, toX: 1500, toY: 500, steps: 30 });
    await sleep(500);
    await shot(c, "tall");
  });
  await session("v1", ["--ui-v1"], async (c) => {
    await c.call("imgui_virtual_input", { enable: true });
    await c.call("imgui_pointer", { action: "drag", x: 1180, y: 855, toX: 1180, toY: 520, steps: 30 });
    await sleep(500);
    await shot(c, "v1-wide");
  });
  // ビルドしたゲーム相当（--game）: 窓を 16:9 でない大きさ（1800x700）にしても、絵は 16:9 のまま帯が出る
  await session("game", ["--game", "--bg-size", "1800x700"], async (c) => {
    // ゲームモードにエディタ UI は無いので screenshot_final（ImGui の前のバックバッファ。帯と 16:9 の絵が写る）で撮る
    await sleep(2000);
    const p = path.join(shotsDir, "game-wide-window.png");
    await c.call("screenshot_final", { path: p });
    check(fs.existsSync(p) && fs.statSync(p).size > 5000, "スクショ game-wide-window.png");
  });
} catch (e) {
  failures++;
  console.log("エラー:", e && e.stack || e);
}
console.log(failures === 0 ? "ALL OK" : `${failures} FAILURES`);
process.exit(failures === 0 ? 0 : 1);
