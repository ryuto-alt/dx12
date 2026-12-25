// VFX プリセットのシート撮影: 夜の場面（tools/showcase/fx_stage: 濡れた石の床 + 柱 1 本）に .uvfx を置き、時刻ごとに決定論で撮って 1 枚に並べる。
//   node tools/showcase/vfx_preset_sheet.mjs --only p_a,p_b [--out DIR] [--times 0.1,0.3,0.6] [--camera x,y,z] [--target x,y,z] [--pos x,y,z] [--repeat] [--no-gpu] [--tiles]
//     --only     プリセット名（assets/engine/vfx2/presets → vfx_core の順に探す）か、.uvfx のファイルのパス。カンマ区切り
//     --times    省くと、loop なら 0.5,1,1.5,2,3,4 秒、1 回きりなら duration の 5 / 15 / 30 / 45 / 60 / 80%
//     --repeat   同じ時刻を 2 回撮って（シーンを開き直して seek し直す）、ビット一致かを確かめる。違えば終了コード 1 で、2 回分のコマを <名前>.t<時刻>.run1/run2.png に残す
//     --size     1 コマの大きさ（既定 640x360）   --cols 列の数（既定 3）   --tiles 1 コマずつの PNG も残す
//     --no-sheet 並べた 1 枚を作らず、1 コマずつの PNG だけを残す（動画用。--times は 開始:終了:1 秒のコマ数 でも書ける）
//     --gpu-size GPU 時間を測る出力の大きさ（既定 1920x1080。DLSS Quality。使えない PC では TAA）   --no-gpu 測らない
//     --bg-size WxH  エディタの窓の大きさ（窓は出ない）。表示の大きさで変わる重さ（screen[]）を測るときに大きくする
//     --tube x,y,z,pitch,yaw,半径,長さ   撮影用の筒（銃身・発煙筒の缶）を置く。x,y,z は前の端の中心で、+Z の向きへ伸びた筒の後ろが来る。何度でも書ける
//     --stage <シーンの .json>   夜の場面の代わりに使う場面（昼など。エフェクトと筒はここへ足す）
//     --assets DIR   使い捨てプロジェクトの assets へ重ねるフォルダー（リポジトリに入れない .uvol などを試すとき）
//     --exe / --snapshot <lane>/<sha>  既定はこのリポジトリのビルド（build/dev → build/release）
// 出力: DIR/<名前>.png（時刻の書き込みつき）と DIR/stats.json（名前 → 時刻ごとの GPU 時間 ms・描いたレイヤーの数）。
// 窓・カーソル・音は使わない（headless）。ほかの DX12Engine.exe が動いていれば待つ（wait_engine_idle.mjs）。終了コード: 0 / 1 不一致 / 2 エラー / 3 枠が空かない。
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { createRequire } from "node:module";
import { spawnSync } from "node:child_process";
import { fileURLToPath } from "node:url";
import { connect, findDefaultExe, launchEngine, sleep, REPO_ROOT } from "../bench/lib/engine.mjs";
import { waitEngineIdle } from "../bench/wait_engine_idle.mjs";

const PRESET_DIRS = ["vfx2/presets", "vfx_core"].map((d) => path.join(REPO_ROOT, "assets", "engine", d));
const STAGE = path.join(REPO_ROOT, "tools", "showcase", "fx_stage");
// 箱の中心が位置のもの（雨・雪・ほこり・蛍）は地面の上へ上げる
const PLACE = { p_rain_heavy: [0, 3.5, 0], p_snow_blizzard: [0, 3.5, 0], p_dust_motes: [0, 1.5, 0], p_fireflies: [0, 1.2, 0] };
const GLYPH = {   // 3x5 の数字（行ごとの 3 ビット）
  0: [7, 5, 5, 5, 7], 1: [2, 6, 2, 2, 7], 2: [7, 1, 7, 4, 7], 3: [7, 1, 7, 1, 7], 4: [5, 5, 7, 1, 1], 5: [7, 4, 7, 1, 7],
  6: [7, 4, 7, 5, 7], 7: [7, 1, 1, 2, 2], 8: [7, 5, 7, 5, 7], 9: [7, 5, 7, 1, 7], ".": [0, 0, 0, 0, 2], s: [0, 3, 6, 3, 6], m: [0, 5, 7, 5, 5], " ": [0, 0, 0, 0, 0],
};

const nums = (s, n) => {
  const v = s.split(",").map(Number);
  if (v.some((x) => !Number.isFinite(x)) || (n && v.length !== n)) throw new Error(`数値の並びが要る: ${s}`);
  return v;
};
// 筒（12 角形）。円柱のプリミティブが無いので、薄い箱を 30 度ずつ回して 6 枚重ねる
export function tubeEntities([x, y, z, pitch, yaw, r, len], id = 0) {
  const p = (pitch * Math.PI) / 180, w = (yaw * Math.PI) / 180, f = [Math.sin(w) * Math.cos(p), -Math.sin(p), Math.cos(w) * Math.cos(p)];
  return [0, 1, 2, 3, 4, 5].map((k) => ({ name: `Tube${id}_${k}`, primitive: "box", color: [0.09, 0.09, 0.095], material: { metallic: 0.6, roughness: 0.42 },
    transform: { position: [x - f[0] * len / 2, y - f[1] * len / 2, z - f[2] * len / 2], rotation: [pitch, yaw, k * 30], scale: [2 * r * Math.cos(Math.PI / 12), 2 * r * Math.sin(Math.PI / 12), len] } }));
}
const wh = (s) => s.split("x").map(Number);

export function parseArgs(argv, env = process.env) {
  const a = { snapshot: null, exe: null, out: path.join(env.USERPROFILE ?? ".", "dx12-scorecard", "vfx", "sheets"), port: null, only: [], times: null,
    camera: [0, 1.7, -5.2], target: [0, 1.0, 0], pos: null, repeat: false, gpu: true, tiles: false, sheet: true, size: [640, 360], gpuSize: [1920, 1080], cols: 3, tubes: [], bgSize: null };
  for (let i = 0; i < argv.length; i++) {
    const k = argv[i];
    if (k === "--snapshot") a.snapshot = argv[++i];
    else if (k === "--exe") a.exe = path.resolve(argv[++i]);
    else if (k === "--out") a.out = path.resolve(argv[++i]);
    else if (k === "--port") a.port = Number(argv[++i]);
    else if (k === "--only") a.only = argv[++i].split(",").filter(Boolean);
    else if (k === "--times") {
      const r = argv[++i].split(":");   // 開始:終了:1 秒のコマ数
      a.times = r.length === 3 ? Array.from({ length: Math.round((r[1] - r[0]) * r[2]) }, (_, n) => Number((Number(r[0]) + n / r[2]).toFixed(4))) : nums(r[0]);
    } else if (k === "--no-sheet") { a.sheet = false; a.tiles = true; }
    else if (k === "--camera") a.camera = nums(argv[++i], 3);
    else if (k === "--target") a.target = nums(argv[++i], 3);
    else if (k === "--pos") a.pos = nums(argv[++i], 3);
    else if (k === "--tube") a.tubes.push(nums(argv[++i], 7));
    else if (k === "--size") a.size = wh(argv[++i]);
    else if (k === "--gpu-size") a.gpuSize = wh(argv[++i]);
    else if (k === "--bg-size") a.bgSize = argv[++i];
    else if (k === "--assets") a.assets = path.resolve(argv[++i]);   // 使い捨てのプロジェクトの assets へ重ねるフォルダー（同梱していない .uvol など）
    else if (k === "--stage") a.stage = path.resolve(argv[++i]);
    else if (k === "--cols") a.cols = Number(argv[++i]);
    else if (k === "--repeat") a.repeat = true;
    else if (k === "--no-gpu") a.gpu = false;
    else if (k === "--tiles") a.tiles = true;
    else throw new Error(`不明な引数: ${k}`);
  }
  if (!a.only.length) throw new Error("--only <プリセット名か .uvfx のパス>[,...] が要る");
  return a;
}

export function defaultTimes(fx) {
  if (fx.loop !== false || !(fx.duration > 0)) return [0.5, 1, 1.5, 2, 3, 4];
  return [0.05, 0.15, 0.3, 0.45, 0.6, 0.8].map((f) => Math.round(f * fx.duration * 1000) / 1000);
}

export function findPreset(p) {
  const cands = p.endsWith(".uvfx") ? [path.resolve(p), path.join(REPO_ROOT, p)] : PRESET_DIRS.map((d) => path.join(d, `${p}.uvfx`));
  const f = cands.find((c) => fs.existsSync(c));
  if (!f) throw new Error(`プリセットが無い: ${p}`);
  return f;
}

export function drawText(img, x, y, text, scale = 3) {
  const put = (px, py, v) => { if (px < 0 || py < 0 || px >= img.width || py >= img.height) return; const o = (py * img.width + px) * 4; img.data[o] = img.data[o + 1] = img.data[o + 2] = v; img.data[o + 3] = 255; };
  const w = text.length * 4 * scale;
  for (let j = -scale; j < 6 * scale; j++) for (let i = -scale; i < w; i++) put(x + i, y + j, 0);
  [...text].forEach((c, n) => (GLYPH[c] ?? GLYPH[" "]).forEach((row, r) => {
    for (let b = 0; b < 3; b++) if (row & (4 >> b)) for (let j = 0; j < scale; j++) for (let i = 0; i < scale; i++) put(x + (n * 4 + b) * scale + i, y + r * scale + j, 235);
  }));
}

export async function main(argv) {
  const a = parseArgs(argv);
  const { PNG } = createRequire(import.meta.url)(path.join(REPO_ROOT, "tools/mcp-server/node_modules/pngjs"));
  const items = a.only.map((p) => {
    const file = findPreset(p), fx = JSON.parse(fs.readFileSync(file, "utf8"));
    const name = path.basename(file, ".uvfx");
    return { name, file, times: a.times ?? defaultTimes(fx), pos: a.pos ?? PLACE[name] ?? [0, 0, 0] };
  });
  fs.mkdirSync(a.out, { recursive: true });
  if (!(await waitEngineIdle())) { console.error("ほかのエンジンが動き続けている"); return 3; }

  // 使い捨てのプロジェクト（撮る .uvfx とフリップブックの素材を写す。エンジンのビルド元の assets に依らない）
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "fx-sheet-"));
  let eng = null, conn = null, same = true;
  try {
    const project = path.join(tmp, "project");
    fs.cpSync(STAGE, project, { recursive: true });
    fs.mkdirSync(path.join(project, "scripts"), { recursive: true });
    fs.cpSync(path.join(REPO_ROOT, "assets", "engine", "vfx"), path.join(project, "assets", "engine", "vfx"), { recursive: true });
    fs.mkdirSync(path.join(project, "assets", "fx"), { recursive: true });
    if (a.assets) fs.cpSync(a.assets, path.join(project, "assets"), { recursive: true });
    const stage = JSON.parse(fs.readFileSync(a.stage ?? path.join(STAGE, "assets", "scenes", "night_stage.json"), "utf8"));
    for (const it of items) {
      fs.copyFileSync(it.file, path.join(project, "assets", "fx", `${it.name}.uvfx`));
      const fx = { name: "Effect", vfx: { asset: `fx/${it.name}.uvfx`, seed: 1, lights: true, screen: true }, transform: { position: it.pos, rotation: [0, 0, 0], scale: [1, 1, 1] } };
      fs.writeFileSync(path.join(project, "assets", "scenes", `fx_${it.name}.json`), JSON.stringify({ ...stage, entities: [...stage.entities, ...a.tubes.flatMap(tubeEntities), fx] }));
    }

    const t0 = Date.now();
    if (a.snapshot) {
      const name = "fx-sheet", port = a.port ?? 8886, script = path.join(REPO_ROOT, "tools", "engine_instance.ps1");
      const q = (s) => `'${String(s).replace(/'/g, "''")}'`;
      const kill = () => spawnSync("pwsh", ["-NoProfile", "-File", script, "-Name", name, "-Stop"], { stdio: "ignore" });
      const r = spawnSync("pwsh", ["-NoProfile", "-Command", `& ${q(script)} -Name ${q(name)} -Port ${port} -Mode headless -Project ${q(project)} -FromSnapshot ${q(a.snapshot)} -IdleExitMin 20`], { encoding: "utf8" });
      if (r.status !== 0) { console.error((r.stderr || r.stdout || "").trim().slice(0, 400)); return r.status === 3 ? 3 : 2; }
      process.once("exit", kill);
      eng = { port, kill };
    } else eng = await launchEngine({ exe: a.exe ?? findDefaultExe(), project, port: a.port ?? undefined, name: "fx-sheet", extraArgs: a.bgSize ? ["--bg-size", a.bgSize, "--viewport-aspect", "16:9"] : [] });
    for (let i = 0; i < 240 && !conn; i++) { try { conn = await connect(eng.port); await conn.call("ping"); } catch { conn = null; await sleep(500); } }
    if (!conn) throw new Error("エンジンへ繋がらない");
    const step = (frames, extra = {}) => conn.call("step_frames", { frames, ...extra }, 300_000);
    // エフェクトは場面の JSON に書いて開く（vfx_place はエンティティの番号から種を決めるので、置き直すたびに粒子が変わる）
    const open = async (it) => {
      for (let i = 0; i < 120; i++) {
        try { await conn.call("open_scene", { path: `scenes/fx_${it.name}.json` }, 300_000); break; }
        catch (e) { if (i === 119 || !/in progress|ModeConflict|MODE|loading/i.test(e.message)) throw e; await sleep(500); }
      }
      await conn.call("set_editor_camera", { position: a.camera, target: a.target });
      await step(4, { deterministic: true });
    };
    const check = async (it) => {
      const st = await conn.call("vfx_stats");
      if (st.lastError?.includes(`fx/${it.name}.uvfx`) || st.gpuFailed) throw new Error(`${it.name}: ${st.lastError}`);
      return st;
    };
    await conn.call("set_view_size", { width: a.size[0], height: a.size[1] });
    console.log(`起動 ${((Date.now() - t0) / 1000).toFixed(1)} 秒`);

    const stats = {};
    for (const it of items) {
      const t1 = Date.now();
      const rounds = [];
      const rows = it.times.map((t) => ({ t }));
      for (let round = 0; round < (a.repeat ? 2 : 1); round++) {
        await open(it);
        await step(2, { deterministic: true });
        await check(it);
        const shots = [];
        for (const [i, t] of it.times.entries()) {
          await conn.call("vfx_seek", { t });
          await step(2, { deterministic: true });
          const f = path.join(tmp, `${it.name}.${round}.${i}.png`);
          const r = await conn.call("screenshot_final", { path: f, deterministic: true, gizmos: false, settleFrames: 12, width: a.size[0], height: a.size[1] }, 300_000);
          rows[i].layers = (await check(it)).layersDrawn ?? 0;
          if (!a.sheet) { fs.copyFileSync(r.path ?? f, path.join(a.out, `${it.name}.${String(i).padStart(4, "0")}.png`)); fs.rmSync(r.path ?? f, { force: true }); continue; }
          shots.push(PNG.sync.read(fs.readFileSync(r.path ?? f)));
        }
        rounds.push(shots);
      }
      if (a.repeat) rows.forEach((r, i) => {
        const p = rounds[0][i].data, q = rounds[1][i].data;
        r.bitExact = p.equals(q); same &&= r.bitExact;
        if (r.bitExact) return;
        r.diff = { pixels: 0, max: 0 };
        for (const k of [0, 1]) fs.writeFileSync(path.join(a.out, `${it.name}.t${r.t}.run${k + 1}.png`), PNG.sync.write(rounds[k][i]));
        for (let o = 0; o < p.length; o += 4) {
          const d = Math.max(Math.abs(p[o] - q[o]), Math.abs(p[o + 1] - q[o + 1]), Math.abs(p[o + 2] - q[o + 2]));
          if (d) { r.diff.pixels++; r.diff.max = Math.max(r.diff.max, d); }
        }
      });

      if (a.gpu) {
        const up = await conn.call("set_upscaler", { mode: "dlss", quality: "quality" });
        await conn.call("set_view_size", { width: a.gpuSize[0], height: a.gpuSize[1] });
        for (const r of rows) {
          await conn.call("vfx_seek", { t: r.t });
          await step(40);
          const p = await conn.call("perf_stats", { window: 24 });
          r.vfxDrawMs = p.gpuPassMs?.vfxDraw ?? null;
          r.totalMs = p.gpuPassMs?.total ?? null;
          r.screenMs = p.gpuPassMs?.lensFx ?? null;   // 画面の反応（screen[]）。この場面はレンズの効果を使わないので、これだけが入る
        }
        stats._gpu = { size: a.gpuSize, upscaler: up.active ?? up.mode ?? null };
        await conn.call("set_view_size", { width: a.size[0], height: a.size[1] });
      }

      if (!a.sheet) { stats[it.name] = rows; console.log(`${it.name}: ${rows.length} コマ ${((Date.now() - t1) / 1000).toFixed(1)} 秒`); continue; }
      const [w, h] = [rounds[0][0].width, rounds[0][0].height];
      const cols = Math.min(a.cols, rows.length), nr = Math.ceil(rows.length / cols), gap = 4;
      const sheet = new PNG({ width: cols * (w + gap) - gap, height: nr * (h + gap) - gap });
      for (let o = 3; o < sheet.data.length; o += 4) sheet.data[o] = 255;
      rounds[0].forEach((img, i) => {
        if (a.tiles) fs.writeFileSync(path.join(a.out, `${it.name}.t${it.times[i]}.png`), PNG.sync.write(img));
        const x = (i % cols) * (w + gap), y = Math.floor(i / cols) * (h + gap);
        PNG.bitblt(img, sheet, 0, 0, w, h, x, y);
        drawText(sheet, x + 10, y + 10, `${rows[i].t}s`);
        if (rows[i].vfxDrawMs != null) drawText(sheet, x + 10, y + h - 26, `${rows[i].vfxDrawMs.toFixed(2)}ms`, 3);
      });
      fs.writeFileSync(path.join(a.out, `${it.name}.png`), PNG.sync.write(sheet));
      stats[it.name] = rows;
      console.log(`${it.name}: ${((Date.now() - t1) / 1000).toFixed(1)} 秒  ` + rows.map((r) =>
        `t=${r.t} layers=${r.layers}${r.vfxDrawMs != null ? ` ${r.vfxDrawMs.toFixed(3)}ms` : ""}${r.bitExact === undefined ? "" : r.bitExact ? " 一致" : ` ★不一致（${r.diff.pixels} 画素、最大 ${r.diff.max}/255）`}`).join(" | "));
    }
    fs.writeFileSync(path.join(a.out, "stats.json"), JSON.stringify(stats, null, 1));
    return same ? 0 : 1;
  } catch (e) {
    console.error(`[vfx_preset_sheet] ${e.message}`);
    return 2;
  } finally {
    try { conn?.close(); } catch { /* 切断済み */ }
    eng?.kill();
    fs.rmSync(tmp, { recursive: true, force: true });
  }
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) process.exit(await main(process.argv.slice(2)));
