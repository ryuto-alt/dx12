#!/usr/bin/env node
// ヘッダごとの「再コンパイルの重さ」の順位表を出す。
//
//   重さ = そのヘッダを(推移的に)含む TU の数 × その TU のコンパイル時間(.ninja_log の end - start)の合計
//   つまり「そのヘッダを 1 行変えたときに、-j1 換算で再コンパイルに掛かる秒数」。
//
// 使い方(ビルド済みのビルドディレクトリで。Release /W4 の通常ビルド後):
//   node tools/bench/header_cost.mjs                       # build/release、プロジェクト内のヘッダ上位 30
//   node tools/bench/header_cost.mjs --dir build/release --top 50
//   node tools/bench/header_cost.mjs --all                 # third_party / vcpkg / システムのヘッダも含める
//   node tools/bench/header_cost.mjs --json out.json       # 全件を JSON でも書く
//   node tools/bench/header_cost.mjs --md                  # Markdown の表で出す(docs/BUILD_SPEED.md 用)
//
// 前提: ninja が PATH にある(vcvars 済みのシェル、または VS 同梱の ninja)。ninja -t deps を使う。
// 注意: .ninja_log の時間は、そのビルドの並列数・同時に走る他のビルドの影響を受ける(-j4 で他レーンと並走すると膨らむ)。
//       順位の比較用で、絶対値ではない。TU が 1 度も建てられていない(.ninja_log に無い)ものは時間 0 として数える。
import { execFileSync } from 'node:child_process';
import { readFileSync, writeFileSync, existsSync } from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const args = process.argv.slice(2);
const opt = (name, def) => {
  const i = args.indexOf(name);
  return i >= 0 && i + 1 < args.length ? args[i + 1] : def;
};
const flag = (name) => args.includes(name);

const buildDir = path.resolve(opt('--dir', 'build/release'));
const top = parseInt(opt('--top', '30'), 10);
const all = flag('--all');
const md = flag('--md');
const jsonOut = opt('--json', '');
const repoRoot = path.resolve(opt('--root', path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..', '..')));

const norm = (p) => p.replace(/\\/g, '/');
const lower = (p) => norm(p).toLowerCase();

// --- .ninja_log: output -> ms (同じ出力が複数回あれば最後を採用)
const logPath = path.join(buildDir, '.ninja_log');
if (!existsSync(logPath)) { console.error(`.ninja_log が無い: ${logPath}`); process.exit(2); }
const compileMs = new Map();
for (const line of readFileSync(logPath, 'utf8').split('\n')) {
  if (!line || line.startsWith('#')) continue;
  const f = line.split('\t');
  if (f.length < 4) continue;
  const ms = parseInt(f[1], 10) - parseInt(f[0], 10);
  if (Number.isFinite(ms)) compileMs.set(lower(f[3]), ms);
}

// --- ninja -t deps
let depsText;
try {
  depsText = execFileSync('ninja', ['-C', buildDir, '-t', 'deps'], { encoding: 'utf8', maxBuffer: 1 << 30 });
} catch (e) {
  console.error('ninja -t deps に失敗: ' + e.message);
  process.exit(2);
}

const rootL = lower(repoRoot).replace(/\/$/, '') + '/';
const buildL = lower(buildDir).replace(/\/$/, '') + '/';
const isProject = (p) => {
  const l = lower(p);
  if (l.startsWith(buildL)) return false;
  if (l.includes('/third_party/') || l.includes('/vcpkg_installed/') || l.includes('/_deps/')) return false;
  return l.startsWith(rootL);
};

// header -> { tus: number, ms: number }
const cost = new Map();
let tuCount = 0, zeroDeps = 0, totalMs = 0;
let cur = null, curMs = 0, curDeps = [];
const flush = () => {
  if (cur === null) return;
  tuCount++;
  totalMs += curMs;
  // _deps(assimp など外部)と .res(リソース)は対象外。プロジェクトのヘッダを 1 つも include しない TU(標準ヘッダだけのテスト)は本当に 0 件になる
  if (curDeps.length === 0 && !/(^|[\\/])_deps[\\/]/.test(cur) && !/\.res$/i.test(cur)) zeroDeps++;
  for (const d of curDeps) {
    let e = cost.get(d);
    if (!e) { e = { tus: 0, ms: 0 }; cost.set(d, e); }
    e.tus++;
    e.ms += curMs;
  }
};
for (const raw of depsText.split('\n')) {
  const line = raw.replace(/\r$/, '');
  if (line.startsWith('    ')) {
    if (cur === null) continue;
    const dep = line.trim();
    if (/\.(obj|o)$/i.test(cur) && /\.(h|hpp|hxx|inl|inc|ipp|cuh)$/i.test(dep)) curDeps.push(norm(path.resolve(buildDir, dep)));
  } else if (line.includes(': #deps')) {
    flush();
    cur = line.slice(0, line.indexOf(': #deps'));
    curMs = compileMs.get(lower(cur)) ?? 0;
    curDeps = [];
    if (/#deps 0,/.test(line)) curDeps = [];
  }
}
flush();

let rows = [...cost.entries()]
  .filter(([p]) => all || isProject(p))
  .map(([p, e]) => ({
    header: all ? norm(p) : norm(p).slice(norm(repoRoot).length + 1),
    tus: e.tus,
    sec: +(e.ms / 1000).toFixed(1),
  }))
  .sort((a, b) => b.sec - a.sec);

if (jsonOut) writeFileSync(jsonOut, JSON.stringify({ tuCount, zeroDeps, totalSec: +(totalMs / 1000).toFixed(1), rows }, null, 1));

console.log(`# TU: ${tuCount}、合計コンパイル時間(-j1 換算): ${(totalMs / 1000).toFixed(0)} 秒、#deps 0 の TU: ${zeroDeps}`);
if (md) {
  console.log('| 順位 | ヘッダ | 含む TU 数 | 再コンパイル(-j1 換算の秒) |');
  console.log('|---|---|---|---|');
  rows.slice(0, top).forEach((r, i) => console.log(`| ${i + 1} | \`${r.header}\` | ${r.tus} | ${r.sec} |`));
} else {
  rows.slice(0, top).forEach((r, i) => console.log(`${String(i + 1).padStart(3)}  ${String(r.sec).padStart(8)} s  ${String(r.tus).padStart(4)} TU  ${r.header}`));
}
if (zeroDeps > 0) { console.error(`注意: プロジェクトのヘッダを 1 つも記録していない TU が ${zeroDeps} 件ある(標準ヘッダだけのテストなら正常。ほかの TU も 0 件なら chcp 65001 で建て直す: build.ps1 が検査する)`); }
