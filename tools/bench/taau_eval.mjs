// TAAU の画質の比較（W2-BD-B7）。静止カメラの taa_torture_fx（または指定のシーン）を、次の設定で 8 枚ずつ撮り、
// 「表示解像度の 2 倍で 64 フレーム蓄積した参照」（箱で縮める）との FLIP を領域ごとに出す。
//   bilinear   … 今の TAA（V1）+ render_scale 0.67（uber のバイリニア拡大）
//   taau       … 内蔵の TAAU（内部 taauScale、RCAS あり）
//   taauNoRcas … TAAU（RCAS なし）
//   native     … TAA（V1）を表示解像度で（上限の目安）
// 合否は BD-B7 の受け入れ: TAAU の FLIP が bilinear より 20% 以上良い。細い形状（thin_wire の領域）でも悪化しない。
//
//   node tools/bench/taau_eval.mjs [--scene taa_torture_fx] [--frames 8] [--out <dir>] [--json <file>]
//        [--exe <DX12Engine.exe>] [--port N] [--flip-pkg <flip_evaluator の入った site-packages の親>] [--python <python.exe>]
// 依存: python に numpy と flip_evaluator（pip install flip-evaluator）。エンジンは tools/engine_instance.ps1 経由の --headless（窓は出ない）。
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { spawnSync } from "node:child_process";
import { fileURLToPath } from "node:url";
import { REPO_ROOT, findDefaultExe, resolveProject, launchEngine, connect, sleep, portOpen } from "./lib/engine.mjs";
import { loadGoldenEntries } from "./lib/goldenStore.mjs";
import { Rig, loadScenarios, resolveEntry, findPython } from "./temporal_metrics.mjs";

const HERE = path.dirname(fileURLToPath(import.meta.url));
const REGIONS = { full: [0, 0, 1, 1], thin_wire: [0.03, 0.2, 0.32, 0.66] };

function parse(argv) {
  const a = { scene: "taa_torture_fx", frames: 8, out: null, json: null, exe: null, port: null, flipPkg: null, python: null };
  for (let i = 0; i < argv.length; i++) {
    const k = argv[i];
    const v = () => { if (i + 1 >= argv.length) throw new Error(`${k} に値が要る`); return argv[++i]; };
    if (k === "--scene") a.scene = v();
    else if (k === "--frames") a.frames = Number(v());
    else if (k === "--out") a.out = v();
    else if (k === "--json") a.json = v();
    else if (k === "--exe") a.exe = v();
    else if (k === "--port") a.port = Number(v());
    else if (k === "--flip-pkg") a.flipPkg = v();
    else if (k === "--python") a.python = v();
    else if (k === "--taa") a.taa = JSON.parse(v());        // 例: '{"varianceGamma":2.0}'（全設定に掛ける。ゴーストなどの調整用）
    else if (k === "--taa-v2") a.taaV2 = JSON.parse(v());   // 例: '{"stableGammaMin":2.0}'
    else throw new Error(`知らない引数: ${k}`);
  }
  return a;
}

const CONFIGS = {
  bilinear:   { upscaler: { mode: "taa" },  taaV2: { quality: 0 }, renderScale: 0.67 },
  taau:       { upscaler: { mode: "taau" }, taaV2: { quality: 0, rcasEnabled: true },  renderScale: 1.0 },
  taauNoRcas: { upscaler: { mode: "taau" }, taaV2: { quality: 0, rcasEnabled: false }, renderScale: 1.0 },
  native:     { upscaler: { mode: "taa" },  taaV2: { quality: 0 }, renderScale: 1.0 },
};

async function main() {
  const args = parse(process.argv.slice(2));
  const cfg = loadScenarios();
  const sc = cfg.scenes[args.scene];
  if (!sc) throw new Error(`手順が無いシーン: ${args.scene}`);
  const entries = loadGoldenEntries(path.join(REPO_ROOT, "tests", "golden")).scenes;
  const entry = resolveEntry(args.scene, sc, entries);
  const common = cfg.common;
  const out = args.out ?? fs.mkdtempSync(path.join(os.tmpdir(), "taau_eval_"));
  fs.mkdirSync(out, { recursive: true });
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "taau_eval_proj_"));
  const projCopy = path.join(tmp, "proj");
  fs.cpSync(resolveProject(entry.project), projCopy, { recursive: true });   // 自動保存でリポジトリのシーンを書き換えない

  const exe = args.exe ?? findDefaultExe();
  const eng = await launchEngine({ exe, project: projCopy, scene: entry.scene, port: args.port ?? undefined });
  const files = { ref: [], configs: {} };
  try {
    const c = await connect(eng.port);
    for (let i = 0; i < 600; i++) {
      const p = await c.call("ping");
      if (p.currentScene === entry.scene && !p.sceneLoading) break;
      try { await c.call("open_scene", { path: entry.scene }, 300_000); } catch { /* 読み込み中 */ }
      await sleep(500);
    }
    await c.call("set_taa", { enabled: true, ...(args.taa ?? {}) });
    if (args.taaV2) await c.call("set_taa_v2", args.taaV2);   // 全設定に先に掛ける（設定ごとの値が後から上書きする）
    const hide = sc.phases?.flicker?.hide ?? [];
    const run = async (tag, n) => {
      const rig = new Rig(c, { position: entry.camera.position, target: entry.camera.target }, common, out);
      await rig.setCamera({ position: entry.camera.position, target: entry.camera.target });
      for (const e of hide) await rig.hide(e, [0, -50, 0]);
      await rig.rotate("FenceHub", [0, 0, 0]);
      await rig.advance(common.warmupFrames + common.settleFrames);
      const f = [];
      for (let k = 0; k < n; k++) f.push(await rig.capture(tag));
      return f;
    };
    // set_view_size で固定すると render_scale が無視される（bilinear が native と同じになる）ので、表示解像度は固定しない。
    // 表示解像度は render_scale 1.0 のときの出力解像度（既定のヘッドレスのビュー）。参照はその 2 倍を固定して撮る。
    await c.call("set_view_size", { width: 0, height: 0 });
    await c.call("set_upscaler", { mode: "taa" });
    await c.call("set_render_scale", { scale: 1.0 });
    await c.call("step_frames", { frames: 4 });
    const up = await c.call("get_upscaler");
    const dispW = up.outputResolution.width, dispH = up.outputResolution.height;
    console.log(`表示解像度 ${dispW}x${dispH}`);
    for (const [name, s] of Object.entries(CONFIGS)) {
      await c.call("set_upscaler", s.upscaler);
      await c.call("set_taa_v2", s.taaV2);
      await c.call("set_render_scale", { scale: s.renderScale });
      files.configs[name] = await run(name, args.frames);
      console.log(`${name}: ${files.configs[name].length} 枚`);
    }
    // 参照: 表示解像度の 2 倍の TAA（V1）で 64 フレーム蓄積
    await c.call("set_upscaler", { mode: "taa" });
    await c.call("set_taa_v2", { quality: 0 });
    await c.call("set_render_scale", { scale: 1.0 });
    await c.call("set_view_size", { width: dispW * 2, height: dispH * 2 });
    files.ref = await run("ref", 64);
    await c.call("set_view_size", { width: 0, height: 0 });
  } finally {
    eng.kill();
    for (let i = 0; i < 100 && (await portOpen(eng.port, 150)); i++) await sleep(300);
  }
  const manifest = path.join(out, "taau_eval_manifest.json");
  fs.writeFileSync(manifest, JSON.stringify({ ref: files.ref, configs: files.configs, regions: REGIONS, refScale: 2 }));
  const python = findPython(args.python);
  const pyArgs = ["-X", "utf8", path.join(HERE, "taau_flip.py"), manifest];
  if (args.flipPkg) pyArgs.push("--flip-pkg", args.flipPkg);
  const r = spawnSync(python, pyArgs, { encoding: "utf8", maxBuffer: 64 * 1024 * 1024 });
  if (r.status !== 0) throw new Error(`FLIP の計算に失敗: ${r.stderr || r.stdout}`);
  const flip = JSON.parse(r.stdout);
  const table = {};
  for (const reg of Object.keys(REGIONS)) {
    const base = flip.bilinear[reg].mean;
    table[reg] = {
      bilinear: base, native: flip.native[reg].mean, taau: flip.taau[reg].mean, taauNoRcas: flip.taauNoRcas[reg].mean,
      taauVsBilinear: 1 - flip.taau[reg].mean / base,   // 正 = TAAU の方が良い（20% 以上が合格）
    };
  }
  const result = { scene: args.scene, frames: args.frames, flip, table };
  console.log(JSON.stringify(table, null, 1));
  if (args.json) fs.writeFileSync(args.json, JSON.stringify(result, null, 1));
  fs.rmSync(tmp, { recursive: true, force: true });
}

main().catch((e) => { console.error(e.stack ?? String(e)); process.exit(1); });
