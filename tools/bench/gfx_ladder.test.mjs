// gfx_ladder.mjs の純ロジック（順番・補間・差・引数・表）。エンジンは起動しない。 node --test tools/bench/gfx_ladder.test.mjs
import test from "node:test";
import assert from "node:assert/strict";
import { FEATURES, HEAVY_SCENES, addCrowd, baseAt, buildSchedule, formatResult, median, parseArgs, savings } from "./gfx_ladder.mjs";

test("順番: 先頭と末尾は基準、機能は 2 つまで続く", () => {
  for (const n of [1, 2, 3, 6, 7]) {
    const s = buildSchedule([...Array(n).keys()].map(String));
    assert.ok(s[0].base && s.at(-1).base);
    assert.equal(s.filter((x) => !x.base).length, n);
    for (let i = 2; i < s.length; i++) assert.ok(s[i].base || s[i - 1].base || s[i - 2].base);
  }
});

test("基準がゆっくり動いても差に乗らない", () => {
  const seq = [{ base: true, gpuMs: 10, p95Ms: 11, vramMB: 100, leaf: { a: 4 } }, { id: "x", gpuMs: 9, p95Ms: 10, vramMB: 90, leaf: { a: 3 } },
               { id: "y", gpuMs: 12, p95Ms: 13, vramMB: 100, leaf: { a: 4 } }, { base: true, gpuMs: 13, p95Ms: 14, vramMB: 100, leaf: { a: 4 } }];
  assert.equal(baseAt(seq, 1, (s) => s.gpuMs), 11);
  const d = savings(seq);
  assert.equal(d.x.gpuMs, 2); assert.equal(d.y.gpuMs, 0); assert.equal(d.x.vramMB, 10);
  assert.deepEqual(d.x.leaf, { a: 1 }); assert.deepEqual(d.y.leaf, {});
});

test("median は数でないものを除く", () => { assert.equal(median([3, null, 1]), 2); assert.equal(median([]), null); });

test("引数", () => {
  const o = parseArgs(["--scenes", "a,b", "--modes", "native", "--frames", "999", "--output", "1280x720"]);
  assert.deepEqual([o.scenes, o.modes, o.frames, o.output], [["a", "b"], ["native"], 240, [1280, 720]]);
  for (const bad of [["--nope", "1"], ["--modes", "fsr"], ["--features", "zzz"], ["--rounds", "0"], ["--output", "x"], ["--json"]]) assert.throws(() => parseArgs(bad));
});

test("他のプロセスが GPU を使っていたら表に出る", () => {
  const r = { scene: "s", mode: "dlss", presets: {}, features: {}, contention: [{ at: "start", others: { totalPct: 40, procs: [{ name: "game", pct: 40 }] } }] };
  assert.match(formatResult(r), /★.*game:40%/);
  r.contention[0].others = { totalPct: 0, procs: [] };
  assert.doesNotMatch(formatResult(r), /★/);
});

test("機能の定義は戻せる形", () => {
  for (const [id, f] of Object.entries(FEATURES)) assert.ok(f.quality || f.clouds || (f.get && f.set && f.patch), id);
});

test("重いシーン: 物体と灯りの数が指定どおりで、毎回同じ・元は変えない", () => {
  const base = { entities: [{ name: "Ground" }] };
  const a = addCrowd(base, { count: 5000, lights: 64 }), b = addCrowd(base, { count: 5000, lights: 64 });
  assert.equal(base.entities.length, 1);
  assert.equal(a.entities.length, 5065);
  assert.deepEqual(a, b);
  assert.equal(new Set(a.entities.map((e) => e.name)).size, 5065);
  for (const kind of ["boxes", "props", "skinned"]) assert.equal(addCrowd(base, { count: 100, lights: 4, kind }).entities.length, 105);
  const props = addCrowd(base, { count: 5000, lights: 0, kind: "props" }).entities.slice(1);
  assert.equal(new Set(props.map((e) => e.meshRenderer.modelPath + JSON.stringify(e.material))).size, 40);   // 使い回し = 40 組
  assert.ok(a.entities.slice(1).every((e) => e.transform.position.every(Number.isFinite)));
  assert.equal(new Set(HEAVY_SCENES.map((s) => s.id)).size, HEAVY_SCENES.length);
});
