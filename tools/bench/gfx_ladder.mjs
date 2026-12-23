// 画質の段の計測: 1 つのエンジンのプロセスの中で、プリセットと機能ごとの ON/OFF を基準と交互に測り、
// パス別の GPU 時間・GPU 合計（p50 / p95）・VRAM を表と JSON で出す。
//
//   node tools/bench/gfx_ladder.mjs                                   # 既定のシーン x DLSS（出力 1080p）
//   node tools/bench/gfx_ladder.mjs --scenes sc1_yard --modes native  # シーンとモードを分けて 1 回 1 分程度に収める
//   node tools/bench/gfx_ladder.mjs --what presets --presets high,epic,auto
//   node tools/bench/gfx_ladder.mjs --what features --features rtReflect,ddgi
//
// 引数:
//   --scenes a,b      ゴールデンの id（tests/golden/entries）。"+weather" を付けるとフォグ V2 と雲を足して測る。既定 sc1_yard,sc1_yard+weather,core_new_scene_epic
//   --modes m,…       dlss | native（既定 dlss）。native は TAA・スケール 1.0
//   --what w,…        presets | features（既定 両方）
//   --presets p,…     既定 high,epic。auto はエンジンが対応していれば測れる
//   --base p          機能の ON/OFF の基準（既定 epic）
//   --features f,…    既定は全部（一覧は --list）
//   --rounds N        往復の数（既定 2）   --frames N  1 回の計測フレーム（30..240、既定 90）  --settle N  切り替え後に捨てるフレーム（既定 30）
//   --output WxH      既定 1920x1080      --json <path>   --exe <path>
//   --extra <json>    リポジトリの外のシーンを足す（形は HEAVY_SCENES の上のコメント）。組み込みの重いシーン: heavy_crowd5000 / heavy_forest
//   --shots <dir>     プリセットと、値を変える機能（tune / up）ごとに 1 枚撮る（決定論。絵の比較用）
//   --live-shots      --shots を、決定論ではなく普段のフレームで撮る（DLSS の品質・DDGI の予算の差を見るとき。動く物は 1 枚ごとに変わる）
//   --allow-busy      ほかのエンジンが動いているか、他のプロセスが GPU を 5% 以上使っていても測る（既定は測らずに終了コード 4。同じ GPU の相手を TDR で巻き込まないため）
//   --uncap           FPS 上限を外して測る（既定は上限つき。GPU を 100% に張り付けない）
//   --dred            DRED を有効にする（GPU が落ちたとき、どのパスで止まったかが crash の JSON に残る。計測値は少し重くなる）
//
// 測り方: 基準 → A → B → 基準 → C → D → 基準 … と並べ、A の差分は前後の基準を時刻で補間した値から取る
//   （クロックや他プロセスの負荷がゆっくり動いても差に乗りにくい）。往復ごとの差の幅を ± で出す。
//   絶対値は GPU を他が使っていると当てにならない。結果の contention に、他のプロセスの 3D/Compute の使用率と VRAM を書く。
// ★自分が起動したインスタンスだけを止める（engine_instance.ps1 の -Name）。窓・カーソル・音は出さない（--headless）。
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { execFile } from "node:child_process";
import { pathToFileURL } from "node:url";
import { REPO_ROOT, findDefaultExe, resolveProject, launchEngine, connect, sleep } from "./lib/engine.mjs";
import { loadGoldenEntries } from "./lib/goldenStore.mjs";
import { buildProject } from "../showcase/lib/c9_project.mjs";
import { rockMesh, writeGlb } from "../showcase/lib/glb.mjs";

export const DEFAULT_SCENES = ["sc1_yard", "sc1_yard+weather", "core_new_scene_epic"];
const r2 = (v) => (Number.isFinite(v) ? Math.round(v * 100) / 100 : null);

// ─── 機能の一覧 ───────────────────────────────────────────────────────────
// get / set は MCP の口。patch を書き、終わったら get で読んでおいた元の値へ戻す。
// when(state) が false のものは測らない（その機能が基準で動いていない）。kind: off = 切る / tune = 弱める
const dxr = (patch) => ({ get: "get_dxr", set: "set_dxr", patch });
export const FEATURES = {
  rtReflect:       { kind: "off",  ...dxr({ reflectionsEnabled: false }), when: (s) => s.dxr?.reflectionsEnabled },
  rtReflectRough45:{ kind: "tune", ...dxr({ reflectionMaxRoughness: 0.45 }), when: (s) => s.dxr?.reflectionsEnabled },
  rtReflectRough30:{ kind: "tune", ...dxr({ reflectionMaxRoughness: 0.3 }), when: (s) => s.dxr?.reflectionsEnabled },
  rtReflectFull:   { kind: "up",   ...dxr({ reflectionHalfRes: false }), when: (s) => s.dxr?.reflectionsEnabled },
  rtReflectHalf:   { kind: "tune", ...dxr({ reflectionHalfRes: true }), when: (s) => s.dxr?.reflectionsEnabled && s.dxr?.reflectionHalfRes === false },
  rtReflectV1:     { kind: "tune", ...dxr({ reflectionDenoiseV2: false }), when: (s) => s.dxr?.reflectionsEnabled && s.dxr?.reflectionDenoiseV2 },
  ssgi:            { kind: "off",  get: "get_ssgi", set: "set_ssgi", patch: { enabled: false }, when: (s) => s.ssgi?.enabled },
  rtShadow:        { kind: "off",  ...dxr({ shadowEnabled: false }), when: (s) => s.dxr?.shadowEnabled },
  ddgi:            { kind: "off",  ...dxr({ ddgiEnabled: false }), when: (s) => s.dxr?.ddgiEnabled },
  ddgiBudget50:    { kind: "tune", ...dxr({ ddgiBudgetMs: 0.5 }), when: (s) => s.dxr?.ddgiEnabled },
  ssao:            { kind: "off",  get: "get_ssao", set: "set_ssao", patch: { enabled: false }, when: (s) => s.ssao?.enabled },
  ssr:             { kind: "off",  get: "get_ssr", set: "set_ssr", patch: { enabled: false }, when: (s) => s.ssr?.enabled },
  contactShadow:   { kind: "off",  get: "get_contact_shadow", set: "set_contact_shadow", patch: { enabled: false }, when: (s) => s.contact?.enabled },
  pcss:            { kind: "off",  get: "get_shadow_pcss", set: "set_shadow_pcss", patch: { enabled: false }, when: (s) => s.pcss?.enabled },
  fog:             { kind: "off",  get: "get_volumetric_fog", set: "set_volumetric_fog", patch: { enabled: false }, when: (s) => s.fog?.enabled },
  fogSlices96:     { kind: "tune", get: "get_volumetric_fog", set: "set_volumetric_fog", patch: { sliceCount: 96 }, when: (s) => s.fog?.enabled && s.fog?.version === 2 },
  fogSlices64:     { kind: "tune", get: "get_volumetric_fog", set: "set_volumetric_fog", patch: { sliceCount: 64 }, when: (s) => s.fog?.enabled && s.fog?.version === 2 },
  clouds:          { kind: "off",  clouds: { enabled: false }, when: (s) => s.clouds?.enabled },
  cloudSteps32:    { kind: "tune", clouds: { steps: 32 }, when: (s) => s.clouds?.enabled },
  shadingV1:       { kind: "tune", get: "get_shading", set: "set_shading", patch: { shadingRevision: 1 }, when: (s) => s.shading?.shadingRevision === 2 },
  dlssBalanced:    { kind: "tune", quality: "balanced", when: (s, m) => m === "dlss" },
  ddgiBudget200:   { kind: "up",   ...dxr({ ddgiBudgetMs: 2 }), when: (s) => s.dxr?.ddgiEnabled },
  fogSlices128:    { kind: "up",   get: "get_volumetric_fog", set: "set_volumetric_fog", patch: { sliceCount: 128 }, when: (s) => s.fog?.enabled && s.fog?.version === 2 && s.fog?.sliceCount < 128 },
  cloudSteps96:    { kind: "up",   clouds: { steps: 96 }, when: (s) => s.clouds?.enabled },
  occlusion:       { kind: "tune", get: "get_occlusion", set: "set_occlusion", patch: { enabled: true }, when: (s) => s.occlusion && !s.occlusion.enabled },
  dlssDlaa:        { kind: "up",   quality: "dlaa", when: (s, m) => m === "dlss" },
  dlssPerformance: { kind: "tune", quality: "performance", when: (s, m) => m === "dlss" },
};

// ─── 純ロジック（tests: gfx_ladder.test.mjs） ──────────────────────────────
export const median = (a) => {
  const v = a.filter(Number.isFinite).sort((x, y) => x - y);
  if (!v.length) return null;
  const m = v.length >> 1;
  return v.length % 2 ? v[m] : (v[m - 1] + v[m]) / 2;
};

// 重いシーン（ゴールデンには無い、この道具だけのもの）。--extra <json> でリポジトリの外のシーンも足せる:
//   [{ "id": "...", "project": "絶対パス", "scene": "scenes/x.json", "camera": { "position": [..], "target": [..] }, "inPlace": true（使い捨ての写しなら。省略可） }]
export const HEAVY_SCENES = [
  // 物体 5000 体 + 影なしの点光源 64 灯。校正の庭の地面と空をそのまま使う。
  //   crowd5000 = プリミティブ（1 体ごとに別メッシュ・別材質＝1 体 1 ドローの最悪の形）/ boxes = 同じドロー数で三角形だけ少ない（ドロー数と頂点の切り分け用）/
  //   props = 実際のゲームに近い形（モデル 5 種 x 材質 8 種を使い回す＝自動インスタンシングと LOD が効く。三角形は 1 体 約 1500）/ skinned = スキンメッシュ 100 体
  { id: "heavy_crowd5000", project: "tests/golden/projects/showcase/sc1_yard", scene: "scenes/heavy_crowd5000.json", from: "scenes/sc1_yard.json", crowd: { count: 5000, lights: 64 },
    camera: { position: [-34, 9, -34], target: [0, 0, 0] } },
  { id: "heavy_boxes5000", project: "tests/golden/projects/showcase/sc1_yard", scene: "scenes/heavy_boxes5000.json", from: "scenes/sc1_yard.json", crowd: { count: 5000, lights: 64, kind: "boxes" },
    camera: { position: [-34, 9, -34], target: [0, 0, 0] } },
  { id: "heavy_props5000", project: "tests/golden/projects/showcase/sc1_yard", scene: "scenes/heavy_props5000.json", from: "scenes/sc1_yard.json", crowd: { count: 5000, lights: 64, kind: "props" },
    camera: { position: [-34, 9, -34], target: [0, 0, 0] } },
  { id: "heavy_skinned100", project: "tests/golden/projects/showcase/sc1_yard", scene: "scenes/heavy_skinned100.json", from: "scenes/sc1_yard.json", crowd: { count: 100, lights: 16, kind: "skinned" },
    camera: { position: [-14, 3.5, -14], target: [0, 0.5, 0] } },
  // 金属の球と床の映り込みを、パストレーサーの正解と比べる部屋（tools/parity の GR-1。設定は gi_eval.py の gi_new_v2 と同じ + RT 反射）。--shots で正解も撮る
  { id: "reflect_gr1", project: "tests/golden/projects/showcase/sc1_yard", scene: "scenes/reflect_gr1.json", parity: "tools/parity/scenes/gi/gr1_small_window.json", reference: { spp: 512, bounces: 8, frameBudgetMs: 40 },
    camera: { position: [3.3, 1.7, -2.7], target: [-2, 0.9, 1] },
    after: [["set_sun", { azimuth: 270, elevation: 33, intensity: 3, ambient: 0, kelvin: 5600 }], ["set_ssao", { enabled: true }], ["set_ssgi", { enabled: false }], ["set_ssr", { enabled: false }], ["set_contact_shadow", { enabled: false }],
            ["set_dxr", { shadowEnabled: true, shadowSunAngle: 0, aoEnabled: false, reflectionsEnabled: true, ddgiEnabled: true, ddgiFollowCamera: false, ddgiBounceIntensity: 1, ddgiIntensity: 1, ddgiHysteresis: 0.97, ddgiRayLength: 30, ddgiNormalBias: 0.02,
              ddgiProbeCountX: 10, ddgiProbeCountY: 4, ddgiProbeCountZ: 8, ddgiSpacing: 0.8, ddgiOriginX: -3.6, ddgiOriginY: 0.4, ddgiOriginZ: -2.8 }],
            ["set_gi_mode", { mode: "new", debugStage: 0 }], ["set_shading", { shadingRevision: 2 }]] },
  // 地形 + 木を約 2000 本（LOD 2 段）+ 仮想ジオメトリの岩
  { id: "heavy_forest", project: "c9", scene: "scenes/lookdev_three_paths.json", camera: { position: [6, 2.2, -14], target: [2, 1.8, 6] },
    prepare: [["terrain_generate", { name: "PathTerrain", amplitude: 0.35, frequency: 0.05, octaves: 5, seed: 11 }],
              ["foliage_scatter", { name: "PathTrees", model: "models/lookdev_tree_lod0.glb;models/lookdev_tree_lod1.glb", surface: "terrain", terrain: "PathTerrain",
                region: [-30, -30, 30, 30], density: 0.6, minSpacing: 1.1, scaleMin: 0.8, scaleMax: 1.3, seed: 5, maxCount: 2000, windEnabled: false }]] },
];

/** tools/parity の検証シーン（box / sphere / 平行光）をエンジンのシーン JSON へ。規則は parity/gi_scene.py の to_engine_scene と同じ。 */
export function parityScene(spec) {
  const lin = (h) => [1, 3, 5].map((i) => { const v = parseInt(h.slice(i, i + 2), 16) / 255; return Math.round((v <= 0.04045 ? v / 12.92 : ((v + 0.055) / 1.055) ** 2.4) * 1e4) / 1e4; });
  const entities = spec.entities.map((e) => {
    const t = { position: e.at ?? [0, 0, 0], rotation: e.rotation ?? [0, 0, 0] };
    if (e.kind === "light") return { name: e.name, directionalLight: { color: [1, 1, 1], direction: [0, -1, 0], ...e.components.directionalLight }, transform: { ...t, scale: [1, 1, 1] } };
    return { name: e.name, primitive: e.kind, color: lin(e.color ?? "#ffffff"), material: { metallic: e.material?.metallic ?? 0, roughness: e.material?.roughness ?? 0.5 },
             transform: { ...t, scale: Array.isArray(e.size) ? e.size : [e.size, e.size, e.size] } };
  });
  return { version: 1, shadows: true, entities, skybox: { drawSkybox: true, envMapPath: "__procedural_sky__", iblIntensity: 1, skyboxIntensity: 1 }, postProcess: { enabled: false, debandOn: false } };
}

/** シーンの JSON へ、格子に並べた物体と点光源を足す（種つき。毎回同じ並び）。 */
export function addCrowd(scene, { count, lights, kind = "primitives" }) {
  let seed = 7;
  const rnd = () => (seed = (seed * 16807) % 2147483647) / 2147483647;
  const side = Math.ceil(Math.sqrt(count)), half = kind === "skinned" ? 10 : 30, step = (half * 2) / side, out = structuredClone(scene);
  const kinds = ["box", "sphere"];
  for (let i = 0; i < count; i++) {
    const h = 0.25 + rnd() * 0.5, x = -half + (i % side + 0.5) * step, z = -half + (Math.floor(i / side) + 0.5) * step;
    if (kind === "props" || kind === "skinned") {
      const m = i % 8, s = kind === "skinned" ? 1 : r2(h * 0.4);
      out.entities.push({ name: `Crowd_${i}`, meshRenderer: { modelPath: kind === "skinned" ? "models/mannequin.glb" : `models/crowd_${i % 5}.glb` },
        material: { metallic: m & 1, roughness: r2(0.2 + (m >> 1) * 0.2) }, transform: { position: [r2(x), kind === "skinned" ? 0 : r2(h * 0.4), r2(z)], rotation: [0, Math.round(rnd() * 360), 0], scale: [s, s, s] } });
      continue;
    }
    out.entities.push({ name: `Crowd_${i}`, primitive: kind === "boxes" ? "box" : kinds[i % 2], color: [0.3 + rnd() * 0.6, 0.3 + rnd() * 0.6, 0.3 + rnd() * 0.6],
      material: { metallic: rnd() < 0.3 ? 1 : 0, roughness: 0.15 + rnd() * 0.7 }, transform: { position: [r2(x), r2(h / 2), r2(z)], scale: [0.3, r2(h), 0.3] } });
  }
  for (let i = 0; i < lights; i++)
    out.entities.push({ name: `CrowdLight_${i}`, pointLight: { color: [0.5 + rnd() * 0.5, 0.5 + rnd() * 0.5, 0.5 + rnd() * 0.5], intensity: 8, range: 9, castShadows: false },
      transform: { position: [r2(-28 + rnd() * 56), 1.6, r2(-28 + rnd() * 56)] } });
  return out;
}

/** 基準を 2 つおきに挟んだ順番。返り値は {base:true} か {id}。先頭と末尾は必ず基準。 */
export function buildSchedule(ids, every = 2) {
  const out = [{ base: true }];
  ids.forEach((id, i) => { out.push({ id }); if ((i + 1) % every === 0 || i === ids.length - 1) out.push({ base: true }); });
  return out;
}

/** 列の i 番目の時点での基準の値を、前後の基準の線形補間で出す。 */
export function baseAt(seq, i, pick) {
  let a = i, b = i;
  while (a >= 0 && !seq[a].base) a--;
  while (b < seq.length && !seq[b].base) b++;
  const va = a >= 0 ? pick(seq[a]) : null, vb = b < seq.length ? pick(seq[b]) : null;
  if (!Number.isFinite(va)) return vb;
  if (!Number.isFinite(vb) || a === b) return va;
  return va + ((vb - va) * (i - a)) / (b - a);
}

/** 1 往復分の計測列から、機能ごとの差（基準 − 機能を変えた後 = 減った時間）を出す。 */
export function savings(seq) {
  const out = {};
  seq.forEach((s, i) => {
    if (s.base) return;
    const leaf = {};
    for (const k of new Set(seq.flatMap((x) => Object.keys(x.leaf ?? {})))) {
      const d = baseAt(seq, i, (x) => x.leaf?.[k] ?? 0) - (s.leaf?.[k] ?? 0);
      if (Math.abs(d) >= 0.05) leaf[k] = r2(d);
    }
    out[s.id] = { gpuMs: baseAt(seq, i, (x) => x.gpuMs) - s.gpuMs, p95Ms: baseAt(seq, i, (x) => x.p95Ms) - s.p95Ms,
                  vramMB: Number.isFinite(s.vramMB) ? baseAt(seq, i, (x) => x.vramMB) - s.vramMB : null, leaf };
  });
  return out;
}

export function parseArgs(argv) {
  const o = { scenes: DEFAULT_SCENES, modes: ["dlss"], what: ["presets", "features"], presets: ["high", "epic"], base: "epic", features: Object.keys(FEATURES),
              rounds: 2, frames: 90, settle: 30, output: [1920, 1080], json: null, exe: null, extra: null, shots: null, list: false, allowBusy: false, uncap: false, uncapSettle: false, dred: false, liveShots: false };
  const lists = new Set(["scenes", "modes", "what", "presets", "features"]), ints = new Set(["rounds", "frames", "settle"]);
  for (let i = 0; i < argv.length; i++) {
    const k = argv[i].replace(/^--/, "");
    if (k === "list") { o.list = true; continue; }
    if (k === "allow-busy") { o.allowBusy = true; continue; }
    if (k === "live-shots") { o.liveShots = true; continue; }
    if (k === "uncap" || k === "dred") { o[k] = true; continue; }
    if (k === "uncap-settle") { o.uncap = o.uncapSettle = true; continue; }   // 切り替え直後も上限なし（GPU 停止の切り分け用）
    if (!argv[i].startsWith("--") || !(k in o)) throw new Error(`知らない引数: ${argv[i]}`);
    const v = argv[++i];
    if (v === undefined) throw new Error(`--${k} の値が無い`);
    if (lists.has(k)) o[k] = v.split(",").map((s) => s.trim()).filter(Boolean);
    else if (ints.has(k)) { o[k] = Number(v); if (!Number.isInteger(o[k]) || o[k] < 1) throw new Error(`--${k} は正の整数`); }
    else if (k === "output") { const m = /^(\d+)x(\d+)$/.exec(v); if (!m) throw new Error("--output は 1920x1080 の形"); o.output = [Number(m[1]), Number(m[2])]; }
    else o[k] = v;
  }
  const bad = (name, list, ok) => { const b = list.filter((x) => !ok.includes(x)); if (b.length) throw new Error(`--${name}: ${b.join(", ")} は無い（${ok.join(" | ")}）`); };
  bad("modes", o.modes, ["dlss", "native"]);
  bad("what", o.what, ["presets", "features"]);
  bad("features", o.features, Object.keys(FEATURES));
  o.frames = Math.min(240, Math.max(30, o.frames));   // perf_stats の履歴は 240 フレーム、benchmark の下限は 30
  return o;
}

// ─── 他のプロセスの GPU 使用 ─────────────────────────────────────────────
const run = (cmd, args, timeout = 20_000) => new Promise((res) => execFile(cmd, args, { encoding: "utf8", timeout, windowsHide: true }, (e, out) => res(e ? null : String(out))));
/** 他プロセスの 3D / Compute の使用率（プロセス別）。ownPid は除く。取れなければ null。 */
export async function gpuOthers(ownPid) {
  const ps = "$n=@{}; Get-Process | % { $n[[int]$_.Id]=$_.ProcessName }; "
    + "Get-CimInstance Win32_PerfFormattedData_GPUPerformanceCounters_GPUEngine | ? { $_.UtilizationPercentage -gt 0 -and $_.Name -match 'engtype_(3D|Compute|Graphics)' } | "
    + "% { if ($_.Name -match 'pid_(\\d+)_') { [pscustomobject]@{ p=[int]$Matches[1]; n=$n[[int]$Matches[1]]; u=[int]$_.UtilizationPercentage } } } | ConvertTo-Json -Compress";
  const out = await run("powershell.exe", ["-NoProfile", "-NonInteractive", "-Command", ps]);
  if (out === null) return null;
  let rows = [];
  try { const j = JSON.parse(out.trim() || "[]"); rows = Array.isArray(j) ? j : [j]; } catch { return null; }
  const by = new Map();
  for (const r of rows) if (r.p !== ownPid) { const e = by.get(r.p) ?? { pid: r.p, name: r.n ?? "?", pct: 0 }; e.pct += r.u; by.set(r.p, e); }
  const procs = [...by.values()].filter((e) => e.pct >= 2).sort((a, b) => b.pct - a.pct);
  return { totalPct: procs.reduce((s, e) => s + e.pct, 0), procs };
}
/** 自分以外が動かしているエンジンの PID。GPU 使用率は起動・読み込みの間 0 に見えるので、プロセスの有無で見る。調べられなければ null。 */
export async function runningEngines() {
  const out = await run("powershell.exe", ["-NoProfile", "-NonInteractive", "-Command", "'n=' + (@(Get-Process | ? { $_.ProcessName -eq 'DX12Engine' } | % { $_.Id }) -join ',')"]);
  const m = /n=([\d,]*)/.exec(out ?? "");
  return m ? m[1].split(",").filter(Boolean).map(Number) : null;
}
/** 計測を始めてよいか。だめなら理由の文字列（エンジンが動いている・調べられない・GPU を 5% 以上使われている）。 */
export async function whyBusy() {
  const eng = await runningEngines();
  if (eng === null) return "動いているエンジンを調べられない";
  if (eng.length) return `ほかのエンジンが動いている（PID ${eng.join(", ")}）`;
  const g = await gpuOthers(-1);
  if (g === null) return "GPU の使用率を読めない";
  return g.totalPct >= 5 ? `他のプロセスが GPU を使っている（${g.procs.map((p) => `${p.name}(${p.pid}):${p.pct}%`).join(", ")}）` : null;
}
async function smi() {
  const out = await run("nvidia-smi", ["--query-gpu=name,driver_version,memory.total,memory.used,clocks.sm,temperature.gpu,power.draw", "--format=csv,noheader,nounits"], 8000);
  if (!out) return null;
  const f = out.trim().split(/\r?\n/)[0].split(",").map((s) => s.trim());
  return { name: f[0], driver: f[1], vramTotalMB: +f[2], vramUsedMB: +f[3], smMHz: +f[4], tempC: +f[5], powerW: +f[6] };
}

// ─── エンジンの操作 ───────────────────────────────────────────────────────
export async function openScene(c, s) {
  let gen = -1;
  for (let i = 0; i < 600; i++) {
    const p = await c.call("ping");
    if (!p.sceneLoading) { gen = p.sceneGeneration; if (!s.newScene && p.currentScene === s.scene) return; break; }
    await sleep(300);
  }
  if (s.newScene) await c.call("new_scene", s.newSceneArgs ?? {}, 300_000); else await c.call("open_scene", { path: s.scene }, 300_000);
  for (let i = 0; i < 600; i++) {
    const p = await c.call("ping");
    if (!p.sceneLoading && (s.newScene ? p.sceneGeneration > gen : p.currentScene === s.scene)) return;
    await sleep(300);
  }
  throw new Error(`シーンが開かない: ${s.name}`);
}

/** connect の call に「エンジンが終わったら即失敗」を足す（素のままだと、落ちたあとも時間切れまで待つ）。 */
export async function connectAlive(eng, pid) {
  const c = await connect(eng.port);
  const alive = () => { try { process.kill(pid, 0); return true; } catch (e) { return e.code === "EPERM"; } };
  return { close: () => c.close(), call: (m, a, t) => new Promise((res, rej) => {
    const timer = setInterval(() => { if (pid && !alive()) { clearInterval(timer); rej(new Error(`エンジンが終了した（${m} の途中。ログ: ${path.join(eng.dir, "dx12_engine.log")}）`)); } }, 1000);
    c.call(m, a, t).then(res, rej).finally(() => clearInterval(timer));
  }) };
}

const tryCall = async (c, m, a = {}) => { try { return await c.call(m, a, 60_000); } catch (e) { if (/エンジンが終了した/.test(e.message)) throw e; return null; } };
async function readState(c) {
  const sc = await tryCall(c, "get_scene_settings");
  return { dxr: await tryCall(c, "get_dxr"), ssao: await tryCall(c, "get_ssao"), ssr: await tryCall(c, "get_ssr"), ssgi: await tryCall(c, "get_ssgi"),
           contact: await tryCall(c, "get_contact_shadow"), occlusion: await tryCall(c, "get_occlusion"), pcss: await tryCall(c, "get_shadow_pcss"), fog: await tryCall(c, "get_volumetric_fog"),
           shading: await tryCall(c, "get_shading"), clouds: sc?.atmosphere?.enabled ? sc.atmosphere.clouds : null, upscaler: await tryCall(c, "get_upscaler") };
}
export async function applyFeature(c, f) {
  if (f.quality) {
    const q = (await c.call("get_upscaler")).quality;
    await c.call("set_upscaler", { quality: f.quality });
    return () => c.call("set_upscaler", { quality: q });
  }
  if (f.clouds) {
    const cur = (await c.call("get_scene_settings")).atmosphere.clouds;
    await c.call("set_scene_settings", { atmosphere: { clouds: { ...cur, ...f.clouds } } });
    return () => c.call("set_scene_settings", { atmosphere: { clouds: cur } });
  }
  const cur = await c.call(f.get);
  const back = Object.fromEntries(Object.keys(f.patch).map((k) => [k, cur[k]]));
  await c.call(f.set, f.patch);
  return () => c.call(f.set, back);
}
export async function setMode(c, mode) {
  if (mode === "native") { await c.call("set_upscaler", { mode: "taa" }); await c.call("set_render_scale", { scale: 1 }); }
}
export async function sample(c, o) {
  await c.call("benchmark", { frames: Math.max(30, o.settle), uncap: o.uncapSettle }, 300_000);   // 切り替え直後の作り直し・履歴の収束を捨てる（FPS 上限つき = GPU を詰めない）
  const b = await c.call("benchmark", { frames: o.frames, uncap: o.uncap }, 300_000);
  const p = await c.call("perf_stats", { window: o.frames });
  let v = null;
  try { v = await c.call("get_vram_budget"); if (!v?.local?.dxgi) console.log(`    get_vram_budget の返り値が想定と違う: ${JSON.stringify(v).slice(0, 300)}`); }
  catch (e) { if (/エンジンが終了した/.test(e.message)) throw e; console.log(`    ${e.message}`); }
  const d = v?.local?.dxgi;   // 落ちても残るように、測るたびに 1 行出す
  console.log(`    ${new Date().toISOString().slice(11, 23)}Z gpu ${r2(p.gpuFrameMs.p50)}ms p95 ${r2(p.gpuFrameMs.p95)}ms frame ${r2(b.frameMs?.avg ?? null)}ms VRAM ${d ? `${Math.round(d.usageBytes / 1048576)} / 予算 ${Math.round((d.budgetBytes ?? 0) / 1048576)}MB` : "?"} draws ${b.drawCalls} tris ${b.triangles} culled ${b.culled}`);
  return { draws: b.drawCalls, tris: b.triangles, gpuMs: p.gpuFrameMs.p50, p95Ms: p.gpuFrameMs.p95, p99Ms: p.gpuFrameMs.p99 ?? null, quality: b.upscaler?.effectiveQuality ?? null, frameP95Ms: b.frameMs?.p95 ?? null, leaf: b.gpuLeafMs, vramMB: v?.local?.dxgi ? v.local.dxgi.usageBytes / 1048576 : null,
           render: b.renderResolution, output: b.upscaler?.outputResolution, upscaler: b.upscaler?.effective, vram: v };
}
/** --shots: 同じ条件の決定論の 1 枚を撮る（絵の比較用。測り終わってから、設定が入っている間に呼ぶ）。 */
async function shot(c, o, scene, mode, id) {   // scene = シーンの項
  if (!o.shots) return;
  fs.mkdirSync(o.shots, { recursive: true });
  // 正解と比べるとき・--live-shots は、普段のフレーム（DLSS のまま）を 600 フレーム回してから撮る。決定論の撮影は DLSS を使わず TAA で描き、
  // DDGI も毎フレーム全部更新するので、DLSS の品質や DDGI の予算の差は出ない。（screenshot_final の settleFrames は決定論のときだけ効く）
  const live = o.liveShots || scene.reference;
  if (live) for (let i = 0; i < 5; i++) await c.call("benchmark", { frames: 120, uncap: false }, 300_000);
  // 大きさを渡さないと、描画の解像度ではなくエディタのビューの矩形（--headless では 780x439）へ縮んだ絵になる
  const size = { width: o.output[0], height: o.output[1] };
  const how = { ...size, ...(live ? {} : { deterministic: true, settleFrames: 64 }) };
  const r = await c.call("screenshot_final", { ...how, gizmos: false, path: path.resolve(o.shots, `${scene.id}.${mode}.${id}.png`) }, 300_000);
  console.log(`    撮影 ${r.path}`);
  if (scene.reference) await c.call("screenshot_final", { ...how, gizmos: false, format: "pfm", path: path.resolve(o.shots, `${scene.id}.${mode}.${id}`) }, 300_000);   // 正解との差は線形 HDR で比べる
}
/** 正解（パストレーサー）を 1 枚。線形 HDR の .pfm とプレビューの .png。 */
async function reference(c, o, scene) {
  if (!o.shots || !scene.reference) return;
  fs.mkdirSync(o.shots, { recursive: true });
  await c.call("render_reference", { ...scene.reference, size: o.output, seed: 1, formats: ["pfm", "png"], output: path.resolve(o.shots, `${scene.id}.reference`) }, 120_000);
  for (const t0 = Date.now(); ;) {
    const s = await c.call("render_reference_status", {}, 60_000);
    if (s.state === "done") break;
    if (s.state === "failed" || s.state === "cancelled" || Date.now() - t0 > 240_000) { await c.call("render_reference_cancel", {}).catch(() => {}); throw new Error(`正解の描画が終わらない: ${s.state} ${s.error ?? ""}`); }
    await sleep(1000);
  }
  console.log(`    正解を撮影 ${scene.reference.spp} spp`);
}
const mark = (what) => console.log(`  > ${new Date().toISOString().slice(11, 23)}Z ${what}`);   // 手順の開始（GPU が落ちたとき、どの手順か分かるように）
const mergeLeaf = (list) => {
  const out = {};
  for (const k of new Set(list.flatMap((l) => Object.keys(l)))) { const m = median(list.map((l) => l[k] ?? 0)); if (m >= 0.01) out[k] = r2(m); }
  return Object.fromEntries(Object.entries(out).sort((a, b) => b[1] - a[1]));
};

async function measure(c, scene, mode, o, ownPid) {
  const res = { scene: scene.id, mode, presets: {}, features: {}, contention: [] };
  const note = async (at) => { const g = await gpuOthers(ownPid); const s = await smi(); res.contention.push({ at, others: g, smi: s }); };
  await note("start");
  const usePreset = async (p) => { const r = await c.call("set_quality_preset", { preset: p }); for (const [m, a] of scene.after ?? []) await c.call(m, a, 60_000); await setMode(c, mode); return r; };
  if (o.what.includes("presets")) {
    const acc = Object.fromEntries(o.presets.map((p) => [p, []]));
    const info = {};
    for (let r = 0; r < o.rounds; r++) for (const p of (r % 2 ? [...o.presets].reverse() : o.presets)) {
      mark(`プリセット ${p}（往復 ${r + 1}）`);
      const q = await usePreset(p);
      if (q.auto) info[p] = { tier: q.auto.tier, reason: q.auto.reason };
      acc[p].push(await sample(c, o));
      if (r === 0) await shot(c, o, scene, mode, p);
    }
    for (const [p, l] of Object.entries(acc))
      res.presets[p] = { gpuP50Ms: r2(median(l.map((x) => x.gpuMs))), gpuP95Ms: r2(median(l.map((x) => x.p95Ms))), gpuP99Ms: r2(median(l.map((x) => x.p99Ms))), quality: l.at(-1).quality, frameP95Ms: r2(median(l.map((x) => x.frameP95Ms))), p95Runs: l.map((x) => r2(x.p95Ms)),
                         draws: l.at(-1).draws, tris: l.at(-1).tris, vramMB: Math.round(median(l.map((x) => x.vramMB)) ?? 0), render: l.at(-1).render, upscaler: l.at(-1).upscaler, passes: mergeLeaf(l.map((x) => x.leaf)), ...(info[p] ?? {}) };
  }
  if (o.what.includes("features")) {
    mark(`基準 ${o.base} へ`);
    await usePreset(o.base);
    await c.call("benchmark", { frames: 60, uncap: o.uncapSettle }, 300_000);
    const st = await readState(c);
    const ids = o.features.filter((id) => FEATURES[id].when(st, mode));
    res.skipped = o.features.filter((id) => !ids.includes(id));
    await reference(c, o, scene);
    const rounds = [], bases = [];
    for (let r = 0; r < o.rounds; r++) {
      const seq = [];
      for (const step of buildSchedule(r % 2 ? [...ids].reverse() : ids)) {
        let undo = null;
        mark(step.base ? "基準" : `機能 ${step.id}`);
        if (!step.base) undo = await applyFeature(c, FEATURES[step.id]);
        const m = await sample(c, o);
        if (r === 0 && (undo ? scene.reference || FEATURES[step.id].kind !== "off" : !seq.length)) await shot(c, o, scene, mode, step.id ?? "base");
        if (undo) { mark(`戻す ${step.id}`); await undo(); }
        seq.push({ ...step, ...m });
        if (step.base) bases.push(m);
      }
      rounds.push(savings(seq));
      if (r === 0) await note("middle");
    }
    for (const id of ids) {
      const d = rounds.map((x) => x[id].gpuMs);
      res.features[id] = { kind: FEATURES[id].kind, savedMs: r2(median(d)), spreadMs: r2((Math.max(...d) - Math.min(...d)) / 2), savedP95Ms: r2(median(rounds.map((x) => x[id].p95Ms))),
                           vramMB: Math.round(median(rounds.map((x) => x[id].vramMB)) ?? 0), leaf: rounds[0][id].leaf };
    }
    res.base = { preset: o.base, gpuP50Ms: r2(median(bases.map((x) => x.gpuMs))), gpuP95Ms: r2(median(bases.map((x) => x.p95Ms))),
                 driftMs: r2(Math.max(...bases.map((x) => x.gpuMs)) - Math.min(...bases.map((x) => x.gpuMs))),
                 vramMB: Math.round(median(bases.map((x) => x.vramMB)) ?? 0), render: bases[0].render, upscaler: bases[0].upscaler, passes: mergeLeaf(bases.map((x) => x.leaf)) };
  }
  await note("end");
  return res;
}

// ─── 表 ───────────────────────────────────────────────────────────────────
export function formatResult(r) {
  const L = [];
  const f = (v, n = 7) => (v === null || v === undefined ? "-" : typeof v === "number" ? v.toFixed(2) : String(v)).padStart(n);
  L.push(`\n== ${r.scene} / ${r.mode} ==`);
  for (const [p, v] of Object.entries(r.presets)) {
    L.push(`  ${p.padEnd(10)} GPU p50 ${f(v.gpuP50Ms)}  p95 ${f(v.gpuP95Ms)}  VRAM ${String(v.vramMB).padStart(5)}MB  内部 ${v.render?.width}x${v.render?.height} ${v.upscaler}${v.tier ? `  [${v.tier}]` : ""}`);
    L.push(`             ${Object.entries(v.passes).slice(0, 9).map(([k, m]) => `${k} ${m}`).join(" / ")}`);
  }
  if (r.base) {
    L.push(`  基準 ${r.base.preset}: GPU p50 ${f(r.base.gpuP50Ms)}  p95 ${f(r.base.gpuP95Ms)}  揺れ ${f(r.base.driftMs, 5)}  VRAM ${r.base.vramMB}MB  内部 ${r.base.render?.width}x${r.base.render?.height}`);
    L.push(`  重い順のパス: ${Object.entries(r.base.passes).slice(0, 12).map(([k, m]) => `${k} ${m}`).join(" / ")}`);
    L.push(`  ${"変えた所".padEnd(18)} 減る ms    ±     VRAM   減ったパス`);
    for (const [id, v] of Object.entries(r.features).sort((a, b) => b[1].savedMs - a[1].savedMs))
      L.push(`  ${id.padEnd(18)} ${f(v.savedMs)} ${f(v.spreadMs, 6)} ${String(v.vramMB).padStart(6)}   ${Object.entries(v.leaf).sort((a, b) => Math.abs(b[1]) - Math.abs(a[1])).slice(0, 4).map(([k, m]) => `${k} ${m}`).join(" / ")}`);
  }
  const busy = r.contention.filter((c) => (c.others?.totalPct ?? 0) >= 5);
  if (busy.length) L.push(`  ★他のプロセスが GPU を使っていた（絶対値は当てにしない）: ${busy.map((c) => `${c.at} ${c.others.totalPct}% (${c.others.procs.slice(0, 3).map((p) => `${p.name}:${p.pct}%`).join(", ")})`).join(" / ")}`);
  else if (r.contention.some((c) => c.others === null)) L.push("  他のプロセスの GPU 使用率を取れなかった");
  else L.push("  他のプロセスの GPU 使用: 5% 未満");
  const s = r.contention.at(-1)?.smi;
  if (s) L.push(`  GPU ${s.name} / ${s.smMHz}MHz / ${s.tempC}C / ${s.powerW}W / VRAM 使用 ${s.vramUsedMB} of ${s.vramTotalMB}MB`);
  return L.join("\n");
}

// ─── main ────────────────────────────────────────────────────────────────
async function main() {
  const o = parseArgs(process.argv.slice(2));
  if (o.list) { for (const [k, v] of Object.entries(FEATURES)) console.log(k.padEnd(18), v.kind); return; }
  const all = new Map(loadGoldenEntries(path.join(REPO_ROOT, "tests", "golden")).scenes.map((s) => [s.name, s]));
  const extra = o.extra ? JSON.parse(fs.readFileSync(o.extra, "utf8")) : [];
  const scenes = o.scenes.map((id) => {
    const own = [...HEAVY_SCENES, ...extra].find((s) => s.id === id);
    if (own) return { name: id, weather: false, ...own };
    const weather = id.endsWith("+weather"), s = all.get(id.replace(/\+weather$/, ""));
    if (!s) throw new Error(`ゴールデンに無いシーン: ${id}`);
    return { ...s, id, weather };
  });
  const exe = o.exe ?? findDefaultExe();
  const before = o.allowBusy ? null : await whyBusy();
  if (before) {
    console.error(`gfx_ladder: ${before}。空くのを待つか、--allow-busy を付ける`);
    process.exit(4);
  }
  const out = { tool: "gfx_ladder", when: new Date().toISOString(), output: o.output, rounds: o.rounds, frames: o.frames, settle: o.settle, uncap: o.uncap, dred: o.dred, results: [] };
  const t0 = Date.now();
  // プロジェクトが同じシーンは 1 つのプロセスで続けて測る。プロジェクトは一時フォルダへ写す（チェックアウトを汚さない）
  for (const proj of new Set(scenes.map((s) => s.project))) {
    const list = scenes.filter((s) => s.project === proj);
    const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "gfx-ladder-"));
    let eng = null, c = null;
    try {
      const inPlace = list.every((s) => s.inPlace);   // すでに使い捨ての写し（大きいプロジェクトを先に写しておくとき）。写さずに開く
      const dir = inPlace ? path.resolve(proj) : path.join(tmp, "proj");
      if (inPlace) { if (!fs.existsSync(dir)) throw new Error(`プロジェクトが無い: ${dir}`); }
      else if (proj === "c9") buildProject(path.join(tmp, "proj"), { only: ["lookdev_three_paths"] });
      else {
        const root = resolveProject(proj);
        if (!root) throw new Error(`プロジェクトが無い: ${proj}`);
        const skip = new Set(["build", ".git", "docs", "art"].map((d) => path.join(root, d)));   // 実行に要らない大きいフォルダ
        fs.cpSync(root, path.join(tmp, "proj"), { recursive: true, filter: (f) => !skip.has(f) });
      }
      for (const s of list) if (s.parity) fs.writeFileSync(path.join(dir, "assets", s.scene), JSON.stringify(parityScene(JSON.parse(fs.readFileSync(path.join(REPO_ROOT, s.parity), "utf8")).spec)));
      for (const s of list) if (s.crowd) {
        const assets = path.join(dir, "assets");
        if (s.crowd.kind === "props") for (let i = 0; i < 5; i++)
          fs.writeFileSync(path.join(assets, "models", `crowd_${i}.glb`), writeGlb(rockMesh({ lat: 24, lon: 32, seed: 11 + i }), { baseColor: [0.4 + i * 0.1, 0.5, 0.7 - i * 0.1, 1], roughness: 0.6, name: `crowd_${i}` }));
        fs.writeFileSync(path.join(assets, s.scene), JSON.stringify(addCrowd(JSON.parse(fs.readFileSync(path.join(assets, s.from), "utf8")), s.crowd)));
      }
      eng = await launchEngine({ exe, project: dir, scene: list[0].scene ?? list[0].launchScene, name: `gfx-ladder-${process.pid}`, extraArgs: [o.dred ? "--dred" : "--no-dred"] });
      let pid = null;
      try { pid = Number(fs.readFileSync(path.join(eng.dir, "engine.pid"), "utf8")); } catch { /* 無ければ除外しない */ }
      c = await connectAlive(eng, pid);
      for (const s of list) {
        await openScene(c, s);
        for (const [m, a] of s.prepare ?? []) await c.call(m, a, 300_000);
        await c.call("set_view_size", { width: o.output[0], height: o.output[1] });
        await c.call("set_editor_camera", { position: s.camera.position, target: s.camera.target });
        if (s.weather) {
          await c.call("set_volumetric_fog", { enabled: true, version: 2, density: 0.01 });
          const at = (await c.call("get_scene_settings")).atmosphere;
          await c.call("set_scene_settings", { atmosphere: { enabled: true, clouds: { ...at.clouds, enabled: true } } });
        }
        for (const mode of o.modes) {
          const up = await c.call("get_upscaler");
          if (mode === "dlss" && !up.dlss?.available) { console.log(`\n== ${s.id} / dlss: 使えない（${up.dlss?.reason}）==`); out.results.push({ scene: s.id, mode, unavailable: up.dlss?.reason }); continue; }
          const r = await measure(c, s, mode, o, pid);
          out.results.push(r);
          console.log(formatResult(r));
        }
      }
    } finally {
      try { c?.close(); } catch { /* 切れている */ }
      eng?.kill();
      for (let i = 0; i < 10; i++) { try { fs.rmSync(tmp, { recursive: true, force: true }); break; } catch { await sleep(500); } }
    }
  }
  out.elapsedSec = Math.round((Date.now() - t0) / 1000);
  console.log(`\n所要 ${out.elapsedSec} 秒`);
  if (o.json) { fs.mkdirSync(path.dirname(path.resolve(o.json)), { recursive: true }); fs.writeFileSync(o.json, JSON.stringify(out, null, 1)); console.log(`JSON: ${o.json}`); }
}

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href)
  main().then(() => process.exit(0), (e) => { console.error(`gfx_ladder: ${e.stack ?? e}`); process.exit(1); });
