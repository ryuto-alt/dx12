// カメラのレンダーターゲットの重さ: 本画面 1920x1080 に、512x384 の RT を 0 / 1 / 2 / 4 本有効にしたときのフレーム時間（平均と p99）。
//   node tools/bench/render_target_perf.mjs [--exe <DX12Engine.exe の入ったフォルダ>] [--port N] [--rounds 3] [--frames 600] [--rt 512x384] [--clutter 0]
// シーンは tests/golden/projects/rt_tv。RT は「本画面と同じシーンをもう一度、小さい面積で描く」ので、追加コストは
// シーンの重さ（描画コール数）にほぼ比例する。--clutter N で箱を N 個ばらまいて重いシーンでも測れる（本画面の前と、RT が映すセットの両方）。
// frame p99 は benchmark の fps1PercentLow（最悪 1% の平均 fps）から 1000/fps で求める。
// 計測は benchmark {uncap:true}（垂直同期と fps 上限を計測中だけ外す。--background の 60fps 上限も外れる）。
// 0 → 1 → 2 → 4 を rounds 回ぐるぐる回して中央値を取る（温度やバックグラウンドの揺れを各条件へ均等に配るため）。
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { spawnSync } from "node:child_process";
import { launchInstance, connect, sleep, REPO_ROOT } from "./lib/engine.mjs";

const args = process.argv.slice(2);
const argOf = (k, d) => { const i = args.indexOf(k); return i >= 0 ? args[i + 1] : d; };
const buildDir = argOf("--exe", path.join(REPO_ROOT, "build", "release"));
const port = Number(argOf("--port", "8891"));
const rounds = Number(argOf("--rounds", "3"));
const frames = Number(argOf("--frames", "2000"));
const clutter = Number(argOf("--clutter", "0"));
const [rtW, rtH] = argOf("--rt", "512x384").split("x").map(Number);
const size = argOf("--size", "1920x1080");
const counts = [0, 1, 2, 4];

const srcProject = path.join(REPO_ROOT, "tests", "golden", "projects", "rt_tv");
const project = fs.mkdtempSync(path.join(os.tmpdir(), "rt-perf-proj-"));
fs.cpSync(srcProject, project, { recursive: true });
spawnSync("pwsh", ["-NoProfile", "-File", "C:\\Users\\ryuto\\tools\\mute-process\\Start-MuteWatcher.ps1"], { stdio: "ignore" });

const inst = await launchInstance({
  name: "ml-rt-perf", project, port, buildDir, mode: "background",
  extraArgs: ["--scene", "scenes/rt_tv.json", "--size", size, "--no-dred"],
});
let c;
const results = Object.fromEntries(counts.map((n) => [n, []]));
try {
  c = await connect(port);
  const lua = async (code) => {
    const { token } = await c.call("guard_token", { method: "eval_lua" });
    return String((await c.call("eval_lua", { code, confirm_token: token })).result ?? "");
  };
  for (let i = 0; i < 100; i++) { if ((await c.call("ping")).currentScene) break; await sleep(300); }
  await c.call("play");
  await sleep(1500);
  if (clutter > 0) {
    // 本画面の足元（x -12..12, z -3..9）と、RT が映すセット（x 88..112, z -4..16）へ半々。決定論的な配置。
    console.log("clutter:", await lua(`
      local n = ${clutter}
      for i = 1, n do
        local set = (i % 2 == 0)
        local x = set and (88 + (i * 37 % 240) / 10) or (-12 + (i * 53 % 240) / 10)
        local z = set and (-4 + (i * 29 % 200) / 10) or (-3 + (i * 31 % 120) / 10)
        local e = scene:spawnBox("Clutter"..i, Vec3.new(x, 0.3, z), Vec3.new(0, (i * 7) % 90, 0), Vec3.new(0.5, 0.6, 0.5))
      end
      return n`));
  }
  const setCount = async (n) => {
    const cams = ["TVCam", "TVCam2", "TVCam3", "TVCam4"];
    for (let i = 0; i < cams.length; i++) {
      await lua(`local e = scene:findEntity("${cams[i]}"); e:setRenderTarget("${["tv", "tv2", "tv3", "tv4"][i]}", ${rtW}, ${rtH}); e:setRenderTargetEnabled(${i < n}); return 1`);
    }
  };
  const readReady = async () => Number(await lua(`local n = 0; for _, nm in ipairs({"TVCam","TVCam2","TVCam3","TVCam4"}) do local t = scene:findEntity(nm):getRenderTarget(); if t and t.ready and t.enabled then n = n + 1 end end; return n`));

  for (let r = 0; r < rounds; r++) {
    for (const n of counts) {
      await setCount(n);
      await sleep(2500);                       // サイズ変更の作り直しと TAA / 自動露出が落ち着くのを待つ
      const active = await readReady();
      const s = await c.call("benchmark", { frames, uncap: true }, 600_000);
      if (r === 0 && n === 0) console.log("benchmark keys:", Object.keys(s).join(","), "\n", JSON.stringify(s).slice(0, 700));
      const fm = s.frameMs ?? s.frame_ms ?? {};
      const g = s.gpuMs ?? s.gpu ?? s.gpuFrameMs ?? {};
      const row = {
        n, active,
        frameAvg: fm.avg ?? fm.mean ?? s.avgFrameMs ?? null, frameP99: fm.p99 ?? (s.fps1PercentLow ? 1000 / s.fps1PercentLow : null),
        fps: s.fps ?? s.avgFps ?? null, gpuAvg: s.gpuPassMs?.total ?? g.avg ?? g.total ?? null, gpuP99: g.p99 ?? null,
      };
      results[n].push(row);
      console.log(`round ${r + 1} RT x${n}（有効 ${active}）: frame avg ${row.frameAvg} ms / p99 ${row.frameP99} ms / fps ${row.fps} / GPU avg ${row.gpuAvg}`);
    }
  }
  c.close(); c = null;
} catch (e) {
  console.log(`EXCEPTION ${e?.stack ?? e}`);
  process.exitCode = 1;
} finally {
  try { c?.close(); } catch { /* 閉じ済み */ }
  inst.kill();
  try { fs.rmSync(project, { recursive: true, force: true }); } catch { /* 残っても害はない */ }
}

// 他のプロセスが GPU / CPU を使うと 1 周だけ極端に遅くなるので、周ごとの値の「中央値」で代表させる（平均は外れ値に引きずられる）。
const mean = (a) => { const s = [...a].sort((x, y) => x - y); const m = s.length >> 1; return s.length ? (s.length % 2 ? s[m] : (s[m - 1] + s[m]) / 2) : 0; };
console.log(`\n=== 本画面 ${size} + RT ${rtW}x${rtH}（${rounds} 周の中央値。${frames} フレーム/回。箱 ${clutter} 個）===`);
console.log("RT 本数 | frame 平均 ms | frame p99 ms | fps | GPU 平均 ms | 増分(avg) ms");
const base = mean(results[0].map((r) => r.frameAvg ?? 0));
for (const n of counts) {
  const rs = results[n];
  if (!rs.length) continue;
  const fa = mean(rs.map((r) => r.frameAvg ?? 0)), fp = mean(rs.map((r) => r.frameP99 ?? 0));
  console.log(`${String(n).padStart(6)} | ${fa.toFixed(3).padStart(13)} | ${fp.toFixed(3).padStart(12)} | ${mean(rs.map((r) => r.fps ?? 0)).toFixed(0).padStart(3)} | ${mean(rs.map((r) => r.gpuAvg ?? 0)).toFixed(3).padStart(11)} | ${(fa - base).toFixed(3).padStart(10)}`);
}
