// GPU 停止の再現: 2026-12-23 13:36 に止まった手順（5000 体で 自動 → 撮影 → Epic → 撮影 → Epic）を DRED つきで繰り返す。
//   node tools/bench/gpu_hang_repro.mjs --out <フォルダ> [--sec 300] [--exe <path>]
// 止まったら、そこで終わる。DRED の JSON・エンジンのログ・最後の手順を --out に残し、終了コード 3。止まらなければ 0、道具の失敗は 1、GPU 使用中は 4。
// ★GPU が数分固まることがある。ほかの作業が GPU を使っていないときだけ流す。止めるのは自分が起動したエンジンだけ。
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { execFile } from "node:child_process";
import { findDefaultExe, resolveProject, launchEngine, sleep } from "./lib/engine.mjs";
import { HEAVY_SCENES, addCrowd, connectAlive, gpuOthers, openScene } from "./gfx_ladder.mjs";

const arg = (k, d) => { const i = process.argv.indexOf(`--${k}`); return i > 0 ? process.argv[i + 1] : d; };
const out = path.resolve(arg("out", "gpu_hang")), limitMs = Number(arg("sec", 300)) * 1000;
const say = (s) => { const l = `${new Date().toISOString().slice(11, 23)}Z ${s}`; console.log(l); fs.appendFileSync(path.join(out, "steps.log"), l + "\n"); };
/** この時刻より後の nvlddmkm のイベント（GPU の停止・復帰）。読めなければ null。 */
const gpuEvents = (since) => new Promise((res) => execFile("powershell", ["-NoProfile", "-Command",
  `try { @(Get-WinEvent -FilterHashtable @{LogName='System';ProviderName='nvlddmkm';StartTime=[DateTimeOffset]::FromUnixTimeMilliseconds(${since}).LocalDateTime} -ErrorAction Stop).Count } catch { if ($_.FullyQualifiedErrorId -like 'NoMatchingEventsFound*') { 0 } else { 'x' } }`],
  { encoding: "utf8", timeout: 20_000, windowsHide: true }, (e, o) => res(e || !/^\d+$/.test(String(o).trim()) ? null : Number(o))));

fs.mkdirSync(out, { recursive: true });
const busy = await gpuOthers(-1);
if ((busy?.totalPct ?? 0) >= 5) { console.error(`GPU を他が使っている: ${JSON.stringify(busy.procs)}`); process.exit(4); }

const t0 = Date.now(), left = () => limitMs - (Date.now() - t0);
const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "gpu-hang-")), dir = path.join(tmp, "proj");
const s = HEAVY_SCENES.find((x) => x.id === "heavy_crowd5000");
let code = 0, launches = 0, switches = 0, last = "";
/** 1 つのエンジンで untilMs まで回す。fresh = 起動直後の 自動 → Epic → Epic だけで終える（13:36 と同じ形）。 */
async function session(fresh) {
  let eng = null, c = null, stopped = false;
  const logOf = () => { try { return fs.readFileSync(path.join(eng.dir, "dx12_engine.log"), "utf8"); } catch { return ""; } };
  try {
    last = "起動"; eng = await launchEngine({ exe: arg("exe", findDefaultExe()), project: dir, scene: s.scene, name: `gpu-hang-${process.pid}`, extraArgs: ["--dred"] });
    launches++;
    const began = Date.now();
    c = await connectAlive(eng, Number(fs.readFileSync(path.join(eng.dir, "engine.pid"), "utf8")));
    const call = (m, a = {}, ms = 30_000) => c.call(m, a, ms);
    try {
      last = "シーンを開く"; await openScene(c, { name: s.id, scene: s.scene });
      await call("set_view_size", { width: 1920, height: 1080 });
      await call("set_editor_camera", { position: s.camera.position, target: s.camera.target });
      const step = async (preset, shoot) => {
        last = `${preset} へ切り替え（通算 ${++switches} 回目、起動 ${launches} 回目）`; say(last);
        await call("set_quality_preset", { preset }, 60_000);          // 最初の 1 回は PSO を作るので長い
        await call("benchmark", { frames: 30, uncap: false }, 60_000);
        await call("benchmark", { frames: 90, uncap: false }, 60_000);
        await call("perf_stats", { window: 90 }); await call("get_vram_budget");
        if (shoot) { last += " の後の撮影"; await call("screenshot_final", { deterministic: true, settleFrames: 64, gizmos: false, path: path.join(out, "last.png") }, 60_000); }
        const n = await gpuEvents(began);
        if (n) throw new Error(`nvlddmkm のイベントが ${n} 件`);
        if (n === null) say("（イベントログを読めなかった）");
      };
      await step("auto", true); await step("epic", true); await step("epic", !fresh);
      while (!fresh && left() > 10_000) { await step("auto", true); await step("epic", true); await step("epic", true); }
    } catch (e) {
      const n = await gpuEvents(began), removed = /デバイス消失/.test(logOf());
      if (!n && !removed && !/timeout|エンジンが終了した/.test(e.message)) throw e;   // 道具の失敗（引数の誤りなど）は停止と数えない
      stopped = true; code = 3;
      say(`★止まった: ${last} / ${e.message} / nvlddmkm ${n ?? "不明"} 件`);
      // GPU の復帰とレポートの書き出しに数分かかることがある。先にエンジンを止めると DRED が残らない
      let report = null;
      for (const w = Date.now(); Date.now() - w < 330_000 && !report; await sleep(2000)) report = /デバイス消失のレポートを書きました: (.+)/.exec(logOf())?.[1]?.trim() ?? null;
      say(report ? `DRED: ${report}` : "DRED のレポートは出なかった");
      if (report) fs.copyFileSync(report, path.join(out, "dred.json"));
    }
  } finally {
    try { c?.close(); } catch { /* 切れている */ }
    if (eng) { fs.writeFileSync(path.join(out, `engine_${launches}.log`), logOf()); eng.kill(); }
  }
  return !stopped;
}
try {
  fs.cpSync(resolveProject(s.project), dir, { recursive: true });
  const assets = path.join(dir, "assets");
  fs.writeFileSync(path.join(assets, s.scene), JSON.stringify(addCrowd(JSON.parse(fs.readFileSync(path.join(assets, s.from), "utf8")), s.crowd)));
  // 前半: 起動し直して同じ手順（3 回）。後半: 同じプロセスで続ける
  let ok = true;
  for (let i = 0; ok && i < 3 && left() > 60_000; i++) ok = await session(true);
  if (ok && left() > 30_000) ok = await session(false);
  say(ok ? `止まらなかった: ${Math.round((Date.now() - t0) / 1000)} 秒、起動 ${launches} 回、切り替え ${switches} 回` : "停止したので終わる");
} catch (e) { say(`道具の失敗: ${last} / ${e.stack ?? e}`); code = 1; }
finally { for (let i = 0; i < 10; i++) { try { fs.rmSync(tmp, { recursive: true, force: true }); break; } catch { await sleep(500); } } }
process.exit(code);
