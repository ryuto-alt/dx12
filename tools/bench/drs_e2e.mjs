// 動的解像度（DRS）の実機チェックと計測。
//   node tools/bench/drs_e2e.mjs [--exe <DX12Engine.exe の入ったフォルダ>] [--port N] [--modes taau,dlss] [--target ms]
//                                [--shots] [--debug-layer] [--quick]
//
// 同じプロセスの中で測って差を見る（ほかのエンジンが GPU を使っていても比べられるように）。--parts で選べる:
//   never  DRS を一度も ON にしていない状態のフレーム時間の揺れ（ヒッチの対照）
//   det    決定論キャプチャ: 一度も ON にしていない OFF / ON / OFF へ戻した後 の絵が同じか（DDGI あり・なし）
//   line   地平線の黒い線の出現率（OFF と、同じ内部解像度に固定した ON）
//   core   段階ごとの GPU 時間、OFF → ON の交互、急な負荷への反応、切り替えのヒッチ、DLSS の作成回数、VRAM
//   cap    既定（上限が自動）の ON が、OFF の内部解像度を超えず、OFF より重くならず、重いときだけ下がるか（TAA / TAAU / DLSS Quality）
//   ssilvb SSILVB（ssgi.algorithm=1）を ON にして切り替える: 止まらない・確保が走らない・履歴が残る・OFF で RT が残らない
//   heavy  5000 体 + 点光源 64 灯の場面で、目標を下げずに（既定 15.5 ms）急な負荷へ反応するか
//   --shots:       OFF / 固定した倍率 / 切り替え直後（静止と、カメラを動かしながら）の最終画像を <インスタンス>/drs_shots へ書く
//   --move:        --shots に加えて、カメラを動かしながらの切り替えも撮る
//   --debug-layer: D3D12 デバッグレイヤーの ERROR を数える（計測値は使わない）
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { spawn, spawnSync } from "node:child_process";
import { readPng } from "./golden.mjs";
import { launchInstance, connect, sleep, REPO_ROOT } from "./lib/engine.mjs";

const args = process.argv.slice(2);
const argOf = (k, d) => { const i = args.indexOf(k); return i >= 0 ? args[i + 1] : d; };
const buildDir = argOf("--exe", path.join(REPO_ROOT, "build", "release"));
const port = Number(argOf("--port", "8897"));
const modes = argOf("--modes", "taau,dlss").split(",");
const parts = argOf("--parts", "never,det,line,core,heavy").split(",");
const debugLayer = args.includes("--debug-layer"), quick = args.includes("--quick") || debugLayer, shots = args.includes("--shots");
if (debugLayer) process.env.DX12_D3D_DEBUG = "1";

// ほかのエンジンが動いていたら始めない（GPU の時間も、負荷で動く倍率も当てにならない）。--allow-busy で外す
if (!args.includes("--allow-busy")) {
  const t = spawnSync("tasklist", ["/fi", "imagename eq DX12Engine.exe", "/fo", "csv", "/nh"], { encoding: "utf8", windowsHide: true }).stdout ?? "";
  const n = t.split("\n").filter((l) => /DX12Engine\.exe/i.test(l)).length;
  if (n > 0) { console.error(`ほかの DX12Engine が ${n} 本動いているので始めない`); process.exit(4); }
}

const project = fs.mkdtempSync(path.join(os.tmpdir(), "drs-e2e-proj-"));
fs.cpSync(path.join(REPO_ROOT, "tests", "golden", "projects", "showcase", "sc1_yard"), project, { recursive: true });
// 決定論の比較に使うゴールデンの場面も同じプロジェクトへ足す（元からあるファイルは変えない）
for (const g of ["golden_core", "post_image"])
  fs.cpSync(path.join(REPO_ROOT, "tests", "golden", "projects", g, "assets"), path.join(project, "assets"), { recursive: true, force: false });
const SCENES = fs.existsSync(path.join(project, "assets", "scenes")) ? path.join("assets", "scenes") : "scenes";
if (parts.includes("heavy")) {
  // heavy 用: 校正の庭に、1 体 1 ドローの箱と球を 5000 体、影なしの点光源を 64 灯（種つき。毎回同じ並び）
  const sc = JSON.parse(fs.readFileSync(path.join(project, SCENES, "sc1_yard.json"), "utf8"));
  let seed = 7; const rnd = () => (seed = (seed * 16807) % 2147483647) / 2147483647;
  for (let i = 0; i < 5000; i++) {
    const h = 0.25 + rnd() * 0.5;
    sc.entities.push({ name: `Crowd_${i}`, primitive: i % 2 ? "sphere" : "box", color: [0.3 + rnd() * 0.6, 0.3 + rnd() * 0.6, 0.3 + rnd() * 0.6], material: { metallic: rnd() < 0.3 ? 1 : 0, roughness: 0.15 + rnd() * 0.7 },
      transform: { position: [-30 + (i % 71 + 0.5) * 0.85, h / 2, -30 + (Math.floor(i / 71) + 0.5) * 0.85], scale: [0.3, h, 0.3] } });
  }
  for (let i = 0; i < 64; i++)
    sc.entities.push({ name: `CrowdLight_${i}`, pointLight: { color: [0.5 + rnd() * 0.5, 0.5 + rnd() * 0.5, 0.5 + rnd() * 0.5], intensity: 8, range: 9, castShadows: false }, transform: { position: [-28 + rnd() * 56, 1.6, -28 + rnd() * 56] } });
  fs.writeFileSync(path.join(project, SCENES, "drs_heavy.json"), JSON.stringify(sc));
}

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
  // 倍率を固定し、その段階で実際に描き始めるまで待つ（始まった直後の 1 フレームは最大の段階で描く）
  const waitScale = async (v) => { for (let i = 0; i < 100; i++) { const d = await drs(1); if (d.active && Math.abs(d.scale - v) < 0.011 && Math.abs((d.history?.at(-1)?.[2] ?? -1) - v) < 0.011) return d; await sleep(50); } throw new Error(`x${v} にならない: ${JSON.stringify(await drs())}`); };
  const N = quick ? 60 : 240;
  // 命令の後で初めて目標を超えたフレームから、倍率が下がったフレームまで（行はフレーム順。gpu と scale は同じフレームの値）
  const reaction = (h, target) => {
    const over = h.findIndex((r) => r[1] > target);
    if (over < 0) return { ok: false, down: -1, text: "目標を超えなかった（負荷が軽くて試せていない）" };
    const from = h[over][2], down = h.findIndex((r, i) => i > over && r[2] < from - 1e-3);
    if (down < 0) return { ok: false, down: -1, text: `超えた（${f2(h[over][1])} ms）が倍率が下がらなかった` };
    const n = h[down][0] - h[over][0];
    return { ok: n <= 10, down, text: `${n} フレームで下げた（超えたフレーム ${f2(h[over][1])} ms、x${from.toFixed(2)} → x${h[down][2].toFixed(2)}）` };
  };
  const all = new Map();   // フレーム番号 → 行
  const pull = async () => { const hh = (await drs(512)).history ?? []; for (const r of hh) all.set(r[0], r); return hh.at(-1)?.[0] ?? 0; };
  const rowsOf = () => [...all.values()].sort((x, y) => x[0] - y[0]);
  // 垂直同期と FPS の上限を切ったまま fn を回す（benchmark の計測中だけ外れ、終わると戻る）
  const c2 = await connect(port);
  //   履歴は 512 フレームぶん残っているので、上限を切る前の行と、終わった後の行を必ず捨てる（混ざると揺れが何倍にも見える）。
  //   戻り値 = この区間の行（フレーム順）。benchmark は 1 回 3600 フレームまで。
  const uncapped = async (frames, fn) => {
    let done = false;
    all.clear();
    const b = c2.call("benchmark", { frames, uncap: true }, 120_000).then((r) => { done = true; return r; }, (e) => { done = true; console.log(`benchmark: ${e.message}`); return null; });
    await sleep(500);
    const first = await pull();
    while (!done) await fn();
    await b;
    return rowsOf().filter((r) => r[0] > first && r[0] < first + frames - 400);
  };
  const CPU = 7, GPU = 1, GAP = 3, SW = 6;   // 列: CPU の実働（待ちを除く） / GPU / フレーム間隔（上限なしのとき）
  // 前後 3 フレーム（計 7）の最大 - 全体の中央値
  const win = (rows, i, col, m) => Math.max(...rows.slice(Math.max(0, i - 3), i + 4).map((r) => r[col])) - m;
  const stat = (v) => `中央 ${f2(med(v))} / p95 ${f2(pct(v, 0.95))} / 最大 ${f2(Math.max(...v))}`;

  // 片側の正確確率（Fisher）: 切り替えあり a/n が、なし b/m より多いことが偶然で起きる確率
  const lf = [0]; const lfact = (k) => { while (lf.length <= k) lf.push(lf.at(-1) + Math.log(lf.length)); return lf[k]; };
  const lC = (n, k) => lfact(n) - lfact(k) - lfact(n - k);
  const fisher = (a, n, b, m) => { let p = 0; for (let k = a; k <= Math.min(n, a + b); k++) if (a + b - k <= m) p += Math.exp(lC(n, k) + lC(m, a + b - k) - lC(n + m, a + b)); return Math.min(1, p); };

  if (parts.includes("never")) {
    console.log("\n==== never（DRS を一度も ON にしていない） ====");
    await c.call("set_upscaler", { mode: "taa" });
    await sleep(12000);   // 起動直後の読み込み・PSO 作成が落ち着いてから
    const rows = await uncapped(3600, async () => { await pull(); await sleep(250); }), idx = rows.map((_, i) => i).filter((i) => i % 7 === 3);
    for (const [n, col] of [["CPU の実働", CPU], ["GPU", GPU], ["フレーム間隔", GAP]]) {
      const m = med(rows.map((r) => r[col]));
      console.log(`  ${n}: 中央 ${f2(m)} ms、7 フレーム区間の最大との差 ${stat(idx.map((i) => win(rows, i, col, m)))} ms、+10 ms 超のフレーム ${rows.filter((r) => r[col] - m > 10).length}/${rows.length}、+30 ms 超 ${rows.filter((r) => r[col] - m > 30).length}`);
    }
    check((await drs()).warmups === 0, "この区間では DRS を一度も始めていない");
  }

  const det = parts.includes("det") && !debugLayer ? { shots: {}, snap: async (k) => {
    const p = path.join(inst.dir, "drs_det.png");
    await c.call("screenshot_final", { path: p, deterministic: true });
    det.shots[k] = readPng(p); fs.rmSync(p, { force: true });
  } } : null;
  const df = (x, y) => { let n = 0, max = 0; for (let i = 0; i < x.data.length; i++) { const v = Math.abs(x.data[i] - y.data[i]); if (v) { n++; if (v > max) max = v; } } return { n, max }; };
  if (det) {
    // ゴールデンと同じ手順（固定 dt で温めてから決定論で撮る）。庭は歩く人物と実時間の粒子で OFF どうしでも揺れるので、判定には使わず参考に出す。
    // 3 周とも場面を開き直す: 一度も ON にしていない OFF を 2 回 → ON（x0.5）→ OFF へ戻した後
    const list = [["csm_shadows", [0, 2.5, -4], [0, 1.5, 20]], ["post_stack", [0, 2, -6], [0, 1, 1]], ["pbr_spheres", [0, 4.5, -6], [0, 0.4, 1.1]],
                  ["taa_torture", [0, 1.6, -5], [0, 1.1, 1]], ["sc1_yard", [3.5, 1.5, -4.5], [0, 1.0, 0]]];
    const open = async (n, pos, target) => {
      const g = (await c.call("ping")).sceneGeneration;
      await c.call("open_scene", { path: `scenes/${n}.json` }, 300_000);
      for (let i = 0; i < 400; i++) { const p = await c.call("ping"); if (!p.sceneLoading && p.sceneGeneration > g) break; await sleep(100); }
      await c.call("set_taa", { enabled: true }); await c.call("set_upscaler", { mode: "taa" });
      await c.call("set_editor_camera", { position: pos, target }); await sleep(500);
    };
    const snap = async (k) => {
      await c.call("step_frames", { frames: 60, deterministic: true, reset_particles: true }, 120_000);
      await det.snap(k);
    };
    // never1 / never2 = 開き直して撮る。again = never2 の後、開き直さずに DRS と同じ時間だけ動かしてもう一度撮る（back の対照。DRS は使わない）
    for (const k of ["never1", "never2"]) for (const [n, p, t] of list) {
      await open(n, p, t); await sleep(800); await snap(`${n}_${k}`);
      if (k === "never2") { await sleep(800); await snap(`${n}_again`); }
    }
    check((await drs()).warmups === 0, "ここまで DRS を一度も始めていない");
    let exact = 0;
    for (const [n, p, t] of list) {
      await open(n, p, t);
      await set({ drs: true, drsForceScale: 0.5 }); await waitActive(true); const w = await waitScale(0.5); await sleep(300);
      check((await drs()).scale < 0.51 && w.scale < 0.51, `${n}: 撮る前は x0.5 で動いていた（${w.scale}）`);
      await snap(`${n}_on`);
      await set({ drs: false, drsForceScale: 0 }); await waitActive(false); await sleep(500);
      const left = (await drs()).rtHeapBytes; check(left === 0, `${n}: OFF へ戻すと段階の RT が残らない（${left}）`);
      await snap(`${n}_back`);
      await open(n, p, t); await sleep(800); await snap(`${n}_reopen`);
      const S = det.shots, ref = S[`${n}_never1`], f = (d) => `${d.n} 値（最大 ${d.max}）`;
      const [self, again, on, back, reopen] = ["never2", "again", "on", "back", "reopen"].map((k) => df(ref, S[`${n}_${k}`]));
      const ba = df(S[`${n}_again`], S[`${n}_back`]);
      console.log(`決定論 ${n}（never1 との差）: OFF ${f(self)} / DRS なしで開き直さず 2 回目 ${f(again)} / ON ${f(on)} / OFF へ戻した後 ${f(back)}（2 回目との差 ${f(ba)}） / DRS の後に開き直した OFF ${f(reopen)}`);
      if (self.n !== 0) { console.log(`     ${n}: OFF どうしでも一致しないので判定しない`); continue; }
      exact++;
      check(on.n === 0 && reopen.n === 0, `${n}: ON と、DRS の後に開き直した OFF が、一度も ON にしていない OFF とビット一致`);
      if (again.n === 0) check(back.n === 0, `${n}: 開き直さずに OFF へ戻した後もビット一致`);
      else console.log(`     ${n}: DRS を使わなくても、開き直さない 2 回目は一致しない。OFF へ戻した後の差は DRS のせいと言えない${ba.n === 0 ? "（2 回目とは一致）" : ""}`);
    }
    check(exact >= 3, `OFF どうしがビット一致する場面が 3 つ以上（${exact}）`);
    await open("sc1_yard", [3.5, 1.5, -4.5], [0, 1.0, 0]);
    await c.call("step_frames", { frames: 1, deterministic: true, hold: false }, 60_000);   // 時間を止めたままにしない
    await sleep(3000);
  }

  if (parts.includes("line") && !debugLayer) {
    // 空と地面の境目に出る黒い線。画面の 7 割の位置の縦 1 列で、境目の下の最小の明るさを見る
    const dir = path.join(inst.dir, "line"); fs.mkdirSync(dir, { recursive: true });
    await HEAVY();
    const rate = async (label) => {
      let dark = 0, thick = 0; const K = 24;
      for (let k = 0; k < K; k++) {
        const p = path.join(dir, "l.png");
        await c.call("screenshot_final", { path: p });
        const im = readPng(p), x = Math.floor(im.width * 0.7), lum = [];
        for (let y = Math.floor(im.height * 0.36); y < Math.floor(im.height * 0.44); y++) { const o = (y * im.width + x) * 4; lum.push((im.data[o] + im.data[o + 1] + im.data[o + 2]) / 3); }
        const n = lum.filter((v) => v < 30).length;
        if (n) dark++;
        thick = Math.max(thick, n);
      }
      console.log(`  ${label}: 黒い線 ${dark}/${K} 枚、最も太いとき ${thick} 画素`);
    };
    console.log("\n==== line（地平線の黒い線） ====");
    await set({ drs: false, scale: 1.0 }); await sleep(1500); await rate("OFF x1.00");
    await set({ scale: 0.6 }); await sleep(1500); await rate("OFF（render_scale）x0.60");
    await set({ scale: 1.0, drs: true, drsForceScale: 1.0 }); await waitActive(true); await sleep(1500); await rate("ON x1.00");
    await set({ drsForceScale: 0.6 }); await sleep(1500); await rate("ON x0.60");
    await set({ drs: false, drsForceScale: 0 }); await waitActive(false);
    await LIGHT();
  }

  for (const mode of parts.includes("cap") ? (args.includes("--modes") ? modes : ["taa", "taau", "dlss"]) : []) {
    console.log(`\n==== cap / ${mode} ====`);
    await set({ drs: false, scale: 1.0, drsMinScale: 0.5, drsMaxScale: 0, drsForceScale: 0, drsTargetMs: 100 }); await waitActive(false);
    await c.call("set_upscaler", mode === "dlss" ? { mode, quality: "quality" } : { mode });
    if (mode === "dlss") for (let i = 0; i < 300 && (await c.call("get_upscaler")).effective !== "dlss"; i++) await sleep(200);
    await HEAVY(); await sleep(2000);
    const size = async () => (await c.call("get_render_scale")).renderResolution;
    const gpuOff = async () => { const v = []; for (let i = 0; i < 80; i++) { v.push((await drs()).gpuMs); await sleep(20); } return v; };
    const res = { off: [], on: [] }, dims = {};
    for (const on of [false, true, false, true]) {
      await set({ drs: on }); await waitActive(on); await sleep(mode === "dlss" ? 4000 : 1500);
      if (mode === "dlss") for (let i = 0; i < 300 && (await c.call("get_upscaler")).effective !== "dlss"; i++) await sleep(200);
      dims[on] = await size();
      res[on ? "on" : "off"].push(...(on ? (await collect(120)).map((r) => r[1]) : await gpuOff()));
    }
    const d = await drs(), off = pct(res.off, 0.95), on = pct(res.on, 0.95);
    console.log(`内部解像度 OFF ${dims[false].width}x${dims[false].height} / ON ${dims[true].width}x${dims[true].height}、段階 ${d.levels.length}（${d.levels.map((v) => v.toFixed(3)).join(" ")}）`);
    console.log(`GPU 中央 / p95: OFF ${f2(med(res.off))} / ${f2(off)} ms、ON（同じ解像度のまま）${f2(med(res.on))} / ${f2(on)} ms、差 ${f2(med(res.on) - med(res.off))} / ${f2(on - off)} ms`);
    check(d.maxScaleAuto === true, "上限は自動");
    check(dims[true].width <= dims[false].width && dims[true].height <= dims[false].height, "目標に余裕があっても、ON が OFF より細かく描かない");
    // TAA 等倍だけ許容を分ける: ON の間は TAAU で解くので、同じ解像度でも少し重い（2026-12-23 実測 +0.34 ms。docs/MCP.md に記載）。それより増えていないかだけを見る
    const allow = mode === "taa" ? 0.5 : med(res.off) * 0.03 + 0.05;
    check(med(res.on) - med(res.off) <= allow, `ON が OFF より重くならない（中央値の差 ${f2(med(res.on) - med(res.off))} <= ${f2(allow)} ms${mode === "taa" ? "。既知の差" : ""}）`);
    // OFF / 最大の段階 / x0.5 の GPU 時間を、垂直同期ありと上限なしの両方で測り、その間のクロックを 0.2 秒ごとに並べる。
    // 余裕があると GPU がクロックを下げ、同じ仕事でも時間が伸びて見え得るため
    const withClock = async (fn) => {
      const p = spawn("nvidia-smi", ["--query-gpu=clocks.sm,utilization.gpu,power.draw", "--format=csv,noheader,nounits", "--loop-ms=200"], { windowsHide: true, stdio: ["ignore", "pipe", "ignore"] });
      let out = ""; p.stdout.on("data", (x) => { out += x; }); p.on("error", () => {});
      let v; try { v = await fn(); } finally { p.kill(); }
      const m = out.split(/\r?\n/).map((l) => l.split(",").map(Number)).filter((r) => r.length === 3 && r.every(Number.isFinite));
      const col = (i) => m.map((r) => r[i]);
      return { ...v, ck: m.length ? `SM ${pct(col(0), 0.01)}〜${pct(col(0), 1)}（中央 ${med(col(0))}）MHz、使用率 ${med(col(1))}%、${med(col(2)).toFixed(0)} W、${m.length} 点` : "クロックが取れない" };
    };
    const free = () => withClock(async () => { const rows = await uncapped(1200, async () => { await pull(); await sleep(200); }); return { v: rows.map((r) => r[1]), scale: rows.at(-1)?.[2] }; });
    const capped = (n) => withClock(async () => { const rows = await collect(n); return { v: rows.map((r) => r[1]), scale: rows.at(-1)[2], min: Math.min(...rows.map((r) => r[2])) }; });
    const at = {};
    for (const [k, v] of [["off", null], ["top", 1.0], ["low", 0.5]]) {
      if (v === null) { await set({ drs: false }); await waitActive(false); }
      else { await set({ drs: true, drsForceScale: v }); await waitActive(true); }
      await sleep(mode === "dlss" && k !== "low" ? 4000 : 2500);
      const y = await capped(180), f = at[k] = await free();
      console.log(`${v === null ? "OFF" : `x${f.scale.toFixed(2)} 固定`}\n    垂直同期あり 中央 ${f2(med(y.v))} / p95 ${f2(pct(y.v, 0.95))} ms、${y.ck}\n    上限なし     中央 ${f2(med(f.v))} / p95 ${f2(pct(f.v, 0.95))} ms、${f.ck}`);
    }
    // 誤作動が無いか: 普通の目標・軽い場面・垂直同期ありで、クロックが下がって時間が伸びても段を下げない
    await LIGHT(); await set({ drsForceScale: 0, drsTargetMs: 15.5 }); await sleep(4000);
    const idle = await capped(480);
    check(idle.min > d.scale - 0.01, `目標 15.5 ms・軽い場面で段が下がらない（最小 x${idle.min.toFixed(2)}、GPU 中央 ${f2(med(idle.v))} / 最大 ${f2(Math.max(...idle.v))} ms、${idle.ck}）`);
    await HEAVY(); await sleep(1000);
    // 目標は、下限なら収まり、上限なら超える値（上限なしの実測の間）。自動に任せて、下がって収まるか
    const lo = pct(at.low.v, 0.95), hi = med(at.top.v), target = Math.max(2, lo + (hi - lo) * 0.5);
    if (hi < lo * 1.08) console.log(`     判定しない: 上限と下限の GPU 時間の差が小さく、この場面では試せない（${f2(hi)} / ${f2(lo)} ms）`);
    else {
      await set({ drsForceScale: 0, drsTargetMs: target });
      await free();   // 落ち着くまで
      const r = await free();
      check(r.scale < d.scale - 0.01 && pct(r.v, 0.95) <= target * 1.02, `重いときだけ下がって目標に収まる（上限なし、x${d.scale.toFixed(2)} → x${r.scale.toFixed(2)}、p95 ${f2(pct(r.v, 0.95))} <= ${f2(target)}）`);
    }
    await set({ drs: false, drsForceScale: 0, drsTargetMs: 15.5 }); await waitActive(false); await LIGHT();
  }

  for (const mode of parts.includes("core") ? modes : []) {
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
    const react = reaction(h, target);
    console.log(`負荷を上げた後: ${react.text}`);
    if (!debugLayer) check(react.ok, "目標を超えてから 10 フレーム以内に下げ始める");
    const down = react.down;
    const settled = h.slice(Math.max(0, down) + 60).map((r) => r[1]);
    if (!debugLayer) check(pct(settled, 0.95) <= target * 1.02, `下げた 60 フレーム後からの p95 ${f2(pct(settled, 0.95))} <= ${f2(target)}`);
    console.log(`倍率の動き: ${h.filter((r) => r[6]).map((r) => r[2].toFixed(2)).join(" → ")}`);
    await LIGHT();
    const t0 = Date.now();
    while (Date.now() - t0 < 15000 && (await drs()).scale < 0.999) await sleep(50);
    check((await drs()).scale > 0.999, `軽くすると上限へ戻る（${Date.now() - t0} ms）`);

    // 4. 切り替えのヒッチ。同じ命令を「倍率が変わる / 変わらない」で交互に送り、命令そのものや外の割り込みと切り分ける。
    //    垂直同期と上限を切り、切り替えの前後 3 フレームと、同じ長さの切り替えなしの区間を比べる。
    let cur = 0.8, same = 0;
    await set({ drsForceScale: cur }); await sleep(800);
    const runs = [];
    for (let k = 0; k < (quick ? 1 : 6) && runs.reduce((n, r) => n + r.filter((x) => x[SW]).length, 0) < (quick ? 10 : 220); k++)
      runs.push(await uncapped(quick ? 900 : 3600, async () => {
        if (same++ % 2) cur = cur === 0.8 ? 0.75 : 0.8;   // 1 回おきに倍率を変える。間の回は同じ値を送るだけ
        await set({ drsForceScale: cur });
        await sleep(70); await pull();
      }));
    // 区間の端をまたがないよう、前後 3 フレームが続き番号の所だけを使う
    const rows = runs.flat(), whole = (i) => i >= 3 && i + 4 <= rows.length && rows[i + 3][0] - rows[i - 3][0] === 6;
    const sw = rows.map((r, i) => (r[SW] ? i : -1)).filter((i) => i >= 0 && whole(i));
    const far = (i) => sw.every((j) => Math.abs(i - j) > 6);
    const calm = rows.map((_, i) => i).filter((i) => whole(i) && i % 7 === 3 && far(i));
    console.log(`切り替え ${sw.length} 回 / ${rows.length} フレーム（上限なし、同じ長さの切り替えなしの区間 ${calm.length} 個）`);
    console.log(`  差し替えの CPU ${stat(sw.map((i) => rows[i][5]))} ms`);
    let hitch = true;
    for (const [n, col, judge] of [["CPU の実働", CPU, true], ["GPU", GPU, true], ["フレーム間隔", GAP, false]]) {
      const m = med(rows.map((r) => r[col])), A = sw.map((i) => win(rows, i, col, m)), B = calm.map((i) => win(rows, i, col, m));
      const dMed = med(A) - med(B), d95 = pct(A, 0.95) - pct(B, 0.95);
      console.log(`  ${n}（前後 3 フレームの最大 - 中央値 ${f2(m)}）: 切り替え ${stat(A)} / なし ${stat(B)} → 差 中央 ${f2(dMed)} / p95 ${f2(d95)} ms`);
      if (judge && !(dMed <= 2 && d95 <= 2)) hitch = false;
      const rel = [-3, -2, -1, 0, 1, 2, 3].map((o) => `${o}:${f2(med(sw.map((i) => rows[i + o][col] - m)))}`).join(" ");
      console.log(`    切り替えからのフレームごとの中央値の差 ${rel}`);
    }
    for (const [n, col] of [["CPU の実働", CPU], ["GPU", GPU], ["フレーム間隔", GAP]]) {
      const m = med(rows.map((r) => r[col])), hit = (idx) => idx.filter((i) => win(rows, i, col, m) > 10).length;
      const a = hit(sw), b = hit(calm), p = fisher(a, sw.length, b, calm.length);
      const at0 = sw.filter((i) => rows[i][col] - m > 10).length, other = rows.filter((r) => !r[SW] && r[col] - m > 10).length;
      const p0 = fisher(at0, sw.length, other, rows.length - sw.length);
      console.log(`  +10 ms 超（${n}）: 7 フレームの区間に含む割合 切り替え ${a}/${sw.length}、なし ${b}/${calm.length}（偶然の確率 ${f2(p)}）。切り替えのフレームそのもの ${at0}/${sw.length}、ほかのフレーム ${other}/${rows.length - sw.length}（${p0.toFixed(3)}）`);
      if (col !== GAP && !debugLayer) check(p >= 0.0125 && p0 >= 0.0125, `${n} の +10 ms 超が切り替えで増えた証拠は無い（判定 4 回ぶんで 0.05 / 4）`);
    }
    if (!debugLayer) { check(sw.length >= (quick ? 10 : 200), `切り替えを十分に拾えた（${sw.length}）`); check(hitch, "切り替えの前後と、切り替えなしの区間の差が 2 ms 以内（CPU の実働・GPU、中央値と p95）"); }
    d = await drs();
    check(d.dlssCreates === base.dlssCreates && d.switches > base.switches, `倍率を ${d.switches - base.switches} 回変えても DLSS の機能を作り直さない（作成 ${base.dlssCreates} → ${d.dlssCreates}）`);
    if (mode === "dlss") {
      const u0 = await c.call("get_upscaler"); await sleep(500); const u1 = await c.call("get_upscaler");
      const e0 = u0.dlss?.evalCount ?? u0.evalCount, e1 = u1.dlss?.evalCount ?? u1.evalCount, ov = u1.dlss?.ngxOverlaps ?? u1.ngxOverlaps;
      check(e1 > e0, `DLSS の評価が進んでいる（${e0} → ${e1}）`);
      check(ov === 0, `NGX を 2 つのスレッドから同時に呼んでいない（${ov} 回）`);
    }
    console.log(`切り替え計 ${d.switches} 回 / 準備 ${d.warmups} 回`);

    if (shots) {
      const dir = path.join(inst.dir, "drs_shots"); fs.mkdirSync(dir, { recursive: true });
      const shot = async (n) => { const p = path.join(dir, `${mode}_${n}.jpg`); await c.call("screenshot_final", { path: p, format: "jpeg", quality: 92 }); return p; };
      // 1920x1080 の等倍。出力と同じ大きさなので DRS は止まらない（下で確かめる）
      const full = async (n) => { const p = path.join(dir, `${mode}_${n}_1080p.jpg`), w0 = (await drs()).warmups; const r = await c.call("screenshot_final", { path: p, format: "jpeg", quality: 95, width: 1920, height: 1080 }); check((await drs()).warmups === w0, `1080p の撮影 ${n} で DRS が止まらない（${r.width}x${r.height}）`); };
      const cam = (t) => c.call("set_editor_camera", { position: [3.5 + t * 0.06, 1.5, -4.5], target: [t * 0.06, 1.0, 0] });
      await HEAVY();
      await set({ drs: false }); await waitActive(false); await sleep(3000); await full("off");
      await set({ drs: true }); await waitActive(true); await sleep(mode === "dlss" ? 5000 : 1500);
      for (const v of [1.0, 0.75, 0.5]) { await set({ drsForceScale: v }); await sleep(1500); await full(`x${v}`); }
      // 静止: 切り替えの直前・直後・その次
      await set({ drsForceScale: 0.8 }); await sleep(1500);
      await shot("still_a"); await shot("still_b");
      await set({ drsForceScale: 0.75 }); await shot("still_sw0"); await shot("still_sw1");
      // 動き: 同じ軌道を「切り替えなし」「途中で 1.0 → 0.6」の 2 回
      for (const swm of args.includes("--move") ? [false, true] : []) {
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
  if (parts.includes("ssilvb")) {
    // 動く物の無い場面で、切り替えの直後の絵の変わり方を、切り替えなしのとき・従来の SSGI のときと比べる
    const p = path.join(inst.dir, "drs_lvb.png"), dir = path.join(inst.dir, "drs_shots"); fs.mkdirSync(dir, { recursive: true });
    const take = async (keep) => { await c.call("screenshot_final", { path: p }); const im = readPng(p); if (keep) fs.copyFileSync(p, path.join(dir, keep)); fs.rmSync(p, { force: true }); return im; };
    const mean = (x, y) => { let s = 0; for (let i = 0; i < x.data.length; i++) s += Math.abs(x.data[i] - y.data[i]); return s / x.data.length; };
    for (const mode of modes) {
      console.log(`\n==== ssilvb / ${mode} ====`);
      await set({ drs: false, drsForceScale: 0 }); await waitActive(false);
      const g = (await c.call("ping")).sceneGeneration;
      await c.call("open_scene", { path: "scenes/csm_shadows.json" }, 300_000);
      for (let i = 0; i < 400; i++) { const q = await c.call("ping"); if (!q.sceneLoading && q.sceneGeneration > g) break; await sleep(100); }
      await c.call("set_editor_camera", { position: [0, 2.5, -4], target: [0, 1.5, 20] });
      await c.call("set_taa", { enabled: true });
      await c.call("set_upscaler", mode === "dlss" ? { mode: "dlss", quality: "quality" } : { mode: "taa" });
      await c.call("set_shading", { shadingRevision: 2 });
      const flick = {};
      for (const algorithm of [0, 1]) {
        await c.call("set_ssgi", { enabled: true, algorithm });
        // SSILVB は動的解像度の途中で使い始める（段階を準備し直す経路も通す）
        await set({ drs: true, drsMaxScale: 1.0, drsForceScale: 0.8 }); await waitActive(true); await sleep(mode === "dlss" ? 6000 : 3000); await waitActive(true);
        if (algorithm) check((await c.call("get_ssgi")).ssilvbActive === true, "SSILVB で描いている");
        const c0 = await drs();
        for (let i = 0, s = 0.8; i < 60; i++) { s = s === 0.8 ? 0.5 : s === 0.5 ? 1.0 : 0.8; await set({ drsForceScale: s }); await sleep(60); }
        const c1 = await drs();
        check(c1.switches - c0.switches >= 50 && c1.rtCreated === c0.rtCreated && c1.warmups === c0.warmups,
          `algorithm=${algorithm}: ${c1.switches - c0.switches} 回切り替えても確保が走らない（作った数 ${c0.rtCreated} → ${c1.rtCreated}、準備 ${c0.warmups} → ${c1.warmups}）`);
        const still = [], sw = [];
        for (let k = 0; k < 8; k++) {
          await set({ drsForceScale: 0.8 }); await sleep(700);
          const a = await take(k === 7 && `${mode}_lvb${algorithm}_a.png`), b = await take(k === 7 && `${mode}_lvb${algorithm}_b.png`);
          await set({ drsForceScale: 0.75 });
          const d0 = await take(k === 7 && `${mode}_lvb${algorithm}_sw0.png`);
          still.push(mean(a, b)); sw.push(mean(b, d0));
        }
        flick[algorithm] = med(sw) - med(still);
        console.log(`  algorithm=${algorithm}: 続けて撮った 2 枚の差 ${med(still).toFixed(3)}、切り替えをまたいだ 2 枚の差 ${med(sw).toFixed(3)}（0..255 の平均）`);
      }
      check(flick[1] <= flick[0] + 0.25, `切り替えで増える差が、従来の SSGI と同じ程度（SSILVB ${flick[1].toFixed(3)} / 従来 ${flick[0].toFixed(3)}。差 0.25 以内）`);
      await set({ drs: false, drsForceScale: 0 }); await waitActive(false); await sleep(800);
      const left = (await drs()).rtHeapBytes; check(left === 0, `SSILVB を使ったまま OFF へ戻しても段階の RT が残らない（${left}）`);
    }
  }
  if (parts.includes("heavy") && !debugLayer) {
    const target = Number(argOf("--target", "15.5"));
    await c.call("open_scene", { path: "scenes/drs_heavy.json" }, 300_000);
    for (let i = 0; i < 400; i++) { const p = await c.call("ping"); if (p.currentScene?.includes("drs_heavy") && !p.sceneLoading) break; await sleep(300); }
    // 重い = 群衆を見る / 軽い = 空を見る（ゲームでカメラを振ったときと同じ急な変化）
    const look = (heavy) => c.call("set_editor_camera", heavy ? { position: [-34, 9, -34], target: [0, 0, 0] } : { position: [-34, 9, -34], target: [-60, 40, -60] });
    await HEAVY();
    for (const mode of modes) {
      console.log(`\n==== heavy / ${mode}（目標 ${target} ms） ====`);
      await c.call("set_upscaler", mode === "dlss" ? { mode: "dlss", quality: "quality" } : { mode: "taa" });
      let ok = false, hi = 0, lo = 0, li = 0, size = null;
      for (const sz of [[1920, 1080], [2560, 1440], [3200, 1800], [3840, 2160]]) {
        size = sz;
        await set({ drs: false }); await waitActive(false);
        await c.call("set_view_size", { width: sz[0], height: sz[1] });
        await look(true); await sleep(1500);
        await set({ drs: true, drsMaxScale: 1.0, drsForceScale: 1.0, drsTargetMs: target }); await waitActive(true); await sleep(mode === "dlss" ? 5000 : 1200);
        const g = async (s) => { await set({ drsForceScale: s }); await sleep(400); return pct((await collect(40)).map((r) => r[1]), 0.95); };
        hi = await g(1.0); lo = await g(0.5); await look(false); li = await g(1.0); await look(true);
        console.log(`  出力 ${sz.join("x")}: 重い ${f2(hi)}（x1.0）/ ${f2(lo)}（x0.5）、軽い ${f2(li)}（x1.0）`);
        if (hi > target * 1.1) { ok = lo < target * 0.92 && li < target * 0.85; break; }
      }
      check(ok, `目標 ${target} ms を試せる場面（x1.0 で超え、下限で収まり、軽いと余裕がある）`);
      if (!ok) continue;
      await look(false); await set({ drsForceScale: 0 }); await sleep(3000);
      for (let k = 0; k < 2; k++) {
        const b = await drs(1); check(b.scale > 0.999, `軽いと上限（x${b.scale.toFixed(2)}）`);
        await look(true); await sleep(5000);
        const h = (await drs(512)).history.filter((r) => r[0] > b.history.at(-1)[0]), re = reaction(h, target);
        const after = h.slice(Math.max(0, re.down) + 60).map((r) => r[1]);
        console.log(`  ${re.text}、落ち着いた後の p95 ${f2(pct(after, 0.95))} ms、倍率 ${h.filter((r) => r[6]).map((r) => r[2].toFixed(2)).join(" → ")}`);
        check(re.ok, "10 フレーム以内に下げ始める"); check(pct(after, 0.95) <= target, `p95 が目標以内（${f2(pct(after, 0.95))} <= ${target}）`);
        await look(false); const t0 = Date.now(); while (Date.now() - t0 < 15000 && (await drs()).scale < 0.999) await sleep(50);
        check((await drs()).scale > 0.999, `軽くすると上限へ戻る（${Date.now() - t0} ms）`);
      }
      await set({ drs: false }); await waitActive(false);
    }
  }
  c2.close();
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
