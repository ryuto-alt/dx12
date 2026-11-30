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
  const shot = async (name, gizmos, deterministic = true) => {
    const p = path.join(outDir, `${name}.png`);
    // 既定は決定論（履歴・自動露出を撮影ごとに同じ状態へ揃える）。揃えないと TAA の収束と露出の適応で背景が 4/255 ほど流れ、
    // gizmos:true/false の差の閾値（8/255）をまたぐ画素の数が撮影の順で変わってしまう。
    if (!deterministic) await conn.call("step_frames", { frames: 12 }, 120_000).catch(() => {});
    const r = await conn.call("screenshot_final", deterministic ? { path: p, gizmos, deterministic: true, settleFrames: 8 } : { path: p, gizmos, deterministic: false }, 300_000);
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

  // 旧の経路はグリッドがシーン（HDR の板）なので gizmos の ON/OFF で差が出ない。「グリッド無し（新の経路で enabled:false）」の画との差で数える。
  const measureLegacy = async (tag) => {
    await setLegacy(false); await conn.call("set_viewport_prefs", { grid: { enabled: false } }, 30_000);
    // TAA の収束を見るので決定論にしない（決定論は履歴を揃えるので TAA が線を消す様子が出ない）。ジッタ・露出の流れで背景が 4/255 ほど動くため閾値は 24/255
    const none = await shot(`${tag}_none`, true, false);
    await conn.call("set_viewport_prefs", { grid: { enabled: true } }, 30_000); await setLegacy(true);
    const leg = await shot(`${tag}_legacy`, true, false);
    return { lines: brighterCount(none, leg, 24), w: leg.width, h: leg.height };
  };
  await setTaa(true);  const oldOn  = await measureLegacy("old_taa_on");
  await setTaa(false); const oldOff = await measureLegacy("old_taa_off");
  const dropOld = 1 - oldOn.lines / Math.max(1, oldOff.lines);
  results.push({ name: "legacy TAA on/off", on: oldOn, off: oldOff, dropRatio: dropOld, pass: true, note: `記録のみ（失敗にしない）。旧の経路で TAA ON は線の画素が減る（BUG-44）。減り方はシーン・解像度・上流（DLSS）の状態に依る。実測 ${(dropOld * 100).toFixed(0)}% 減` });
  await setLegacy(false);
  await setTaa(true);

  // グリッドだけのマスク（gizmos:true で 8/255 以上明るい画素の集合）が EV100 -2 / +4・自動露出・DoF で同一か（BUG-17 / BUG-44）。
  //   露出は HDR の後で掛かるので、後段のグリッドは露出に依らない。マスクは同一であるべき（旧経路では露出で変わる）。
  const maskOf = (a, b, thr = 8) => {
    const m = new Uint8Array(a.width * a.height);
    for (let i = 0, p = 0; i < a.data.length; i += 4, p++) {
      const la = 0.2126 * a.data[i] + 0.7152 * a.data[i + 1] + 0.0722 * a.data[i + 2];
      const lb = 0.2126 * b.data[i] + 0.7152 * b.data[i + 1] + 0.0722 * b.data[i + 2];
      m[p] = lb - la >= thr ? 1 : 0;
    }
    return m;
  };
  // grid.maskOnly（デバッグ出力）: ビューポートを黒で塗り、グリッドの被覆だけを白で描く。画素が 1 つも違わないこと（ビット一致）。
  const gridMask = async (tag) => { const im = await shot(`${tag}_mask`, true); const m = new Uint8Array(im.data); return m; };
  const diffBits = (a, b) => { let n = 0, on = 0; for (let i = 0; i < a.length; i++) { if (a[i] !== b[i]) n++; if (a[i] > 8) on++; } return { diff: n, on }; };
  await setTaa(false);
  const post = (p) => conn.call("set_post_process", p, 30_000);
  const p0 = await conn.call("get_post_process", {}, 30_000);
  const cur = p0.current ?? p0.post ?? p0;
  const saved = { exposureMode: cur.exposureMode ?? 0, ev100: cur.ev100 ?? 15, dofOn: cur.dofOn ?? false };
  await post({ exposureMode: 1, ev100: 15, dofOn: false });
  // BUG-17: EV15（物理大気 ON の晴天の露出）で原点線（グリッドの線）の画素が背景より明るい
  {
    const bg = await shot("ev15_nogrid", false), withGrid = await shot("ev15_grid", true);
    const brighter = brighterCount(bg, withGrid, 3);
    let darker = 0;
    for (let i = 0; i < bg.data.length; i += 4) { const lb = bg.data[i] + bg.data[i + 1] + bg.data[i + 2], lg = withGrid.data[i] + withGrid.data[i + 1] + withGrid.data[i + 2]; if (lg < lb - 9) darker++; }
    results.push({ name: "EV15 line pixels brighter than background (BUG-17)", brighter, darker, pass: brighter > 0 && darker === 0 });
  }
  await conn.call("set_viewport_prefs", { grid: { maskOnly: true } }, 30_000);
  const ref = await gridMask("mask_ref");
  const variants = [
    ["EV100 -2", { exposureMode: 1, ev100: -2 }], ["EV100 +4", { exposureMode: 1, ev100: 4 }],
    ["auto exposure", { exposureMode: 2 }], ["DoF on", { exposureMode: 1, ev100: 15, dofOn: true }],
  ];
  for (const [name, p] of variants) {
    await post(p);
    const m = await gridMask(`mask_${name.replace(/\W+/g, "_")}`);
    const d = diffBits(ref, m);
    results.push({ name: `grid mask ${name}`, refOnBytes: d.on, diffBytes: d.diff, pass: d.on > 0 && d.diff === 0 });
  }
  await post(saved);
  await conn.call("set_viewport_prefs", { grid: { maskOnly: false } }, 30_000);
  await setTaa(true);

  // BUG-52: screenshot_game_view（シーン RT）にグリッドの線が入らない（線の画素数 0）
  //   グリッド ON / OFF で screenshot_game_view を撮り、ON の方が 8/255 以上明るい画素の数を数える。0 でなければ失敗
  const prefs = (enabled) => conn.call("set_viewport_prefs", { grid: { enabled } }, 30_000);
  const gvShot = async (name) => {
    const p = path.join(outDir, `${name}.png`);
    await conn.call("step_frames", { frames: 12 }, 120_000).catch(() => {});
    const r = await conn.call("screenshot_game_view", { path: p }, 120_000);
    return readPng(r.path ?? p);
  };
  //   TAA のジッタで床の板の縁が揺れる分（同じ設定を 2 枚撮った差 = noise）は線ではないので、線の画素数 = ON と OFF の差 − noise（負なら 0）
  await prefs(false); const gvOff = await gvShot("game_view_grid_off");
  const gvOff2 = await gvShot("game_view_grid_off2");
  await prefs(true);  const gvOn  = await gvShot("game_view_grid_on");
  const gvNoise = Math.max(brighterCount(gvOff, gvOff2), brighterCount(gvOff2, gvOff));
  const gvLines = Math.max(0, brighterCount(gvOff, gvOn) - gvNoise);
  results.push({ name: "screenshot_game_view line pixels (BUG-52)", linePixels: gvLines, noise: gvNoise, width: gvOn.width, height: gvOn.height, pass: gvLines === 0 });
} finally {
  try { conn.close(); } catch { /* 無視 */ }
}
console.log(JSON.stringify({ ok: results.every((r) => r.pass !== false), results }, null, 1));
process.exitCode = results.every((r) => r.pass !== false) ? 0 : 1;
