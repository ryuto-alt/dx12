// C9(MH-2 直接光の BRDF v2)の検証シーンの定義(NB-C4)。シーン JSON とカメラ・光の値はここが唯一の正。
//   tests/golden/scenes/lookdev_metal_normal.json  … 法線マップ付きの金属球(W1-C5 持ち越し: 地平線の漏れ。C9 (f))
//   tests/golden/scenes/lookdev_sphere_light.json  … sourceRadius 0.2m の球光 + roughness 0.05 の床(ハイライトの直径と縦横比。C9 (e) / G34)
//   tests/golden/scenes/lookdev_three_paths.json   … 地形・植生・VG の 3 経路(FLIP の記録。C9 (f))
//   tests/golden/scenes/lookdev_c9.manifest.json   … 上の 3 枚のカメラ・仮想の準備手順・使う素材の表(計測スクリプトが読む)
// 再生成: node tools/showcase/gen_c9_scenes.mjs / 照合: --check(生成結果が保存済みの JSON と一致するか)。
// シーン JSON は assets 相対の参照だけを持つ(open_scene が assets 相対のため)。素材は lib/c9_project.mjs が使い捨てプロジェクトへ並べる。

const tf = (p, r = [0, 0, 0], s = [1, 1, 1]) => ({ position: p, rotation: r, scale: s });

export const FOV_V_DEG = 45;   // エディタカメラの縦 FOV(tools/parity の FOV_V_DEG と同じ)

// ── 1) lookdev_metal_normal ─────────────────────────────────────────────────
// 太陽だけ(IBL・空・環境光 0)で金属球を照らす。幾何の法線が太陽に背を向けた画素(N_geo·L < 0)は本来真っ暗なので、
// そこに光が出ていれば法線マップで曲げた法線の「地平線の漏れ」。球の位置・半径は解析的に分かるので、画像から数えられる。
export const METAL_NORMAL = {
  name: "lookdev_metal_normal",
  camera: { position: [0, 1.3, -6.5], target: [0, 0.55, 0] },
  sunDir: [-0.9, -0.3, 0.3],          // 光の進む向き(太陽 → シーン)。L(表面 → 光)は -sunDir。右から低く差す
  sunIntensity: 4.0,
  spheres: [-3.0, -1.5, 0.0, 1.5, 3.0].map((x, i) => ({
    name: `Metal_${i}`, center: [x, 0.55, 0], radius: 0.55, roughness: [0.15, 0.3, 0.45, 0.6, 0.8][i],
    material: `materials/lookdev_metal_normal_r${i}.dxmat`,
  })),
  normalMap: "textures/lookdev/grazing_n.png",   // golden_core の手続き法線マップをそのまま使う(CC0・自作)
  uvTiling: [6, 3],
};

// ── 2) lookdev_sphere_light ─────────────────────────────────────────────────
// 暗い床(誘電体・roughness 0.05)に球光を当てる。床の鏡像として光源の像が映る = ハイライト。
// カメラは床を 80 度の俯角で見下ろす(縦横比が 1 に近い)。理論値は c9_geometry.mjs の highlightTheory(鏡像の球の見込み)で画素ごとに出す。
export const SPHERE_LIGHT = {
  name: "lookdev_sphere_light",
  camera: { position: [0, 3.0, -0.529], target: [0, 0, 0] },   // 俯角 80 度
  floor: { y: 0, size: 24, color: [0.05, 0.05, 0.05], roughness: 0.05 },
  light: { position: [0, 1.0, 0], radius: 0.2, intensity: 500, range: 20, color: [1, 1, 1] },
};

// ── 3) lookdev_three_paths ──────────────────────────────────────────────────
// 地形(Terrain の描画経路)・植生(FoliageLayer の GPU インスタンス経路)・VG(Nanite 風の可視性バッファ経路)を 1 枚に並べる。
// 地形は平坦で作り、起伏は準備の MCP(terrain_generate、seed 固定)で足す。植生は foliage_scatter(seed 固定)、VG は vg_cook(岩の glb は 22 万三角形)。
// どの経路も BRDF V2 の材質シェーディングを通るかを、V1 / V2 / PT の FLIP で見る。カメラは経路ごとに 1 つ(領域を混ぜない)。
export const THREE_PATHS = {
  name: "lookdev_three_paths",
  sunDir: [-0.45, -0.6, 0.5],
  sunIntensity: 3.5,
  terrain: { name: "PathTerrain", worldSize: 60, resolution: 128, maxHeight: 4, position: [-30, 0, -30], color: [0.34, 0.38, 0.24, 1] },
  vgRock: { name: "PathVgRock", position: [0, 1.0, 14], modelPath: "models/lookdev_vg_rock.glb", triangles: 224_400 },
  tree: { lods: ["models/lookdev_tree_lod0.glb", "models/lookdev_tree_lod1.glb"] },
  cameras: [
    { name: "terrain", position: [-8, 3.2, -10], target: [-6, 0.6, 2] },
    { name: "vegetation", position: [6, 2.2, -6], target: [10, 1.8, 6] },
    { name: "vg", position: [0, 2.2, 8.5], target: [0, 1.0, 14] },
  ],
  // 準備の MCP 呼び出し(open_scene の後に、この順で)。seed を固定して 2 回で同じ絵にする。
  prepare: [
    { method: "terrain_generate", params: { name: "PathTerrain", amplitude: 0.35, frequency: 0.05, octaves: 5, seed: 11 } },
    { method: "foliage_scatter", params: {
      name: "PathTrees", model: "models/lookdev_tree_lod0.glb;models/lookdev_tree_lod1.glb", surface: "terrain", terrain: "PathTerrain",
      region: [-30, -30, 30, 30], density: 0.02, minSpacing: 5, scaleMin: 0.8, scaleMax: 1.3, seed: 5, maxCount: 400, windEnabled: false } },
    { method: "vg_cook", params: { path: "models/lookdev_vg_rock.glb", force: false } },
    { method: "set_virtual_geometry", params: { enabled: true } },
  ],
  vgWait: { statsMethod: "vg_stats", timeoutSec: 180, queueGraceSec: 20 },
};

const postOff = { enabled: false, lightingUnits: 0 };
const flat = { taa: { enabled: false }, ssao: { enabled: false }, ssr: { enabled: false }, ssgi: { enabled: false } };

export function sunEntity(dir, intensity) {
  return { name: "Sun", directionalLight: { direction: dir, color: [1.0, 0.97, 0.9], intensity, ambient: 0.0 }, transform: tf([0, 12, 0], [55, -30, 0]) };
}

export function buildMetalNormal() {
  const c = METAL_NORMAL;
  const es = [sunEntity(c.sunDir, c.sunIntensity)];
  for (const s of c.spheres) {
    es.push({ name: s.name, primitive: "sphere", primitiveSize: s.radius, color: [0.95, 0.93, 0.88],
      material: { metallic: 1.0, roughness: s.roughness }, materialAssets: [s.material], transform: tf(s.center) });
  }
  return { skybox: { iblIntensity: 0.0, skyboxIntensity: 0.0, drawSkybox: false }, entities: es, shadows: false, postProcess: postOff, ...flat };
}

export function buildSphereLight() {
  const c = SPHERE_LIGHT;
  const es = [
    { name: "Floor", primitive: "plane", primitiveSize: c.floor.size, color: c.floor.color,
      material: { metallic: 0.0, roughness: c.floor.roughness }, transform: tf([0, c.floor.y, 0]) },
    { name: "SphereLight", pointLight: { color: c.light.color, intensity: c.light.intensity, range: c.light.range, sourceRadius: c.light.radius },
      transform: tf(c.light.position) },
  ];
  return { skybox: { iblIntensity: 0.0, skyboxIntensity: 0.0, drawSkybox: false }, entities: es, shadows: false,
    postProcess: { enabled: false, lightingUnits: 1, exposureMode: 1, ev100: 10.0, evComp: 0.0 }, ...flat };
}

export function buildThreePaths() {
  const c = THREE_PATHS;
  const es = [sunEntity(c.sunDir, c.sunIntensity)];
  es.push({ name: c.terrain.name, terrain: { resolution: c.terrain.resolution, worldSize: c.terrain.worldSize, maxHeight: c.terrain.maxHeight,
    heightmapPath: "", uvScale: 24, color: c.terrain.color }, transform: tf(c.terrain.position) });
  es.push({ name: c.vgRock.name, meshRenderer: { modelPath: c.vgRock.modelPath }, transform: tf(c.vgRock.position, [0, 0, 0], [1.4, 1.4, 1.4]) });
  return { skybox: { iblIntensity: 1.0, skyboxIntensity: 1.0, drawSkybox: true }, entities: es, shadows: true, postProcess: postOff,
    virtualGeometry: { enabled: true, lodPixelError: 1.0, hzbCulling: true, coneCulling: true, instanceMinPx: 0.5, vramBudgetMB: 3072 },
    taa: { enabled: false } };
}

/** 法線マップ付きの金属の .dxmat(球ごとの粗さ)。entity の material と同じ値にして、どちらが優先されても同じになるようにする。 */
export function metalNormalMaterials() {
  const c = METAL_NORMAL;
  return c.spheres.map((s) => ({
    path: s.material,
    json: { name: s.material.replace(/^materials\//, "").replace(/\.dxmat$/, ""), normal: c.normalMap, metallic: 1.0, roughness: s.roughness,
      uvTiling: c.uvTiling, source: "tools/showcase/lib/c9_scenes.mjs(手続き生成)", license: "CC0-1.0" },
  }));
}

export function buildManifest() {
  return {
    schema: "lookdev-c9/1",
    note: "C9 の受け入れ (e)(f) の検証シーンの表。値の正は tools/showcase/lib/c9_scenes.mjs(gen_c9_scenes.mjs が書く)。",
    fovVDeg: FOV_V_DEG,
    scenes: {
      lookdev_metal_normal: { file: "lookdev_metal_normal.json", camera: METAL_NORMAL.camera, sunDir: METAL_NORMAL.sunDir,
        spheres: METAL_NORMAL.spheres.map((s) => ({ name: s.name, center: s.center, radius: s.radius, roughness: s.roughness })),
        materials: metalNormalMaterials().map((m) => m.path), textures: [METAL_NORMAL.normalMap] },
      lookdev_sphere_light: { file: "lookdev_sphere_light.json", camera: SPHERE_LIGHT.camera, floor: SPHERE_LIGHT.floor, light: SPHERE_LIGHT.light },
      lookdev_three_paths: { file: "lookdev_three_paths.json", cameras: THREE_PATHS.cameras, prepare: THREE_PATHS.prepare,
        generated: ["models/lookdev_vg_rock.glb", ...THREE_PATHS.tree.lods], vgTriangles: THREE_PATHS.vgRock.triangles },
    },
  };
}

export const OUTPUTS = () => ({
  "lookdev_metal_normal.json": buildMetalNormal(),
  "lookdev_sphere_light.json": buildSphereLight(),
  "lookdev_three_paths.json": buildThreePaths(),
  "lookdev_c9.manifest.json": buildManifest(),
});

