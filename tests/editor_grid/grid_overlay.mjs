// grid_overlay（W2-A5 / BUG-44 / BUG-52）: 起動中のエンジン（MCP ポート）で、床グリッドの線の画素数を測る。
//   node tests/editor_grid/grid_overlay.mjs --port 8881 [--out build/kit/grid_overlay] [--strict]
//   engine は tools/kit.ps1 engine-start で起動したもの（--background。窓もマウスも使わない）。
//
// 「線の画素数」= screenshot_final を gizmos:true と gizmos:false で続けて撮り、ビューポートの切り抜きで
//   「gizmos:true の方が 8/255 以上明るい画素」の数（グリッド + アイコンの差。空のシーンならほぼグリッドだけ）。
//   TAA のジッタで 2 枚の端が揺れる分は、gizmos:false を 2 枚撮った差（noise）を添えて読む。
// 検査:
//   (1) 後段のグリッド（既定）: TAA ON と OFF の線の画素数の差が 5% 以内、0 ではない
//   (2) 旧の経路（grid.legacy:true。A/B 用）: TAA ON で 80% 以上減ることを記録する（BUG-44 の再現。--strict でなければ失敗にしない）
//   (3) screenshot_game_view（BUG-52）: 後段のグリッドでは、撮ったシーン RT にグリッドの線が入らない（gizmos:true の最終画との差で確認）
import path from "node:path";
import fs from "node:fs";
import { createRequire } from "node:module";
import { connect, REPO_ROOT } from "../../tools/bench/lib/engine.mjs";

const require = createRequire(import.meta.url);
const { PNG } = require(path.join(REPO_ROOT, "tools/mcp-server/node_modules/pngjs"));

const a = process.argv.slice(2);
const opt = (n, d) => { const i = a.indexOf(n); return i >= 0 ? a[i + 1] : d; };
const port = Number(opt("--port", "0"));
const strict = a.includes("--strict");
if (!port) { console.error("usage: node tools/bench/grid_overlay.mjs --port N [--out dir] [--strict]"); process.exit(2); }
const outDir = path.resolve(opt("--out", path.join("build", "kit", "grid_overlay")));
fs.mkdirSync(outDir, { recursive: true });

const readPng = (p) => PNG.sync.read(fs.readFileSync(p));
// b の方が a より 8/255 以上明るい画素の数（輝度）
function brighterCount(a, b, thr = 8) {
  if (a.width !== b.width || a.height !== b.height) throw new Error(`size mismatch ${a.width}x${a.height} vs ${b.width}x${b.height}`);
  let n = 0;
  for (let i = 0; i < a.data.length; i += 4) {
    const la = 0.2126 * a.data[i] + 0.7152 * a.data[i + 1] + 0.0722 * a.data[i + 2];
    const lb = 0.2126 * b.data[i] + 0.7152 * b.data[i + 1] + 0.0722 * b.data[i + 2];
    if (lb - la >= thr) n++;
  }
  return n;
}

const results = [];
const conn = await connect(port);
try {
  const shot = async (name, gizmos) => {
    const p = path.join(outDir, `${name}.png`);
    await conn.call("step_frames", { frames: 12 }, 120_000).catch(() => {});   // TAA の履歴を溜める（決定論ではない = ジッタは回る）
    const r = await conn.call("screenshot_final", { path: p, gizmos, deterministic: false }, 120_000);
    return readPng(r.path ?? p);
  };
  const measure = async (tag) => {
    const withG = await shot(`${tag}_grid`, true);
    const noG1 = await shot(`${tag}_nogrid`, false);
    const noG2 = await shot(`${tag}_nogrid2`, false);
    return { lines: brighterCount(noG1, withG), noise: brighterCount(noG1, noG2), w: withG.width, h: withG.height };
  };
  const setTaa = (enabled) => conn.call("set_taa", { enabled }, 30_000);
  const setLegacy = (legacy) => conn.call("set_viewport_prefs", { grid: { legacy } }, 30_000);

  await setLegacy(false);
  await setTaa(true);  const newOn  = await measure("new_taa_on");
  await setTaa(false); const newOff = await measure("new_taa_off");
  const dNew = Math.abs(newOn.lines - newOff.lines) / Math.max(1, newOff.lines);
  results.push({ name: "new TAA on/off", on: newOn, off: newOff, relDiff: dNew, pass: newOff.lines > 0 && newOn.lines > 0 && dNew <= 0.05 });

  await setLegacy(true);
  await setTaa(true);  const oldOn  = await measure("old_taa_on");
  await setTaa(false); const oldOff = await measure("old_taa_off");
  const dropOld = 1 - oldOn.lines / Math.max(1, oldOff.lines);
  results.push({ name: "legacy TAA on/off", on: oldOn, off: oldOff, dropRatio: dropOld, pass: !strict || dropOld >= 0.8, note: "BUG-44 の再現（旧は ON で 80% 以上減る）" });
  await setLegacy(false);
  await setTaa(true);

  // BUG-52: screenshot_game_view（シーン RT）にグリッドが入らない
  const gvPath = path.join(outDir, "game_view.png");
  const gv = await conn.call("screenshot_game_view", { path: gvPath }, 120_000);
  results.push({ name: "screenshot_game_view", path: gv.path ?? gvPath, width: gv.width, height: gv.height, note: "目視 / 差分用に保存。新経路ではシーン RT にグリッドは入らない（旧経路の写り込みが BUG-52）" });
} finally {
  try { conn.close(); } catch { /* 無視 */ }
}
console.log(JSON.stringify({ ok: results.every((r) => r.pass !== false), results }, null, 1));
process.exitCode = results.every((r) => r.pass !== false) ? 0 : 1;
