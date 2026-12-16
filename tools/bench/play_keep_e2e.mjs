// Play 中の変更を残す（E1）と 参照元 / 未使用アセット（E2）の実機チェック。
//   node tools/bench/play_keep_e2e.mjs [--exe <DX12Engine.exe のフォルダ>] [--port N] [--shots <出力フォルダ>] [--dpi 1.5] [--keep]
//
// 使い捨てのプロジェクトで --background のエディタを起動し、MCP の仮想入力だけで操作する（窓・カーソル・音は使わない）:
//   A. Lamp を選ぶ → Play → Inspector で Intensity を書き換える → Stop → 「Play 中の変更を残しますか」→ 残す → Ctrl+Z で戻る
//   B. MCP play_changes / stop の playChanges（MCP の Stop はモーダルを出さず候補を残す）
//   C. アセットブラウザ右クリック相当（OpenAssetRefs は MCP に無いので find_asset_users）と 未使用アセットの窓（window.unusedAssets）
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { spawn } from "node:child_process";
import { connect, sleep, portOpen, REPO_ROOT } from "./lib/engine.mjs";

const args = process.argv.slice(2);
const argOf = (k, d) => { const i = args.indexOf(k); return i >= 0 ? args[i + 1] : d; };
const buildDir = argOf("--exe", path.join(REPO_ROOT, "build", "release"));
const port = Number(argOf("--port", "8957"));
const dpi = argOf("--dpi", "");
const shotsDir = path.resolve(argOf("--shots", path.join(os.tmpdir(), "play-keep-shots")));
const keep = args.includes("--keep");
fs.mkdirSync(shotsDir, { recursive: true });

let failures = 0, checks = 0;
const check = (cond, msg) => { checks++; if (!cond) { failures++; console.log(`FAIL ${msg}`); } else console.log(`ok   ${msg}`); };

const project = fs.mkdtempSync(path.join(os.tmpdir(), "play-keep-proj-"));
for (const d of ["scenes", "models", "textures", "sounds"]) fs.mkdirSync(path.join(project, "assets", d), { recursive: true });
fs.writeFileSync(path.join(project, "PlayKeepE2E.dx12proj"), JSON.stringify({
  assetsDir: "assets", defaultScene: "scenes/main.json", lastOpenedScene: "", name: "PlayKeepE2E", scriptsDir: "scripts", version: "0.1.0",
}, null, 2));
const tr = (p) => ({ position: p, rotation: [0, 0, 0], scale: [1, 1, 1] });
fs.writeFileSync(path.join(project, "assets", "scenes", "main.json"), JSON.stringify({
  skybox: { iblIntensity: 1, skyboxIntensity: 1, drawSkybox: true },
  entities: [
    { name: "Sun", directionalLight: { direction: [-0.4, -1, -0.3], color: [1, 1, 1], intensity: 3 }, transform: tr([0, 5, 0]) },
    { name: "Cam", transform: tr([0, 2, -6]), camera: { fovDegrees: 55, nearClip: 0.1, farClip: 100, isActive: true } },
    { name: "Floor", primitive: "plane", primitiveSize: 20, color: [0.4, 0.4, 0.42], transform: tr([0, 0, 0]) },
    { name: "Lamp", transform: tr([0, 2, 0]), pointLight: { color: [1, 0.9, 0.7], intensity: 2, range: 8 } },
    { name: "Radio", transform: tr([2, 0.5, 0]), audioSource: { clipPath: "sounds/radio.wav" } },
  ],
}, null, 2));
// 参照されるアセットと、未使用のアセット（ダミーの中身。読み込みはしない）
fs.writeFileSync(path.join(project, "assets", "sounds", "radio.wav"), Buffer.alloc(64, 1));
fs.writeFileSync(path.join(project, "assets", "textures", "orphan.png"), Buffer.alloc(4096, 2));
fs.writeFileSync(path.join(project, "assets", "models", "unused.glb"), Buffer.alloc(9000, 3));

const dataDir = fs.mkdtempSync(path.join(os.tmpdir(), "play-keep-data-"));
if (await portOpen(port)) { console.log(`ポート ${port} は使用中。--port で空きを指定`); process.exit(2); }
const proc = spawn(path.join(buildDir, "DX12Engine.exe"),
  ["--background", "--mcp-port", String(port), "--idle-exit", "30", "--project", project, "--scene", "scenes/main.json", "--size", "1600x900", "--no-dred",
   ...(dpi ? ["--dpi-scale", dpi] : [])],
  { cwd: buildDir, env: { ...process.env, DX12E_DATA_DIR: dataDir }, stdio: "ignore", windowsHide: true });
for (let i = 0; i < 360; i++) { if (await portOpen(port)) break; await sleep(500); }
let c;
const shot = async (name) => {
  const p = path.join(shotsDir, name + (dpi ? `_dpi${dpi}` : "") + ".png");
  await c.call("imgui_screenshot", { path: p });
  console.log("shot:", p);
  return p;
};
const find = async (label, contains = true) => { try { return await c.call("imgui_find", { label, contains }); } catch { return null; } };
const click = async (x, y, button) => c.call("imgui_pointer", { action: "click", x, y, ...(button ? { button } : {}) });
const firstItem = (r) => (r && r.items && r.items[0]) || null;
const findKey = (o, k, d = 0) => { if (!o || typeof o !== "object" || d > 6) return undefined; if (k in o && typeof o[k] === "number") return o[k]; for (const v of Object.values(o)) { const r = findKey(v, k, d + 1); if (r !== undefined) return r; } return undefined; };
const lampIntensity = async () => findKey(await c.call("get_entity", { name: "Lamp" }), "intensity");
try {
  c = await connect(port);
  const raw = c.call.bind(c);
  c.call = async (m, p, t) => { const r = await raw(m, p, t); return r && typeof r.result === "object" && r.result !== null ? r.result : r; };
  await c.call("ping", {});
  { const { token } = await c.call("guard_token", { method: "eval_lua" }); await c.call("eval_lua", { code: "audio:setMasterVolume(0)", confirm_token: token }); }

  // ---- E2: MCP
  const users = await c.call("find_asset_users", { path: "sounds/radio.wav" });
  check(Array.isArray(users.users) && users.users.length === 1 && users.users[0].entities?.[0]?.name === "Radio", "find_asset_users: " + JSON.stringify(users).slice(0, 200));
  const unused = await c.call("list_unused_assets", {});
  const names = (unused.assets || []).map((a) => a.path);
  check(names.includes("textures/orphan.png") && names.includes("models/unused.glb") && !names.includes("sounds/radio.wav"), "list_unused_assets: " + names.join(","));
  await c.call("editor_command_run", { id: "window.unusedAssets" }).catch((e) => console.log("window.unusedAssets:", e.message));
  await sleep(1500);
  await shot("e2_unused_assets");
  // 窓の ✕ で閉じる（コマンドは開くだけ）。右上の ✕ は窓の矩形から求める
  const uw = await find("未使用アセット");
  const uwin = uw && uw.windows && uw.windows.find((w) => w.title && w.title.includes("未使用アセット"));
  if (uwin) { await click(uwin.rect.x + uwin.rect.w - 22, uwin.rect.y + 14); await sleep(500); }

  // 参照元の窓: アセットブラウザで sounds を開き、radio.wav を右クリック →「参照元を表示」
  //   座標は 2400x1350（100%）の画面での位置を、クライアントの幅で拡縮して使う（タイルの名前つき要素が無いため）。--dpi 指定のときは飛ばす
  if (!dpi) {
    const cw = (await find("アセットブラウザ"))?.client?.width ?? 2400;
    const k = cw / 2400;
    await c.call("imgui_pointer", { action: "double_click", x: 938 * k, y: 1035 * k });   // フォルダ sounds
    await sleep(900);
    await click(828 * k, 1035 * k, "right");                                               // radio.wav（左隣は「..」）
    await sleep(600);
    await shot("e2_asset_menu");
    const m = firstItem(await find("assetbrowser.showRefs", false));
    check(!!m, "アセットの右クリックに「参照元を表示」が出る");
    if (m) { await click(m.center.x, m.center.y); await sleep(1200); }
    await shot("e2_refs_window");
    {   // 切り分け用: 窓が「参照なし」と出たときに、MCP 側の答えとディスクのシーンを並べる
      const again = await c.call("find_asset_users", { path: "sounds/radio.wav" });
      console.log("find_asset_users(after):", JSON.stringify(again.users)?.slice(0, 160));
      const sceneText = fs.readFileSync(path.join(project, "assets", "scenes", "main.json"), "utf8");
      console.log("scene has radio.wav:", sceneText.includes("radio.wav"), "len", sceneText.length);
    }
    const rw = await find("参照元");
    check(!!(rw && rw.windows && rw.windows.some((w) => w.title && w.title.includes("参照元"))), "参照元の窓が開く");
    // エンティティ名の行を押す → 同じシーンなのでそのまま Radio が選ばれる
    const row = firstItem(await find("assetrefs.entity.Radio", false));
    check(!!row, "参照元の窓にエンティティ Radio の行がある");
    if (row) { await click(row.center.x, row.center.y); await sleep(1000); }
    await shot("e2_refs_selected");
    const sel = await c.call("get_selection", {}).catch(() => null);
    console.log("selection:", JSON.stringify(sel)?.slice(0, 200));
  }

  // ---- E1: 人の編集（Inspector）→ Stop → モーダル → 残す → Undo
  await c.call("editor_select", { names: ["Lamp"] });
  await sleep(1000);
  await c.call("play", {});
  await sleep(2500);
  const inten = await find("明るさ");
  const it = firstItem(inten);
  check(!!it, "Inspector に 明るさ（Intensity）の行がある: " + JSON.stringify(inten?.counts));
  if (it)
  {
    await c.call("imgui_pointer", { action: "double_click", x: it.center.x, y: it.center.y });
    await sleep(300);
    await c.call("imgui_key", { key: "Ctrl+A" });
    await c.call("imgui_key", { text: "9" });
    await c.call("imgui_key", { key: "Enter" });
    await sleep(800);
  }
  await shot("e1_playing_edited");
  // 見出しの右クリック → 「この部品の値を残す」が出る（Play 中だけ）
  const head = firstItem(await find("PointLight")) ?? firstItem(await find("Point Light"));
  if (head) { await click(head.center.x, head.center.y, "right"); await sleep(600); await shot("e1_pin_menu"); const pin = await find("この部品の値を残す"); check(!!pin, "見出しの右クリックに「この部品の値を残す」"); await c.call("imgui_key", { key: "Esc" }); await sleep(300); }
  // Stop（ツールバーと同じ口）。MCP の stop はモーダルを出さないので、編集コマンドで止める
  await c.call("editor_command_run", { id: "play.stop" });
  await sleep(2500);
  await shot("e1_modal");
  const modal = await find("Play 中の変更を残しますか");
  check(!!modal && modal.windows && modal.windows.length > 0, "Stop の後に「Play 中の変更を残しますか」が出る");
  const keepBtn = firstItem(await find("playkeep.keep", false));
  check(!!keepBtn, "「残す」ボタンがある");
  if (keepBtn) { await click(keepBtn.center.x, keepBtn.center.y); await sleep(1200); }
  await shot("e1_kept");
  const afterKeep = await lampIntensity();
  console.log("Lamp intensity after keep:", afterKeep);
  check(Number(afterKeep) > 2, "残すと編集シーンの値が Play 中の値（2 より大きい）になる");
  await c.call("imgui_key", { key: "Ctrl+Z" });
  await sleep(800);
  await shot("e1_undo");
  const afterUndo = await lampIntensity();
  console.log("Lamp intensity after undo:", afterUndo);
  check(Number(afterUndo) === 2, "1 回の Undo で元の値 2 に戻る");

  // ---- E1: MCP 経路（stop の playChanges / play_changes）
  await c.call("play", {});
  await sleep(2000);
  const it2 = firstItem(await find("明るさ"));
  if (it2)
  {
    await c.call("imgui_pointer", { action: "double_click", x: it2.center.x, y: it2.center.y });
    await sleep(300);
    await c.call("imgui_key", { key: "Ctrl+A" });
    await c.call("imgui_key", { text: "5" });
    await c.call("imgui_key", { key: "Enter" });
    await sleep(600);
  }
  const st = await c.call("stop", {});
  console.log("stop:", JSON.stringify(st).slice(0, 300));
  check(st.playChanges && st.playChanges.changes >= 1, "stop の返り値に playChanges の件数");
  const lst = await c.call("play_changes", { action: "list" });
  check(lst.count >= 1, "play_changes list: " + JSON.stringify(lst).slice(0, 200));
  const ap = await c.call("play_changes", { action: "apply" });
  check(ap.applied >= 1, "play_changes apply: " + JSON.stringify(ap));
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
