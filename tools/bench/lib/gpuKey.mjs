// ゴールデンの基準を GPU ごとに持つための「GPU キー」（純関数 + 検出）。
//   基準の置き場: tests/golden/gpu/<キー>/{<id>.png, baseline/<id>.json}（無ければ tests/golden/ の既定の基準を使う）。
//   キーは GPU 名を小文字・英数とハイフンにしたもの（例: "NVIDIA GeForce RTX 3060 Laptop GPU" → nvidia-geforce-rtx-3060-laptop-gpu）。
//   環境変数 GOLDEN_GPU_KEY で上書きできる。--gpu-key none で GPU 別の基準を使わない。
import { spawnSync } from "node:child_process";
import fs from "node:fs";
import path from "node:path";

export function slugifyGpuName(name) {
  return String(name ?? "").toLowerCase().replace(/\(r\)|\(tm\)/g, "").replace(/[^a-z0-9]+/g, "-").replace(/^-+|-+$/g, "");
}

/** 描画に使われる GPU の名前。NVIDIA があれば nvidia-smi の先頭、無ければ WMI の最初の「Intel 以外・Microsoft 以外」。取れなければ null。 */
export function detectGpuName() {
  try {
    const r = spawnSync("nvidia-smi", ["--query-gpu=name", "--format=csv,noheader"], { encoding: "utf8", timeout: 8000, windowsHide: true });
    if (r.status === 0) {
      const first = String(r.stdout).split(/\r?\n/).map((s) => s.trim()).find(Boolean);
      if (first) return first;
    }
  } catch { /* nvidia-smi が無い */ }
  try {
    const r = spawnSync("powershell.exe", ["-NoProfile", "-Command", "(Get-CimInstance Win32_VideoController | Where-Object { $_.Name -notmatch 'Microsoft|Intel' } | Select-Object -First 1 -ExpandProperty Name)"],
      { encoding: "utf8", timeout: 15000, windowsHide: true });
    const n = String(r.stdout ?? "").trim();
    if (n) return n;
  } catch { /* 取れない */ }
  return null;
}

/**
 * 使う GPU キーを決める。opt: "auto"（既定）/ "none" / 明示のキー。
 * 戻り値: { key: string|null, name: string|null }。key が null = GPU 別の基準を使わない。
 */
export function resolveGpuKey(opt = "auto", env = process.env, detect = detectGpuName) {
  if (opt === "none") return { key: null, name: null };
  if (opt && opt !== "auto") return { key: slugifyGpuName(opt), name: opt };
  if (env.GOLDEN_GPU_KEY) return { key: slugifyGpuName(env.GOLDEN_GPU_KEY), name: env.GOLDEN_GPU_KEY };
  const name = detect();
  return { key: name ? slugifyGpuName(name) : null, name };
}

export function gpuDirFor(goldenDir, key) {
  return key ? path.join(goldenDir, "gpu", key) : null;
}

/** GPU 別の基準フォルダがあればそのパス、無ければ null。 */
export function existingGpuDir(goldenDir, key) {
  const d = gpuDirFor(goldenDir, key);
  return d && fs.existsSync(d) ? d : null;
}

/** <id>.png の基準の場所。GPU 別にあればそれ、無ければ既定。 */
export function pickRefFile(goldenDir, gpuDir, id) {
  if (gpuDir) {
    const f = path.join(gpuDir, `${id}.png`);
    if (fs.existsSync(f)) return f;
  }
  return path.join(goldenDir, `${id}.png`);
}
