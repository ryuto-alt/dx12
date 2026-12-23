// 「自動」の段の重さを、この PC の GPU で測る 1 本（メインPC の夜間枠用。所要の目安 10 分前後、15 分に収まらない回は始めない）。
//   node tools/bench/gfx_night.mjs --out <フォルダ> [--game <MidnightLive のフォルダ>] [--exe <path>] [--other epic]
// 「自動」のままと、段を --other に固定したとき（DX12E_QUALITY_TIER）を A B B A の順に測り、シーンごとに GPU の p50 / p95 / p99・VRAM・差を
// <out>/gfx_night.json の 1 本にまとめる。RTX 5060 なら「自動」は epic_plus になり、epic との差が DLAA の重さになる。
// --game は読むだけ（一時フォルダへ写して開き、終わったら消す）。省けば 5 シーン。窓・音は出さない（--headless）。
// ほかのエンジンが動いているか GPU が使われていれば測らない（終了コード 4）。
// --uncap: FPS の上限を外して測る。上限つきだと、余裕がある場面で GPU のクロックが下がり、時間が長めに・差が小さめに出る（設定どうしの比較はこちらで）。
// --dred: DRED を有効にする（5000 体の場面で GPU が止まったとき、どのパスかを残す。計測値は少し重くなる。A と B は同じ条件）。
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { spawnSync } from "node:child_process";
import { fileURLToPath } from "node:url";
import { sleep } from "./lib/engine.mjs";
import { runningEngines } from "./gfx_ladder.mjs";

const arg = (k, d) => { const i = process.argv.indexOf(`--${k}`); return i > 0 ? process.argv[i + 1] : d; };
const out = path.resolve(arg("out", "gfx_night")), game = arg("game", null), exe = arg("exe", null), other = arg("other", "epic"), uncap = process.argv.includes("--uncap"), dred = process.argv.includes("--dred");
const LIMIT_MS = 15 * 60_000, t0 = Date.now(), left = () => LIMIT_MS - (Date.now() - t0);
const LADDER = fileURLToPath(new URL("./gfx_ladder.mjs", import.meta.url));
const mean = (a) => { const v = a.filter(Number.isFinite); return v.length ? Math.round(v.reduce((s, x) => s + x, 0) / v.length * 100) / 100 : null; };
fs.mkdirSync(out, { recursive: true });
const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "gfx-night-"));
const scenes = ["sc1_yard", "sc1_yard+weather", "core_new_scene_epic", "heavy_crowd5000", "heavy_props5000"];
const runs = [];
let code = 0, stop = null, longest = 0;
try {
  const extra = [];
  if (game) {
    const skip = new Set(["build", ".git", "docs", "art"].map((d) => path.join(path.resolve(game), d)));
    fs.cpSync(path.resolve(game), path.join(tmp, "game"), { recursive: true, filter: (f) => !skip.has(f) });
    fs.writeFileSync(path.join(tmp, "extra.json"), JSON.stringify([{ id: "game_indoor", project: path.join(tmp, "game"), scene: "scenes/v7_proto.json", inPlace: true, camera: { position: [-9, 1.6, -0.2], target: [6, 1.3, -1.2] } }]));
    extra.push("--extra", path.join(tmp, "extra.json")); scenes.push("game_indoor");
  }
  for (const [i, tier] of [null, other, other, null].entries()) {
    if (left() < Math.max(60_000, longest * 1.1)) {   // 途中で殺すとエンジンが残るので、収まる見込みが無ければ次を始めない
      stop = "15 分に収まらないので、残りを始めなかった"; break; }
    for (let k = 0; k < 10 && (await runningEngines())?.length && i; k++) await sleep(1500);   // 直前の自分のエンジンが消えるまで
    const json = path.join(tmp, `run${i}.json`), env = { ...process.env };
    delete env.DX12E_QUALITY_TIER;
    if (tier) env.DX12E_QUALITY_TIER = tier;
    console.log(`#### ${i + 1}/4 ${tier ? `段を ${tier} に固定` : "自動"} ${new Date().toISOString()}`);
    const began = Date.now(), r = spawnSync(process.execPath, [LADDER, "--what", "presets", "--presets", "auto", "--rounds", "2", "--frames", "240", ...(uncap ? ["--uncap"] : []), ...(dred ? ["--dred"] : []), "--scenes", scenes.join(","), "--json", json, ...extra, ...(exe ? ["--exe", exe] : []),
      ...(i < 2 ? ["--shots", path.join(out, tier ?? "auto"), "--live-shots"] : [])], { stdio: "inherit", env, windowsHide: true });
    longest = Math.max(longest, Date.now() - began);
    if (r.status !== 0) { code = r.status ?? 1; stop = `${i + 1} 回目が終了コード ${r.status} で終わった`; break; }
    runs.push({ tier: tier ?? "auto", ...JSON.parse(fs.readFileSync(json, "utf8")) });
  }
} catch (e) { code = 1; stop = String(e.stack ?? e); }
finally { for (let i = 0; i < 10; i++) { try { fs.rmSync(tmp, { recursive: true, force: true }); break; } catch { await sleep(500); } } }

// 1 つの表へ: シーン → { auto, <other>, 差 }
const summary = {};
for (const id of scenes) {
  const pick = (tier) => {
    const l = runs.filter((r) => r.tier === tier).map((r) => r.results.find((x) => x.scene === id)?.presets?.auto).filter(Boolean);
    return l.length ? { tier: l[0].tier ?? null, quality: l[0].quality, render: l[0].render, runs: l.length, gpuP50Ms: mean(l.map((x) => x.gpuP50Ms)), gpuP95Ms: mean(l.map((x) => x.gpuP95Ms)), gpuP99Ms: mean(l.map((x) => x.gpuP99Ms)),
      frameP95Ms: mean(l.map((x) => x.frameP95Ms)), vramMB: mean(l.map((x) => x.vramMB)), p95Runs: l.flatMap((x) => x.p95Runs), passes: l[0].passes } : null;
  };
  const a = pick("auto"), b = pick(other);
  summary[id] = { auto: a, [other]: b, diff: a && b ? Object.fromEntries(["gpuP50Ms", "gpuP95Ms", "gpuP99Ms", "vramMB"].map((k) => [k, mean([a[k] - b[k]])])) : null };
  if (a) console.log(id.padEnd(20), `自動[${a.tier} ${a.quality}] p50 ${a.gpuP50Ms} p95 ${a.gpuP95Ms} p99 ${a.gpuP99Ms} VRAM ${a.vramMB}`, b ? `/ ${other}[${b.quality}] p95 ${b.gpuP95Ms} / 差 p50 ${summary[id].diff.gpuP50Ms} p95 ${summary[id].diff.gpuP95Ms}` : "");
}
const file = path.join(out, "gfx_night.json");
fs.writeFileSync(file, JSON.stringify({ tool: "gfx_night", uncap, dred, when: new Date(t0).toISOString(), seconds: Math.round((Date.now() - t0) / 1000), complete: runs.length === 4, stop, gpu: runs[0]?.results?.[0]?.contention?.[0]?.smi ?? null, summary, runs }, null, 1));
console.log(`${stop ? `途中まで: ${stop}\n` : ""}JSON: ${file}`);
process.exit(code);
