// 自動保存が残ったまま開いたとき、確認画面が見えて「復元する」「破棄する」が効くかの実機チェック。
//   node tools/bench/autosave_dialog_e2e.mjs [--exe <DX12Engine.exe のあるフォルダ>] [--shots <出力フォルダ>]
// 窓・カーソル・音は使わない（--background + MCP の仮想入力）。--ui-motion で、人が普通に起動したときと同じく UI の動きを使う
// （背景起動の既定は動きが即時なので、開く動きの途中で透明のまま止まる不具合が出ない）。
// ★MCP が繋がっていると自動保存は聞かずに捨てられる。確認が出たことをログで見てから、初めて接続する。
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { spawnSync } from "node:child_process";
import { connect, findFreePort, sleep, REPO_ROOT } from "./lib/engine.mjs";

const args = process.argv.slice(2);
const argOf = (k, d) => { const i = args.indexOf(k); return i >= 0 ? args[i + 1] : d; };
const buildDir = path.resolve(argOf("--exe", path.join(REPO_ROOT, "build", "release")));
const shotsDir = path.resolve(argOf("--shots", path.join(os.tmpdir(), "autosave-dialog-shots")));
fs.mkdirSync(shotsDir, { recursive: true });

let failures = 0;
const check = (cond, msg) => { if (!cond) failures++; console.log(`${cond ? "ok  " : "FAIL"} ${msg}`); };
const script = path.join(REPO_ROOT, "tools", "engine_instance.ps1");
const q = (s) => `'${String(s).replace(/'/g, "''")}'`;
const pwsh = (cmd) => spawnSync("pwsh", ["-NoProfile", "-Command", cmd], { encoding: "utf8" });

const tr = (p) => ({ position: p, rotation: [0, 0, 0], scale: [1, 1, 1] });
const scene = (extra) => JSON.stringify({ entities: [
  { name: "Sun", directionalLight: { direction: [-0.4, -1, -0.3], color: [1, 1, 1], intensity: 3 }, transform: tr([0, 5, 0]) },
  { name: "Ground", primitive: "plane", primitiveSize: 20, color: [0.4, 0.4, 0.42], transform: tr([0, 0, 0]) },
  { name: "Cam", transform: tr([0, 2, -6]), camera: { fovDegrees: 55, nearClip: 0.1, farClip: 100, isActive: true } },
  ...extra,
] }, null, 2);

function makeProject() {
  const project = fs.mkdtempSync(path.join(os.tmpdir(), "autosave-dlg-"));
  const scenes = path.join(project, "assets", "scenes");
  const slot = path.join(scenes, ".autosave");
  fs.mkdirSync(slot, { recursive: true });
  fs.mkdirSync(path.join(project, "scripts"), { recursive: true });
  fs.writeFileSync(path.join(project, "AutosaveDlg.dx12proj"), JSON.stringify({
    assetsDir: "assets", defaultScene: "scenes/main.json", lastOpenedScene: "scenes/main.json", name: "AutosaveDlg", scriptsDir: "scripts", version: "0.1.0" }, null, 2));
  const main = path.join(scenes, "main.json");
  fs.writeFileSync(main, scene([]));
  const old = new Date(Date.now() - 3600_000);
  fs.utimesSync(main, old, old);   // 自動保存の方が新しい
  fs.writeFileSync(path.join(slot, "scene.json"), scene([{ name: "FromAutosave", primitive: "box", color: [0.9, 0.5, 0.2], transform: tr([0, 1, 0]) }]));
  fs.writeFileSync(path.join(slot, "meta.json"), JSON.stringify({ originPath: main.replace(/\\/g, "/"), engineVersion: "0.0.0", aiSession: false, savedAtUnix: Math.floor(Date.now() / 1000) }, null, 2));
  return { project, slot };
}

async function session(choice) {
  const name = `autosave-dlg-${choice}`;
  const { project, slot } = makeProject();
  const instDir = path.join(process.env.LOCALAPPDATA ?? "", "UnoEngine", "agent-instances", name);
  const log = path.join(instDir, "dx12_engine.log");
  const stop = () => pwsh(`& ${q(script)} -Name ${q(name)} -Stop`);
  let c = null;
  try {
    stop();
    for (const f of [log, path.join(instDir, "data", "imgui.ini"), path.join(instDir, "data", "editor_state.json")]) fs.rmSync(f, { force: true });
    const port = await findFreePort();
    const extra = ["--ui-motion", "--no-dred", "--size", "1920x1080", "--dpi-scale", "1.0"];
    const r = pwsh(`& ${q(script)} -Name ${q(name)} -Port ${port} -Project ${q(project)} -Mode background -IdleExitMin 10 -BuildDir ${q(buildDir)} -ExtraArgs @(${extra.map(q).join(",")})`);
    if (r.status !== 0) throw new Error(`engine_instance.ps1 が失敗: ${(r.stderr || r.stdout).trim()}`);
    const readLog = () => { try { return fs.readFileSync(log, "utf8"); } catch { return ""; } };
    const t0 = Date.now();
    while (!readLog().includes("復旧するか確認します") && Date.now() - t0 < 120_000) await sleep(500);
    check(readLog().includes("復旧するか確認します"), `[${choice}] 自動保存が見つかり、確認を求めた（ログ）`);
    await sleep(3000);

    c = await connect(port);
    const call = async (m, p = {}) => { const x = await c.call(m, p); return x && typeof x.result === "object" && x.result !== null ? x.result : x; };
    const modal = async (label) => ((await call("imgui_find", { label, contains: true })).windows || []).find((w) => w.name.includes(label));
    const names = async () => JSON.stringify(await call("list_entities", {}));

    const st = JSON.stringify(await call("editor_state", {}));
    check(st.includes("autosave_recovery"), `[${choice}] エンジンは確認待ちの状態`);
    const p = path.join(shotsDir, `autosave-${choice}.png`);
    await call("imgui_screenshot", { path: p, hideCursor: true });
    console.log(`shot ${p}`);
    const w = await modal("AutosaveRecovery");
    check(!!(w && w.visible), `[${choice}] 確認画面が見えている: ${w ? JSON.stringify({ visible: w.visible, rect: w.rect }) : "窓が無い"}`);
    if (!w || !w.visible) return;

    // ボタンは窓の下端の行。左から「復元する」「破棄する」（各 140px、余白は左右 26・上下 22）
    const [x, y, ww, h] = Array.isArray(w.rect) ? w.rect : [w.rect.x, w.rect.y, w.rect.w ?? w.rect.width, w.rect.h ?? w.rect.height];
    check(x >= 0 && y >= 0 && x + ww <= 1920 && y + h <= 1080, `[${choice}] 確認画面が窓の中にある`);
    await call("imgui_pointer", { action: "click", x: x + 26 + 70 + (choice === "discard" ? 148 : 0), y: y + h - 22 - 14 });
    await sleep(4000);
    const w2 = await modal("AutosaveRecovery");
    check(!(w2 && w2.visible), `[${choice}] 押すと確認画面が閉じる`);
    check(!JSON.stringify(await call("editor_state", {})).includes('"autosave_recovery"'), `[${choice}] 確認待ちが解けた`);
    const has = (await names()).includes("FromAutosave");
    if (choice === "restore") check(has, "[restore] 自動保存の中身（FromAutosave）が開いた");
    else {
      check(!has, "[discard] 本体のシーンのまま");
      check(!fs.existsSync(path.join(slot, "scene.json")), "[discard] 自動保存が消えた");
      // 起動直後ではない、別の確認画面も同じ部品（ui::BeginModal）で見えること
      await call("editor_command_run", { id: "file.new" });
      await sleep(1500);
      const n = await modal("NewScenePopup");
      check(!!(n && n.visible), "[discard] 起動後に開いた「新規シーン」の画面も見えている");
    }
  } catch (e) {
    failures++;
    console.log(`EXCEPTION (${choice})`, e?.stack ?? e);
  } finally {
    c?.close();
    stop();
    fs.rmSync(project, { recursive: true, force: true, maxRetries: 10, retryDelay: 300 });
  }
}

for (const choice of ["restore", "discard"]) await session(choice);
console.log(failures ? `FAILED (${failures})` : "PASSED");
process.exit(failures ? 1 : 0);
