// 入力の統一（レーン I）のエンジン実機チェック。
//   node tools/bench/input_unify_e2e.mjs [--exe <DX12Engine.exe の入ったフォルダ>] [--out <結果フォルダ>]
//
// 確かめること（--background で起動。窓・カーソル・音は出ない。パッドが無いので値はキーボード側と、パッド割り当ての解決だけ）:
//   1. MCP input_actions の list / set / remove（dryRun・構造化エラー・input_bindings.json への保存）
//   2. Play 中に Lua の actions（bind のリスト渡し・bindAxis・axis・vector・glyph・bindings・rebind）と input:lastDevice
//   3. キーを押して axis=1、vector の斜めが長さ 1、pressed が 1 回だけ
//   4. エンジン設定窓の「入力アクション」を imgui_screenshot で 1 枚
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { launchInstance, connect, sleep, REPO_ROOT } from "./lib/engine.mjs";

const args = process.argv.slice(2);
const argOf = (k, d) => { const i = args.indexOf(k); return i >= 0 ? args[i + 1] : d; };
const buildDir = argOf("--exe", path.join(REPO_ROOT, "build", "release"));
const outDir = argOf("--out", path.join(os.tmpdir(), "input-unify-e2e"));
fs.mkdirSync(outDir, { recursive: true });
const srcProject = path.join(REPO_ROOT, "tests", "golden", "projects", "golden_core");
const project = fs.mkdtempSync(path.join(os.tmpdir(), "inputunify-proj-"));
fs.cpSync(srcProject, project, { recursive: true });

let failures = 0, checks = 0;
const log = [];
const check = (cond, msg, extra) => { checks++; if (!cond) { failures++; console.log(`FAIL ${msg}`, extra ?? ""); } log.push({ ok: !!cond, msg, extra }); };
const near = (a, b, tol) => Math.abs(a - b) <= tol;

const inst = await launchInstance({ name: "inputunify-e2e", project, buildDir, mode: "background",
  extraArgs: ["--scene", "scenes/load_defaults.json", "--size", "960x540"] });
try {
  const c = await connect(inst.port);
  await sleep(1500);
  const ia = (p) => c.call("input_actions", p);
  const lua = async (code, timeoutMs = 60000) => {
    const tok = await c.call("guard_token", { method: "eval_lua" }, timeoutMs);
    return (await c.call("eval_lua", { confirm_token: tok.token, code }, timeoutMs)).result;
  };

  // ---- 1. MCP ----
  let L = await ia({ op: "list" });
  const start = Object.keys(L.actions).length;
  const dry = await ia({ op: "set", action: "jump", bindings: ["KEY_SPACE", "PAD_A", { bind: "PAD_RT", threshold: 0.3 }], dryRun: true });
  check(dry.dryRun && dry.changed && dry.after.actions.jump.length === 3, "dryRun は前後を返す", dry.after);
  L = await ia({ op: "list" });
  check(Object.keys(L.actions).length === start, "dryRun は変更しない");
  const set = await ia({ op: "set", action: "jump", bindings: ["KEY_SPACE", "PAD_A", { bind: "PAD_RT", threshold: 0.3 }] });
  check(set.changed && !set.dryRun && set.after.actions.jump[1].bind === "PAD_A" && set.after.actions.jump[1].glyph === "A", "set は変更して返す", set.after);
  check(near(set.after.actions.jump[2].threshold, 0.3, 1e-4) && set.after.actions.jump[2].device === "gamepad", "軸の方向のしきい値とデバイス", set.after.actions.jump[2]);
  const saved = path.join(project, "input_bindings.json");
  check(fs.existsSync(saved) && JSON.parse(fs.readFileSync(saved, "utf8")).jump.length === 3, "input_bindings.json へ保存される");
  await ia({ op: "set", action: "steer", axis: { neg: ["KEY_A"], pos: ["KEY_D"], axis: "PAD_LX", deadzone: 0.25 } });
  L = await ia({ op: "list", action: "steer" });
  check(L.axes.steer.axis === "PAD_LX" && L.axes.steer.pos.length === 1, "軸アクションを定義", L.axes);
  let bad = null; try { await ia({ op: "set", action: "x", bindings: ["NOPE_KEY"] }); } catch (e) { bad = e; }
  check(bad != null, "未知の名前は構造化エラー", bad?.message);
  await ia({ op: "set", action: "tmp", bindings: ["KEY_Q", "KEY_E"] });
  await ia({ op: "remove", action: "tmp", index: 0 });
  L = await ia({ op: "list", action: "tmp" });
  check(L.actions.tmp.length === 1 && L.actions.tmp[0].bind === "KEY_E", "remove index");
  await ia({ op: "remove", action: "tmp" });
  let gone = null; try { await ia({ op: "list", action: "tmp" }); } catch (e) { gone = e; }
  check(gone != null, "remove action ごと");

  // ---- 2. Lua ----
  await c.call("create_entity", { type: "camera", name: "Cam", position: [0, 3, -8] });
  await c.call("set_component", { name: "Cam", component: "camera", data: { isActive: true } });
  await c.call("play", {});
  await sleep(800);
  // 小さい手順に分ける（どこかで止まったら、その手順の名前が出る）
  for (const [step, code] of [
    ["bind(キー+寄与)", "actions.bind('move', KEY_D, 1, 0, 0); actions.bind('move', KEY_W, 0, 1, 0); return 'ok'"],
    ["bind(文字列)", "actions.bind('f4', 'PAD_LT'); return 'ok'"],
    ["bind(数値のパッド)", "actions.bind('f5', PAD_RB); return 'ok'"],
    ["bind({文字列})", "actions.bind('f1', {'MOUSE_LEFT'}); return 'ok'"],
    ["bind({数値})", "actions.bind('f2', {PAD_RB}); return 'ok'"],
    ["bind({閾値つき})", "actions.bind('f3', {'PAD_LT', threshold = 0.4}); return 'ok'"],
    ["bind(リスト)", "actions.bind('fire', {'MOUSE_LEFT', PAD_RB, {'PAD_LT', threshold = 0.4}}); return 'ok'"],
    ["bindAxis", "actions.bindAxis('move.x', { axis = PAD_LX }); actions.bindAxis('move.y', { axis = PAD_LY }); return 'ok'"],
    ["bindings", "return table.concat(actions.bindings('jump'), ',')"],
    ["glyph", "return actions.glyph('jump')"],
    ["lastDevice", "return input:lastDevice()"],
  ]) {
    const r = await lua(code, 20000).catch((e) => `ERR ${e.message}`);
    log.push({ ok: !String(r).startsWith("ERR"), msg: `step ${step}`, extra: r });
    console.log(`step ${step}: ${r}`);
    if (String(r).startsWith("ERR")) throw new Error(`Lua の手順 ${step} で止まった`);
  }
  const setup = await lua([
    "_G.jumpCount = 0; _G.maxLen = 0; _G.axisMax = 0",
    "OnUpdate = function(dt)",
    "  if actions.pressed('jump') then _G.jumpCount = _G.jumpCount + 1 end",
    "  local x, y = actions.vector('move'); local l = math.sqrt(x*x + y*y); if l > _G.maxLen then _G.maxLen = l end",
    "  local a = actions.axis('steer'); if a > _G.axisMax then _G.axisMax = a end",
    "end",
    "local b = actions.bindings('jump'); local f = actions.bindings('fire')",
    "return table.concat(b, ',') .. '|' .. table.concat(f, ',') .. '|' .. actions.glyph('jump') .. '|' .. input:lastDevice() .. '|' .. tostring(actions.rebind('jump', 1, KEY_E)) .. '|' .. actions.bindings('jump')[1] .. '|' .. actions.glyph('fire')",
  ].join("\n"));
  const parts = String(setup).split("|");
  check(parts[0] === "KEY_SPACE,PAD_A,PAD_RT" && parts[1] === "MOUSE_LEFT,PAD_RB,PAD_LT", "bindings の名前（リスト渡し・テーブル）", setup);
  check(parts[2] === "Space" && parts[3] === "keyboard", "glyph と lastDevice", setup);
  check(parts[4] === "true" && parts[5] === "KEY_E" && parts[6] === "Left Click", "rebind と glyph(マウス)", setup);
  await lua("actions.rebind('jump', 1, KEY_SPACE)");

  // ---- 3. キーを押して値を見る ----
  await c.call("key_down", { key: "D" });
  await c.call("key_down", { key: "W" });
  await c.call("step_frames", { n: 4 });
  await c.call("key_press", { key: "Space" });
  await c.call("step_frames", { n: 4 });
  await c.call("key_up", { key: "D" });
  await c.call("key_up", { key: "W" });
  await c.call("step_frames", { n: 2 });
  const res = await lua("return _G.jumpCount .. '|' .. string.format('%.3f', _G.maxLen) .. '|' .. _G.axisMax .. '|' .. input:lastDevice()");
  const r = String(res).split("|");
  check(r[0] === "1", "pressed は 1 回だけ", res);
  check(near(Number(r[1]), 1.0, 0.01), "斜め（D+W）は長さ 1", res);
  check(Number(r[2]) === 1, "axis('steer') は D で 1", res);
  check(r[3] === "keyboard", "キー操作で lastDevice は keyboard", res);
  fs.writeFileSync(path.join(outDir, "input-unify-values.json"), JSON.stringify({ setup, res }, null, 2));
  await c.call("stop", {});
  await sleep(500);

  // ---- 4. UI（エンジン設定窓の入力アクション）----
  const run = await c.call("editor_command_run", { id: "window.engineSettings" }).catch((e) => ({ error: e.message }));
  log.push({ ok: !run.error, msg: "editor_command_run window.engineSettings", extra: run });
  await sleep(800);
  const found = await c.call("imgui_find", { label: "入力アクション", contains: true }).catch((e) => ({ error: e.message }));
  log.push({ ok: true, msg: "imgui_find 入力アクション", extra: found });
  fs.writeFileSync(path.join(outDir, "imgui-find.json"), JSON.stringify(found, null, 2));
  const px = Number(argOf("--hx", "2010")), py = Number(argOf("--hy", "334"));
  await c.call("imgui_pointer", { action: "click", x: px, y: py }).catch((e) => console.log("imgui_pointer:", e.message));
  await sleep(600);
  const shot = await c.call("imgui_screenshot", { hideCursor: true, path: path.join(outDir, "input-actions-settings.png") });
  check(!!shot, "imgui_screenshot");
} finally {
  fs.writeFileSync(path.join(outDir, "input-unify-e2e-log.json"), JSON.stringify({ checks, failures, log }, null, 2));
  await inst.kill();
}
console.log(`${failures === 0 ? "PASS" : "FAIL"}: ${checks} checks, ${failures} failures  (out: ${outDir})`);
process.exit(failures === 0 ? 0 : 1);
