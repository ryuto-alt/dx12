// temporal_metrics.mjs の単体テスト（エンジンも GPU も要らない）。
//   node --test tools/bench/temporal_metrics.test.mjs
// Python（numpy）が無い環境では、Python を呼ぶテストだけ SKIP にする。
import test from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { spawnSync } from "node:child_process";
import { REPO_ROOT } from "./lib/engine.mjs";
import { loadGoldenEntries } from "./lib/goldenStore.mjs";
import { parseArgs, findPython, driveState, phaseManifest, phaseKind, runTrail, runRegionStd, stdRatio, Rig, trailPosition, resolveEntry, scenePositions, loadScenarios, analyzeManifest, compareResults, energyCheck } from "./temporal_metrics.mjs";

const python = findPython(null);
const hasNumpy = (() => { try { return spawnSync(python, ["-I", "-c", "import numpy"], { encoding: "utf8" }).status === 0; } catch { return false; } })();

function writePfm(file, w, h, fn) {
  const buf = Buffer.alloc(w * h * 12);
  for (let y = 0; y < h; y++) for (let x = 0; x < w; x++) {
    const v = fn(x, y);
    const o = ((h - 1 - y) * w + x) * 12;            // PFM は下から上
    buf.writeFloatLE(v, o); buf.writeFloatLE(v, o + 4); buf.writeFloatLE(v, o + 8);
  }
  fs.writeFileSync(file, Buffer.concat([Buffer.from(`PF\n${w} ${h}\n-1.0\n`, "latin1"), buf]));
  return file;
}

test("parseArgs: シーン・phase・repeat・settings", () => {
  const a = parseArgs(["--scene", "taa_torture,dof_chart", "--phase", "flicker,ghost", "--repeat", "2", "--settings", '{"taa":{"enabled":false}}', "--keep-frames"]);
  assert.deepEqual(a.scenes, ["taa_torture", "dof_chart"]);
  assert.deepEqual(a.phases, ["flicker", "ghost"]);
  assert.equal(a.repeat, 2); assert.equal(a.keepFrames, true);
  assert.deepEqual(a.settings, { taa: { enabled: false } });
  assert.throws(() => parseArgs(["--repeat", "9"]));
  assert.throws(() => parseArgs(["--nope"]));
  assert.throws(() => parseArgs(["--scene"]));
});

test("findPython: 明示 > 環境変数 > tools/parity の venv > python", () => {
  assert.equal(findPython("X.exe", {}, () => true), "X.exe");
  assert.equal(findPython(null, { UNO_BENCH_PYTHON: "Y.exe" }, () => true), "Y.exe");
  assert.match(findPython(null, {}, (p) => p.endsWith("python.exe")).split(path.sep).join("/"), /tools\/parity\/\.venv\/Scripts\/python\.exe$/);
  assert.equal(findPython(null, {}, () => false), "python");
});

test("driveState: 回転とカメラのパンは k に比例", () => {
  const d = { rotationPerFrame: [0, 0, 25], cameraPanPerFrame: [0.04, 0, 0] };
  const s = driveState(d, 4, { position: [0, 1, -5], target: [0, 1, 2] });
  assert.deepEqual(s.rotation, [0, 0, 100]);
  assert.deepEqual(s.camera.position.map((v) => +v.toFixed(6)), [0.16, 1, -5]);
  assert.deepEqual(s.camera.target.map((v) => +v.toFixed(6)), [0.16, 1, 2]);
  assert.equal(driveState({}, 3, null).camera, null);
});

test("phaseManifest: ghost は visibleFrames-1 がピーク、ssim は refCount の既定 4", () => {
  assert.equal(phaseManifest("ghost", { visibleFrames: 12, region: [0, 0, 1, 1] }, ["a"]).peakIndex, 11);
  assert.equal(phaseManifest("ssim", {}, ["a"]).refCount, 4);
  assert.equal(phaseManifest("flicker", {}, ["a"]).region, null);
});

test("手順のシーンは tests/golden/entries に有り、動かす対象は生成したシーンに存在する", () => {
  const cfg = loadScenarios();
  const entries = loadGoldenEntries(path.join(REPO_ROOT, "tests", "golden")).scenes;
  for (const [name, sc] of Object.entries(cfg.scenes)) {
    const e = resolveEntry(name, sc, entries);
    const scene = JSON.parse(fs.readFileSync(path.join(REPO_ROOT, e.project, "assets", e.scene), "utf8"));
    const names = new Set(scene.entities.map((x) => x.name));
    const need = [];
    for (const p of Object.values(sc.phases ?? {})) { if (p.entity) need.push(p.entity); if (p.drive?.entity) need.push(p.drive.entity); for (const h of p.hide ?? []) need.push(h); }
    if (sc.energy?.drive?.entity) need.push(sc.energy.drive.entity);
    if (sc.energy?.centerEntity) need.push(sc.energy.centerEntity);
    for (const n of need) assert.ok(names.has(n), `${name}: エンティティ ${n} がシーンに無い`);
    for (const p of Object.values(sc.phases ?? {})) if (p.region) assert.ok(p.region.length === 4 && p.region.every((v) => v >= 0 && v <= 1), `${name}: region`);
  }
});

test("phaseKind / phaseManifest: 段階名と計算の種類が違う段階（thin_wire / particle_trail）", () => {
  assert.equal(phaseKind("ghost", {}), "ghost");
  assert.equal(phaseKind("thin_wire", { kind: "flicker" }), "flicker");
  const m = phaseManifest("particle_trail", { kind: "trail", moveFrames: 12, region: [0, 0, 1, 1] }, ["a"]);
  assert.deepEqual([m.kind, m.moveFrames, m.bgCount, m.peakWindow], ["trail", 12, 4, 4]);
  assert.equal(phaseManifest("thin_wire", { kind: "flicker" }, ["a"]).kind, "flicker");
  assert.equal(phaseManifest("ghost", { visibleFrames: 5 }, ["a"]).kind, undefined);   // 既存の段階の manifest は変わらない
});

test("trailPosition: path は start + perFrame * k、無ければ visiblePosition", () => {
  assert.deepEqual(trailPosition({ path: { start: [-1.6, 2.4, -0.5], perFrame: [0.2, 0, 0] } }, 5).map((v) => +v.toFixed(6)), [-0.6, 2.4, -0.5]);
  assert.deepEqual(trailPosition({ visiblePosition: [0, 0.05, -1] }, 7), [0, 0.05, -1]);
});

test("resolveEntry: 自分の入口 > entry.from（scene だけ差し替え）> エラー", () => {
  const entries = [{ name: "taa_torture", scene: "scenes/taa_torture.json", camera: { position: [0, 1, 0], target: [0, 1, 1] } }];
  assert.equal(resolveEntry("taa_torture", {}, entries), entries[0]);
  const fx = resolveEntry("taa_torture_fx", { entry: { from: "taa_torture", scene: "scenes/taa_torture_fx.json" } }, entries);
  assert.equal(fx.name, "taa_torture_fx"); assert.equal(fx.scene, "scenes/taa_torture_fx.json"); assert.deepEqual(fx.camera, entries[0].camera);
  assert.throws(() => resolveEntry("nope", {}, entries), /entries/);
  assert.throws(() => resolveEntry("x", { entry: { from: "zzz" } }, entries), /entry\.from/);
});

test("taa_torture_fx: taa_torture の全エンティティを同じ順で含み、足したものは画面の外（y=-50）か左端に置く", () => {
  const dir = path.join(REPO_ROOT, "tests", "golden", "projects", "post_image");
  const base = JSON.parse(fs.readFileSync(path.join(dir, "assets", "scenes", "taa_torture.json"), "utf8"));
  const fx = JSON.parse(fs.readFileSync(path.join(dir, "assets", "scenes", "taa_torture_fx.json"), "utf8"));
  assert.deepEqual(fx.entities.slice(0, base.entities.length), base.entities);
  assert.deepEqual(fx.taa, base.taa);
  const pos = scenePositions(dir, "scenes/taa_torture_fx.json");
  assert.deepEqual(pos.TrailEmitter, [0, -50, 0]);
  assert.deepEqual(pos.Campfire, [0, -50, 0]);
  const names = fx.entities.map((e) => e.name);
  assert.equal(new Set(names).size, names.length, "名前が重複している");
  for (const n of ["WireMesh", "PowerLine", "WireMesh_V_24", "WireMesh_H_18", "PowerLine_2_17"]) assert.ok(names.includes(n), n);
  assert.ok(fx.entities.find((e) => e.name === "Campfire").vfx.asset.endsWith("p_campfire.uvfx"));
  assert.ok(fs.existsSync(path.join(REPO_ROOT, "assets", fx.entities.find((e) => e.name === "Campfire").vfx.asset)));
  // 細い棒は画素より細い（0.02 m 未満）
  for (const e of fx.entities.filter((x) => /^(WireMesh_[VH]_|PowerLine_\d+_)/.test(x.name))) assert.ok(Math.min(...e.transform.scale) <= 0.012 + 1e-9, e.name);
  // 退避させる粒子源と動かす放出器は、すべて taa_torture_fx のシーンにある（上の「動かす対象」の検査が見る）
  const cfg = loadScenarios();
  const sp = cfg.scenes.taa_torture_fx.phases;
  assert.equal(sp.particle_trail.moveFrames, 12); assert.equal(sp.particle_trail.afterFrames, 24);
  assert.equal(sp.thin_wire.kind, "flicker");
});

test("Python: 合成の PFM から指標が出て、2 回の差が 1% 以内になる", { skip: !hasNumpy && "numpy が無い" }, () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "tm-test-"));
  try {
    const W = 64, H = 48;
    const orb = (lvl) => (x, y) => 0.1 + (x >= 28 && x < 36 && y >= 20 && y < 28 ? lvl : 0);
    const files = [];
    for (let i = 0; i < 6; i++) files.push(writePfm(path.join(dir, `g${i}.pfm`), W, H, orb(10)));
    for (let i = 0; i < 10; i++) files.push(writePfm(path.join(dir, `g${6 + i}.pfm`), W, H, orb(0)));
    const still = Array.from({ length: 6 }, (_, i) => writePfm(path.join(dir, `f${i}.pfm`), W, H, () => 0.5));
    const man = { exposure: 1, phases: {
      flicker: phaseManifest("flicker", { region: [0, 0, 1, 1] }, still),
      ghost: phaseManifest("ghost", { visibleFrames: 6, region: [0.3, 0.3, 0.7, 0.7] }, files),
      ssim: phaseManifest("ssim", { refCount: 2 }, still),
    } };
    const a = analyzeManifest(python, man, dir);
    const b = analyzeManifest(python, man, dir);
    assert.ok(a.flicker.meanStd < 1e-9);
    assert.ok(a.ghost.meanRatio < 1e-6 && a.ghost.peakEnergy > 100);
    assert.ok(a.ssim.min > 0.999);
    const c = compareResults(python, a, b, dir);
    assert.equal(c.within1pct, true); assert.equal(c.maxRelDiff, 0);
    const e = energyCheck(python, still[0], writePfm(path.join(dir, "b.pfm"), W, H, () => 0.5 * 1.1), {});
    assert.ok(Math.abs(e.total.ratio - 1.1) < 1e-4);
  } finally { fs.rmSync(dir, { recursive: true, force: true }); }
});

test("Python: particle_trail（kind trail）は消した後の尾の合計を出し、尾が無ければ 0、2 回の差は 0", { skip: !hasNumpy && "numpy が無い" }, () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "tm-trail-"));
  try {
    const W = 64, H = 48;
    const blob = (lvl) => (x, y) => 0.1 + (x >= 20 && x < 40 && y >= 10 && y < 30 ? lvl : 0);
    const mk = (tag, tail) => {
      const files = [];
      for (let i = 0; i < 8; i++) files.push(writePfm(path.join(dir, `${tag}${i}.pfm`), W, H, blob(10)));
      for (let i = 0; i < 12; i++) files.push(writePfm(path.join(dir, `${tag}${8 + i}.pfm`), W, H, blob(tail * Math.pow(0.5, i))));
      return files;
    };
    const spec = { kind: "trail", moveFrames: 8, region: [0, 0, 1, 1] };
    const none = analyzeManifest(python, { exposure: 1, phases: { particle_trail: phaseManifest("particle_trail", spec, mk("n", 0)) } }, dir).particle_trail;
    const tail = analyzeManifest(python, { exposure: 1, phases: { particle_trail: phaseManifest("particle_trail", spec, mk("t", 5)) } }, dir);
    assert.equal(none.tailEnergy, 0);
    const t = tail.particle_trail;
    // 尾の初項 5 の半減（5 → 2.5 → ...）。ピーク 10 に対して合計は 1 + 0.5 + 0.25 ...（しきい値 1% で下の方は数えない）
    assert.ok(t.tailRatio > 0.9 && t.tailRatio < 1.01, `tailRatio=${t.tailRatio}`);
    assert.equal(t.halfLifeFrames, 1);   // 初項 5 は ピーク 10 の半分（しきい値の 1% を引くので 0.495 < 0.5）
    assert.ok(Math.abs(t.tailEnergy / t.peakEnergy - t.tailRatio) < 1e-12);
    assert.equal(compareResults(python, tail, tail, dir).maxRelDiff, 0);
    assert.throws(() => analyzeManifest(python, { exposure: 1, phases: { x: { kind: "trail", files: mk("e", 1).slice(0, 8), moveFrames: 8, region: null } } }, dir), /moveFrames/);
  } finally { fs.rmSync(dir, { recursive: true, force: true }); }
});

test("runTrail: 偽のエンジンで呼び出しの順を確かめる（退避 → 助走 → 動かす → 消して粒子を戻す → 尾 → 戻す）", async () => {
  const calls = [];
  const eng = { call: async (m, a) => { calls.push([m, a]); return m === "screenshot_final" ? { path: a.path } : {}; } };
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "tm-fake-"));
  fs.writeFileSync(path.join(dir, "x.pfm"), "x");
  try {
    const rig = new Rig(eng, { position: [0, 1, 0], target: [0, 1, 1] }, { dt: 1 / 60 }, dir, { Sparks: [1.8, 0.3, 1.0], TrailEmitter: [0, -50, 0] });
    rig.capture = async (tag, o = {}) => { calls.push(["capture", o.resetParticles ? "reset" : ""]); return "f.pfm"; };
    const p = { kind: "trail", entity: "TrailEmitter", moveFrames: 3, afterFrames: 2, path: { start: [0, 2, 0], perFrame: [1, 0, 0] }, hide: ["Sparks"], hiddenPosition: [0, -50, 0], resetParticles: true, region: [0, 0, 1, 1] };
    const m = await runTrail(rig, "particle_trail", p, () => ({ position: [0, 1, 0], target: [0, 1, 1] }), { warmupFrames: 4, settleFrames: 2 });
    const seq = calls.map(([k, a]) => (k === "set_transform" ? `T:${a.name}:${a.position.join(",")}` : k === "step_frames" ? `S:${a.frames}${a.reset_particles ? "r" : ""}` : k === "capture" ? `C${a ? a : ""}` : k));
    assert.deepEqual(seq, ["set_editor_camera", "T:Sparks:0,-50,0", "T:TrailEmitter:0,-50,0", "S:6r",
      "T:TrailEmitter:0,2,0", "C", "T:TrailEmitter:1,2,0", "C", "T:TrailEmitter:2,2,0", "C",
      "T:TrailEmitter:0,-50,0", "Creset", "C", "T:Sparks:1.8,0.3,1", "T:TrailEmitter:0,-50,0"]);
    assert.equal(m.files.length, 5); assert.equal(m.moveFrames, 3); assert.equal(m.kind, "trail");
  } finally { fs.rmSync(dir, { recursive: true, force: true }); }
});

test("runTrail: UnoFX は vfx_seek で時刻を固定してから出し、消すときは 0 秒へ戻す", async () => {
  const calls = [];
  const eng = { call: async (m, a) => { calls.push([m, a]); return {}; } };
  const rig = new Rig(eng, { position: [0, 1, 0], target: [0, 1, 1] }, { dt: 1 / 60 }, ".", {});
  rig.capture = async () => "f.pfm";
  const p = { entity: "Campfire", moveFrames: 2, afterFrames: 2, visiblePosition: [0, 0.05, -1], vfxSeek: { t: 2 }, hiddenPosition: [0, -50, 0], hide: [], resetParticles: true, region: null };
  await runTrail(rig, "particle_trail_fx", p, () => ({ position: [0, 1, 0], target: [0, 1, 1] }), { warmupFrames: 2, settleFrames: 1 });
  const seeks = calls.filter(([k]) => k === "vfx_seek").map(([, a]) => `${a.name}:${a.t}`);
  assert.deepEqual(seeks, ["Campfire:2", "Campfire:0"]);
  const iSeek2 = calls.findIndex(([k, a]) => k === "vfx_seek" && a.t === 2), iPlace = calls.findIndex(([k, a]) => k === "set_transform" && a.position[1] === 0.05);
  assert.ok(iSeek2 >= 0 && iPlace > iSeek2, "時刻を固定してから置く（撮る前に両方済む）");
});

test("editor_grid_horizon: 手順は region_std（baseline と mask あり）で、入口は lookdev_grid を借りる", () => {
  const sp = loadScenarios().scenes.editor_grid_horizon;
  const g = sp.phases.grid_horizon;
  assert.equal(phaseKind("grid_horizon", g), "region_std");
  assert.equal(g.frames, 32);
  assert.ok(g.mask?.calls?.length && g.baseline?.calls?.length && g.camera?.position && g.camera?.target);
  assert.equal(g.maxRatio, undefined, "判定の数値は手順に置かない");
  const m = phaseManifest("grid_horizon", g, ["a"], { maskFile: "m.pfm" });
  assert.equal(m.kind, "region_std"); assert.equal(m.maskFile, "m.pfm");
  assert.equal(parseArgs(["--scene", "editor_grid_horizon", "--max-ratio", "0.5"]).maxRatio, 0.5);
  assert.throws(() => parseArgs(["--max-ratio", "0"]));
});

test("stdRatio: 新/旧の比と合否（旧が 0 のとき）", () => {
  const r = stdRatio({ meanStd: 0.001, rmsStd: 0.002 }, { meanStd: 0.004, rmsStd: 0.004 }, 0.5);
  assert.equal(r.meanStd, 0.25); assert.equal(r.rmsStd, 0.5); assert.equal(r.pass, true);
  assert.equal(stdRatio({ meanStd: 1, rmsStd: 1 }, { meanStd: 0, rmsStd: 0 }, 0.5).pass, false);
  assert.equal(stdRatio({ meanStd: 0, rmsStd: 0 }, { meanStd: 0, rmsStd: 0 }).pass, undefined);
});

test("runRegionStd: 偽のエンジンで マスク撮影 → 新 → 戻す → baseline → 戻す の順、マスクは両方の manifest に入る", async () => {
  const calls = [];
  const eng = { call: async (m, a) => { calls.push(m === "set_viewport_prefs" ? `P:${JSON.stringify(a.grid)}` : m === "set_taa" ? "taa" : m); return {}; } };
  const rig = new Rig(eng, { position: [0, 1, 0], target: [0, 1, 1] }, { dt: 1 / 60 }, ".", {});
  rig.capture = async (tag, o = {}) => { calls.push(`C:${tag}:${o.gizmos}:${o.format}`); return `${tag}.png`; };
  const sp = loadScenarios().scenes.editor_grid_horizon.phases.grid_horizon;
  const p = { ...sp, frames: 2 };
  const out = await runRegionStd(rig, "grid_horizon", p, () => ({ position: [0, 0, 0], target: [0, 0, 1] }), { warmupFrames: 1, settleFrames: 1 });
  const caps = calls.filter((c) => c.startsWith("C:"));
  assert.deepEqual(caps, ["C:grid_horizon_mask:true:png", "C:grid_horizon:true:png", "C:grid_horizon:true:png", "C:grid_horizon_baseline:true:png", "C:grid_horizon_baseline:true:png"]);
  assert.ok(calls.indexOf('P:{"legacy":true}') > calls.lastIndexOf("C:grid_horizon:true:png"), "baseline の設定は新の撮影の後");
  assert.equal(calls.at(-1), 'P:{"legacy":false}', "最後に旧のグリッドを戻す");
  assert.deepEqual(Object.keys(out), ["grid_horizon", "grid_horizon_baseline"]);
  assert.equal(out.grid_horizon.maskFile, "grid_horizon_mask.png"); assert.equal(out.grid_horizon_baseline.maskFile, "grid_horizon_mask.png");
  assert.equal(out.grid_horizon_baseline.kind, "region_std");
});

test("Python: region_std（マスク内の標準偏差）と --ratio の CLI、2 回の差は 0", { skip: !hasNumpy && "numpy が無い" }, () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "tm-rs-"));
  try {
    const W = 64, H = 48;
    const mask = writePfm(path.join(dir, "mask.pfm"), W, H, (x, y) => (y === 24 ? 5 : 0));
    const mk = (tag, amp) => Array.from({ length: 10 }, (_, i) => writePfm(path.join(dir, `${tag}${i}.pfm`), W, H, (x, y) => (y === 24 ? 1 + amp * (((x * 7 + i * 13) % 5) - 2) / 2 : 0.2)));
    const man = (files) => ({ exposure: 1, phases: { g: phaseManifest("g", { kind: "region_std", region: [0, 0, 1, 1] }, files, { maskFile: mask }) } });
    const a = analyzeManifest(python, man(mk("n", 0.1)), dir);
    const b = analyzeManifest(python, man(mk("o", 0.6)), dir);
    assert.equal(a.g.pixels, W); assert.ok(a.g.meanStd > 0 && a.g.meanStd < b.g.meanStd);
    assert.equal(compareResults(python, a, analyzeManifest(python, man(mk("n", 0.1)), dir), dir).maxRelDiff, 0);
    fs.writeFileSync(path.join(dir, "a.json"), JSON.stringify(a)); fs.writeFileSync(path.join(dir, "b.json"), JSON.stringify(b));
    const r = spawnSync(python, ["-I", path.join(REPO_ROOT, "tools", "bench", "temporal_metrics.py"), "--ratio", path.join(dir, "a.json"), path.join(dir, "b.json"), "--max-ratio", "0.5"], { encoding: "utf8", env: { ...process.env, PYTHONUTF8: "1" } });
    assert.equal(r.status, 0, r.stderr);
    const j = JSON.parse(r.stdout);
    assert.ok(j.ratio.g.meanStd < 0.5 && j.ratio.g.pass === true);
  } finally { fs.rmSync(dir, { recursive: true, force: true }); }
});
