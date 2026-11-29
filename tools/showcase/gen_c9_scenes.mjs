// C9 検証シーン(NB-C4)の生成と照合。
//   node tools/showcase/gen_c9_scenes.mjs          # tests/golden/scenes/ へ書く
//   node tools/showcase/gen_c9_scenes.mjs --check  # 生成結果が保存済みの JSON と一致するか(0 一致 / 1 不一致 / 2 実行不能)
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { OUTPUTS } from "./lib/c9_scenes.mjs";

export const SCENES_DIR = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..", "..", "tests", "golden", "scenes");
const text = (obj) => JSON.stringify(obj, null, 2) + "\n";

export function run(argv, dir = SCENES_DIR) {
  const check = argv.includes("--check");
  const out = OUTPUTS();
  const bad = [];
  if (!check) fs.mkdirSync(dir, { recursive: true });
  for (const [name, obj] of Object.entries(out)) {
    const file = path.join(dir, name);
    if (!check) { fs.writeFileSync(file, text(obj)); continue; }
    let cur;
    try { cur = JSON.parse(fs.readFileSync(file, "utf8")); } catch (e) { console.error(`実行不能: ${file}: ${e.message}`); return 2; }
    if (JSON.stringify(cur) !== JSON.stringify(JSON.parse(JSON.stringify(obj)))) bad.push(name);
  }
  if (check) {
    if (bad.length) { console.error("gen_c9_scenes.mjs の出力が tests/golden/scenes と違う: " + bad.join(", ")); return 1; }
    console.log("gen_c9_scenes.mjs の出力は tests/golden/scenes と一致");
  } else console.log("C9 の検証シーンを生成した:", dir);
  return 0;
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) process.exit(run(process.argv.slice(2)));
