// node --test tools/showcase  … C9 計測の単体テスト(合成画像と偽のエンジンだけ。エンジン・GPU は使わない)。
import test from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import net from "node:net";
import path from "node:path";
import { run as genRun } from "./gen_c9_scenes.mjs";
import { OUTPUTS, METAL_NORMAL, SPHERE_LIGHT, THREE_PATHS, FOV_V_DEG } from "./lib/c9_scenes.mjs";
import { rockMesh, treeMesh, writeGlb, triangleCount } from "./lib/glb.mjs";
import { buildProject } from "./lib/c9_project.mjs";
import { component, countHorizonLeaks, highlightTheory, hitSphere, judgeHighlight, judgeLeaks, makeCamera, measureHighlight, shapeOf, writePfm, readPfm } from "./lib/c9_metrics.mjs";
import { main, parseArgs, exitCodeOf } from "./c9_measure.mjs";

const tmp = () => fs.mkdtempSync(path.join(os.tmpdir(), "c9-test-"));
const W = 480, H = 270;

test("保存済みの検証シーンが生成結果と一致する(tests/golden/scenes)", () => {
  assert.equal(genRun(["--check"]), 0);
});

test("生成物は決定的で、シーンは 3 枚 + manifest。--check は食い違いを検出する", () => {
  assert.equal(JSON.stringify(OUTPUTS()), JSON.stringify(OUTPUTS()));
  assert.deepEqual(Object.keys(OUTPUTS()).sort(), ["lookdev_c9.manifest.json", "lookdev_metal_normal.json", "lookdev_sphere_light.json", "lookdev_three_paths.json"]);
  const d = tmp();
  try {
    assert.equal(genRun([], d), 0);
    assert.equal(genRun(["--check"], d), 0);
    fs.writeFileSync(path.join(d, "lookdev_sphere_light.json"), "{}");
    assert.equal(genRun(["--check"], d), 1);
  } finally { fs.rmSync(d, { recursive: true, force: true }); }
});

test("シーンの前提: 球光 0.2m・床 roughness 0.05・物理単位、法線マップ付きの金属 5 球、VG の岩は 20 万三角形超", () => {
  const sl = OUTPUTS()["lookdev_sphere_light.json"];
  assert.equal(sl.entities.find((e) => e.name === "SphereLight").pointLight.sourceRadius, 0.2);
  assert.equal(sl.entities.find((e) => e.name === "Floor").material.roughness, 0.05);
  assert.equal(sl.postProcess.lightingUnits, 1);          // sourceRadius は物理ライティング単位の .cso だけが読む
  const mn = OUTPUTS()["lookdev_metal_normal.json"];
  assert.equal(mn.entities.filter((e) => e.materialAssets).length, 5);
  assert.ok(mn.entities.filter((e) => e.primitive === "sphere").every((e) => e.material.metallic === 1));
  assert.equal(triangleCount(rockMesh()), THREE_PATHS.vgRock.triangles);
  assert.ok(THREE_PATHS.vgRock.triangles >= 200_000);     // vg_auto_min_triangles の既定
  const tp = OUTPUTS()["lookdev_three_paths.json"];
  assert.ok(tp.entities.some((e) => e.terrain) && tp.entities.some((e) => e.meshRenderer) && tp.virtualGeometry.enabled);
  assert.ok(THREE_PATHS.prepare.some((p) => p.method === "foliage_scatter" && p.params.seed != null));
});

test("GLB が壊れていない(ヘッダ・長さ・JSON・アクセサ)と決定的", () => {
  for (const mesh of [treeMesh(0), treeMesh(1)]) {
    const g = writeGlb(mesh);
    assert.ok(g.equals(writeGlb(mesh)));
    assert.equal(g.readUInt32LE(0), 0x46546c67);
    assert.equal(g.readUInt32LE(8), g.length);
    const jl = g.readUInt32LE(12);
    const json = JSON.parse(g.toString("utf8", 20, 20 + jl));
    assert.equal(json.accessors[3].count, mesh.indices.length);
    const binLen = g.readUInt32LE(20 + jl);
    assert.equal(binLen, json.buffers[0].byteLength);
    assert.equal(g.length, 20 + jl + 8 + binLen);
    for (const i of mesh.indices) assert.ok(i < mesh.positions.length / 3);
  }
});

test("岩と木の巻き順は頂点の法線と一致する(glTF は CCW が表)", () => {
  for (const m of [rockMesh({ lat: 24, lon: 32 }), treeMesh(0)]) {
    const P = m.positions;
    for (let t = 0; t < m.indices.length; t += 3) {
      const [a, b, c] = [m.indices[t], m.indices[t + 1], m.indices[t + 2]];
      const u = [P[b * 3] - P[a * 3], P[b * 3 + 1] - P[a * 3 + 1], P[b * 3 + 2] - P[a * 3 + 2]];
      const v = [P[c * 3] - P[a * 3], P[c * 3 + 1] - P[a * 3 + 1], P[c * 3 + 2] - P[a * 3 + 2]];
      const g = [u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]];
      assert.ok(g[0] * m.normals[a * 3] + g[1] * m.normals[a * 3 + 1] + g[2] * m.normals[a * 3 + 2] >= -1e-9);
    }
  }
});

test("使い捨てプロジェクトに素材が並ぶ", () => {
  const d = tmp(), d2 = tmp();
  try {
    const r = buildProject(d);
    for (const rel of r.files) assert.ok(fs.statSync(path.join(d, "assets", rel)).size > 0, rel);
    assert.ok(r.files.includes("models/lookdev_vg_rock.glb") && r.files.includes("textures/lookdev/grazing_n.png"));
    assert.equal(JSON.parse(fs.readFileSync(path.join(d, "LookdevC9.dx12proj"), "utf8")).assetsDir, "assets");
    assert.deepEqual(buildProject(d2, { only: ["lookdev_sphere_light"] }).files, ["scenes/lookdev_sphere_light.json"]);
  } finally { fs.rmSync(d, { recursive: true, force: true }); fs.rmSync(d2, { recursive: true, force: true }); }
});

test("PFM の書き込みと読み込みが往復する", () => {
  const d = tmp();
  try {
    const rgb = new Float32Array(4 * 3 * 3).map((_, i) => i * 0.25);
    writePfm(path.join(d, "a.pfm"), { width: 4, height: 3, rgb });
    const r = readPfm(path.join(d, "a.pfm"));
    assert.deepEqual([r.width, r.height], [4, 3]);
    assert.deepEqual(Array.from(r.rgb), Array.from(rgb));
  } finally { fs.rmSync(d, { recursive: true, force: true }); }
});

// ── 理論と計測 ─────────────────────────────────────────────────────────────
const theoryMask = () => highlightTheory(SPHERE_LIGHT.camera, SPHERE_LIGHT.light, SPHERE_LIGHT.floor.y, W, H, FOV_V_DEG);

test("ハイライトの理論の直径は、真上からの閉形式 2rH/sqrt((H+h)^2-r^2) と一致する", () => {
  const cam = { position: [0, 3, -0.0001], target: [0, 0, 0] };
  const s = shapeOf(highlightTheory(cam, { position: [0, 1, 0], radius: 0.2 }, 0, 960, 540, FOV_V_DEG), 960, 540);
  const pxPerM = (540 / 2) / (3 * Math.tan((FOV_V_DEG * Math.PI) / 360));
  const diaM = 2 * 0.2 * 3 / Math.sqrt(16 - 0.04);
  assert.ok(Math.abs(s.equivDiameterPx / (diaM * pxPerM) - 1) < 0.02, `${s.equivDiameterPx} vs ${diaM * pxPerM}`);
  assert.ok(Math.abs(s.aspect - 1) < 0.02);
});

test("設定したカメラ(俯角 80 度)でも理論の縦横比は 0.9〜1.1 で、ハイライトは画面の中にある", () => {
  const s = shapeOf(theoryMask(), W, H);
  assert.ok(s.pixels > 200);
  assert.ok(s.aspect >= 0.9 && s.aspect <= 1.1, `${s.aspect}`);
  assert.ok(s.centroid[0] > W * 0.3 && s.centroid[0] < W * 0.7 && s.centroid[1] > H * 0.2 && s.centroid[1] < H * 0.8);
});

// 理論の領域の中心から scale 倍・縦を squash 倍した円盤(輝度 1000、背景 1)
function synthHighlight(mask, { scale = 1, squash = 1 } = {}) {
  const s = shapeOf(mask, W, H), [cx, cy] = s.centroid, r = s.equivDiameterPx / 2 * scale;
  const rgb = new Float32Array(W * H * 3);
  for (let y = 0; y < H; y++) for (let x = 0; x < W; x++) {
    const v = Math.hypot(x - cx, (y - cy) / squash) <= r ? 1000 : 1;
    rgb.set([v, v, v], (y * W + x) * 3);
  }
  return { width: W, height: H, rgb };
}
const lum = (img) => { const n = img.width * img.height, y = new Float64Array(n); for (let i = 0; i < n; i++) y[i] = img.rgb[i * 3]; return y; };

test("理論どおりの円盤は合格、直径 20% 太い / 縦に潰れたものは不合格", () => {
  const mask = theoryMask();
  const good = judgeHighlight(measureHighlight(lum(synthHighlight(mask)), W, H, mask));
  assert.equal(good.status, "pass", good.reason);
  assert.ok(Math.abs(good.diameterRatio - 1) < 0.03);
  assert.equal(judgeHighlight(measureHighlight(lum(synthHighlight(mask, { scale: 1.2 })), W, H, mask)).status, "fail");
  const squashed = judgeHighlight(measureHighlight(lum(synthHighlight(mask, { squash: 0.7 })), W, H, mask));
  assert.equal(squashed.status, "fail");
  assert.ok(squashed.aspect > 1.1);
});

test("ハイライトが無い(平らな画像)は判定不能で、合格にしない", () => {
  const mask = theoryMask();
  const flat = { width: W, height: H, rgb: new Float32Array(W * H * 3).fill(1) };
  assert.equal(judgeHighlight(measureHighlight(lum(flat), W, H, mask)).status, "unjudgeable");
});

test("component は seed の連結成分だけを返す", () => {
  const m = new Uint8Array(5); m[0] = 1; m[1] = 1; m[3] = 1;
  assert.deepEqual(Array.from(component(m, 5, 1, 0)), [1, 1, 0, 0, 0]);
});

test("makeCamera / hitSphere: 中心の光線は target 方向、球の法線は外向き", () => {
  const d = makeCamera({ position: [0, 0, -5], target: [0, 0, 0] }, 100, 100, 45).ray(49.5, 49.5);
  assert.ok(Math.abs(d[2] - 1) < 1e-6);
  const h = hitSphere([0, 0, -5], d, [0, 0, 0], 1);
  assert.ok(Math.abs(h.t - 4) < 1e-6 && Math.abs(h.normal[2] + 1) < 1e-6);
});

// 合成の金属球: 受光側は 1、背を向けた側は leakFrac の割合だけ 0.5 で光らせる
function synthSpheres(leakFrac) {
  const rgb = new Float32Array(W * H * 3);
  const camera = makeCamera(METAL_NORMAL.camera, W, H, FOV_V_DEG);
  const L = METAL_NORMAL.sunDir.map((v) => -v);
  const n = Math.hypot(...L);
  let k = 0;
  for (let y = 0; y < H; y++) for (let x = 0; x < W; x++) {
    const d = camera.ray(x, y);
    let best = null;
    for (const s of METAL_NORMAL.spheres) { const h = hitSphere(camera.origin, d, s.center, s.radius); if (h && (!best || h.t < best.t)) best = h; }
    if (!best) continue;
    const nl = (best.normal[0] * L[0] + best.normal[1] * L[1] + best.normal[2] * L[2]) / n;
    let v = 0;
    if (nl > 0) v = 1;
    else if (nl < -0.05 && (k++ % 100) < leakFrac * 100) v = 0.5;
    rgb.set([v, v, v], (y * W + x) * 3);
  }
  return { width: W, height: H, rgb };
}
const spheres = METAL_NORMAL.spheres.map((s) => ({ center: s.center, radius: s.radius }));
const leaksOf = (img) => countHorizonLeaks(lum(img), W, H, METAL_NORMAL.camera, spheres, METAL_NORMAL.sunDir, { fovVDeg: FOV_V_DEG });

test("地平線の漏れ: V2 が V1 の半分以下なら合格、超えたら不合格、V1 に漏れが無ければ判定不能", () => {
  const v1 = leaksOf(synthSpheres(0.6)), v2ok = leaksOf(synthSpheres(0.2)), v2ng = leaksOf(synthSpheres(0.4));
  assert.ok(v1.leakPixels > 500 && v1.awayPixels > v1.leakPixels);
  assert.equal(judgeLeaks(v1, v2ok).status, "pass");
  assert.equal(judgeLeaks(v1, v2ng).status, "fail");
  assert.equal(judgeLeaks(leaksOf(synthSpheres(0)), v2ok).status, "unjudgeable");
  assert.equal(judgeLeaks({ error: "x" }, v2ok).status, "unjudgeable");
});

test("球が画面に無い画像は判定不能", () => {
  const blank = { width: W, height: H, rgb: new Float32Array(W * H * 3) };
  assert.ok(countHorizonLeaks(lum(blank), W, H, { position: [0, 50, 0], target: [0, 0, 0] }, spheres, METAL_NORMAL.sunDir).error);
});

// ── 引数と終了コード ────────────────────────────────────────────────────────
test("parseArgs", () => {
  assert.equal(parseArgs([]).mode, "all");
  assert.equal(parseArgs(["leaks", "--snapshot", "g/abc"]).snapshot, "g/abc");
  assert.throws(() => parseArgs(["nope"]));
  assert.throws(() => parseArgs(["--snapshot", "g/a", "--attach", "1"]));
  assert.throws(() => parseArgs(["--wat"]));
});

test("exitCodeOf: 不合格 1 > 判定不能 2 > 合格 0", () => {
  const v = (s) => ({ verdict: { status: s } });
  assert.equal(exitCodeOf({ highlight: v("pass"), leaks: v("pass") }), 0);
  assert.equal(exitCodeOf({ highlight: v("pass"), leaks: v("unjudgeable") }), 2);
  assert.equal(exitCodeOf({ highlight: v("fail"), leaks: v("unjudgeable") }), 1);
});

test("エンジンも起動元も無いときはエラー(終了コード 2)。他レーンの build フォルダから勝手に起動しない", async () => {
  const d = tmp();
  try { assert.equal(await main(["all", "--out", d]), 2); } finally { fs.rmSync(d, { recursive: true, force: true }); }
});

// ── 偽のエンジンで撮影から判定まで通す(highlight / leaks) ────────────────────
function fakeEngine() {
  const state = { scene: null, rev: 1, calls: [] };
  const mask = theoryMask();
  const server = net.createServer((sock) => {
    let buf = "";
    sock.on("data", (d) => {
      buf += d.toString();
      let i;
      while ((i = buf.indexOf("\n")) >= 0) {
        const msg = JSON.parse(buf.slice(0, i)); buf = buf.slice(i + 1);
        state.calls.push(msg.method);
        let result = {};
        if (msg.method === "open_scene") state.scene = msg.params.path;
        if (msg.method === "set_shading") state.rev = msg.params.shadingRevision;
        if (msg.method === "screenshot_final") {
          // 偽のエンジンは要求サイズに依らず 480x270 を返す(判定は解像度に依らない純関数)
          const img = state.scene.includes("sphere_light")
            ? synthHighlight(mask, { scale: state.rev === 2 ? 1.0 : 0.3 })   // V2 だけ球光どおりの大きさ。V1 は点光源で小さい
            : synthSpheres(state.rev === 2 ? 0.2 : 0.6);
          writePfm(`${msg.params.path}.pfm`, img);
          result = { files: { pfm: `${msg.params.path}.pfm` } };
        }
        sock.write(JSON.stringify({ id: msg.id, ok: true, result }) + "\n");
      }
    });
  });
  return { server, state };
}

test("偽のエンジンへ接続して撮影し、(e)(f) を判定する。撮影済みからの再計算も同じ結果", async () => {
  const { server, state } = fakeEngine();
  await new Promise((r) => server.listen(0, "127.0.0.1", r));
  const port = server.address().port;
  const out = tmp();
  try {
    const read = () => JSON.parse(fs.readFileSync(path.join(out, "c9_measure.json"), "utf8"));
    assert.equal(await main(["highlight", "--attach", String(port), "--out", out]), 0);
    const h = read();
    assert.equal(h.highlight.verdict.status, "pass");
    assert.notEqual(h.highlightV1.verdict.status, "pass");   // V1 の点光源のハイライトは小さい(参考の記録。合否には使わない)
    assert.equal(await main(["leaks", "--attach", String(port), "--out", out]), 0);
    assert.equal(read().leaks.verdict.status, "pass");
    assert.ok(state.calls.includes("open_project"));
    assert.equal(state.calls.filter((m) => m === "set_shading").length, 6);   // 各モード: V1 / V2 + 最後に V1 へ戻す
    assert.equal(state.rev, 1);
    assert.equal(await main(["all", "--from-dir", out]), 0);                  // 撮影済みから再計算(エンジン無し。paths は撮影が無く記録だけ)
    const all = read();
    assert.equal(all.paths.cameras.terrain.v1.skipped, "撮影が無い");
  } finally { server.close(); fs.rmSync(out, { recursive: true, force: true }); }
});
