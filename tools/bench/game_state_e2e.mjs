// game.state と接触コールバック（レーン G）のエンジン実機チェック。
//   node tools/bench/game_state_e2e.mjs [--exe <DX12Engine.exe の入ったフォルダ>]
//
// --background で起動（窓・カーソル・音は出ない）。確かめること:
//   1. Play 中に Lua で game.state を書き、MCP game_state(get) で JSON として読める
//   2. loadScene（シーン切替で Lua は作り直される）をまたいで game.state が残る
//   3. 落とした箱の OnContactEnter が 1 回・Stay が複数・OnFixedUpdate / OnLateUpdate が呼ばれる
//   4. saveState / loadState の往復と game_state(list_slots)
//   5. Stop で空になる（もう一度 Play して空）
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { launchInstance, connect, sleep, REPO_ROOT } from "./lib/engine.mjs";

const args = process.argv.slice(2);
const argOf = (k, d) => { const i = args.indexOf(k); return i >= 0 ? args[i + 1] : d; };
const buildDir = argOf("--exe", path.join(REPO_ROOT, "build", "release"));

const project = fs.mkdtempSync(path.join(os.tmpdir(), "gamestate-proj-"));
fs.cpSync(path.join(REPO_ROOT, "tests", "golden", "projects", "golden_core"), project, { recursive: true });
fs.mkdirSync(path.join(project, "assets", "components"), { recursive: true });
fs.writeFileSync(path.join(project, "assets", "components", "crate_probe.lua"), [
  "function OnStart(self) game.state.c = { enter = 0, stay = 0, exit = 0, fixed = 0, late = 0 } end",
  "function OnFixedUpdate(self, dt) game.state.c.fixed = game.state.c.fixed + 1 end",
  "function OnLateUpdate(self, dt) game.state.c.late = game.state.c.late + 1 end",
  "function OnContactEnter(self, other, contact) game.state.c.enter = game.state.c.enter + 1; game.state.c.ny = contact.normal.y end",
  "function OnContactStay(self, other, contact) game.state.c.stay = game.state.c.stay + 1 end",
  "function OnContactExit(self, other, contact) game.state.c.exit = game.state.c.exit + 1 end",
  "",
].join("\n"));

let failures = 0;
const check = (cond, msg, extra) => { if (!cond) { failures++; console.log(`FAIL ${msg}`, extra ?? ""); } else console.log(`ok   ${msg}`); };

const inst = await launchInstance({ name: "gamestate-e2e", project, buildDir, mode: "background",
  extraArgs: ["--scene", "scenes/load_defaults.json", "--size", "640x360"] });
try {
  const c = await connect(inst.port);
  await sleep(1500);
  const unwrap = (r) => (r && typeof r.result === "object" && r.result !== null ? r.result : r);
  const lua = async (code) => {
    const { token } = unwrap(await c.call("guard_token", { method: "eval_lua" }));
    return unwrap(await c.call("eval_lua", { code, confirm_token: token }));
  };
  const get = async (p) => unwrap(await c.call("game_state", { op: "get", ...(p ? { path: p } : {}) }));
  const num = (r) => Number(r?.value ?? r?.state ?? r);

  await lua("audio:setMasterVolume(0)");
  await c.call("create_entity", { type: "camera", name: "Cam", position: [0, 3, -8] });
  await c.call("set_component", { name: "Cam", component: "camera", data: { isActive: true } });
  await c.call("create_entity", { type: "box", name: "Floor", position: [0, -0.5, 0] });
  await c.call("set_transform", { name: "Floor", scale: [20, 1, 20] });
  await c.call("set_component", { name: "Floor", component: "rigidBody", data: { motionType: 0 } });
  await c.call("set_component", { name: "Floor", component: "boxCollider", data: { halfExtents: [0.5, 0.5, 0.5] } });
  await c.call("create_entity", { type: "box", name: "Crate", position: [0, 2, 0] });
  await c.call("set_component", { name: "Crate", component: "rigidBody", data: { motionType: 2 } });
  await c.call("set_component", { name: "Crate", component: "boxCollider", data: { halfExtents: [0.5, 0.5, 0.5] } });
  await c.call("attach_lua_component", { name: "Crate", script: "components/crate_probe.lua" });

  await c.call("play", {});
  await c.call("step_frames", { frames: 180 });
  const st = await get();
  console.log("game.state:", JSON.stringify(st).slice(0, 400));
  const cc = await get("c");
  console.log("c:", JSON.stringify(cc));
  const txt = JSON.stringify(cc);
  const field = (k) => Number((txt.match(new RegExp(`"${k}":\\s*(-?[0-9.]+)`)) ?? [])[1]);
  check(field("enter") === 1, "OnContactEnter は 1 回", txt);
  check(field("stay") > 20, "OnContactStay は触れている間", txt);
  check(field("exit") === 0, "OnContactExit は出ていない", txt);
  check(field("fixed") > 100 && field("late") > 100, "OnFixedUpdate / OnLateUpdate が呼ばれる", txt);

  // シーン切替をまたぐ
  await lua("game.state.score = 77; game.state.party = { 'a', 'b' }");
  await lua("loadScene('scenes/pbr_spheres.json')");
  await c.call("step_frames", { frames: 30 });
  const after = JSON.stringify(await get());
  check(after.includes("77") && after.includes("\"party\""), "シーン切替をまたいで game.state が残る", after.slice(0, 300));

  // セーブスロット
  const sv = await lua("local ok, err = game.saveState('e2e'); return tostring(ok) .. '|' .. tostring(err)");
  check(JSON.stringify(sv).includes("true"), "saveState", JSON.stringify(sv));
  await lua("game.state.score = 0");
  const ld = await lua("local ok = game.loadState('e2e'); return tostring(ok) .. game.state.score");
  check(JSON.stringify(ld).includes("true77"), "loadState で戻る", JSON.stringify(ld));
  const slots = JSON.stringify(unwrap(await c.call("game_state", { op: "list_slots" })));
  check(slots.includes("e2e"), "list_slots に出る", slots);
  await lua("game.deleteState('e2e')");

  // Stop で空
  await c.call("stop", {});
  await c.call("play", {});
  await c.call("step_frames", { frames: 5 });
  const fresh = JSON.stringify(await get());
  check(!fresh.includes("77"), "Stop → Play で空から始まる", fresh.slice(0, 200));
  await c.call("stop", {});
} finally {
  inst.kill();
  try { fs.rmSync(project, { recursive: true, force: true }); } catch { /* 片づけ失敗は無視 */ }
}
console.log(failures === 0 ? "PASS" : `FAIL ${failures}`);
process.exit(failures === 0 ? 0 : 1);
