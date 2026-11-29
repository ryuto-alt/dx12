// C9 検証シーン用の使い捨てプロジェクトを作る(open_scene は assets 相対なので、tests/golden/scenes の JSON と素材を並べる)。
// 素材はコミットしない: 法線マップは golden_core のものをコピー、.dxmat と GLB は c9_scenes.mjs / glb.mjs から決定的に生成する。
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { buildManifest, metalNormalMaterials, THREE_PATHS } from "./c9_scenes.mjs";
import { rockMesh, treeMesh, writeGlb } from "./glb.mjs";

const REPO = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..", "..", "..");
export const SCENES_DIR = path.join(REPO, "tests", "golden", "scenes");
const NORMAL_SRC = path.join(REPO, "tests", "golden", "projects", "golden_core", "assets", "textures", "lookdev", "grazing_n.png");

export function generatedAssets() {
  return {
    "models/lookdev_vg_rock.glb": () => writeGlb(rockMesh(), { baseColor: [0.55, 0.52, 0.48, 1], roughness: 0.75, name: "lookdev_vg_rock" }),
    [THREE_PATHS.tree.lods[0]]: () => writeGlb(treeMesh(0), { baseColor: [0.2, 0.42, 0.18, 1], roughness: 0.8, name: "lookdev_tree_lod0" }),
    [THREE_PATHS.tree.lods[1]]: () => writeGlb(treeMesh(1), { baseColor: [0.2, 0.42, 0.18, 1], roughness: 0.8, name: "lookdev_tree_lod1" }),
  };
}

/** dir/ に使い捨てプロジェクトを作る。戻り値 = { project: dir の絶対パス, scenes: {名前: open_scene 用の相対パス}, files: 書いたファイル }。 */
export function buildProject(dir, { scenesDir = SCENES_DIR, only = null } = {}) {
  const man = buildManifest();
  const names = Object.keys(man.scenes).filter((n) => !only || only.includes(n));
  if (!names.length) throw new Error(`シーンが無い: ${only}`);
  const assets = path.join(dir, "assets");
  const files = [];
  const put = (rel, data) => {
    const f = path.join(assets, rel);
    fs.mkdirSync(path.dirname(f), { recursive: true });
    fs.writeFileSync(f, data);
    files.push(rel);
  };
  const scenes = {};
  for (const n of names) {
    const rel = `scenes/${n}.json`;
    put(rel, fs.readFileSync(path.join(scenesDir, man.scenes[n].file)));
    scenes[n] = rel;
  }
  if (names.includes("lookdev_metal_normal")) {
    put(man.scenes.lookdev_metal_normal.textures[0], fs.readFileSync(NORMAL_SRC));
    for (const m of metalNormalMaterials()) put(m.path, JSON.stringify(m.json, null, 2) + "\n");
  }
  if (names.includes("lookdev_three_paths")) {
    for (const [rel, make] of Object.entries(generatedAssets())) put(rel, make());
  }
  const first = scenes[names[0]];
  fs.writeFileSync(path.join(dir, "LookdevC9.dx12proj"), JSON.stringify(
    { assetsDir: "assets", defaultScene: first, lastOpenedScene: first, name: "LookdevC9", scriptsDir: "scripts", version: "0.1.0" }, null, 2));
  fs.mkdirSync(path.join(dir, "scripts"), { recursive: true });
  return { project: path.resolve(dir), scenes, files };
}
