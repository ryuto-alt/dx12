// UI v2 R2（ランチャー・What's New・スプラッシュ・ロード表示を A+ に）の実機チェック。窓・カーソル・音は使わない（--background + MCP）。
//   node tools/bench/ui_v2_r2_e2e.mjs [--exe <DX12Engine.exe のあるフォルダ>] [--shots <出力フォルダ>] [--only recent|new|whatsnew|splash|loading|off]
// 撮るもの（どれも --ui-v2 の起動。使い捨てのデータ領域とプロジェクト）:
//   launcher-recent / launcher-new : ランチャー（最近・新規）
//   whatsnew                       : 更新内容（--show-whats-new）
//   splash-*                       : 起動スプラッシュ（--splash-dump。窓なし）
//   loading                        : ロード表示（--loading-dump。窓なし）
//   off-launcher                   : ui.v2 OFF のランチャー（既定の見た目の確認）
// どのスクショも ImGui エラーが 0 件であることを確かめる。終わったらインスタンスと使い捨てを消す。
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { spawnSync } from "node:child_process";
import { launchInstance, connect, sleep, REPO_ROOT } from "./lib/engine.mjs";

const args = process.argv.slice(2);
const argOf = (k, d) => { const i = args.indexOf(k); return i >= 0 ? args[i + 1] : d; };
const buildDir = argOf("--exe", path.join(REPO_ROOT, "build", "release"));
const shotsDir = path.resolve(argOf("--shots", path.join(os.tmpdir(), "uiv2-r2-shots")));
const only = argOf("--only", "");
const size = "2400x1350";
fs.mkdirSync(shotsDir, { recursive: true });

let failures = 0;
const check = (cond, msg) => { if (!cond) { failures++; console.log(`FAIL ${msg}`); } else console.log(`ok   ${msg}`); };
const want = (k) => !only || only === k;

// ---- 使い捨てのプロジェクト（最近の一覧用。サムネイルは tests/golden の絵を借りる）----
const root = fs.mkdtempSync(path.join(os.tmpdir(), "uiv2r2-"));
const thumbs = ["core_pbr_spheres.png", "sc1_yard.png", "lookdev_grid.png", "sc1_tower.png", "core_csm_shadows.png", "vfx_flipbook.png", "core_transparency.png", "nocturne_hall.png"];
const names = ["SteelRange", "pbr_spheres", "CoinRush", "SkyHopper", "NightMarket", "ShadowTest", "UI_Playground", "OldPrototype"];
const recents = [];
const now = Math.floor(Date.now() / 1000);
names.forEach((n, i) => {
  const dir = path.join(root, n);
  if (n !== "OldPrototype") {
    fs.mkdirSync(path.join(dir, ".dx12"), { recursive: true });
    fs.writeFileSync(path.join(dir, `${n}.dx12proj`), JSON.stringify({ assetsDir: "assets", defaultScene: "scenes/main.json", name: n, version: "0.1.0" }));
    const src = path.join(REPO_ROOT, "tests", "golden", thumbs[i % thumbs.length]);
    if (fs.existsSync(src)) fs.copyFileSync(src, path.join(dir, ".dx12", "thumbnail.png"));
  }
  recents.push({ name: n, path: dir.replace(/\\/g, "/"), lastOpened: now - i * 7200 - 600, pinned: i === 0 || i === 2 });
});

const instances = [];
async function session(name, extra, body) {
  const dataDir = path.join(process.env.LOCALAPPDATA ?? "", "UnoEngine", "agent-instances", name, "data");
  fs.mkdirSync(dataDir, { recursive: true });
  fs.writeFileSync(path.join(dataDir, "recent.json"), JSON.stringify({ recents }));
  const inst = await launchInstance({ name, project: "", buildDir, mode: "background", extraArgs: ["--no-dred", "--size", size, "--dpi-scale", "1.5", ...extra] });
  instances.push({ name, inst });
  const c = await connect(inst.port);
  const raw = c.call.bind(c);
  c.call = async (m, p, t) => { const r = await raw(m, p, t); return r && typeof r.result === "object" && r.result !== null ? r.result : r; };
  try {
    await c.call("ping", {});
    await sleep(3500);
    await body(c);
  } finally {
    c.close();
    inst.kill();
  }
}

const noImguiErrors = async (c, n) => {
  const r = await c.call("get_log", { lines: 4000 });
  const lines = Array.isArray(r) ? r : (r.lines || r.log || []);
  const bad = lines.map((l) => (typeof l === "string" ? l : JSON.stringify(l))).filter((l) => l.includes("ImGui エラー"));
  check(bad.length === 0, `ImGui エラーなし（${n}）${bad.length ? " : " + bad[0].slice(0, 300) : ""}`);
};
const shot = async (c, n) => {
  const p = path.join(shotsDir, `${n}.png`);
  await c.call("imgui_screenshot", { path: p, hideCursor: true });
  check(fs.existsSync(p) && fs.statSync(p).size > 20000, `スクショ ${n}.png（${fs.existsSync(p) ? fs.statSync(p).size : 0} bytes）`);
  await noImguiErrors(c, n);
};
const click = (c, x, y) => c.call("imgui_pointer", { action: "click", x, y });
const move = (c, x, y) => c.call("imgui_pointer", { action: "move", x, y });

try {
  if (want("recent") || want("new")) {
    await session("uiv2r2-launcher", ["--ui-v2"], async (c) => {
      if (want("recent")) {
        await move(c, 1330, 320);   // 2 行目のカードへホバー
        await sleep(700);
        await click(c, 1330, 300);  // 選択（詳細パネルが出る）
        await sleep(900);
        await shot(c, "launcher-recent");
      }
      if (want("new")) {
        await click(c, 130, 168);   // ナビの「新規プロジェクト」（物理 px。--dpi-scale 1.5・2880x1620）
        await sleep(1500);
        await shot(c, "launcher-new");
      }
    });
  }
  if (want("whatsnew")) {
    await session("uiv2r2-whatsnew", ["--ui-v2", "--show-whats-new=3.3.0"], async (c) => {
      await sleep(1200);
      await shot(c, "whatsnew");
    });
  }
  if (want("off")) {
    await session("uiv2r2-off", ["--ui-v1"], async (c) => {
      await sleep(800);
      await shot(c, "off-launcher");
    });
  }
  // スプラッシュ / ロード表示は窓なしのダンプ（GPU 不要の D2D）。
  const exe = path.join(buildDir, "DX12Engine.exe");
  if (want("splash")) {
    const out = path.join(shotsDir, "splash");
    fs.mkdirSync(out, { recursive: true });
    const r = spawnSync(exe, ["--splash-dump", out, "--splash-times", "300,1200,2400", "--dpi-scale", "1.5", "--ui-v2"], { encoding: "utf8" });
    check(r.status === 0, `splash-dump（v2）終了コード ${r.status}`);
    const off = path.join(shotsDir, "splash-off");
    fs.mkdirSync(off, { recursive: true });
    const r2 = spawnSync(exe, ["--splash-dump", off, "--splash-times", "1200", "--ui-v1"], { encoding: "utf8" });
    check(r2.status === 0, `splash-dump（OFF）終了コード ${r2.status}`);
  }
  if (want("loading")) {
    const out = path.join(shotsDir, "loading");
    fs.mkdirSync(out, { recursive: true });
    // ロード表示は起動画面と同じ GaugeRenderer（ゲームモード）で描くので、その窓なしダンプで撮る。
    const r = spawnSync(exe, ["--splash-dump", out, "--splash-times", "700,1200", "--splash-mode", "loading", "--splash-project", "Sunken Courtyard", "--dpi-scale", "1.5", "--ui-v2"], { encoding: "utf8" });
    check(r.status === 0, `loading（ゲームモードのダンプ・v2）終了コード ${r.status}`);
  }
} catch (e) {
  failures++;
  console.log("EXCEPTION", e && e.stack ? e.stack : e);
} finally {
  for (const { inst } of instances) { try { inst.kill(); } catch { /* 済 */ } }
  try { fs.rmSync(root, { recursive: true, force: true }); } catch { /* 使用中 */ }
}
console.log(failures ? `FAILED (${failures})` : "PASSED");
process.exit(failures ? 1 : 0);
