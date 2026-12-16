// UI v2（A+ の自前レンダラー。R0）の実機チェック。窓・カーソル・音は使わない（--background + MCP）。
//   node tools/bench/ui_v2_e2e.mjs [--exe <DX12Engine.exe のあるフォルダ>] [--shots <出力フォルダ>] [--warm 6000] [--window 120]
//
// 3 本の起動を順に測る（どれも使い捨てのプロジェクト）:
//   off      : 引数なし（ui.v2 既定 OFF。既定の見た目・コストの基準）
//   v2       : --ui-v2（形の層だけ有効。ギャラリーは閉じる）
//   gallery  : --ui-v2-gallery（ギャラリー窓を開く）→ imgui_screenshot を 2 枚撮る
// それぞれ perf_stats（frameMs / cpu.workMs / gpuPassMs.ui・total）を出し、gallery は形の層の GPU 時間（タイムスタンプ）と CPU 時間を
// エンジンのログ（"UI v2 ギャラリー:" の行）から拾う。最後に instance とプロジェクトを消す。
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { launchInstance, connect, sleep, REPO_ROOT } from "./lib/engine.mjs";

const args = process.argv.slice(2);
const argOf = (k, d) => { const i = args.indexOf(k); return i >= 0 ? args[i + 1] : d; };
const buildDir = argOf("--exe", path.join(REPO_ROOT, "build", "release"));
const shotsDir = path.resolve(argOf("--shots", path.join(os.tmpdir(), "uiv2-shots")));
const warmMs = Number(argOf("--warm", "6000"));
const windowFrames = Number(argOf("--window", "120"));
fs.mkdirSync(shotsDir, { recursive: true });

let failures = 0;
const check = (cond, msg) => { if (!cond) { failures++; console.log(`FAIL ${msg}`); } else console.log(`ok   ${msg}`); };

const project = fs.mkdtempSync(path.join(os.tmpdir(), "uiv2-proj-"));
fs.mkdirSync(path.join(project, "assets", "scenes"), { recursive: true });
fs.writeFileSync(path.join(project, "UiV2E2E.dx12proj"), JSON.stringify({
  assetsDir: "assets", defaultScene: "scenes/main.json", lastOpenedScene: "", name: "UiV2E2E", scriptsDir: "scripts", version: "0.1.0",
}, null, 2));
const tr = (p) => ({ position: p, rotation: [0, 0, 0], scale: [1, 1, 1] });
fs.writeFileSync(path.join(project, "assets", "scenes", "main.json"), JSON.stringify({
  skybox: { iblIntensity: 1, skyboxIntensity: 1, drawSkybox: true },
  entities: [
    { name: "Sun", directionalLight: { direction: [-0.4, -1, -0.3], color: [1, 1, 1], intensity: 3 }, transform: tr([0, 5, 0]) },
    { name: "Cam", transform: tr([0, 2, -6]), camera: { fovDegrees: 55, nearClip: 0.1, farClip: 100, isActive: true } },
    { name: "Floor", primitive: "plane", primitiveSize: 20, color: [0.4, 0.4, 0.42], transform: tr([0, 0, 0]) },
    { name: "Box", primitive: "box", color: [0.8, 0.2, 0.2], transform: tr([0, 1, 0]) },
  ],
}, null, 2));

const results = {};
const instances = [];

async function run(mode, extra) {
  const name = `uiv2-${mode}`;
  const inst = await launchInstance({ name, project, buildDir, mode: "background", extraArgs: ["--scene", "scenes/main.json", "--no-dred", ...extra] });
  instances.push({ name, inst });
  const c = await connect(inst.port);
  const raw = c.call.bind(c);
  c.call = async (m, p, t) => { const r = await raw(m, p, t); return r && typeof r.result === "object" && r.result !== null ? r.result : r; };
  try {
    await c.call("ping", {});
    { const { token } = await c.call("guard_token", { method: "eval_lua" }); await c.call("eval_lua", { code: "audio:setMasterVolume(0)", confirm_token: token }); }
    await sleep(warmMs);
    const ps = await c.call("perf_stats", { window: windowFrames });
    const row = {
      fps: ps.fps, frameMsAvg: ps.frameMs?.avg, frameMsP95: ps.frameMs?.p95,
      cpuWorkMs: ps.cpu?.workMs, gpuTotalMs: ps.gpuPassMs?.total, gpuUiMs: ps.gpuPassMs?.ui, gpuMainSceneMs: ps.gpuPassMs?.mainScene,
      cpuScope: ps.cpuScopeMs ? { editorUi: ps.cpuScopeMs.editorUi, imgui: ps.cpuScopeMs.imgui } : undefined,
    };
    results[mode] = row;
    console.log(`[${mode}]`, JSON.stringify(row));
    if (mode === "gallery") {
      for (const n of ["gallery_a", "gallery_b"]) {
        const p = path.join(shotsDir, `${n}.png`);
        await c.call("imgui_screenshot", { path: p });
        check(fs.existsSync(p) && fs.statSync(p).size > 20000, `スクショ ${n}.png（${fs.existsSync(p) ? fs.statSync(p).size : 0} bytes）`);
        await sleep(1500);
      }
      // 操作できる部品: ホバーで補間が動く（--background は即時だが、描画が壊れないこと）
      const f = await c.call("imgui_find", { label: "uiv2.gallery", contains: true }).catch(() => null);
      console.log("find uiv2.gallery:", JSON.stringify(f)?.slice(0, 200));
    }
  } finally {
    c.close();
    inst.kill();
  }
  return inst;
}

function grepLog(instDir, pattern) {
  const out = [];
  const stack = [instDir];
  while (stack.length) {
    const d = stack.pop();
    let ents = [];
    try { ents = fs.readdirSync(d, { withFileTypes: true }); } catch { continue; }
    for (const e of ents) {
      const p = path.join(d, e.name);
      if (e.isDirectory()) { if (!/shaders|assets|node_modules/.test(e.name)) stack.push(p); }
      else if (/\.log$/i.test(e.name)) {
        try { for (const l of fs.readFileSync(p, "utf8").split("\n")) if (pattern.test(l)) out.push(l.trim()); } catch { /* 読めない */ }
      }
    }
  }
  return out;
}

try {
  await run("off", ["--ui-v1"]);
  await run("v2", ["--ui-v2"]);
  const g = await run("gallery", ["--ui-v2-gallery"]);
  const lines = grepLog(g.dir, /UI v2/);
  console.log("---- エンジンのログ（UI v2）----");
  for (const l of lines.slice(0, 12)) console.log(l);
  check(lines.some((l) => /形の層 OK/.test(l)), "形の層の PSO が作れた（ログ: 形の層 OK）");
  check(lines.some((l) => /ギャラリー:/.test(l)), "ギャラリーの計測行がログに出る");
  const off = results.off, v2 = results.v2, gal = results.gallery;
  if (off && gal) {
    const d = (a, b) => (a != null && b != null ? (b - a).toFixed(3) : "n/a");
    console.log("---- 増分（gallery - off）----");
    console.log(`frameMs avg: ${d(off.frameMsAvg, gal.frameMsAvg)}  cpu.workMs: ${d(off.cpuWorkMs, gal.cpuWorkMs)}  gpu total: ${d(off.gpuTotalMs, gal.gpuTotalMs)}  gpu ui: ${d(off.gpuUiMs, gal.gpuUiMs)}`);
    console.log(`v2 のみ（v2 - off）: frameMs ${d(off.frameMsAvg, v2?.frameMsAvg)}  cpu ${d(off.cpuWorkMs, v2?.cpuWorkMs)}  gpu ${d(off.gpuTotalMs, v2?.gpuTotalMs)}`);
  }
} catch (e) {
  failures++;
  console.log("EXCEPTION", e && e.stack ? e.stack : e);
} finally {
  for (const { inst } of instances) { try { inst.kill(); } catch { /* 済 */ } }
  try { fs.rmSync(project, { recursive: true, force: true }); } catch { /* 使用中 */ }
}
console.log(failures ? `FAILED (${failures})` : "PASSED");
process.exit(failures ? 1 : 0);
