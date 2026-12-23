// RT 反射・RT 影のデノイザ V1 / V2 とハーフ / フルの道を、Epic のプリセットで流し、D3D12 デバッグレイヤーの指摘を数える。
//   node tools/bench/rt_d3d_check.mjs --out <フォルダ> [--exe <DX12Engine.exe>] [--frames 200]
// 続けて SSILVB（ssgi.algorithm=1）と従来の GTAO / SSGI の切り替え・カメラの飛び・検査表示も流す（ssilvb_check --d3d-debug と同じ道。Python が要らない）。
// 指摘が「0 件」でも、レイヤーが入っていない・RT が動いていないなら合格にしない（どの DLL が読まれたか、RT の GPU 時間も残す）。
// 終了コード: 0 = 有効で ERROR 0 件 / 1 = ERROR あり・失敗 / 4 = 未確認（レイヤーが無効か、RT のパスが動いていない・ほかのエンジンが動いている）
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { REPO_ROOT, findDefaultExe, launchEngine } from "./lib/engine.mjs";
import { connectAlive, openScene, runningEngines } from "./gfx_ladder.mjs";

const arg = (k, d) => { const i = process.argv.indexOf(`--${k}`); return i > 0 ? process.argv[i + 1] : d; };
const out = path.resolve(arg("out", "rt_d3d_check")), frames = Number(arg("frames", 200));
fs.mkdirSync(out, { recursive: true });
if ((await runningEngines())?.length) { console.error("ほかのエンジンが動いているので始めない"); process.exit(4); }
process.env.DX12_D3D_DEBUG = "1";

const proj = fs.mkdtempSync(path.join(os.tmpdir(), "rt-d3d-"));
fs.cpSync(path.join(REPO_ROOT, "tests", "golden", "projects", "showcase", "sc1_yard"), proj, { recursive: true });
const steps = [];
let eng = null, c = null, failed = null, log = [];
try {
  eng = await launchEngine({ exe: arg("exe", findDefaultExe()), project: proj, scene: "scenes/sc1_yard.json", name: "rt-d3d-check", extraArgs: ["--no-dred"] });
  c = await connectAlive(eng, Number(fs.readFileSync(path.join(eng.dir, "engine.pid"), "utf8")));
  // 庭 = 実際の物の多い場面、新規シーン = Epic のプロファイルで始まる場面
  for (const s of [{ name: "sc1_yard", scene: "scenes/sc1_yard.json", camera: [[3.5, 1.5, -4.5], [0, 1, 0]] }, { name: "new_scene", newScene: true, camera: [[4, 3, -9], [0, 0.5, 0]] }]) {
    await openScene(c, s);
    await c.call("set_view_size", { width: 1920, height: 1080 });
    await c.call("set_editor_camera", { position: s.camera[0], target: s.camera[1] });
    await c.call("set_quality_preset", { preset: "epic" }, 60_000);
    for (const [v2, half] of [[true, true], [true, false], [false, true], [true, true]]) {   // 最後は V1 から V2 へ戻る切り替え
      const want = { shadowEnabled: true, shadowDenoise: true, shadowDenoiseV2: v2, reflectionsEnabled: true, reflectionDenoiseV2: v2, reflectionHalfRes: half };
      await c.call("set_dxr", want, 60_000);
      const g = (await c.call("benchmark", { frames, uncap: false }, 300_000)).gpuPassMs ?? {}, d = await c.call("get_dxr");
      const ms = { rtReflection: g.rtReflection ?? 0, rtScreen: g.rtScreen ?? 0, rtShadowDenoise: g.rtShadowDenoise ?? 0 };
      const ran = Object.entries(want).every(([k, v]) => d[k] === v) && d.shadowActive && d.tlasReady && Object.values(ms).every((x) => x > 0);
      steps.push({ scene: s.name, v2, half, frames, ran, ms });
      console.log(`${s.name} V${v2 ? 2 : 1} ${half ? "ハーフ" : "フル"} ${frames} フレーム: ${ran ? "動いた" : "動いていない"} ${JSON.stringify(ms)}`);
    }
    await c.call("set_shading", { shadingRevision: 2 }, 60_000); await c.call("set_ssao", { enabled: true }, 60_000);
    const lvb = (sliceCount, sliceSteps) => ({ enabled: false, algorithm: 1, sliceCount, sliceSteps });
    for (const [name, a] of [["GTAO", { enabled: false, algorithm: 0 }], ["GTAO+SSGI", { enabled: true, algorithm: 0, intensity: 0.8 }], ["SSILVB 1x12", lvb(1, 12)], ["SSILVB 2x12", lvb(2, 12)], ["SSILVB 3x16", lvb(3, 16)], ["GTAO", { enabled: false, algorithm: 0 }], ["SSILVB 2x12", lvb(2, 12)]]) {
      await c.call("set_ssgi", a, 60_000);
      const g = (await c.call("benchmark", { frames, uncap: false }, 300_000)).gpuPassMs ?? {}, d = await c.call("get_ssgi");
      const ran = d.algorithm === a.algorithm && !!d.ssilvbActive === (a.algorithm === 1) && g.ssLighting > 0;
      if (a.algorithm === 1) for (const [p, t] of [[s.camera[1], s.camera[0]], s.camera]) {   // カットと同じ飛び
        await c.call("set_editor_camera", { position: [p[0], p[1] + 1, p[2]], target: t }); await c.call("benchmark", { frames: 20, uncap: false }, 60_000);
      }
      steps.push({ scene: s.name, mode: name, frames, ran, ms: { ssLighting: g.ssLighting ?? 0, screenSpaceGi: g.screenSpaceGi ?? 0 } });
      console.log(`${s.name} ${name}: ${ran ? "動いた" : "動いていない"} ${JSON.stringify(steps.at(-1).ms)}`);
    }
    await c.call("set_editor_camera", { position: s.camera[0], target: s.camera[1] });
    for (const mode of ["ao", "ssgi"]) await c.call("render_debug", { mode, frames: 60, path: path.join(out, `dbg_${s.name}_${mode}.png`) }, 240_000);
  }
} catch (e) { failed = String(e.stack ?? e); console.log(`FAIL ${failed}`); }
finally {
  if (eng) {
    try { log = fs.readFileSync(path.join(eng.dir, "dx12_engine.log"), "utf8").split(/\r?\n/); fs.writeFileSync(path.join(out, "engine.log"), log.join("\n")); } catch { console.log("ログが読めない"); }
    c?.close(); eng.kill();
  }
  for (let i = 0; i < 10; i++) { try { fs.rmSync(proj, { recursive: true, force: true }); break; } catch { await new Promise((r) => setTimeout(r, 500)); } }
}
const has = (t) => log.some((l) => l.includes(t));
const layer = { enabled: has("D3D12 Debug Layer enabled"), infoQueue: has("D3D12 InfoQueue: メッセージをエンジンログへ"), refused: has("D3D12GetDebugInterface が失敗"), dll: log.find((l) => l.includes("D3D12 SDKLayers:"))?.split("D3D12 SDKLayers:")[1].trim() ?? null };
const kinds = {};
for (const l of log) { const id = /\[D3D12 id=(\d+)\]/.exec(l)?.[1]; if (id) (kinds[id] ??= { count: 0, error: /\[(error|critical)\]/i.test(l), first: l.slice(0, 500) }).count++; }
const errors = Object.values(kinds).filter((k) => k.error).reduce((n, k) => n + k.count, 0);
const verified = layer.enabled && layer.infoQueue && steps.length === 22 && steps.every((s) => s.ran);
fs.writeFileSync(path.join(out, "result.json"), JSON.stringify({ tool: "rt_d3d_check", failed, layer, verified, errors, kinds, steps }, null, 1));
console.log(`デバッグレイヤー: ${layer.enabled && layer.infoQueue ? "有効" : "無効"}（${layer.dll ?? "DLL の記録なし"}）`);
for (const [id, k] of Object.entries(kinds)) console.log(`  id=${id} ${k.count} 件 ${k.first}`);
console.log(failed || errors ? `NG: ERROR ${errors} 件` : verified ? "OK: ERROR 0 件" : "未確認: レイヤーが無効か、動いていないパスがある");
process.exit(failed || errors ? 1 : verified ? 0 : 4);
