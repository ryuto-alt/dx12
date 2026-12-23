// 動的解像度（DRS）の実機チェックと計測。
//   node tools/bench/drs_e2e.mjs [--exe <DX12Engine.exe の入ったフォルダ>] [--port N] [--modes taau,dlss] [--target ms]
//                                [--shots] [--debug-layer] [--quick]
//
// 同じプロセスの中で測って差を見る（ほかのエンジンが GPU を使っていても比べられるように）:
//   1. 段階ごとの GPU 時間（倍率を固定）
//   2. OFF → ON → OFF → ON の交互で GPU p95
//   3. 重い設定へ急に切り替え: 下げ始めるまでのフレーム数、落ち着いた後の p95、軽くした後に上限へ戻るか
//   4. 切り替えのフレームと、切り替えの無いフレームの差（CPU / GPU）
//   5. DLSS の機能の作成回数（倍率の変更で増えない）と RT のヒープの大きさ
//   --shots:       OFF / 固定した倍率 / 切り替え直後（静止と、カメラを動かしながら）の最終画像を <インスタンス>/drs_shots へ書く
//   --debug-layer: D3D12 デバッグレイヤーの ERROR を数える（計測値は使わない）
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { spawnSync } from "node:child_process";
import { readPng } from "./golden.mjs";
import { launchInstance, connect, sleep, REPO_ROOT } from "./lib/engine.mjs";

const args = process.argv.slice(2);
const argOf = (k, d) => { const i = args.indexOf(k); return i >= 0 ? args[i + 1] : d; };
const buildDir = argOf("--exe", path.join(REPO_ROOT, "build", "release"));
const port = Number(argOf("--port", "8897"));
const modes = argOf("--modes", "taau,dlss").split(",");
const debugLayer = args.includes("--debug-layer"), quick = args.includes("--quick") || debugLayer, shots = args.includes("--shots");
if (debugLayer) process.env.DX12_D3D_DEBUG = "1";

const project = fs.mkdtempSync(path.join(os.tmpdir(), "drs-e2e-proj-"));
fs.cpSync(path.join(REPO_ROOT, "tests", "golden", "projects", "showcase", "sc1_yard"), project, { recursive: true });

// GPU の枠を超えない: --max-sec を過ぎたら途中でも止める（launchInstance の exit ハンドラが自分のエンジンだけを落とす）
const maxSec = Number(argOf("--max-sec", "600"));
setTimeout(() => { console.log(`時間切れ（${maxSec} 秒）で中断`); report(); process.exit(3); }, maxSec * 1000).unref();

let failures = 0, layerOn = false;
const check = (ok, msg) => { if (!ok) failures++; console.log(`${ok ? "ok  " : "FAIL"} ${msg}`); };
const sorted = (a) => [...a].sort((x, y) => x - y);
const pct = (a, p) => { const s = sorted(a); return s.length ? s[Math.min(s.length - 1, Math.ceil(p * s.length) - 1)] : NaN; };
const med = (a) => pct(a, 0.5);
const f2 = (v) => Number(v).toFixed(2);

const inst = await launchInstance({ name: "drs-e2e", project, port, buildDir, mode: "background", extraArgs: ["--scene", "scenes/sc1_yard.json", "--no-dred"] });
let c;
// ログのまとめ。途中で落ちても時間切れでも必ず出す
function report() {
  let log = [];
  try { log = fs.readFileSync(path.join(inst.dir, "dx12_engine.log"), "utf8").split(/\r?\n/); } catch { console.log("ログが読めない"); return; }
  if (debugLayer) {
    layerOn = log.some((l) => l.includes("D3D12 Debug Layer enabled")) && log.some((l) => l.includes("D3D12 InfoQueue: メッセージをエンジンログへ"));
    if (!layerOn) console.log("未確認 D3D12 デバッグレイヤーが有効にならなかった（グラフィックス ツールが無い?）。D3D エラーの有無は判断できない");
    const msgs = log.filter((l) => /\[D3D12 id=\d+\]/.test(l));
    const errs = msgs.filter((l) => /\[(error|critical)\]/i.test(l));
    const kinds = {};
    for (const l of msgs) { const id = /\[D3D12 id=\d+\]/.exec(l)[0]; (kinds[id] ??= { n: 0, l }).n++; }
    for (const v of Object.values(kinds)) console.log(`  ${v.n} 件 ${v.l.slice(0, 420)}`);
    if (layerOn) check(errs.length === 0, `D3D12 デバッグレイヤーの ERROR が 0 件（${errs.length}）`);
  }
  log.filter((l) => /動的解像度|DEVICE_REMOVED|device removed|DLSS: 評価に失敗|\[critical\]/i.test(l)).slice(0, 24).forEach((l) => console.log("log " + l.slice(0, 260)));
}
try {
  c = await connect(port);
  for (let i = 0; i < 400; i++) { const p = await c.call("ping"); if (p.currentScene && !p.sceneLoading) break; await sleep(300); }
  await c.call("set_editor_camera", { position: [3.5, 1.5, -4.5], target: [0, 1.0, 0] });
  await c.call("set_view_size", { width: 1920, height: 1080 });
  await sleep(3000);

  // このプロセスの VRAM。命令が無いビルドでは GPU 全体の使用量で代える（交互に測って差だけを見る）
  const vramMB = async () => {
    try { return (await c.call("get_vram_budget")).local.dxgi.usageBytes / 1048576; }
    catch { return Number(spawnSync("nvidia-smi", ["--query-gpu=memory.used", "--format=csv,noheader,nounits"], { encoding: "utf8", windowsHide: true }).stdout); }
  };
  const drs = async (n = 0) => (await c.call("get_render_scale", { drsHistory: n })).drs;
  const set = (p) => c.call("set_render_scale", p);
  const LIGHT = async () => { await c.call("set_ssgi", { enabled: false }); await c.call("set_ssr", { enabled: false }); };
  const HEAVY = async () => { await c.call("set_ssgi", { enabled: true, rayCount: 8, stepCount: 24 }); await c.call("set_ssr", { enabled: true, maxSteps: 128 }); };
  // N フレームぶんの履歴（[frame, gpuMs, scale, intervalMs, fenceWaitMs, switchCpuMs, switched]）を新しく集める
  const collect = async (frames) => {
    const start = (await drs(1)).history?.at(-1)?.[0] ?? 0;
    for (let i = 0; i < 600; i++) {
      const h = (await drs(512)).history.filter((r) => r[0] > start);
      if (h.length >= Math.min(frames, 480)) return h;
      await sleep(100);
    }
    throw new Error("履歴が増えない（描画が止まっている?）");
  };
  const waitActive = async (want) => { for (let i = 0; i < 200; i++) { const d = await drs(); if (d.active === want) return d; await sleep(100); } throw new Error(`active=${want} にならない: ${JSON.stringify(await drs())}`); };
  const N = quick ? 60 : 240;

  for (const mode of modes) {
    console.log(`\n==== ${mode} ====`);
    await set({ drs: false });
    await c.call("set_upscaler", mode === "dlss" ? { mode: "dlss", quality: "quality" } : { mode: "taa" });
    await sleep(1500);
    if (mode === "dlss") {
      const u = await c.call("get_upscaler");
      if (!u.dlss?.available) { console.log(`DLSS は使えない: ${u.dlss?.reason}`); continue; }
      for (let i = 0; i < 300 && (await c.call("get_upscaler")).effective !== "dlss"; i++) await sleep(200);
    }
    await HEAVY(); await sleep(1500); await LIGHT();   // 遅延確保を済ませる
    await set({ drs: true, drsForceScale: 1.0, drsMinScale: 0.5, drsMaxScale: 1.0 });
    let d = await waitActive(true);
    await sleep(mode === "dlss" ? 6000 : 1500);
    d = await drs();
    check(d.resolve === mode, `解決は ${mode}（${d.resolve}）`);
    console.log(`段階 ${d.levels.map((v) => v.toFixed(2)).join(" ")} / RT ヒープ ${(d.rtHeapBytes / 1048576).toFixed(0)} MB / 準備 ${f2(d.warmupMs)} ms`);

    // 1. 倍率を固定
    const at = async (s) => { await set({ drsForceScale: s }); await sleep(300); const h = await collect(quick ? 30 : 90); return pct(h.map((r) => r[1]), 0.95); };
    const lightMax = await at(1.0), lightMin = await at(0.5);
    await HEAVY(); await sleep(500);
    const heavyMax = await at(1.0), heavyMin = await at(0.5);
    await LIGHT();
    console.log(`GPU p95 (ms): 軽い ${f2(lightMax)} (x1.0) / ${f2(lightMin)} (x0.5)、重い ${f2(heavyMax)} (x1.0) / ${f2(heavyMin)} (x0.5)`);
    // 目標: 既定の 15.5 で試せないとき（軽くても超える / 重くても収まる / 下限でも収まらない）は、この PC で試せる値にする
    let target = Number(argOf("--target", "15.5"));
    const usable = (t) => lightMax < t * 0.9 && heavyMax > t * 1.05 && heavyMin < t * 0.92;
    if (!usable(target)) target = Math.max(lightMax * 1.15, heavyMin * 1.12);
    console.log(`目標 ${f2(target)} ms（この場面で試せる: ${usable(target)}）`);
    await set({ drsForceScale: 0, drsTargetMs: target });

    // 2. OFF / ON の交互（重い設定）
    await HEAVY();
    const vram = { on: [], off: [] };
    for (const on of [false, true, false, true]) {
      await set({ drs: on });
      if (on) { await waitActive(true); await sleep(2500); }
      else await waitActive(false);
      await sleep(700);
      const gpu = [];
      if (on) gpu.push(...(await collect(N)).map((r) => r[1]));
      else for (let i = 0; i < (quick ? 20 : 80); i++) { gpu.push((await drs()).gpuMs); await sleep(20); }
      const dd = await drs();
      const ps = await c.call("perf_stats", { window: N });
      const lv = await vramMB();
      vram[on ? "on" : "off"].push(lv);
      if (!on) check(dd.rtHeapBytes === 0, `OFF では段階の RT を持たない（${dd.rtHeapBytes} バイト）`);
      console.log(`    フレーム時間 ${JSON.stringify(ps.frameTimeMs ?? ps.frameMs ?? ps.frame ?? Object.keys(ps))} / VRAM ${lv.toFixed(0)} MB（段階の RT ${(dd.rtHeapBytes / 1048576).toFixed(0)} MB）`);
      console.log(`${on ? "ON " : "OFF"} GPU 中央 ${f2(med(gpu))} / p95 ${f2(pct(gpu, 0.95))} ms、倍率 ${dd.scale.toFixed(2)}`);
      if (on && !debugLayer) check(pct(gpu, 0.95) <= target * 1.02, `ON の p95 が目標以内（${f2(pct(gpu, 0.95))} <= ${f2(target)}）`);
    }

    console.log(`VRAM の差（ON - OFF）: ${(med(vram.on) - med(vram.off)).toFixed(0)} MB`);

    // 3. 軽い → 重い → 軽い
    const base = await drs();   // ここから先は ON のまま。倍率だけが変わる
    await LIGHT();
    for (let i = 0; i < 100 && (await drs()).scale < 0.999; i++) await sleep(100);
    const before = await drs(1);
    check(before.scale > 0.999, `軽いと上限に居る（${before.scale}）`);
    await HEAVY();
    await sleep(quick ? 1500 : 4000);
    let h = (await drs(512)).history.filter((r) => r[0] > before.history.at(-1)[0]);
    const over = h.findIndex((r, i) => r[1] > target && h[i + 1]?.[1] > target);
    const down = h.findIndex((r) => r[2] < 0.999);
    console.log(`超過が始まってから下げるまで ${down - over} フレーム`);
    if (!debugLayer) check(over >= 0 && down >= 0 && down - over <= 10, "10 フレーム以内に下げ始める");
    const settled = h.slice(Math.max(0, down) + 60).map((r) => r[1]);
    if (!debugLayer) check(pct(settled, 0.95) <= target * 1.02, `下げた 60 フレーム後からの p95 ${f2(pct(settled, 0.95))} <= ${f2(target)}`);
    console.log(`倍率の動き: ${h.filter((r) => r[6]).map((r) => r[2].toFixed(2)).join(" → ")}`);
    await LIGHT();
    const t0 = Date.now();
    while (Date.now() - t0 < 15000 && (await drs()).scale < 0.999) await sleep(50);
    check((await drs()).scale > 0.999, `軽くすると上限へ戻る（${Date.now() - t0} ms）`);

    // 4. 切り替えのヒッチ。同じ命令を「倍率が変わる / 変わらない」で交互に送り、命令そのものや外の割り込みと切り分ける。
    //    フレームの CPU 時間 = 間隔 - フェンス待ち。切り替えの影響はそのフレームか次のフレームに出る。
    const cpu = (r) => Math.max(0, r[3] - r[4]);
    const all = new Map(), cmds = [];
    const pull = async () => { const hh = (await drs(512)).history; for (const r of hh) all.set(r[0], r); return hh.at(-1)[0]; };
    await set({ drsForceScale: 0.8 }); await sleep(800); all.clear();
    let cur = 0.8;
    for (let k = 0; k < (quick ? 8 : 48); k++) {
      const change = k % 2 === 1;
      if (change) cur = cur === 0.8 ? 0.75 : 0.8;
      const f = await pull();
      await set({ drsForceScale: cur });
      cmds.push({ change, f });
      await sleep(250);
    }
    await sleep(200); await pull();
    const rows = [...all.values()].sort((x, y) => x[0] - y[0]);
    const idx = new Map(rows.map((r, i) => [r[0], i]));
    const base2 = med(rows.map(cpu)), sw = rows.map((r, i) => (r[6] ? i : -1)).filter((i) => i > 2 && i + 12 < rows.length);
    const near = new Set(sw.flatMap((i) => [i, i + 1]));
    const swGpu = sw.map((i) => rows[i][1] - med(rows.slice(i + 2, i + 12).map((r) => r[1])));
    const swCpu = sw.map((i) => rows[i][5]);
    const dSw = sw.map((i) => Math.max(cpu(rows[i]), cpu(rows[i + 1])) - base2);
    const dSame = cmds.filter((x) => !x.change && idx.has(x.f)).map((x) => { const i = idx.get(x.f); return Math.max(...rows.slice(i + 1, i + 9).map(cpu)) - base2; });
    const calmD = rows.filter((_, i) => !near.has(i)).map((r) => cpu(r) - base2);
    const big = (v) => v.filter((x) => x > 2).length;
    console.log(`切り替え ${sw.length} 回 / 全 ${rows.length} フレーム（CPU の基準 ${f2(base2)} ms）`);
    console.log(`  GPU の差          中央 ${f2(med(swGpu))} / p95 ${f2(pct(swGpu, 0.95))} / 最大 ${f2(Math.max(...swGpu))} ms`);
    console.log(`  差し替えの CPU    中央 ${f2(med(swCpu))} / 最大 ${f2(Math.max(...swCpu))} ms`);
    console.log(`  CPU の差 切り替え 中央 ${f2(med(dSw))} / p95 ${f2(pct(dSw, 0.95))} / 最大 ${f2(Math.max(...dSw))} ms、2 ms 超 ${big(dSw)}/${dSw.length}`);
    console.log(`  CPU の差 同じ命令で倍率は不変 中央 ${f2(med(dSame))} / 最大 ${f2(Math.max(...dSame))} ms、2 ms 超 ${big(dSame)}/${dSame.length}`);
    console.log(`  CPU の差 それ以外のフレーム p95 ${f2(pct(calmD, 0.95))} / 最大 ${f2(Math.max(...calmD))} ms、2 ms 超 ${big(calmD)}/${calmD.length}`);
    const worst = rows.map((r, i) => ({ i, v: cpu(r) - base2 })).sort((x, y) => y.v - x.v).slice(0, 5);
    console.log("  重い順（切り替えからの距離）: " + worst.map((w) => `+${f2(w.v)} ms（${sw.length ? sw.map((j) => w.i - j).sort((x, y) => Math.abs(x) - Math.abs(y))[0] : "-"}）`).join(" "));
    if (!debugLayer) {
      check(sw.length >= cmds.length / 2 - 3, `切り替えを十分に拾えた（${sw.length}）`);
      check(pct(swGpu, 0.95) <= 2 && pct(dSw, 0.95) <= 2 && Math.max(...swCpu) <= 2, "切り替えの差が 2 ms 以内（GPU / CPU の p95、差し替えの最大値）");
    }
    d = await drs();
    check(d.dlssCreates === base.dlssCreates && d.switches > base.switches, `倍率を ${d.switches - base.switches} 回変えても DLSS の機能を作り直さない（作成 ${base.dlssCreates} → ${d.dlssCreates}）`);
    console.log(`切り替え計 ${d.switches} 回 / 準備 ${d.warmups} 回`);

    if (shots) {
      const dir = path.join(inst.dir, "drs_shots"); fs.mkdirSync(dir, { recursive: true });
      const shot = async (n) => { const p = path.join(dir, `${mode}_${n}.jpg`); await c.call("screenshot_final", { path: p, format: "jpeg", quality: 92 }); return p; };
      const cam = (t) => c.call("set_editor_camera", { position: [3.5 + t * 0.06, 1.5, -4.5], target: [t * 0.06, 1.0, 0] });
      await HEAVY();
      await set({ drs: false }); await waitActive(false); await sleep(3000); await shot("off");
      await set({ drs: true }); await waitActive(true); await sleep(mode === "dlss" ? 5000 : 1500);
      for (const v of [1.0, 0.75, 0.5]) { await set({ drsForceScale: v }); await sleep(1500); await shot(`x${v}`); }
      // 静止: 切り替えの直前・直後・その次
      await set({ drsForceScale: 0.8 }); await sleep(1500);
      await shot("still_a"); await shot("still_b");
      await set({ drsForceScale: 0.75 }); await shot("still_sw0"); await shot("still_sw1");
      // 動き: 同じ軌道を「切り替えなし」「途中で 1.0 → 0.6」の 2 回
      for (const swm of [false, true]) {
        await set({ drsForceScale: 1.0 }); await cam(0); await sleep(1500);
        for (let t = 1; t <= 14; t++) {
          await cam(t);
          if (swm && t === 10) await set({ drsForceScale: 0.6 });
          if (t >= 9 && t <= 12) await shot(`move_${swm ? "sw" : "no"}_${t}`); else await sleep(16);
        }
      }
      await cam(0);
      console.log(`画像: ${dir}`);
      await LIGHT();
    }
    await set({ drsForceScale: 0, drs: false });
    await waitActive(false);
  }
  // 決定論キャプチャは DRS が ON でも OFF と同じ絵（DRS は撮影の間だけ止まる）。揺れの大きさは OFF 同士で見る。
  if (!debugLayer) {
    await c.call("set_upscaler", { mode: "taa" });
    await LIGHT(); await sleep(1000);
    const snap = async (n) => {
      const p = path.join(inst.dir, `drs_det_${n}.png`);
      await c.call("screenshot_final", { path: p, deterministic: true });
      const png = readPng(p);
      fs.rmSync(p, { force: true });
      return png;
    };
    const o1 = await snap("off1"), o2 = await snap("off2");
    await set({ drs: true, drsForceScale: 0.5 }); await waitActive(true); await sleep(500);
    const on = await snap("on");
    await set({ drs: false, drsForceScale: 0 }); await waitActive(false);
    const df = (x, y) => { if (x.width !== y.width || x.height !== y.height) return { n: -1, max: 255 }; let n = 0, max = 0; for (let i = 0; i < x.data.length; i++) { const v = Math.abs(x.data[i] - y.data[i]); if (v) { n++; if (v > max) max = v; } } return { n, max }; };
    const oo = df(o1, o2), of = df(o2, on);
    console.log(`決定論: OFF どうしの差 ${oo.n} 値（最大 ${oo.max}）/ OFF と ON の差 ${of.n} 値（最大 ${of.max}）`);
    check(oo.n === 0 ? of.n === 0 : of.n >= 0 && of.n <= oo.n * 2 && of.max <= oo.max * 2, oo.n === 0 ? "決定論キャプチャは ON でも OFF とビット一致" : "決定論キャプチャの ON と OFF の差が OFF どうしの揺れの範囲（この場面は OFF どうしでもビット一致しない）");
  }
  await c.call("ping");
} catch (e) {
  failures++;
  console.log(`FAIL 例外: ${e.stack ?? e}`);
} finally {
  report();
  if (c) c.close();
  inst.kill();
  await sleep(800);
  fs.rmSync(project, { recursive: true, force: true });
}
const unverified = debugLayer && !layerOn;
console.log(failures ? `\n${failures} 件失敗` : unverified ? "\n未確認あり（デバッグレイヤーが無効）" : "\n全て OK");
process.exit(failures ? 1 : unverified ? 4 : 0);   // 4 = 動いたが D3D エラーは未確認
