// 物理レイヤーと形状キャスト（レーン P）のエンジン実機チェック。
//   node tools/bench/phys_layers_e2e.mjs [--exe <DX12Engine.exe の入ったフォルダ>] [--out <結果フォルダ>]
//
// 確かめること（--background で起動。窓・カーソル・音は出ない）:
//   1. physics_layers の get / set（名前・衝突行列・dryRun・保存ファイル）
//   2. set_entity_layer（名前指定・dryRun・get_physics_state の layer）
//   3. Play 中に physics_query の ray / ray_all / sphere / capsule / box / overlap が mask / ignore どおりに分かれる
//   4. Lua（physics:raycast / sphereCast / layers.mask）が同じ結果を返す
//   5. 衝突行列で外した組は素通りする（Projectile × Default）
//   6. エンジン設定窓の「物理レイヤー」を imgui_screenshot で撮る
// 結果 JSON と PNG は --out（既定 <tmp>/phys-layers-e2e）へ書く。
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { launchInstance, connect, sleep, REPO_ROOT } from "./lib/engine.mjs";

const args = process.argv.slice(2);
const argOf = (k, d) => { const i = args.indexOf(k); return i >= 0 ? args[i + 1] : d; };
const buildDir = argOf("--exe", path.join(REPO_ROOT, "build", "release"));
const outDir = argOf("--out", path.join(os.tmpdir(), "phys-layers-e2e"));
fs.mkdirSync(outDir, { recursive: true });

// --attach <port> --project <dir>: すでに起動してあるエンジンへつなぐ（画面のあるセッションでスケジュールタスクから起動した場合など）。
const attachPort = Number(argOf("--attach", "0")) || 0;
const srcProject = path.join(REPO_ROOT, "tests", "golden", "projects", "golden_core");
const project = argOf("--project", "") || fs.mkdtempSync(path.join(os.tmpdir(), "physlayers-proj-"));
if (!attachPort) fs.cpSync(srcProject, project, { recursive: true });

let failures = 0, checks = 0;
const log = [];
const check = (cond, msg, extra) => { checks++; if (!cond) { failures++; console.log(`FAIL ${msg}`, extra ?? ""); } log.push({ ok: !!cond, msg, extra }); };
const near = (a, b, tol) => Math.abs(a - b) <= tol;

const inst = attachPort
  ? { port: attachPort, kill() {} }
  : await launchInstance({ name: "physlayers-e2e", project, buildDir, mode: "background",
      extraArgs: ["--scene", "scenes/load_defaults.json", "--size", "960x540"] });
try {
  const c = await connect(inst.port);
  await sleep(1500);
  const q = (p) => c.call("physics_query", p);

  // ---- 1. レイヤー ----
  let L = await c.call("physics_layers", { op: "get" });
  check(L.names[0] === "Default" && L.names[2] === "Enemy" && L.isDefault, "既定のレイヤー名", L.names.slice(0, 6));
  const dry = await c.call("physics_layers", { op: "set", names: { 6: "Wall" }, collide: [["Projectile", "Default", false]], dryRun: true });
  check(dry.dryRun && dry.noCollide.length === 1, "dryRun は変更後を返す");
  L = await c.call("physics_layers", { op: "get" });
  check(L.isDefault, "dryRun は保存しない");
  const set = await c.call("physics_layers", { op: "set", names: { 6: "Wall" }, collide: [["Projectile", "Default", false]] });
  check(set.changed && set.names[6] === "Wall" && set.noCollide.length === 1, "set は変更して返す", set.noCollide);
  check(fs.existsSync(path.join(project, "assets", "physics_layers.json")), "assets/physics_layers.json が書かれる");
  let bad = null; try { await c.call("physics_layers", { op: "set", names: { 7: "wall" } }); } catch (e) { bad = e; }
  check(bad != null, "名前の重複は構造化エラー");

  // ---- 2. エンティティ ----
  const mk = async (name, pos, scale) => {
    await c.call("create_entity", { type: "box", name, position: pos });
    await c.call("set_transform", { name, scale });
  };
  const body = async (name, motionType, layer) => {
    await c.call("set_component", { name, component: "rigidBody", data: { motionType } });
    await c.call("set_component", { name, component: "boxCollider", data: { halfExtents: [0.5, 0.5, 0.5] } });
    if (layer != null) await c.call("set_entity_layer", { name, layer });
  };
  await mk("Floor", [0, -0.5, 0], [40, 1, 40]);      await body("Floor", 0);
  await mk("WallA", [5, 1, 0], [1, 4, 4]);           await body("WallA", 0, "Default");
  await mk("EnemyB", [10, 1, 0], [1, 4, 4]);         await body("EnemyB", 0, "Enemy");
  await mk("Ghost", [3, 1, 0], [0.5, 2, 4]);         await body("Ghost", 0, "IgnoreRaycast");
  await mk("Ball", [0, 6, 8], [1, 1, 1]);            await body("Ball", 2, "Projectile");
  await mk("Ball2", [3, 6, 8], [1, 1, 1]);           await body("Ball2", 2, 0);
  await c.call("create_entity", { type: "camera", name: "Cam", position: [0, 6, -14] });
  await c.call("set_component", { name: "Cam", component: "camera", data: { isActive: true } });
  await c.call("set_transform", { name: "Cam", rotation: [15, 0, 0] });
  const dryLayer =await c.call("set_entity_layer", { name: "WallA", layer: "Enemy", dryRun: true });
  check(dryLayer.dryRun && dryLayer.before === 0 && dryLayer.layer === 2, "set_entity_layer dryRun", dryLayer);
  const st0 = await c.call("get_physics_state", { name: "EnemyB" });
  check(st0.layer === 2, "get_physics_state に layer", st0.layer);

  // ---- 3. Play してクエリ ----
  await c.call("play", {});
  await c.call("step_frames", { frames: 90 });
  const ray = await q({ op: "ray", origin: [0, 1, 0], direction: [1, 0, 0] });
  check(ray.hit && ray.name === "WallA" && near(ray.distance, 4.5, 0.05), "ray: IgnoreRaycast の Ghost を飛ばして WallA", ray);
  const rayEnemy = await q({ op: "ray", origin: [0, 1, 0], direction: [1, 0, 0], mask: ["Enemy"] });
  check(rayEnemy.hit && rayEnemy.name === "EnemyB" && rayEnemy.layerName === "Enemy", "ray: mask=Enemy だけ", rayEnemy);
  const rayAll = await q({ op: "ray_all", origin: [0, 1, 0], direction: [1, 0, 0], mask: 4294967295 });
  check(rayAll.count === 3 && rayAll.hits[0].name === "Ghost" && rayAll.hits[2].name === "EnemyB"
    && rayAll.hits[0].distance < rayAll.hits[1].distance, "ray_all: 距離順に 3 件", rayAll.hits?.map((h) => h.name));
  const ign = await q({ op: "ray", origin: [0, 1, 0], direction: [1, 0, 0], ignore: ["WallA"] });
  check(ign.hit && ign.name === "EnemyB", "ray: ignore", ign);
  const sph = await q({ op: "sphere", origin: [0, 1, 0], radius: 0.5, direction: [1, 0, 0], maxDistance: 50 });
  check(sph.hit && sph.name === "WallA" && near(sph.distance, 4.0, 0.08) && near(sph.normal[0], -1, 0.1), "sphere", sph);
  const sphDown = await q({ op: "sphere", origin: [0, 1.5, 12], radius: 0.5, direction: [0, -1, 0], maxDistance: 10 });
  check(sphDown.hit && sphDown.name === "Floor" && near(sphDown.normal[1], 1, 0.1), "sphere: 下へ当てると法線は +Y", sphDown);
  const cap = await q({ op: "capsule", p0: [0, 0.6, 0], p1: [0, 1.4, 0], radius: 0.4, direction: [1, 0, 0], maxDistance: 50 });
  check(cap.hit && cap.name === "WallA", "capsule", cap);
  const box = await q({ op: "box", center: [0, 1, 0], halfExtents: [0.5, 0.5, 0.5], direction: [1, 0, 0], maxDistance: 50, mask: ["Enemy"] });
  check(box.hit && box.name === "EnemyB" && near(box.distance, 9.0, 0.1), "box + mask", box);
  const miss = await q({ op: "sphere", origin: [0, 1, 0], radius: 0.5, direction: [-1, 0, 0], maxDistance: 5 });
  check(miss.hit === false, "sphere: 外れ", miss);
  const all = await q({ op: "sphere", origin: [0, 1, 0], radius: 0.5, direction: [1, 0, 0], maxDistance: 50, all: true, mask: ["Default", "Enemy"] });
  check(all.count === 2 && all.hits[0].name === "WallA", "sphere all:true", all.hits?.map((h) => h.name));
  const ov = await q({ op: "overlap_sphere", center: [10, 1, 0], radius: 1, mask: ["Enemy"] });
  check(ov.count === 1 && ov.entities[0].name === "EnemyB", "overlap_sphere + mask", ov);
  const ov2 = await q({ op: "overlap_box", center: [10, 2.5, 0], halfExtents: [1, 1, 1], mask: ["Default"] });
  check(ov2.count === 0, "overlap_box: mask に無いレイヤーは出ない", ov2);

  // ---- 5. 衝突行列（Projectile × Default を外した）----
  const ball = await c.call("get_entity", { name: "Ball" });
  const ball2 = await c.call("get_entity", { name: "Ball2" });
  const y = (e) => e?.components?.transform?.position?.[1] ?? e?.transform?.position?.[1];
  check(y(ball) < -1, "Projectile の球は Default の床を素通りして落ちる", y(ball));
  check(y(ball2) > 0.3 && y(ball2) < 0.8, "Default の球は床に乗る", y(ball2));

  // ---- 4. Lua ----
  const tok = await c.call("guard_token", { method: "eval_lua" });
  const lua = await c.call("eval_lua", { confirm_token: tok.token, code: [
    "local o = Vec3.new(0,1,0); local d = Vec3.new(1,0,0)",
    "local a = physics:raycast(o, d, 100)",
    "local b = physics:raycast(o, d, 100, { mask = layers.mask('Enemy') })",
    "local s = physics:sphereCast(o, 0.5, d, 50, { mask = {'Default'} })",
    "local n = #physics:raycastAll(o, d, 100, { mask = layers.all() })",
    "return string.format('%s|%s|%.2f|%d|%s|%d', tostring(a.hit), tostring(b.hit), s.distance, n, layers.name(2), layers.mask('Enemy','Default'))",
  ].join("\n") });
  const parts = String(lua.result).split("|");
  check(parts[0] === "true" && parts[1] === "true" && near(Number(parts[2]), 4.0, 0.08) && parts[3] === "3" && parts[4] === "Enemy" && parts[5] === "5",
    "Lua: raycast / sphereCast / raycastAll / layers", lua.result);

  fs.writeFileSync(path.join(outDir, "phys-layers-queries.json"), JSON.stringify({ ray, rayEnemy, rayAll, ign, sph, sphDown, cap, box, miss, all, ov, ov2, lua: lua.result }, null, 2));
  await c.call("stop", {});
  await sleep(500);

  // ---- 6. UI（エンジン設定窓の物理レイヤー）----
  // 1) WallA を選ぶ → Inspector の RigidBody にレイヤー欄が出る
  await c.call("editor_select", { names: ["EnemyB"] }).catch((e) => console.log("editor_select:", e.message));
  await sleep(600);
  const shot1 = await c.call("imgui_screenshot", { hideCursor: true, path: path.join(outDir, "inspector-layer.png") });
  check(!!shot1, "imgui_screenshot（Inspector のレイヤー欄）");
  // 2) エンジン設定窓を開き、「物理レイヤー」節を開く
  const run = await c.call("editor_command_run", { id: "window.engineSettings" }).catch((e) => ({ error: e.message }));
  log.push({ ok: !run.error, msg: "editor_command_run window.engineSettings", extra: run });
  await sleep(800);
  const found = await c.call("imgui_find", { label: "物理レイヤー", contains: true }).catch((e) => ({ error: e.message }));
  log.push({ ok: true, msg: "imgui_find 物理レイヤー", extra: found });
  // 見出しは名前つき要素に出ないので、既定レイアウト（クライアント 2400x1350）の位置を直接押す
  await c.call("imgui_pointer", { action: "click", x: 2010, y: 296 }).catch((e) => console.log("imgui_pointer:", e.message));
  await sleep(600);
  const shot = await c.call("imgui_screenshot", { hideCursor: true, path: path.join(outDir, "physics-layers-settings.png") });
  check(!!shot, "imgui_screenshot");
  // 下へスクロールして衝突行列を撮る
  await c.call("imgui_pointer", { action: "wheel", x: 2150, y: 800, dy: -40 }).catch((e) => console.log("wheel:", e.message));
  await sleep(600);
  const shotM = await c.call("imgui_screenshot", { hideCursor: true, path: path.join(outDir, "physics-layers-matrix.png") });
  check(!!shotM, "imgui_screenshot（衝突行列）");
  const shot2 = await c.call("screenshot_final", { path: path.join(outDir, "scene-view.png") });
  check(!!shot2, "screenshot_final");
} finally {
  fs.writeFileSync(path.join(outDir, "phys-layers-e2e-log.json"), JSON.stringify({ checks, failures, log }, null, 2));
  await inst.kill();
}
console.log(`${failures === 0 ? "PASS" : "FAIL"}: ${checks} checks, ${failures} failures  (out: ${outDir})`);
process.exit(failures === 0 ? 0 : 1);
