// GPU 停止の再現: 2026-12-23 13:36 に止まった手順（5000 体で 自動 → 撮影 → Epic → 撮影 → Epic）を DRED つきで繰り返す。
//   node tools/bench/gpu_hang_repro.mjs --out <フォルダ> [--sec 300] [--exe <path>] [--mode same|resize] [--fresh 3] [--no-dred] [--refl]
//   --refl … 段の切り替えのたびに、RT 反射のハーフ / フルとデノイザ V1 / V2 の往復を混ぜる（画像の作り直しと解放が重なる所）
//   --no-dred … DRED なしで流す（DRED は GPU のタイミングを変える。止まっても、どのパスかは残らない）
//   --fresh … same で、起動し直して同じ手順を繰り返す回数の上限（残り 60 秒を切ったら打ち切る）
//   same（既定） … 13:36 と同じ手順 / resize … 出力の大きさを切り替え続けて、DLSS の作成と解放を何度も重ねる（作成中もフレームは回る）
// 結果は <フォルダ>/result.json（止まったか・DLSS の作成の回数・2 スレッドが同時に NGX を呼んだ回数）。
// 止まったら、そこで終わる。DRED の JSON・エンジンのログ・最後の手順を --out に残し、終了コード 3。止まらなければ 0、道具の失敗は 1、GPU 使用中は 4。
// ★GPU が数分固まることがある。ほかの作業が GPU を使っていないときだけ流す。止めるのは自分が起動したエンジンだけ。
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { execFile } from "node:child_process";
import { findDefaultExe, resolveProject, launchEngine, sleep } from "./lib/engine.mjs";
import { HEAVY_SCENES, addCrowd, connectAlive, openScene, whyBusy } from "./gfx_ladder.mjs";

const arg = (k, d) => { const i = process.argv.indexOf(`--${k}`); return i > 0 ? process.argv[i + 1] : d; };
const out = path.resolve(arg("out", "gpu_hang")), limitMs = Number(arg("sec", 300)) * 1000, mode = arg("mode", "same"), freshMax = Number(arg("fresh", 3)), dred = !process.argv.includes("--no-dred"), refl = process.argv.includes("--refl");
const say = (s) => { const l = `${new Date().toISOString().slice(11, 23)}Z ${s}`; console.log(l); fs.appendFileSync(path.join(out, "steps.log"), l + "\n"); };
/** この時刻より後の nvlddmkm のイベント（GPU の停止・復帰）。読めなければ null。 */
const gpuEvents = (since) => new Promise((res) => execFile("powershell", ["-NoProfile", "-Command",
  `try { @(Get-WinEvent -FilterHashtable @{LogName='System';ProviderName='nvlddmkm';StartTime=[DateTimeOffset]::FromUnixTimeMilliseconds(${since}).LocalDateTime} -ErrorAction Stop).Count } catch { if ($_.FullyQualifiedErrorId -like 'NoMatchingEventsFound*') { 0 } else { 'x' } }`],
  { encoding: "utf8", timeout: 20_000, windowsHide: true }, (e, o) => res(e || !/^\d+$/.test(String(o).trim()) ? null : Number(o))));

fs.mkdirSync(out, { recursive: true });
const busy = await whyBusy();
if (busy) { console.error(`始めない: ${busy}`); process.exit(4); }

const t0 = Date.now(), left = () => limitMs - (Date.now() - t0);
const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "gpu-hang-")), dir = path.join(tmp, "proj");
const s = HEAVY_SCENES.find((x) => x.id === "heavy_crowd5000");
let code = 0, launches = 0, switches = 0, last = "", dlss = null, resizes = 0, reflSwitches = 0;
if (!["same", "resize"].includes(mode)) { console.error(`--mode ${mode} は無い（same | resize）`); process.exit(1); }
const note = (u) => { dlss = { featureCreates: u.dlss?.featureCreates ?? null, ngxOverlaps: u.dlss?.ngxOverlaps ?? null, evalErrors: u.dlss?.evalErrors ?? null, effective: u.effective }; };
/** 1 つのエンジンで untilMs まで回す。fresh = 起動直後の 自動 → Epic → Epic だけで終える（13:36 と同じ形）。 */
async function session(fresh) {
  let eng = null, c = null, stopped = false;
  const logOf = () => { try { return fs.readFileSync(path.join(eng.dir, "dx12_engine.log"), "utf8"); } catch { return ""; } };
  // 起動し直すたびに確かめる（途中でほかの人が使い始めていたら譲る）。直前の自分のエンジンが消えるまで少し待つ
  let why = null;
  for (let i = 0; i < 5 && (why = await whyBusy()); i++) await sleep(1500);
  if (why) { say(`途中で終わる: ${why}`); code = 4; return false; }
  try {
    last = "起動"; eng = await launchEngine({ exe: arg("exe", findDefaultExe()), project: dir, scene: s.scene, name: `gpu-hang-${process.pid}`, extraArgs: [dred ? "--dred" : "--no-dred"] });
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
        await call("perf_stats", { window: 90 }); await call("get_vram_budget"); note(await call("get_upscaler"));
        if (refl) {
          const base = await call("get_dxr"), name = last;
          if (!base.reflectionsEnabled || typeof base.reflectionDenoiseV2 !== "boolean") throw new Error("RT 反射が OFF か、デノイザ V2 の無い版");
          const set = async (half, v2, wait) => {
            last = `${name} の反射 ${half ? "ハーフ" : "フル"} / V${v2 ? 2 : 1}（通算 ${++reflSwitches} 回目）`;
            await call("set_dxr", { reflectionHalfRes: half, reflectionDenoiseV2: v2 });
            if (wait) await sleep(wait); else await call("benchmark", { frames: 30, uncap: false }, 60_000);
            const d = await call("get_dxr");
            if (d.reflectionHalfRes !== half || d.reflectionDenoiseV2 !== v2) throw new Error(`反射の設定が入っていない: ${JSON.stringify({ half: d.reflectionHalfRes, v2: d.reflectionDenoiseV2 })}`);
          };
          // 4 通りを、片方だけ / 両方いっしょに替える。間は 1〜数フレームの急な往復と、落ち着くまでの両方
          for (const wait of [15, 40, 0]) for (const [h, v] of [[false, true], [false, false], [true, false], [true, true], [false, false], [true, true]]) await set(h, v, wait);
          await set(base.reflectionHalfRes, base.reflectionDenoiseV2, 0); last = name;
        }
        if (shoot) { last += " の後の撮影"; await call("screenshot_final", { deterministic: true, settleFrames: 64, gizmos: false, path: path.join(out, "last.png") }, 60_000); }
        const n = await gpuEvents(began);
        if (n) throw new Error(`nvlddmkm のイベントが ${n} 件`);
        if (n === null) say("（イベントログを読めなかった）");
      };
      if (mode === "resize") {
        await step("epic", false);
        const sizes = [[1920, 1080], [1600, 900], [1280, 720], [1760, 990]], waits = [40, 90, 140, 220, 60, 400];   // 作成（40〜80 ms）の途中・直後・落ち着いてから
        while (left() > 10_000) {
          const [w, h] = sizes[++resizes % sizes.length];
          last = `大きさの切り替え ${resizes} 回目（${w}x${h}）`;
          await call("set_view_size", { width: w, height: h });
          await sleep(waits[resizes % waits.length]);
          if (resizes % 25) continue;
          note(await call("get_upscaler"));
          const n = await gpuEvents(began);
          if (n) throw new Error(`nvlddmkm のイベントが ${n} 件`);
          if (resizes % 100 === 0) say(`${last} ${JSON.stringify(dlss)}`);
        }
        return true;
      }
      await step("auto", true); await step("epic", true); await step("epic", !fresh);
      while (!fresh && left() > 10_000) { await step("auto", true); await step("epic", true); await step("epic", true); }
    } catch (e) {
      const n = await gpuEvents(began), removed = /デバイス消失/.test(logOf());
      if (!n && !removed && !/timeout|エンジンが終了した/.test(e.message)) throw e;   // 道具の失敗（引数の誤りなど）は停止と数えない
      stopped = true; code = 3;
      say(`★止まった: ${last} / ${e.message} / nvlddmkm ${n ?? "不明"} 件`);
      // GPU の復帰とレポートの書き出しに数分かかることがある。先にエンジンを止めると DRED が残らない
      let report = null;
      for (const w = Date.now(); Date.now() - w < (dred ? 330_000 : 60_000) && !report; await sleep(2000)) report = /デバイス消失のレポートを書きました: (.+)/.exec(logOf())?.[1]?.trim() ?? null;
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
  // 前半: 起動し直して同じ手順（--fresh 回まで）。後半: 同じプロセスで続ける
  let ok = true;
  for (let i = 0; ok && mode === "same" && i < freshMax && left() > 60_000; i++) ok = await session(true);
  if (ok && left() > 30_000) ok = await session(false);
  say(ok ? `止まらなかった: ${Math.round((Date.now() - t0) / 1000)} 秒、起動 ${launches} 回、切り替え ${switches} 回、大きさの切り替え ${resizes} 回、反射の切り替え ${reflSwitches} 回、${JSON.stringify(dlss)}` : code === 3 ? "停止したので終わる" : `起動 ${launches} 回、切り替え ${switches} 回で打ち切り`);
} catch (e) { say(`道具の失敗: ${last} / ${e.stack ?? e}`); code = 1; }
finally { for (let i = 0; i < 10; i++) { try { fs.rmSync(tmp, { recursive: true, force: true }); break; } catch { await sleep(500); } } }
fs.writeFileSync(path.join(out, "result.json"), JSON.stringify({ mode, dred, code, stopped: code === 3, last, seconds: Math.round((Date.now() - t0) / 1000), launches, switches, resizes, reflSwitches, dlss }, null, 1));
process.exit(code);
