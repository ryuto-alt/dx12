// 配布ビルド（GameRuntime = Game.exe）でもカメラのレンダーターゲットが描かれることの実機チェック。
//   node tools/bench/render_target_game.mjs [--exe <DX12Engine.exe の入ったフォルダ>]
// やること: tests/golden/projects/rt_tv を一時フォルダへ複製（開始シーン = rt_tv_selftest.json）→ DX12Engine.exe --build でゲームを書き出す
//   → Game.exe --background を起動（120 フレーム目に Lua の RtSelfTest が getRenderTarget() をログへ出して quit()）
//   → ゲームの dx12_engine.log の "RTSELFTEST" 行で ready=true / rendered>100 を確かめる。
// 窓は出さない（--background）。止めるのは自分が起動したプロセスだけ（Game.exe は自分で quit する。90 秒で打ち切る）。
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { spawnSync } from "node:child_process";
import { REPO_ROOT } from "./lib/engine.mjs";

const args = process.argv.slice(2);
const argOf = (k, d) => { const i = args.indexOf(k); return i >= 0 ? args[i + 1] : d; };
const buildDir = argOf("--exe", path.join(REPO_ROOT, "build", "release"));
const project = fs.mkdtempSync(path.join(os.tmpdir(), "rt-game-proj-"));
fs.cpSync(path.join(REPO_ROOT, "tests", "golden", "projects", "rt_tv"), project, { recursive: true });
const projFile = path.join(project, "rt_tv.dx12proj");
fs.writeFileSync(projFile, fs.readFileSync(projFile, "utf8").replace("scenes/rt_tv.json", "scenes/rt_tv_selftest.json"));
spawnSync("pwsh", ["-NoProfile", "-File", "C:\\Users\\ryuto\\tools\\mute-process\\Start-MuteWatcher.ps1"], { stdio: "ignore" });

let failures = 0, checks = 0;
const check = (cond, msg) => { checks++; if (!cond) { failures++; console.log(`FAIL ${msg}`); } else console.log(`ok   ${msg}`); };
try {
  const b = spawnSync(path.join(buildDir, "DX12Engine.exe"), ["--build", project], { cwd: buildDir, timeout: 300_000, encoding: "utf8" });
  const gameDir = path.join(project, "build", "game");
  check(b.status === 0 && fs.existsSync(path.join(gameDir, "Game.exe")), `ゲームを書き出せた（exit ${b.status}）`);
  // 配布ゲームのログは既定で %LOCALAPPDATA%\<ゲーム名>\logs へ出る。この検査はゲームのフォルダで読むので DX12E_LOG_DIR で戻す。
  const g = spawnSync(path.join(gameDir, "Game.exe"), ["--background"], { cwd: gameDir, timeout: 90_000, encoding: "utf8", env: { ...process.env, DX12E_LOG_DIR: gameDir } });
  check(g.status === 0, `Game.exe が quit() で正常終了した（exit ${g.status}）`);
  const log = fs.existsSync(path.join(gameDir, "dx12_engine.log")) ? fs.readFileSync(path.join(gameDir, "dx12_engine.log"), "utf8") : "";
  const line = log.split(/\r?\n/).find((l) => l.includes("RTSELFTEST")) ?? "";
  console.log("  " + line);
  const m = /tv ready=(\w+) rendered=([\d.]+) tv4 ready=(\w+) rendered=([\d.]+)/.exec(line);
  check(!!m && m[1] === "true" && Number(m[2]) > 100, `配布ビルドで tv が確保され毎フレーム描かれる（${m ? `ready=${m[1]} rendered=${m[2]}` : "ログ無し"}）`);
  check(!!m && m[3] === "true" && Number(m[4]) > 100, `配布ビルドで tv4（カスタムシェーダー側）も描かれる（${m ? `ready=${m[3]} rendered=${m[4]}` : "ログ無し"}）`);
  check(/CameraRenderTarget: 'tv' を作成/.test(log), "ログに RT の作成が出る");
} catch (e) {
  failures++;
  console.log(`EXCEPTION ${e?.stack ?? e}`);
} finally {
  try { fs.rmSync(project, { recursive: true, force: true }); } catch { /* 残っても害はない */ }
}
console.log(`render_target_game: ${checks} checks, ${failures} failures`);
process.exit(failures === 0 ? 0 : 1);
