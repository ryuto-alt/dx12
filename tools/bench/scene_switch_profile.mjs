// シーン切替の計測（段 0）。エディタ（--background。窓は画面外）を 1 本起動し、MCP の scene_switch_profile で切替を測って JSON に書く。
//   node tools/bench/scene_switch_profile.mjs --exe <DX12Engine.exe> --project <dir> --scene scenes/main.json [--return scenes/x.json]
//        [--mode runtime|editor] [--runs 3] [--port 8870] [--out result.json] [--startup-timeout 180] [--keep]
// ★窓を出さない・マウスを動かさない: --background で起動し、MCP だけで操作する。音は呼び出し前に
//   C:\Users\ryuto\tools\mute-process\Start-MuteWatcher.ps1 でプロセスミュートしておくこと。
// 起動直後の「最初の切替」が cold（OS のファイルキャッシュは消さない）。同じプロセスの 2 回目以降が warm。
import { spawn, execFileSync } from "node:child_process";
import net from "node:net";
import os from "node:os";
import fs from "node:fs";

const args = Object.fromEntries(process.argv.slice(2).reduce((a, x, i, arr) => {
  if (x.startsWith("--")) a.push([x.slice(2), arr[i + 1] && !arr[i + 1].startsWith("--") ? arr[i + 1] : true]);
  return a;
}, []));
const exe = args.exe, project = args.project, scene = args.scene;
if (!exe || !project || !scene) { console.error("--exe --project --scene が要る"); process.exit(2); }
const mode = args.mode || "runtime";
const runs = Number(args.runs || 3);
const port = Number(args.port || 8870);
const out = args.out || null;
const startupTimeout = Number(args["startup-timeout"] || 180) * 1000;

const child = spawn(exe, ["--background", "--project", project, "--mcp-port", String(port)], {
  windowsHide: true, stdio: "ignore", detached: false, cwd: exe.replace(/[\\/][^\\/]*$/, ""),
});
try { os.setPriority(child.pid, os.constants.priority.PRIORITY_BELOW_NORMAL); } catch {}
let dead = false;
child.on("exit", () => { dead = true; });

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
async function connect() {
  const t0 = Date.now();
  while (Date.now() - t0 < startupTimeout) {
    if (dead) throw new Error("engine exited early");
    const s = await new Promise((res) => { const c = net.connect(port, "127.0.0.1"); c.once("connect", () => res(c)); c.once("error", () => res(null)); });
    if (s) return s;
    await sleep(500);
  }
  throw new Error("MCP port did not open");
}
const sock = await connect();
let buf = "", id = 0;
const pending = new Map();
sock.on("data", (d) => {
  buf += d.toString();
  let i;
  while ((i = buf.indexOf("\n")) >= 0) {
    const l = buf.slice(0, i); buf = buf.slice(i + 1);
    if (!l.trim()) continue;
    const j = JSON.parse(l);
    const r = pending.get(j.id);
    if (r) { pending.delete(j.id); r(j); }
  }
});
const call = (method, params = {}, timeout = 15000) => new Promise((res) => {
  const q = ++id;
  pending.set(q, res);
  sock.write(JSON.stringify({ id: q, method, params }) + "\n");
  setTimeout(() => { if (pending.has(q)) { pending.delete(q); res({ ok: false, timeout: true, method }); } }, timeout);
});

let result = null, failure = null;
try {
  // 起動とプロジェクトの読み込みを待つ
  const t0 = Date.now();
  for (;;) {
    const p = await call("ping");
    if (p.ok && p.result && !p.result.sceneLoading && !p.result.projectLoading && p.result.currentScene) break;
    if (Date.now() - t0 > startupTimeout) throw new Error("project did not finish loading: " + JSON.stringify(p).slice(0, 300));
    await sleep(500);
  }
  await sleep(2000);
  if (mode === "runtime") {
    const pl = await call("play", {}, 120000);
    if (!pl.ok) throw new Error("play failed: " + JSON.stringify(pl).slice(0, 300));
    await sleep(2000);
  }
  const st = await call("scene_switch_profile", { op: "start", scene, returnScene: args.return, mode, runs }, 15000);
  if (!st.ok) throw new Error("start failed: " + JSON.stringify(st).slice(0, 500));
  for (;;) {
    await sleep(1000);
    const s = await call("scene_switch_profile", { op: "status" });
    if (!s.ok) throw new Error("status failed: " + JSON.stringify(s).slice(0, 300));
    if (s.result.state === "done" || s.result.state === "failed") break;
    if (dead) throw new Error("engine died during the measurement");
  }
  const r = await call("scene_switch_profile", { op: "result" }, 30000);
  if (!r.ok) throw new Error("result failed");
  result = r.result;
  if (mode === "runtime") await call("stop", {}, 60000);
} catch (e) {
  failure = String(e);
} finally {
  try { sock.destroy(); } catch {}
  if (!args.keep) { try { execFileSync("taskkill", ["/PID", String(child.pid), "/T", "/F"], { stdio: "ignore" }); } catch {} }
}
const doc = { exe, project, mode, scene, return: args.return || null, runs, failure, result };
if (out) fs.writeFileSync(out, JSON.stringify(doc, null, 2));
if (failure) { console.error("FAILED:", failure); process.exit(1); }
const m = result.median;
console.log(JSON.stringify({ state: result.state, runs: result.runs.length, cold: m.cold.totalMs, warm: m.warm.totalMs }));
