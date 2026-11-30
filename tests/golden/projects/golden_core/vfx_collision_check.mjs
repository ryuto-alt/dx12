// vfx_collision の検証（W2-D1 / G24）。起動済みのエンジン（kit engine-start の --background。ポート 8881〜8889）へつないで、
//   scenes/vfx_collision.json を開き → vfx_seek t=1.0 → vfx_probe を読み、次を確かめる。
//   * 床と段の面より 2cm 以上下の火花の粒子が 0.5% 以下
//   * collided（flags bit1）の火花の粒子が 30% 以上
//   * 塵（shape depthSurface）の粒子が、階段の表面（±3cm）の上にいる
//   * 同じ手順を 2 回実行して、vfx_probe の JSON がバイト一致
//   使い方: node tests/golden/projects/golden_core/vfx_collision_check.mjs --port 8881 [--runs 2] [--t 1.0]
import path from "node:path";
import { fileURLToPath } from "node:url";
import { connect, sleep } from "../../../../tools/bench/lib/engine.mjs";

const here = path.dirname(fileURLToPath(import.meta.url));
const args = process.argv.slice(2);
const opt = (k, d) => { const i = args.indexOf(`--${k}`); return i >= 0 ? args[i + 1] : d; };
const port = Number(opt("port", "0"));
const runs = Number(opt("runs", "2"));
const T = Number(opt("t", "1.0"));
if (!port) { console.error("--port が要る（kit engine-start の出力）"); process.exit(2); }

const STAIRS = { steps: 6, run: 0.6, rise: 0.18, width: 4.0 };   // gen_vfx_scenes.mjs の STAIRS と同じ
const heightAt = (x, z) => {
  if (Math.abs(x) > STAIRS.width / 2 || z < 0) return 0;
  const i = Math.floor(z / STAIRS.run);
  return i >= STAIRS.steps ? 0 : (i + 1) * STAIRS.rise;
};
// 段の縁（±3cm）では、隣の段の高さも「面」とみなす（段の上の粒子の位置の誤差を許す）
const surfaceRange = (x, z) => {
  const hs = [heightAt(x, z - 0.03), heightAt(x, z), heightAt(x, z + 0.03), heightAt(x - 0.03, z), heightAt(x + 0.03, z)];
  return [Math.min(...hs), Math.max(...hs)];
};

async function runOnce(conn, scenePath) {
  for (let i = 0; i < 600; i++) {
    const p = await conn.call("ping");
    if (p.currentScene === scenePath) break;
    try { await conn.call("open_scene", { path: scenePath }, 300_000); } catch (e) { if (!/already in progress/.test(e.message)) throw e; }
    await sleep(500);
  }
  await conn.call("set_editor_camera", { position: [0, 3, -3], target: [0, 0.5, 1.8] });
  await conn.call("step_frames", { frames: 30, deterministic: true }, 300_000);
  await conn.call("vfx_seek", { t: T });
  for (let k = 0; k < 40; k++) {
    await conn.call("step_frames", { frames: 4, deterministic: true }, 120_000);
    const r = await conn.call("vfx_probe", { maxCount: 16384 });
    if (r.ready && r.settled) return r;
  }
  throw new Error("vfx_probe が settled にならない");
}

function evaluate(res) {
  const out = { ok: true, lines: [] };
  const fail = (m) => { out.ok = false; out.lines.push("NG " + m); };
  const note = (m) => out.lines.push("   " + m);
  const inst = res.instances;
  if (inst.length < 2) { fail(`インスタンスが 2 つ要る（火花と塵）: ${inst.length}`); return out; }
  for (const it of inst) {
    if (it.truncatedRead || it.returned < it.alive) { fail("読み戻しが切れている"); return out; }
    if (it.particles.length && it.particles[0].length !== res.columns.length) { fail("列の数が合わない"); return out; }
  }
  // 火花と塵は cap（1024 / 512）で見分ける
  const sparks = inst.find((i) => i.cap === 1024), dust = inst.find((i) => i.cap === 512);
  if (!sparks || !dust) { fail("cap 1024（火花）/ 512（塵）のインスタンスが無い"); return out; }
  let below = 0, collided = 0;
  for (const p of sparks.particles) {
    const [x, y, z, , , , , , flags] = p;
    const [lo] = surfaceRange(x, z);
    if (y < lo - 0.02) below++;
    if (flags & 2) collided++;
  }
  const n = sparks.particles.length;
  const belowPct = (100 * below) / Math.max(1, n), collPct = (100 * collided) / Math.max(1, n);
  note(`火花: 生存 ${n} / 面の下 ${below} (${belowPct.toFixed(2)}%) / collided ${collided} (${collPct.toFixed(1)}%) / resting ${sparks.resting}`);
  if (n < 100) fail(`火花の生存数が少ない: ${n}`);
  if (belowPct > 0.5) fail(`面より 2cm 以上下の粒子が ${belowPct.toFixed(2)}% (> 0.5%)`);
  if (collPct < 30) fail(`collided が ${collPct.toFixed(1)}% (< 30%)`);
  let off = 0;
  for (const p of dust.particles) {
    const [x, y, z] = p;
    const [lo, hi] = surfaceRange(x, z);
    if (y < lo - 0.03 || y > hi + 0.03 || Math.abs(x) > 2.001) off++;
  }
  note(`塵: 生存 ${dust.particles.length} / 面から外れた ${off}`);
  if (dust.particles.length < 30) fail(`塵の生存数が少ない: ${dust.particles.length}（depthSurface の放出が働いていない）`);
  if (off > dust.particles.length * 0.02) fail(`塵が面から外れている: ${off}`);
  return out;
}

const conn = await connect(port);
let exit = 0;
try {
  const dump = [];
  for (let r = 0; r < runs; r++) {
    const res = await runOnce(conn, "scenes/vfx_collision.json");
    const ev = evaluate(res);
    console.log(`run ${r + 1}: ${ev.ok ? "OK" : "FAIL"}`);
    for (const l of ev.lines) console.log(l);
    if (!ev.ok) exit = 1;
    dump.push(JSON.stringify(res.instances));   // settled の記録（instances だけ。ready / settled は比べない）
  }
  for (let r = 1; r < dump.length; r++) {
    const same = dump[r] === dump[0];
    console.log(`byte-identical run1 vs run${r + 1}: ${same ? "OK" : "FAIL"} (${dump[0].length} bytes)`);
    if (!same) exit = 1;
  }
} catch (e) {
  console.error("error:", e.message);
  exit = 1;
} finally {
  try { conn.close(); } catch { /* 切れている */ }
}
process.exit(exit);
