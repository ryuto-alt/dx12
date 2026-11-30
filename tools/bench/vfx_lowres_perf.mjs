// 半解像度の合成（W2-D3 / VFX-07）の性能・VRAM・ちらつき・速度の測定。vfx_lowres（resolution:half）と vfx_lowres_full（full）を同じ手順で測って比べる。
//   使い方: node tools/bench/vfx_lowres_perf.mjs [--runs 3] [--window 120] [--json out.json] [--exe <exe>] [--only perf,flicker,velocity]
//   手順（各シーン）: Epic、内部 1280x720（set_view_size）、TAA v2 quality 1、vfx_seek t=1（止める）、助走 90 フレーム。
//     perf     : perf_stats(window) の gpuPassMs.vfxDraw を --runs 回の平均。vfx_stats の vramBytes（半解像度の資源を含む）と lowResSize。
//     flicker  : 静止カメラ・固定 dt の 32 フレームを PFM で撮り、画素ごとの時間の標準偏差（畳んだ輝度）の平均を、
//                全解像度の画像の勾配が大きい画素（柱 / 箱の輪郭 = 深度の段差の近く。3px 膨張）のマスクの中で測る。比 = 半 / 全。
//     velocity : vfx_lowres_vel（velocity.write）と vfx_lowres_full（書かない）を render_debug velocity で撮り、(0.5,0.5) から外れた画素の数を数える。
//   合成 + アップサンプルの GPU 時間は専用スコープが無い（GpuTimer へ新しいスコープを足さない約束）ので、VfxDraw の内側で測る分には含まれる。
//   単独の値は出さず、全解像度との VfxDraw の差で「半解像度の導入が得か」を見る。
//   要: DLSS OFF のビルド。エンジンは engine_instance.ps1 --headless（lib/engine.mjs）。窓もマウスも使わない。
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { spawnSync } from "node:child_process";
import { REPO_ROOT, findDefaultExe, resolveProject, launchEngine, connect, sleep, portOpen } from "./lib/engine.mjs";
import { loadGoldenEntries } from "./lib/goldenStore.mjs";
import { loadScenarios, resolveEntry, Rig, findPython } from "./temporal_metrics.mjs";

const argv = process.argv.slice(2);
const opt = (k, d) => { const i = argv.indexOf(k); return i >= 0 ? argv[i + 1] : d; };
const RUNS = Number(opt("--runs", 3));
const WINDOW = Number(opt("--window", 120));
const ONLY = (opt("--only", "perf,flicker,velocity")).split(",");
const exe = opt("--exe", null) ?? findDefaultExe();
const python = findPython(null);
const cfg = loadScenarios();
const entries = loadGoldenEntries(path.join(REPO_ROOT, "tests", "golden")).scenes;
const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "vfxlow-"));
const proj = path.join(tmp, "proj");
const first = entries.find((e) => e.name === "vfx_lowres");
fs.cpSync(resolveProject(first.project), proj, { recursive: true });

async function openScene(eng, scene) {
  for (let i = 0; i < 600; i++) {
    const p = await eng.call("ping");
    if (p.currentScene === scene && !p.sceneLoading) return;
    try { await eng.call("open_scene", { path: scene }, 300_000); } catch (e) { if (!/already in progress/.test(e.message)) throw e; }
    await sleep(500);
  }
  throw new Error("scene not opened");
}

async function withScene(name, fn) {
  const entry = entries.find((e) => e.name === name);
  const eng = await launchEngine({ exe, project: proj, scene: entry.scene });
  let conn;
  try {
    conn = await connect(eng.port);
    await openScene(conn, entry.scene);
    await conn.call("set_quality_preset", { preset: "epic" });
    await conn.call("set_view_size", { width: 1280, height: 720 });
    await conn.call("set_taa", { enabled: true });
    await conn.call("set_taa_v2", { quality: 1 });
    await conn.call("set_editor_camera", { position: entry.camera.position, target: entry.camera.target });
    if (entry.vfxSeek) await conn.call("vfx_seek", entry.vfxSeek);
    await conn.call("step_frames", { frames: 90 }, 300_000);
    return await fn(conn, entry);
  } finally {
    try { conn?.close(); } catch {}
    eng.kill();
    for (let i = 0; i < 100 && (await portOpen(eng.port, 150)); i++) await sleep(300);
  }
}

const out = { exe: path.basename(exe), runs: RUNS, window: WINDOW };

// ---- perf + VRAM ----
if (ONLY.includes("perf")) {
  out.perf = {};
  for (const name of ["vfx_lowres_full", "vfx_lowres"]) {
    out.perf[name] = await withScene(name, async (c) => {
      const vs = [];
      let total = [];
      for (let r = 0; r < RUNS; r++) {
        await c.call("step_frames", { frames: WINDOW }, 300_000);
        const ps = await c.call("perf_stats", { window: WINDOW });
        vs.push(ps.gpuPassMs?.vfxDraw ?? null);
        total.push(ps.gpuPassMs?.total ?? null);
      }
      const st = await c.call("vfx_stats", {});
      const mean = (a) => a.reduce((s, x) => s + x, 0) / a.length;
      return { vfxDrawMs: vs, vfxDrawMeanMs: mean(vs), gpuTotalMeanMs: mean(total), vramBytes: st.vramBytes, lowResActive: st.lowResActive, lowResSize: st.lowResSize,
               lowResFallback: st.lowResFallback, lowResEdgePct: st.lowResEdgePct, halfInstances: st.halfInstances };
    });
  }
  const f = out.perf.vfx_lowres_full, h = out.perf.vfx_lowres;
  out.perfSummary = {
    vfxDrawFullMs: f.vfxDrawMeanMs, vfxDrawHalfMs: h.vfxDrawMeanMs,
    reductionPct: 100 * (1 - h.vfxDrawMeanMs / f.vfxDrawMeanMs),
    vramIncreaseMB: (h.vramBytes - f.vramBytes) / (1024 * 1024),
  };
}

// ---- flicker ----
const PYF = `
import sys, json, numpy as np
from scipy import ndimage as ndi
def rd(p):
    with open(p,'rb') as f:
        hdr=f.readline().strip(); dims=f.readline().split(); w,h=int(dims[0]),int(dims[1]); sc=float(f.readline())
        a=np.frombuffer(f.read(),dtype='<f4' if sc<0 else '>f4').reshape(h,w,3)[::-1]
    return a
def sq(a): 
    l=0.2126*a[...,0]+0.7152*a[...,1]+0.0722*a[...,2]
    return l/(1.0+l)
half=[sq(rd(p)) for p in json.load(open(sys.argv[1]))['half']]
full=[sq(rd(p)) for p in json.load(open(sys.argv[1]))['full']]
ref=np.mean(full,axis=0)
g=np.hypot(ndi.sobel(ref,axis=0),ndi.sobel(ref,axis=1))
mask=ndi.binary_dilation(g>0.05,iterations=3)
def meanstd(fr,m): return float(np.std(np.stack(fr),axis=0)[m].mean())
print(json.dumps({'maskPixels':int(mask.sum()),'half':meanstd(half,mask),'full':meanstd(full,mask),'halfAll':float(np.std(np.stack(half),axis=0).mean()),'fullAll':float(np.std(np.stack(full),axis=0).mean())}))
`;
if (ONLY.includes("flicker")) {
  const files = {};
  for (const [key, name] of [["full", "vfx_lowres_full"], ["half", "vfx_lowres"]]) {
    files[key] = await withScene(name, async (c, entry) => {
      const dir = path.join(tmp, `fl_${key}`);
      fs.mkdirSync(dir, { recursive: true });
      const rig = new Rig(c, { position: entry.camera.position, target: entry.camera.target }, cfg.common, dir, {});
      await rig.advance(cfg.common.warmupFrames);
      const fs_ = [];
      for (let k = 0; k < 32; k++) fs_.push(await rig.capture("fl"));
      return fs_;
    });
  }
  const man = path.join(tmp, "fl.json");
  fs.writeFileSync(man, JSON.stringify(files));
  const pf = path.join(tmp, "fl.py");
  fs.writeFileSync(pf, PYF);
  const r = spawnSync(python, ["-X", "utf8", "-I", pf, man], { encoding: "utf8", timeout: 300_000 });
  if (r.status !== 0) throw new Error(`flicker の解析に失敗: ${(r.stderr || "").slice(0, 400)}`);
  out.flicker = JSON.parse(r.stdout.trim().split(/\r?\n/).pop());
  out.flicker.ratioPct = 100 * out.flicker.half / out.flicker.full;
  for (const d of ["fl_full", "fl_half"]) fs.rmSync(path.join(tmp, d), { recursive: true, force: true });
}

// ---- velocity ----
const PYV = `
import sys, numpy as np
from PIL import Image
a=np.asarray(Image.open(sys.argv[1]).convert('RGB'),dtype=np.float32)
d=np.abs(a[...,:2]-127.5).max(axis=-1)
print(int((d>3).sum()), a.shape[1], a.shape[0], float(d.max()))
`;
if (ONLY.includes("velocity")) {
  out.velocity = {};
  const pv = path.join(tmp, "vel.py");
  fs.writeFileSync(pv, PYV);
  for (const name of ["vfx_lowres_full", "vfx_lowres_vel"]) {
    const png = path.join(tmp, `vel_${name}.png`);
    let vinst = null;
    await withScene(name, async (c) => {
      // 煙が動く量を作る（カメラは静止。粒子の速度だけが速度バッファに出る）
      await c.call("vfx_seek", { t: 1, resume: true });
      await c.call("step_frames", { frames: 8 }, 300_000);   // 実時間の dt（deterministic だと dt=0 で前の位置が現在と同じ = 速度 0 になる）
      await c.call("render_debug", { mode: "velocity", gain: 200, path: png, frames: 3 }, 300_000);
      vinst = (await c.call("vfx_stats", {})).velocityInstances;
      await c.call("render_debug", { mode: "off" });
    });
    const r = spawnSync(python, ["-X", "utf8", "-I", pv, png], { encoding: "utf8" });
    const [n, w, h, mx] = r.stdout.trim().split(/\s+/).map(Number);
    out.velocity[name] = { nonUniformPixels: n, maxDeviation8bit: mx, velocityInstances: vinst, width: w, height: h };
  }
}

console.log(JSON.stringify(out, null, 1));
const j = opt("--json", null);
if (j) fs.writeFileSync(j, JSON.stringify(out, null, 1));
fs.rmSync(tmp, { recursive: true, force: true });
