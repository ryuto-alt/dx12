// ほかの DX12Engine.exe が動いていないこと（と、印のファイルが無いこと）を待つ。GPU を取り合わないため、実機の確認の前に 1 回呼ぶ。
//   node tools/bench/wait_engine_idle.mjs [--lock <ファイル>]... [--minutes 60]     空いたら 0、時間切れは 3
// 読むだけ。他人のプロセスもファイルも触らない。印のファイルは環境変数 DX12_ENGINE_LOCKS（; 区切り）でも渡せる。
import fs from "node:fs";
import path from "node:path";
import { spawnSync } from "node:child_process";
import { fileURLToPath } from "node:url";

export function engineBusy(locks = []) {
  const lock = locks.find((f) => fs.existsSync(f));
  if (lock) return `印のファイル ${lock}`;
  const r = spawnSync("tasklist", ["/FI", "IMAGENAME eq DX12Engine.exe", "/NH", "/FO", "CSV"], { encoding: "utf8" });
  return /"DX12Engine\.exe"/i.test(r.stdout ?? "") ? "動いている DX12Engine.exe" : null;
}

export async function waitEngineIdle({ locks = (process.env.DX12_ENGINE_LOCKS ?? "").split(";").filter(Boolean), minutes = 60 } = {}) {
  const until = Date.now() + minutes * 60_000;
  let told = false;
  for (;;) {
    const why = engineBusy(locks);
    if (!why) return true;
    if (Date.now() > until) return false;
    if (!told) { console.log(`空くのを待つ: ${why}`); told = true; }
    await new Promise((r) => setTimeout(r, 5000));
  }
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  const o = { minutes: 60 }, locks = [];
  for (let i = 2; i < process.argv.length; i++) {
    if (process.argv[i] === "--lock") locks.push(process.argv[++i]);
    else if (process.argv[i] === "--minutes") o.minutes = Number(process.argv[++i]);
  }
  if (locks.length) o.locks = locks;
  process.exit(await waitEngineIdle(o) ? 0 : 3);
}
