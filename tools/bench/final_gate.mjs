// 統合の最後に流す確認。互いに依存しない部分に分け、GPU を使わない ctest と、GPU を 1 本ずつ使う撮影を同時に流す。
//   node tools/bench/final_gate.mjs [--parts ctest,golden,newscene,repeat,negative] [--jobs 4] [--pwsh <pwsh.exe>] [--dry]
//   サブPC: sp.ps1 e2e -Pool pool-3 'tools\bench\final_gate.mjs' -Line '--pwsh {PWSH}'
//
//   ctest     全体の ctest（gpu / ui ラベルは除く。同時 --jobs 本まで）。★先に全テストをビルドしておく
//   golden    既存シーンのゴールデン（UI と group つきは除く）。基準と比べる
//   newscene  core_new_scene_* の基準の候補を撮る。追跡しているファイルは変えず build/final-gate/candidates へ置く。
//             採用するか（= 基準を置き換えるか）は人が絵を見て決める。合否には「撮れたか」だけを数える
//   repeat    決定論が崩れ得る既存シーン（影のレイトレ・庭）。基準との差は参考で、合否には「撮れたか」だけを数える
//   negative  わざと悪くした対照（基準画像が無い）。合否には「撮れたか」だけを数える
//             どちらも原寸の絵 build/golden-out/<名前>.native.png を、変更前のエンジンの絵と直接比べるために撮る
// golden 以降は GPU を使うので 1 本ずつ順に、ctest はそれと同時に流す。各部分の出力は build/final-gate/<部分>.log。
// 終了コード: 0 = 全部合格 / 1 = どれか不合格 / 4 = ほかのエンジンが動いているので始めなかった
import fs from "node:fs";
import path from "node:path";
import { spawn, spawnSync } from "node:child_process";
import { REPO_ROOT } from "./lib/engine.mjs";
import { loadGoldenEntries } from "./lib/goldenStore.mjs";
import { selectScenes } from "./lib/sceneSelect.mjs";
import { gpuDirFor } from "./lib/gpuKey.mjs";

const args = process.argv.slice(2);
const argOf = (k, d) => { const i = args.indexOf(k); return i >= 0 ? args[i + 1] : d; };
const parts = argOf("--parts", "ctest,golden,newscene,repeat,negative").split(",");
const jobs = Math.min(4, Math.max(1, Number(argOf("--jobs", "4")) || 4));
const known = ["ctest", "golden", "newscene", "repeat", "negative"];
for (const p of parts) if (!known.includes(p)) throw new Error(`不明な部分: ${p}（${known.join(" / ")}）`);

const OUT = path.join(REPO_ROOT, "build", "final-gate");
const GOLDEN = path.join("tools", "bench", "golden.mjs");
const CAND_KEY = "final-gate-candidate";   // 候補の一時置き場（撮ったら OUT へ移す）
const candDir = gpuDirFor(path.join(REPO_ROOT, "tests", "golden"), CAND_KEY);
const NEW_SCENES = ["core_new_scene_epic", "core_new_scene_gi"];
const REPEAT = ["core_rt_shadow_raster", "sc1_fire", "sc1_tower", "sc1_yard"];
const CMD = {   // 既知の赤（tools/known_red.json）は ctest.ps1 の既定どおり、新しい赤とは別に数える
  ctest: [argOf("--pwsh", "pwsh"), ["-NoProfile", "-ExecutionPolicy", "Bypass", "-File", path.join("tools", "ctest.ps1"), "-All", "-Jobs", String(jobs)]],
  golden: [process.execPath, [GOLDEN, "--no-ui"]],
  newscene: [process.execPath, [GOLDEN, "--group", "repeat", "--no-ui", "--only", NEW_SCENES.join(","), "--update", "--gpu-update", "--gpu-key", CAND_KEY]],
  repeat: [process.execPath, [GOLDEN, "--group", "repeat", "--no-ui", "--only", REPEAT.join(",")]],
  negative: [process.execPath, [GOLDEN, "--group", "negative", "--no-ui"]],
};

const entries = loadGoldenEntries(path.join(REPO_ROOT, "tests", "golden"));
const list = Array.isArray(entries) ? entries : entries.scenes;
const hasRoot = !!process.env.DX12_GOLDEN_PROJECTS_ROOT;
const goldenNames = selectScenes(list, { hasRoot }).scenes.filter((s) => s.kind !== "ui").map((s) => s.name);
const newNames = selectScenes(list, { hasRoot, group: "repeat", only: new Set(NEW_SCENES) }).scenes.map((s) => s.name);
if (newNames.length !== NEW_SCENES.length) throw new Error(`新規シーンのゴールデンが足りない: ${newNames.join(", ")}`);

const shotNames = { repeat: selectScenes(list, { hasRoot, group: "repeat", only: new Set(REPEAT) }).scenes.map((s) => s.name),
                    negative: selectScenes(list, { hasRoot, group: "negative" }).scenes.map((s) => s.name) };

if (args.includes("--dry")) {
  for (const p of parts) console.log(`${p}: ${CMD[p][0]} ${CMD[p][1].join(" ")}`);
  console.log(`golden の対象 ${goldenNames.length} シーン: ${goldenNames.join(", ")}\nnewscene の対象: ${newNames.join(", ")}\nrepeat の対象: ${shotNames.repeat.join(", ")}\nnegative の対象: ${shotNames.negative.join(", ")}\n候補の置き場: ${candDir} → ${path.join(OUT, "candidates")}`);
  process.exit(0);
}

if (parts.some((p) => p !== "ctest")) {
  const t = spawnSync("tasklist", ["/fi", "imagename eq DX12Engine.exe", "/fo", "csv", "/nh"], { encoding: "utf8", windowsHide: true }).stdout ?? "";
  if (/DX12Engine\.exe/i.test(t)) { console.error("ほかの DX12Engine が動いているので始めない"); process.exit(4); }
  if (parts.includes("newscene") && fs.existsSync(candDir)) throw new Error(`前回の候補が残っている: ${candDir}`);
}
fs.mkdirSync(OUT, { recursive: true });

const run = (p) => new Promise((resolve) => {
  const t0 = Date.now(), log = path.join(OUT, `${p}.log`), fd = fs.openSync(log, "w");
  console.log(`[${p}] 開始`);
  const done = (code) => {
    fs.closeSync(fd);
    const lines = fs.readFileSync(log, "utf8").split(/\r?\n/);
    const keep = p === "ctest" ? lines.filter((l) => /tests passed|\*\*\*|summary|NEW RED|known red|retry|cpu jobs/.test(l)) : lines.filter((l) => /^(ok  |FAIL|SKIP|UPD |GPU:|対象外)|不合格|撮影失敗|^ {7}\S/.test(l));
    console.log(`[${p}] 終了コード ${code}（${((Date.now() - t0) / 1000).toFixed(0)} 秒）\n${(keep.length ? keep : lines.slice(-20)).map((l) => `  ${l}`).join("\n")}`);
    resolve(code);
  };
  const c = spawn(CMD[p][0], CMD[p][1], { cwd: REPO_ROOT, stdio: ["ignore", fd, fd], windowsHide: true });
  let ended = false;
  c.on("error", (e) => { if (!ended) { ended = true; fs.writeSync(fd, `起動できない: ${e.message}\n`); done(2); } });
  c.on("close", (code) => { if (!ended) { ended = true; done(code ?? 1); } });
});

async function gpuChain() {
  const r = {};
  if (parts.includes("golden")) r.golden = await run("golden");
  if (parts.includes("newscene")) {
    r.newscene = await run("newscene");
    const to = path.join(OUT, "candidates");
    if (fs.existsSync(candDir)) {
      fs.rmSync(to, { recursive: true, force: true });
      fs.renameSync(candDir, to);
    }
    const missing = newNames.filter((n) => !fs.existsSync(path.join(to, `${n}.png`)));
    if (missing.length) { console.log(`[newscene] 撮れていない: ${missing.join(", ")}`); r.newscene ||= 1; }
    else console.log(`[newscene] 候補: ${to}`);
  }
  for (const p of ["repeat", "negative"]) {
    if (!parts.includes(p)) continue;
    const t0 = Date.now();
    await run(p);
    const missing = shotNames[p].filter((n) => { const f = path.join(REPO_ROOT, "build", "golden-out", `${n}.native.png`); return !fs.existsSync(f) || fs.statSync(f).mtimeMs < t0; });
    console.log(missing.length ? `[${p}] 撮れていない: ${missing.join(", ")}` : `[${p}] ${shotNames[p].length} 枚とも撮れた（基準との差は参考）`);
    r[p] = missing.length ? 1 : 0;
  }
  return r;
}
const [ct, gp] = await Promise.all([parts.includes("ctest") ? run("ctest") : null, gpuChain()]);
const all = { ...(ct === null ? {} : { ctest: ct }), ...gp };
console.log(`\nまとめ: ${Object.entries(all).map(([k, v]) => `${k}=${v === 0 ? "合格" : `不合格(${v})`}`).join(" / ")}`);
process.exit(Object.values(all).every((v) => v === 0) ? 0 : 1);
