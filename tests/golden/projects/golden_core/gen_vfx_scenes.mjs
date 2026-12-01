// UnoFX（W1-BD7）のゴールデン用シーンを生成する。gen_scenes.mjs とは別（VFX の資産は engine/ 側にあり、プロジェクトの外を指す）。
//   vfx_flipbook : 夜の地面に、フリップブックの焚き火（炎 + 6-way の煙）を 1 つ。時刻は vfx_seek で決める（素の warmup は実時間 dt で、読み込み直後にハッシュがずれうる。golden 登録は golden.mjs に seek 指定が入ってから）。
//   vfx_sprite   : 同じ配置で旧系（スプライト）の p_core_fire。BD7 の A/B 比較（上半分の明るさ・ちらつき）用で、ゴールデンには登録しない。
//   vfx_collision: W2-D1。階段（6 段。踏み面 0.6m・蹴上げ 0.18m・幅 4m）に、p_sparks_weld 相当の火花（collision + plane）と、
//                  階段の表面から出る塵（shape depthSurface）を当てる。検証は vfx_collision_check.mjs（vfx_seek t=1.0 → vfx_probe）。
//                  資産は golden_core の assets/vfx/p_sparks_stairs.uvfx（このファイルが書く）。
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const OUT = path.join(path.dirname(fileURLToPath(import.meta.url)), "assets", "scenes");
const tf = (p, r = [0, 0, 0], s = [1, 1, 1]) => ({ position: p, rotation: r, scale: s });
const scene = (asset) => ({
  skybox: { iblIntensity: 0.15, skyboxIntensity: 0.1, drawSkybox: true },
  shadows: false,
  entities: [
    { name: "Moon", directionalLight: { direction: [-0.3, -1.0, 0.2], color: [0.55, 0.65, 1.0], intensity: 0.35, ambient: 0.0 },
      transform: tf([0, 12, 0], [70, -20, 0]) },
    { name: "Ground", primitive: "plane", primitiveSize: 30, color: [0.18, 0.17, 0.16], material: { metallic: 0.0, roughness: 0.9 }, transform: tf([0, 0, 0]) },
    { name: "Stone", primitive: "box", color: [0.35, 0.34, 0.33], material: { metallic: 0.0, roughness: 0.8 }, transform: tf([-1.1, 0.25, 0.6], [0, 20, 0], [0.6, 0.5, 0.5]) },
    { name: "Fire", transform: tf([0, 0, 0]), vfx: { asset } },
  ],
});
const write = (name, s) => fs.writeFileSync(path.join(OUT, `${name}.json`), JSON.stringify(s, null, 2) + "\n");
write("vfx_flipbook", scene("engine/vfx_core/p_core_flipbook_fire.uvfx"));
write("vfx_sprite", scene("engine/vfx_core/p_core_fire.uvfx"));

// ---- vfx_collision（W2-D1）----
export const STAIRS = { steps: 6, run: 0.6, rise: 0.18, width: 4.0 };
const stairs = [];
for (let i = 0; i < STAIRS.steps; i++) {
  const h = (i + 1) * STAIRS.rise;
  stairs.push({ name: `Step${i}`, primitive: "box", color: [0.42, 0.40, 0.38], material: { metallic: 0.0, roughness: 0.85 },
    transform: tf([0, h / 2, i * STAIRS.run + STAIRS.run / 2], [0, 0, 0], [STAIRS.width, h, STAIRS.run]) });
}
const collisionScene = {
  skybox: { iblIntensity: 0.2, skyboxIntensity: 0.1, drawSkybox: true },
  shadows: false,
  ssao: { enabled: true },   // 深度プリパスを走らせる（衝突が深度を読む。プリパスが無いフレームは平面だけで判定する）
  entities: [
    { name: "Moon", directionalLight: { direction: [-0.3, -1.0, 0.4], color: [0.6, 0.68, 1.0], intensity: 0.5, ambient: 0.0 },
      transform: tf([0, 12, 0], [60, -20, 0]) },
    { name: "Ground", primitive: "plane", primitiveSize: 30, color: [0.18, 0.17, 0.16], material: { metallic: 0.0, roughness: 0.9 }, transform: tf([0, 0, 0]) },
    ...stairs,
    // 火花の発生源（階段の上 2.2m）と、階段の全体を覆う塵の箱（中心 y = 0.54, 半寸法 (2, 0.54, 1.8)）。位置が違うので別の資産・別のエンティティ。
    { name: "Sparks", transform: tf([0, 2.2, 1.2]), vfx: { asset: "vfx/p_sparks_stairs.uvfx" } },
    { name: "Dust", transform: tf([0, 0.54, 1.8]), vfx: { asset: "vfx/p_dust_stairs.uvfx" } },
  ],
};
const sparks = {
  uvfx: 1, name: "p_sparks_stairs", duration: 3.0, loop: false,
  emitters: [{
    name: "sparks", maxParticles: 1024,
    spawn: { rate: 0, bursts: [{ t: 0.0, count: 600 }] },
    init: [
      { module: "shape", kind: "sphere", radius: 0.35 },
      { module: "velocity", mode: "direction", direction: [0, -1, 0], speed: [1.0, 4.0], spread: 70 },
      { module: "lifetime", range: [1.6, 2.4] },
      { module: "size", start: [0.04, 0.07], end: [0.02, 0.03] },
      { module: "color", start: [7.0, 3.0, 0.8, 1.0], end: [1.5, 0.2, 0.0, 0.0], variation: 0.1 },
    ],
    update: [
      { module: "gravity", value: [0, -9.8, 0] },
      { module: "drag", coefficient: 0.3 },
      { module: "plane", normal: [0, 1, 0], d: 0 },
      { module: "collision", restitution: 0.35, friction: 0.4, thickness: 0.25, response: "bounce", maxSteps: 4 },
    ],
    render: { kind: "sprite", blend: "additive", fade: "quad", softDistance: 0.1, intensity: 1.0, stretch: 1.0 },
  }],
};
const dust = {
  uvfx: 1, name: "p_dust_stairs", duration: 3.0, loop: false,
  emitters: [{
    name: "dust", maxParticles: 512,
    spawn: { rate: 0, bursts: [{ t: 0.0, count: 300 }] },
    init: [
      { module: "shape", kind: "depthSurface", size: [2.0, 0.54, 1.8] },
      { module: "velocity", mode: "direction", direction: [0, 1, 0], speed: [0.0, 0.0] },
      { module: "lifetime", range: [2.5, 2.5] },
      { module: "size", start: [0.03, 0.03], end: [0.03, 0.03] },
      { module: "color", start: [0.9, 0.8, 0.6, 0.8], end: [0.9, 0.8, 0.6, 0.8] },
    ],
    update: [],
    render: { kind: "sprite", blend: "alpha", fade: "none", softDistance: 0.0, softMode: "sphere", intensity: 1.0 },
  }],
};
write("vfx_collision", collisionScene);
const VFX_DIR = path.join(OUT, "..", "vfx");
fs.mkdirSync(VFX_DIR, { recursive: true });
fs.writeFileSync(path.join(VFX_DIR, "p_sparks_stairs.uvfx"), JSON.stringify(sparks, null, 2) + "\n");
fs.writeFileSync(path.join(VFX_DIR, "p_dust_stairs.uvfx"), JSON.stringify(dust, null, 2) + "\n");

// ---- vfx_smoke_sort（W2-D2）----
//   2 本の煙の柱（赤と青。alpha の sprite）が、ほぼ同じ場所で体積が交差する（どの画素でも両方の粒子が深度の順に混ざる）。グローバルソートが効いていれば、柱の粒子が深度の順に混ざる。
//   効いていない（インスタンスごとの描画）と、片方の柱の全粒子がもう片方の全粒子の上に乗る。
//   vfx_smoke_sort      : 既定（sort 未指定 = auto = alpha は viewDepth）。ゴールデンの基準。
//   vfx_smoke_sort_none : 同じ配置で sort:"none"（検査が効いていることの確認。ゴールデンには登録しない）。vfx_sort_check.mjs が FLIP で比べる。
const smokeCol = (name, color, sort) => ({
  uvfx: 1, name, duration: 4.0, loop: false,
  emitters: [{
    name: "col", maxParticles: 256,
    spawn: { rate: 0, bursts: [{ t: 0.0, count: 220 }] },
    init: [
      { module: "shape", kind: "box", size: [0.7, 1.2, 0.7] },
      { module: "velocity", mode: "direction", direction: [0, 1, 0], speed: [0.0, 0.0] },
      { module: "lifetime", range: [4.0, 4.0] },
      { module: "size", start: [0.5, 0.5], end: [0.5, 0.5] },
      { module: "color", start: color, end: color },
    ],
    update: [],
    render: { kind: "sprite", blend: "alpha", fade: "none", softDistance: 0.0, intensity: 1.0, ...(sort ? { sort } : {}) },
  }],
});
const smokeScene = (suffix) => ({
  skybox: { iblIntensity: 0.2, skyboxIntensity: 0.1, drawSkybox: true },
  shadows: false,
  ssao: { enabled: true },   // 深度プリパスを走らせる（読み取り専用の DSV と深度の SRV の経路を通す）
  entities: [
    { name: "Moon", directionalLight: { direction: [-0.3, -1.0, 0.4], color: [0.6, 0.68, 1.0], intensity: 0.5, ambient: 0.0 },
      transform: tf([0, 12, 0], [60, -20, 0]) },
    { name: "Ground", primitive: "plane", primitiveSize: 30, color: [0.18, 0.17, 0.16], material: { metallic: 0.0, roughness: 0.9 }, transform: tf([0, 0, 0]) },
    { name: "SmokeA", transform: tf([0.12, 1.5, -0.12]), vfx: { asset: `vfx/p_smoke_col_a${suffix}.uvfx` } },
    { name: "SmokeB", transform: tf([-0.12, 1.5, 0.12]), vfx: { asset: `vfx/p_smoke_col_b${suffix}.uvfx` } },
  ],
});
const colA = [0.55, 0.14, 0.03, 0.22], colB = [0.03, 0.14, 0.55, 0.22];
for (const [suffix, sort] of [["", undefined], ["_none", "none"]])
{
  fs.writeFileSync(path.join(VFX_DIR, `p_smoke_col_a${suffix}.uvfx`), JSON.stringify(smokeCol(`p_smoke_col_a${suffix}`, colA, sort), null, 2) + "\n");
  fs.writeFileSync(path.join(VFX_DIR, `p_smoke_col_b${suffix}.uvfx`), JSON.stringify(smokeCol(`p_smoke_col_b${suffix}`, colB, sort), null, 2) + "\n");
  write(`vfx_smoke_sort${suffix}`, smokeScene(suffix));
}

// ---- vfx_lowres（W2-D3 / VFX-07）----
//   煙の壁（幅 8m・高さ 3m・厚み 1.2m。alpha の sprite 400 個）の手前に、深度の段差を作る柱（箱）を立てる。
//   vfx_lowres      : resolution "half"（Epic でも Cinematic でも半解像度の組へ入れる = 検査を品質に依らせない）。
//   vfx_lowres_full : 同じ配置で resolution "full"（全解像度の参照。FLIP と縁のハローの比較用。ゴールデンには登録しない）。
//   vfx_lowres_vel  : 全解像度の煙の壁で velocity.write（render_debug の速度の表示に値が出ることの確認用。+X へ 0.8m/s で流れる）。
//   vfx_lowres / vfx_lowres_full の粒子は止まっている（速さ 0）ので決定論で、カメラの位置だけで見え方が決まる。
const wall = (name, render, speed = [0.0, 0.0]) => ({
  uvfx: 1, name, duration: 8.0, loop: true,
  emitters: [{
    name: "wall", maxParticles: 512,
    spawn: { rate: 0, bursts: [{ t: 0.0, count: 400 }] },
    init: [
      { module: "shape", kind: "box", size: [4.0, 1.5, 0.6] },
      { module: "velocity", mode: "direction", direction: [1, 0, 0], speed },
      { module: "lifetime", range: [8.0, 8.0] },
      { module: "size", start: [0.9, 1.3], end: [0.9, 1.3] },
      { module: "color", start: [0.45, 0.44, 0.43, 0.12], end: [0.45, 0.44, 0.43, 0.12], variation: 0.1 },
    ],
    update: [],
    render: { kind: "sprite", blend: "alpha", fade: "none", softDistance: 0.4, intensity: 1.0, ...render },
  }],
});
const lowresScene = (asset) => ({
  skybox: { iblIntensity: 0.3, skyboxIntensity: 0.2, drawSkybox: true },
  shadows: false,
  ssao: { enabled: true },   // 深度プリパスを走らせる（読み取り専用の DSV と深度の SRV の経路。velocity.write も使う）
  entities: [
    { name: "Sun", directionalLight: { direction: [-0.3, -1.0, 0.4], color: [1.0, 0.95, 0.85], intensity: 1.2, ambient: 0.0 },
      transform: tf([0, 12, 0], [60, -20, 0]) },
    { name: "Ground", primitive: "plane", primitiveSize: 30, color: [0.3, 0.28, 0.26], material: { metallic: 0.0, roughness: 0.9 }, transform: tf([0, 0, 0]) },
    { name: "Pillar", primitive: "box", color: [0.55, 0.15, 0.1], material: { metallic: 0.0, roughness: 0.6 }, transform: tf([-1.6, 1.2, -1.8], [0, 15, 0], [0.7, 2.4, 0.7]) },
    { name: "Block", primitive: "box", color: [0.1, 0.3, 0.55], material: { metallic: 0.0, roughness: 0.6 }, transform: tf([1.8, 0.6, 1.4], [0, -20, 0], [1.2, 1.2, 1.2]) },
    { name: "SmokeWall", transform: tf([0, 1.6, 0]), vfx: { asset } },
  ],
});
fs.writeFileSync(path.join(VFX_DIR, "p_smoke_wall.uvfx"), JSON.stringify(wall("p_smoke_wall", { resolution: "half" }), null, 2) + "\n");
fs.writeFileSync(path.join(VFX_DIR, "p_smoke_wall_full.uvfx"), JSON.stringify(wall("p_smoke_wall_full", { resolution: "full" }), null, 2) + "\n");
fs.writeFileSync(path.join(VFX_DIR, "p_smoke_wall_vel.uvfx"), JSON.stringify(wall("p_smoke_wall_vel", { resolution: "full", velocity: { write: true, alphaMin: 0.05 } }, [0.8, 0.8]), null, 2) + "\n");
write("vfx_lowres", lowresScene("vfx/p_smoke_wall.uvfx"));
write("vfx_lowres_full", lowresScene("vfx/p_smoke_wall_full.uvfx"));
write("vfx_lowres_vel", lowresScene("vfx/p_smoke_wall_vel.uvfx"));
