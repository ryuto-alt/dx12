// vfx_preset_lint.mjs - assets/engine/vfx2/presets/*.uvfx のオフライン検査（エンジン不要）。
//   使い方: node tools/showcase/vfx_preset_lint.mjs [presetsDir]   （問題があれば終了コード 1）
//   VfxAsset.cpp の検証（モジュール名・列挙・範囲）の主要部分と、DN5 の規約を確かめる:
//     - 参照するテクスチャが assets/engine/ に在る
//     - budget.maxParticles = エミッタの maxParticles の合計、各エミッタで rate × 平均寿命 <= maxParticles
//     - 加算（additive）は sort:"none" を明示（無駄なソートをしない）、α は sort:"auto" 以外にしない（雪のような 8000 個以上の小片だけ none 可）
//     - collision は update の最後に 1 個、plane は collision より前
//     - フリップブックの frames <= cols * rows、smoke6way は dbf が要る
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(here, "..", "..");
const dir = process.argv[2] ? path.resolve(process.argv[2]) : path.join(root, "assets", "engine", "vfx2", "presets");
const INIT = ["shape", "velocity", "lifetime", "size", "color", "rotation"];
const UPDATE = ["gravity", "drag", "curlNoise", "vortex", "attractor", "floor", "collision", "plane"];
const errors = [];

export function lintPreset(name, a, assetsRoot) {
  const e = (m) => errors.push(`${name}: ${m}`);
  if (a.uvfx !== 1) e("uvfx: 1 が要る");
  if (!Array.isArray(a.emitters) || (a.emitters.length === 0 && !(a.layers?.length > 0))) { e("emitters か layers が要る"); return; }   // 粒の無い、レイヤーだけのエフェクトもある（発煙筒など）
  const b = a.budget;
  if (!b || !["maxParticles", "epicMs", "peakMs", "vramMB"].every((k) => typeof b[k] === "number")) e("budget{maxParticles,epicMs,peakMs,vramMB} が要る");
  let sum = 0;
  for (const em of a.emitters) {
    const at = `emitter ${em.name}`;
    sum += em.maxParticles;
    for (const m of em.init ?? []) if (!INIT.includes(m.module)) e(`${at}: init に '${m.module}' は無い`);
    const up = em.update ?? [];
    up.forEach((m, i) => {
      if (!UPDATE.includes(m.module)) e(`${at}: update に '${m.module}' は無い`);
      if (m.module === "collision" && i !== up.length - 1) e(`${at}: collision は update の最後`);
    });
    if (up.filter((m) => m.module === "collision").length > 1) e(`${at}: collision は 1 個まで`);
    if (up.some((m) => m.module === "plane") && !up.some((m) => m.module === "collision")) e(`${at}: plane には collision が要る`);
    const life = em.init.find((m) => m.module === "lifetime")?.range ?? [1, 1];
    const rate = em.spawn?.rate ?? 0;
    const steady = rate * (life[0] + life[1]) / 2;
    if (steady > em.maxParticles) e(`${at}: 定常の粒子数 ${steady.toFixed(0)} が maxParticles ${em.maxParticles} を超える`);
    const r = em.render ?? {};
    if (r.blend === "additive" && r.sort !== "none") e(`${at}: 加算は sort:"none" を明示する`);
    // α でソートなしは、小片が大量（8000 以上。雪）で順序の誤差が見えないものだけ許す（docs/VFX_PRESETS.md に理由を書く）
    if (r.blend === "alpha" && r.sort === "none" && em.maxParticles < 8000) e(`${at}: α の少数の粒でソートなしは使わない（sort:"auto"）`);
    const fb = r.flipbook;
    if (r.kind === "flipbook") {
      if (!fb) e(`${at}: flipbook が要る`);
      else {
        if (fb.frames > fb.cols * fb.rows) e(`${at}: frames > cols*rows`);
        if (fb.channels === "smoke6way" && !fb.dbf) e(`${at}: smoke6way は dbf が要る`);
        for (const t of [r.texture, fb.dbf, fb.mv]) {
          if (t && !fs.existsSync(path.join(assetsRoot, t))) e(`${at}: ${t} が無い`);
        }
      }
    }
    if (r.softMode === "sphere" && !(r.softDistance > 0)) e(`${at}: softMode sphere は softDistance > 0`);
  }
  if (b && sum !== b.maxParticles) e(`budget.maxParticles ${b.maxParticles} != エミッタの合計 ${sum}`);
}

if (process.argv[1] === fileURLToPath(import.meta.url)) {
  const assetsRoot = path.join(root, "assets");
  const files = fs.readdirSync(dir).filter((f) => f.endsWith(".uvfx")).sort();
  for (const f of files) {
    const a = JSON.parse(fs.readFileSync(path.join(dir, f), "utf8"));
    // W1 の 4 種は budget を持たないので、DN5 の 7 種だけ budget を必須にする
    if (a.budget || /^p_(smoke_column|dust_motes|snow_blizzard|rain_heavy|fireflies|waterfall_mist|sparks_weld)$/.test(a.name)) lintPreset(f, a, assetsRoot);
  }
  if (errors.length) { console.error(errors.join("\n")); process.exit(1); }
  console.log(`vfx_preset_lint: ${files.length} 件を確認、問題なし`);
}
