// GPU キー（ゴールデンの GPU 別の基準）の単体テスト。GPU もエンジンも要らない。 node --test tools/bench/gpuKey.test.mjs
import test from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { slugifyGpuName, resolveGpuKey, existingGpuDir, pickRefFile, gpuDirFor } from "./lib/gpuKey.mjs";
import { parseArgs } from "./lib/sceneSelect.mjs";

test("GPU 名をキーにする", () => {
  assert.equal(slugifyGpuName("NVIDIA GeForce RTX 3060 Laptop GPU"), "nvidia-geforce-rtx-3060-laptop-gpu");
  assert.equal(slugifyGpuName("  NVIDIA GeForce RTX 5060  "), "nvidia-geforce-rtx-5060");
  assert.equal(slugifyGpuName("Intel(R) UHD Graphics"), "intel-uhd-graphics");
  assert.equal(slugifyGpuName(null), "");
});

test("resolveGpuKey: none / 明示 / 環境変数 / 自動", () => {
  const detect = () => "NVIDIA GeForce RTX 3060 Laptop GPU";
  assert.deepEqual(resolveGpuKey("none", {}, detect), { key: null, name: null });
  assert.equal(resolveGpuKey("My GPU", {}, detect).key, "my-gpu");
  assert.equal(resolveGpuKey("auto", { GOLDEN_GPU_KEY: "Foo Bar" }, detect).key, "foo-bar");
  assert.equal(resolveGpuKey("auto", {}, detect).key, "nvidia-geforce-rtx-3060-laptop-gpu");
  assert.equal(resolveGpuKey("auto", {}, () => null).key, null);
});

test("基準の置き場: GPU 別のフォルダがあればそれを優先、無ければ既定", () => {
  const root = fs.mkdtempSync(path.join(os.tmpdir(), "gpukey-"));
  try {
    fs.writeFileSync(path.join(root, "a.png"), "x");
    fs.writeFileSync(path.join(root, "b.png"), "x");
    assert.equal(existingGpuDir(root, "k"), null);
    fs.mkdirSync(gpuDirFor(root, "k"), { recursive: true });
    fs.writeFileSync(path.join(gpuDirFor(root, "k"), "a.png"), "y");
    const g = existingGpuDir(root, "k");
    assert.equal(g, path.join(root, "gpu", "k"));
    assert.equal(pickRefFile(root, g, "a"), path.join(g, "a.png"));        // GPU 別にある
    assert.equal(pickRefFile(root, g, "b"), path.join(root, "b.png"));     // 無ければ既定
    assert.equal(pickRefFile(root, null, "a"), path.join(root, "a.png"));
  } finally { fs.rmSync(root, { recursive: true, force: true }); }
});

test("引数: --gpu-key / --gpu-update", () => {
  const a = parseArgs(["--update", "--gpu-update", "--gpu-key", "none"]);
  assert.equal(a.gpuUpdate, true);
  assert.equal(a.gpuKey, "none");
  assert.equal(parseArgs([]).gpuKey, "auto");
});
