// 映像の撮影。リポジトリの直下で動かす（エンジンはそのリポジトリのビルド）:
//   node <このファイル> --project DIR --out DIR (--times 1,2.5,... | --every 1 | --record) [--from 秒] [--to 秒] [--size 1920x1080] [--perf]
// 時間は 1 コマ = 1/60 秒の固定刻みで進める（止めている間に 1 枚撮る）。実時間より遅くても、映像の速さは変わらない。
// --mp4 は全部のコマを無圧縮で受け取り、ファイルを残さずに film.mp4 へ流し込む（--keep 1.5,3 の時刻は PNG でも残す）。--record と --perf を両方付けると、撮ったあとに計測もする。
// --accum N は、1 コマを N 回描いて明るさ（線形）で平均する書き出し用。--shutter 0.5（既定）は、1 コマのうち光を取り込む割合で、N 回はその間を等分した時刻になる（0 なら全部同じ時刻）。film.py --nomb と合わせる。--mp4 だけで使う。
// --hq N は、エンジンの「時間をかけて描く撮影」（screenshot_final の accumulate）で N 枚を平均する、完成品の書き出し用。--seg 5 秒ごとに seg_00000.mp4（コマ番号）へ書き、できた区間は飛ばすので、
//   途中で止まっても同じ引数でもう一度動かせば続きから撮れる。全部そろったら、つないで film.mp4 にする。PNG は作らない。--out を消さないこと。
// --times と --hq を一緒に付けると、その時刻だけを時間をかけて描いた PNG にする。--off Moon,BeamA は、その名前の灯りを外して撮る（どの灯りが作った光かを調べる用）。
// --scene dawn --warm 3 は、撮る場面と、その場面の温めの秒（dawn = 前半、night = 後半）。
// --bg 2760x1560 は、窓なしの描画先の大きさ。エディタの表示の枠（最後の合成の大きさ）は窓からパネルを引いた残りなので、--perf を全画面 1080p で測るときに付ける。
// --record は全部のコマを f00000.png から保存する（ffmpeg で mp4 にする）。--perf は実時間で 1 周流して、GPU の時間を 1 秒ごとに測る。
import fs from "node:fs";
import path from "node:path";
import { spawn, spawnSync } from "node:child_process";
import { pathToFileURL } from "node:url";
const lib = (f) => import(pathToFileURL(path.resolve("tools/bench", f)).href);
const { connect, findDefaultExe, launchEngine, sleep } = await lib("lib/engine.mjs");
const { waitEngineIdle } = await lib("wait_engine_idle.mjs");

const a = { size: "1920x1080", from: 0, to: 68, accum: 1, hq: 0, seg: 5, shutter: 0.5, scene: "film", warm: 3.0 };
for (let i = 2; i < process.argv.length; i++) {
  const k = process.argv[i].slice(2);
  if (["record", "perf", "mp4"].includes(k)) a[k] = true; else a[k] = process.argv[++i];
}
const [W, H] = a.size.split("x").map(Number), FPS = 60, WARM = Number(a.warm), out = path.resolve(a.out);
fs.mkdirSync(out, { recursive: true });
// 前の書き出しが途中で切れると、そのエンジンだけが残る。名前が同じ物（この道具が起動した物）だけを止めてから始める
spawnSync("pwsh", ["-NoProfile", "-File", path.resolve("tools/engine_instance.ps1"), "-Name", "vfx-film", "-Stop"], { stdio: "ignore" });
if (!(await waitEngineIdle())) { console.error("ほかのエンジンが動き続けている"); process.exit(3); }
let eng, conn, code = 0;
try {
  const t0 = Date.now(), lap = () => `${((Date.now() - t0) / 1000).toFixed(1)} 秒`;
  eng = await launchEngine({ exe: findDefaultExe(), project: path.resolve(a.project), name: "vfx-film", extraArgs: ["--owner-pid", String(process.pid), "--idle-exit", "2",      // この道具が途中で落ちたり取り消されたりしたら、エンジンも自分で終わる
    "--view-size", a.size, ...(a.bg ? ["--background", "--bg-size", a.bg] : [])] });
  for (let i = 0; i < 240 && !conn; i++) { try { conn = await connect(eng.port); await conn.call("ping"); } catch { conn = null; await sleep(500); } }
  const call = (m, p = {}) => conn.call(m, p, 300_000);
  let scene = a.scene;
  if (a.hq || a.off) {      // 書き出しは時間をかけてよいので、反射を元の解像度に戻した写しを開く（Play は半分のまま）
    const dir = path.join(path.resolve(a.project), "assets/scenes"), s = JSON.parse(fs.readFileSync(path.join(dir, `${a.scene}.json`), "utf8"));
    if (a.hq) s.raytracing.reflectionHalfRes = false;
    for (const n of a.off?.split(",") ?? []) { const e = s.entities.find((x) => x.name === n); if (!e) throw new Error(`灯りが無い: ${n}`); for (const k of ["directionalLight", "spotLight", "pointLight"]) if (e[k]) e[k].intensity = 0; e.name += "_off"; }
    scene = "_hq"; fs.writeFileSync(path.join(dir, "_hq.json"), JSON.stringify(s));
  }
  for (let i = 0; i < 240; i++) {
    try { await call("open_scene", { path: `scenes/${scene}.json` }); break; } catch (e) { if (i > 238 || !/in progress|ModeConflict|MODE|loading/i.test(e.message)) throw e; await sleep(500); }
  }
  await call("set_view_size", { width: W, height: H });
  if (!a.cold) await call("step_frames", { frames: 60 });      // --cold 1: 開いてすぐ流す（初めての PC の黒い間を測る）
  await call("play");
  console.log(`準備 ${lap()}`);
  const errors = async () => {
    const r = await call("get_log", { lines: 1500 }).catch((e) => ({ err: e.message }));
    const s = JSON.stringify(r); const m = s.match(/[^"\\]*\[(?:error|critical|warning|warn)\][^"\\]*/gi) ?? [];
    fs.writeFileSync(path.join(out, "log.txt"), typeof r === "string" ? r : JSON.stringify(r, null, 1)); return [...new Set([...m, ...(s.match(/HITCH[^"\\]*/g) ?? [])])].slice(0, 90);
  };
  if (a.record || a.mp4 || a.hq || a.times || a.every) {
    await call("set_view_size", { width: W, height: H });
    const step = async (n) => { while (n > 0) { const k = Math.min(n, 300); await call("step_frames", { frames: k, deterministic: true, dt: 1 / FPS, hold: true }); n -= k; } };
    // Play の最初のコマから数える。温め 3.0 秒の次のコマで film が 0 秒から始まる
    // 始まりのコマは、Play してから止めるまでに進んだぶんだけずれるので、Director が書く時刻（film.py --hitch で作った場面だけが書く）で合わせる
    await step(30);
    let cur = -1;
    const clock = async () => { const m = [...JSON.stringify(await call("get_log", { lines: 40 })).matchAll(/FILMTIME (\w+) ([\d.]+)/g)].filter((x) => x[1] === a.scene).pop(); return m ? Math.round(Number(m[2]) * FPS) : -1; };
    for (let i = 0; i < 400 && cur < 0; i++) { await step(1); cur = await clock(); }
    // ログは数コマ遅れて届くことがある。止めたまま、値が 1 秒変わらなくなるまで待つ（待たないと、撮るたびに 1 コマずれる）
    for (let same = 0; cur >= 0 && same < 5;) { await sleep(200); const c = await clock(); same = c === cur ? same + 1 : 0; cur = c; }
    if (cur < 0) throw new Error("映像の時刻が分からない（Director が FILMTIME を書かない）");
    console.log(`最初のコマの時刻 ${cur} / ${FPS} 秒`);
    const times = a.times ? a.times.split(",").map(Number) : [];
    if (a.every) for (let t = Number(a.from) + Number(a.every) / 2; t < Number(a.to); t += Number(a.every)) times.push(t);
    const every = a.record || a.mp4;
    const encoder = (file, crf) => { const e = spawn("ffmpeg", ["-y", "-loglevel", "error", "-f", "rawvideo", "-pix_fmt", "bgra", "-s", a.size, "-framerate", String(FPS), "-i", "-", "-vf", "scale=out_color_matrix=bt709:out_range=tv,format=yuv420p",
      "-c:v", "libx264", "-preset", "slow", "-crf", crf, "-threads", "8", "-colorspace", "bt709", "-color_primaries", "bt709", "-color_trc", "bt709", "-color_range", "tv", "-movflags", "+faststart", path.join(out, file)], { stdio: ["pipe", "inherit", "inherit"] }); e.done = new Promise((r) => e.on("close", r)); return e; };
    if (a.hq && !a.times) {
      const seg = Math.round(a.seg * FPS), f0 = Math.round(a.from * FPS), f1 = Math.round(a.to * FPS), list = [];
      for (let b = f0; b < f1; b += seg) {
        const e = Math.min(b + seg, f1), file = `seg_${String(b).padStart(5, "0")}.mp4`; list.push(file);
        if (fs.existsSync(path.join(out, file))) continue;
        const s0 = Date.now(), x = encoder("part.mp4", "10"); let ms = 0;
        for (let f = b; f < e; f++) {
          if (f > cur) { await step(f - cur); cur = f; }
          const r = await call("screenshot_final", { path: path.join(out, "raw.bgra"), gizmos: false, width: W, height: H, settleFrames: 1, accumulate: { samples: Number(a.hq), shutter: Number(a.shutter), fps: FPS } });
          const px = fs.readFileSync(path.join(out, "raw.bgra")); ms += r?.accumulate?.ms ?? 0;
          if (px.length !== W * H * 4) throw new Error(`大きさが違う: ${JSON.stringify(r)}`);
          if (!x.stdin.write(px)) await new Promise((q) => x.stdin.once("drain", q));
        }
        x.stdin.end(); if (await x.done) throw new Error("ffmpeg が失敗した");
        fs.renameSync(path.join(out, "part.mp4"), path.join(out, file));
        console.log(`${file} 1 コマ ${((Date.now() - s0) / (e - b) / 1000).toFixed(2)} 秒（描画 ${(ms / (e - b) / 1000).toFixed(2)} 秒） ${lap()}`);
      }
      fs.rmSync(path.join(out, "raw.bgra"), { force: true }); fs.writeFileSync(path.join(out, "list.txt"), list.map((f) => `file '${f}'`).join("\n"));
      const j = spawn("ffmpeg", ["-y", "-loglevel", "error", "-f", "concat", "-safe", "0", "-i", path.join(out, "list.txt"), "-c", "copy", "-movflags", "+faststart", path.join(out, "film.mp4")], { stdio: "inherit" });
      console.log(`つなぎ ${await new Promise((q) => j.on("close", q))}`);
    }
    const enc = a.mp4 && encoder("film.mp4", "15"), encDone = enc && enc.done;
    const N = Math.max(1, Number(a.accum)), sub = Number(a.shutter) / FPS / Math.max(1, N - 1), dtOne = (dt) => call("step_frames", { frames: 1, deterministic: true, dt, hold: true });
    const lin = Float32Array.from({ length: 256 }, (_, i) => { const c = i / 255; return c <= 0.04045 ? c / 12.92 : ((c + 0.055) / 1.055) ** 2.4; });
    const enc8 = Uint8Array.from({ length: 4096 }, (_, i) => { const c = i / 4095; return Math.round(255 * (c <= 0.0031308 ? c * 12.92 : 1.055 * c ** (1 / 2.4) - 0.055)); }), sum = N > 1 && new Float32Array(W * H * 4);
    const frames = every ? Array.from({ length: Math.round((a.to - a.from) * FPS) }, (_, i) => Math.round(a.from * FPS) + i) : times.map((t) => Math.round(t * FPS)).sort((x, y) => x - y);
    for (const [i, f] of frames.entries()) {
      if (f > cur) { if (N > 1 && i > 0) await dtOne((1 - Number(a.shutter)) / FPS); else await step(f - cur); cur = f; }      // 平均するときは、前のコマで進めた分を引く
      const name = every ? `f${String(i).padStart(5, "0")}.png` : `t${(f / FPS).toFixed(2).padStart(5, "0")}.png`;
      const shot = (n) => call("screenshot_final", { path: path.join(out, n), gizmos: false, width: W, height: H, ...(a.hq ? { settleFrames: 1, accumulate: { samples: Number(a.hq), shutter: Number(a.shutter), fps: FPS } } : {}) });
      if (enc) {
        let px;
        if (sum) sum.fill(0);
        for (let q = 0; q < N; q++) {
          if (q > 0) await dtOne(sub);
          const r = await shot("raw.bgra"); px = fs.readFileSync(path.join(out, "raw.bgra"));
          if (px.length !== W * H * 4) throw new Error(`大きさが違う: ${JSON.stringify(r)}`);
          if (sum) for (let j = 0; j < px.length; j++) sum[j] += lin[px[j]];
        }
        if (sum) for (let j = 0; j < px.length; j++) px[j] = enc8[Math.min(4095, Math.round((sum[j] / N) * 4095))];
        if (!enc.stdin.write(px)) await new Promise((r) => enc.stdin.once("drain", r));
      }
      if (!enc || a.keep?.split(",").some((t) => Math.round(t * FPS) === f)) await shot(name);
      if (a.clock && f < 3 * FPS) console.log(name, [...JSON.stringify(await call("get_log", { lines: 10 })).matchAll(/FILMTIME \w+ [\d.]+/g)].pop()?.[0]);
      if (i % 300 === 0) console.log(`${i}/${frames.length} ${lap()}`);
    }
    if (enc) { enc.stdin.end(); console.log(`mp4 ${await encDone} ${lap()}`); fs.rmSync(path.join(out, "raw.bgra"), { force: true }); }
    if (a.perf) { await call("step_frames", { frames: 1, deterministic: true, dt: 1 / FPS, hold: false }).catch(() => {}); await call("stop"); await sleep(1500); await call("play"); }
  }
  if (a.perf) {
    await call("set_view_size", { width: W, height: H }); await sleep(500);
    const rows = [], s0 = Date.now();
    while (Date.now() - s0 < Number(a.perfsec ?? 100) * 1000) {
      await sleep(Number(a.poll ?? 480));      // 測ること自体がコマを乱す（get_log がログ全体を読む）。--poll で間を空けて見分ける
      const p = await call("perf_stats", { window: 30 });
      const at = [...JSON.stringify(await call("get_log", { lines: 30 })).matchAll(/FILMSEC (\w+) ([-\d.]+)/g)].pop();      // 場面と、場面の中の秒
      rows.push({ wall: +((Date.now() - s0) / 1000).toFixed(1), scene: at?.[1] ?? null, t: at ? Number(at[2]) : null, p });
    }
    fs.writeFileSync(path.join(out, "perf.json"), JSON.stringify(rows, null, 1));
    const q = (f) => rows.map(f);
    console.log("解像度", JSON.stringify(await call("get_render_scale").catch((e) => e.message)), JSON.stringify(await call("get_taa").catch((e) => e.message)).slice(0, 600));
    console.log("最後の合成", JSON.stringify(rows[10].p.displayResolution), "内部", JSON.stringify(rows[10].p.renderResolution ?? null));
    console.log("GPU p95:", q((r) => r.p.gpuFrameMs.p95.toFixed(1)).join(" "));
    console.log("コマ max:", q((r) => r.p.frameMs.max.toFixed(0)).join(" "));
  }
  console.log(`終わり ${lap()}`);
  console.log((await errors()).join("\n") || "エラーと警告なし");
  await call("stop").catch(() => {});
} catch (e) { console.error(e.stack ?? e.message); code = 2; } finally { try { conn?.close(); } catch {} eng?.kill(); }
process.exit(code);
