// node --test tests/golden/projects/showcase/sc1_yard/sc1_shadow_guard.test.mjs
import test from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { copyProjectToTemp, trackPresetCalls, undoPresetCalls } from "./sc1_shadow_guard.mjs";

const HERE = path.dirname(fileURLToPath(import.meta.url));

test("一時コピーは元のシーンと同じ内容で、消しても元は残る", () => {
  const { dir, cleanup } = copyProjectToTemp(HERE);
  const rel = "assets/scenes/sc1_yard.json";
  assert.ok(fs.existsSync(path.join(dir, rel)));
  fs.writeFileSync(path.join(dir, rel), "{}");
  assert.notEqual(fs.readFileSync(path.join(HERE, rel), "utf8"), "{}"); // 元は無傷
  cleanup();
  assert.ok(!fs.existsSync(dir));
});

test("set_quality_preset を呼んだ回数だけ undo して戻す", async () => {
  const calls = [];
  const c = { call: async (m) => { calls.push(m); return m === "undo" ? { undone: true } : {}; } };
  const st = trackPresetCalls(c);
  await st.call("set_quality_preset", { preset: "epic" });
  await st.call("step_frames", {});
  await st.call("set_quality_preset", { preset: "high" });
  const r = await undoPresetCalls(c, st, async () => {});
  assert.deepEqual(r, { restored: true, undone: 2 });
  assert.equal(calls.filter((m) => m === "undo").length, 2);
});

test("undo が効かなかったら理由を返す", async () => {
  const c = { call: async (m) => (m === "undo" ? { undone: false } : {}) };
  const st = trackPresetCalls(c);
  await st.call("set_quality_preset", { preset: "high" });
  const r = await undoPresetCalls(c, st, async () => {});
  assert.equal(r.restored, false);
});
