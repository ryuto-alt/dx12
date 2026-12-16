// verify_scene と dryRun の差分（レーン V）のエンジン実機チェック。
//   node tools/bench/verify_scene_e2e.mjs [--exe <DX12Engine.exe の入ったフォルダ>] [--out <結果フォルダ>]
//
// 確かめること（--background で起動。窓・カーソル・音は出ない。スクショは撮らない）:
//   1. 壊れたシーン（地面なしの動く剛体・スケール 0・重なり・実在しないスクリプト・カメラなし）で verify_scene が fail を返し、summary.fixFirst が付く
//   2. 同じシーンを TS の runVerifyScene（dx12_verify_scene の本体）に通す: Play → 進める → get_script_errors → Stop で元のモードに戻る
//   3. dryRun:true（ロールバック方式）: set_transform / set_color は {changes, created, deleted} を返し、シーンは変わらず Undo の履歴も増えない
//   4. dryRun:true（preview 方式）: create_entity は created に出て、実際には作られない。非対応の method は E_UNSUPPORTED
// 結果 JSON は --out（既定 <tmp>/verify-scene-e2e）へ書く。
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { pathToFileURL } from "node:url";
import { launchInstance, connect, sleep, REPO_ROOT } from "./lib/engine.mjs";

const args = process.argv.slice(2);
const argOf = (k, d) => { const i = args.indexOf(k); return i >= 0 ? args[i + 1] : d; };
const buildDir = argOf("--exe", path.join(REPO_ROOT, "build", "release"));
const outDir = argOf("--out", path.join(os.tmpdir(), "verify-scene-e2e"));
fs.mkdirSync(outDir, { recursive: true });
const srcProject = path.join(REPO_ROOT, "tests", "golden", "projects", "golden_core");
const project = fs.mkdtempSync(path.join(os.tmpdir(), "verifyscene-proj-"));
fs.cpSync(srcProject, project, { recursive: true });

let failures = 0, checks = 0;
const log = [];
const check = (cond, msg, extra) => { checks++; if (!cond) { failures++; console.log(`FAIL ${msg}`, extra ?? ""); } log.push({ ok: !!cond, msg, extra }); };

const { runVerifyScene } = await import(pathToFileURL(path.join(REPO_ROOT, "tools", "mcp-server", "verifySceneCore.ts")).href);

const inst = await launchInstance({ name: "verifyscene-e2e", project, buildDir, mode: "background",
  extraArgs: ["--scene", "scenes/load_defaults.json", "--size", "960x540"] });
const results = {};
try {
  const c = await connect(inst.port);
  await sleep(1500);

  // ---- 壊れたシーンを作る ----
  await c.call("new_scene", {}).catch(() => {});
  await sleep(500);
  const mkBox = async (name, pos, rb) => {
    await c.call("create_entity", { type: "box", name, position: pos });
    if (rb) {
      await c.call("set_component", { name, component: "rigidBody", data: { motionType: rb } });
      await c.call("set_component", { name, component: "boxCollider", data: { halfExtents: [0.5, 0.5, 0.5] } });
    }
  };
  await mkBox("Falling", [0, 5, 0], 2);          // 地面なし
  await mkBox("Overlap1", [10, 1, 0], 2);        // 初期位置で重なる
  await mkBox("Overlap2", [10.2, 1.1, 0], 2);
  await mkBox("Flat", [20, 1, 0], 2);            // スケール 0
  await c.call("set_transform", { name: "Flat", scale: [1, 0, 1] });
  await mkBox("Scripted", [30, 1, 0]);
  const att = await c.call("attach_lua_component", { name: "Scripted", script: "scripts/does_not_exist.lua" }).catch((e) => ({ error: e.message }));
  results.attach = att;

  // ---- 1. verify_scene ----
  const v = await c.call("verify_scene", {});
  results.verify = v;
  const byId = Object.fromEntries(v.checks.map((x) => [x.id, x]));
  check(v.checks.length === 4, "検査は 4 項目", v.checks.map((x) => x.id));
  check(byId.physics?.status === "fail" && byId.physics.details.issues.some((i) => i.code === "E_NO_GROUND"), "物理: 地面なしを fail にする", byId.physics);
  check(byId.physics.details.issues.some((i) => i.code === "E_ZERO_SCALE"), "物理: スケール 0", byId.physics.details.issues);
  check(byId.physics.details.issues.some((i) => i.code === "E_INITIAL_OVERLAP"), "物理: 初期の重なり", byId.physics.details.issues);
  check(["pass", "warn", "fail"].includes(byId.camera?.status), "カメラの項目がある（new_scene は既定のカメラを持つ）", byId.camera);
  check(!att.error ? byId.references.status === "fail" : true, "参照切れ（実在しないスクリプト）", byId.references);
  check(v.summary.ok === false && v.summary.fail >= 1 && !!v.summary.fixFirst?.id && !!v.summary.fixFirst?.fix, "summary.fixFirst に最初に直す 1 件", v.summary);

  // ---- 2. TS 側の本体（Play → 進める → get_script_errors → Stop）----
  const modeBefore = (await c.call("get_mode", {})).mode;
  const deps = { call: (m, p) => c.call(m, p ?? {}) };
  const full = await runVerifyScene(deps, { frames: 10 });
  results.full = full;
  const modeAfter = (await c.call("get_mode", {})).mode;
  check(modeBefore === "Editor" && modeAfter === "Editor", "dx12_verify_scene の後も Editor に戻っている", { modeBefore, modeAfter });
  const rt = full.checks.find((x) => x.id === "lua_runtime");
  check(!!rt, "lua_runtime の項目が付く（Play できなければ warn）", rt);
  check(full.summary.fail >= 1 && full.checks[0].status === "fail", "fail が先頭に並ぶ", full.checks.map((x) => `${x.id}:${x.status}`));

  // ---- 3. dryRun（ロールバック方式）----
  const posOf = async (n) => (await c.call("get_entity", { name: n })).transform.position;
  const posBefore = await posOf("Falling");
  const undoBefore = await c.call("editor_state", {}).catch(() => null);
  const d = await c.call("set_transform", { name: "Falling", position: [7, 8, 9], dryRun: true });
  results.dryTransform = d;
  const posAfter = await posOf("Falling");
  check(d.dryRun === true && d.executed === false && d.rolledBack === true && d.restored === true, "set_transform dryRun はロールバックして restored:true", d);
  check(Array.isArray(d.changes) && d.changes.some((x) => x.entity === "Falling" && x.component === "Transform"), "changes に Transform の項目", d.changes?.slice(0, 3));
  check(Array.isArray(d.created) && Array.isArray(d.deleted), "created / deleted の配列がある");
  check(JSON.stringify(posBefore) === JSON.stringify(posAfter), "dryRun でシーンは変わらない", { posBefore, posAfter });
  const undoAfter = await c.call("editor_state", {}).catch(() => null);
  check(JSON.stringify(undoBefore?.undo ?? null) === JSON.stringify(undoAfter?.undo ?? null), "dryRun で Undo の履歴は増えない", { b: undoBefore?.undo, a: undoAfter?.undo });
  const dc = await c.call("set_color", { name: "Falling", color: [1, 0, 0], dryRun: true }).catch((e) => ({ error: e.message }));
  results.dryColor = dc;
  check(!dc.error && dc.rolledBack === true && dc.restored === true, "set_color（rollback 方式）", dc);
  const ge = await c.call("get_entity", { name: "Falling" });
  const dren = await c.call("rename_entity", { entity: ge.id ?? ge.entityId, name: "Faller", dryRun: true });
  results.dryRename = dren;
  check(dren.changes?.some((x) => x.component === "Entity" && x.field === "name" && x.after === "Faller"), "rename_entity: Entity.name の差分", dren.changes);
  check((await c.call("get_entity", { name: "Falling" })).name === "Falling", "rename の dryRun で名前は変わらない");

  // ---- 4. dryRun（preview 方式 / 非対応）----
  const cnt0 = (await c.call("list_entities", {})).count ?? null;
  const dcr = await c.call("create_entity", { type: "box", name: "NeverMade", dryRun: true });
  results.dryCreate = dcr;
  check(dcr.dryRun && dcr.created?.length === 1 && Array.isArray(dcr.changes) && Array.isArray(dcr.deleted), "create_entity dryRun: created に出る共通の形", dcr);
  const cnt1 = (await c.call("list_entities", {})).count ?? null;
  check(cnt0 === cnt1, "create_entity dryRun で増えない", { cnt0, cnt1 });
  let unsupported = null;
  try { await c.call("set_ssao", { enabled: false, dryRun: true }); } catch (e) { unsupported = e; }
  results.unsupported = unsupported ? { message: unsupported.message, code: unsupported.code, name: unsupported.errName, details: unsupported.errDetails } : null;
  check(unsupported != null && /E_UNSUPPORTED|not supported/.test(`${unsupported.errName ?? ""}${unsupported.message}`), "非対応の method は構造化エラー", results.unsupported);
  const man = await c.call("describe_mcp_manifest", { name: "set_color" }).catch(() => null);
  results.manifestSetColor = man;
} finally {
  fs.writeFileSync(path.join(outDir, "verify-scene-e2e.json"), JSON.stringify({ checks, failures, log, results }, null, 2));
  await inst.kill();
}
console.log(`${failures === 0 ? "PASS" : "FAIL"}: ${checks} checks, ${failures} failures  (out: ${outDir})`);
process.exit(failures === 0 ? 0 : 1);
