// 夜間に無人で流す GPU ジョブの見張り。コマンドを 1 本（--repeat N なら N 回）流し、GPU が止まっていたら始めない・続けない。
//   node tools/bench/gpu_guard.mjs --since 2026-12-24T02:00 [--repeat 200] [--log <失敗した回の出力を残すフォルダ>] -- <exe> <引数...>
//   --since  この時刻より後に nvlddmkm / Display（GPU の停止・復帰）のイベントがあれば止まったとみなす。前のジョブで止まったときも、後のジョブを始めないため
//   --repeat 同じコマンドを繰り返し、失敗した回数と出力を数える（まれな失敗の割合を測る）。node から起動するので、人が使い始めれば次の回は始まらない
// 終了コード: 0 = 全部成功 / 1 = 失敗した回がある（--repeat 無しは、コマンドの終了コードのまま）/ 4 = ほかのエンジンが動いている / 5 = GPU が止まった（やり直さない）
import fs from "node:fs";
import path from "node:path";
import { spawnSync } from "node:child_process";
import { sleep } from "./lib/engine.mjs";
import { runningEngines } from "./gfx_ladder.mjs";

const cut = process.argv.indexOf("--"), opts = process.argv.slice(2, cut), cmd = process.argv.slice(cut + 1);
const arg = (k, d) => { const i = opts.indexOf(`--${k}`); return i >= 0 ? opts[i + 1] : d; };
const since = arg("since"), repeat = Number(arg("repeat", 0)), logDir = arg("log");
if (cut < 0 || !cmd.length || !/^\d{4}-\d\d-\d\dT\d\d:\d\d$/.test(since ?? "")) { console.error("使い方は先頭のコメントを見る"); process.exit(2); }

/** since より後の GPU の停止・復帰のイベント。読めなければ null（止まったとはみなさず、そう書く）。 */
function gpuStops() {
  const ps = `$n = 0; foreach ($p in 'nvlddmkm', 'Display') { try { $n += @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; ProviderName = $p; StartTime = [datetime]'${since}' } -ErrorAction Stop).Count } catch { if ($_.FullyQualifiedErrorId -notlike 'NoMatchingEventsFound*') { throw } } }; $n`;
  const r = spawnSync("powershell", ["-NoProfile", "-Command", ps], { encoding: "utf8", windowsHide: true, timeout: 60_000 });
  return r.status === 0 && /^\d+$/.test(r.stdout.trim()) ? Number(r.stdout) : null;
}
function stopIfHung(when) {
  const n = gpuStops();
  if (n === null) console.log(`[guard] ${when}: GPU の停止のイベントを読めない（未確認のまま続ける）`);
  else if (n) { console.log(`[guard] ${when}: ${since} より後に GPU の停止・復帰のイベントが ${n} 件。ここで終わる（やり直さない）`); process.exit(5); }
  else console.log(`[guard] ${when}: GPU の停止 0 件`);
}

stopIfHung("始める前");
for (let i = 0, e; (e = await runningEngines())?.length; i++) {
  if (i >= 60) { console.log(`[guard] ほかのエンジンが動いているので始めない（PID ${e.join(", ")}）`); process.exit(4); }
  await sleep(5000);
}
const t0 = Date.now();
let code = 0;
if (!repeat) {
  const r = spawnSync(cmd[0], cmd.slice(1), { stdio: "inherit", windowsHide: true });
  if (r.error) console.log(`[guard] 起動できない: ${r.error.message}`);
  code = r.status ?? 1;
} else {
  const fails = [], codes = {};
  if (logDir) fs.mkdirSync(logDir, { recursive: true });
  let ran = 0, skipped = 0;
  try { const st = fs.statSync(cmd[0]); console.log(`[guard] ${path.resolve(cmd[0])} ${st.size} バイト、作成 ${st.mtime.toISOString()}`); } catch { /* PATH の道具なら無い */ }
  for (; ran < repeat; ran++) {
    const r = spawnSync(cmd[0], cmd.slice(1), { encoding: "utf8", windowsHide: true, timeout: 120_000, maxBuffer: 1 << 26 });
    const out = `${r.stdout ?? ""}${r.stderr ?? ""}${r.error ? `\n${r.error.message}` : ""}`, c = r.status ?? "起動できない・時間切れ";
    codes[c] = (codes[c] ?? 0) + 1;
    if (/\bSKIP\b/.test(out)) skipped++;
    if (ran === 0) console.log(out.split(/\r?\n/).slice(0, 12).join("\n"));   // どの GPU で動いたかを残す
    if (c !== 0) {
      fails.push(ran + 1);
      console.log(`[guard] ${ran + 1} 回目が失敗（${c}）: ${out.split(/\r?\n/).filter((l) => /fail|ng|error/i.test(l)).slice(0, 6).join(" / ").slice(0, 600)}`);
      if (logDir) fs.writeFileSync(path.join(logDir, `fail-${String(ran + 1).padStart(3, "0")}.txt`), out);
      if (gpuStops()) { ran++; break; }
    }
  }
  const sum = { cmd, ran, failed: fails.length, fails, codes, skipped, seconds: Math.round((Date.now() - t0) / 1000) };
  console.log(`[guard] ${ran} 回中 ${fails.length} 回失敗、SKIP ${skipped} 回 ${JSON.stringify(codes)}`);
  if (logDir) fs.writeFileSync(path.join(logDir, "summary.json"), JSON.stringify(sum, null, 1));
  code = fails.length || ran < repeat ? 1 : 0;
}
console.log(`[guard] 終了コード ${code}、${Math.round((Date.now() - t0) / 1000)} 秒`);
stopIfHung("終わった後");
process.exit(code);
