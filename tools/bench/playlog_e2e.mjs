// プレイ記録（.uno/playlogs）のエンジン実機チェック。
//   node tools/bench/playlog_e2e.mjs [--exe <DX12Engine.exe のフォルダ>] [--port N] [--keep]
//
// 使い捨てのプロジェクトで --background のエディタを起動し、MCP だけで操作する（窓・カーソル・音は使わない）:
//   1. Play → Lua エラー（1 回きり + 毎フレームの洪水）→ 重いフレーム → 落下（y < -500 の動的剛体）→ しおり → Stop
//   2. .uno/playlogs/<session>/ の meta / events / samples / stats / shots / snapshots、ledger.json を検査
//   3. セッションを resolved にする（台帳が resolved・フォルダ消える）→ もう一度 Play → 同じ署名が出て regressed になる
//   4. メインスレッドの負荷（playlog_current.stats.mainThreadUsPerFrame。目標 50us 以下）と洪水時のファイル上限
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { spawn } from "node:child_process";
import { connect, sleep, portOpen, REPO_ROOT } from "./lib/engine.mjs";

const args = process.argv.slice(2);
const argOf = (k, d) => { const i = args.indexOf(k); return i >= 0 ? args[i + 1] : d; };
const buildDir = argOf("--exe", path.join(REPO_ROOT, "build", "release"));
const port = Number(argOf("--port", "8937"));
const keep = args.includes("--keep");
const name = "playlog-e2e";

let failures = 0, checks = 0;
const check = (cond, msg) => { checks++; if (!cond) { failures++; console.log(`FAIL ${msg}`); } else console.log(`ok   ${msg}`); };

// ---- 使い捨てプロジェクト
const project = fs.mkdtempSync(path.join(os.tmpdir(), "playlog-e2e-proj-"));
fs.mkdirSync(path.join(project, "assets", "scenes"), { recursive: true });
fs.mkdirSync(path.join(project, "assets", "components"), { recursive: true });
fs.writeFileSync(path.join(project, "PlaylogE2E.dx12proj"), JSON.stringify({
  assetsDir: "assets", defaultScene: "scenes/main.json", lastOpenedScene: "", name: "PlaylogE2E", scriptsDir: "scripts", version: "0.1.0",
}, null, 2));
const tr = (p) => ({ position: p, rotation: [0, 0, 0], scale: [1, 1, 1] });
fs.writeFileSync(path.join(project, "assets", "scenes", "main.json"), JSON.stringify({
  skybox: { iblIntensity: 1, skyboxIntensity: 1, drawSkybox: true },
  entities: [
    { name: "Sun", directionalLight: { direction: [-0.4, -1, -0.3], color: [1, 1, 1], intensity: 3 }, transform: tr([0, 5, 0]) },
    { name: "Cam", transform: tr([0, 2, -6]), camera: { fovDegrees: 55, nearClip: 0.1, farClip: 100, isActive: true } },
    { name: "Floor", primitive: "plane", primitiveSize: 20, color: [0.4, 0.4, 0.42], transform: tr([0, 0, 0]) },
    { name: "Tester", primitive: "box", color: [0.8, 0.2, 0.2], transform: tr([0, 1, 0]), luaScript: { scriptPath: "components/PlaylogTester.lua", enabled: true } },
    { name: "Flooder", primitive: "box", color: [0.2, 0.2, 0.8], transform: tr([2, 1, 0]), luaScript: { scriptPath: "components/PlaylogFlood.lua", enabled: true } },
    { name: "Heavy", primitive: "box", color: [0.8, 0.8, 0.2], transform: tr([4, 1, 0]), luaScript: { scriptPath: "components/PlaylogHeavy.lua", enabled: true } },
    { name: "Faller", primitive: "box", color: [0.2, 0.8, 0.2], transform: tr([-2, -600, 0]), rigidBody: { motionType: 2, mass: 1, useGravity: true } },
  ],
}, null, 2));
fs.writeFileSync(path.join(project, "assets", "components", "PlaylogTester.lua"), `
function OnStart(self) self.n = 0 end
function OnUpdate(self, dt)
  self.n = self.n + 1
  if self.n == 60 then
    local x = nil
    x.boom_once = 1            -- 1 回きりの Lua エラー
  end
end
`);
// Lua はエラーを出すとそのスクリプトが止まる。重いフレーム用は別のエンティティ（エラーを出さない）にする。
fs.writeFileSync(path.join(project, "assets", "components", "PlaylogHeavy.lua"), `
function OnStart(self) self.n = 0 end
function OnUpdate(self, dt)
  self.n = self.n + 1
  if self.n == 250 then      -- 起動直後の遅いフレームが中央値を押し上げない頃に
    local s = 0
    for i = 1, 30000000 do s = s + math.sin(i) end   -- 重いフレーム（空ループは JIT に消されるので実際に計算する）
    self.s = s
  end
end
`);
fs.writeFileSync(path.join(project, "assets", "components", "PlaylogFlood.lua"), `
function OnUpdate(self, dt)
  error("flood error " .. tostring(math.random(1000)))   -- 毎フレームのエラー洪水（番号は署名で # になる）
end
`);

// 直接 spawn する（スケジュールされたタスクの中では Store 版 pwsh を spawn できない＝launchInstance が使えない）。
// データ領域は専用の一時フォルダ（人の設定を汚さない）。--background は窓を手前に出さない・仮想入力。--idle-exit は閉じ忘れ対策。
const dataDir = fs.mkdtempSync(path.join(os.tmpdir(), "playlog-e2e-data-"));
if (await portOpen(port)) { console.log(`ポート ${port} は使用中（別のエンジン）。--port で空きを指定`); process.exit(2); }
const proc = spawn(path.join(buildDir, "DX12Engine.exe"),
  ["--background", "--mcp-port", String(port), "--idle-exit", "20", "--project", project, "--scene", "scenes/main.json", "--size", "960x540", "--no-dred"],
  { cwd: buildDir, env: { ...process.env, DX12E_DATA_DIR: dataDir }, stdio: "ignore", windowsHide: true });
const inst = { kill: () => { try { proc.kill(); } catch { /* 既に終了 */ } } };
for (let i = 0; i < 360; i++) { if (await portOpen(port)) break; await sleep(500); }
let c;
const readJson = (p) => { try { return JSON.parse(fs.readFileSync(p, "utf8")); } catch { return null; } };
const lines = (p) => { try { return fs.readFileSync(p, "utf8").split("\n").filter(Boolean).map((l) => JSON.parse(l)); } catch { return []; } };
try {
  c = await connect(port);
  const raw = c.call.bind(c);   // result が object のメソッドは result を返す（playlog_*）
  c.call = async (m, p, t) => { const r = await raw(m, p, t); return r && typeof r.result === "object" && r.result !== null ? r.result : r; };
  await c.call("ping", {});
  {  // 音: --background は起動時からマスター 0 に固定される（eval_lua で消す必要は無い）。Lua から上げようとしても上がらない
    const st = await c.call("audio_state", {});
    const master = (st.buses ?? []).find((b) => b.name === "master");
    check(st.masterLocked === true && master && master.volume === 0, "--background は起動時からマスター音量 0 に固定されている");
    const { token } = await c.call("guard_token", { method: "eval_lua" });
    await c.call("eval_lua", { code: "audio:setMasterVolume(1)", confirm_token: token });
    const st2 = await c.call("audio_state", {});
    check((st2.buses ?? []).find((b) => b.name === "master")?.volume === 0, "Lua の setMasterVolume(1) でも上がらない");
  }
  // この検査は Lua エラーを故意に出す。D4 のデバッガは既定でエラーで止まるので、止まらないようにする
  await c.call("lua_debug", { op: "break_on_error", enabled: false });
  const cur0 = await c.call("playlog_current", {});
  check(cur0.recording === false, "Play 前は記録していない");

  // ---- 1 回目の Play
  await c.call("play", {});
  await sleep(1500);
  const cur1 = await c.call("playlog_current", {});
  check(cur1.recording === true && !!cur1.sessionId, `Play で記録が始まる（${cur1.sessionId}）`);
  const dir1 = cur1.dir;
  // フレーム 60・90 のスクリプトが走るまで待つ（起動直後は数 fps しか出ない＝フレーム 90 まで 10 秒近くかかることがある）
  for (let i = 0; i < 40; i++) { await sleep(500); const s = (await c.call("playlog_current", {})).stats; if (s && s.updateCalls > 290) break; }
  await sleep(1500);
  const bm = await c.call("playlog_bookmark", { note: "e2e しおり", by: "ai" });
  check(!!bm && (bm.bookmarkId || bm.id || bm.ok !== false), "playlog_bookmark が通る");
  await sleep(2500);   // スクショ（フェンス完了 → JPEG）を待つ
  const curMid = await c.call("playlog_current", {});
  const st = curMid.stats ?? {};
  console.log("stats:", JSON.stringify(st));
  check(typeof st.mainThreadUsPerFrame === "number" && st.mainThreadUsPerFrame <= 50, `メインスレッド負荷 ${Number(st.mainThreadUsPerFrame).toFixed(2)} us/frame（目標 50 以下）`);
  await c.call("stop", {});
  await sleep(2500);
  const cur2 = await c.call("playlog_current", {});
  check(cur2.recording === false, "Stop で記録が止まる");

  // ---- ファイル検査
  const base = cur2.baseDir;
  const meta = readJson(path.join(dir1, "meta.json"));
  check(meta && meta.endReason === "stop" && meta.endedAt, "meta.json: endReason=stop / endedAt");
  check(meta && meta.counts && meta.counts.bookmarks >= 1, "meta.json: bookmarks >= 1");
  console.log("meta.counts:", JSON.stringify(meta?.counts));
  const ev = lines(path.join(dir1, "events.ndjson"));
  const kinds = new Set(ev.map((e) => e.k));
  console.log("event kinds:", [...kinds].join(","), "lines:", ev.length);
  check(ev.some((e) => e.k === "lua_error" && /nil value/.test(e.msg ?? "") && /PlaylogTester/.test(JSON.stringify(e))), "events: lua_error（nil 参照。script/line/entity/func つき）");
  console.log("lua_error event:", JSON.stringify(ev.find((e) => e.k === "lua_error" && /nil value/.test(e.msg ?? ""))));
  check(ev.some((e) => e.k === "lua_error" && /flood error/.test(e.msg ?? "")), "events: lua_error（洪水）");
  const floodLines = ev.filter((e) => e.k === "lua_error" && /flood error/.test(e.msg ?? "")).length;
  check(floodLines < 60, `洪水は署名ごとに間引かれる（${floodLines} 行）`);
  check(ev.some((e) => e.k === "hitch"), "events: hitch");
  check(ev.some((e) => e.k === "anomaly"), "events: anomaly（落下）");
  check(ev.some((e) => e.k === "bookmark"), "events: bookmark");
  check(ev.some((e) => e.k === "play_start") && ev.some((e) => e.k === "play_end"), "events: play_start / play_end");
  const sm = lines(path.join(dir1, "samples.ndjson"));
  check(sm.length >= 20, `samples.ndjson（${sm.length} 行）`);
  console.log("sample[0]:", JSON.stringify(sm[0]));
  const stt = lines(path.join(dir1, "stats.ndjson"));
  check(stt.length >= 2, `stats.ndjson（${stt.length} 行）`);
  const shots = fs.existsSync(path.join(dir1, "shots")) ? fs.readdirSync(path.join(dir1, "shots")) : [];
  console.log("shots:", shots.join(","));
  check(shots.some((f) => f.endsWith(".jpg")), "shots/*.jpg がある");
  const shotT = (kind) => { const f = shots.find((s) => s.includes(`_${kind}.`)); return f ? parseFloat(f) : null; };
  check(shotT("hitch") !== null && shotT("bookmark") !== null && shotT("hitch") + 1 < shotT("bookmark"), `自動スクショ（hitch ${shotT("hitch")}s）がしおり（${shotT("bookmark")}s）を待たずに撮れる`);
  check(shots.some((f) => { const s = fs.statSync(path.join(dir1, "shots", f)); return s.size > 2000; }), "スクショが空ではない");
  check(fs.existsSync(path.join(dir1, "snapshots", "b1.json")), "snapshots/b1.json");
  const sizeOf = (f) => { try { return fs.statSync(path.join(dir1, f)).size; } catch { return 0; } };
  check(sizeOf("events.ndjson") <= 17 * 1024 * 1024 && sizeOf("samples.ndjson") <= 9 * 1024 * 1024, "ファイルが上限内");
  const ledger = readJson(path.join(base, "ledger.json"));
  const lua = ledger?.entries?.filter((e) => e.k === "lua_error") ?? [];
  check(lua.length >= 2 && lua.every((e) => e.status === "open"), `ledger: lua_error の署名 ${lua.length} 件が open`);
  const once = lua.find((e) => /nil value/.test(e.msg ?? ""));
  check(!!once, "ledger: boom_once の署名");
  check(!fs.existsSync(path.join(base, "ledger.lock")), "ledger.lock が残らない");

  // ---- resolved → もう一度 Play → regressed
  const rs = await c.call("playlog_set_status", { sessionId: cur1.sessionId, status: "resolved" });
  check(rs.ok !== false, "playlog_set_status(resolved)");
  check(!fs.existsSync(dir1), "resolved でフォルダが消える");
  const led2 = readJson(path.join(base, "ledger.json"));
  check(led2.entries.filter((e) => e.k === "lua_error").every((e) => e.status === "resolved" && e.resolvedAt), "ledger: 全部 resolved + resolvedAt");
  await c.call("play", {});
  await sleep(6000);
  await c.call("stop", {});
  await sleep(2500);
  const led3 = readJson(path.join(base, "ledger.json"));
  const reg = led3.entries.find((e) => e.sig === once.sig);
  check(reg && reg.status === "regressed", `2 回目の Play で boom_once が regressed（${reg?.status}）`);
} catch (err) {
  failures++;
  console.log("EXCEPTION", err?.stack ?? err);
} finally {
  inst.kill();
  await sleep(1500);
  if (!keep) { for (const d of [project, dataDir]) { try { fs.rmSync(d, { recursive: true, force: true }); } catch { /* 無視 */ } } }
}
console.log(`\n${checks} checks, ${failures} failures`);
process.exit(failures === 0 ? 0 : 1);
