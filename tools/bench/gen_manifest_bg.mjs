// --background のエンジンを自分で起動し、manifest.snapshot.json を作り直して止める（統合用）。
//   node tools/bench/gen_manifest_bg.mjs [--exe <DX12Engine.exe の入ったフォルダ>]
// --headless は debug_human_* を含めるので使わない（snapshot には含めない方針）。窓・カーソル・音は出ない。
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { spawnSync } from "node:child_process";
import { launchInstance, sleep, REPO_ROOT } from "./lib/engine.mjs";

const args = process.argv.slice(2);
const i = args.indexOf("--exe");
const buildDir = i >= 0 ? args[i + 1] : path.join(REPO_ROOT, "build", "release");

const project = fs.mkdtempSync(path.join(os.tmpdir(), "manifest-proj-"));
fs.cpSync(path.join(REPO_ROOT, "tests", "golden", "projects", "golden_core"), project, { recursive: true });
const inst = await launchInstance({ name: "manifest-gen", project, buildDir, mode: "background", extraArgs: ["--size", "640x360"] });
let code = 1;
try {
  await sleep(1500);
  const r = spawnSync(process.execPath, [path.join(REPO_ROOT, "tools", "mcp-server", "scripts", "gen_manifest_snapshot.mjs"), "--port", String(inst.port)], { stdio: "inherit" });
  code = r.status ?? 1;
} finally {
  inst.kill();
  await sleep(500);
  fs.rmSync(project, { recursive: true, force: true });
}
process.exit(code);
