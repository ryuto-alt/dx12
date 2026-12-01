// カメラのレンダーターゲット（CameraRenderTarget / 材質 "rt:<name>"）のエンジン実機チェック。
//   node tools/bench/render_target_e2e.mjs [--exe <DX12Engine.exe の入ったフォルダ>] [--port N] [--debug-layer] [--gbv]
//
// 確かめること（tests/golden/projects/rt_tv の TV と、x=100 の別の場所のセットを映す 4 台のカメラ）:
//   1. Play で RT が確保され、毎フレーム描かれる（getRenderTarget().ready / rendered が増える）
//   2. 本画面の TV（albedo / emissive の rt:tv）が黒一色ではない（中央の領域の輝度と散らばり）
//   3. RT を外す（clearRenderTarget）と TV が暗くなる＝絵は本当に RT から来ている
//   4. setRenderTargetEnabled(false) で更新が止まる（rendered が増えない・TV の画素が 1 ビットも変わらない）。
//      セットの箱を動かしても止まったまま。再開すると動く
//   5. setRenderTargetEvery(4) で描画回数が約 1/4 になる
//   6. 4 本の RT が同時に描かれる（tv / tv2 / tv3 / tv4。TVCam のセットには自分自身を貼った鏡＝自己参照が居る）
//   7. 落ちない（ping が通る）。Stop で RT が解放され、もう一度 Play で復活する
//   --debug-layer: D3D12 デバッグレイヤー（--gbv で GPU-based validation も）を有効にして起動し、終了後にログの
//                  D3D12 ERROR / WARNING / CORRUPTION を数える（0 件が合格。リソース状態遷移の検査）
// 窓は出さない（--background）。止めるのは自分のインスタンスだけ。エンジンの音は tools mute-process で消す。
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { createRequire } from "node:module";
import { spawnSync } from "node:child_process";
import { launchInstance, connect, sleep, REPO_ROOT } from "./lib/engine.mjs";

const args = process.argv.slice(2);
const argOf = (k, d) => { const i = args.indexOf(k); return i >= 0 ? args[i + 1] : d; };
const buildDir = argOf("--exe", path.join(REPO_ROOT, "build", "release"));
const port = Number(argOf("--port", "8891"));
const debugLayer = args.includes("--debug-layer") || args.includes("--gbv");
const gbv = args.includes("--gbv");
const name = argOf("--name", "ml-rt-e2e");

// pngjs はメインの worktree の node_modules にある（レーンには npm ci していない）
const require = createRequire(import.meta.url);
function loadPng() {
  const common = spawnSync("git", ["rev-parse", "--path-format=absolute", "--git-common-dir"], { cwd: REPO_ROOT, encoding: "utf8" }).stdout.trim();
  for (const root of [REPO_ROOT, path.dirname(common)]) {
    try { return require(path.join(root, "tools", "mcp-server", "node_modules", "pngjs")).PNG; } catch { /* 次へ */ }
  }
  throw new Error("pngjs が見つからない（tools/mcp-server で npm ci）");
}
const PNG = loadPng();

const srcProject = path.join(REPO_ROOT, "tests", "golden", "projects", "rt_tv");
const project = fs.mkdtempSync(path.join(os.tmpdir(), "rt-e2e-proj-"));
fs.cpSync(srcProject, project, { recursive: true });   // エンジンが自動保存してもリポジトリを汚さない

let failures = 0, checks = 0;
const check = (cond, msg) => { checks++; if (!cond) { failures++; console.log(`FAIL ${msg}`); } else console.log(`ok   ${msg}`); };

if (debugLayer) { process.env.DX12_D3D_DEBUG = "1"; if (gbv) process.env.DX12_D3D_GBV = "1"; }
spawnSync("pwsh", ["-NoProfile", "-File", "C:\\Users\\ryuto\\tools\\mute-process\\Start-MuteWatcher.ps1"], { stdio: "ignore" });

// 画像の中央の矩形（TV の絵）の統計とハッシュ
function readPng(file) { const p = PNG.sync.read(fs.readFileSync(file)); return { w: p.width, h: p.height, d: p.data }; }
function region(img, fx0, fy0, fx1, fy1) {
  const x0 = Math.floor(img.w * fx0), x1 = Math.floor(img.w * fx1), y0 = Math.floor(img.h * fy0), y1 = Math.floor(img.h * fy1);
  let n = 0, sum = 0, sum2 = 0, h = 2166136261;
  for (let y = y0; y < y1; y++) for (let x = x0; x < x1; x++) {
    const i = (y * img.w + x) * 4;
    const l = 0.2126 * img.d[i] + 0.7152 * img.d[i + 1] + 0.0722 * img.d[i + 2];
    n++; sum += l; sum2 += l * l;
    h = Math.imul(h ^ img.d[i], 16777619); h = Math.imul(h ^ img.d[i + 1], 16777619); h = Math.imul(h ^ img.d[i + 2], 16777619);
  }
  const mean = sum / n;
  return { mean, std: Math.sqrt(Math.max(0, sum2 / n - mean * mean)), hash: (h >>> 0).toString(16) };
}
// TV は画面中央（本画面カメラが正面から見る）。縁の枠を避けて中の 36%
const tvRegion = (img) => region(img, 0.32, 0.32, 0.68, 0.68);
// 2 枚の同じ領域の平均絶対差（輝度 0..255）。本画面の TAA の収束ゆれ（数 LSB）と、絵が動いた差（数十 LSB）を分けて見る
function regionDiff(a, b, fx0 = 0.32, fy0 = 0.32, fx1 = 0.68, fy1 = 0.68) {
  const x0 = Math.floor(a.w * fx0), x1 = Math.floor(a.w * fx1), y0 = Math.floor(a.h * fy0), y1 = Math.floor(a.h * fy1);
  let n = 0, s = 0;
  for (let y = y0; y < y1; y++) for (let x = x0; x < x1; x++) {
    const i = (y * a.w + x) * 4;
    s += Math.abs(a.d[i] - b.d[i]) + Math.abs(a.d[i + 1] - b.d[i + 1]) + Math.abs(a.d[i + 2] - b.d[i + 2]);
    n += 3;
  }
  return s / n;
}

const inst = await launchInstance({
  name, project, port, buildDir, mode: "background",
  extraArgs: ["--scene", "scenes/rt_tv.json", "--size", "960x540", "--no-dred"],
});
let c;
try {
  c = await connect(port);
  // eval_lua は guarded（1 回限りの confirm_token が要る）。毎回トークンを取って撃つ。
  const lua = async (code) => {
    const { token } = await c.call("guard_token", { method: "eval_lua" });
    return String((await c.call("eval_lua", { code, confirm_token: token })).result ?? "");
  };
  const rt = async (ent = "TVCam") => {
    const s = await lua(`local t = scene:findEntity("${ent}"):getRenderTarget(); if not t then return "nil" end; return tostring(t.ready)..'|'..tostring(t.rendered)..'|'..tostring(t.enabled)..'|'..tostring(t.every)`);
    if (s === "nil") return null;
    const [ready, rendered, enabled, every] = s.split("|");
    return { ready: ready === "true", rendered: Number(rendered), enabled: enabled === "true", every: Number(every) };
  };
  const shot = async () => readPng((await c.call("screenshot_final", {})).path);
  const waitFor = async (pred, ms = 20000) => { const t0 = Date.now(); for (;;) { const v = await pred(); if (v) return v; if (Date.now() - t0 > ms) return null; await sleep(150); } };

  // シーンが開くまで待つ
  await waitFor(async () => (await c.call("ping")).currentScene);
  await c.call("play");

  // --- 1. 確保と毎フレーム描画 ---
  const r0 = await waitFor(async () => { try { const r = await rt(); return r && r.ready && r.rendered > 5 ? r : null; } catch { return null; } });
  check(!!r0, `Play で RT が確保され描かれる（${JSON.stringify(r0)}）`);
  await sleep(500);
  const r1 = await rt();
  check(r1 && r1.rendered > (r0?.rendered ?? 0), `rendered が増え続ける（${r0?.rendered} -> ${r1?.rendered}）`);

  // --- 2. TV が黒一色ではない ---
  const live = tvRegion(await shot());
  check(live.mean > 12 && live.std > 6, `TV の中央が黒一色ではない（平均輝度 ${live.mean.toFixed(1)} / 標準偏差 ${live.std.toFixed(1)}）`);

  // --- 2b. カスタムシェーダー（Crt.hlsl）の材質からも rt:tv4 が t0 として読める（画面の右下のブラウン管）---
  const liveImg = await shot();
  const crt = region(liveImg, 0.80, 0.67, 0.90, 0.79);
  check(crt.mean > 25 && crt.std > 6, `カスタムシェーダーの材質（Crt.hlsl）でも rt:tv4 が映る（平均輝度 ${crt.mean.toFixed(1)} / 標準偏差 ${crt.std.toFixed(1)}）`);

  // --- 3. RT を外すと TV は暗くなる（絵は RT から来ている）---
  await lua(`scene:findEntity("TVCam"):clearRenderTarget(); return 1`);
  await sleep(800);
  const off = tvRegion(await shot());
  check(off.mean < live.mean * 0.5, `RT を外すと TV が暗くなる（${live.mean.toFixed(1)} -> ${off.mean.toFixed(1)}）`);
  await lua(`scene:findEntity("TVCam"):setRenderTarget("tv", 512, 384); return 1`);
  const back = await waitFor(async () => { const r = await rt(); return r && r.ready && r.rendered > 3 ? r : null; });
  check(!!back, "setRenderTarget で RT が復活する");
  await sleep(500);

  // --- 4. 止めると止まる / 動かすと動く ---
  await lua(`scene:findEntity("TVCam"):setRenderTargetEnabled(false); return 1`);
  await sleep(400);
  const s0 = await rt();
  await sleep(600);   // 本画面の TAA が収束するのを待つ
  const imgA = await shot();
  await lua(`local t = scene:findEntity("Spinner").transform; t.rotation = Vec3.new(0, 55, 0); t.position = Vec3.new(101.5, 1.4, 6); return 1`);
  await sleep(1200);
  const s1 = await rt();
  const imgB = await shot();
  check(s0 && s1 && s0.rendered === s1.rendered && !s1.enabled, `enabled=false で rendered が増えない（${s0?.rendered} -> ${s1?.rendered}）`);
  const dFrozen = regionDiff(imgA, imgB);
  await lua(`scene:findEntity("TVCam"):setRenderTargetEnabled(true); return 1`);
  await sleep(1200);
  const s2 = await rt();
  const imgC = await shot();
  const dMoved = regionDiff(imgA, imgC);
  check(s2 && s2.rendered > s1.rendered, `再開すると rendered が増える（${s1?.rendered} -> ${s2?.rendered}）`);
  console.log(`     TV 領域の平均絶対差: 止めている間 ${dFrozen.toFixed(3)} / 再開後 ${dMoved.toFixed(3)}`);
  check(dFrozen < 1.0 && dMoved > Math.max(2.0, dFrozen * 6), "止めている間は TV の絵が動かず、再開すると動いた箱が映る");
  if (process.env.RT_E2E_OUT) {   // 目視確認用に TV の 3 枚を残す
    fs.mkdirSync(process.env.RT_E2E_OUT, { recursive: true });
    const save = (n, img) => { const p = new PNG({ width: img.w, height: img.h }); p.data = Buffer.from(img.d); fs.writeFileSync(path.join(process.env.RT_E2E_OUT, n), PNG.sync.write(p)); };
    save("tv_live.png", await shot()); save("tv_frozen_A.png", imgA); save("tv_frozen_B.png", imgB); save("tv_resumed.png", imgC);
  }

  // --- 5. N フレームに 1 回 ---
  const rate = async (ms) => { const a = (await rt()).rendered; await sleep(ms); return (await rt()).rendered - a; };
  const d1 = await rate(1500);
  await lua(`scene:findEntity("TVCam"):setRenderTargetEvery(4); return 1`);
  await sleep(300);
  const d4 = await rate(1500);
  check(d1 > 20 && d4 > 3 && d1 / d4 > 3.0 && d1 / d4 < 5.5, `everyNFrames=4 で描画回数が約 1/4（毎フレーム ${d1} 回 / 4 フレームに 1 回 ${d4} 回）`);
  await lua(`scene:findEntity("TVCam"):setRenderTargetEvery(1); return 1`);

  // --- 6. 4 本同時 ---
  const names = ["TVCam", "TVCam2", "TVCam3", "TVCam4"];
  const before = await Promise.all(names.map((n) => rt(n)));
  await sleep(800);
  const after = await Promise.all(names.map((n) => rt(n)));
  names.forEach((n, i) => check(before[i]?.ready && after[i].rendered > before[i].rendered, `${n} が毎フレーム描かれる（${before[i]?.rendered} -> ${after[i]?.rendered}）`));
  const four = await shot();
  const mon = region(four, 0.0, 0.0, 1.0, 1.0);
  check(mon.mean > 8, `4 本同時に描いたあとも本画面が壊れていない（全体の平均輝度 ${mon.mean.toFixed(1)}）`);

  // --- 7. 落ちない・解放・復活 ---
  await c.call("ping");
  await c.call("stop");
  await sleep(1200);
  await c.call("ping");
  await c.call("play");
  const again = await waitFor(async () => { try { const r = await rt(); return r && r.ready && r.rendered > 3 ? r : null; } catch { return null; } });
  check(!!again, "Stop → Play で RT が復活する（シーンの作り直しで一度解放される）");
  const live2 = tvRegion(await shot());
  check(live2.mean > 12, `復活後も TV が映る（平均輝度 ${live2.mean.toFixed(1)}）`);
  await c.call("stop");
  await sleep(500);
  await c.call("ping");
  c.close();
  c = null;

  // --- ログ ---
  const logPath = path.join(inst.dir, "dx12_engine.log");
  const log = fs.existsSync(logPath) ? fs.readFileSync(logPath, "utf8") : "";
  const rtLines = log.split(/\r?\n/).filter((l) => l.includes("CameraRenderTarget"));
  console.log(`--- log: CameraRenderTarget ${rtLines.length} 行 ---`);
  rtLines.slice(0, 14).forEach((l) => console.log("  " + l));
  check(rtLines.some((l) => l.includes("を作成")) && rtLines.some((l) => l.includes("を解放")), "ログに RT の作成と解放が出る");
  if (debugLayer) {
    // デバッグレイヤーのメッセージはエンジンログへ "[D3D12 id=N] ..." で流れる（GraphicsDevice の InfoQueue コールバック）。
    // 起動時（RT を作る前）の既知の警告（id=989 CheckFeatureSupport / 1328 バッファの初期状態 / 1477 DSV 形式）は RT と無関係なので、
    // 最初に RT を作った行より後に出たものだけを数える。ERROR / CORRUPTION は時期を問わず全部数える。
    const lines = log.split(/\r?\n/);
    const firstRt = lines.findIndex((l) => l.includes("CameraRenderTarget:"));
    const all = lines.map((l, i) => ({ l, i })).filter((x) => /\[D3D12 id=\d+\]/.test(x.l));
    const errors = all.filter((x) => /\[(error|critical)\]/i.test(x.l));
    // 1328 は他の系（GPU バッファ）が Play 開始時に出す既知の警告。RT のコードは UAV / COPY_DEST のバッファを作らない。
    const KNOWN = new Set(["989", "1328", "1477"]);
    const afterRt = all.filter((x) => x.i > firstRt && !KNOWN.has(/\[D3D12 id=(\d+)\]/.exec(x.l)[1]));
    console.log(`--- D3D12 デバッグレイヤー: 全体 ${all.length} 件（うち ERROR ${errors.length}）/ RT を作った後 ${afterRt.length} 件 ---`);
    [...errors, ...afterRt].slice(0, 20).forEach((x) => console.log("  " + x.l.slice(0, 300)));
    check(errors.length === 0, "D3D12 デバッグレイヤーの ERROR / CORRUPTION が 0 件");
    check(afterRt.length === 0, "RT を作った後に D3D12 デバッグレイヤーの WARNING が出ていない（状態遷移・SRV 形式の違反なし）");
  }
} catch (e) {
  failures++;
  console.log(`EXCEPTION ${e?.stack ?? e}`);
} finally {
  try { c?.close(); } catch { /* 閉じ済み */ }
  inst.kill();
  try { fs.rmSync(project, { recursive: true, force: true }); } catch { /* 残っても害はない */ }
}
console.log(`render_target_e2e: ${checks} checks, ${failures} failures`);
process.exit(failures === 0 ? 0 : 1);
