// Lua デバッガ（D4）のエンジン実機チェック。
//   node tools/bench/lua_debug_e2e.mjs [--exe <DX12Engine.exe の入ったフォルダ>] [--port N] [--shots <PNG の保存先フォルダ>]
//
// 確かめること（tests/golden/projects/rt_tv をコピーして Lua コンポーネントを 1 つ足す）:
//   1. ブレークポイントを置いて Play すると、その行で止まる（status.stopped / stop.line / reason=breakpoint）
//   2. 止まっている間も MCP の読み取り（ping / status / stack / locals / evaluate）が返る
//   3. ローカル・アップバリュー・self の中身が見え、式の評価と書き戻し（n = 99）が効く
//   4. ステップオーバー / ステップイン / ステップアウトで行が進む
//   5. 続行すると走る。ブレークポイントを外せば止まらない
//   6. 止まっている間に stop を呼ぶと、Lua を打ち切って Editor へ戻る（落ちない・ping が通る）
//   7. エラーで止まる（Lua のエラー位置・メッセージ）
//   8. パネルの絵（止まっているとき / 動いているとき）を imgui_screenshot で撮る
// 窓は出さない（--background。実入力は使わない）。止めるのは自分のインスタンスだけ。エンジンの音は mute-process で消す。
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { spawn, spawnSync } from "node:child_process";
import { launchInstance, connect, sleep, REPO_ROOT } from "./lib/engine.mjs";

const args = process.argv.slice(2);
const argOf = (k, d) => { const i = args.indexOf(k); return i >= 0 ? args[i + 1] : d; };
const buildDir = argOf("--exe", path.join(REPO_ROOT, "build", "release"));
const port = Number(argOf("--port", "8893"));
const shots = argOf("--shots", path.join(os.tmpdir(), "lua-debug-shots"));
fs.mkdirSync(shots, { recursive: true });

const srcProject = path.join(REPO_ROOT, "tests", "golden", "projects", "rt_tv");
const project = fs.mkdtempSync(path.join(os.tmpdir(), "lua-debug-e2e-"));
fs.cpSync(srcProject, project, { recursive: true });   // エンジンが保存してもリポジトリを汚さない

// 行番号を固定したいので 1 行ずつ書く
const lua = [
  "-- デバッガの実機チェック用（lua_debug_e2e.mjs が書く）",                     // 1
  "local TOTAL = 0",                                                              // 2
  "",                                                                             // 3
  "local function bump(self, n)",                                                 // 4
  "  local before = self.count",                                                  // 5
  "  local total = before + n",                                                   // 6  <- ブレークポイント
  "  self.count = total",                                                         // 7
  "  TOTAL = TOTAL + n",                                                          // 8
  "  return total",                                                               // 9
  "end",                                                                          // 10
  "",                                                                             // 11
  "function OnStart(self)",                                                       // 12
  "  self.count = 0",                                                             // 13
  "  self.label = 'dbg'",                                                         // 14
  "  self.items = { a = 1, b = { c = 2 } }",                                      // 15
  "end",                                                                          // 16
  "",                                                                             // 17
  "function OnUpdate(self, dt)",                                                  // 18
  "  if self.boom then error('わざと失敗') end",                                  // 19
  "  local r = bump(self, 1)",                                                    // 20
  "  self.last = r",                                                              // 21
  "end",                                                                          // 22
  "",
].join("\n");
fs.writeFileSync(path.join(project, "assets", "components", "DbgTest.lua"), lua);
const FILE = "components/DbgTest.lua";
const BP_LINE = 6;

let failures = 0, checks = 0;
const check = (cond, msg) => { checks++; if (!cond) { failures++; console.log(`FAIL ${msg}`); } else console.log(`ok   ${msg}`); };

spawnSync("pwsh", ["-NoProfile", "-File", "C:\\Users\\ryuto\\tools\\mute-process\\Start-MuteWatcher.ps1"], { stdio: "ignore" });

// --direct: engine_instance.ps1（pwsh）を使わず exe を直接起動する（ストア版 pwsh が使えない計画タスク / 遠隔 PC の対話セッション用）。
//   exe の入っているフォルダを占有するので、終わったら必ず止める。ビルドの出力フォルダ直下の exe を使う。
let inst;
if (args.includes("--direct")) {
  const dataDir = fs.mkdtempSync(path.join(os.tmpdir(), "lua-debug-data-"));
  const child = spawn(path.join(buildDir, "DX12Engine.exe"),
    ["--background", "--project", project, "--mcp-port", String(port), "--idle-exit", "20", "--scene", "scenes/rt_tv.json", "--size", "1280x800", "--no-dred"],
    { stdio: "ignore", windowsHide: true, env: { ...process.env, DX12E_DATA_DIR: dataDir, DX12E_NO_SPLASH: "1" } });
  const t0 = Date.now();
  const { portOpen } = await import("./lib/engine.mjs");
  while (!(await portOpen(port))) {
    if (Date.now() - t0 > 180000) { child.kill(); throw new Error("エンジンがポートを開けなかった"); }
    await sleep(500);
  }
  inst = { kill: () => { try { child.kill(); } catch { /* 終わっていればよい */ } try { fs.rmSync(dataDir, { recursive: true, force: true }); } catch { /* 一時 */ } } };
} else {
  inst = await launchInstance({ name: "dbg-lua-e2e", project, port, buildDir, mode: "background", extraArgs: ["--scene", "scenes/rt_tv.json", "--size", "1280x800", "--no-dred"] });
}
let c;
try {
  c = await connect(port);
  const dbg = (params) => c.call("lua_debug", params);
  const waitFor = async (pred, ms = 20000) => { const t0 = Date.now(); for (;;) { const v = await pred(); if (v) return v; if (Date.now() - t0 > ms) return null; await sleep(100); } };
  const status = async () => (await dbg({ op: "status" }));
  const waitStopped = (ms) => waitFor(async () => { const s = await status(); return s.stopped ? s : null; }, ms);
  const waitRunning = (ms) => waitFor(async () => { const s = await status(); return !s.stopped ? s : null; }, ms);

  await waitFor(async () => (await c.call("ping")).currentScene);
  await sleep(6000);   // 起動シーンの読み込みが終わるまで待つ（途中で attach すると再読込で消える）
  await c.call("attach_lua_component", { name: "TV", script: FILE });   // id ではなく名前で指す（Stop 後も安定）
  await c.call("editor_command_run", { id: "window.luaDebugger" });   // 窓を開く（止まる前に開いておく）
  await c.call("set_master_volume", { volume: 0 }).catch(() => {});

  // --- 1. ブレークポイントで止まる ---
  let r = await dbg({ op: "set_breakpoint", file: FILE, line: BP_LINE });
  check(r.breakpoints.length === 1 && r.breakpoints[0].line === BP_LINE, "ブレークポイントを置ける");
  const hookBefore = (await status()).hookInstalled;
  check(hookBefore === true, "ブレークポイントがあるときはフックが張られている");
  await c.call("play", {}, 60000);
  let s = await waitStopped(20000);
  check(!!s, "Play すると止まる");
  if (!s) {
    console.log("status:", JSON.stringify(await status()));
    try { console.log("script_errors:", JSON.stringify(await c.call("get_script_errors", {}))); } catch (e) { console.log("get_script_errors 失敗", e.message); }
    try { const lg = await c.call("get_log", { count: 400 }); const arr = Array.isArray(lg) ? lg : (lg.lines ?? lg.log ?? []); console.log("log tail:\n" + arr.filter((x) => /Lua|lua|DbgTest|デバッガ|script/i.test(x)).slice(-25).join("\n")); } catch (e) { console.log("get_log 失敗", e.message); }
    try { console.log("component_state:", JSON.stringify(await c.call("get_lua_component_state", { name: "TV" })).slice(0, 600)); } catch (e) { console.log("get_lua_component_state 失敗", e.message); }
    throw new Error("止まらなかった");
  }
  check(s && s.stop.reason === "breakpoint" && s.stop.line === BP_LINE && s.stop.file.endsWith("DbgTest.lua"), `止まった位置は ${FILE}:${BP_LINE}（${s && JSON.stringify(s.stop)}）`);
  const pong = await c.call("ping");
  check(!!pong, "止まっている間も MCP の ping が返る");

  // --- 2/3. 状態を見る ---
  const st = await dbg({ op: "stack" });
  check(st.stack[0].name.includes("bump") && st.stack[0].line === BP_LINE, `スタックの先頭は bump:${BP_LINE}（${JSON.stringify(st.stack[0])}）`);
  check(st.stack.length >= 2 && st.stack[1].line === 20, "呼び出し元は OnUpdate の 20 行目");
  const loc = await dbg({ op: "locals" });
  const L = Object.fromEntries(loc.locals.map((v) => [v.name, v]));
  check(L.n && L.n.value === "1" && L.before && L.before.value === "0", `ローカル n=1 / before=0（${JSON.stringify(loc.locals.map((v) => v.name + "=" + v.value))}）`);
  const up = await dbg({ op: "upvalues" });
  check(up.upvalues.some((v) => v.name === "TOTAL"), "アップバリュー TOTAL が見える");
  const selfVar = loc.locals.find((v) => v.name === "self");
  check(!!selfVar && selfVar.expandable, "self が展開できる");
  if (selfVar) {
    const kids = await dbg({ op: "children", root: "local", index: selfVar.ord, path: [] });
    const names = kids.children.map((k) => k.name);
    check(names.includes("label") && names.includes("items"), `self の中身（${names.join(",")}）`);
    const items = kids.children.find((k) => k.name === "items");
    const sub = await dbg({ op: "children", root: "local", index: selfVar.ord, path: [items.ord] });
    check(sub.children.some((k) => k.name === "b"), "ネストしたテーブルをたどれる");
  }
  let ev = await dbg({ op: "evaluate", expr: "n + before + 10" });
  check(ev.ok && ev.value === "11", `式の評価 n + before + 10 = 11（${JSON.stringify(ev)}）`);
  ev = await dbg({ op: "evaluate", expr: "self.label" });
  check(ev.ok && ev.value.includes("dbg"), "self.label を評価できる");
  ev = await dbg({ op: "evaluate", expr: "nosuchfunc()" });
  check(!ev.ok && ev.error.length > 0, "評価のエラーは ok:false で返る（落ちない）");
  ev = await dbg({ op: "evaluate", expr: "n = 99" });
  check(ev.ok, "ローカルへ代入できる");
  await dbg({ op: "add_watch", expr: "n * 2" });
  const w = await dbg({ op: "watches" });
  check(w.watches[0].value === "198", `ウォッチ n*2 = 198（${JSON.stringify(w.watches)}）`);

  // --- 8a. パネルの絵（止まっているとき） ---
  await sleep(600);
  const shot1 = await c.call("imgui_screenshot", { path: path.join(shots, "lua_debugger_stopped.png").replace(/\\/g, "/"), hideCursor: true });
  check(fs.existsSync(shot1.path ?? path.join(shots, "lua_debugger_stopped.png")), "止まっているパネルを撮れた");

  // --- 4. ステップ ---
  const serial0 = s.stop.serial;
  await dbg({ op: "step_over" });
  s = await waitFor(async () => { const x = await status(); return x.stopped && x.stop.serial !== serial0 ? x : null; });
  check(s && s.stop.reason === "step" && s.stop.line === 7, `ステップオーバーで 7 行目（${s && JSON.stringify(s.stop)}）`);
  const loc2 = await dbg({ op: "locals" });
  check(loc2.locals.find((v) => v.name === "total")?.value === "99", "書き戻した n=99 が total に効いている");
  await dbg({ op: "step_over" });   // 8
  s = await waitFor(async () => { const x = await status(); return x.stopped && x.stop.line === 8 ? x : null; });
  check(!!s, "もう 1 回進めて 8 行目");
  const serial1 = s.stop.serial;
  await dbg({ op: "step_out" });
  s = await waitFor(async () => { const x = await status(); return x.stopped && x.stop.serial !== serial1 ? x : null; });
  check(s && s.stop.line === 21, `ステップアウトで呼び出し元の次の行 21（${s && JSON.stringify(s.stop)}）`);

  // --- 5. 続行 / 外せば止まらない ---
  await dbg({ op: "remove_breakpoint", file: FILE, line: BP_LINE });
  await dbg({ op: "continue" });
  s = await waitRunning(5000);
  check(!!s, "続行すると走る");
  await sleep(800);
  check(!(await status()).stopped, "ブレークポイントを外すと止まらない");
  check(!(await status()).hookInstalled, "ブレークポイントもステップも無ければフックは外れる");

  // --- 7. エラーで止まる ---
  await dbg({ op: "set_breakpoint", file: FILE, line: BP_LINE });
  s = await waitStopped(10000);
  const serial2 = s.stop.serial;
  await dbg({ op: "step_out" });
  s = await waitFor(async () => { const x = await status(); return x.stopped && x.stop.serial !== serial2 ? x : null; });
  ev = await dbg({ op: "evaluate", expr: "self.boom = true" });   // 次の OnUpdate で error() が走る
  check(ev.ok, "self.boom = true を書き込める");
  await dbg({ op: "remove_breakpoint", file: FILE, line: BP_LINE });
  await dbg({ op: "continue" });
  s = await waitStopped(10000);
  check(!!s && s.stop.reason === "error" && s.stop.message.includes("わざと失敗"), `Lua のエラーで止まる（${s && JSON.stringify(s.stop)}）`);
  const shot2 = await c.call("imgui_screenshot", { path: path.join(shots, "lua_debugger_error.png").replace(/\\/g, "/"), hideCursor: true });
  check(!!shot2, "エラー停止のパネルを撮れた");

  // --- 6. 止まっている間に stop ---
  await c.call("stop", {}, 30000);
  s = await waitRunning(10000);
  check(!!s, "止まっている間の stop で Lua を打ち切って戻る");
  check((await c.call("get_mode")).mode === "Editor", "Editor へ戻った");
  check(!!(await c.call("ping")), "落ちていない");

  // --- もう一度 Play して再び止まれる（状態が壊れていない） ---
  await dbg({ op: "break_on_error", enabled: false });
  await dbg({ op: "set_breakpoint", file: FILE, line: BP_LINE });
  await c.call("play", {}, 60000);
  s = await waitStopped(20000);
  check(!!s && s.stop.line === BP_LINE, "Stop の後でもう一度 Play しても止まる");
  // キー（F10 = ステップオーバー / F9 = 続行）。仮想入力で ImGui へ送る（実キーボードは使わない）
  const serial3 = s.stop.serial;
  await c.call("imgui_key", { key: "F10" });
  s = await waitFor(async () => { const x = await status(); return x.stopped && x.stop.serial !== serial3 ? x : null; });
  check(!!s && s.stop.line === BP_LINE + 1, `F10 でステップオーバー（${s && s.stop.line}）`);
  await dbg({ op: "clear_breakpoints" });
  await c.call("imgui_key", { key: "F9" });
  check(!!(await waitRunning(5000)), "F9 で続行");
  await c.call("stop", {}, 30000);

  // --- プレイ記録（D1）との統合: 止まった / 再開が k:pause / k:resume の組で残り、停止ぶんがヒッチにならない ---
  await sleep(1500);   // 記録の書き出しスレッドが閉じるのを待つ
  {
    const logsDir = path.join(project, ".uno", "playlogs");
    const events = [];
    try {
      for (const id of fs.readdirSync(logsDir)) {
        const f = path.join(logsDir, id, "events.ndjson");
        if (fs.existsSync(f)) for (const l of fs.readFileSync(f, "utf8").split("\n").filter(Boolean)) { try { events.push(JSON.parse(l)); } catch { /* 途中行 */ } }
      }
    } catch { /* 記録が無ければ下の check が落ちる */ }
    const pauses = events.filter((e) => e.k === "pause" && e.d?.reason === "lua_break");
    const resumes = events.filter((e) => e.k === "resume" && e.d?.reason === "lua_break");
    check(pauses.length >= 2 && pauses.length === resumes.length, `Lua デバッガの停止 / 再開が pause / resume の組で記録される（pause ${pauses.length} / resume ${resumes.length}）`);
    const longStops = resumes.filter((e) => (e.d.stoppedMs ?? 0) >= 500);
    check(longStops.length >= 1, `0.5 秒以上の停止が stoppedMs つきで残る（${longStops.length} 件）`);
    const bad = events.filter((e) => e.k === "hitch" && longStops.some((r) => (e.d?.frameMs ?? 0) >= 0.5 * r.d.stoppedMs));
    check(bad.length === 0, `停止ぶんの長いフレームがヒッチとして記録されていない（${bad.length} 件）`);
  }
} catch (e) {
  failures++;
  console.log(`FAIL 例外: ${e.stack || e}`);
} finally {
  try { c?.close(); } catch { /* 閉じていればよい */ }
  inst.kill();
  try { fs.rmSync(project, { recursive: true, force: true }); } catch { /* 一時フォルダ */ }
}
console.log(`\n${checks} checks, ${failures} failed`);
process.exit(failures ? 1 : 0);
